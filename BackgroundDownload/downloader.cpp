#include "include/background_download_host.h"
#include "ack_pacing.h"
#include "raised_priority.h"
#include "download_queue.h"
#include "download_view.h"
#include "file_writer.h"
#include "http_client.h"
#include "net_stream.h"
#include "packet_pool.h"
#include "queue_storage.h"
#include "system_memory.h"
#include "system_thread.h"
#include "url.h"
#include <stdio.h>

struct ANSI_STRING
{
    USHORT length;
    USHORT maximumLength;
    const char* buffer;
};

extern "C"
{
    void RtlInitAnsiString(ANSI_STRING* string, const char* text);
    LONG ObCreateSymbolicLink(const ANSI_STRING* link, const ANSI_STRING* device);
    LONG XexGetModuleHandle(const char* name, HMODULE* module);
    LONG XexGetProcedureAddress(HMODULE module, DWORD ordinal, void* address);
    LONG XexLoadImage(const char* name, DWORD flags, DWORD minimumVersion, HMODULE* module);
    LONG ExCreateThread(HANDLE* thread, DWORD stackSize, DWORD* threadId, void* apiStartup,
        LPTHREAD_START_ROUTINE start, void* parameter, DWORD flags);
    LONG KeSetPriorityThread(void* thread, LONG priority);
    LONG KeSetBasePriorityThread(void* thread, LONG increment);
    BOOLEAN KeSetDisableBoostThread(void* thread, DWORD disable);
    void* ExAllocatePoolTypeWithTag(DWORD size, DWORD tag, DWORD type);
    void XapiThreadStartup(LPTHREAD_START_ROUTINE start, void* parameter);
}

typedef void (*NotifyQueueUI)(DWORD type, DWORD userIndex, ULONGLONG areas, const WCHAR* text, void* parameter);

static const DWORD SYSTEM_THREAD = 2; // Survives a title change.
// The kernel considers most system priorities, such as 2 to 9 and 18, only
// during about 1 ms of each frame. It considers these two at all times.
static const BYTE PRIORITY_BELOW_TITLE = 1;
static const LONG PRIORITY_ABOVE_TITLE = 20; // Title threads reach 17.
static const DWORD STACK_SIZE = 32 * 1024; // The TLS handshake uses 12 KB.

static NotifyQueueUI g_notifyQueueUI;
static volatile bool g_started;

static void Notify(const WCHAR* format, ...)
{
    WCHAR text[96];
    va_list arguments;
    va_start(arguments, format);
    _vsnwprintf_s(text, _TRUNCATE, format, arguments);
    va_end(arguments);
    g_notifyQueueUI(14, 0xFF, 1, text, NULL);
}

#define DOWNLOAD_DIRECTORY "\\Device\\Harddisk0\\Partition1\\Download\\"

static LONG LoadImageHook(const char* name, DWORD flags, DWORD minimumVersion, HMODULE* module)
{
    if (!name || _stricmp(name, "Guide.MP.Download.xex") != 0)
        return XexLoadImage(name, flags, minimumVersion, module);
    // Xbox Live supplied this module, so the console has no copy of it. The
    // file from Microsoft also works.
    const LONG status = XexLoadImage(DOWNLOAD_DIRECTORY "GuideDownloadView.xex", flags, minimumVersion, module);
    if (status >= 0)
        return status;
    return XexLoadImage(DOWNLOAD_DIRECTORY "Guide.MP.Download.xex", flags, minimumVersion, module);
}

// The inline assembler does not accept these instructions. The address is in r3.
static __declspec(naked) __declspec(noinline) void SyncInstruction(DWORD*)
{
    __emit(0x7C00186C); // dcbst 0,r3
    __emit(0x7C0004AC); // sync
    __emit(0x7C001FAC); // icbi 0,r3
    __emit(0x7C0004AC); // sync
    __emit(0x4C00012C); // isync
    __emit(0x4E800020); // blr
}

static void* CurrentThread()
{
    void* thread;
    __asm { lwz thread, 256(r13) }
    return thread;
}

static void WriteInstruction(DWORD* address, DWORD instruction)
{
    *address = instruction;
    SyncInstruction(address);
}

static void WriteJump(DWORD* address, void* target)
{
    const DWORD value = (DWORD)target;
    WriteInstruction(address, 0x3D600000 | value >> 16);        // lis r11
    WriteInstruction(address + 1, 0x616B0000 | (value & 0xFFFF)); // ori r11,r11
    WriteInstruction(address + 2, 0x7D6903A6);                  // mtctr r11
    WriteInstruction(address + 3, 0x4E800420);                  // bctr
}

static bool HasJump(const DWORD* address)
{
    return address[0] >> 16 == 0x3D60 && address[2] == 0x7D6903A6 && address[3] == 0x4E800420;
}

static bool PatchXam(HMODULE xam)
{
    // Addresses in xam 17559. The call must match before anything is written.
    DWORD* const loadImageCall = (DWORD*)0x816BCDC8;
    DWORD* const loadImageImport = (DWORD*)0x81A722B4;
    if (*loadImageCall != 0x483B54ED || loadImageImport[2] != 0x7D6903A6 || loadImageImport[3] != 0x4E800420)
        return false;

    struct { DWORD ordinal; void* replacement; DWORD* address; } functions[] =
    {
        { 2502, GetActiveItem },
        { 2503, GetItems },
        { 2504, RemoveAllItems },
        { 2506, RemoveItem },
        { 2507, MakeFirst },
        { 2517, GetItemHistoryStatus },
        { 2522, GetUnexpectedChangeCount },
        { 2523, IsItemForThisConsole },
    };
    for (int i = 0; i < ARRAYSIZE(functions); ++i)
        // A jump comes from another module that contains the downloader.
        if (XexGetProcedureAddress(xam, functions[i].ordinal, &functions[i].address) < 0 || HasJump(functions[i].address))
            return false;
    for (int i = 0; i < ARRAYSIZE(functions); ++i)
        WriteJump(functions[i].address, functions[i].replacement);
    WriteJump(loadImageImport, LoadImageHook);
    return true;
}

// Opens the Active Downloads view from the Guide menu for profiles without an
// Xbox Live membership. hud.xex stays loaded once the console has started.
static void PatchGuideMenu()
{
    static bool done;
    HMODULE hud;
    if (done || XexGetModuleHandle("hud.xex", &hud) < 0)
        return;
    done = true;
    DWORD* const membershipCheck = (DWORD*)0x913E67DC; // In hud 17559
    if (*membershipCheck == 0x48002465)
        WriteInstruction(membershipCheck, 0x38600001); // li r3,1
}

// Titles use their own drive names, so the drives have other names here.
struct Drive
{
    const char* publicName;
    const char* name;
    const char* link;
    const char* device;
};
static const Drive DRIVES[] =
{
    { "Hdd:", "BgDlHdd:", "\\System??\\BgDlHdd:", "\\Device\\Harddisk0\\Partition1" },
    { "Usb0:", "BgDlUsb0:", "\\System??\\BgDlUsb0:", "\\Device\\Mass0" },
    { "Usb1:", "BgDlUsb1:", "\\System??\\BgDlUsb1:", "\\Device\\Mass1" },
    { "Usb2:", "BgDlUsb2:", "\\System??\\BgDlUsb2:", "\\Device\\Mass2" },
};

static const DWORD LOCAL_PATH_CAPACITY = BGDL_PATH_CAPACITY + 16;

static void LinkDrives()
{
    for (int i = 0; i < ARRAYSIZE(DRIVES); ++i)
    {
        ANSI_STRING link;
        ANSI_STRING device;
        RtlInitAnsiString(&link, DRIVES[i].link);
        RtlInitAnsiString(&device, DRIVES[i].device);
        ObCreateSymbolicLink(&link, &device);
    }
}

// The queue accepts only paths with one of the public drive names.
static void MakeLocalPath(const char* path, char (&local)[LOCAL_PATH_CAPACITY])
{
    local[0] = 0;
    for (int i = 0; i < ARRAYSIZE(DRIVES); ++i)
    {
        const size_t length = strlen(DRIVES[i].publicName);
        if (_strnicmp(path, DRIVES[i].publicName, length) == 0)
            sprintf_s(local, "%s%s", DRIVES[i].name, path + length);
    }
}

static void CreateParentDirectories(const char* local)
{
    char directory[LOCAL_PATH_CAPACITY];
    strcpy_s(directory, local);
    char* separator = strchr(directory, '\\');
    while (separator && (separator = strchr(separator + 1, '\\')) != NULL)
    {
        *separator = 0;
        CreateDirectory(directory, NULL); // Fails if it exists.
        *separator = '\\';
    }
}

RaisedPriority::RaisedPriority()
{
    // SetThreadPriority cannot raise a system thread above title threads.
    m_previous = KeSetPriorityThread(CurrentThread(), PRIORITY_ABOVE_TITLE);
}

RaisedPriority::~RaisedPriority()
{
    KeSetPriorityThread(CurrentThread(), m_previous);
}

// Uses the processor time that the title leaves free.
static void SetPriorityBelowTitle()
{
    static const DWORD LOWEST_PRIORITY_OFFSET = 200; // In the thread object of kernel 17559
    static const LONG LOWEST_INCREMENT = -16;
    BYTE* const thread = (BYTE*)CurrentThread();
    // The kernel does not accept a base priority below this limit.
    thread[LOWEST_PRIORITY_OFFSET] = PRIORITY_BELOW_TITLE;
    KeSetBasePriorityThread(thread, LOWEST_INCREMENT);
    // The end of a wait must not raise the thread to one of the limited priorities.
    KeSetDisableBoostThread(thread, TRUE);
}

static DWORD WINAPI RunBelowTitle(void* routine)
{
    SetPriorityBelowTitle();
    return ((LPTHREAD_START_ROUTINE)routine)(NULL);
}

void* AllocateSystemMemory(DWORD size)
{
    static const DWORD TAG = 0x4267446C; // BgDl
    static const DWORD SYSTEM_POOL = 2;
    return ExAllocatePoolTypeWithTag(size, TAG, SYSTEM_POOL);
}

bool StartSystemThread(LPTHREAD_START_ROUTINE routine, DWORD processor)
{
    HANDLE thread;
    // The high byte selects the processor.
    if (ExCreateThread(&thread, STACK_SIZE, NULL, XapiThreadStartup, RunBelowTitle, routine, SYSTEM_THREAD | 1 << (24 + processor)) < 0)
        return false;
    CloseHandle(thread);
    return true;
}

static void MakePartialPath(const char* path, char (&partialPath)[LOCAL_PATH_CAPACITY])
{
    char local[LOCAL_PATH_CAPACITY];
    MakeLocalPath(path, local);
    sprintf_s(partialPath, "%s.part", local);
}

static void DeletePartialFile(const char* path)
{
    char partialPath[LOCAL_PATH_CAPACITY];
    MakePartialPath(path, partialPath);
    RaisedPriority priority;
    DeleteFile(partialPath); // It can be absent.
}

static void ServeQueue()
{
    PatchGuideMenu(); // hud.xex can load after this module.
    SaveQueueFile();
    char path[BGDL_PATH_CAPACITY];
    while (TakeFileToDelete(path))
        DeletePartialFile(path);
}

static bool OnProgress(void* context, const TransferProgress& progress)
{
    static DWORD lastServed;
    const DWORD now = GetTickCount();
    if (now - lastServed >= 1000)
    {
        lastServed = now;
        ServeQueue();
    }
    const BGDL_ID id = *(const BGDL_ID*)context;
    if (progress.checkpoint)
    {
        StoreCheckpoint(id, *progress.checkpoint);
        SaveQueueFile();
    }
    return ReportProgress(id, progress, now);
}

static DownloadOutcome Transfer(DownloadJob* job)
{
    char path[LOCAL_PATH_CAPACITY];
    char partialPath[LOCAL_PATH_CAPACITY];
    MakeLocalPath(job->path, path);
    MakePartialPath(job->path, partialPath);
    bool deletes = false;
    {
        RaisedPriority priority;
        if (GetFileAttributes(path) != (DWORD)-1)
        {
            const DownloadOutcome exists = { BGDL_FAILURE_FILE, ERROR_ALREADY_EXISTS };
            return exists;
        }
        CreateParentDirectories(path);
        WIN32_FILE_ATTRIBUTE_DATA attributes;
        if (!GetFileAttributesEx(partialPath, GetFileExInfoStandard, &attributes))
        {
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND)
            {
                // The USB drive is absent. It can return with the received data.
                const DownloadOutcome absent = { BGDL_FAILURE_FILE, error };
                return absent;
            }
            job->partial.present = false;
        }
        else
        {
            const ULONGLONG size = (ULONGLONG)attributes.nFileSizeHigh << 32 | attributes.nFileSizeLow;
            job->partial.present = job->partial.present && size == job->partial.size;
            deletes = !job->partial.present; // Remains after a restart during a transfer.
        }
    }
    // The saved state must not describe a new file.
    if (!job->partial.present && StoreCheckpoint(job->id, job->partial) && !SaveQueueFile())
    {
        const DownloadOutcome unsaved = { BGDL_FAILURE_FILE, ERROR_WRITE_FAULT };
        return unsaved;
    }
    if (deletes)
        DeletePartialFile(job->path);
    // One connection cannot use more than the original pool holds.
    // The write buffers come first, because no download is possible without them.
    const bool enlarges = job->connections > 1 && StartWriter();
    SetTotalReceiveBufferSize(ReceiveBufferSize(enlarges ? EnlargePacketPool() : ORIGINAL_PACKET_POOL_SIZE));
    // One connection to a near server is faster without the limit of the rate.
    AckPacing pacing(job->connections > 1);
    const FileRequest request = { job->url, job->headers, job->hasRange ? &job->range : NULL };
    DownloadOutcome outcome = HttpDownload(request, partialPath, job->connections, &job->partial, OnProgress, &job->id);
    if (outcome.failure == BGDL_FAILURE_NONE)
    {
        RaisedPriority priority;
        if (!MoveFile(partialPath, path))
        {
            outcome.failure = BGDL_FAILURE_FILE;
            outcome.detail = GetLastError();
            DeleteFile(partialPath);
        }
    }
    return outcome;
}

static void Download(DownloadJob* job)
{
    const WCHAR* const name = job->name;
    if (!job->isRetry && !job->partial.present && !HasOtherFinishedPart(job->id))
        Notify(L"Download started: %s", name);
    const DownloadOutcome outcome = Transfer(job);
    BGDL_STATE state;
    const bool remains = EndDownload(job->id, outcome, job->partial, GetTickCount(), &state);
    if (job->partial.present && (!remains || BGDL_IS_FINISHED(state)))
        DeletePartialFile(job->path);
    if (!remains)
        Notify(L"Download canceled: %s", name);
    else if (state == BGDL_STATE_COMPLETED)
    {
        if (!HasOtherIncompletePart(job->id))
            Notify(L"Download complete: %s", name);
    }
    else if (state == BGDL_STATE_FAILED)
        Notify(L"Download failed: %s (error %u)", name, outcome.detail);
    else if (state == BGDL_STATE_WAITING && !job->isRetry)
        Notify(L"Download interrupted: %s (error %u)", name, outcome.detail);
}

static DWORD WINAPI Run(void*)
{
    LinkDrives();
    QueueLoadResult loaded;
    while ((loaded = LoadQueueFile()) == QUEUE_BUSY)
        Sleep(250);
    if (loaded == QUEUE_DAMAGED)
        Notify(L"The saved downloads are not readable");
    static DownloadJob job;
    for (;; Sleep(250))
    {
        ServeQueue();
        if (StartNextDownload(GetTickCount(), &job))
            Download(&job);
    }
}

BOOL BgdlStart()
{
    HMODULE xam;
    if (XexGetModuleHandle("xam.xex", &xam) < 0 || XexGetProcedureAddress(xam, 656, &g_notifyQueueUI) < 0)
        return FALSE;
    InitializeQueue();
    if (!PatchXam(xam))
        return FALSE;
    g_started = true;
    StartSystemThread(Run, DOWNLOAD_PROCESSOR);
    return TRUE;
}

const BGDL_API* BgdlGetApi(DWORD version)
{
    return g_started && version == BGDL_API_VERSION ? &g_queueApi : NULL;
}
