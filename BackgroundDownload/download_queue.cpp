#include "download_queue.h"
#include "raised_priority.h"
#include "url.h"
#include <stddef.h>
#include <string.h>

extern "C"
{
    void KeEnterCriticalRegion();
    void KeLeaveCriticalRegion();
}

// Measures over the last two seconds.
class SpeedMeter
{
public:
    void Reset() { m_count = 0; }

    void Add(DWORD tickCount, ULONGLONG received)
    {
        m_last.tickCount = tickCount;
        m_last.received = received;
        if (m_count != 0 && tickCount - m_samples[(m_count - 1) % CAPACITY].tickCount < INTERVAL_MS)
            return;
        m_samples[m_count % CAPACITY] = m_last;
        ++m_count;
    }

    DWORD BytesPerSecond() const
    {
        if (m_count == 0)
            return 0;
        const Sample& first = m_samples[m_count < CAPACITY ? 0 : m_count % CAPACITY];
        const DWORD ms = m_last.tickCount - first.tickCount;
        return ms ? (DWORD)((m_last.received - first.received) * 1000 / ms) : 0;
    }

private:
    static const DWORD CAPACITY = 9;
    static const DWORD INTERVAL_MS = 250;
    struct Sample
    {
        DWORD tickCount;
        ULONGLONG received;
    };
    Sample m_samples[CAPACITY];
    Sample m_last;
    DWORD m_count;
};

// What the server is asked for
struct FileSelection
{
    char url[BGDL_URL_CAPACITY];
    char headers[BGDL_HEADERS_CAPACITY]; // Empty for none
    DWORD hasRange; // 0 or 1
    ByteRange range; // Valid if hasRange
};

struct QueueItem
{
    BGDL_ITEM info; // Without bytesPerSecond
    FileSelection file;
    DWORD connections;
    PartialFile partial; // While running, the last checkpoint
    bool canHaveFile; // From this or an earlier start of the console
    bool deletesFile; // The thread has to delete the partial file.
    bool removed; // Hidden from the clients until the thread no longer needs the item
    bool running; // The thread still uses the item. It can be paused or removed already.
    DWORD waitStart; // Valid if WAITING
    DWORD limitedFailures; // Since the last new data. Counts toward MAX_ATTEMPTS
    ULONGLONG kept; // The data that the current attempt started with
};

// Items are in the order of their transfers.
struct DownloadQueue
{
    bool ready;
    bool paused;
    SpeedMeter speed; // Of the running item
    DWORD revision; // Of the data in the queue file
    DWORD savedRevision;
    DWORD changeCount;
    BGDL_ID nextId;
    DWORD count;
    QueueItem items[BGDL_QUEUE_CAPACITY];
};

static DownloadQueue g_queue;
static CRITICAL_SECTION g_lock;

// Memory of the caller is not accessed under the lock, because a fault there
// would keep the lock forever. The critical region delays the end of the thread.
struct Lock
{
    Lock() { KeEnterCriticalRegion(); EnterCriticalSection(&g_lock); }
    ~Lock() { LeaveCriticalSection(&g_lock); KeLeaveCriticalRegion(); }

private:
    RaisedPriority m_priority;
};

struct SavedItem
{
    BGDL_ID id;
    DWORD connections;
    DWORD paused; // 0 or 1
    WCHAR name[BGDL_NAME_CAPACITY];
    char path[BGDL_PATH_CAPACITY];
    FileSelection file;
    DWORD hasPartial; // 0 or 1
    PartialFile partial; // Valid if hasPartial, except for its field present
};

struct SavedQueue
{
    DWORD magic;
    BGDL_ID nextId;
    DWORD count;
    DWORD paused; // 0 or 1
    SavedItem items[BGDL_QUEUE_CAPACITY];
};

static const DWORD SAVED_QUEUE_MAGIC = 0x42474434; // Changes with the format
static const DWORD SAVED_HEADER_SIZE = offsetof(SavedQueue, items);
typedef char SavedQueueFits[sizeof(SavedQueue) <= SAVED_QUEUE_CAPACITY ? 1 : -1];

static bool IsOpen(const QueueItem& item)
{
    return !item.removed && !BGDL_IS_FINISHED(item.info.state);
}

static void SetChanged()
{
    ++g_queue.revision;
    ++g_queue.changeCount;
}

static QueueItem* Find(BGDL_ID id)
{
    for (DWORD i = 0; i < g_queue.count; ++i)
        if (g_queue.items[i].info.id == id)
            return &g_queue.items[i];
    return NULL;
}

static QueueItem* FindVisible(BGDL_ID id)
{
    QueueItem* const item = Find(id);
    return item && !item->removed ? item : NULL;
}

static void Erase(QueueItem* item)
{
    QueueItem* const end = g_queue.items + g_queue.count--;
    memmove(item, item + 1, (BYTE*)end - (BYTE*)(item + 1));
}

static bool MakeSpace()
{
    if (g_queue.count < BGDL_QUEUE_CAPACITY)
        return true;
    for (DWORD i = 0; i < g_queue.count; ++i)
        if (BGDL_IS_FINISHED(g_queue.items[i].info.state))
        {
            Erase(&g_queue.items[i]);
            return true;
        }
    return false;
}

static bool IsIncomplete(BGDL_STATE state)
{
    return state != BGDL_STATE_COMPLETED;
}

static bool IsFinished(BGDL_STATE state)
{
    return BGDL_IS_FINISHED(state);
}

static bool HasOtherPart(BGDL_ID id, bool (*condition)(BGDL_STATE))
{
    Lock lock;
    const QueueItem* const item = FindVisible(id);
    if (!item)
        return false;
    for (DWORD i = 0; i < g_queue.count; ++i)
    {
        const QueueItem& other = g_queue.items[i];
        if (&other != item && !other.removed && condition(other.info.state) && BgdlIsSameDownload(&other.info, &item->info))
            return true;
    }
    return false;
}

bool HasOtherFinishedPart(BGDL_ID id)
{
    return HasOtherPart(id, IsFinished);
}

bool HasOtherIncompletePart(BGDL_ID id)
{
    return HasOtherPart(id, IsIncomplete);
}

void InitializeQueue()
{
    InitializeCriticalSection(&g_lock);
    g_queue.nextId = 1;
}

static bool IsValidConnectionCount(DWORD connections)
{
    return connections >= 1 && connections <= BGDL_MAX_CONNECTIONS;
}

// Each line needs a name, a colon and a line end.
static bool IsValidHeaders(const char* text)
{
    if (strlen(text) >= BGDL_HEADERS_CAPACITY)
        return false;
    while (*text)
    {
        const size_t nameLength = strcspn(text, ": \r\n");
        const size_t length = strcspn(text, "\r\n");
        if (nameLength == 0 || text[nameLength] != ':' || strncmp(text + length, "\r\n", 2) != 0)
            return false;
        for (size_t i = 0; i < length; ++i)
            if ((BYTE)text[i] < 0x20 || (BYTE)text[i] > 0x7E)
                return false;
        text += length + 2;
    }
    return true;
}

static bool IsValidRange(const ByteRange& range)
{
    static const ULONGLONG LIMIT = 1ull << 58; // Of the numbers in a response
    return range.begin < range.end && range.end <= LIMIT;
}

static DWORD AddItem(const FileSelection& file, const char* path, const WCHAR (&name)[BGDL_NAME_CAPACITY], DWORD connections, BGDL_ID* id)
{
    Lock lock;
    if (!g_queue.ready)
        return ERROR_NOT_READY;
    for (DWORD i = 0; i < g_queue.count; ++i)
        if (IsOpen(g_queue.items[i]) && _stricmp(g_queue.items[i].info.path, path) == 0)
        {
            *id = g_queue.items[i].info.id;
            return ERROR_ALREADY_EXISTS;
        }
    for (DWORD i = 0; i < g_queue.count; ++i)
        if (BGDL_IS_FINISHED(g_queue.items[i].info.state) && _stricmp(g_queue.items[i].info.path, path) == 0)
            Erase(&g_queue.items[i--]);
    if (!MakeSpace())
        return ERROR_NOT_ENOUGH_QUOTA;

    QueueItem& item = g_queue.items[g_queue.count++];
    memset(&item, 0, sizeof item);
    item.info.id = g_queue.nextId++;
    item.info.state = BGDL_STATE_QUEUED;
    item.connections = connections;
    strcpy(item.info.path, path);
    item.file = file;
    memcpy(item.info.name, name, sizeof item.info.name);
    SetChanged();
    *id = item.info.id;
    return ERROR_SUCCESS;
}

static DWORD Add(const BGDL_REQUEST* request, BGDL_ID* id)
{
    if (!request || !IsValidConnectionCount(request->connections) || !request->url || strlen(request->url) >= BGDL_URL_CAPACITY)
        return ERROR_INVALID_PARAMETER;
    FileSelection file;
    memset(&file, 0, sizeof file);
    strcpy(file.url, request->url);
    if (request->headers)
    {
        if (!IsValidHeaders(request->headers))
            return ERROR_INVALID_PARAMETER;
        strcpy(file.headers, request->headers);
    }
    if (request->range)
    {
        file.hasRange = 1;
        file.range.begin = request->range->offset;
        file.range.end = request->range->offset + request->range->length;
        if (!IsValidRange(file.range))
            return ERROR_INVALID_PARAMETER;
    }
    char path[BGDL_PATH_CAPACITY];
    if (!request->path)
    {
        if (!DefaultPath(file.url, path))
            return ERROR_INVALID_PARAMETER;
    }
    else if (IsValidPath(request->path))
        strcpy(path, request->path);
    else
        return ERROR_INVALID_PARAMETER;
    Url parsed;
    if (!ParseUrl(file.url, &parsed))
        return ERROR_INVALID_PARAMETER;

    WCHAR name[BGDL_NAME_CAPACITY] = { 0 };
    const char* const fileName = FileNameOf(path);
    for (DWORD i = 0; i < BGDL_NAME_CAPACITY - 1; ++i)
    {
        name[i] = request->name ? request->name[i] : (WCHAR)fileName[i];
        if (name[i] == 0)
            break;
    }

    BGDL_ID result = 0;
    const DWORD error = AddItem(file, path, name, request->connections, &result);
    if (id && (error == ERROR_SUCCESS || error == ERROR_ALREADY_EXISTS))
        *id = result;
    return error;
}

static BGDL_ITEM Describe(const QueueItem& item)
{
    BGDL_ITEM info = item.info;
    info.bytesPerSecond = info.state == BGDL_STATE_DOWNLOADING ? g_queue.speed.BytesPerSecond() : 0;
    if (item.file.hasRange)
    {
        info.totalKnown = TRUE;
        info.total = item.file.range.end - item.file.range.begin;
    }
    return info;
}

static bool CopyItem(BGDL_ID id, BGDL_ITEM* copy)
{
    Lock lock;
    const QueueItem* const found = FindVisible(id);
    if (found)
        *copy = Describe(*found);
    return found != NULL;
}

static DWORD GetItem(BGDL_ID id, BGDL_ITEM* item)
{
    if (!item)
        return ERROR_INVALID_PARAMETER;
    BGDL_ITEM copy;
    if (!CopyItem(id, &copy))
        return ERROR_NOT_FOUND;
    *item = copy;
    return ERROR_SUCCESS;
}

static DWORD GetItems(BGDL_ITEM* items, DWORD capacity, DWORD* total)
{
    if (!total || (!items && capacity != 0))
        return ERROR_INVALID_PARAMETER;
    BGDL_ID ids[BGDL_QUEUE_CAPACITY];
    DWORD count;
    {
        Lock lock;
        count = 0;
        for (DWORD i = 0; i < g_queue.count; ++i)
            if (!g_queue.items[i].removed)
                ids[count++] = g_queue.items[i].info.id;
    }
    DWORD removed = 0; // By other threads since the lock
    for (DWORD i = 0; i < count && i - removed < capacity; ++i)
        if (GetItem(ids[i], &items[i - removed]) != ERROR_SUCCESS)
            ++removed;
    *total = count - removed;
    return ERROR_SUCCESS;
}

static DWORD Remove(BGDL_ID id)
{
    Lock lock;
    QueueItem* const item = FindVisible(id);
    if (!item)
        return ERROR_NOT_FOUND;
    item->deletesFile = IsOpen(*item) && item->canHaveFile && !item->running;
    if (item->deletesFile || item->running)
        item->removed = true;
    else
        Erase(item);
    SetChanged();
    return ERROR_SUCCESS;
}

static DWORD MakeNext(BGDL_ID id)
{
    static QueueItem moved; // Too large for the stack
    Lock lock;
    QueueItem* const item = FindVisible(id);
    if (!item || (item->info.state != BGDL_STATE_QUEUED && item->info.state != BGDL_STATE_WAITING
        && item->info.state != BGDL_STATE_PAUSED))
        return ERROR_NOT_FOUND;
    moved = *item;
    moved.info.state = BGDL_STATE_QUEUED;
    memmove(g_queue.items + 1, g_queue.items, (BYTE*)item - (BYTE*)g_queue.items);
    g_queue.items[0] = moved;
    SetChanged();
    return ERROR_SUCCESS;
}

static DWORD Pause(BGDL_ID id)
{
    Lock lock;
    QueueItem* const item = FindVisible(id);
    if (!item || !IsOpen(*item))
        return ERROR_NOT_FOUND;
    item->info.state = BGDL_STATE_PAUSED;
    SetChanged();
    return ERROR_SUCCESS;
}

static DWORD Resume(BGDL_ID id)
{
    Lock lock;
    QueueItem* const item = FindVisible(id);
    if (!item || item->info.state != BGDL_STATE_PAUSED)
        return ERROR_NOT_FOUND;
    item->info.state = BGDL_STATE_QUEUED;
    item->limitedFailures = 0;
    SetChanged();
    return ERROR_SUCCESS;
}

static DWORD SetQueuePaused(BOOL paused)
{
    Lock lock;
    if (!g_queue.ready)
        return ERROR_NOT_READY;
    g_queue.paused = paused != FALSE;
    for (DWORD i = 0; i < g_queue.count; ++i)
        if (paused && g_queue.items[i].info.state == BGDL_STATE_DOWNLOADING)
            g_queue.items[i].info.state = BGDL_STATE_QUEUED;
    SetChanged();
    return ERROR_SUCCESS;
}

static BGDL_QUEUE CopyQueue()
{
    Lock lock;
    const BGDL_QUEUE queue = { g_queue.paused, g_queue.changeCount };
    return queue;
}

static DWORD GetQueue(BGDL_QUEUE* queue)
{
    if (!queue)
        return ERROR_INVALID_PARAMETER;
    *queue = CopyQueue();
    return ERROR_SUCCESS;
}

const BGDL_API g_queueApi = { Add, Remove, Pause, Resume, MakeNext, GetItem, GetItems, SetQueuePaused, GetQueue };

static bool IsValidPartial(const PartialFile& partial)
{
    ULONGLONG missing = 0;
    for (DWORD i = 0; i < BGDL_MAX_CONNECTIONS; ++i)
    {
        const ByteRange& range = partial.missing[i];
        if (range.begin > range.end || range.end > partial.size)
            return false;
        missing += range.end - range.begin;
        if (missing > partial.size)
            return false;
    }
    return partial.size != 0 && partial.validator[0] && memchr(partial.validator, 0, sizeof partial.validator);
}

static bool IsValid(const SavedItem& item, BGDL_ID end)
{
    Url url;
    bool nameEnds = false;
    for (DWORD i = 0; i < BGDL_NAME_CAPACITY; ++i)
        nameEnds = nameEnds || item.name[i] == 0;
    return nameEnds && IsValidConnectionCount(item.connections) && item.paused <= 1 && item.id != 0 && item.id < end && memchr(item.path, 0, sizeof item.path)
        && memchr(item.file.url, 0, sizeof item.file.url) && IsValidPath(item.path) && ParseUrl(item.file.url, &url)
        && memchr(item.file.headers, 0, sizeof item.file.headers) && IsValidHeaders(item.file.headers)
        && item.file.hasRange <= 1 && (!item.file.hasRange || IsValidRange(item.file.range))
        && item.hasPartial <= 1 && (!item.hasPartial || IsValidPartial(item.partial));
}

static void Replace(DWORD count)
{
    g_queue.ready = true;
    g_queue.count = count;
    g_queue.savedRevision = g_queue.revision;
    ++g_queue.changeCount;
}

void StartEmptyQueue()
{
    Lock lock;
    Replace(0);
}

static ULONGLONG MissingSize(const PartialFile& partial)
{
    ULONGLONG size = 0;
    for (DWORD i = 0; i < BGDL_MAX_CONNECTIONS; ++i)
        size += partial.missing[i].end - partial.missing[i].begin;
    return size;
}

static void ShowPartial(QueueItem* item)
{
    const PartialFile& partial = item->partial;
    item->info.received = partial.present ? partial.size - MissingSize(partial) : 0;
    item->info.totalKnown = partial.present;
    if (partial.present)
        item->info.total = partial.size;
}

bool RestoreQueue(const BYTE* data, DWORD size)
{
    Lock lock;
    const SavedQueue* const saved = (const SavedQueue*)data;
    if (size < SAVED_HEADER_SIZE || saved->magic != SAVED_QUEUE_MAGIC || saved->nextId == 0
        || saved->paused > 1 || saved->count > BGDL_QUEUE_CAPACITY || size != SAVED_HEADER_SIZE + saved->count * sizeof(SavedItem))
        return false;
    for (DWORD i = 0; i < saved->count; ++i)
    {
        if (!IsValid(saved->items[i], saved->nextId))
            return false;
        for (DWORD j = 0; j < i; ++j)
            if (saved->items[j].id == saved->items[i].id)
                return false;
    }

    for (DWORD i = 0; i < saved->count; ++i)
    {
        QueueItem& item = g_queue.items[i];
        memset(&item, 0, sizeof item);
        item.info.id = saved->items[i].id;
        item.info.state = saved->items[i].paused ? BGDL_STATE_PAUSED : BGDL_STATE_QUEUED;
        item.canHaveFile = true;
        item.connections = saved->items[i].connections;
        memcpy(item.info.name, saved->items[i].name, sizeof item.info.name);
        memcpy(item.info.path, saved->items[i].path, sizeof item.info.path);
        item.file = saved->items[i].file;
        if (saved->items[i].hasPartial)
        {
            item.partial = saved->items[i].partial;
            item.partial.present = true;
            ShowPartial(&item);
        }
    }
    Replace(saved->count);
    g_queue.paused = saved->paused != 0;
    g_queue.nextId = saved->nextId;
    return true;
}

bool SaveQueue(BYTE (&data)[SAVED_QUEUE_CAPACITY], QueueSnapshot* snapshot)
{
    Lock lock;
    if (g_queue.savedRevision == g_queue.revision)
        return false;
    SavedQueue* const saved = (SavedQueue*)data;
    saved->magic = SAVED_QUEUE_MAGIC;
    saved->nextId = g_queue.nextId;
    saved->count = 0;
    saved->paused = g_queue.paused;
    for (DWORD i = 0; i < g_queue.count; ++i)
    {
        if (!IsOpen(g_queue.items[i]))
            continue;
        const BGDL_ITEM& info = g_queue.items[i].info;
        SavedItem& item = saved->items[saved->count++];
        item.id = info.id;
        item.connections = g_queue.items[i].connections;
        item.paused = info.state == BGDL_STATE_PAUSED;
        memcpy(item.name, info.name, sizeof item.name);
        memcpy(item.path, info.path, sizeof item.path);
        item.file = g_queue.items[i].file;
        item.hasPartial = g_queue.items[i].partial.present;
        item.partial = g_queue.items[i].partial;
    }
    snapshot->size = SAVED_HEADER_SIZE + saved->count * sizeof(SavedItem);
    snapshot->revision = g_queue.revision;
    return true;
}

void ConfirmSaved(const QueueSnapshot& snapshot)
{
    Lock lock;
    g_queue.savedRevision = snapshot.revision;
}

bool StartNextDownload(DWORD tickCount, DownloadJob* job)
{
    Lock lock;
    if (g_queue.paused)
        return false;
    for (DWORD i = 0; i < g_queue.count; ++i)
    {
        QueueItem& item = g_queue.items[i];
        if (item.removed)
            continue;
        const bool isRetry = item.info.state == BGDL_STATE_WAITING;
        if (item.info.state != BGDL_STATE_QUEUED && !(isRetry && tickCount - item.waitStart >= RETRY_INTERVAL_MS))
            continue;
        item.info.state = BGDL_STATE_DOWNLOADING;
        if (!item.partial.present)
        {
            item.info.received = 0;
            item.info.totalKnown = FALSE;
        }
        item.kept = item.info.received;
        item.running = true;
        item.canHaveFile = true;
        ++g_queue.changeCount;
        g_queue.speed.Reset();
        job->id = item.info.id;
        job->isRetry = isRetry;
        // The server can have caused the failure by its treatment of several connections.
        job->connections = item.limitedFailures ? 1 : item.connections;
        job->partial = item.partial;
        strcpy(job->path, item.info.path);
        strcpy(job->url, item.file.url);
        strcpy(job->headers, item.file.headers);
        job->hasRange = item.file.hasRange != 0;
        job->range = item.file.range;
        memcpy(job->name, item.info.name, sizeof job->name);
        return true;
    }
    return false;
}

bool ReportProgress(BGDL_ID id, const TransferProgress& progress, DWORD tickCount)
{
    Lock lock;
    QueueItem* const item = FindVisible(id);
    if (!item || item->info.state != BGDL_STATE_DOWNLOADING)
        return false;
    if (progress.received < item->info.received)
        g_queue.speed.Reset(); // The transfer started again.
    g_queue.speed.Add(tickCount, progress.received);
    item->info.received = progress.received;
    item->info.totalKnown = progress.total != NULL;
    if (progress.total)
        item->info.total = *progress.total;
    return true;
}

bool StoreCheckpoint(BGDL_ID id, const PartialFile& partial)
{
    Lock lock;
    QueueItem* const item = FindVisible(id);
    if (!item || (!item->partial.present && !partial.present))
        return false;
    item->partial = partial;
    ++g_queue.revision;
    return true;
}

bool TakeFileToDelete(char (&path)[BGDL_PATH_CAPACITY])
{
    Lock lock;
    for (DWORD i = 0; i < g_queue.count; ++i)
    {
        QueueItem& item = g_queue.items[i];
        if (!item.deletesFile)
            continue;
        strcpy(path, item.info.path);
        Erase(&item);
        return true;
    }
    return false;
}

static bool IsTemporary(const DownloadOutcome& outcome)
{
    switch (outcome.failure)
    {
    case BGDL_FAILURE_INCOMPLETE:
        return true;
    case BGDL_FAILURE_HTTP:
        return outcome.detail == 429 || outcome.detail == 500 || (outcome.detail >= 502 && outcome.detail <= 504);
    case BGDL_FAILURE_FILE:
        return outcome.detail == ERROR_PATH_NOT_FOUND; // The USB drive is absent.
    default:
        return false;
    }
}

static BGDL_STATE StateAfter(QueueItem* item, const DownloadOutcome& outcome)
{
    if (outcome.failure == BGDL_FAILURE_NONE)
        return BGDL_STATE_COMPLETED;
    // The client stopped the download.
    if (item->info.state != BGDL_STATE_DOWNLOADING)
        return item->info.state;
    if (outcome.failure == BGDL_FAILURE_NETWORK || (IsTemporary(outcome) && ++item->limitedFailures < MAX_ATTEMPTS))
        return BGDL_STATE_WAITING;
    return BGDL_STATE_FAILED;
}

bool EndDownload(BGDL_ID id, const DownloadOutcome& outcome, const PartialFile& partial, DWORD tickCount, BGDL_STATE* state)
{
    Lock lock;
    QueueItem* const item = Find(id);
    if (!item)
        return false;
    if (partial.present && partial.size - MissingSize(partial) > item->kept)
        item->limitedFailures = 0;
    *state = StateAfter(item, outcome);
    item->running = false;
    item->info.state = *state;
    item->waitStart = tickCount;
    item->info.failure = outcome.failure == BGDL_FAILURE_CANCELED ? BGDL_FAILURE_NONE : outcome.failure;
    item->info.failureDetail = outcome.detail;
    SetChanged();
    if (!item->removed)
    {
        if (!BGDL_IS_FINISHED(*state))
        {
            item->partial = partial;
            ShowPartial(item);
        }
        return true;
    }
    Erase(item);
    return *state == BGDL_STATE_COMPLETED;
}

bool GetOpenDownload(DWORD index, BGDL_ITEM* item, DWORD* count)
{
    Lock lock;
    bool found = false;
    *count = 0;
    for (int pass = 0; pass < 2; ++pass)
        for (DWORD i = 0; i < g_queue.count; ++i)
        {
            const bool running = g_queue.items[i].info.state == BGDL_STATE_DOWNLOADING;
            if (!IsOpen(g_queue.items[i]) || running != (pass == 0))
                continue;
            if (*count == index)
            {
                *item = Describe(g_queue.items[i]);
                found = true;
            }
            ++*count;
        }
    return found;
}
