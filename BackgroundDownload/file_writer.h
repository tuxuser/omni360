#pragma once
#include "download_queue.h"

// Allocates the buffers and starts the thread for all writers once.
bool StartWriter();

// Creates a file and writes it on another thread, so that the caller can fill
// one buffer while the disk receives the other. Each stream writes its own
// position and belongs to one thread. Only one instance can exist at a time.
class FileWriter
{
public:
    FileWriter();
    ~FileWriter();
    // The streams share the buffers.
    DownloadOutcome Create(const char* path, DWORD streams);
    // Opens an existing file for writing.
    DownloadOutcome Open(const char* path, DWORD streams);
    // Writes inside the size do not extend the file, which would be slow for
    // several positions.
    DownloadOutcome SetSize(ULONGLONG size);
    // The following two functions can also return the failure of an earlier write.
    DownloadOutcome Seek(DWORD stream, ULONGLONG offset);
    DownloadOutcome Write(DWORD stream, const BYTE* data, DWORD size);
    // Gives the buffered data of the stream to the disk thread.
    DownloadOutcome Flush(DWORD stream);
    // Returns whether the first size bytes that the stream received, modulo 2^32, were written.
    // For any thread.
    static bool HasWritten(DWORD stream, DWORD size);
    // Protects the written data from a loss of power. For any thread.
    DownloadOutcome FlushDisk();
    // Requires that no other thread uses a stream. The queue can record the
    // completion only after the data is on the disk.
    DownloadOutcome Finish();

private:
    struct Stream
    {
        ULONGLONG offset; // Of the buffer in the file
        DWORD buffer;
        DWORD used;
        bool writing;
        DownloadOutcome failure; // The first one. A part of the file is missing after it.
    };

    FileWriter(const FileWriter&);
    void operator=(const FileWriter&);

    DownloadOutcome OpenFile(const char* path, DWORD mode, DWORD streams);
    BYTE* Buffer(DWORD stream) const;
    DownloadOutcome Wait(DWORD stream);

    HANDLE m_file;
    DWORD m_streamCount;
    DWORD m_bufferSize;
    Stream m_streams[BGDL_MAX_CONNECTIONS];
};
