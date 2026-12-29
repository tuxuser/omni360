#include "url.h"
#include <stdlib.h>
#include <string.h>

static const char DOWNLOAD_DIRECTORY[] = "Hdd:\\Download\\";
static const size_t MAX_NAME_LENGTH = 42;
static const char PARTIAL_SUFFIX[] = ".part"; // Added to the name during the transfer

static bool ParseHost(const char* text, size_t length, Url* url)
{
    const char* const colon = (const char*)memchr(text, ':', length);
    const size_t hostLength = colon ? colon - text : length;
    if (hostLength == 0 || hostLength >= sizeof url->host)
        return false;
    for (size_t i = 0; i < hostLength; ++i)
    {
        const char c = text[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_'))
            return false;
        url->host[i] = c;
    }
    url->host[hostLength] = 0;
    if (!colon)
        return true;

    DWORD port = 0;
    for (const char* p = colon + 1; p != text + length; ++p)
    {
        if (*p < '0' || *p > '9' || port > 0xFFFF)
            return false;
        port = port * 10 + (*p - '0');
    }
    if (port == 0 || port > 0xFFFF)
        return false;
    url->port = (WORD)port;
    return true;
}

bool ParseUrl(const char* text, Url* url)
{
    if (_strnicmp(text, "https://", 8) == 0)
        url->secure = true;
    else if (_strnicmp(text, "http://", 7) == 0)
        url->secure = false;
    else
        return false;
    url->port = url->secure ? 443 : 80;
    text += url->secure ? 8 : 7;
    const size_t hostLength = strcspn(text, "/?#");
    if (!ParseHost(text, hostLength, url))
        return false;
    text += hostLength;

    size_t used = 0;
    if (*text != '/')
        url->target[used++] = '/';
    for (; *text && *text != '#'; ++text)
    {
        const BYTE c = (BYTE)*text;
        if (c < 0x20 || c == 0x7F || used + 4 > sizeof url->target)
            return false;
        if (c == ' ' || c > 0x7F)
        {
            static const char digits[] = "0123456789ABCDEF";
            url->target[used++] = '%';
            url->target[used++] = digits[c >> 4];
            url->target[used++] = digits[c & 15];
        }
        else
            url->target[used++] = c;
    }
    url->target[used] = 0;
    return true;
}

// The query is not changed.
static void RemoveDotSegments(char* target)
{
    const char* in = target;
    char* out = target;
    while (*in == '/')
    {
        const size_t length = strcspn(in + 1, "/?");
        const char* const next = in + 1 + length;
        const bool parent = length == 2 && in[1] == '.' && in[2] == '.';
        if (parent)
            while (out != target && *--out != '/') {}
        if (parent || (length == 1 && in[1] == '.'))
        {
            if (*next != '/')
                *out++ = '/';
        }
        else
        {
            memmove(out, in, length + 1);
            out += length + 1;
        }
        in = next;
    }
    memmove(out, in, strlen(in) + 1);
}

static bool SetTarget(size_t keep, const char* location, Url* url)
{
    // Parsing the new target as part of a URL applies the same checks.
    char text[9 + BGDL_URL_CAPACITY];
    const size_t length = strlen(location);
    if (9 + keep + length >= sizeof text)
        return false;
    memcpy(text, "http://h/", 9);
    if (keep != 0)
        memcpy(text + 8, url->target, keep);
    memcpy(text + 8 + keep, location, length + 1);
    Url parsed;
    if (!ParseUrl(text, &parsed))
        return false;
    RemoveDotSegments(parsed.target);
    memcpy(url->target, parsed.target, sizeof url->target);
    return true;
}

bool ResolveRedirect(const Url& base, const char* location, Url* url)
{
    const size_t schemeLength = strcspn(location, ":/?#");
    if (location[schemeLength] == ':')
        return ParseUrl(location, url);
    *url = base;
    if (location[0] == '/' && location[1] == '/')
    {
        char text[6 + BGDL_URL_CAPACITY];
        if (strlen(location) >= BGDL_URL_CAPACITY)
            return false;
        strcpy(text, base.secure ? "https:" : "http:");
        strcat(text, location);
        return ParseUrl(text, url);
    }
    if (location[0] == '/')
        return SetTarget(0, location, url);

    size_t pathLength = strcspn(base.target, "?");
    if (location[0] != '?')
        while (base.target[pathLength - 1] != '/')
            --pathLength;
    return SetTarget(pathLength, location, url);
}

static bool IsFileNameCharacter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
        || (c != 0 && strchr(" -_.()[]!", c) != NULL);
}

bool IsSameSite(const char* host, const char* other)
{
    const size_t length = strlen(host);
    const size_t otherLength = strlen(other);
    if (length < otherLength || _stricmp(host + length - otherLength, other) != 0)
        return false;
    return length == otherLength || host[length - otherLength - 1] == '.';
}

bool DefaultPath(const char* text, char (&path)[BGDL_PATH_CAPACITY])
{
    const char* host = strstr(text, "://");
    if (!host)
        return false;
    host += 3;
    const char* const end = host + strcspn(host, "?#");
    const char* start = end;
    while (start != host && start[-1] != '/')
        --start;
    const size_t length = end - start;
    if (start == host || length == 0 || length > MAX_NAME_LENGTH)
        return false;

    strcpy(path, DOWNLOAD_DIRECTORY);
    char* const name = path + sizeof DOWNLOAD_DIRECTORY - 1;
    for (size_t i = 0; i < length; ++i)
        name[i] = IsFileNameCharacter(start[i]) ? start[i] : '_';
    if (name[0] == '.')
        name[0] = '_';
    name[length] = 0;
    return IsValidPath(path);
}

static bool IsReservedName(const char* path, const char* name)
{
    const size_t suffixLength = sizeof PARTIAL_SUFFIX - 1;
    const size_t length = strlen(name);
    if (length >= suffixLength && _stricmp(name + length - suffixLength, PARTIAL_SUFFIX) == 0)
        return true;
    const size_t directoryLength = sizeof DOWNLOAD_DIRECTORY - 1;
    if (_strnicmp(path, DOWNLOAD_DIRECTORY, directoryLength) != 0)
        return false;
    // A directory with one of these names would prevent the use of the file.
    static const char* const reserved[] = { "queue.dat", "queue.new", "Guide.MP.Download.xex" };
    const char* const first = path + directoryLength;
    const size_t firstLength = strcspn(first, "\\");
    for (int i = 0; i < 3; ++i)
        if (strlen(reserved[i]) == firstLength && _strnicmp(first, reserved[i], firstLength) == 0)
            return true;
    return false;
}

bool IsValidPath(const char* path)
{
    static const char* const drives[] = { "Hdd:\\", "Usb0:\\", "Usb1:\\", "Usb2:\\" };
    const char* name = NULL;
    for (int i = 0; i < 4; ++i)
        if (_strnicmp(path, drives[i], strlen(drives[i])) == 0)
            name = path + strlen(drives[i]);
    if (!name || strlen(path) + sizeof PARTIAL_SUFFIX > BGDL_PATH_CAPACITY)
        return false;
    for (;;)
    {
        const size_t length = strcspn(name, "\\");
        const bool last = name[length] == 0;
        if (length == 0 || length > MAX_NAME_LENGTH - (last ? sizeof PARTIAL_SUFFIX - 1 : 0))
            return false;
        if (strspn(name, ".") >= length)
            return false;
        for (size_t i = 0; i < length; ++i)
            if ((BYTE)name[i] < 0x20 || (BYTE)name[i] > 0x7E || strchr("\"*+,/:;<=>?|", name[i]))
                return false;
        if (last)
            return !IsReservedName(path, name);
        name += length + 1;
    }
}

const char* FileNameOf(const char* path)
{
    const char* const separator = strrchr(path, '\\');
    return separator ? separator + 1 : path;
}
