#pragma once
#include "download_queue.h"

// Called repeatedly while the transfer runs. Returns false to stop.
typedef bool (*HttpProgress)(void* context, const TransferProgress& progress);

struct FileRequest
{
    const char* url;
    const char* headers;    // NULL for none
    const ByteRange* range; // NULL for the whole file
};

// Downloads a file, or a range of it as if it were the file, and follows redirects. If partial is present, the file
// exists and only its missing parts are requested. After a failure, partial is
// present if another call can continue. Otherwise the file is deleted. Uses one
// connection if the server cannot send parts of the file. Only one thread at a
// time can call this function.
DownloadOutcome HttpDownload(const FileRequest& request, const char* path, DWORD connections, PartialFile* partial,
    HttpProgress progress, void* context);
