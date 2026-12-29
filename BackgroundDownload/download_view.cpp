#include "download_view.h"
#include "download_queue.h"
#include <string.h>

static const DWORD NO_USER = 254;

// The view shows only downloads of its own user. They have no owner here, so
// they belong to the user whose view is open.
static DWORD g_viewer;

static GUID InstanceId(BGDL_ID id)
{
    const GUID instance = { id, 0x3E42, 0x4F0A, { 0x9A, 0x61, 0x20, 0x7E, 0x54, 0xC3, 0x18, 0x01 } };
    return instance;
}

static bool GetId(const BACKGROUND_DOWNLOAD_ITEM* item, BGDL_ID* id)
{
    const GUID instance = InstanceId(item->mediaInstanceId.Data1);
    *id = instance.Data1;
    return memcmp(&item->mediaInstanceId, &instance, sizeof instance) == 0;
}

static void FillItem(const BGDL_ITEM& download, BACKGROUND_DOWNLOAD_ITEM* item)
{
    memset(item, 0, sizeof *item);
    item->mediaType = 1;
    item->effectiveTitleId = 0xFFFE07D1;
    item->state = download.state == BGDL_STATE_DOWNLOADING ? 1 : 0;
    item->mediaInstanceId = InstanceId(download.id);
    memcpy(item->offerName, download.name, sizeof download.name);
    if (!download.totalKnown)
        return;
    item->size = download.total;
    item->downloadSize = download.total;
    if (download.total != 0)
        item->percent = (DWORD)(download.received * 100 / download.total);
}

// The view polls these fields. It sets no event and no completion routine.
static void Complete(XOVERLAPPED* overlapped)
{
    if (overlapped)
    {
        overlapped->dwExtendedError = ERROR_SUCCESS;
        overlapped->InternalLow = ERROR_SUCCESS;
    }
}

DWORD GetActiveItem(DWORD* userIndex, BACKGROUND_DOWNLOAD_ITEM* item)
{
    BGDL_ITEM download;
    DWORD count;
    if (GetOpenDownload(0, &download, &count) && download.state == BGDL_STATE_DOWNLOADING)
    {
        *userIndex = g_viewer;
        FillItem(download, item);
    }
    else
    {
        *userIndex = NO_USER;
        memset(item, 0, sizeof *item);
    }
    return ERROR_SUCCESS;
}

DWORD GetItems(DWORD userIndex, DWORD page, BACKGROUND_DOWNLOAD_ITEM* items, DWORD* count, DWORD* total,
    void*, DWORD, XOVERLAPPED* overlapped)
{
    g_viewer = userIndex;
    const DWORD capacity = *count;
    *count = 0;
    BGDL_ITEM download;
    GetOpenDownload(0, &download, total);
    if (page <= BGDL_QUEUE_CAPACITY)
        while (*count < capacity && GetOpenDownload(page * capacity + *count, &download, total))
            FillItem(download, &items[(*count)++]);
    Complete(overlapped);
    return ERROR_SUCCESS;
}

DWORD GetUnexpectedChangeCount(DWORD userIndex, DWORD* count)
{
    g_viewer = userIndex;
    BGDL_QUEUE queue;
    g_queueApi.GetQueue(&queue);
    *count = queue.changeCount;
    return ERROR_SUCCESS;
}

HRESULT RemoveItem(DWORD, const BACKGROUND_DOWNLOAD_ITEM* item, XOVERLAPPED* overlapped)
{
    BGDL_ID id;
    if (!GetId(item, &id) || g_queueApi.Remove(id) != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    Complete(overlapped);
    return S_OK;
}

BOOL IsItemForThisConsole(DWORD, const BACKGROUND_DOWNLOAD_ITEM*)
{
    return TRUE;
}

HRESULT MakeFirst(DWORD, const BACKGROUND_DOWNLOAD_ITEM* item, int, XOVERLAPPED* overlapped)
{
    BGDL_ID id;
    if (!GetId(item, &id) || g_queueApi.MakeNext(id) != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    Complete(overlapped);
    return S_OK;
}

HRESULT RemoveAllItems(DWORD, XOVERLAPPED* overlapped)
{
    BGDL_ITEM download;
    DWORD count;
    while (GetOpenDownload(0, &download, &count))
        g_queueApi.Remove(download.id);
    Complete(overlapped);
    return S_OK;
}

DWORD GetItemHistoryStatus(DWORD, const BACKGROUND_DOWNLOAD_ITEM* item, BOOL)
{
    BGDL_ID id;
    BGDL_ITEM download;
    if (!GetId(item, &id) || g_queueApi.GetItem(id, &download) != ERROR_SUCCESS || !BGDL_IS_FINISHED(download.state))
        return ERROR_NOT_FOUND;
    if (download.state == BGDL_STATE_COMPLETED)
        return ERROR_SUCCESS;
    return download.failure == BGDL_FAILURE_FILE ? download.failureDetail : ERROR_GEN_FAILURE;
}
