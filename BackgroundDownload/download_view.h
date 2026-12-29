// Replacements for the XamBackgroundDownload functions that the Active
// Downloads view calls.
#pragma once
#include <xtl.h>

struct BACKGROUND_DOWNLOAD_ITEM
{
    DWORD mediaType;
    DWORD effectiveTitleId;
    ULONGLONG xuid;
    BYTE consoleId[5];
    BYTE contentId[20];
    BYTE pad0[3];
    DWORD state;
    DWORD ratingId;
    GUID mediaId;
    GUID mediaInstanceId;
    GUID offerId;
    WCHAR offerName[128];
    char path[260];
    ULONGLONG size;
    DWORD percent;
    BOOL isRepeatDownload;
    char externalUrl[256];
    ULONGLONG downloadSize;
};

DWORD GetActiveItem(DWORD* userIndex, BACKGROUND_DOWNLOAD_ITEM* item);
DWORD GetItems(DWORD userIndex, DWORD page, BACKGROUND_DOWNLOAD_ITEM* items, DWORD* count, DWORD* total,
    void* buffer, DWORD bufferSize, XOVERLAPPED* overlapped);
DWORD GetUnexpectedChangeCount(DWORD userIndex, DWORD* count);
HRESULT RemoveItem(DWORD userIndex, const BACKGROUND_DOWNLOAD_ITEM* item, XOVERLAPPED* overlapped);
BOOL IsItemForThisConsole(DWORD userIndex, const BACKGROUND_DOWNLOAD_ITEM* item);
// Downloads the item after the running one.
HRESULT MakeFirst(DWORD userIndex, const BACKGROUND_DOWNLOAD_ITEM* item, int unknown, XOVERLAPPED* overlapped);
HRESULT RemoveAllItems(DWORD userIndex, XOVERLAPPED* overlapped);
DWORD GetItemHistoryStatus(DWORD userIndex, const BACKGROUND_DOWNLOAD_ITEM* item, BOOL compareOfferId);
