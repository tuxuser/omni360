#include "parallel_transfer.h"
#include "system_thread.h"
#include <string.h>

// Large enough that the time between two requests has little effect.
static const ULONGLONG MIN_MAX_PART_SIZE = 4 * 1024 * 1024;
// A smaller part is not worth a request.
static const ULONGLONG MIN_PART_SIZE = 1024 * 1024;
static const ULONGLONG MIN_SHARED_PART_SIZE = 8 * 1024 * 1024;
static const DWORD PROGRESS_INTERVAL_MS = 50;
static const DWORD MAX_WAIT_FOR_OTHERS_MS = 2000;
static const DWORD MAX_ATTEMPTS_WITHOUT_DATA = 3;
DWORD g_checkpointInterval = 10 * 1000;
static const DownloadOutcome SUCCESS = { BGDL_FAILURE_NONE, 0 };

static DownloadOutcome Failure(BGDL_FAILURE failure, DWORD detail = 0)
{
    const DownloadOutcome outcome = { failure, detail };
    return outcome;
}

static bool Failed(const DownloadOutcome& outcome)
{
    return outcome.failure != BGDL_FAILURE_NONE;
}

static bool IsEmpty(const ByteRange& range)
{
    return range.begin == range.end;
}

// Connection 0 runs on the thread of the caller and ends last, so that it can
// continue the part of a connection that failed.
struct Transfer
{
    // Constant while the connections run
    const Source* source;
    const char* validator;
    DWORD connections;
    ULONGLONG size;
    FileWriter* file;
    HttpProgress progress;
    void* context;

    // Under g_lock
    ByteRange parts[BGDL_MAX_CONNECTIONS]; // What remains of the part of each connection
    bool running[BGDL_MAX_CONNECTIONS];
    DWORD accepted[BGDL_MAX_CONNECTIONS]; // By each connection for the file, modulo 2^32
    ULONGLONG received;
    bool stopped;
    bool refused; // The server refused a request for a part.
    DownloadOutcome failure; // The reason of the stop, or the last failure of a connection
};

static Transfer g_transfer;
static CRITICAL_SECTION g_lock;
static HANDLE g_start[BGDL_MAX_CONNECTIONS]; // Not used for connection 0
static HANDLE g_ended;
static DWORD g_threadCount;
static HttpConnection g_connections[BGDL_MAX_CONNECTIONS - 1]; // Of the other threads

struct TransferLock
{
    TransferLock() { EnterCriticalSection(&g_lock); }
    ~TransferLock() { LeaveCriticalSection(&g_lock); }
};

static void Stop(const DownloadOutcome& reason)
{
    TransferLock lock;
    if (!g_transfer.stopped)
        g_transfer.failure = reason;
    g_transfer.stopped = true;
}

static bool IsStopped()
{
    TransferLock lock;
    return g_transfer.stopped;
}

// Also stops the wait for a part that connection 0 has taken.
static bool ContinueOther(void* part)
{
    TransferLock lock;
    return !g_transfer.stopped && !IsEmpty(*(const ByteRange*)part);
}

// Of connection 0. The data that the file has at the start of a checkpoint must
// reach the disk before the checkpoint is valid.
struct Checkpoint
{
    bool started;
    DWORD lastTime; // Of the end of the last one
    DWORD accepted[BGDL_MAX_CONNECTIONS]; // Valid if started, like partial
    PartialFile partial;
};
static Checkpoint g_checkpoint;

static void StartCheckpoint()
{
    TransferLock lock;
    g_checkpoint.started = true;
    memcpy(g_checkpoint.accepted, g_transfer.accepted, sizeof g_checkpoint.accepted);
    memcpy(g_checkpoint.partial.missing, g_transfer.parts, sizeof g_checkpoint.partial.missing);
}

// Returns NULL if no checkpoint is complete.
static const PartialFile* TakeCheckpoint()
{
    if (!g_checkpoint.started)
    {
        if (GetTickCount() - g_checkpoint.lastTime >= g_checkpointInterval)
            StartCheckpoint();
        return NULL;
    }
    for (DWORD i = 0; i < g_transfer.connections; ++i)
        if (!FileWriter::HasWritten(i, g_checkpoint.accepted[i]))
            return NULL;
    g_checkpoint.started = false;
    const bool flushed = !Failed(g_transfer.file->FlushDisk());
    g_checkpoint.lastTime = GetTickCount();
    return flushed ? &g_checkpoint.partial : NULL;
}

static TransferProgress CurrentProgress()
{
    const PartialFile* const checkpoint = TakeCheckpoint();
    TransferLock lock;
    const TransferProgress progress = { g_transfer.received, &g_transfer.size, checkpoint };
    return progress;
}

static bool ContinueFirst(void*)
{
    if (!g_transfer.progress(g_transfer.context, CurrentProgress()))
        Stop(Failure(BGDL_FAILURE_CANCELED));
    return !IsStopped();
}

static ULONGLONG Size(const ByteRange& range)
{
    return range.end - range.begin;
}

static ULONGLONG Smaller(ULONGLONG a, ULONGLONG b)
{
    return a < b ? a : b;
}

// A server answers each request with a burst, so few large parts are best.
static ULONGLONG MaxPartSize()
{
    const ULONGLONG share = g_transfer.size / g_transfer.connections;
    return share > MIN_MAX_PART_SIZE ? share : MIN_MAX_PART_SIZE;
}

// Takes the end of the part of another running connection, but at most half of it.
static bool TakeFrom(DWORD other, DWORD index)
{
    ByteRange& part = g_transfer.parts[other];
    const ULONGLONG size = Smaller(Size(part) / 2, MaxPartSize());
    if (!g_transfer.running[other] || size < MIN_PART_SIZE)
        return false;
    ByteRange& own = g_transfer.parts[index];
    own.end = part.end;
    part.end -= size;
    own.begin = part.end;
    return true;
}

// Connection 0 can continue its response in the next part. The others must
// connect again after a loss of their end, so they give only a large one.
static void TakeFromOther(DWORD index)
{
    if (TakeFrom(0, index))
        return;
    DWORD largest = 0;
    for (DWORD i = 1; i < g_transfer.connections; ++i)
        if (g_transfer.running[i] && Size(g_transfer.parts[i]) > Size(g_transfer.parts[largest]))
            largest = i;
    if (Size(g_transfer.parts[largest]) >= MIN_SHARED_PART_SIZE)
        TakeFrom(largest, index);
}

// Provides what remains of the current part, or else another part.
static bool GetPart(DWORD index, ByteRange* part)
{
    TransferLock lock;
    ByteRange& own = g_transfer.parts[index];
    if (g_transfer.stopped)
        return false;
    for (DWORD i = 0; i < BGDL_MAX_CONNECTIONS && IsEmpty(own); ++i)
    {
        ByteRange& other = g_transfer.parts[i];
        if (g_transfer.running[i] || IsEmpty(other))
            continue;
        own.begin = other.begin;
        other.begin += Smaller(Size(other), MaxPartSize());
        own.end = other.begin;
    }
    if (IsEmpty(own) && index != 0)
        TakeFromOther(index);
    *part = own;
    return !IsEmpty(own);
}

// Lets connection 0 continue its response in the next part if that part has no
// data yet. Its connection can be slow, or the server can have refused it.
static void ExtendFirst()
{
    ByteRange& first = g_transfer.parts[0];
    for (DWORD i = 1; i < BGDL_MAX_CONNECTIONS; ++i)
    {
        ByteRange& part = g_transfer.parts[i];
        if (IsEmpty(part) || part.begin != first.end)
            continue;
        first.end = part.end;
        part.begin = part.end;
        return;
    }
}

static bool IsRead(DWORD index, ULONGLONG responseEnd)
{
    TransferLock lock;
    const ByteRange& part = g_transfer.parts[index];
    if (index == 0 && IsEmpty(part) && part.end < responseEnd)
        ExtendFirst();
    return Smaller(part.end, responseEnd) <= part.begin;
}

// Returns how much of the received data belongs to the part. Another connection
// can have taken the rest.
static DWORD Accept(DWORD index, ULONGLONG responseEnd, DWORD size)
{
    TransferLock lock;
    ByteRange& part = g_transfer.parts[index];
    const ULONGLONG end = Smaller(part.end, responseEnd);
    const DWORD accepted = part.begin < end ? (DWORD)Smaller(size, end - part.begin) : 0;
    part.begin += accepted;
    g_transfer.accepted[index] += accepted;
    g_transfer.received += accepted;
    return accepted;
}

static ULONGLONG PartBegin(DWORD index)
{
    TransferLock lock;
    return g_transfer.parts[index].begin;
}

// The next data of the response belongs to the begin of the part. Adds the size
// of the data to *copied.
static DownloadOutcome CopyPart(HttpConnection& connection, DWORD index, ULONGLONG responseEnd, ULONGLONG* copied)
{
    DownloadOutcome outcome = g_transfer.file->Seek(index, PartBegin(index));
    while (!Failed(outcome))
    {
        if (IsRead(index, responseEnd))
        {
            // Data in the buffer of an idle connection would delay the checkpoints.
            outcome = g_transfer.file->Flush(index);
            if (Failed(outcome))
                break;
            return SUCCESS;
        }
        const BYTE* data;
        DWORD size;
        outcome = connection.Peek(&data, &size);
        if (Failed(outcome) || size == 0)
        {
            g_transfer.file->Flush(index); // Finish also reports a failure.
            return Failed(outcome) ? outcome : Failure(BGDL_FAILURE_INCOMPLETE);
        }
        size = Accept(index, responseEnd, size);
        outcome = g_transfer.file->Write(index, data, size);
        connection.Skip(size);
        *copied += size;
    }
    Stop(outcome);
    return outcome;
}

static bool HasPart(const Response& response, const ByteRange& part)
{
    return response.status == 206 && response.hasRange && response.range.begin == part.begin
        && response.fileSize == g_transfer.size && !response.chunked
        && CanBeSameVersion(response.validator, g_transfer.validator);
}

static DownloadOutcome CopyResponse(HttpConnection& connection, DWORD index, const Response& response)
{
    ULONGLONG copied = 0;
    const DownloadOutcome outcome = CopyPart(connection, index, response.range.end, &copied);
    // The next request cannot use the connection if data of this response remains.
    if (response.closes || !response.hasLength || response.length != Size(response.range) || copied != response.length)
        connection.Close();
    return outcome;
}

static bool OthersRun()
{
    TransferLock lock;
    for (DWORD i = 1; i < BGDL_MAX_CONNECTIONS; ++i)
        if (g_transfer.running[i])
            return true;
    return false;
}

static void WaitForOthers()
{
    ContinueFirst(NULL);
    WaitForSingleObject(g_ended, PROGRESS_INTERVAL_MS);
}

// Gives connection 0 the next part of its response that the other connections
// did not finish.
// *skipped receives the size of the data before it. *mustSkip is true if the
// server refused a request and the connection of the part has ended, so that a
// new request for the part can fail too.
static bool TakeUnfinishedPart(ULONGLONG responseEnd, ULONGLONG* skipped, bool* mustSkip)
{
    TransferLock lock;
    ByteRange& first = g_transfer.parts[0];
    DWORD next = 0;
    for (DWORD i = 1; i < BGDL_MAX_CONNECTIONS; ++i)
    {
        const ByteRange& part = g_transfer.parts[i];
        if (!IsEmpty(part) && part.begin >= first.end && part.begin < responseEnd && (!next || part.begin < g_transfer.parts[next].begin))
            next = i;
    }
    if (!next || !IsEmpty(first) || g_transfer.stopped)
        return false;
    ByteRange& part = g_transfer.parts[next];
    *skipped = part.begin - first.end;
    *mustSkip = g_transfer.refused && !g_transfer.running[next];
    first = part;
    part.begin = part.end;
    return true;
}

static DownloadOutcome SkipData(HttpConnection& connection, ULONGLONG size)
{
    while (size != 0)
    {
        const BYTE* data;
        DWORD available;
        const DownloadOutcome outcome = connection.Peek(&data, &available);
        if (Failed(outcome))
            return outcome;
        if (available == 0)
            return Failure(BGDL_FAILURE_INCOMPLETE);
        available = (DWORD)Smaller(available, size);
        connection.Skip(available);
        size -= available;
    }
    return SUCCESS;
}

// Reads the response with the full range. It remains open until the other
// connections end or take too long, because the server can refuse another
// request for a part that they leave.
static void ReadFullRange(HttpConnection& connection, ULONGLONG responseEnd)
{
    DownloadOutcome outcome;
    DWORD waitStart = GetTickCount();
    for (;;)
    {
        ULONGLONG copied = 0;
        outcome = CopyPart(connection, 0, responseEnd, &copied);
        if (Failed(outcome))
            break;
        if (copied != 0)
            waitStart = GetTickCount();
        if (OthersRun() && GetTickCount() - waitStart < MAX_WAIT_FOR_OTHERS_MS)
        {
            WaitForOthers();
            continue;
        }
        ULONGLONG skipped;
        bool mustSkip;
        if (!TakeUnfinishedPart(responseEnd, &skipped, &mustSkip))
            break;
        // RunConnection requests a distant part.
        if (skipped > MIN_MAX_PART_SIZE && !mustSkip)
            break;
        outcome = SkipData(connection, skipped);
        if (Failed(outcome))
            break;
    }
    connection.Close();
}

enum PartResult
{
    PART_READ,
    PART_FAILED,
    PART_REFUSED
};

static PartResult RequestPart(HttpConnection& connection, DWORD index, const ByteRange& part, DownloadOutcome* outcome)
{
    static Response responses[BGDL_MAX_CONNECTIONS]; // Too large for the stack
    Response& response = responses[index];
    *outcome = connection.IsOpen() ? SUCCESS : connection.Open(g_transfer.source->url, g_transfer.connections);
    if (!Failed(*outcome))
        *outcome = connection.RequestRange(*g_transfer.source, part, g_transfer.validator);
    if (!Failed(*outcome))
        *outcome = connection.ReadHeaders(&response);
    if (Failed(*outcome))
        return PART_FAILED;
    // The server limits the requests, or it has another version of the file.
    if (!HasPart(response, part))
    {
        *outcome = Failure(BGDL_FAILURE_INCOMPLETE);
        return PART_REFUSED;
    }
    *outcome = CopyResponse(connection, index, response);
    return Failed(*outcome) ? PART_FAILED : PART_READ;
}

// Transfers parts until none is available. Returns false if the connection
// cannot continue.
static bool RunConnection(HttpConnection& connection, DWORD index)
{
    DWORD attempts = 0;
    ByteRange part;
    while (GetPart(index, &part))
    {
        DownloadOutcome outcome;
        const PartResult result = RequestPart(connection, index, part, &outcome);
        if (result == PART_READ)
        {
            attempts = 0;
            continue;
        }
        connection.Close();
        TransferLock lock;
        if (g_transfer.stopped)
            return false;
        if (outcome.failure != BGDL_FAILURE_CANCELED) // Connection 0 has taken the part.
            g_transfer.failure = outcome;
        if (result == PART_REFUSED)
            g_transfer.refused = true;
        if (g_transfer.parts[index].begin != part.begin)
            attempts = 0;
        if (result == PART_REFUSED || ++attempts == MAX_ATTEMPTS_WITHOUT_DATA)
            return false;
    }
    return true;
}

static void EndConnection(DWORD index)
{
    TransferLock lock;
    g_transfer.running[index] = false;
}

static DWORD WINAPI RunOther(void*)
{
    static volatile LONG lastIndex;
    const DWORD index = InterlockedIncrement(&lastIndex);
    HttpConnection& connection = g_connections[index - 1];
    connection.SetCallback(ContinueOther, &g_transfer.parts[index]);
    for (;;)
    {
        WaitForSingleObject(g_start[index], INFINITE);
        RunConnection(connection, index);
        connection.Close();
        EndConnection(index);
        SetEvent(g_ended);
    }
}

// Returns the number of connections that are possible.
static DWORD StartThreads(DWORD connections)
{
    if (!g_ended)
    {
        g_ended = CreateEvent(NULL, FALSE, FALSE, NULL);
        if (!g_ended)
            return 1;
        InitializeCriticalSection(&g_lock);
    }
    while (g_threadCount + 1 < connections)
    {
        HANDLE& start = g_start[g_threadCount + 1];
        if (!start)
            start = CreateEvent(NULL, FALSE, FALSE, NULL);
        if (!start || !StartSystemThread(RunOther, DOWNLOAD_PROCESSOR))
            break;
        ++g_threadCount;
    }
    return g_threadCount + 1 < connections ? g_threadCount + 1 : connections;
}

DownloadOutcome TransferParts(HttpConnection& first, const Source& source, const Response& response, DWORD connections,
    FileWriter& file, PartialFile* partial, HttpProgress progress, void* context)
{
    connections = StartThreads(connections);
    if (!g_ended)
        return Failure(BGDL_FAILURE_FILE, ERROR_NOT_ENOUGH_QUOTA);
    memset(&g_transfer, 0, sizeof g_transfer);
    g_transfer.source = &source;
    g_transfer.validator = partial->validator;
    g_transfer.connections = connections;
    g_transfer.size = partial->size;
    g_transfer.file = &file;
    g_transfer.progress = progress;
    g_transfer.context = context;
    g_transfer.running[0] = true;
    g_checkpoint.started = false;
    g_checkpoint.lastTime = GetTickCount();
    g_checkpoint.partial = *partial;
    g_checkpoint.partial.present = true;
    g_transfer.received = g_transfer.size;
    for (DWORD i = 0; i < BGDL_MAX_CONNECTIONS; ++i)
    {
        g_transfer.parts[i] = partial->missing[i];
        g_transfer.received -= Size(partial->missing[i]);
    }
    // The first parts are assigned here, so that every connection starts.
    for (DWORD i = 1; i < connections; ++i)
    {
        if (IsEmpty(g_transfer.parts[i]))
            TakeFromOther(i);
        g_transfer.running[i] = !IsEmpty(g_transfer.parts[i]);
    }
    for (DWORD i = 1; i < connections; ++i)
        if (!IsEmpty(g_transfer.parts[i]))
            SetEvent(g_start[i]);

    first.SetCallback(ContinueFirst, NULL);
    ReadFullRange(first, response.range.end);
    bool usable = true;
    for (;;)
    {
        // Read before the search for parts, because a connection can leave one when it ends.
        const bool othersRun = OthersRun();
        if (usable && !RunConnection(first, 0))
        {
            usable = false;
            EndConnection(0);
        }
        if (!othersRun)
            break;
        WaitForOthers();
    }
    memcpy(partial->missing, g_transfer.parts, sizeof partial->missing);
    if (!g_transfer.stopped && g_transfer.received == g_transfer.size)
        return SUCCESS;
    return g_transfer.failure;
}
