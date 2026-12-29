#pragma once
#include <xtl.h>
#include "background_download.h"

typedef void* XuiHandle;

struct Vector
{
    float x, y, z;
};

// XUIElementPropVal for a color
struct ColorProperty
{
    DWORD type;
    DWORD color;
    DWORD unused[6];
};

// Functions of xam. plugin.cpp resolves them by ordinal.
struct SystemUi
{
    HRESULT (*renderGetBackBufferSize)(void* deviceContext, UINT* width, UINT* height);
    HRESULT (*loadFromBinary)(const WCHAR* path, XuiHandle* object, BOOL initialize);
    HRESULT (*destroyObject)(XuiHandle object);
    HRESULT (*getChildById)(XuiHandle parent, const WCHAR* id, XuiHandle* child);
    HRESULT (*setBounds)(XuiHandle element, float width, float height);
    HRESULT (*setPosition)(XuiHandle element, const Vector* position);
    HRESULT (*setScale)(XuiHandle element, const Vector* scale);
    HRESULT (*setOpacity)(XuiHandle element, float opacity);
    HRESULT (*setText)(XuiHandle element, const WCHAR* text);
    HRESULT (*getPropertyId)(XuiHandle object, const WCHAR* name, DWORD* id);
    HRESULT (*setProperty)(XuiHandle object, DWORD id, DWORD index, const ColorProperty* value);
    void (*enableInput)(DWORD inputUser, BOOL enable);
    DWORD (*getKeystroke)(DWORD inputUser, XINPUT_KEYSTROKE* keystroke);
    void (*unloadSelf)();
};

// Messages that xam sends to a system application.
enum SystemMessage
{
    SYSTEM_MESSAGE_INIT = 0x80000004,     // SystemInit*, DWORD* sizeOfSavedState
    SYSTEM_MESSAGE_SHUTDOWN = 0x80000005,
    SYSTEM_MESSAGE_UI_INIT = 0x80000008,  // render device context, XuiHandle* canvas
    SYSTEM_MESSAGE_PERSIST = 0x80000009,  // buffer for the saved state
    SYSTEM_MESSAGE_UPDATE_FRAME = 0x8000000A
};

struct SystemInit
{
    DWORD reason; // 1: start, 2: start from a saved state
    void* argument;
    HMODULE module;
    DWORD inputUser;
};

// scenePath must remain valid. downloader is NULL if it does not run.
void InitializeView(const SystemUi& ui, const BGDL_API* downloader, const WCHAR* scenePath);
HRESULT ViewMessageProc(DWORD message, void* first, void* second);
