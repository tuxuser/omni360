// Client interface of the background downloader. It downloads files while any
// title runs. Titles and plugins can call it from any thread.
//
//     const BGDL_API* api = BgdlLoad();
//     if (api)
//     {
//         BGDL_REQUEST request = { "https://example.com/a.zip", "Hdd:\\Files\\a.zip", L"Example", BGDL_MAX_CONNECTIONS };
//         BGDL_ID id;
//         DWORD error = api->Add(&request, &id);
//     }
//
// There are no callbacks, because a title change would leave them without code.
// Call GetItem to show progress. It is fast enough for every frame.
#pragma once
#include <xtl.h>
#include <string.h>

#define BGDL_API_VERSION 5

// Capacities include the terminating null character.
#define BGDL_URL_CAPACITY 2048
#define BGDL_PATH_CAPACITY 256
#define BGDL_NAME_CAPACITY 64
#define BGDL_HEADERS_CAPACITY 256
#define BGDL_QUEUE_CAPACITY 32

#define BGDL_MAX_CONNECTIONS 10

#ifdef __cplusplus
extern "C" {
#endif

// Never 0. Unfinished downloads keep their ID after a restart of the console.
typedef DWORD BGDL_ID;

typedef enum BGDL_STATE
{
    BGDL_STATE_QUEUED,
    BGDL_STATE_DOWNLOADING,
    BGDL_STATE_WAITING, // For the next attempt after a temporary failure
    BGDL_STATE_PAUSED,
    BGDL_STATE_COMPLETED,
    BGDL_STATE_FAILED
} BGDL_STATE;

#define BGDL_IS_FINISHED(state) ((state) >= BGDL_STATE_COMPLETED)

typedef enum BGDL_FAILURE
{
    BGDL_FAILURE_NONE,
    BGDL_FAILURE_URL,
    BGDL_FAILURE_NETWORK,    // failureDetail is a Winsock error.
    BGDL_FAILURE_TLS,        // failureDetail is a BearSSL error, for example 54 for an expired certificate.
    BGDL_FAILURE_HTTP,       // failureDetail is the HTTP status.
    BGDL_FAILURE_PROTOCOL,   // The server sent an invalid HTTP response.
    BGDL_FAILURE_REDIRECT,   // Too many redirects, or a redirect from https to http
    BGDL_FAILURE_INCOMPLETE, // The connection closed too early.
    BGDL_FAILURE_FILE        // failureDetail is a Win32 error, for example ERROR_ALREADY_EXISTS.
} BGDL_FAILURE;

typedef struct BGDL_RANGE
{
    ULONGLONG offset;
    ULONGLONG length; // Not 0
} BGDL_RANGE;

typedef struct BGDL_REQUEST
{
    const char* url;   // http or https
    // "Hdd:\..." or "Usb0:\..." to "Usb2:\...". Missing directories are created.
    // NULL selects Hdd:\Download and the file name from the URL.
    const char* path;
    // Shown to the user and truncated if too long. NULL selects the file name.
    // Files with the same name and directory are the parts of one download for the user.
    const WCHAR* name;
    // From 1 to BGDL_MAX_CONNECTIONS. Use 1 for a server in the local network and
    // the maximum for the internet. Small files and servers that cannot send
    // parts of a file use one connection in any case.
    DWORD connections;
    // More HTTP headers, for example "Authorization: x\r\n". Each ends with "\r\n".
    // NULL for none. A redirect to a host outside the domain of the URL does not
    // receive them. They are stored on the hard disk until the download ends.
    const char* headers;
    // Saves only this part of the file on the server. NULL selects the whole file.
    // Fails with BGDL_FAILURE_PROTOCOL if the server cannot send the part.
    const BGDL_RANGE* range;
} BGDL_REQUEST;

typedef struct BGDL_ITEM
{
    BGDL_ID id;
    BGDL_STATE state;
    BGDL_FAILURE failure; // Reason of the last failure. Valid if FAILED or WAITING
    DWORD failureDetail;
    ULONGLONG received;
    ULONGLONG total;      // Valid if totalKnown
    BOOL totalKnown;
    DWORD bytesPerSecond; // Over the last two seconds. 0 unless DOWNLOADING
    WCHAR name[BGDL_NAME_CAPACITY];
    char path[BGDL_PATH_CAPACITY];
} BGDL_ITEM;

// TRUE if the items are parts of one download, see BGDL_REQUEST.
static __inline BOOL BgdlIsSameDownload(const BGDL_ITEM* a, const BGDL_ITEM* b)
{
    const char* const end = strrchr(a->path, '\\');
    const size_t length = end ? end - a->path + 1 : 0;
    return _strnicmp(a->path, b->path, length) == 0 && !strchr(b->path + length, '\\') && wcscmp(a->name, b->name) == 0;
}

typedef struct BGDL_QUEUE
{
    BOOL paused;
    DWORD changeCount; // Differs after an item was added, removed or changed its state or place
} BGDL_QUEUE;

// All functions return a Win32 error code. They do not wait for the network or
// the disk. Functions with an ID fail with ERROR_NOT_FOUND if the item does not
// exist or if its state does not permit the call.
typedef struct BGDL_API
{
    // Adds a download to the end of the queue. id can be NULL. Fails with
    // ERROR_INVALID_PARAMETER   invalid URL, path, number of connections, headers or range
    // ERROR_ALREADY_EXISTS      an unfinished download has this path. *id is its ID.
    // ERROR_NOT_ENOUGH_QUOTA    BGDL_QUEUE_CAPACITY downloads are unfinished.
    // ERROR_NOT_READY           the downloader is still starting. Try again later.
    DWORD (*Add)(const BGDL_REQUEST* request, BGDL_ID* id);

    // Removes an item from the queue. The file of a completed download remains. An
    // unfinished download stops, and its partial file is deleted.
    DWORD (*Remove)(BGDL_ID id);

    // Stops an unfinished download until Resume. It keeps its place in the queue.
    // It also keeps the received data, if the server can send parts of the file.
    DWORD (*Pause)(BGDL_ID id);
    DWORD (*Resume)(BGDL_ID id);

    // Downloads a queued, waiting or paused item after the running one.
    DWORD (*MakeNext)(BGDL_ID id);

    DWORD (*GetItem)(BGDL_ID id, BGDL_ITEM* item);

    // Copies up to capacity items in the order of the queue. *total receives the
    // number of items in the queue. Finished items remain until Remove, until Add
    // needs the space or until the console restarts.
    DWORD (*GetItems)(BGDL_ITEM* items, DWORD capacity, DWORD* total);

    // While the queue is paused, no download runs. The pause also remains after a
    // restart of the console. Fails with ERROR_NOT_READY.
    DWORD (*SetQueuePaused)(BOOL paused);
    DWORD (*GetQueue)(BGDL_QUEUE* queue);
} BGDL_API;

// The only export of a module that contains the downloader. Returns NULL if the
// downloader does not run or has another version of the interface.
typedef const BGDL_API* (*BGDL_GET_API)(DWORD version);
#define BGDL_ORDINAL_GET_API 100

// Returns NULL if the module is not loaded or does not provide this interface.
static __inline const BGDL_API* BgdlLoadFrom(const char* moduleName)
{
    HMODULE module = GetModuleHandleA(moduleName);
    BGDL_GET_API getApi = module ? (BGDL_GET_API)GetProcAddress(module, (LPCSTR)BGDL_ORDINAL_GET_API) : NULL;
    return getApi ? getApi(BGDL_API_VERSION) : NULL;
}

// Finds the downloader in the modules that are known to contain it. The result
// remains valid until the console restarts.
static __inline const BGDL_API* BgdlLoad(void)
{
    const BGDL_API* api = BgdlLoadFrom("BackgroundDownload.xex");
    return api ? api : BgdlLoadFrom("Omni360Guide.xex");
}

#ifdef __cplusplus
}
#endif
