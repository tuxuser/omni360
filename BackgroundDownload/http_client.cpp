#include "http_client.h"
#include "raised_priority.h"
#include "file_writer.h"
#include "http_connection.h"
#include "parallel_transfer.h"
#include <string.h>

static const int MAX_REDIRECTS = 10;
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

struct Progress
{
    HttpProgress callback;
    void* context;
    ULONGLONG received;
    bool totalKnown;
    ULONGLONG total; // Valid if totalKnown
};

static bool Report(const Progress& p, const PartialFile* checkpoint)
{
    const TransferProgress progress = { p.received, p.totalKnown ? &p.total : NULL, checkpoint };
    return p.callback(p.context, progress);
}

static bool Continue(void* context)
{
    return Report(*(const Progress*)context, NULL);
}

// Copies length bytes, or everything until the end of the stream if length is
// NULL.
static DownloadOutcome CopyBody(HttpConnection& connection, FileWriter& file, const ULONGLONG* length, Progress* progress)
{
    ULONGLONG remaining = length ? *length : 0;
    while (!length || remaining != 0)
    {
        const BYTE* data;
        DWORD size;
        DownloadOutcome outcome = connection.Peek(&data, &size);
        if (Failed(outcome))
            return outcome;
        if (size == 0)
            return length ? Failure(BGDL_FAILURE_INCOMPLETE) : SUCCESS;
        if (length && size > remaining)
            size = (DWORD)remaining;
        outcome = file.Write(0, data, size);
        if (Failed(outcome))
            return outcome;
        connection.Skip(size);
        remaining -= size;
        progress->received += size;
    }
    return SUCCESS;
}

static DownloadOutcome CopyChunks(HttpConnection& connection, FileWriter& file, Progress* progress)
{
    char line[1024];
    for (;;)
    {
        DownloadOutcome outcome = connection.ReadLine(line, sizeof line);
        if (Failed(outcome))
            return outcome;
        ULONGLONG size;
        const char* end;
        if (!ParseNumber(line, 16, &size, &end) || (*end && !strchr("; \t", *end)))
            return Failure(BGDL_FAILURE_PROTOCOL);
        // The connection closes after the response, so trailers are not read.
        if (size == 0)
            return SUCCESS;
        outcome = CopyBody(connection, file, &size, progress);
        if (Failed(outcome))
            return outcome;
        outcome = connection.ReadLine(line, sizeof line);
        if (Failed(outcome))
            return outcome;
        if (line[0])
            return Failure(BGDL_FAILURE_PROTOCOL);
    }
}

static void DeletePartialFile(const char* path)
{
    RaisedPriority priority;
    DeleteFile(path);
}

static DownloadOutcome SaveBody(HttpConnection& connection, const Response& response, const char* path, Progress* progress)
{
    DownloadOutcome outcome;
    {
        FileWriter file;
        outcome = file.Create(path, 1);
        if (Failed(outcome))
            return outcome;
        progress->received = 0;
        progress->totalKnown = response.hasLength && !response.chunked;
        progress->total = response.length;
        outcome = response.chunked ? CopyChunks(connection, file, progress)
                                   : CopyBody(connection, file, response.hasLength ? &response.length : NULL, progress);
        if (!Failed(outcome))
            outcome = file.Finish();
    }
    if (!Failed(outcome) && !Continue(progress))
        outcome = Failure(BGDL_FAILURE_CANCELED);
    if (Failed(outcome))
        DeletePartialFile(path);
    return outcome;
}

static DownloadOutcome SaveParts(HttpConnection& connection, const Source& source, const Response& response, const char* path,
    DWORD connections, PartialFile* partial, Progress* progress)
{
    DownloadOutcome outcome;
    {
        FileWriter file;
        outcome = partial->present ? file.Open(path, connections) : file.Create(path, connections);
        if (Failed(outcome))
            return outcome;
        if (!partial->present)
        {
            outcome = file.SetSize(response.fileSize);
            memset(partial, 0, sizeof *partial);
            partial->size = response.fileSize;
            partial->missing[0].end = response.fileSize;
            strcpy(partial->validator, response.validator);
        }
        if (!Failed(outcome))
            outcome = TransferParts(connection, source, response, connections, file, partial, progress->callback, progress->context);
        const DownloadOutcome written = file.Finish();
        if (Failed(written))
            outcome = written;
    }
    progress->received = partial->size;
    progress->totalKnown = true;
    progress->total = partial->size;
    if (!Failed(outcome) && !Continue(progress))
        outcome = Failure(BGDL_FAILURE_CANCELED);
    partial->present = Failed(outcome) && outcome.failure != BGDL_FAILURE_FILE;
    if (outcome.failure == BGDL_FAILURE_FILE)
        DeletePartialFile(path);
    return outcome;
}

// Returns false if the parts cannot be requested separately or combined safely.
static bool SupportsParts(const Response& response)
{
    return response.status == 206 && response.hasRange && response.range.begin == 0 && !response.chunked && response.validator[0];
}

static bool Continues(const Response& response, const PartialFile& partial)
{
    return response.status == 206 && response.hasRange && response.range.begin == partial.missing[0].begin && !response.chunked
        && response.fileSize == partial.size && CanBeSameVersion(response.validator, partial.validator);
}

static bool IsEmpty(const ByteRange& range)
{
    return range.begin == range.end;
}

// Returns false if nothing is missing.
static bool SortMissing(PartialFile* partial)
{
    ByteRange* const missing = partial->missing;
    for (DWORD i = 0; i < BGDL_MAX_CONNECTIONS; ++i)
        for (DWORD j = i + 1; j < BGDL_MAX_CONNECTIONS; ++j)
            if (!IsEmpty(missing[j]) && (IsEmpty(missing[i]) || missing[j].begin < missing[i].begin))
            {
                const ByteRange other = missing[i];
                missing[i] = missing[j];
                missing[j] = other;
            }
    return !IsEmpty(missing[0]);
}

static bool IsRedirect(DWORD status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

static DownloadOutcome SendRequest(HttpConnection& connection, const Source& source, bool withRange, const PartialFile& partial)
{
    if (!withRange)
        return connection.RequestFile(source);
    return partial.present ? connection.RequestRest(source, partial.missing[0].begin, partial.validator)
                           : connection.RequestRest(source, 0, NULL);
}

static DownloadOutcome Download(HttpConnection& connection, const FileRequest& request, const char* path, DWORD connections,
    PartialFile* partial, Progress* progress)
{
    static Source source;
    static Url first, next;
    static Response response;
    bool withRange = true;
    if (!ParseUrl(request.url, &first))
        return Failure(BGDL_FAILURE_URL);
    source.url = first;
    source.range = request.range;
    for (int count = 0; count <= MAX_REDIRECTS; ++count)
    {
        source.headers = IsSameSite(source.url.host, first.host) ? request.headers : NULL;
        DownloadOutcome outcome = connection.Open(source.url, connections);
        if (!Failed(outcome))
            outcome = SendRequest(connection, source, withRange, *partial);
        if (!Failed(outcome))
            outcome = connection.ReadHeaders(&response);
        if (Failed(outcome))
            return outcome;

        if (partial->present ? Continues(response, *partial) : withRange && SupportsParts(response))
            return SaveParts(connection, source, response, path, connections, partial, progress);
        const bool isFile = response.status == 200 || response.status == 206 || response.status == 416;
        if (partial->present && isFile)
        {
            // The server has another version of the file.
            partial->present = false;
            Report(*progress, partial); // A checkpoint must not describe the next file.
            DeletePartialFile(path);
            if (request.range)
                continue;
        }
        if (isFile && request.range)
            return response.status == 416 ? Failure(BGDL_FAILURE_HTTP, response.status) : Failure(BGDL_FAILURE_PROTOCOL);
        if (response.status == 200)
            return SaveBody(connection, response, path, progress);
        // An empty file has no valid range.
        if (isFile && withRange)
        {
            withRange = false;
            continue;
        }
        if (!IsRedirect(response.status))
            return Failure(BGDL_FAILURE_HTTP, response.status);
        // The user expects the protection of https until the end.
        if (!response.location[0] || !ResolveRedirect(source.url, response.location, &next) || (source.url.secure && !next.secure))
            return Failure(BGDL_FAILURE_REDIRECT);
        source.url = next;
    }
    return Failure(BGDL_FAILURE_REDIRECT);
}

DownloadOutcome HttpDownload(const FileRequest& request, const char* path, DWORD connections, PartialFile* partial,
    HttpProgress callback, void* context)
{
    static HttpConnection connection;
    Progress progress = { callback, context, 0, false, 0 };
    if (partial->present)
    {
        if (!SortMissing(partial))
        {
            partial->present = false;
            return SUCCESS;
        }
        progress.received = progress.total = partial->size;
        for (DWORD i = 0; i < BGDL_MAX_CONNECTIONS; ++i)
            progress.received -= partial->missing[i].end - partial->missing[i].begin;
        progress.totalKnown = true;
    }
    connection.SetCallback(Continue, &progress);
    const DownloadOutcome outcome = Download(connection, request, path, connections, partial, &progress);
    connection.Close();
    return outcome;
}
