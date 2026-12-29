#include "BackgroundTransfer.h"
#include "OutputConsole.h"
#include "PcHelper.h"

#include <stdlib.h>
#include <vector>

void Utf8ToWideText(const char *in, WCHAR *out, int outSize); // GameListUI.h, which the host tests can't include

#define POLL_MS       100
#define READY_WAIT_MS 5000 // the downloader reads its saved queue when the plugin starts

static __declspec(thread) BackgroundJob *t_job = NULL;

bool BackgroundAvailable() { return BgdlLoad() != NULL; }

// The downloader's name for a path of the app's.
static std::string DownloaderPath(const std::string &path)
{
    return _strnicmp(path.c_str(), "Hdd1:", 5) == 0 ? "Hdd:" + path.substr(5) : path;
}

static bool FileExists(const std::string &path, unsigned long long *size)
{
    WIN32_FILE_ATTRIBUTE_DATA attributes;
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &attributes))
        return false;
    *size = ((unsigned long long)attributes.nFileSizeHigh << 32) | attributes.nFileSizeLow;
    return true;
}

// The downloader renames a file to its path once it's whole.
static bool IsComplete(const BackgroundFile &file, unsigned long long *size)
{
    return FileExists(file.path, size) && (!file.hasRange || *size == file.range.length);
}

static DWORD AddFile(const BGDL_API *api, const BackgroundFile &file, const char *jobName, BGDL_ID *id)
{
    WCHAR name[256];
    Utf8ToWideText(jobName, name, ARRAYSIZE(name));
    // The names of a game's DLC can differ only at the end.
    const size_t length = wcslen(name), half = (BGDL_NAME_CAPACITY - 4) / 2;
    if (length >= BGDL_NAME_CAPACITY)
    {
        wmemcpy(name + half, L"...", 3);
        wmemmove(name + half + 3, name + length - half, half + 1);
    }

    const std::string path = DownloaderPath(file.path);
    const BGDL_REQUEST request = { file.url.c_str(), path.c_str(), name, BGDL_MAX_CONNECTIONS,
                                   file.headers.empty() ? NULL : file.headers.c_str(),
                                   file.hasRange ? &file.range : NULL };
    const DWORD error = api->Add(&request, id);
    if (error != ERROR_ALREADY_EXISTS)
        return error;
    api->Resume(*id); // paused by an earlier run, perhaps
    return ERROR_SUCCESS;
}

struct Transfer
{
    Transfer() : added(false), done(false), id(0), received(0), total(0) {}
    bool added, done;
    BGDL_ID id; // valid if added
    unsigned long long received, total;
};

// Complete files stay on the drive.
static void RemoveAll(const BackgroundFile *files, int count)
{
    for (int i = 0; i < count; ++i)
        BackgroundForget(files[i].path.c_str());
}

int BackgroundFetch(const BackgroundFile *files, int count, BackgroundJob *job)
{
    const BGDL_API *const api = BgdlLoad();
    if (api == NULL)
        return BACKGROUND_UNAVAILABLE;

    std::vector<Transfer> transfers(count);
    for (int i = 0; i < count; ++i)
    {
        unsigned long long size = 0;
        transfers[i].total = files[i].hasRange ? files[i].range.length : 0;
        if (IsComplete(files[i], &size))
        {
            transfers[i].done = true;
            transfers[i].received = transfers[i].total = size;
        }
        else
            DeleteFileA(files[i].path.c_str()); // the downloader doesn't replace files
    }

    int notReady = 0;
    for (;;)
    {
        unsigned long long received = 0, total = 0, rate = 0;
        bool allDone = true, allKnown = true, ready = true;
        for (int i = 0; i < count; ++i)
        {
            Transfer &t = transfers[i];
            if (!t.done && !t.added)
            {
                const DWORD error = AddFile(api, files[i], job->Name(), &t.id);
                t.added = error == ERROR_SUCCESS;
                const bool wait = error == ERROR_NOT_ENOUGH_QUOTA ||
                                  (error == ERROR_NOT_READY && notReady++ < READY_WAIT_MS / POLL_MS);
                if (!t.added && !wait)
                {
                    dprintf("[background] the downloader refused %s (error %lu)\n", files[i].path.c_str(),
                            (unsigned long)error);
                    RemoveAll(files, count);
                    return BACKGROUND_UNAVAILABLE;
                }
                if (error == ERROR_NOT_READY)
                {
                    allDone = ready = false;
                    break;
                }
            }
            if (!t.done && t.added)
            {
                BGDL_ITEM item;
                if (api->GetItem(t.id, &item) != ERROR_SUCCESS)
                {
                    // A finished item also leaves the list to make room.
                    unsigned long long size = 0;
                    if (!IsComplete(files[i], &size))
                    {
                        dprintf("[background] %s was removed in the Guide\n", files[i].path.c_str());
                        RemoveAll(files, count);
                        job->Removed();
                        return BACKGROUND_REMOVED;
                    }
                    t.done = true;
                    t.received = t.total = size;
                }
                else if (item.state == BGDL_STATE_FAILED)
                {
                    dprintf("[background] %s failed (reason %d, detail %lu)\n", files[i].path.c_str(),
                            (int)item.failure, (unsigned long)item.failureDetail);
                    RemoveAll(files, count);
                    return item.failure == BGDL_FAILURE_HTTP ? (int)item.failureDetail : -1;
                }
                else
                {
                    t.received = item.received;
                    if (item.totalKnown)
                        t.total = item.total;
                    rate += item.bytesPerSecond;
                    t.done = item.state == BGDL_STATE_COMPLETED;
                }
            }
            allDone = allDone && t.done;
            allKnown = allKnown && t.total > 0;
            received += t.received;
            total += t.total;
        }
        if (ready)
            job->Progress(received, allKnown ? total : 0, rate);
        if (allDone)
        {
            // Not before: the Guide shows the files as one download.
            RemoveAll(files, count);
            return 200;
        }

        const BackgroundStop stop = job->Stop();
        if (stop != BACKGROUND_CONTINUE)
        {
            if (stop == BACKGROUND_REMOVE)
                RemoveAll(files, count);
            for (int i = 0; stop == BACKGROUND_PAUSE && i < count; ++i)
                if (transfers[i].added && !transfers[i].done)
                    api->Pause(transfers[i].id);
            return BACKGROUND_STOPPED;
        }
        Sleep(POLL_MS);
    }
}

void BackgroundForget(const char *path)
{
    const BGDL_API *const api = BgdlLoad();
    if (api == NULL || path[0] == '\0')
        return;
    BGDL_ITEM *items = (BGDL_ITEM *)malloc(BGDL_QUEUE_CAPACITY * sizeof(BGDL_ITEM));
    if (items == NULL)
        return;
    const std::string own = DownloaderPath(path);
    DWORD total = 0;
    api->GetItems(items, BGDL_QUEUE_CAPACITY, &total);
    for (DWORD i = 0; i < total && i < BGDL_QUEUE_CAPACITY; ++i)
    {
        const char after = _strnicmp(items[i].path, own.c_str(), own.size()) == 0 ? items[i].path[own.size()] : 'x';
        if (after == '\0' || after == '\\')
            api->Remove(items[i].id);
    }
    free(items);
}

void BackgroundSetJob(BackgroundJob *job) { t_job = job; }

static unsigned long long Hash(unsigned long long hash, const void *data, size_t size) // FNV-1a
{
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ ((const unsigned char *)data)[i]) * 1099511628211ULL;
    return hash;
}

// Beside the file it becomes, and named for what it holds: a DLC package's own
// name has the 42 characters FATX allows, and the downloader adds ".part".
static std::string BackgroundPath(const std::string &url, const BGDL_RANGE *range, const std::string &path)
{
    unsigned long long hash = Hash(14695981039346656037ULL, url.data(), url.size());
    if (range != NULL)
        hash = Hash(hash, range, sizeof(*range));

    char name[32];
    _snprintf(name, sizeof(name), "BG%08lX%08lX.bin", (unsigned long)(hash >> 32), (unsigned long)(hash & 0xFFFFFFFF));
    name[sizeof(name) - 1] = '\0';
    return path.substr(0, path.find_last_of('\\') + 1) + name;
}

// The thread's job, with its progress going to a DownloadProgressFn.
class FileJob : public BackgroundJob
{
public:
    FileJob(BackgroundJob *job_, unsigned long long total_, DownloadProgressFn progress_)
        : job(job_), wholeTotal(total_), progress(progress_)
    {
    }
    virtual const char *Name() { return job->Name(); }
    virtual BackgroundStop Stop() { return job->Stop(); }
    virtual void Removed() { job->Removed(); }
    virtual void Progress(unsigned long long done, unsigned long long total, unsigned long long bytesPerSec)
    {
        if (wholeTotal > 0)
            total = wholeTotal;
        if (progress != NULL)
            progress(done, total, bytesPerSec, bytesPerSec > 0 && total > done ? (total - done) / bytesPerSec : 0);
    }

private:
    BackgroundJob *job;
    unsigned long long wholeTotal;
    DownloadProgressFn progress;
};

int BackgroundDownloadFile(const std::string &url, const char *headers, const BGDL_RANGE *range,
                           const std::string &path, unsigned long long progressTotal, DownloadProgressFn progress)
{
    BackgroundJob *const job = t_job;
    if (!BackgroundTakes(url, range, path))
    {
        BackgroundForget(BackgroundPath(url, range, path).c_str()); // queued by an earlier run, and not begun
        return BACKGROUND_UNAVAILABLE;
    }

    BackgroundFile file;
    file.url = url;
    file.headers = headers != NULL ? headers : "";
    file.path = BackgroundPath(url, range, path);
    file.hasRange = range != NULL;
    if (range != NULL)
        file.range = *range;

    job->NoteFile(file.path.c_str());
    FileJob fileJob(job, progressTotal, progress);
    const int status = BackgroundFetch(&file, 1, &fileJob);
    if (status == BACKGROUND_STOPPED)
        return status;
    if (status == 200 && !MoveFileExA(file.path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
    {
        dprintf("[background] couldn't rename %s (error %lu)\n", file.path.c_str(), (unsigned long)GetLastError());
        return -1; // the next try finds it complete
    }
    job->NoteFile("");
    return status;
}

unsigned long long BackgroundBytes(const std::string &url, const BGDL_RANGE *range, const std::string &path)
{
    if (!BackgroundAvailable())
        return 0;
    const std::string file = BackgroundPath(url, range, path);
    unsigned long long size = 0;
    return FileExists(file, &size) || FileExists(file + ".part", &size) ? size : 0;
}

bool BackgroundTakes(const std::string &url, const BGDL_RANGE *range, const std::string &path)
{
    return t_job != NULL && BackgroundAvailable() &&
           (!PcHelperWouldRoute(url.c_str()) || BackgroundBytes(url, range, path) > 0);
}
