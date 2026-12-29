#pragma once
#include <xtl.h>

enum QueueLoadResult
{
    QUEUE_LOADED, // The queue is empty if there is no file.
    QUEUE_DAMAGED, // The queue is empty.
    QUEUE_BUSY // Another program uses the file. The queue is not ready.
};
QueueLoadResult LoadQueueFile();
// Returns whether the file is up to date. The next call tries again after a failure.
bool SaveQueueFile();
