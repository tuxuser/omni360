#include "file_writer.h"
#include "raised_priority.h"
#include "system_memory.h"
#include "system_thread.h"
#include <string.h>

static const DownloadOutcome SUCCESS = { BGDL_FAILURE_NONE, 0 };
static const DWORD WRITE_PROCESSOR = 4; // Not on the core of the download thread

// Each write that extends the file moves the disk head several times, so
// small writes limit the transfer rate. The console does not load a module
// that is larger than 2 MB, so the buffers are not part of it.
static const DWORD BUFFERS_SIZE = 512 * 1024;
static BYTE* g_buffers;

// The stream owns the fields except between its g_start and g_done.
struct WriteTask
{
    HANDLE file;
    ULONGLONG offset;
    const BYTE* data;
    DWORD size;
    DWORD error;
};
static WriteTask g_tasks[BGDL_MAX_CONNECTIONS];
static volatile DWORD g_written[BGDL_MAX_CONNECTIONS]; // Modulo 2^32, by the current writer
static HANDLE g_start[BGDL_MAX_CONNECTIONS];
static HANDLE g_done[BGDL_MAX_CONNECTIONS];

static DownloadOutcome FileFailure(DWORD error)
{
    const DownloadOutcome outcome = { BGDL_FAILURE_FILE, error };
    return outcome;
}

static bool MoveTo(HANDLE file, ULONGLONG offset)
{
    LARGE_INTEGER position;
    position.QuadPart = offset;
    return SetFilePointerEx(file, position, NULL, FILE_BEGIN) != FALSE;
}

static DWORD WriteBuffer(const WriteTask& task)
{
    RaisedPriority priority;
    DWORD count = 0;
    if (!MoveTo(task.file, task.offset) || !WriteFile(task.file, task.data, task.size, &count, NULL))
        return GetLastError();
    return count == task.size ? ERROR_SUCCESS : ERROR_DISK_FULL;
}

static DWORD WINAPI RunWriter(void*)
{
    for (;;)
    {
        const DWORD stream = WaitForMultipleObjects(BGDL_MAX_CONNECTIONS, g_start, FALSE, INFINITE) - WAIT_OBJECT_0;
        g_tasks[stream].error = WriteBuffer(g_tasks[stream]);
        if (g_tasks[stream].error == ERROR_SUCCESS)
            g_written[stream] += g_tasks[stream].size;
        SetEvent(g_done[stream]);
    }
}

static bool CreateEvents(HANDLE (&events)[BGDL_MAX_CONNECTIONS])
{
    for (DWORD i = 0; i < BGDL_MAX_CONNECTIONS; ++i)
    {
        if (!events[i])
            events[i] = CreateEvent(NULL, FALSE, FALSE, NULL);
        if (!events[i])
            return false;
    }
    return true;
}

bool StartWriter()
{
    static bool started;
    if (!g_buffers)
        g_buffers = (BYTE*)AllocateSystemMemory(BUFFERS_SIZE);
    if (!g_buffers)
        return false;
    if (!started)
        started = CreateEvents(g_start) && CreateEvents(g_done) && StartSystemThread(RunWriter, WRITE_PROCESSOR);
    return started;
}

FileWriter::FileWriter() : m_file(INVALID_HANDLE_VALUE), m_streamCount(0), m_bufferSize(0)
{
    memset(m_streams, 0, sizeof m_streams);
}

FileWriter::~FileWriter()
{
    if (m_file == INVALID_HANDLE_VALUE)
        return;
    for (DWORD i = 0; i < m_streamCount; ++i)
        Wait(i);
    RaisedPriority priority;
    CloseHandle(m_file);
}

DownloadOutcome FileWriter::OpenFile(const char* path, DWORD mode, DWORD streams)
{
    if (!StartWriter())
        return FileFailure(ERROR_NOT_ENOUGH_QUOTA);
    m_streamCount = streams;
    for (DWORD i = 0; i < streams; ++i)
        g_written[i] = 0;
    // Powers of two keep the writes aligned to the clusters.
    m_bufferSize = BUFFERS_SIZE / 2;
    while (m_bufferSize * 2 * streams > BUFFERS_SIZE)
        m_bufferSize /= 2;
    RaisedPriority priority;
    m_file = CreateFile(path, GENERIC_WRITE, 0, NULL, mode, FILE_ATTRIBUTE_NORMAL, NULL);
    return m_file == INVALID_HANDLE_VALUE ? FileFailure(GetLastError()) : SUCCESS;
}

DownloadOutcome FileWriter::Create(const char* path, DWORD streams)
{
    return OpenFile(path, CREATE_NEW, streams);
}

DownloadOutcome FileWriter::Open(const char* path, DWORD streams)
{
    return OpenFile(path, OPEN_EXISTING, streams);
}

DownloadOutcome FileWriter::SetSize(ULONGLONG size)
{
    RaisedPriority priority;
    return MoveTo(m_file, size) && SetEndOfFile(m_file) ? SUCCESS : FileFailure(GetLastError());
}

BYTE* FileWriter::Buffer(DWORD stream) const
{
    return g_buffers + (stream * 2 + m_streams[stream].buffer) * m_bufferSize;
}

DownloadOutcome FileWriter::Seek(DWORD stream, ULONGLONG offset)
{
    Stream& s = m_streams[stream];
    if (s.offset + s.used == offset)
        return SUCCESS;
    const DownloadOutcome outcome = Flush(stream);
    s.offset = offset;
    return outcome;
}

DownloadOutcome FileWriter::Write(DWORD stream, const BYTE* data, DWORD size)
{
    Stream& s = m_streams[stream];
    while (size != 0)
    {
        const DWORD space = m_bufferSize - s.used;
        const DWORD count = size < space ? size : space;
        memcpy(Buffer(stream) + s.used, data, count);
        s.used += count;
        data += count;
        size -= count;
        if (count == space)
        {
            const DownloadOutcome outcome = Flush(stream);
            if (outcome.failure != BGDL_FAILURE_NONE)
                return outcome;
        }
    }
    return SUCCESS;
}

DownloadOutcome FileWriter::Flush(DWORD stream)
{
    Stream& s = m_streams[stream];
    const DownloadOutcome outcome = Wait(stream);
    if (outcome.failure != BGDL_FAILURE_NONE || s.used == 0)
        return outcome;
    WriteTask& task = g_tasks[stream];
    task.file = m_file;
    task.offset = s.offset;
    task.data = Buffer(stream);
    task.size = s.used;
    s.buffer ^= 1;
    s.offset += s.used;
    s.used = 0;
    s.writing = true;
    SetEvent(g_start[stream]);
    return SUCCESS;
}

DownloadOutcome FileWriter::Wait(DWORD stream)
{
    Stream& s = m_streams[stream];
    if (s.writing)
    {
        WaitForSingleObject(g_done[stream], INFINITE);
        s.writing = false;
        if (g_tasks[stream].error != ERROR_SUCCESS)
            s.failure = FileFailure(g_tasks[stream].error);
    }
    return s.failure;
}

bool FileWriter::HasWritten(DWORD stream, DWORD size)
{
    return (LONG)(g_written[stream] - size) >= 0;
}

DownloadOutcome FileWriter::FlushDisk()
{
    RaisedPriority priority;
    return FlushFileBuffers(m_file) ? SUCCESS : FileFailure(GetLastError());
}

DownloadOutcome FileWriter::Finish()
{
    for (DWORD i = 0; i < m_streamCount; ++i)
    {
        DownloadOutcome outcome = Flush(i);
        if (outcome.failure == BGDL_FAILURE_NONE)
            outcome = Wait(i);
        if (outcome.failure != BGDL_FAILURE_NONE)
            return outcome;
    }
    return FlushDisk();
}
