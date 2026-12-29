#pragma once
#include <xtl.h>
#include "include/background_download.h"

struct Url
{
    bool secure;
    WORD port;
    char host[256];
    char target[BGDL_URL_CAPACITY]; // Path and query
};

// Accepts http and https. Encodes spaces and characters above 0x7F.
bool ParseUrl(const char* text, Url* url);

// Applies the value of a Location header.
bool ResolveRedirect(const Url& base, const char* location, Url* url);

// Returns true if host is the other host or belongs to its domain.
bool IsSameSite(const char* host, const char* other);

// Selects Hdd:\Download and a file name derived from the last part of the URL
// path. Returns false if that part is empty or gives an invalid path.
bool DefaultPath(const char* url, char (&path)[BGDL_PATH_CAPACITY]);

// Requires a supported drive and names that the console file system accepts.
// Rejects names that this module uses.
bool IsValidPath(const char* path);

const char* FileNameOf(const char* path);
