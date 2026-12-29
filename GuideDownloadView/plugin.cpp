#include "view_app.h"
#include <stdio.h>

extern "C"
{
    LONG XexGetModuleHandle(const char* name, HMODULE* module);
    LONG XexGetProcedureAddress(HMODULE module, DWORD ordinal, void* address);
    LONG XexGetModuleSection(HMODULE module, const char* name, void** data, DWORD* size);
}

typedef HRESULT (*MessageProc)(DWORD message, void* first, void* second);
typedef DWORD (*RegisterApplication)(HMODULE module, DWORD application, MessageProc proc, DWORD xuiModule);
typedef DWORD (*UnregisterApplication)(HMODULE module, DWORD application, DWORD xuiModule);

static const DWORD GUIDE_APPLICATION = 0xFF;
static const DWORD XUI_MODULE = 24; // The number that Guide.MP.Download.xex uses.

static UnregisterApplication g_unregister; // NULL if not registered

static bool Register(HMODULE module)
{
    HMODULE xam;
    if (XexGetModuleHandle("xam.xex", &xam) < 0)
        return false;
    SystemUi ui;
    RegisterApplication registerApplication;
    UnregisterApplication unregister;
    const struct { DWORD ordinal; void* address; } imports[] =
    {
        { 406, &ui.enableInput },
        { 409, &ui.getKeystroke },
        { 581, &ui.unloadSelf },
        { 587, &registerApplication },
        { 588, &unregister },
        { 806, &ui.destroyObject },
        { 810, &ui.getChildById },
        { 822, &ui.setBounds },
        { 833, &ui.loadFromBinary },
        { 840, &ui.getPropertyId },
        { 848, &ui.renderGetBackBufferSize },
        { 867, &ui.setText },
        { 892, &ui.setProperty },
        { 894, &ui.setOpacity },
        { 945, &ui.setPosition },
        { 2074, &ui.setScale },
    };
    for (int i = 0; i < ARRAYSIZE(imports); ++i)
        if (XexGetProcedureAddress(xam, imports[i].ordinal, imports[i].address) < 0)
            return false;

    void* scene;
    DWORD sceneSize;
    if (XexGetModuleSection(module, "scene", &scene, &sceneSize) < 0)
        return false;
    static WCHAR scenePath[32];
    _snwprintf(scenePath, ARRAYSIZE(scenePath) - 1, L"memory://%X,%X", (DWORD)scene, sceneSize);
    InitializeView(ui, BgdlLoad(), scenePath);
    if (registerApplication(module, GUIDE_APPLICATION, ViewMessageProc, XUI_MODULE) != ERROR_SUCCESS)
        return false;
    g_unregister = unregister;
    return true;
}

BOOL APIENTRY DllMain(HANDLE module, DWORD reason, void*)
{
    if (reason == DLL_PROCESS_ATTACH)
        return Register((HMODULE)module);
    if (reason == DLL_PROCESS_DETACH && g_unregister)
        g_unregister((HMODULE)module, GUIDE_APPLICATION, XUI_MODULE);
    return TRUE;
}
