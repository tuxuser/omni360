#pragma once
#include <xtl.h>
#include "background_download.h"

// All parts of a download
struct Download
{
    const BGDL_ITEM* first; // Its first item in the queue
    BGDL_STATE state;
    BGDL_FAILURE failure; // Valid if FAILED
    DWORD failureDetail;
    ULONGLONG received;
    ULONGLONG total; // Valid if totalKnown
    bool totalKnown;
    DWORD bytesPerSecond;
};

// Combines the items in the order of the queue and leaves out completed
// downloads. Returns the number of downloads.
DWORD GetDownloads(const BGDL_ITEM* items, DWORD count, Download (&downloads)[BGDL_QUEUE_CAPACITY]);

// From 0 to 1
float GetProgress(const Download& download);

static const DWORD STATUS_CAPACITY = 96;
void FormatStatus(const Download& download, WCHAR (&text)[STATUS_CAPACITY]);
