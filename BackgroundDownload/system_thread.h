#pragma once
#include <xtl.h>

static const DWORD DOWNLOAD_PROCESSOR = 2;

// Starts a thread that a title change does not end. It uses the time that the
// title leaves free. Only the processors 2 to 5 also reserve time for it.
bool StartSystemThread(LPTHREAD_START_ROUTINE routine, DWORD processor);
