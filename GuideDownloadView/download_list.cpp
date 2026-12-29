#include "download_list.h"

static const ULONGLONG KB = 1024;
static const ULONGLONG MB = 1024 * KB;
static const ULONGLONG GB = 1024 * MB;
static const ULONGLONG LONGEST_TIME_MINUTES = 99 * 60;

// The state of the item with the highest rank is the state of the download.
static int Rank(BGDL_STATE state)
{
    switch (state)
    {
    case BGDL_STATE_DOWNLOADING: return 5;
    case BGDL_STATE_WAITING: return 4;
    case BGDL_STATE_QUEUED: return 3;
    case BGDL_STATE_PAUSED: return 2;
    case BGDL_STATE_FAILED: return 1;
    default: return 0;
    }
}

static Download Combine(const BGDL_ITEM* items, DWORD count, DWORD first)
{
    Download download = { &items[first], BGDL_STATE_COMPLETED, BGDL_FAILURE_NONE, 0, 0, 0, true, 0 };
    for (DWORD i = first; i < count; ++i)
    {
        const BGDL_ITEM& item = items[i];
        if (!BgdlIsSameDownload(&item, &items[first]))
            continue;
        download.received += item.received;
        download.total += item.total;
        download.totalKnown = download.totalKnown && item.totalKnown;
        download.bytesPerSecond += item.bytesPerSecond;
        if (Rank(item.state) <= Rank(download.state))
            continue;
        download.state = item.state;
        download.failure = item.failure;
        download.failureDetail = item.failureDetail;
    }
    return download;
}

static bool IsFirst(const BGDL_ITEM* items, DWORD index)
{
    for (DWORD i = 0; i < index; ++i)
        if (BgdlIsSameDownload(&items[i], &items[index]))
            return false;
    return true;
}

DWORD GetDownloads(const BGDL_ITEM* items, DWORD count, Download (&downloads)[BGDL_QUEUE_CAPACITY])
{
    DWORD result = 0;
    for (DWORD i = 0; i < count && i < BGDL_QUEUE_CAPACITY; ++i)
    {
        if (!IsFirst(items, i))
            continue;
        const Download download = Combine(items, count, i);
        if (download.state != BGDL_STATE_COMPLETED)
            downloads[result++] = download;
    }
    return result;
}

float GetProgress(const Download& download)
{
    if (!download.totalKnown || download.total == 0)
        return 0;
    return download.received < download.total ? (float)((double)download.received / (double)download.total) : 1;
}

class Text
{
public:
    explicit Text(WCHAR (&buffer_)[STATUS_CAPACITY]) : buffer(buffer_), length(0) { buffer[0] = 0; }

    void Add(const WCHAR* part)
    {
        while (*part && length < STATUS_CAPACITY - 1)
            buffer[length++] = *part++;
        buffer[length] = 0;
    }
    void AddNumber(ULONGLONG number)
    {
        WCHAR digits[21];
        WCHAR* start = &digits[20];
        *start = 0;
        do
            *--start = (WCHAR)(L'0' + number % 10);
        while (number /= 10);
        Add(start);
    }
    void Separate()
    {
        if (length)
            Add(L" - ");
    }

private:
    WCHAR* buffer; // Of STATUS_CAPACITY characters
    DWORD length;
};

static void AddSize(Text* text, ULONGLONG size)
{
    const ULONGLONG unit = size < GB ? MB : GB;
    ULONGLONG whole = size / unit;
    ULONGLONG tenths = (size % unit * 10 + unit / 2) / unit;
    if (tenths == 10)
    {
        ++whole;
        tenths = 0;
    }
    text->AddNumber(whole);
    text->Add(L".");
    text->AddNumber(tenths);
    text->Add(unit == MB ? L" MB" : L" GB");
}

static void AddAmount(Text* text, const Download& download)
{
    if (download.totalKnown)
    {
        text->Separate();
        text->AddNumber((ULONGLONG)(GetProgress(download) * 100));
        text->Add(L"% of ");
        AddSize(text, download.total);
    }
    else if (download.received)
    {
        text->Separate();
        AddSize(text, download.received);
    }
}

static void AddSpeed(Text* text, const Download& download)
{
    const DWORD speed = download.bytesPerSecond;
    if (!speed)
        return;
    text->Separate();
    if (speed < MB)
    {
        text->AddNumber(speed / KB);
        text->Add(L" KB/s");
    }
    else
    {
        AddSize(text, speed);
        text->Add(L"/s");
    }
    if (!download.totalKnown || download.received >= download.total)
        return;
    const ULONGLONG minutes = (download.total - download.received) / speed / 60;
    if (minutes > LONGEST_TIME_MINUTES)
        return;
    text->Separate();
    if (minutes >= 60)
    {
        text->AddNumber(minutes / 60);
        text->Add(L" h ");
        text->AddNumber(minutes % 60);
    }
    else
        text->AddNumber(minutes ? minutes : 1);
    text->Add(L" min");
}

static void AddFailure(Text* text, const Download& download)
{
    const WCHAR* reason;
    switch (download.failure)
    {
    case BGDL_FAILURE_NETWORK: reason = L"connection error "; break;
    case BGDL_FAILURE_TLS: reason = L"security error "; break;
    case BGDL_FAILURE_HTTP: reason = L"server error "; break;
    case BGDL_FAILURE_FILE: reason = L"file error "; break;
    case BGDL_FAILURE_URL:
        text->Add(L"invalid address");
        return;
    default:
        text->Add(L"invalid answer from the server");
        return;
    }
    text->Add(reason);
    text->AddNumber(download.failureDetail);
}

void FormatStatus(const Download& download, WCHAR (&buffer)[STATUS_CAPACITY])
{
    Text text(buffer);
    switch (download.state)
    {
    case BGDL_STATE_DOWNLOADING:
        AddAmount(&text, download);
        AddSpeed(&text, download);
        if (!buffer[0])
            text.Add(L"Starting");
        return;
    case BGDL_STATE_FAILED:
        text.Add(L"Failed - ");
        AddFailure(&text, download);
        return;
    case BGDL_STATE_WAITING: text.Add(L"Interrupted, trying again soon"); break;
    case BGDL_STATE_PAUSED: text.Add(L"Paused"); break;
    default: text.Add(L"Waiting"); break;
    }
    AddAmount(&text, download);
}
