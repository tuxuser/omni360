#pragma once
#include <xtl.h>
#include "include/background_download.h"

static const DWORD RETRY_INTERVAL_MS = 30 * 1000;
// Network failures have no limit. Other temporary failures can be permanent.
static const DWORD MAX_ATTEMPTS = 5;

extern const BGDL_API g_queueApi;

// The download was paused or removed. Clients never see it.
static const BGDL_FAILURE BGDL_FAILURE_CANCELED = (BGDL_FAILURE)(BGDL_FAILURE_FILE + 1);

struct DownloadOutcome
{
    BGDL_FAILURE failure;
    DWORD detail;
};

struct ByteRange
{
    ULONGLONG begin;
    ULONGLONG end; // Behind the last byte
};

static const DWORD VALIDATOR_CAPACITY = 256;

// Describes the file of an interrupted transfer that can continue.
struct PartialFile
{
    bool present; // The other fields are valid.
    ULONGLONG size;
    char validator[VALIDATOR_CAPACITY]; // Identifies the version of the file on the server
    ByteRange missing[BGDL_MAX_CONNECTIONS]; // Some can be empty.
};

struct TransferProgress
{
    ULONGLONG received;
    const ULONGLONG* total; // NULL if unknown
    // Describes what is safely on the disk, if that has changed. Otherwise NULL.
    const PartialFile* checkpoint;
};

struct DownloadJob
{
    BGDL_ID id;
    bool isRetry;
    DWORD connections;
    PartialFile partial;
    char path[BGDL_PATH_CAPACITY];
    char url[BGDL_URL_CAPACITY];
    char headers[BGDL_HEADERS_CAPACITY]; // Empty for none
    bool hasRange;
    ByteRange range; // Valid if hasRange
    WCHAR name[BGDL_NAME_CAPACITY];
};

void InitializeQueue();

// The following functions are for the thread that downloads.

// The queue accepts requests after one of the next two calls.
void StartEmptyQueue();
// Restores the unfinished downloads. Returns false if the data is invalid.
bool RestoreQueue(const BYTE* data, DWORD size);

static const DWORD SAVED_QUEUE_CAPACITY = 128 * 1024;
struct QueueSnapshot
{
    DWORD size;
    DWORD revision;
};
// Returns false if everything is saved.
bool SaveQueue(BYTE (&data)[SAVED_QUEUE_CAPACITY], QueueSnapshot* snapshot);
void ConfirmSaved(const QueueSnapshot& snapshot);

bool StartNextDownload(DWORD tickCount, DownloadJob* job);
// Returns false if the download must stop.
bool ReportProgress(BGDL_ID id, const TransferProgress& progress, DWORD tickCount);
// Records the partial file from which the running download can continue after a
// restart of the console. Returns false if nothing changed.
bool StoreCheckpoint(BGDL_ID id, const PartialFile& partial);
// Returns false if the download was removed before it was complete. Otherwise,
// *state is its new state. The next attempt receives the partial file unless
// the state is finished.
bool EndDownload(BGDL_ID id, const DownloadOutcome& outcome, const PartialFile& partial, DWORD tickCount, BGDL_STATE* state);
// Returns true if the download has another part that is complete or failed.
bool HasOtherFinishedPart(BGDL_ID id);
// Returns true if the download has another part that is not complete. It can have failed.
bool HasOtherIncompletePart(BGDL_ID id);
// Provides the path of a removed download that can have a partial file.
bool TakeFileToDelete(char (&path)[BGDL_PATH_CAPACITY]);

// Copies an unfinished download for the Active Downloads view. The running one
// has index 0. *count receives the number of unfinished downloads.
bool GetOpenDownload(DWORD index, BGDL_ITEM* item, DWORD* count);
