#pragma once
#include "file_writer.h"
#include "http_client.h"
#include "http_connection.h"

extern DWORD g_checkpointInterval; // Milliseconds. Only the tests change it.

// Saves the missing parts of a file through several connections. The server has
// sent the headers of the response to a request for the file from the first
// missing byte to the end on the first connection, which continues to read that
// response. The other connections take parts from the end of the file. If the
// server refuses them, the first connection reads their parts too. Updates the
// missing parts. Calls progress only on the thread of the caller.
DownloadOutcome TransferParts(HttpConnection& first, const Source& source, const Response& response, DWORD connections,
    FileWriter& file, PartialFile* partial, HttpProgress progress, void* context);
