#include "http_connection.h"
#include <stdio.h>
#include <string.h>

static const DownloadOutcome SUCCESS = { BGDL_FAILURE_NONE, 0 };

static DownloadOutcome Failure(BGDL_FAILURE failure, DWORD detail = 0)
{
    const DownloadOutcome outcome = { failure, detail };
    return outcome;
}

static bool Failed(const DownloadOutcome& outcome)
{
    return outcome.failure != BGDL_FAILURE_NONE;
}

HttpConnection::HttpConnection() : m_range(NULL), m_open(false), m_position(0), m_size(0)
{
}

void HttpConnection::SetCallback(ContinueCallback callback, void* context)
{
    m_stream.SetCallback(callback, context);
}

DownloadOutcome HttpConnection::Open(const Url& url, DWORD connections)
{
    Close();
    const DownloadOutcome outcome = m_stream.Open(url.host, url.port, url.secure, connections);
    m_open = !Failed(outcome);
    return outcome;
}

void HttpConnection::Close()
{
    m_stream.Close();
    m_open = false;
    m_position = 0;
    m_size = 0;
}

DownloadOutcome HttpConnection::Peek(const BYTE** data, DWORD* size)
{
    if (m_position == m_size)
    {
        m_position = 0;
        m_size = 0;
        const DownloadOutcome outcome = m_stream.Read(m_buffer, sizeof m_buffer, &m_size);
        if (Failed(outcome))
            return outcome;
    }
    *data = m_buffer + m_position;
    *size = m_size - m_position;
    return SUCCESS;
}

DownloadOutcome HttpConnection::ReadLine(char* line, DWORD capacity)
{
    DWORD length = 0;
    for (;;)
    {
        const BYTE* data;
        DWORD size;
        const DownloadOutcome outcome = Peek(&data, &size);
        if (Failed(outcome))
            return outcome;
        if (size == 0)
            return Failure(BGDL_FAILURE_INCOMPLETE);
        const char c = *data;
        Skip(1);
        if (c == '\n')
            break;
        if (length + 1 >= capacity || c == 0)
            return Failure(BGDL_FAILURE_PROTOCOL);
        line[length++] = c;
    }
    if (length != 0 && line[length - 1] == '\r')
        --length;
    line[length] = 0;
    return SUCCESS;
}

static bool HasHeader(const char* headers, const char* name)
{
    const size_t length = strlen(name);
    for (const char* line = headers; *line; line = strchr(line, '\n') + 1)
        if (_strnicmp(line, name, length) == 0 && line[length] == ':')
            return true;
    return false;
}

DownloadOutcome HttpConnection::SendRequest(const Source& source, const char* range, const char* validator)
{
    const Url& url = source.url;
    const char* const headers = source.headers ? source.headers : "";
    m_range = source.range;
    char port[8] = "";
    if (url.port != (url.secure ? 443 : 80))
        sprintf(port, ":%u", url.port);
    int length = sprintf(m_line, "GET %s HTTP/1.1\r\nHost: %s%s\r\nAccept: */*\r\nAccept-Encoding: identity\r\n%s%s",
        url.target, url.host, port, HasHeader(headers, "User-Agent") ? "" : "User-Agent: BackgroundDownload/1.0\r\n", headers);
    length += range ? sprintf(m_line + length, "Range: bytes=%s\r\n", range) : sprintf(m_line + length, "Connection: close\r\n");
    if (validator)
        length += sprintf(m_line + length, "If-Range: %s\r\n", validator);
    length += sprintf(m_line + length, "\r\n");
    return m_stream.Write(m_line, length);
}

DownloadOutcome HttpConnection::RequestFile(const Source& source)
{
    return SendRequest(source, NULL, NULL);
}

DownloadOutcome HttpConnection::RequestRest(const Source& source, ULONGLONG begin, const char* validator)
{
    if (source.range)
    {
        const ByteRange rest = { begin, source.range->end - source.range->begin };
        return RequestRange(source, rest, validator);
    }
    char range[48];
    sprintf(range, "%llu-", (unsigned long long)begin);
    return SendRequest(source, range, validator);
}

DownloadOutcome HttpConnection::RequestRange(const Source& source, const ByteRange& range, const char* validator)
{
    const ULONGLONG offset = source.range ? source.range->begin : 0;
    char text[48];
    sprintf(text, "%llu-%llu", (unsigned long long)(offset + range.begin), (unsigned long long)(offset + range.end - 1));
    return SendRequest(source, text, validator);
}

static int HexValue(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : 16;
}

bool CanBeSameVersion(const char* a, const char* b)
{
    return !a[0] || !b[0] || (a[0] == '"') != (b[0] == '"') || strcmp(a, b) == 0;
}

bool ParseNumber(const char* text, int base, ULONGLONG* value, const char** end)
{
    const char* p = text;
    *value = 0;
    for (; HexValue(*p) < base; ++p)
    {
        if (*value >> 58)
            return false;
        *value = *value * base + HexValue(*p);
    }
    *end = p;
    return p != text;
}

// Returns NULL if the line has another name.
static const char* HeaderValue(char* line, const char* name)
{
    const size_t length = strlen(name);
    if (_strnicmp(line, name, length) != 0 || line[length] != ':')
        return NULL;
    char* end = line + strlen(line);
    while (end[-1] == ' ' || end[-1] == '\t')
        *--end = 0;
    const char* value = line + length + 1;
    return value + strspn(value, " \t");
}

// Parses "bytes first-last/size".
static bool ParseContentRange(const char* value, ByteRange* range, ULONGLONG* size)
{
    ULONGLONG last;
    if (_strnicmp(value, "bytes ", 6) != 0 || !ParseNumber(value + 6, 10, &range->begin, &value) || *value != '-'
        || !ParseNumber(value + 1, 10, &last, &value) || *value != '/' || !ParseNumber(value + 1, 10, size, &value) || *value)
        return false;
    range->end = last + 1;
    return range->begin < range->end && range->end <= *size;
}

DownloadOutcome HttpConnection::ReadHeaderBlock(Response* response)
{
    memset(response, 0, sizeof *response);
    DownloadOutcome outcome = ReadLine(m_line, sizeof m_line);
    if (Failed(outcome))
        return outcome;
    ULONGLONG number;
    const char* end;
    if (strncmp(m_line, "HTTP/1.", 7) != 0 || strlen(m_line) < 12 || m_line[8] != ' ' || !ParseNumber(m_line + 9, 10, &number, &end)
        || end != m_line + 12)
        return Failure(BGDL_FAILURE_PROTOCOL);
    response->status = (DWORD)number;

    for (int count = 0; count < 200; ++count)
    {
        outcome = ReadLine(m_line, sizeof m_line);
        if (Failed(outcome))
            return outcome;
        if (m_line[0] == 0)
            return SUCCESS;
        const char* value;
        if ((value = HeaderValue(m_line, "Content-Length")) != NULL)
        {
            if (!ParseNumber(value, 10, &number, &end) || *end || (response->hasLength && response->length != number))
                return Failure(BGDL_FAILURE_PROTOCOL);
            response->hasLength = true;
            response->length = number;
        }
        else if ((value = HeaderValue(m_line, "Transfer-Encoding")) != NULL)
        {
            if (_stricmp(value, "chunked") != 0)
                return Failure(BGDL_FAILURE_PROTOCOL);
            response->chunked = true;
        }
        else if ((value = HeaderValue(m_line, "Location")) != NULL)
        {
            if (strlen(value) >= sizeof response->location)
                return Failure(BGDL_FAILURE_REDIRECT);
            strcpy(response->location, value);
        }
        else if ((value = HeaderValue(m_line, "Connection")) != NULL)
            response->closes = response->closes || _stricmp(value, "close") == 0;
        else if ((value = HeaderValue(m_line, "Content-Range")) != NULL)
            response->hasRange = ParseContentRange(value, &response->range, &response->fileSize);
        else if ((value = HeaderValue(m_line, "ETag")) != NULL)
        {
            // A weak tag does not identify the exact bytes.
            if (strncmp(value, "W/", 2) != 0 && strlen(value) < sizeof response->validator)
                strcpy(response->validator, value);
        }
        else if ((value = HeaderValue(m_line, "Last-Modified")) != NULL)
        {
            if (!response->validator[0] && strlen(value) < sizeof response->validator)
                strcpy(response->validator, value);
        }
    }
    return Failure(BGDL_FAILURE_PROTOCOL);
}

// Describes the response as a part of a file that consists of the range.
static void MakeRelative(const ByteRange& range, Response* response)
{
    response->hasRange = response->range.begin >= range.begin && response->fileSize >= range.end;
    response->range.begin -= range.begin;
    response->range.end -= range.begin;
    response->fileSize = range.end - range.begin;
}

DownloadOutcome HttpConnection::ReadHeaders(Response* response)
{
    DownloadOutcome outcome;
    do
        outcome = ReadHeaderBlock(response);
    while (!Failed(outcome) && response->status / 100 == 1);
    if (m_range && response->hasRange)
        MakeRelative(*m_range, response);
    return outcome;
}
