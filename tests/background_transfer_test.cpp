// Host-only tests of the transfers through the background downloader.
// g++ -Wall -Wextra -Wno-int-to-pointer-cast -Itests/fake tests/background_transfer_test.cpp src/BackgroundTransfer.cpp -o background-transfer-test
#include "../src/BackgroundTransfer.h"
#include <map>
#include <string>
#include <vector>

static int g_failures = 0;
#define CHECK(x) ((x) ? (void)0 : (void)(printf("%d: %s\n", __LINE__, #x), ++g_failures))

struct FakeItem
{
    BGDL_ITEM info;
    std::string url, headers;
    BGDL_RANGE range;
    bool hasRange;
};

static std::vector<FakeItem> g_items;
static std::map<std::string, ULONGLONG> g_files; // with the drive names of the app
static BGDL_ID g_nextId = 1;
static bool g_loaded = true, g_helper = false;
static DWORD g_addError = ERROR_SUCCESS;
static size_t g_capacity = 32;
static int g_sleeps = 0;
static void (*g_onSleep)() = NULL;

static std::string AppPath(const std::string &path)
{
    return path.compare(0, 4, "Hdd:") == 0 ? "Hdd1:" + path.substr(4) : path;
}
static FakeItem *Find(BGDL_ID id)
{
    for (size_t i = 0; i < g_items.size(); ++i)
        if (g_items[i].info.id == id)
            return &g_items[i];
    return NULL;
}
static DWORD Add(const BGDL_REQUEST *request, BGDL_ID *id)
{
    if (g_addError != ERROR_SUCCESS)
        return g_addError;
    for (size_t i = 0; i < g_items.size(); ++i)
        if (!BGDL_IS_FINISHED(g_items[i].info.state) && strcasecmp(g_items[i].info.path, request->path) == 0)
        {
            *id = g_items[i].info.id;
            return ERROR_ALREADY_EXISTS;
        }
    for (size_t i = 0; g_items.size() >= g_capacity && i < g_items.size(); ++i)
        if (BGDL_IS_FINISHED(g_items[i].info.state))
            g_items.erase(g_items.begin() + i--);
    if (g_items.size() >= g_capacity)
        return ERROR_NOT_ENOUGH_QUOTA;
    FakeItem item;
    memset(&item.info, 0, sizeof(item.info));
    item.info.id = g_nextId++;
    item.url = request->url;
    item.headers = request->headers ? request->headers : "";
    item.hasRange = request->range != NULL;
    if (request->range)
        item.range = *request->range;
    snprintf(item.info.path, sizeof(item.info.path), "%s", request->path);
    wcsncpy(item.info.name, request->name, BGDL_NAME_CAPACITY - 1);
    g_items.push_back(item);
    *id = item.info.id;
    return ERROR_SUCCESS;
}
static DWORD Remove(BGDL_ID id)
{
    for (size_t i = 0; i < g_items.size(); ++i)
        if (g_items[i].info.id == id)
        {
            g_items.erase(g_items.begin() + i);
            return ERROR_SUCCESS;
        }
    return ERROR_NOT_FOUND;
}
static DWORD Pause(BGDL_ID id)
{
    if (!Find(id))
        return ERROR_NOT_FOUND;
    Find(id)->info.state = BGDL_STATE_PAUSED;
    return ERROR_SUCCESS;
}
static DWORD Resume(BGDL_ID id)
{
    if (!Find(id) || Find(id)->info.state != BGDL_STATE_PAUSED)
        return ERROR_NOT_FOUND;
    Find(id)->info.state = BGDL_STATE_QUEUED;
    return ERROR_SUCCESS;
}
static DWORD GetItem(BGDL_ID id, BGDL_ITEM *item)
{
    if (!Find(id))
        return ERROR_NOT_FOUND;
    *item = Find(id)->info;
    return ERROR_SUCCESS;
}
static DWORD GetItems(BGDL_ITEM *items, DWORD capacity, DWORD *total)
{
    for (size_t i = 0; i < g_items.size() && i < capacity; ++i)
        items[i] = g_items[i].info;
    *total = (DWORD)g_items.size();
    return ERROR_SUCCESS;
}
static const BGDL_API g_api = { Add, Remove, Pause, Resume, NULL, GetItem, GetItems, NULL, NULL };
static const BGDL_API *GetApi(DWORD version) { return version == BGDL_API_VERSION ? &g_api : NULL; }

HMODULE GetModuleHandleA(const char *name) { return g_loaded && strcmp(name, "Omni360Guide.xex") == 0 ? (HMODULE)1 : NULL; }
void *GetProcAddress(HMODULE, LPCSTR) { return (void *)GetApi; }
BOOL GetFileAttributesExA(const char *path, int, void *data)
{
    if (!g_files.count(path))
        return FALSE;
    WIN32_FILE_ATTRIBUTE_DATA *attributes = (WIN32_FILE_ATTRIBUTE_DATA *)data;
    attributes->nFileSizeHigh = (DWORD)(g_files[path] >> 32);
    attributes->nFileSizeLow = (DWORD)g_files[path];
    return TRUE;
}
BOOL DeleteFileA(const char *path) { return g_files.erase(path) != 0; }
static bool g_renameFails = false;
BOOL MoveFileExA(const char *from, const char *to, DWORD)
{
    if (g_renameFails || !g_files.count(from))
        return FALSE;
    g_files[to] = g_files[from];
    g_files.erase(from);
    return TRUE;
}
DWORD GetLastError() { return 0; }
void Sleep(DWORD)
{
    ++g_sleeps;
    CHECK(g_sleeps < 1000);
    if (g_onSleep)
        g_onSleep();
}
extern "C" void dprintf(const char *, ...) {}
void Utf8ToWideText(const char *in, WCHAR *out, int outSize)
{
    int n = 0;
    for (; in[n] != '\0' && n < outSize - 1; ++n)
        out[n] = in[n];
    out[n] = 0;
}
bool PcHelperWouldRoute(const char *) { return g_helper; }

// Receives half of the first unfinished item for each call.
static void Work()
{
    for (size_t i = 0; i < g_items.size(); ++i)
    {
        BGDL_ITEM &item = g_items[i].info;
        if (BGDL_IS_FINISHED(item.state) || item.state == BGDL_STATE_PAUSED)
            continue;
        item.total = g_items[i].hasRange ? g_items[i].range.length : 100;
        item.totalKnown = TRUE;
        item.bytesPerSecond = 10;
        item.received += item.total / 2;
        item.state = item.received >= item.total ? BGDL_STATE_COMPLETED : BGDL_STATE_DOWNLOADING;
        g_files[AppPath(item.path) + ".part"] = item.total;
        if (item.state == BGDL_STATE_COMPLETED)
            MoveFileExA((AppPath(item.path) + ".part").c_str(), AppPath(item.path).c_str(), 0);
        return;
    }
}
static void BecomeReady()
{
    g_addError = ERROR_SUCCESS;
    g_onSleep = Work;
}
static void WorkAndEvict()
{
    Work();
    for (size_t i = 0; i < g_items.size(); ++i)
        if (g_items[i].info.state == BGDL_STATE_COMPLETED)
            g_items.erase(g_items.begin() + i--);
}
static void Clear() { g_items.clear(); }
static BGDL_FAILURE g_failure;
static DWORD g_detail;
static void Fail()
{
    g_items[0].info.state = BGDL_STATE_FAILED;
    g_items[0].info.failure = g_failure;
    g_items[0].info.failureDetail = g_detail;
}

class Job : public BackgroundJob
{
public:
    Job(BackgroundStop stop_ = BACKGROUND_CONTINUE, int after_ = 0)
        : name("Game"), done(0), total(0), calls(0), removals(0), stop(stop_), after(after_) {}
    virtual const char *Name() { return name.c_str(); }
    virtual BackgroundStop Stop() { return calls >= after ? stop : BACKGROUND_CONTINUE; }
    virtual void Progress(unsigned long long done_, unsigned long long total_, unsigned long long)
    {
        CHECK(done_ >= done);
        done = done_;
        total = total_;
        ++calls;
    }
    virtual void Removed() { ++removals; }
    std::string name;
    unsigned long long done, total;
    int calls, removals;

private:
    BackgroundStop stop;
    int after;
};

static BackgroundFile File(const char *path, ULONGLONG offset, ULONGLONG length)
{
    BackgroundFile file;
    file.url = "https://archive.org/download/a/b.zip";
    file.headers = "Authorization: x\r\n";
    file.path = path;
    file.hasRange = true;
    file.range.offset = offset;
    file.range.length = length;
    return file;
}

static void Reset()
{
    g_items.clear();
    g_files.clear();
    g_addError = ERROR_SUCCESS;
    g_capacity = 32;
    g_sleeps = 0;
    g_onSleep = Work;
}

static void TestFetch()
{
    const BackgroundFile files[] = { File("Hdd1:\\s\\P0.bin", 0, 1000), File("Hdd1:\\s\\P1.bin", 1000, 500) };
    Reset();
    Job all;
    CHECK(BackgroundFetch(files, 2, &all) == 200 && all.done == 1500 && all.total == 1500);
    CHECK(g_files["Hdd1:\\s\\P0.bin"] == 1000 && g_files["Hdd1:\\s\\P1.bin"] == 500 && g_items.empty());

    // The Guide counts the complete parts while the others download.
    Reset();
    Job oneDone(BACKGROUND_LEAVE, 3);
    CHECK(BackgroundFetch(files, 2, &oneDone) == BACKGROUND_STOPPED && g_items.size() == 2);
    CHECK(g_items[0].info.state == BGDL_STATE_COMPLETED);
    Job again(BACKGROUND_LEAVE, 1);
    CHECK(BackgroundFetch(files, 2, &again) == BACKGROUND_STOPPED && g_items.size() == 2);
    Job finish;
    CHECK(BackgroundFetch(files, 2, &finish) == 200 && g_items.empty());

    // Long names keep their end, where the names of DLC differ.
    Reset();
    Job queued(BACKGROUND_LEAVE);
    queued.name = std::string(50, 'a') + std::string(50, 'b') + " (Pack 2).zip";
    CHECK(BackgroundFetch(files, 1, &queued) == BACKGROUND_STOPPED);
    CHECK(wcscmp(g_items[0].info.name, L"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa...bbbbbbbbbbbbbbbbb (Pack 2).zip") == 0);

    // A file from an earlier run
    Reset();
    g_files["Hdd1:\\s\\P0.bin"] = 1000;
    g_files["Hdd1:\\s\\P1.bin"] = 499;
    Job rest;
    CHECK(BackgroundFetch(files, 2, &rest) == 200 && g_nextId == 7 && g_files["Hdd1:\\s\\P1.bin"] == 500);

    Reset();
    g_onSleep = WorkAndEvict;
    Job evicted;
    CHECK(BackgroundFetch(files, 2, &evicted) == 200);

    // The queue has space for one item.
    Reset();
    g_capacity = 1;
    Job waiting;
    CHECK(BackgroundFetch(files, 2, &waiting) == 200 && g_files.size() == 2);

    Reset();
    g_loaded = false;
    Job none;
    CHECK(BackgroundFetch(files, 2, &none) == BACKGROUND_UNAVAILABLE);
    g_loaded = true;
    g_addError = ERROR_INVALID_PARAMETER;
    CHECK(BackgroundFetch(files, 2, &none) == BACKGROUND_UNAVAILABLE);
    g_addError = ERROR_NOT_READY;
    CHECK(BackgroundFetch(files, 2, &none) == BACKGROUND_UNAVAILABLE && g_sleeps > 1);

    // The downloader has just started. The progress is shown once it answers.
    Reset();
    g_addError = ERROR_NOT_READY;
    g_onSleep = BecomeReady;
    Job late;
    CHECK(BackgroundFetch(files, 2, &late) == 200 && late.calls > 2);
}

static void TestStop()
{
    const BackgroundFile files[] = { File("Usb0:\\P0.bin", 0, 1000), File("Usb0:\\P1.bin", 1000, 500) };
    Reset();
    Job leave(BACKGROUND_LEAVE, 1);
    CHECK(BackgroundFetch(files, 2, &leave) == BACKGROUND_STOPPED && g_items.size() == 2);
    CHECK(g_items[0].info.state != BGDL_STATE_PAUSED);
    // The next start of the app finds the same items.
    Job again(BACKGROUND_PAUSE, 1);
    CHECK(BackgroundFetch(files, 2, &again) == BACKGROUND_STOPPED && g_items.size() == 2);
    CHECK(g_items[0].info.state == BGDL_STATE_PAUSED && g_items[1].info.state == BGDL_STATE_PAUSED);
    Job resumed;
    CHECK(BackgroundFetch(files, 2, &resumed) == 200 && g_files.size() == 2);

    Reset();
    Job remove(BACKGROUND_REMOVE, 1);
    CHECK(BackgroundFetch(files, 2, &remove) == BACKGROUND_STOPPED && g_items.empty() && remove.removals == 0);

    // The user removed the item in the Guide.
    Reset();
    g_onSleep = Clear;
    Job removed;
    CHECK(BackgroundFetch(files, 2, &removed) == BACKGROUND_REMOVED && removed.removals == 1);
}

static void TestFailure()
{
    const BackgroundFile files[] = { File("Hdd1:\\P0.bin", 0, 1000), File("Hdd1:\\P1.bin", 1000, 500) };
    Reset();
    g_onSleep = Fail;
    g_failure = BGDL_FAILURE_HTTP;
    g_detail = 403;
    Job refused;
    CHECK(BackgroundFetch(files, 2, &refused) == 403 && g_items.empty());
    g_failure = BGDL_FAILURE_TLS;
    g_detail = 54;
    CHECK(BackgroundFetch(files, 2, &refused) == -1 && g_items.empty());
}

static BackgroundStop g_stop;
static std::string g_noted, g_firstNoted;
class QueueJob : public Job
{
public:
    virtual BackgroundStop Stop() { return g_stop; }
    virtual void NoteFile(const char *path)
    {
        if (g_firstNoted.empty())
            g_firstNoted = path;
        g_noted = path;
    }
};
static unsigned long long g_shown, g_shownTotal;
static bool Shown(unsigned long long done, unsigned long long total, unsigned long long, unsigned long long)
{
    g_shown = done;
    g_shownTotal = total;
    return true;
}

static void TestDownloadFile()
{
    Reset();
    const std::string url = "https://archive.org/download/a/b.zip";
    const std::string to = "Hdd1:\\Omni360-partial\\0123456789012345678901234567890123456789AB";
    CHECK(BackgroundDownloadFile(url, NULL, NULL, to, 0, Shown) == BACKGROUND_UNAVAILABLE); // No job
    QueueJob job;
    job.name = "A game";
    BackgroundSetJob(&job);
    g_helper = true;
    CHECK(BackgroundDownloadFile(url, NULL, NULL, to, 0, Shown) == BACKGROUND_UNAVAILABLE);
    g_helper = false;
    const BGDL_RANGE range = { 10, 200 };
    CHECK(BackgroundDownloadFile(url, "A: b\r\n", &range, to, 300, Shown) == 200 && g_files.size() == 1 && g_files[to] == 200);
    CHECK(g_shown == 200 && g_shownTotal == 300 && g_noted.empty() && g_firstNoted.compare(0, 24, "Hdd1:\\Omni360-partial\\BG") == 0);

    // Stopped at the end of the app, and found again. Another range is another file.
    g_files.clear();
    g_stop = BACKGROUND_LEAVE;
    CHECK(BackgroundBytes(url, &range, to) == 0);
    CHECK(BackgroundDownloadFile(url, NULL, &range, to, 0, Shown) == BACKGROUND_STOPPED && g_noted == g_firstNoted);
    CHECK(BackgroundBytes(url, &range, to) == 0); // It has not begun.
    Work();
    CHECK(BackgroundBytes(url, &range, to) == 200 && BackgroundBytes(url, NULL, to) == 0);
    CHECK(wcscmp(g_items[0].info.name, L"A game") == 0 && g_items.size() == 1);
    Work();
    g_stop = BACKGROUND_CONTINUE;
    CHECK(BackgroundBytes(url, &range, to) == 200);
    CHECK(BackgroundDownloadFile(url, NULL, &range, to, 0, Shown) == 200 && g_files[to] == 200 && g_items.empty());

    // With a PC helper, only a download that has begun stays in the background.
    Reset();
    g_stop = BACKGROUND_LEAVE;
    CHECK(BackgroundDownloadFile(url, NULL, &range, to, 0, Shown) == BACKGROUND_STOPPED && g_items.size() == 1);
    g_helper = true;
    CHECK(!BackgroundTakes(url, &range, to));
    CHECK(BackgroundDownloadFile(url, NULL, &range, to, 0, Shown) == BACKGROUND_UNAVAILABLE && g_items.empty());
    g_helper = false;
    CHECK(BackgroundDownloadFile(url, NULL, &range, to, 0, Shown) == BACKGROUND_STOPPED);
    Work();
    g_helper = true;
    g_stop = BACKGROUND_CONTINUE;
    CHECK(BackgroundTakes(url, &range, to));
    CHECK(BackgroundDownloadFile(url, NULL, &range, to, 0, Shown) == 200 && g_files[to] == 200);
    g_helper = false;

    // A complete download is kept if it can't be renamed.
    Reset();
    g_files[g_firstNoted] = 200;
    g_renameFails = true;
    CHECK(BackgroundDownloadFile(url, NULL, &range, to, 0, Shown) == -1 && g_noted == g_firstNoted);
    g_renameFails = false;
    CHECK(BackgroundDownloadFile(url, NULL, &range, to, 0, Shown) == 200 && g_files[to] == 200 && g_sleeps == 0);

    g_onSleep = Clear;
    CHECK(BackgroundDownloadFile(url, NULL, NULL, to, 0, Shown) == BACKGROUND_REMOVED && job.removals == 1);
    BackgroundSetJob(NULL);

    Reset();
    BackgroundForget("Hdd1:\\s");
    const BackgroundFile files[] = { File("Hdd1:\\s\\P0.bin", 0, 10), File("Hdd1:\\s2\\P0.bin", 0, 10), File("Hdd1:\\s", 0, 10) };
    Job leave(BACKGROUND_LEAVE);
    CHECK(BackgroundFetch(files, 3, &leave) == BACKGROUND_STOPPED && g_items.size() == 3);
    BackgroundForget("Hdd1:\\s");
    CHECK(g_items.size() == 1 && strcmp(g_items[0].info.path, "Hdd:\\s2\\P0.bin") == 0);
}

int main()
{
    TestFetch();
    TestStop();
    TestFailure();
    TestDownloadFile();
    printf("%d failures\n", g_failures);
    return g_failures != 0;
}
