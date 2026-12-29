#pragma once
#include "net_stream.h"
#include "url.h"

struct Response
{
    DWORD status;
    bool chunked;
    bool closes; // The server closes the connection after the response.
    bool hasLength;
    ULONGLONG length; // Valid if hasLength
    bool hasRange;
    ByteRange range;    // Valid if hasRange
    ULONGLONG fileSize; // Valid if hasRange
    char validator[VALIDATOR_CAPACITY]; // Identifies the version of the file. Empty if absent
    char location[BGDL_URL_CAPACITY]; // Empty if absent
};

// A file on a server, or a range of it that is treated as the file.
struct Source
{
    Url url;
    const char* headers;    // NULL for none
    const ByteRange* range; // NULL for the whole file
};

// Returns true if the validators do not prove a difference. One can be a date
// and the other an entity tag.
bool CanBeSameVersion(const char* a, const char* b);

// Fails if there is no digit, or if the value could exceed 63 bits. *end
// receives the first character after the number.
bool ParseNumber(const char* text, int base, ULONGLONG* value, const char** end);

// An instance is too large for the stack.
class HttpConnection
{
public:
    HttpConnection();
    void SetCallback(ContinueCallback callback, void* context);
    // Closes the previous connection. connections is the number that can be open.
    DownloadOutcome Open(const Url& url, DWORD connections);
    bool IsOpen() const { return m_open; }
    void Close();
    // Requests the whole file as one response, after which the server closes the
    // connection.
    DownloadOutcome RequestFile(const Source& source);
    // Requests the file from an offset to its end. The response shows whether the
    // server supports ranges. validator can be NULL. With a validator, the server
    // sends the whole file if it has another version.
    DownloadOutcome RequestRest(const Source& source, ULONGLONG begin, const char* validator);
    DownloadOutcome RequestRange(const Source& source, const ByteRange& range, const char* validator);
    DownloadOutcome ReadHeaders(Response* response);

    // Provides at least one byte. *size is 0 at the end of the stream.
    DownloadOutcome Peek(const BYTE** data, DWORD* size);
    void Skip(DWORD size) { m_position += size; }
    // Removes the line end.
    DownloadOutcome ReadLine(char* line, DWORD capacity);

private:
    HttpConnection(const HttpConnection&);
    void operator=(const HttpConnection&);

    DownloadOutcome SendRequest(const Source& source, const char* range, const char* validator);
    DownloadOutcome ReadHeaderBlock(Response* response);

    NetStream m_stream;
    const ByteRange* m_range; // Of the last request
    bool m_open;
    DWORD m_position;
    DWORD m_size;
    BYTE m_buffer[16 * 1024];
    char m_line[8 * 1024]; // Also fits a request with the longest URL
};
