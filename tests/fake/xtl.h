// The parts of xtl.h that the host tests need.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <wchar.h>

typedef uint32_t DWORD;
typedef uint64_t ULONGLONG;
typedef int BOOL;
typedef unsigned char BYTE;
typedef wchar_t WCHAR;
typedef void *HMODULE;
typedef const char *LPCSTR;
#define __inline inline
#define __cdecl
#define dprintf app_dprintf // stdio.h has another function of this name
#define __declspec(x)
#define TRUE 1
#define FALSE 0
#define _snprintf snprintf
#define _strnicmp strncasecmp
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
#define _stricmp strcasecmp

enum
{
    ERROR_SUCCESS = 0,
    ERROR_NOT_READY = 21,
    ERROR_INVALID_PARAMETER = 87,
    ERROR_ALREADY_EXISTS = 183,
    ERROR_NOT_FOUND = 1168,
    ERROR_NOT_ENOUGH_QUOTA = 1816
};
enum { GetFileExInfoStandard, MOVEFILE_REPLACE_EXISTING = 1 };
struct WIN32_FILE_ATTRIBUTE_DATA { DWORD nFileSizeHigh, nFileSizeLow; };

HMODULE GetModuleHandleA(const char *name);
void *GetProcAddress(HMODULE module, LPCSTR name);
BOOL GetFileAttributesExA(const char *path, int level, void *data);
BOOL DeleteFileA(const char *path);
BOOL MoveFileExA(const char *from, const char *to, DWORD flags);
DWORD GetLastError();
void Sleep(DWORD ms);
