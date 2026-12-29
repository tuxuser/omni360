#include "view_app.h"
#include "download_list.h"
#include <stdio.h>

static const DWORD ROW_COUNT = 6;
static const DWORD FRAMES_PER_REFRESH = 15;
static const DWORD COLOR_PROPERTY = 6; // XUI_EPT_COLOR
static const DWORD TEXT_COLOR = 0xFF3C4448;
static const DWORD SELECTED_TEXT_COLOR = 0xFFFFFFFF;

// Size of the canvas and of the panel in scene.xui
static const float SCENE_WIDTH = 1280;
static const float SCENE_HEIGHT = 720;
static const float PANEL_WIDTH = 864;
static const float PANEL_HEIGHT = 540;

struct Row
{
    XuiHandle group, highlight, name, status, fill;
};

struct Button
{
    XuiHandle group, label;
};

struct Scene
{
    XuiHandle canvas; // NULL if there is no scene
    XuiHandle position, message;
    Row rows[ROW_COUNT];
    Button a, x, y, b;
    DWORD textColorId;
};

static SystemUi g_ui;
static const BGDL_API* g_downloader;
static const WCHAR* g_scenePath;

static Scene g_scene;
static DWORD g_inputUser;
static bool g_inputEnabled;
static bool g_closing;
static DWORD g_frame;

static BGDL_ITEM g_items[BGDL_QUEUE_CAPACITY];
static DWORD g_itemCount;
static Download g_downloads[BGDL_QUEUE_CAPACITY];
static DWORD g_downloadCount;
static DWORD g_selection; // Valid if there are downloads
static BGDL_ITEM g_selectedItem; // Finds the selected download after a change of the queue
static DWORD g_firstRow;
static bool g_confirmingRemoval;

void InitializeView(const SystemUi& ui, const BGDL_API* downloader, const WCHAR* scenePath)
{
    g_ui = ui;
    g_downloader = downloader;
    g_scenePath = scenePath;
}

static bool FindRow(XuiHandle panel, DWORD index, Row* row)
{
    WCHAR id[] = L"Row0";
    id[3] = (WCHAR)(L'0' + index);
    return g_ui.getChildById(panel, id, &row->group) == S_OK
        && g_ui.getChildById(row->group, L"Highlight", &row->highlight) == S_OK
        && g_ui.getChildById(row->group, L"Name", &row->name) == S_OK
        && g_ui.getChildById(row->group, L"Status", &row->status) == S_OK
        && g_ui.getChildById(row->group, L"Fill", &row->fill) == S_OK;
}

static bool FindButton(XuiHandle panel, const WCHAR* id, Button* button)
{
    return g_ui.getChildById(panel, id, &button->group) == S_OK
        && g_ui.getChildById(button->group, L"Label", &button->label) == S_OK;
}

static bool FindElements(XuiHandle panel, Scene* scene)
{
    for (DWORD i = 0; i < ROW_COUNT; ++i)
        if (!FindRow(panel, i, &scene->rows[i]))
            return false;
    return g_ui.getChildById(panel, L"Position", &scene->position) == S_OK
        && g_ui.getChildById(panel, L"Message", &scene->message) == S_OK
        && FindButton(panel, L"ButtonA", &scene->a)
        && FindButton(panel, L"ButtonX", &scene->x)
        && FindButton(panel, L"ButtonY", &scene->y)
        && FindButton(panel, L"ButtonB", &scene->b)
        && g_ui.getPropertyId(scene->message, L"TextColor", &scene->textColorId) == S_OK;
}

static void FitPanel(XuiHandle panel, float width, float height)
{
    const float horizontal = width / SCENE_WIDTH, vertical = height / SCENE_HEIGHT;
    const float factor = horizontal < vertical ? horizontal : vertical;
    const Vector scale = { factor, factor, 1 };
    const Vector position = { (width - PANEL_WIDTH * factor) / 2, (height - PANEL_HEIGHT * factor) / 2, 0 };
    g_ui.setScale(panel, &scale);
    g_ui.setPosition(panel, &position);
}

static HRESULT LoadScene(void* deviceContext, Scene* scene)
{
    UINT width, height;
    HRESULT result = g_ui.renderGetBackBufferSize(deviceContext, &width, &height);
    if (FAILED(result))
        return result;
    result = g_ui.loadFromBinary(g_scenePath, &scene->canvas, TRUE);
    if (FAILED(result))
        return result;
    XuiHandle panel;
    if (g_ui.getChildById(scene->canvas, L"Panel", &panel) != S_OK || !FindElements(panel, scene))
    {
        g_ui.destroyObject(scene->canvas);
        return E_UNEXPECTED;
    }
    g_ui.setBounds(scene->canvas, (float)width, (float)height);
    FitPanel(panel, (float)width, (float)height);
    return S_OK;
}

static void Select(DWORD index)
{
    g_selection = index;
    g_selectedItem = *g_downloads[index].first;
    if (g_firstRow > index)
        g_firstRow = index;
    if (g_firstRow + ROW_COUNT <= index)
        g_firstRow = index - ROW_COUNT + 1;
    const DWORD lastFirstRow = g_downloadCount > ROW_COUNT ? g_downloadCount - ROW_COUNT : 0;
    if (g_firstRow > lastFirstRow)
        g_firstRow = lastFirstRow;
}

static void ReadQueue()
{
    const bool hadSelection = g_downloadCount != 0;
    g_itemCount = 0;
    if (g_downloader && g_downloader->GetItems(g_items, BGDL_QUEUE_CAPACITY, &g_itemCount) != ERROR_SUCCESS)
        g_itemCount = 0;
    if (g_itemCount > BGDL_QUEUE_CAPACITY)
        g_itemCount = BGDL_QUEUE_CAPACITY;
    g_downloadCount = GetDownloads(g_items, g_itemCount, g_downloads);
    if (hadSelection)
        for (DWORD i = 0; i < g_downloadCount; ++i)
            if (BgdlIsSameDownload(g_downloads[i].first, &g_selectedItem))
            {
                Select(i);
                return;
            }
    g_confirmingRemoval = false;
    if (g_downloadCount)
        Select(g_selection < g_downloadCount ? g_selection : g_downloadCount - 1);
    else
        g_selection = 0;
}

static void Show(XuiHandle element, bool visible)
{
    g_ui.setOpacity(element, visible ? 1.0f : 0.0f);
}

static void SetTextColor(XuiHandle text, DWORD color)
{
    const ColorProperty value = { COLOR_PROPERTY, color, { 0 } };
    g_ui.setProperty(text, g_scene.textColorId, 0, &value);
}

static void DrawRow(const Row& row, DWORD index)
{
    Show(row.group, index < g_downloadCount);
    if (index >= g_downloadCount)
        return;
    const Download& download = g_downloads[index];
    const bool selected = index == g_selection;
    WCHAR status[STATUS_CAPACITY];
    FormatStatus(download, status);
    const Vector scale = { GetProgress(download), 1, 1 };
    Show(row.highlight, selected);
    SetTextColor(row.name, selected ? SELECTED_TEXT_COLOR : TEXT_COLOR);
    SetTextColor(row.status, selected ? SELECTED_TEXT_COLOR : TEXT_COLOR);
    g_ui.setText(row.name, download.first->name);
    g_ui.setText(row.status, status);
    g_ui.setScale(row.fill, &scale);
}

// Hides the button if label is NULL.
static void DrawButton(const Button& button, const WCHAR* label)
{
    Show(button.group, label != NULL);
    if (label)
        g_ui.setText(button.label, label);
}

static bool CanPauseOrResume(const Download& download)
{
    return download.state != BGDL_STATE_FAILED;
}

static bool CanMakeNext(const Download& download)
{
    return download.state != BGDL_STATE_FAILED && download.state != BGDL_STATE_DOWNLOADING;
}

static void DrawButtons()
{
    if (g_confirmingRemoval)
    {
        DrawButton(g_scene.a, L"Remove");
        DrawButton(g_scene.b, L"Keep");
        DrawButton(g_scene.x, NULL);
        DrawButton(g_scene.y, NULL);
        return;
    }
    const Download* const selected = g_downloadCount ? &g_downloads[g_selection] : NULL;
    const WCHAR* const pauseLabel = selected && selected->state == BGDL_STATE_PAUSED ? L"Resume" : L"Pause";
    DrawButton(g_scene.a, selected && CanPauseOrResume(*selected) ? pauseLabel : NULL);
    DrawButton(g_scene.x, selected ? L"Remove" : NULL);
    DrawButton(g_scene.y, selected && CanMakeNext(*selected) ? L"Download next" : NULL);
    DrawButton(g_scene.b, L"Back");
}

static void Draw()
{
    for (DWORD i = 0; i < ROW_COUNT; ++i)
        DrawRow(g_scene.rows[i], g_firstRow + i);
    DrawButtons();

    WCHAR text[BGDL_NAME_CAPACITY + 64] = { 0 };
    if (g_downloadCount)
        _snwprintf(text, ARRAYSIZE(text) - 1, L"%u of %u", (unsigned)(g_selection + 1), (unsigned)g_downloadCount);
    g_ui.setText(g_scene.position, text);

    const WCHAR* message = L"";
    if (!g_downloader)
        message = L"The downloader does not run.";
    else if (!g_downloadCount)
        message = L"There are no downloads.";
    else if (g_confirmingRemoval)
    {
        _snwprintf(text, ARRAYSIZE(text) - 1, L"Remove \"%ls\"? Its unfinished files are deleted.", g_selectedItem.name);
        message = text;
    }
    g_ui.setText(g_scene.message, message);
}

static void Refresh()
{
    ReadQueue();
    Draw();
}

static void Remove()
{
    for (DWORD i = 0; i < g_itemCount; ++i)
        if (BgdlIsSameDownload(&g_items[i], &g_selectedItem))
            g_downloader->Remove(g_items[i].id);
}

static void PauseOrResume()
{
    const bool paused = g_downloads[g_selection].state == BGDL_STATE_PAUSED;
    for (DWORD i = 0; i < g_itemCount; ++i)
        if (BgdlIsSameDownload(&g_items[i], &g_selectedItem) && !BGDL_IS_FINISHED(g_items[i].state))
            (paused ? g_downloader->Resume : g_downloader->Pause)(g_items[i].id);
}

static void MakeNext()
{
    // Each item goes before the previous one.
    for (DWORD i = g_itemCount; i-- > 0;)
        if (BgdlIsSameDownload(&g_items[i], &g_selectedItem) && !BGDL_IS_FINISHED(g_items[i].state))
            g_downloader->MakeNext(g_items[i].id);
}

static void Close()
{
    g_closing = true;
    g_ui.unloadSelf();
}

static void OnConfirmationKey(WORD key)
{
    if (key != VK_PAD_A && key != VK_PAD_B)
        return;
    if (key == VK_PAD_A)
        Remove();
    g_confirmingRemoval = false;
}

static void OnListKey(WORD key)
{
    if (!g_downloadCount)
        return;
    const Download& selected = g_downloads[g_selection];
    if (key == VK_PAD_A && CanPauseOrResume(selected))
        PauseOrResume();
    else if (key == VK_PAD_X)
        g_confirmingRemoval = true;
    else if (key == VK_PAD_Y && CanMakeNext(selected))
        MakeNext();
}

static void OnMovementKey(WORD key)
{
    if (!g_downloadCount)
        return;
    if ((key == VK_PAD_DPAD_UP || key == VK_PAD_LTHUMB_UP) && g_selection > 0)
        Select(g_selection - 1);
    else if ((key == VK_PAD_DPAD_DOWN || key == VK_PAD_LTHUMB_DOWN) && g_selection + 1 < g_downloadCount)
        Select(g_selection + 1);
}

static void OnKey(const XINPUT_KEYSTROKE& key)
{
    if (!(key.Flags & XINPUT_KEYSTROKE_KEYDOWN))
        return;
    const bool wasConfirming = g_confirmingRemoval;
    ReadQueue();
    const bool repeated = (key.Flags & XINPUT_KEYSTROKE_REPEAT) != 0;
    if (g_confirmingRemoval)
    {
        if (!repeated)
            OnConfirmationKey(key.VirtualKey);
    }
    else if (!wasConfirming) // Otherwise, the key answers a question that has ended.
    {
        OnMovementKey(key.VirtualKey);
        if (!repeated)
            OnListKey(key.VirtualKey);
        if (!repeated && key.VirtualKey == VK_PAD_B)
            Close();
    }
    Refresh();
}

static HRESULT OnUiInit(void* deviceContext, XuiHandle* canvas)
{
    Scene scene;
    const HRESULT result = LoadScene(deviceContext, &scene);
    if (FAILED(result))
        return result;
    g_scene = scene;
    *canvas = scene.canvas;
    g_ui.enableInput(g_inputUser, TRUE);
    g_inputEnabled = true;
    Refresh();
    return S_OK;
}

static void OnUpdateFrame()
{
    if (g_closing)
        return;
    if (!g_scene.canvas)
    {
        // Without a scene the view cannot be seen or closed.
        Close();
        return;
    }
    XINPUT_KEYSTROKE key;
    if (g_ui.getKeystroke(g_inputUser, &key) == ERROR_SUCCESS)
        OnKey(key);
    else if (++g_frame % FRAMES_PER_REFRESH == 0)
        Refresh();
}

static void OnShutdown()
{
    if (g_scene.canvas)
        g_ui.destroyObject(g_scene.canvas);
    g_scene.canvas = NULL;
    if (g_inputEnabled)
        g_ui.enableInput(g_inputUser, FALSE);
    g_inputEnabled = false;
}

static void OnInit(const SystemInit& init)
{
    g_inputUser = init.inputUser;
    g_closing = false;
    g_downloadCount = 0;
    g_selection = 0;
    g_firstRow = 0;
    g_confirmingRemoval = false;
}

HRESULT ViewMessageProc(DWORD message, void* first, void* second)
{
    switch (message)
    {
    case SYSTEM_MESSAGE_INIT:
        OnInit(*(const SystemInit*)first);
        *(DWORD*)second = 0;
        return S_OK;
    case SYSTEM_MESSAGE_SHUTDOWN:
        OnShutdown();
        return S_OK;
    case SYSTEM_MESSAGE_UI_INIT:
        return OnUiInit(first, (XuiHandle*)second);
    case SYSTEM_MESSAGE_PERSIST:
        return S_FALSE; // No state to save.
    case SYSTEM_MESSAGE_UPDATE_FRAME:
        OnUpdateFrame();
        return S_OK;
    default:
        return E_NOTIMPL;
    }
}
