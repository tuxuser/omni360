#include "queue_storage.h"
#include "raised_priority.h"
#include "download_queue.h"
#include <string.h>

#define DIRECTORY "BgDlHdd:\\Download"
static const char QUEUE_PATH[] = DIRECTORY "\\queue.dat";
static const char NEW_QUEUE_PATH[] = DIRECTORY "\\queue.new";

static BYTE g_queueData[SAVED_QUEUE_CAPACITY];

// Returns a Win32 error.
static DWORD ReadWholeFile(const char* path, void* buffer, DWORD capacity, DWORD* size)
{
    HANDLE file = CreateFile(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return GetLastError();
    DWORD error = ERROR_SUCCESS;
    if (GetFileSize(file, NULL) > capacity)
        error = ERROR_INSUFFICIENT_BUFFER;
    else if (!ReadFile(file, buffer, capacity, size, NULL))
        error = GetLastError();
    CloseHandle(file);
    return error;
}

static QueueLoadResult LoadFrom(const char* path, bool* absent)
{
    DWORD size = 0;
    const DWORD error = ReadWholeFile(path, g_queueData, sizeof g_queueData, &size);
    *absent = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    if (error == ERROR_SHARING_VIOLATION)
        return QUEUE_BUSY;
    return error == ERROR_SUCCESS && RestoreQueue(g_queueData, size) ? QUEUE_LOADED : QUEUE_DAMAGED;
}

static bool UseNewQueueFile()
{
    return (DeleteFile(QUEUE_PATH) || GetLastError() == ERROR_FILE_NOT_FOUND) && MoveFile(NEW_QUEUE_PATH, QUEUE_PATH);
}

QueueLoadResult LoadQueueFile()
{
    RaisedPriority priority;
    CreateDirectory(DIRECTORY, NULL); // Fails if it exists.
    bool absent, newAbsent;
    QueueLoadResult result = LoadFrom(QUEUE_PATH, &absent);
    if (result != QUEUE_DAMAGED)
        return result;
    // The new file is complete if the old file is absent.
    result = LoadFrom(NEW_QUEUE_PATH, &newAbsent);
    if (result == QUEUE_LOADED)
        UseNewQueueFile(); // The next save overwrites the new file.
    if (result != QUEUE_DAMAGED)
        return result;
    StartEmptyQueue();
    return absent && newAbsent ? QUEUE_LOADED : QUEUE_DAMAGED;
}

static bool WriteNewQueueFile(DWORD size)
{
    HANDLE file = CreateFile(NEW_QUEUE_PATH, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD count = 0;
    const bool written = WriteFile(file, g_queueData, size, &count, NULL) && count == size && FlushFileBuffers(file);
    CloseHandle(file);
    return written;
}

bool SaveQueueFile()
{
    QueueSnapshot snapshot;
    if (!SaveQueue(g_queueData, &snapshot))
        return true;
    RaisedPriority priority;
    if (!WriteNewQueueFile(snapshot.size) || !UseNewQueueFile())
        return false;
    ConfirmSaved(snapshot);
    return true;
}
