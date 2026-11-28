#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <dwmapi.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <limits>
#include <vector>
#include "engine.h"
#include "protocol.h"
#include "themes.h"
#include "performance.h"
#include "transfer_policy.h"
#include "a20_policy.h"
#include "workspace_geometry.h"
#include <ctime>
#include <utility>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "msimg32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {
constexpr UINT_PTR RefreshTimer = 10;
constexpr UINT_PTR SearchTimer = 11;
constexpr int WindowMinWidth = 860;
constexpr int WindowMinHeight = 650;
constexpr wchar_t AppClass[] = L"FASTDOWN_DESKTOP_V1_0";

enum Control : int {
    C_Add = 100, C_Go, C_Resume, C_Pause, C_Stop, C_Retry,
    C_Remove, C_Import, C_Export, C_OpenFolder, C_Url, C_Directory,
    C_BrowseFolder, C_Protocol, C_BrowseTorrent, C_Search,
    C_Themes, C_Layouts, C_Modes, C_List, C_Filter,
    C_NavAll = 200, C_NavActive, C_NavComplete, C_NavPaused, C_NavFailed,
    C_NavExternal, C_NavMusic, C_NavVideos, C_NavArchives,
    C_ShowDetails = 300, C_CopyUrl, C_CopyPath, C_CopyReport,
    C_CopyAll, C_ExportCSV, C_SelectAll, C_ToggleTheme, C_ToggleLayout,
    C_ToggleMode, C_FocusURL, C_FocusSearch, C_Refresh, C_About,
    C_Tools, C_PasteQueue, C_CopyVisible, C_CopyOrigin, C_NextFailed,
    C_ResetView, C_ToggleMetrics, C_ToggleDetails, C_CopySession,
    C_Hold, C_First, C_Last, C_EditSelected, C_Connections,
    C_WhenNow, C_WhenSoon, C_WhenMidnight, C_LimitBase = 400
};

struct RateData {
    std::int64_t previous = 0;
    double rate = 0;
};

struct App {
    HWND window = nullptr;
    HWND search = nullptr, list = nullptr, url = nullptr, directory = nullptr;
    HWND protocol = nullptr, torrent = nullptr, go = nullptr, browseFolder = nullptr;
    HWND theme = nullptr, layout = nullptr, mode = nullptr;
    HWND add = nullptr, resume = nullptr, pause = nullptr, stop = nullptr;
    HWND retry = nullptr, remove = nullptr, import = nullptr, exportButton = nullptr;
    HWND openFolder = nullptr, tools = nullptr;
    HDC paintDC = nullptr;
    HBITMAP paintBitmap = nullptr;
    HGDIOBJ paintOriginal = nullptr;
    SIZE paintSize{};
    std::array<HWND, 9> navigation{};
    std::array<int, 9> navCommands{};
    HFONT font = nullptr, fontSmall = nullptr, fontMedium = nullptr;
    HFONT fontTitle = nullptr, fontStat = nullptr;
    HBRUSH editBrush = nullptr;
    HIMAGELIST rowImages = nullptr;
    HWND hovered = nullptr;
    fd::Manager manager;
    std::vector<fd::Snapshot> snapshots;
    std::vector<fd::Snapshot> visible;
    std::vector<unsigned> displayedIds; // Stable row IDs (A16).
    std::unordered_map<unsigned, std::array<std::wstring, 8>> displayedCells; // A17: value diff cache.
    std::unordered_map<unsigned, RateData> rates;
    std::chrono::steady_clock::time_point lastSample = std::chrono::steady_clock::now();
    std::wstring banner = L"Ready to download";
    int themeIndex = 0, layoutIndex = 0;
    int navIndex = 0, protocolIndex = 0;
    int sortColumn = 0;
    bool descending = false;
    bool composer = false, themesLoaded = false, layoutsLoaded = false;
    int schedule = 0;
    fd::WorkspaceGeometry geo{};
    bool showMetrics = true, showDetails = true;
    int composerTop = 0;
    int totalTasks = 0, active = 0, complete = 0, errors = 0, queued = 0, paused = 0;
    std::int64_t transferred = 0;
    UINT dpi = 96;
    double overallSpeed = 0;
    unsigned refreshMs = 650;
    std::array<double,48> speedHistory{};
    std::size_t speedHead=0;
    std::wstring diskText = L"Disk space: calculating";
    std::chrono::steady_clock::time_point diskReadAt{};
    int left = 0, contentWidth = 0, listTop = 0, summaryTop = 0;
} g;

int S(int value) { return MulDiv(value, static_cast<int>(g.dpi), 96); }
const fd::Theme& T() { return fd::Themes().at(static_cast<std::size_t>(g.themeIndex)); }
const fd::Layout& L() { return fd::Layouts().at(static_cast<std::size_t>(g.layoutIndex)); }

namespace {
constexpr wchar_t PreferencesKey[] = L"Software\\FASTDOWN1.0";
DWORD ReadPreference(const wchar_t* key, DWORD fallback, DWORD maximum) {
    DWORD value = fallback;
    DWORD bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, PreferencesKey, key,
                     RRF_RT_REG_DWORD, nullptr, &value, &bytes) != ERROR_SUCCESS)
        return fallback;
    return value <= maximum ? value : fallback;
}
std::wstring ReadStringPreference(const wchar_t* key) {
    wchar_t value[256]{};
    DWORD bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, PreferencesKey, key,
                     RRF_RT_REG_SZ, nullptr, value, &bytes) != ERROR_SUCCESS)
        return {};
    value[_countof(value) - 1] = L'\0';
    return value;
}
int LookupSavedTheme(const std::vector<fd::Theme>& values, int fallback) {
    const auto name = ReadStringPreference(L"ThemeName");
    if (!name.empty())
        for (std::size_t i = 0; i < values.size(); ++i)
            if (values[i].name == name) return static_cast<int>(i);
    return fallback;
}
int LookupSavedLayout(const std::vector<fd::Layout>& values, int fallback) {
    const auto name = ReadStringPreference(L"LayoutName");
    if (!name.empty())
        for (std::size_t i = 0; i < values.size(); ++i)
            if (values[i].name == name) return static_cast<int>(i);
    return fallback;
}
void PersistAppearance() {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, PreferencesKey, 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    const auto writeNumber = [&](const wchar_t* name, DWORD value) {
        RegSetValueExW(key, name, 0, REG_DWORD,
            reinterpret_cast<const BYTE*>(&value), sizeof(value));
    };
    const auto writeText = [&](const wchar_t* name, const std::wstring& value) {
        RegSetValueExW(key, name, 0, REG_SZ,
            reinterpret_cast<const BYTE*>(value.c_str()),
            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    };
    writeNumber(L"Theme", static_cast<DWORD>(g.themeIndex));
    writeNumber(L"Layout", static_cast<DWORD>(g.layoutIndex));
    writeNumber(L"Mode", static_cast<DWORD>(g.manager.GetMode()));
    writeNumber(L"HttpLimit", g.manager.HttpLimitChoice());
    writeNumber(L"ShowMetrics", g.showMetrics ? 1 : 0);
    writeNumber(L"ShowDetails", g.showDetails ? 1 : 0);
    writeText(L"ThemeName", T().name);
    writeText(L"LayoutName", L().name);
    RegCloseKey(key);
}
void UpdateTitleContrast() {
    const auto& colors = T();
    const int brightness = (GetRValue(colors.bg) * 299 +
        GetGValue(colors.bg) * 587 + GetBValue(colors.bg) * 114) / 1000;
    const BOOL dark = brightness < 170 ? TRUE : FALSE;
    DwmSetWindowAttribute(g.window, static_cast<DWMWINDOWATTRIBUTE>(20),
                          &dark, sizeof(dark));
}
} // namespace


RECT Rect(int x, int y, int width, int height) {
    return RECT{x, y, x + width, y + height};
}

std::wstring ReadText(HWND control) {
    if (!control) return L"";
    int length = GetWindowTextLengthW(control);
    std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
    GetWindowTextW(control, text.data(), length + 1);
    text.resize(length);
    return text;
}

void WriteText(HWND control, const std::wstring& value) {
    if (control) SetWindowTextW(control, value.c_str());
}

std::wstring Trim(std::wstring value) {
    const auto first = value.find_first_not_of(L" \r\n\t");
    if (first == std::wstring::npos) return L"";
    const auto last = value.find_last_not_of(L" \r\n\t");
    return value.substr(first, last - first + 1);
}

std::wstring Lower(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    });
    return value;
}

std::wstring FormatNumber(std::uint64_t value) {
    return std::to_wstring(value);
}

bool ClipboardSet(const std::wstring& value) {
    if (!OpenClipboard(g.window)) return false;
    const SIZE_T size = (value.size() + 1) * sizeof(wchar_t);
    HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!block) { CloseClipboard(); return false; }
    auto* data = static_cast<wchar_t*>(GlobalLock(block));
    if (!data) { GlobalFree(block); CloseClipboard(); return false; }
    memcpy(data, value.c_str(), size);
    GlobalUnlock(block);
    const bool copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, block) != nullptr;
    if (!copied) GlobalFree(block);
    CloseClipboard();
    return copied;
}

std::wstring ClipboardGet() {
    std::wstring result;
    if (!OpenClipboard(g.window)) return result;
    HANDLE handle = GetClipboardData(CF_UNICODETEXT);
    if (handle) {
        const auto* data = static_cast<const wchar_t*>(GlobalLock(handle));
        if (data) {
            const auto count = GlobalSize(handle) / sizeof(wchar_t);
            const auto* end = std::find(data, data + count, L'\0');
            if (end != data + count) result.assign(data, end);
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    return result;
}

void Fill(HDC dc, RECT area, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &area, brush);
    DeleteObject(brush);
}

void Round(HDC dc, RECT area, int radius, COLORREF background, COLORREF stroke) {
    HBRUSH brush = CreateSolidBrush(background);
    HPEN pen = CreatePen(PS_SOLID, 1, stroke);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    RoundRect(dc, area.left, area.top, area.right, area.bottom, radius, radius);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(pen);
    DeleteObject(brush);
}

void Gradient(HDC dc, RECT area, COLORREF first, COLORREF last, int radius) {
    if (area.right <= area.left || area.bottom <= area.top) return;
    HRGN clipping = CreateRoundRectRgn(area.left, area.top, area.right + 1,
                                      area.bottom + 1, radius, radius);
    SelectClipRgn(dc, clipping);
    TRIVERTEX vertices[2]{};
    vertices[0].x = area.left;
    vertices[0].y = area.top;
    vertices[0].Red = static_cast<COLOR16>(GetRValue(first) << 8);
    vertices[0].Green = static_cast<COLOR16>(GetGValue(first) << 8);
    vertices[0].Blue = static_cast<COLOR16>(GetBValue(first) << 8);
    vertices[1].x = area.right;
    vertices[1].y = area.bottom;
    vertices[1].Red = static_cast<COLOR16>(GetRValue(last) << 8);
    vertices[1].Green = static_cast<COLOR16>(GetGValue(last) << 8);
    vertices[1].Blue = static_cast<COLOR16>(GetBValue(last) << 8);
    GRADIENT_RECT mesh{0,1};
    GradientFill(dc, vertices, 2, &mesh, 1, GRADIENT_FILL_RECT_H);
    SelectClipRgn(dc, nullptr);
    DeleteObject(clipping);
}

void DrawLabel(HDC dc, const std::wstring& text, RECT area,
               HFONT font, COLORREF color,
               UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS) {
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    HGDIOBJ previous = SelectObject(dc, font);
    DrawTextW(dc, text.c_str(), -1, &area, flags);
    SelectObject(dc, previous);
}

void OutlineCircle(HDC dc, int centerX, int centerY, int radius, COLORREF color, int width) {
    HPEN pen = CreatePen(PS_SOLID, width, color);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
    Ellipse(dc, centerX - radius, centerY - radius, centerX + radius, centerY + radius);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

bool IsPrimary(int id) { return id == C_Add || id == C_Go || id == C_BrowseTorrent; }

void DrawButton(const DRAWITEMSTRUCT* item) {
    HDC dc = item->hDC;
    const RECT area = item->rcItem;
    const bool active = item->hwndItem == g.hovered;
    const bool down = (item->itemState & ODS_SELECTED) != 0;
    const bool disabled = (item->itemState & ODS_DISABLED) != 0;
    const bool primary = IsPrimary(static_cast<int>(item->CtlID));
    const int radius = S(L().radius);
    const auto channel = fd::a20::ContrastTextChannel(
        GetRValue(T().accent), GetGValue(T().accent), GetBValue(T().accent));
    const COLORREF primaryText = RGB(channel, channel, channel);
    COLORREF base = primary ? T().accent : T().raised;
    if (down) base = fd::Blend(base, T().bg, 24);
    else if (active) base = fd::Blend(base, T().accent, primary ? 10 : 15);
    if (disabled) base = fd::Blend(base, T().panel, 70);
    const bool navigation = item->CtlID >= C_NavAll && item->CtlID <= C_NavArchives;
    Fill(dc, area, navigation ? T().sidebar : (item->CtlID == C_Go || item->CtlID == C_BrowseFolder || item->CtlID == C_BrowseTorrent ? T().panel : T().bg));
    if (navigation) {
        const int index = static_cast<int>(item->CtlID) - C_NavAll;
        base = index == g.navIndex ? T().hover : (active ? T().raised : T().sidebar);
    }
    if (primary && !disabled) {
        Gradient(dc, area, base, fd::Blend(base, T().sidebar, 10), radius);
    } else {
        Round(dc, area, radius, base, navigation ? base : T().border);
    }
    if (navigation && static_cast<int>(item->CtlID) - C_NavAll == g.navIndex) {
        Fill(dc, RECT{area.left,area.top + S(7),area.left + S(3),area.bottom - S(7)}, T().accent);
    }
    wchar_t caption[100]{};
    GetWindowTextW(item->hwndItem, caption, static_cast<int>(_countof(caption)));
    RECT label = area;
    if (navigation) label.left += S(32);
    if (item->CtlID == C_Add) {
        OutlineCircle(dc, area.left + S(20), (area.top + area.bottom) / 2,
                      S(10), primaryText, S(2));
        RECT vertical = Rect(area.left + S(19), (area.top + area.bottom) / 2 - S(5), S(2), S(10));
        RECT horizontal = Rect(area.left + S(15), (area.top + area.bottom) / 2 - S(1), S(10), S(2));
        Fill(dc, vertical, primaryText);
        Fill(dc, horizontal, primaryText);
        label.left += S(24);
    }
    if (navigation) {
        RECT glyph = Rect(area.left + S(13), (area.top + area.bottom) / 2 - S(5), S(10), S(10));
        Round(dc, glyph, S(5),
              static_cast<int>(item->CtlID) - C_NavAll == g.navIndex ? T().accent : T().muted,
              base);
    }
    DrawLabel(dc, caption, label, g.fontMedium,
              disabled ? T().muted : primary ? primaryText : T().text,
              navigation ? DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS
                         : DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (item->itemState & ODS_FOCUS) {
        RECT inner = area;
        InflateRect(&inner, -S(4), -S(4));
        DrawFocusRect(dc, &inner);
    }
}

LRESULT CALLBACK ButtonSubclass(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                 UINT_PTR, DWORD_PTR) {
    if (message == WM_MOUSEMOVE) {
        if (g.hovered != window) {
            HWND previous = g.hovered;
            g.hovered = window;
            if (previous) InvalidateRect(previous, nullptr, FALSE);
            InvalidateRect(window, nullptr, FALSE);
        }
        TRACKMOUSEEVENT tracking{};
        tracking.cbSize = sizeof(tracking);
        tracking.dwFlags = TME_LEAVE;
        tracking.hwndTrack = window;
        TrackMouseEvent(&tracking);
    } else if (message == WM_MOUSELEAVE) {
        if (g.hovered == window) g.hovered = nullptr;
        InvalidateRect(window, nullptr, FALSE);
    } else if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(window, ButtonSubclass, 1);
    }
    return DefSubclassProc(window, message, wp, lp);
}

HWND ControlWindow(const wchar_t* type, const wchar_t* caption, DWORD style, int id,
                   DWORD ex = 0) {
    HWND control = CreateWindowExW(ex, type, caption, WS_CHILD | WS_VISIBLE | style,
                                   0, 0, 80, 30, g.window,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                   GetModuleHandleW(nullptr), nullptr);
    if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g.font), TRUE);
    return control;
}

HWND Button(const wchar_t* caption, int id) {
    HWND control = ControlWindow(L"BUTTON", caption, BS_OWNERDRAW | WS_TABSTOP, id);
    if (control) SetWindowSubclass(control, ButtonSubclass, 1, 0);
    return control;
}

HWND Combo(int id) {
    return ControlWindow(L"COMBOBOX", L"", CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, id);
}

HWND Edit(const wchar_t* initial, int id) {
    return ControlWindow(L"EDIT", initial, ES_AUTOHSCROLL | WS_TABSTOP, id, WS_EX_CLIENTEDGE);
}

void SetFont(HWND control, HFONT font) {
    if (control && font) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
}

void AddCombo(HWND control, const wchar_t* value) {
    SendMessageW(control, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(value));
}

void CreateFonts() {
    auto make = [](int size, int weight) -> HFONT {
        return CreateFontW(-S(size), 0, 0, 0, weight, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    };
    g.font = make(15, FW_NORMAL);
    g.fontSmall = make(12, FW_NORMAL);
    g.fontMedium = make(14, FW_SEMIBOLD);
    g.fontTitle = make(25, FW_BOLD);
    g.fontStat = make(24, FW_BOLD);
}

void RebuildListRowHeight() {
    if (!g.list) return;
    HIMAGELIST next = ImageList_Create(S(1), S(std::max(36, L().rowHeight)), ILC_COLOR32, 1, 1);
    if (!next) return;
    HIMAGELIST previous = ListView_SetImageList(g.list, next, LVSIL_SMALL);
    g.rowImages = next;
    if (previous) ImageList_Destroy(previous);
}

void ApplyTheme() {
    if (g.editBrush) DeleteObject(g.editBrush);
    g.editBrush = CreateSolidBrush(T().raised);
    if (g.list) {
        ListView_SetBkColor(g.list, T().panel);
        ListView_SetTextBkColor(g.list, T().panel);
        ListView_SetTextColor(g.list, T().text);
    }
    for (HWND control : {g.search,g.list,g.url,g.directory,g.protocol,g.theme,g.layout,g.mode})
        if (control) InvalidateRect(control, nullptr, TRUE);
    for (HWND control : {g.add,g.resume,g.pause,g.stop,g.retry,g.remove,g.import,
                         g.exportButton,g.openFolder,g.tools,g.go,g.browseFolder,g.torrent})
        if (control) InvalidateRect(control, nullptr, FALSE);
    UpdateTitleContrast();
    for (HWND control : g.navigation) if (control) InvalidateRect(control, nullptr, FALSE);
    if (g.window) InvalidateRect(g.window, nullptr, FALSE);
}

void ShowComposer(bool show) {
    g.composer = show;
    for (HWND control : {g.url,g.directory,g.protocol,g.browseFolder,g.torrent,g.go}) {
        if (control) ShowWindow(control, show ? SW_SHOW : SW_HIDE);
    }
    if (show && g.torrent) ShowWindow(g.torrent,
        g.protocolIndex == 5 ? SW_SHOW : SW_HIDE);
    if (g.window) {
        UpdateTitleContrast();
        SendMessageW(g.window, WM_SIZE, 0, 0);
    }
}

void LayoutWindows() {
    if (!g.window || !g.list) return;
    RECT screen{};
    GetClientRect(g.window, &screen);
    const int width = screen.right;
    const int height = screen.bottom;
    const auto d = fd::MeasureWorkspace(MulDiv(width, 96, g.dpi), MulDiv(height, 96, g.dpi),
        L().sidebar, L().navPitch, L().gap, L().toolbarHeight, L().railRight,
        L().metricsBottom, L().compact, g.showMetrics, g.composer);
    g.geo = d;
    const int sidebar = S(d.rail), origin = S(d.railX);
    const int left = S(d.left), available = S(d.width), right = left + available;
    g.left = left;
    g.contentWidth = available;
    const HWND toolbar[] = {g.add,g.resume,g.pause,g.stop,g.retry,
                            g.tools};
    int x = 0;
    for (std::size_t i = 0; i < fd::ActionWidths.size(); ++i) {
        if (d.wrap && i == 5) x = 0;
        const int y = d.toolbarY + (d.wrap && i >= 5 ? d.buttonHeight + L().gap : 0);
        MoveWindow(toolbar[i], left + S(x), S(y), S(fd::ActionWidths[i]), S(d.buttonHeight), TRUE);
        x += fd::ActionWidths[i] + L().gap;
    }
    for (int i = 0; i < 9; ++i)
        MoveWindow(g.navigation[i], origin + S(12), S(d.navStart + i*d.navPitch),
                   sidebar - S(24), S(d.navPitch - 3), TRUE);
    const HWND settings[] = {g.theme, g.layout, g.mode};
    for (int i = 0; i < 3; ++i)
        MoveWindow(settings[i], origin + S(15), S(d.settingsTop + 25 + i*53),
                   sidebar - S(30), S(260), TRUE);
    MoveWindow(g.search, right-S(d.searchWidth), S(20), S(d.searchWidth), S(31), TRUE);
    g.composerTop = S(d.composerTop);
    if (g.composer) {
        const int top = g.composerTop;
        MoveWindow(g.url, left+S(16), top+S(33), available-S(166), S(43), TRUE);
        MoveWindow(g.go, right-S(138), top+S(33), S(123), S(39), TRUE);
        const int folderW = available-S(g.protocolIndex==5 ? 400 : 271);
        const int protocolX = left+folderW+S(108);
        MoveWindow(g.directory, left+S(16), top+S(98), folderW, S(29), TRUE);
        MoveWindow(g.browseFolder, left+folderW+S(23), top+S(98), S(77), S(29), TRUE);
        MoveWindow(g.protocol, protocolX, top+S(98), S(145), S(250), TRUE);
        MoveWindow(g.torrent, right-S(137), top+S(98), S(122), S(29), TRUE);
    }
    g.summaryTop = S(d.metricsTop);
    g.listTop = S(d.listTop);
    MoveWindow(g.list, left, g.listTop, available, std::max(1, S(d.listBottom)-g.listTop), TRUE);
    const int name = L().nameShare ? L().nameShare : (L().wide ? 27 : 22);
    const int proportions[] = {g.showDetails ? name : 40, 9, 12, 12, 10, 9, 8,
                               g.showDetails ? 40-name : 0};
    const int usableWidth = std::max(0, available - GetSystemMetricsForDpi(SM_CXVSCROLL, g.dpi) - 2);
    int prior = 0;
    for (int i = 0; i < 8; ++i) {
        ListView_SetColumnWidth(g.list, i, fd::a20::ColumnPixels(usableWidth, prior, proportions[i]));
        prior += proportions[i];
    }
    InvalidateRect(g.window, nullptr, FALSE);
}

void UpdateDiskSpace(bool force = false) {
    const auto now = std::chrono::steady_clock::now();
    if (!force && std::chrono::duration<double>(now - g.diskReadAt).count() < 5.0) return;
    g.diskReadAt = now;
    const std::wstring path = ReadText(g.directory);
    ULARGE_INTEGER available{}, total{}, totalFree{};
    if (path.empty() || !GetDiskFreeSpaceExW(path.c_str(), &available, &total, &totalFree)) {
        g.diskText = L"Disk space: unavailable";
        return;
    }
    const int used = total.QuadPart
        ? static_cast<int>(100.0 * (total.QuadPart - std::min(total.QuadPart, totalFree.QuadPart)) / total.QuadPart)
        : 0;
    g.diskText = L"Disk used: " + std::to_wstring(std::clamp(used,0,100)) +
                 L"%  |  Free: " + fd::HumanBytes(static_cast<std::int64_t>(available.QuadPart));
}

void DrawStat(HDC dc, int x, int y, int width, int height,
              const std::wstring& title, const std::wstring& number,
              COLORREF accent) {
    const RECT area = Rect(x, y, width, height);
    Round(dc, area, S(L().radius), T().panel, T().border);
    const RECT accentBar = Rect(x + S(16), y + S(18), S(3), S(43));
    Fill(dc, accentBar, accent);
    DrawLabel(dc, title, Rect(x + S(30), y + S(13), width - S(44), S(23)),
              g.fontSmall, T().muted);
    DrawLabel(dc, number, Rect(x + S(30), y + S(34), width - S(44), S(31)),
              g.fontStat, T().text);
}

void ReleasePaintBuffer() {
    if (!g.paintDC) return;
    if (g.paintOriginal) SelectObject(g.paintDC, g.paintOriginal);
    if (g.paintBitmap) DeleteObject(g.paintBitmap);
    DeleteDC(g.paintDC);
    g.paintDC = nullptr;
    g.paintBitmap = nullptr;
    g.paintOriginal = nullptr;
    g.paintSize = {};
}

HDC PaintBuffer(HDC screen, int width, int height) {
    if (g.paintDC && g.paintSize.cx == width && g.paintSize.cy == height) return g.paintDC;
    ReleasePaintBuffer();
    g.paintDC = CreateCompatibleDC(screen);
    if (g.paintDC) g.paintBitmap = CreateCompatibleBitmap(screen, width, height);
    if (g.paintBitmap) g.paintOriginal = SelectObject(g.paintDC, g.paintBitmap);
    if (!g.paintOriginal || g.paintOriginal == HGDI_ERROR) {
        g.paintOriginal = nullptr;
        ReleasePaintBuffer();
        return screen;
    }
    g.paintSize = {width, height};
    return g.paintDC;
}

void Paint(HWND window) {
    PAINTSTRUCT ps{};
    HDC screenDC = BeginPaint(window, &ps);
    RECT client{};
    GetClientRect(window, &client);
    if (client.right <= 0 || client.bottom <= 0) { EndPaint(window, &ps); return; }
    HDC dc = PaintBuffer(screenDC, client.right, client.bottom);
    const int clip = SaveDC(dc);
    if (clip) IntersectClipRect(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right, ps.rcPaint.bottom);
    Fill(dc, client, T().bg);
    const int sidebar = S(g.geo.rail), origin = S(g.geo.railX);
    const int left = g.left, width = g.contentWidth;
    Fill(dc, Rect(origin,0,sidebar,client.bottom), T().sidebar);
    Fill(dc, Rect(L().railRight ? origin : sidebar-S(1),0,S(1),client.bottom), T().border);
    Fill(dc, Rect(left,S(65),width,S(1)), T().border);
    Round(dc, Rect(origin+S(14),S(21),S(32),S(32)), S(9), T().accent, T().accent);
    const auto c = fd::a20::ContrastTextChannel(GetRValue(T().accent),GetGValue(T().accent),GetBValue(T().accent));
    HPEN mark = CreatePen(PS_SOLID, std::max(1,S(2)), RGB(c,c,c));
    if (mark) {
        auto old = SelectObject(dc, mark);
        POINT arrow[] = {{origin+S(30),S(27)},{origin+S(30),S(40)},{origin+S(24),S(34)}};
        Polyline(dc,arrow,3); MoveToEx(dc,origin+S(30),S(40),nullptr); LineTo(dc,origin+S(37),S(33));
        MoveToEx(dc,origin+S(22),S(44),nullptr); LineTo(dc,origin+S(39),S(44));
        SelectObject(dc,old); DeleteObject(mark);
    }
    DrawLabel(dc,L"FASTDOWN1.0",Rect(origin+S(53),S(19),sidebar-S(57),S(36)),g.fontMedium,T().text);
    DrawLabel(dc,L"LIBRARY",Rect(origin+S(19),S(75),sidebar-S(34),S(24)),g.fontSmall,T().muted);
    const int settingsTop = S(g.geo.settingsTop);
    Fill(dc,Rect(origin+S(14),settingsTop-S(8),sidebar-S(28),S(1)),T().border);
    const wchar_t* labels[] = {L"Color theme", L"Layout style", L"Download mode"};
    for (int i=0; i<3; ++i)
        DrawLabel(dc,labels[i],Rect(origin+S(15),settingsTop+S(4+i*53),sidebar-S(30),S(19)),g.fontSmall,T().muted);
    DrawLabel(dc,L"Transfer desk",Rect(left,S(6),width-S(g.geo.searchWidth+20),S(38)),g.fontTitle,T().text);
    DrawLabel(dc,g.manager.QueueHeld() ? L"Queue on hold" : L"Download manager",
              Rect(left,S(41),width-S(g.geo.searchWidth+20),S(17)),g.fontSmall,
              g.manager.QueueHeld() ? T().warning : T().muted);
    const int summaryTop = g.summaryTop;
    if (g.composer) {
        const int composerTop = g.composerTop;
        Round(dc, Rect(left,composerTop,width,S(140)), S(L().radius), T().panel, T().border);
        DrawLabel(dc, L"NEW DOWNLOAD", Rect(left+S(20),composerTop+S(9),S(220),S(23)),
                  g.fontMedium, T().text);
        DrawLabel(dc, L"Destination", Rect(left+S(20),composerTop+S(80),S(200),S(18)),
                  g.fontSmall, T().muted);
        DrawLabel(dc, L"Protocol", Rect(left+width-S(g.protocolIndex==5 ? 292 : 163),composerTop+S(80),S(130),S(18)),
                  g.fontSmall, T().muted);
    }
    if (g.showMetrics) {
        const int gap = S(L().gap);
        const int cardWidth = (width - 3 * gap) / 4;
        const int cardHeight = S(L().compact ? 70 : 87);
        const std::array<std::wstring, 4> labels{L"All tasks", L"Active", L"Completed", L"Transfer rate"};
        const std::array<std::wstring, 4> values{FormatNumber(g.totalTasks), FormatNumber(g.active),
                                               FormatNumber(g.complete), fd::HumanRate(g.overallSpeed)};
        const std::array<std::wstring, 3> sublabels{L"Queued " + FormatNumber(g.queued),
            L"Paused " + FormatNumber(g.paused), L"Failed " + FormatNumber(g.errors)};
        const std::array<COLORREF, 4> colors{T().accent, T().success, T().warning, T().accent};
        const std::array<std::array<int, 4>, 6> order{{
            {{0,1,2,3}}, {{3,1,0,2}}, {{1,3,0,2}}, {{2,0,1,3}}, {{0,3,2,1}}, {{3,2,1,0}}
        }};
        for (int slot = 0; slot < 4; ++slot) {
            const int metric = order[L().cardOrder][slot];
            const int x = left + slot * (cardWidth + gap);
            DrawStat(dc, x, summaryTop, cardWidth, cardHeight, labels[metric], values[metric], colors[metric]);
            if (metric != 3 && !L().compact) {
                DrawLabel(dc,sublabels[metric],Rect(x+S(30),summaryTop+S(65),cardWidth-S(40),S(18)),
                          g.fontSmall,metric == 2 && g.errors ? T().danger : T().muted);
            }
            if (metric != 3 || L().compact || cardWidth < S(100)) continue;
            const int graphX = x+S(30), graphY = summaryTop+S(77), graphW = cardWidth-S(46);
            const double peak = std::max(1.0,*std::max_element(g.speedHistory.begin(),g.speedHistory.end()));
            Fill(dc, Rect(graphX, graphY, graphW, S(1)), T().border);
            std::array<POINT,48> points{};
            for (std::size_t i=0; i<points.size(); ++i) {
                const auto rate=g.speedHistory[(g.speedHead+i)%points.size()];
                points[i]={graphX+static_cast<LONG>(i*graphW/(points.size()-1)),
                          graphY-static_cast<LONG>(S(10)*rate/peak)};
            }
            HPEN pen=CreatePen(PS_SOLID, S(1), T().accent);
            if (pen) {
                HGDIOBJ oldPen=SelectObject(dc,pen);
                Polyline(dc,points.data(),static_cast<int>(points.size()));
                SelectObject(dc,oldPen);
                DeleteObject(pen);
            }
        }
    }
    DrawLabel(dc, L"Transfer queue", Rect(left,g.listTop-S(31),S(400),S(27)),
              g.fontMedium,T().text);
    DrawLabel(dc, std::to_wstring(g.visible.size()) + L" shown",
              Rect(left+width-S(120),g.listTop-S(28),S(120),S(24)),
              g.fontSmall,T().muted,DT_RIGHT|DT_VCENTER|DT_SINGLELINE);
    Fill(dc, Rect(left-S(18),client.bottom-S(44),width+S(36),S(44)), T().panel);
    Fill(dc, Rect(left-S(18),client.bottom-S(44),width+S(36),S(1)), T().border);
    DrawLabel(dc, g.banner, Rect(left,client.bottom-S(44),S(300),S(36)),
              g.fontSmall,T().text);
    DrawLabel(dc, L"HTTP slots " + std::to_wstring(g.manager.ActiveHttp()) + L"/" + std::to_wstring(g.manager.HttpLimit()) +
              L"   |   Transferred: " + fd::HumanBytes(g.transferred) +
              L"   |   " + g.diskText,
              Rect(left+S(255),client.bottom-S(44),width-S(265),S(36)),
              g.fontSmall,T().muted,DT_RIGHT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS);
    if (clip) RestoreDC(dc, clip);
    if (dc != screenDC)
        BitBlt(screenDC, ps.rcPaint.left, ps.rcPaint.top,
               ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top,
               dc, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
    EndPaint(window,&ps);
}

bool ShowFileDialog(std::wstring& output, const wchar_t* title,
                    const wchar_t* filter, bool save) {
    wchar_t filename[MAX_PATH]{};
    OPENFILENAMEW file{};
    file.lStructSize = sizeof(file);
    file.hwndOwner = g.window;
    file.lpstrTitle = title;
    file.lpstrFilter = filter;
    file.lpstrFile = filename;
    file.nMaxFile = _countof(filename);
    file.nFilterIndex = 1;
    file.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
                 (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (!(save ? GetSaveFileNameW(&file) : GetOpenFileNameW(&file))) return false;
    output = filename;
    return true;
}

std::wstring SelectDirectory() {
    BROWSEINFOW browse{};
    browse.hwndOwner = g.window;
    browse.lpszTitle = L"Select the download destination";
    browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE id = SHBrowseForFolderW(&browse);
    if (!id) return L"";
    wchar_t filename[MAX_PATH]{};
    const BOOL ok = SHGetPathFromIDListW(id, filename);
    CoTaskMemFree(id);
    return ok ? filename : L"";
}

void BrowseTorrent() {
    std::wstring filename;
    if (!ShowFileDialog(filename, L"Select a BitTorrent file",
                        L"BitTorrent files (*.torrent)\0*.torrent\0All files (*.*)\0*.*\0", false)) return;
    if (!fd::IsLocalTorrentFile(filename)) {
        MessageBoxW(g.window, L"Please select an existing .torrent file.",
                    L"FASTDOWN", MB_ICONWARNING);
        return;
    }
    WriteText(g.url, filename);
    g.protocolIndex = 5;
    SendMessageW(g.protocol, CB_SETCURSEL, 5, 0);
    WriteText(g.go, L"Start download");
    g.banner = L"Torrent selected - FASTDOWN internal BT engine";
    InvalidateRect(g.window,nullptr,FALSE);
}

std::wstring DefaultDownloadFolder() {
    wchar_t profile[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(g.window, CSIDL_PROFILE, nullptr, 0, profile))) {
        return std::wstring(profile) + L"\\Downloads";
    }
    return L"C:\\Users\\Public\\Downloads";
}

unsigned SelectedID() {
    if (!g.list) return 0;
    const int row = ListView_GetNextItem(g.list,-1,LVNI_SELECTED);
    if (row < 0 || row >= static_cast<int>(g.visible.size())) return 0;
    return g.visible[static_cast<std::size_t>(row)].id;
}

const fd::Snapshot* SelectedTask() {
    const int row = ListView_GetNextItem(g.list, -1, LVNI_SELECTED);
    return row >= 0 && static_cast<std::size_t>(row) < g.visible.size() ? &g.visible[row] : nullptr;
}

double Rate(unsigned id) {
    auto found = g.rates.find(id);
    return found == g.rates.end() ? 0.0 : found->second.rate;
}

std::wstring TaskName(const fd::Snapshot& snapshot) {
    const auto& name=snapshot.displayName;
    if (fd::policy::OpaqueGuidName(name)) return L"Download " + std::to_wstring(snapshot.id) + L" (URL ID)";
    return name.empty()?fd::FilenameFromUrl(snapshot.url):name;
}
std::wstring Category(const fd::Snapshot& snapshot) {
    const std::wstring file = Lower(TaskName(snapshot));
    const auto dot = file.find_last_of(L'.');
    if (dot == std::wstring::npos) return L"Other";
    const std::wstring ext = file.substr(dot);
    if (ext == L".mp3" || ext == L".wav" || ext == L".flac" || ext == L".ogg" ||
        ext == L".aac" || ext == L".m4a") return L"Music";
    if (ext == L".mp4" || ext == L".mkv" || ext == L".mov" || ext == L".avi" ||
        ext == L".webm") return L"Videos";
    if (ext == L".zip" || ext == L".7z" || ext == L".rar" || ext == L".tar" ||
        ext == L".gz" || ext == L".iso") return L"Archives";
    if (ext == L".pdf" || ext == L".docx" || ext == L".txt" || ext == L".xlsx")
        return L"Documents";
    if (ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".webp")
        return L"Images";
    return L"Other";
}

bool InFilter(const fd::Snapshot& item) {
    switch (g.navIndex) {
    case 1: return item.state == fd::State::Downloading || item.state == fd::State::Probing ||
                   item.state == fd::State::Queued;
    case 2: return item.state == fd::State::Complete;
    case 3: return item.state == fd::State::Paused;
    case 4: return item.state == fd::State::Failed || item.state == fd::State::Cancelled;
    case 5: return item.state == fd::State::HandedOff;
    case 6: return Category(item) == L"Music";
    case 7: return Category(item) == L"Videos";
    case 8: return Category(item) == L"Archives";
    default: return true;
    }
}

std::wstring Eta(const fd::Snapshot& task) {
    if (task.state == fd::State::Complete) return L"Done";
    const auto rounded=fd::policy::EtaSeconds(task.done,task.total,Rate(task.id));
    if(rounded<0)return L"--";
    if (rounded < 60) return std::to_wstring(rounded) + L"s";
    if (rounded < 3600) return std::to_wstring(rounded/60) + L"m " +
                              std::to_wstring(rounded%60) + L"s";
    return std::to_wstring(rounded/3600) + L"h " + std::to_wstring((rounded/60)%60) + L"m";
}

int Compare(const fd::Snapshot& a, const fd::Snapshot& b, int column) {
    auto textcmp = [](const std::wstring& x, const std::wstring& y) -> int {
        const int result = _wcsicmp(x.c_str(), y.c_str());
        return result < 0 ? -1 : result > 0 ? 1 : 0;
    };
    switch (column) {
    case 0: return textcmp(TaskName(a), TaskName(b));
    case 1: return (a.total > b.total) - (a.total < b.total);
    case 2: return (a.state > b.state) - (a.state < b.state);
    case 3: {
        const double pa = a.total ? static_cast<double>(a.done) / a.total : 0;
        const double pb = b.total ? static_cast<double>(b.done) / b.total : 0;
        return (pa > pb) - (pa < pb);
    }
    case 4: return (Rate(a.id) > Rate(b.id)) - (Rate(a.id) < Rate(b.id));
    case 5: return textcmp(fd::ProtocolName(a.url), fd::ProtocolName(b.url));
    case 6: {
        auto eta=[](const fd::Snapshot& x){
            if(x.state==fd::State::Complete)return std::int64_t{0};
            auto value=fd::policy::EtaSeconds(x.done,x.total,Rate(x.id));
            return value<0?(std::numeric_limits<std::int64_t>::max)():value;
        };
        const auto ea=eta(a),eb=eta(b);return (ea>eb)-(ea<eb);
    }
    case 7: return textcmp(a.message,b.message);
    default: return 0;
    }
}

void SetCell(int row, int column, const std::wstring& value) {
    ListView_SetItemText(g.list, row, column, const_cast<LPWSTR>(value.c_str()));
}

// A16: separate identity/order changes from progress updates.
// Retain selected row, top index and selection focus while in-flight progress changes.
bool SameDisplayedTaskOrder() {
    if (g.displayedIds.size() != g.visible.size()) return false;
    for (std::size_t i = 0; i < g.visible.size(); ++i)
        if (g.displayedIds[i] != g.visible[i].id) return false;
    return true;
}

// A17: update only cells whose visible contents changed. This avoids sending
// repeated Win32 list notifications while the queue is idle.
void SetCellCached(unsigned id, int row, int column, const std::wstring& value) {
    auto& values = g.displayedCells[id];
    if (values[static_cast<std::size_t>(column)] == value) return;
    values[static_cast<std::size_t>(column)] = value;
    SetCell(row, column, value);
}
void UpdateDisplayedRow(int row, const fd::Snapshot& item) {
    SetCellCached(item.id,row,0,TaskName(item));
    SetCellCached(item.id,row,7,item.message);
    SetCellCached(item.id,row,1,item.total > 0 ? fd::HumanBytes(item.total) : L"--");
    SetCellCached(item.id,row,2,fd::StateName(item.state));
    if (item.total > 0)
        SetCellCached(item.id,row,3,std::to_wstring(fd::performance::CompletionBasisPoints(item.done,item.total) / 100u) + L"%");
    else
        SetCellCached(item.id,row,3,item.state == fd::State::HandedOff ? L"External" : L"--");
    SetCellCached(item.id,row,4,item.state == fd::State::Downloading ? fd::HumanRate(Rate(item.id)) : L"--");
    SetCellCached(item.id,row,5,fd::ProtocolName(item.url));
    SetCellCached(item.id,row,6,Eta(item));
}

void PopulateQueue() {
    const unsigned oldSelection = SelectedID();
    const int oldTop = ListView_GetTopIndex(g.list);
    const std::wstring search = Lower(Trim(ReadText(g.search)));
    g.visible.clear();
    g.visible.reserve(g.snapshots.size());
    for (const auto& item : g.snapshots) {
        if (!InFilter(item)) continue;
        if (!search.empty()) {
            const std::wstring haystack = Lower(TaskName(item) + L" " + item.url + L" " + item.destination + L" " + item.message);
            if (haystack.find(search) == std::wstring::npos) continue;
        }
        g.visible.push_back(item);
    }
    std::stable_sort(g.visible.begin(),g.visible.end(),[](const auto& a,const auto& b) {
        const int compare = Compare(a,b,g.sortColumn);
        if (compare == 0) return a.id < b.id;
        return g.descending ? compare > 0 : compare < 0;
    });
    const bool rebuild = !SameDisplayedTaskOrder();
    SendMessageW(g.list,WM_SETREDRAW,FALSE,0);
    if (rebuild) {
        ListView_DeleteAllItems(g.list);
        g.displayedIds.clear();
        g.displayedCells.clear();
        g.displayedIds.reserve(g.visible.size());
    }
    int selectedRow = -1;
    for (int row=0; row<static_cast<int>(g.visible.size()); ++row) {
        const auto& item = g.visible[static_cast<std::size_t>(row)];
        if (rebuild) {
            LVITEMW lv{};
            lv.mask = LVIF_TEXT | LVIF_PARAM;
            lv.iItem = row;
            lv.lParam = static_cast<LPARAM>(item.id);
            std::wstring name = TaskName(item);
            lv.pszText = name.data();
            ListView_InsertItem(g.list, &lv);
            g.displayedIds.push_back(item.id);
        }
        UpdateDisplayedRow(row,item);
        if (item.id == oldSelection) selectedRow = row;
    }
    if (rebuild) {
        if (selectedRow >= 0)
            ListView_SetItemState(g.list, selectedRow, LVIS_SELECTED | LVIS_FOCUSED,
                                  LVIS_SELECTED | LVIS_FOCUSED);
        if (!g.visible.empty()) ListView_EnsureVisible(g.list,
            std::min(oldTop, static_cast<int>(g.visible.size()) - 1), FALSE);
    }
    SendMessageW(g.list,WM_SETREDRAW,TRUE,0);
    InvalidateRect(g.list,nullptr,FALSE);
}

void Refresh(bool force = false) {
    auto now = std::chrono::steady_clock::now();
    const double dt = std::chrono::duration<double>(now-g.lastSample).count();
    if (!force && dt < 0.3) return;
    if (!force && IsIconic(g.window)) return;
    auto current = g.manager.List();
    g.totalTasks = static_cast<int>(current.size());
    g.active = g.complete = g.errors = g.queued = g.paused = 0;
    g.transferred = 0;
    double total = 0;
    for (const auto& item : current) {
        g.active += item.state == fd::State::Downloading || item.state == fd::State::Probing;
        g.complete += item.state == fd::State::Complete;
        g.errors += item.state == fd::State::Failed;
        g.queued += item.state == fd::State::Queued;
        g.paused += item.state == fd::State::Paused;
        g.transferred = fd::performance::ClampedSnapshotBytes(g.transferred, item.done);
        auto inserted = g.rates.try_emplace(item.id, RateData{item.done,0});
        auto& rate = inserted.first->second;
        if (dt >= 0.3) {
            const auto delta=fd::policy::TransferDelta(rate.previous,item.done);
            rate.rate = item.state == fd::State::Downloading && item.done>=rate.previous
                ? fd::policy::SmoothedRate(rate.rate,delta,dt) : 0;
        }
        if (dt >= 0.3) rate.previous = item.done;
        if (item.state != fd::State::Downloading) rate.rate=0;
        total += rate.rate;
    }
    if (dt >= 0.3) g.lastSample = now;
    if(g.rates.size()>current.size()) {
        std::unordered_set<unsigned> liveIds;
        liveIds.reserve(current.size());
        for(const auto& item:current)liveIds.insert(item.id);
        for(auto it=g.rates.begin();it!=g.rates.end();) {
            if(liveIds.find(it->first)==liveIds.end())it=g.rates.erase(it);else ++it;
        }
    }
    const bool active = g.active != 0 || g.queued != 0;
    const unsigned refresh=fd::policy::DashboardRefreshMs(active,IsIconic(g.window)!=FALSE);
    if(refresh!=g.refreshMs){SetTimer(g.window,RefreshTimer,refresh,nullptr);g.refreshMs=refresh;}
    g.overallSpeed = total;
    if(dt>=0.3) {g.speedHistory[g.speedHead]=total; g.speedHead=(g.speedHead+1)%g.speedHistory.size();}
    UpdateDiskSpace();
    g.snapshots = std::move(current);
    PopulateQueue();
    InvalidateRect(g.window,nullptr,FALSE);
}

bool ProtocolMatches(const std::wstring& link) {
    const fd::Protocol detected = fd::Detect(link);
    switch (g.protocolIndex) {
    case 0: return detected != fd::Protocol::Unsupported;
    case 1: return detected == fd::Protocol::Http && !fd::IsSecureHttpUrl(link);
    case 2: return fd::IsSecureHttpUrl(link);
    case 3: return detected == fd::Protocol::Magnet;
    case 4: return detected == fd::Protocol::Ed2k;
    case 5: return detected == fd::Protocol::Torrent;
    case 6: return detected == fd::Protocol::Ftp;
    case 7: return detected == fd::Protocol::Ftps;
    case 8: return detected == fd::Protocol::Sftp;
    default: return false;
    }
}

fd::TransferQueue::Time ScheduledTime(int choice) {
    using Clock = std::chrono::system_clock;
    const auto now = Clock::now();
    if (choice == 1) return now + std::chrono::minutes(15);
    if (choice == 2) {
        const auto time = Clock::to_time_t(now);
        std::tm local{};
        if (localtime_s(&local, &time) == 0) {
            ++local.tm_mday;
            local.tm_hour = local.tm_min = local.tm_sec = 0;
            local.tm_isdst = -1;
            const auto midnight = std::mktime(&local);
            if (midnight != -1) return Clock::from_time_t(midnight);
        }
        return fd::TransferQueue::Time::max();
    }
    return {};
}

void AddSourcesText(const std::wstring& input) {
    const std::wstring folder = Trim(ReadText(g.directory));
    if (Trim(input).empty()) {
        MessageBoxW(g.window,L"Enter a URL, Magnet link or select a .torrent file.",
                    L"FASTDOWN",MB_OK|MB_ICONINFORMATION);
        return;
    }
    if (folder.empty()) {
        MessageBoxW(g.window,L"Select a download destination first.",L"FASTDOWN",MB_ICONWARNING);
        return;
    }
    std::error_code directoryError;
    std::filesystem::create_directories(std::filesystem::path(folder), directoryError);
    if (directoryError) {
        MessageBoxW(g.window,L"Cannot create the selected download directory.",L"FASTDOWN",MB_ICONERROR);
        return;
    }
    const auto earliest = ScheduledTime(g.schedule);
    if (earliest == fd::TransferQueue::Time::max()) {
        MessageBoxW(g.window,L"Cannot determine local midnight.",L"FASTDOWN1.0",MB_ICONWARNING);
        return;
    }
    const std::wstring timing = g.schedule == 1 ? L"Scheduled in 15 minutes" :
                               g.schedule == 2 ? L"Scheduled for local midnight" : L"";
    std::size_t position = 0;
    unsigned added = 0, rejected = 0;
    while (position < input.size()) {
        const std::size_t end = input.find_first_of(L"\r\n", position);
        const std::wstring link = Trim(input.substr(position,
            end == std::wstring::npos ? end : end-position));
        if (!link.empty()) {
            if (!ProtocolMatches(link)) { ++rejected; }
            else {
                const auto protocol = fd::Detect(link);
                const bool nativeFile = protocol == fd::Protocol::Http || protocol == fd::Protocol::Ftp;
                const auto destination = nativeFile ?
                    (std::filesystem::path(folder) / fd::FilenameFromUrl(link)).wstring() : folder;
                if (g.manager.Add(link,destination,earliest,timing)) ++added;
                else ++rejected;
            }
        }
        if (end == std::wstring::npos) break;
        position = end + 1;
        while (position < input.size() && (input[position] == L'\r' || input[position] == L'\n')) ++position;
    }
    if (added) {
        g.banner = std::to_wstring(added) + L" task(s) added to FASTDOWN";
        WriteText(g.url,L"");
        g.schedule=0;
        WriteText(g.go,L"Start download");
        ShowComposer(false);
        UpdateDiskSpace(true);
        Refresh(true);
    }
    if (rejected) {
        MessageBoxW(g.window,
            (std::to_wstring(rejected) + L" item(s) could not be added. Check protocol, duplicates and destination.").c_str(),
            L"FASTDOWN - Some items not added",MB_ICONWARNING);
    }
}

void AddSources() {
    AddSourcesText(ReadText(g.url));
}

void OpenFolder() {
    const std::wstring path = ReadText(g.directory);
    if (!path.empty()) ShellExecuteW(g.window,L"open",path.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
}

void OpenSelectedFile(bool containing) {
    const auto* task = SelectedTask();
    if (!task || task->destination.empty()) return;
    if (containing) {
        const std::wstring parameters = L"/select,\"" + task->destination + L"\"";
        ShellExecuteW(g.window,L"open",L"explorer.exe",parameters.c_str(),nullptr,SW_SHOWNORMAL);
    } else if (task->state == fd::State::Complete) {
        ShellExecuteW(g.window,L"open",task->destination.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
    }
}

void ShowSelectedDetails() {
    const auto* task = SelectedTask();
    if (!task) return;
    const std::wstring report =
        L"Task ID: " + std::to_wstring(task->id) +
        L"\nFilename: " + TaskName(*task) +
        L"\nProtocol: " + fd::ProtocolName(task->url) +
        L"\nStatus: " + fd::StateName(task->state) +
        L"\nDownloaded: " + fd::HumanBytes(task->done) +
        L"\nTotal: " + fd::HumanBytes(task->total) +
        L"\nCurrent speed: " + fd::HumanRate(Rate(task->id)) +
        L"\nTorrent download speed: " + fd::HumanRate(static_cast<double>(task->downloadRate)) +
        L"\nTorrent upload speed: " + fd::HumanRate(static_cast<double>(task->uploadRate)) +
        L"\nSeeds: " + std::to_wstring(task->seeds) +
        L"\nPeers: " + std::to_wstring(task->peers) +
        L"\nEstimated time: " + Eta(*task) +
        L"\n\nURL: " + task->url +
        L"\n\nDestination: " + task->destination +
        L"\n\nDetails: " + task->message;
    MessageBoxW(g.window,report.c_str(),L"FASTDOWN - Transfer details",MB_OK|MB_ICONINFORMATION);
}

std::string Utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8,0,text.data(),
        static_cast<int>(text.size()),nullptr,0,nullptr,nullptr);
    if (size <= 0) return {};
    std::string result(static_cast<std::size_t>(size),'\0');
    WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),
                        result.data(),size,nullptr,nullptr);
    return result;
}

std::wstring FromUtf8(const std::string& text) {
    if (text.empty()) return L"";
    const int length = MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,
        text.data(),static_cast<int>(text.size()),nullptr,0);
    if (!length) return L"";
    std::wstring result(static_cast<std::size_t>(length),L'\0');
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),
        static_cast<int>(text.size()),result.data(),length);
    return result;
}

std::wstring CSVField(std::wstring text) {
    std::wstring output = L"\"";
    for (wchar_t character : text) {
        if (character == L'\"') output += L"\"\"";
        else output += character;
    }
    return output + L"\"";
}

void ExportLinks(bool csv) {
    std::wstring path;
    if (!ShowFileDialog(path,csv ? L"Export transfer report" : L"Export URLs",
        csv ? L"CSV files (*.csv)\0*.csv\0All files (*.*)\0*.*\0"
            : L"Text files (*.txt)\0*.txt\0All files (*.*)\0*.*\0",true)) return;
    FILE* file = nullptr;
    if (_wfopen_s(&file,path.c_str(),L"wb") != 0 || !file) {
        MessageBoxW(g.window,L"Cannot create the export file.",L"FASTDOWN",MB_ICONERROR);
        return;
    }
    const unsigned char bom[] = {0xEF,0xBB,0xBF};
    fwrite(bom,1,sizeof(bom),file);
    auto write = [&](const std::wstring& line) {
        const std::string utf = Utf8(line);
        if (!utf.empty()) fwrite(utf.data(),1,utf.size(),file);
    };
    if (csv) write(L"ID,Filename,Status,DownloadedBytes,TotalBytes,Protocol,URL,Destination,Message\r\n");
    for (const auto& item : g.snapshots) {
        if (!csv) { write(item.url + L"\r\n"); continue; }
        write(std::to_wstring(item.id) + L"," +
              CSVField(TaskName(item)) + L"," +
              CSVField(fd::StateName(item.state)) + L"," +
              std::to_wstring(item.done) + L"," +
              std::to_wstring(item.total) + L"," +
              CSVField(fd::ProtocolName(item.url)) + L"," +
              CSVField(item.url) + L"," +
              CSVField(item.destination) + L"," +
              CSVField(item.message) + L"\r\n");
    }
    fclose(file);
    g.banner = L"Queue exported";
    InvalidateRect(g.window,nullptr,FALSE);
}

bool ReadFileText(const std::wstring& path,std::wstring& content) {
    FILE* file = nullptr;
    if (_wfopen_s(&file,path.c_str(),L"rb") != 0 || !file) return false;
    if (fseek(file,0,SEEK_END) != 0) { fclose(file); return false; }
    const long length = ftell(file);
    if (length < 0 || length > 4*1024*1024) { fclose(file); return false; }
    rewind(file);
    std::string bytes(static_cast<std::size_t>(length),'\0');
    const std::size_t got = fread(bytes.data(),1,bytes.size(),file);
    fclose(file);
    bytes.resize(got);
    if (bytes.size()>=2 && static_cast<unsigned char>(bytes[0])==0xFF &&
        static_cast<unsigned char>(bytes[1])==0xFE) {
        if ((bytes.size()-2)%2) return false;
        content.clear();
        for (std::size_t index=2;index+1<bytes.size();index+=2) {
            const unsigned a=static_cast<unsigned char>(bytes[index]);
            const unsigned b=static_cast<unsigned char>(bytes[index+1]);
            content.push_back(static_cast<wchar_t>(a|(b<<8)));
        }
        return true;
    }
    if (bytes.size()>=3 && static_cast<unsigned char>(bytes[0])==0xEF &&
        static_cast<unsigned char>(bytes[1])==0xBB && static_cast<unsigned char>(bytes[2])==0xBF)
        bytes.erase(0,3);
    content=FromUtf8(bytes);
    return bytes.empty()||!content.empty();
}

void ImportLinks() {
    std::wstring path;
    if (!ShowFileDialog(path,L"Import URLs from text",
        L"Text files (*.txt)\0*.txt\0All files (*.*)\0*.*\0",false)) return;
    std::wstring text;
    if (!ReadFileText(path,text)) {
        MessageBoxW(g.window,L"Unsupported file encoding or file exceeds 4 MiB.",
                    L"FASTDOWN",MB_ICONERROR);
        return;
    }
    // A text import can contain many URLs: enqueue directly instead of
    // placing multiple lines in a single-line edit control.
    g.protocolIndex = 0;
    SendMessageW(g.protocol,CB_SETCURSEL,0,0);
    AddSourcesText(text);
}

void ChangeFilter(int index) {
    g.navIndex=std::clamp(index,0,static_cast<int>(g.navigation.size())-1);
    for (HWND button : g.navigation) InvalidateRect(button,nullptr,FALSE);
    PopulateQueue();
    InvalidateRect(g.window,nullptr,FALSE);
}

template<class Items>
void SelectAppearance(HWND box, const Items& items, int index, int legacy, bool& loaded, bool expand) {
    if (!box || index < 0 || index >= static_cast<int>(items.size())) return;
    const int size = static_cast<int>(items.size());
    if (!loaded) {
        SendMessageW(box, WM_SETREDRAW, FALSE, 0);
        SendMessageW(box, CB_RESETCONTENT, 0, 0);
        const auto insert = [&](int id) {
            auto row = SendMessageW(box, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(items[id].name.c_str()));
            if (row >= 0) SendMessageW(box, CB_SETITEMDATA, row, id);
        };
        if (expand) {
            SendMessageW(box, CB_INITSTORAGE, size, size*104);
            for (int i = legacy; i < size; ++i) insert(i);
            for (int i = 0; i < legacy; ++i) insert(i);
            loaded = true;
        } else insert(index);
        SendMessageW(box, WM_SETREDRAW, TRUE, 0);
    }
    const int row = !loaded ? 0 : (index >= legacy ? index-legacy : size-legacy+index);
    SendMessageW(box, CB_SETCURSEL, row, 0);
    InvalidateRect(box, nullptr, TRUE);
}
void SelectTheme(bool expand=false) {
    SelectAppearance(g.theme,fd::Themes(),g.themeIndex,6630,g.themesLoaded,expand);
}
void SelectLayout(bool expand=false) {
    SelectAppearance(g.layout,fd::Layouts(),g.layoutIndex,6600,g.layoutsLoaded,expand);
}
void CycleTheme() {
    g.themeIndex=(g.themeIndex+1)%static_cast<int>(fd::Themes().size());
    SelectTheme();
    ApplyTheme();
}
void CycleLayout() {
    g.layoutIndex=(g.layoutIndex+1)%static_cast<int>(fd::Layouts().size());
    SelectLayout();
    RebuildListRowHeight();
    LayoutWindows();
}
void CycleMode() {
    const int next=(static_cast<int>(g.manager.GetMode())+1)%4;
    g.manager.SetMode(static_cast<fd::Mode>(next));
    SendMessageW(g.mode,CB_SETCURSEL,next,0);
    g.banner=L"Mode: "+fd::ModeName(g.manager.GetMode());
    InvalidateRect(g.window,nullptr,FALSE);
}

void CopySummary() {
    std::wstring report=L"FASTDOWN1.0 TRANSFER REPORT\r\n";
    for (const auto& item:g.snapshots)
        report += std::to_wstring(item.id)+L" | "+fd::StateName(item.state)+
                  L" | "+fd::HumanBytes(item.done)+L" | "+item.url+L"\r\n";
    ClipboardSet(report);
}

void CopyWithFeedback(const std::wstring& text, const wchar_t* success) {
    g.banner = text.empty() ? L"Nothing to copy" :
               ClipboardSet(text) ? success : L"Clipboard is unavailable";
    InvalidateRect(g.window, nullptr, FALSE);
}

constexpr std::array<unsigned, 7> RequestLimits{{0,2,4,8,16,24,32}};
void QueueCommands(HMENU menu) {
    AppendMenuW(menu, MF_STRING, C_Hold, g.manager.QueueHeld() ? L"Release queue hold" : L"Hold new starts");
    const UINT selected = MF_STRING | (SelectedID() ? MF_ENABLED : MF_GRAYED);
    AppendMenuW(menu,selected,C_First,L"Move to front of waiting queue");
    AppendMenuW(menu,selected,C_Last,L"Move to back of waiting queue");
    AppendMenuW(menu,selected,C_EditSelected,L"Edit a copy in composer");
    AppendMenuW(menu,MF_STRING,C_Connections,L"Connection activity");
}
void ShowActivity() {
    std::wstring text = L"HTTP requests in flight: " + std::to_wstring(g.manager.ActiveHttp()) +
                        L" / " + std::to_wstring(g.manager.HttpLimit());
    if (const auto* task=SelectedTask()) {
        text += L"\n\n" + task->displayName + L"\nRequests: " + std::to_wstring(task->httpRequests) +
                L"\nHTTP retries: " + std::to_wstring(task->retries);
    }
    MessageBoxW(g.window,text.c_str(),L"Connection activity",MB_OK);
}
void ShowToolsMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu,MF_STRING,C_Import,L"Import links...");
    AppendMenuW(menu,MF_STRING,C_Export,L"Export links...");
    AppendMenuW(menu,MF_STRING,C_OpenFolder,L"Open folder");
    AppendMenuW(menu,MF_STRING,C_Remove,L"Clear finished");
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    QueueCommands(menu);
    HMENU when=CreatePopupMenu(), limits=CreatePopupMenu();
    if (when) {
        const wchar_t* times[]={L"Start when ready",L"In 15 minutes",L"Next local midnight"};
        for (int i=0;i<3;++i) AppendMenuW(when,MF_STRING | (i==g.schedule?MF_CHECKED:0),C_WhenNow+i,times[i]);
        AppendMenuW(menu,MF_POPUP,reinterpret_cast<UINT_PTR>(when),L"Schedule new links");
    }
    if (limits) {
        for (std::size_t i=0;i<RequestLimits.size();++i) {
            const auto cap=RequestLimits[i];
            auto label=cap?std::to_wstring(cap)+L" requests":L"Automatic by mode";
            AppendMenuW(limits,MF_STRING | (cap==g.manager.HttpLimitChoice()?MF_CHECKED:0),C_LimitBase+i,label.c_str());
        }
        AppendMenuW(menu,MF_POPUP,reinterpret_cast<UINT_PTR>(limits),L"Shared HTTP limit");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, C_PasteQueue, L"Paste links into composer");
    AppendMenuW(menu, MF_STRING, C_CopyVisible, L"Copy links in current view");
    AppendMenuW(menu, MF_STRING, C_CopyOrigin, L"Copy selected server origin");
    AppendMenuW(menu, MF_STRING, C_NextFailed, L"Find next failed download");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (g.showMetrics ? MF_CHECKED : MF_UNCHECKED),
                C_ToggleMetrics, L"Show dashboard metrics");
    AppendMenuW(menu, MF_STRING | (g.showDetails ? MF_CHECKED : MF_UNCHECKED),
                C_ToggleDetails, L"Show queue details column");
    AppendMenuW(menu, MF_STRING, C_ResetView, L"Reset queue view");
    AppendMenuW(menu, MF_STRING, C_CopySession, L"Copy session diagnostics");
    RECT anchor{};
    GetWindowRect(g.tools, &anchor);
    const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                        anchor.left, anchor.bottom, 0, g.window, nullptr);
    DestroyMenu(menu);
    if (command) PostMessageW(g.window, WM_COMMAND, command, 0);
}

void SelectNextFailed() {
    const auto oldSelection = SelectedID();
    WriteText(g.search, L"");
    KillTimer(g.window, SearchTimer);
    ChangeFilter(4);
    if (g.visible.empty()) {
        g.banner = L"No failed downloads";
        InvalidateRect(g.window, nullptr, FALSE);
        return;
    }
    auto previous = std::find_if(g.visible.begin(), g.visible.end(),
                                 [&](const auto& item) { return item.id == oldSelection; });
    const int row = previous == g.visible.end() ? 0 :
        static_cast<int>((previous - g.visible.begin() + 1) % g.visible.size());
    ListView_SetItemState(g.list, row, LVIS_SELECTED | LVIS_FOCUSED,
                          LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(g.list, row, FALSE);
    SetFocus(g.list);
}

void ResetQueueView() {
    WriteText(g.search, L"");
    KillTimer(g.window, SearchTimer);
    g.sortColumn = 0;
    g.descending = false;
    ChangeFilter(0);
    int columns[] = {0, 1, 2, 3, 4, 5, 6, 7};
    ListView_SetColumnOrderArray(g.list, static_cast<int>(_countof(columns)), columns);
    InvalidateRect(ListView_GetHeader(g.list), nullptr, FALSE);
}

void CopySessionDiagnostics() {
    const std::wstring report = L"FASTDOWN1.0 A21\r\nMode: " + fd::ModeName(g.manager.GetMode()) +
        L"\r\nActive: " + FormatNumber(g.active) + L"\r\nQueued: " + FormatNumber(g.queued) +
        L"\r\nPaused: " + FormatNumber(g.paused) + L"\r\nComplete: " + FormatNumber(g.complete) +
        L"\r\nFailed: " + FormatNumber(g.errors) + L"\r\nRate: " + fd::HumanRate(g.overallSpeed) +
        L"\r\n" + g.diskText + L"\r\nTheme: " + T().name + L"\r\nLayout: " + L().name;
    CopyWithFeedback(report, L"Session diagnostics copied");
}

void ShowContextMenu(POINT point) {
    HMENU menu=CreatePopupMenu();
    if (!menu) return;
    QueueCommands(menu);
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(menu,MF_STRING,C_ShowDetails,L"Transfer details");
    AppendMenuW(menu,MF_STRING,C_CopyUrl,L"Copy URL");
    AppendMenuW(menu,MF_STRING,C_CopyPath,L"Copy destination");
    AppendMenuW(menu,MF_STRING,C_OpenFolder,L"Open containing folder");
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(menu,MF_STRING,C_Resume,L"Resume selected");
    AppendMenuW(menu,MF_STRING,C_Pause,L"Pause selected");
    AppendMenuW(menu,MF_STRING,C_Stop,L"Cancel selected");
    AppendMenuW(menu,MF_STRING,C_Retry,L"Retry selected");
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(menu,MF_STRING,C_CopyReport,L"Copy queue report");
    AppendMenuW(menu,MF_STRING,C_ExportCSV,L"Export as CSV");
    TrackPopupMenu(menu,TPM_RIGHTBUTTON,point.x,point.y,0,g.window,nullptr);
    DestroyMenu(menu);
}

void DrawProgress(NMLVCUSTOMDRAW* custom) {
    const int row=static_cast<int>(custom->nmcd.dwItemSpec);
    if (row<0 || row>=static_cast<int>(g.visible.size())) return;
    RECT area{};
    ListView_GetSubItemRect(g.list,row,3,LVIR_BOUNDS,&area);
    const auto& item=g.visible[static_cast<std::size_t>(row)];
    HDC dc=custom->nmcd.hdc;
    const bool selected=(ListView_GetItemState(g.list,row,LVIS_SELECTED)&LVIS_SELECTED)!=0;
    Fill(dc,area,selected ? T().hover : (row%2 ? fd::Blend(T().panel,T().raised,28) : T().panel));
    const int trackWidth=std::max<int>(S(20),static_cast<int>(area.right-area.left)-S(30));
    const int barHeight=S(7);
    const int center=(area.top+area.bottom)/2;
    RECT track=Rect(area.left+S(12),center-S(4),trackWidth,barHeight);
    Round(dc,track,S(7),T().raised,T().raised);
    const double progress=fd::performance::CompletionBasisPoints(item.done,item.total) / 10000.0;
    if (progress>0) {
        RECT filled=track;
        filled.right=filled.left+std::max(S(3),static_cast<int>(progress*trackWidth));
        const COLORREF primary = item.state == fd::State::Failed ? T().danger :
            item.state == fd::State::Paused ? T().warning : T().success;
        Gradient(dc,filled,primary,T().accent,S(7));
    }
    std::wstring label=item.total>0 ?
        std::to_wstring(fd::performance::CompletionBasisPoints(item.done,item.total)/100u) + L"%"
                                     : item.state==fd::State::HandedOff ? L"External" : L"--";
    DrawLabel(dc,label,Rect(track.left,area.top,trackWidth,center-area.top-S(6)),
              g.fontSmall,T().muted,DT_RIGHT|DT_VCENTER|DT_SINGLELINE);
}

LRESULT OnHeaderCustomDraw(NMCUSTOMDRAW* custom) {
    if (custom->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
    if (custom->dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
    HWND header = ListView_GetHeader(g.list);
    const int itemIndex = static_cast<int>(custom->dwItemSpec);
    wchar_t caption[128]{};
    HDITEMW item{};
    item.mask = HDI_TEXT;
    item.pszText = caption;
    item.cchTextMax = static_cast<int>(_countof(caption));
    SendMessageW(header, HDM_GETITEMW, static_cast<WPARAM>(itemIndex), reinterpret_cast<LPARAM>(&item));
    RECT r = custom->rc;
    Fill(custom->hdc, r, T().raised);
    Fill(custom->hdc, Rect(r.left, r.bottom-S(1), r.right-r.left, S(1)), T().border);
    r.left += S(12);
    r.right -= S(8);
    std::wstring label = caption;
    if (itemIndex == g.sortColumn) label += g.descending ? L"  v" : L"  ^";
    DrawLabel(custom->hdc, label, r, g.fontSmall, T().muted);
    return CDRF_SKIPDEFAULT;
}

LRESULT CALLBACK ListSubclass(HWND control, UINT message, WPARAM wp, LPARAM lp,
                              UINT_PTR, DWORD_PTR) {
    if (message == WM_NOTIFY && lp) {
        const auto* notice = reinterpret_cast<const NMHDR*>(lp);
        if (notice->hwndFrom == ListView_GetHeader(control) && notice->code == NM_CUSTOMDRAW)
            return OnHeaderCustomDraw(reinterpret_cast<NMCUSTOMDRAW*>(lp));
    }
    if (message == WM_PAINT) {
        const LRESULT result = DefSubclassProc(control,message,wp,lp);
        if (ListView_GetItemCount(control) == 0) {
            RECT r{};
            GetClientRect(control,&r);
            HDC dc = GetDC(control);
            if (dc) {
                const int center = (r.top+r.bottom)/2;
                DrawLabel(dc, g.snapshots.empty() ? L"Your queue is empty" : L"No matching downloads",
                    Rect(r.left+S(20),center-S(30),r.right-r.left-S(40),S(43)),
                    g.fontMedium,T().text,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
                DrawLabel(dc, g.snapshots.empty() ? L"Select Add URL to start your first download." : L"Change the filter or search to see more transfers.",
                    Rect(r.left+S(20),center+S(8),r.right-r.left-S(40),S(29)),
                    g.font,T().muted,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
                ReleaseDC(control,dc);
            }
        }
        return result;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(control,ListSubclass,1);
    return DefSubclassProc(control,message,wp,lp);
}

LRESULT OnListCustomDraw(NMLVCUSTOMDRAW* custom) {
    switch (custom->nmcd.dwDrawStage) {
    case CDDS_PREPAINT: return CDRF_NOTIFYITEMDRAW;
    case CDDS_ITEMPREPAINT: return CDRF_NOTIFYSUBITEMDRAW;
    case CDDS_ITEMPREPAINT | CDDS_SUBITEM: {
        const int row=static_cast<int>(custom->nmcd.dwItemSpec);
        const bool selected=(ListView_GetItemState(g.list,row,LVIS_SELECTED)&LVIS_SELECTED)!=0;
        custom->clrText=selected ? T().text :
            ((custom->iSubItem==2 || custom->iSubItem==7) && row>=0 && row<static_cast<int>(g.visible.size()) &&
             g.visible[static_cast<std::size_t>(row)].state==fd::State::Failed)
             ? T().danger : T().text;
        custom->clrTextBk=selected ? T().hover : (row%2 ? fd::Blend(T().panel,T().raised,28) : T().panel);
        if (custom->iSubItem==3) {
            DrawProgress(custom);
            return CDRF_SKIPDEFAULT;
        }
        return CDRF_DODEFAULT;
    }
    }
    return CDRF_DODEFAULT;
}

void DropFiles(HDROP drop) {
    const UINT count=DragQueryFileW(drop,0xFFFFFFFF,nullptr,0);
    if (count>0) {
        wchar_t path[MAX_PATH]{};
        DragQueryFileW(drop,0,path,_countof(path));
        const std::wstring name=Lower(path);
        if (fd::IsLocalTorrentFile(path)) {
            ShowComposer(true);
            WriteText(g.url,path);
            g.protocolIndex=5;
            SendMessageW(g.protocol,CB_SETCURSEL,5,0);
            WriteText(g.go,L"Start download");
            ShowWindow(g.torrent,SW_SHOW);
        } else if (name.size()>=4 && name.substr(name.size()-4)==L".txt") {
            std::wstring content;
            if (ReadFileText(path,content)) {
                g.protocolIndex=0;
                SendMessageW(g.protocol,CB_SETCURSEL,0,0);
                AddSourcesText(content);
            }
        }
    }
    DragFinish(drop);
}

void InitializeControls() {
    CreateFonts();
    g.add=Button(L"Add URL",C_Add);
    g.resume=Button(L"Resume",C_Resume);
    g.pause=Button(L"Pause",C_Pause);
    g.stop=Button(L"Stop",C_Stop);
    g.retry=Button(L"Retry",C_Retry);
    g.remove=Button(L"Clear finished",C_Remove);
    g.import=Button(L"Import",C_Import);
    g.exportButton=Button(L"Export",C_Export);
    g.openFolder=Button(L"Open folder",C_OpenFolder);
    g.tools=Button(L"Tools",C_Tools);
    for (HWND extra : {g.remove,g.import,g.exportButton,g.openFolder}) ShowWindow(extra, SW_HIDE);
    g.search=Edit(L"",C_Search);
    SendMessageW(g.search,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(S(9),S(9)));
    SendMessageW(g.search,EM_SETCUEBANNER,TRUE,reinterpret_cast<LPARAM>(L"Search transfers..."));
    g.url=ControlWindow(L"EDIT", L"", ES_MULTILINE | ES_AUTOVSCROLL |
                        ES_WANTRETURN | WS_VSCROLL | WS_TABSTOP, C_Url, WS_EX_CLIENTEDGE);
    SendMessageW(g.url,EM_SETCUEBANNER,TRUE,reinterpret_cast<LPARAM>(L"https://example.com/file.zip"));
    g.directory=Edit(DefaultDownloadFolder().c_str(),C_Directory);
    g.go=Button(L"Start download",C_Go);
    g.browseFolder=Button(L"Browse",C_BrowseFolder);
    g.protocol=Combo(C_Protocol);
    g.torrent=Button(L"Browse .torrent",C_BrowseTorrent);
    const wchar_t* protocols[]={L"Auto Detect",L"HTTP",L"HTTPS",L"Magnet",L"ED2K",
                                 L"BitTorrent",L"FTP",L"FTPS",L"SFTP"};
    for (const auto* value:protocols) AddCombo(g.protocol,value);
    SendMessageW(g.protocol,CB_SETCURSEL,0,0);
    const wchar_t* navs[]={L"All downloads",L"Active",L"Completed",L"Paused",L"Failed",
                           L"External clients",L"Music",L"Videos",L"Archives"};
    for (int i=0;i<static_cast<int>(g.navigation.size());++i)
        g.navigation[static_cast<std::size_t>(i)]=Button(navs[i],C_NavAll+i);
    g.theme=Combo(C_Themes);
    g.layout=Combo(C_Layouts);
    g.mode=Combo(C_Modes);
    AddCombo(g.mode,L"Eco - Low Impact");
    AddCombo(g.mode,L"Balanced - Recommended");
    AddCombo(g.mode,L"Turbo - High Throughput");
    AddCombo(g.mode,L"Maximum - Aggressive");
    const auto savedTheme = ReadPreference(L"Theme", MAXDWORD, static_cast<DWORD>(fd::Themes().size()-1));
    const auto savedLayout = ReadPreference(L"Layout", MAXDWORD, static_cast<DWORD>(fd::Layouts().size()-1));
    g.themeIndex = LookupSavedTheme(fd::Themes(), savedTheme == MAXDWORD ? 6630 :
        fd::a20::LegacyAppearanceIndex(static_cast<int>(savedTheme), 633, 663));
    g.layoutIndex = LookupSavedLayout(fd::Layouts(), savedLayout == MAXDWORD ? 6602 :
        fd::a20::LegacyAppearanceIndex(static_cast<int>(savedLayout), 630, 660));
    g.manager.SetHttpLimit(ReadPreference(L"HttpLimit",0,32));
    g.showMetrics = ReadPreference(L"ShowMetrics", 1, 1) != 0;
    g.showDetails = ReadPreference(L"ShowDetails", 1, 1) != 0;
    const DWORD modeChoice = ReadPreference(L"Mode", 1, 3);
    SelectTheme();
    SelectLayout();
    SendMessageW(g.mode, CB_SETCURSEL, modeChoice, 0);
    g.manager.SetMode(static_cast<fd::Mode>(modeChoice));

    g.list=CreateWindowExW(0,WC_LISTVIEWW,L"",
        WS_CHILD|WS_VISIBLE|WS_TABSTOP|LVS_REPORT|LVS_SHOWSELALWAYS|LVS_SINGLESEL,
        0,0,100,100,g.window,reinterpret_cast<HMENU>(static_cast<INT_PTR>(C_List)),
        GetModuleHandleW(nullptr),nullptr);
    ListView_SetExtendedListViewStyle(g.list,LVS_EX_FULLROWSELECT|LVS_EX_DOUBLEBUFFER|LVS_EX_INFOTIP|
                                             LVS_EX_LABELTIP|LVS_EX_HEADERDRAGDROP);
    SetWindowSubclass(g.list,ListSubclass,1,0);
    SetFont(g.list,g.font);
    const wchar_t* headings[]={L"Name",L"Size",L"Status",L"Progress",L"Speed",L"Protocol",L"Time left",L"Details"};
    for (int col=0;col<static_cast<int>(_countof(headings));++col) {
        LVCOLUMNW column{};
        column.mask=LVCF_WIDTH|LVCF_TEXT|LVCF_FMT;
        column.cx=120;
        column.fmt=col==1 || col==4 || col==6 ? LVCFMT_RIGHT : LVCFMT_LEFT;
        column.pszText=const_cast<LPWSTR>(headings[col]);
        ListView_InsertColumn(g.list,col,&column);
    }
    RebuildListRowHeight();
    ApplyTheme();
    ShowComposer(false);
    LayoutWindows();
    UpdateDiskSpace(true);
}

LRESULT CALLBACK WndProc(HWND window,UINT message,WPARAM wp,LPARAM lp) {
    switch (message) {
    case WM_CREATE:
        g.window=window;
        g.dpi=GetDpiForWindow(window);
        InitializeControls();
        DragAcceptFiles(window,TRUE);
        SetTimer(window,RefreshTimer,650,nullptr);
        return 0;
    case WM_GETMINMAXINFO: {
        auto* limits=reinterpret_cast<MINMAXINFO*>(lp);
        limits->ptMinTrackSize.x=S(WindowMinWidth);
        limits->ptMinTrackSize.y=S(WindowMinHeight);
        return 0;
    }
    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) ReleasePaintBuffer();
        else LayoutWindows();
        return 0;
    case WM_DPICHANGED: {
        g.dpi=HIWORD(wp);
        const std::array<HFONT,5> oldFonts{{g.font,g.fontSmall,g.fontMedium,g.fontTitle,g.fontStat}};
        CreateFonts();
        for (HWND control : {g.search,g.url,g.directory,g.protocol,g.theme,g.layout,g.mode,g.list,
                             g.add,g.resume,g.pause,g.stop,g.retry,g.remove,g.import,g.exportButton,
                             g.openFolder,g.tools,g.go,g.browseFolder,g.torrent}) SetFont(control,g.font);
        for (HWND control : g.navigation) SetFont(control,g.font);
        for (HFONT font : oldFonts) if (font) DeleteObject(font);
        RebuildListRowHeight();
        const RECT* suggested=reinterpret_cast<RECT*>(lp);
        SetWindowPos(window,nullptr,suggested->left,suggested->top,
                     suggested->right-suggested->left,suggested->bottom-suggested->top,
                     SWP_NOZORDER|SWP_NOACTIVATE);
        LayoutWindows();
        InvalidateRect(window,nullptr,TRUE);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: Paint(window); return 0;
    case WM_MEASUREITEM: {
        auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(lp);
        if (measure && measure->CtlType == ODT_COMBOBOX) {
            measure->itemHeight = S(23);
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM:
        if (const auto* item=reinterpret_cast<const DRAWITEMSTRUCT*>(lp)) {
            if (item->CtlType == ODT_COMBOBOX) {
                const bool selected = (item->itemState & ODS_SELECTED) != 0;
                Fill(item->hDC,item->rcItem,selected ? T().hover : T().raised);
                if (item->itemID != static_cast<UINT>(-1)) {
                    auto length = SendMessageW(item->hwndItem,CB_GETLBTEXTLEN,item->itemID,0);
                    if (length >= 0) {
                        std::wstring name(static_cast<std::size_t>(length)+1,L'\0');
                        SendMessageW(item->hwndItem,CB_GETLBTEXT,item->itemID,reinterpret_cast<LPARAM>(name.data()));
                        name.resize(static_cast<std::size_t>(length));
                        RECT box=item->rcItem;
                        box.left+=S(6);
                        DrawLabel(item->hDC,name,box,g.fontSmall,T().text,
                                  DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS);
                    }
                }
                if (item->itemState & ODS_FOCUS) DrawFocusRect(item->hDC,&item->rcItem);
                return TRUE;
            }
            if (item->CtlType==ODT_BUTTON) { DrawButton(item); return TRUE; }
        }
        break;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        HDC dc=reinterpret_cast<HDC>(wp);
        SetTextColor(dc,T().text);
        SetBkColor(dc,T().raised);
        return reinterpret_cast<LRESULT>(g.editBrush);
    }
    case WM_NOTIFY: {
        const auto* notice=reinterpret_cast<NMHDR*>(lp);
        if (!notice) break;
        if (notice->hwndFrom==ListView_GetHeader(g.list) && notice->code==NM_CUSTOMDRAW)
            return OnHeaderCustomDraw(reinterpret_cast<NMCUSTOMDRAW*>(lp));
        if (notice->hwndFrom!=g.list) break;
        if (notice->code==NM_CUSTOMDRAW)
            return OnListCustomDraw(reinterpret_cast<NMLVCUSTOMDRAW*>(lp));
        if (notice->code==NM_DBLCLK) { ShowSelectedDetails(); return 0; }
        if (notice->code==LVN_GETINFOTIPW) {
            auto* tip=reinterpret_cast<NMLVGETINFOTIPW*>(lp);
            if (tip->iItem>=0 && static_cast<std::size_t>(tip->iItem)<g.visible.size() &&
                tip->pszText && tip->cchTextMax>0) {
                const auto& item=g.visible[static_cast<std::size_t>(tip->iItem)];
                // Avoid exposing full URL credentials in tooltips.
                const std::wstring details=TaskName(item) + L"\n" +
                    fd::StateName(item.state) + L" | " + item.message + L"\n" + item.destination;
                wcsncpy_s(tip->pszText,static_cast<std::size_t>(tip->cchTextMax),
                          details.c_str(),_TRUNCATE);
            }
            return 0;
        }
        if (notice->code==LVN_COLUMNCLICK) {
            const auto* click=reinterpret_cast<const NMLISTVIEW*>(lp);
            if (g.sortColumn==click->iSubItem) g.descending=!g.descending;
            else { g.sortColumn=click->iSubItem; g.descending=false; }
            PopulateQueue();
            InvalidateRect(ListView_GetHeader(g.list), nullptr, FALSE);
            return 0;
        }
        return 0;
    }
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wp)==g.list) {
            POINT point{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
            if (point.x<0 && point.y<0) GetCursorPos(&point);
            ShowContextMenu(point);
            return 0;
        }
        break;
    case WM_DROPFILES:
        DropFiles(reinterpret_cast<HDROP>(wp));
        return 0;
    case WM_TIMER:
        if (wp==RefreshTimer) { Refresh(); return 0; }
        if (wp==SearchTimer) {
            KillTimer(window, SearchTimer);
            PopulateQueue();
            InvalidateRect(window,nullptr,FALSE);
            return 0;
        }
        break;
    case WM_COMMAND: {
        const int id=LOWORD(wp);
        const int notify=HIWORD(wp);
        if (id>=C_LimitBase && id<C_LimitBase+static_cast<int>(RequestLimits.size())) {
            g.manager.SetHttpLimit(RequestLimits[id-C_LimitBase]);
            g.banner=L"HTTP limit: "+std::to_wstring(g.manager.HttpLimit());
            Refresh(true); return 0;
        }
        if (id>=C_NavAll && id<=C_NavArchives) {
            ChangeFilter(id-C_NavAll);
            return 0;
        }
        switch (id) {
        case C_Add: ShowComposer(!g.composer); if (g.composer) SetFocus(g.url); break;
        case C_Go: if (g.composer) AddSources(); break;
        case C_Hold:
            g.manager.HoldQueue(!g.manager.QueueHeld());
            g.banner=g.manager.QueueHeld()?L"New starts on hold":L"Queue released";
            Refresh(true); break;
        case C_First: case C_Last:
            g.banner=g.manager.MoveQueued(SelectedID(),id==C_First) ?
                (id==C_First?L"Moved to front of waiting queue":L"Moved to back of waiting queue") :
                L"Choose an item still waiting to start";
            Refresh(true); break;
        case C_EditSelected:
            if (const auto* task=SelectedTask()) {
                const auto source=task->url, target=task->destination;
                const auto p=fd::Detect(source);
                auto folder=(p==fd::Protocol::Http || p==fd::Protocol::Ftp) ?
                    std::filesystem::path(target).parent_path().wstring() : target;
                WriteText(g.url,source); if (!folder.empty()) WriteText(g.directory,folder);
                g.protocolIndex=0; SendMessageW(g.protocol,CB_SETCURSEL,0,0);
                ShowComposer(true); SetFocus(g.url);
            }
            break;
        case C_Connections: ShowActivity(); break;
        case C_WhenNow: case C_WhenSoon: case C_WhenMidnight:
            g.schedule=id-C_WhenNow;
            WriteText(g.go,g.schedule ? L"Schedule" : L"Start download");
            g.banner=g.schedule==1?L"New links will start in 15 minutes":
                     g.schedule==2?L"New links will start at local midnight":L"New links will start when ready";
            ShowComposer(true); SetFocus(g.url); break;
        case C_BrowseFolder: {
            const std::wstring selected=SelectDirectory();
            if (!selected.empty()) WriteText(g.directory,selected);
            break;
        }
        case C_BrowseTorrent: BrowseTorrent(); break;
        case C_Resume: if (SelectedID()) g.manager.Resume(SelectedID()); else g.manager.ResumeAll(); Refresh(true); break;
        case C_Pause: if (SelectedID()) g.manager.Pause(SelectedID()); else g.manager.PauseAll(); Refresh(true); break;
        case C_Stop:
            if (SelectedID()) g.manager.Cancel(SelectedID());
            else if (MessageBoxW(window,L"Cancel all active transfers?",L"FASTDOWN",
                                 MB_YESNO|MB_ICONWARNING)==IDYES) g.manager.CancelAll();
            Refresh(true); break;
        case C_Retry: if (SelectedID()) g.manager.Retry(SelectedID()); else g.manager.RetryFailed(); Refresh(true); break;
        case C_Remove: g.manager.RemoveFinished(); Refresh(true); break;
        case C_Import: ImportLinks(); break;
        case C_Export: ExportLinks(false); break;
        case C_ExportCSV: ExportLinks(true); break;
        case C_OpenFolder: {
            if (SelectedID()) OpenSelectedFile(true);
            else OpenFolder();
            break;
        }
        case C_Protocol:
            if (notify==CBN_SELCHANGE) {
                g.protocolIndex=static_cast<int>(SendMessageW(g.protocol,CB_GETCURSEL,0,0));
                ShowWindow(g.torrent,g.composer && g.protocolIndex==5 ? SW_SHOW : SW_HIDE);
                LayoutWindows();
            }
            break;
        case C_Search:
            if (notify==EN_CHANGE) SetTimer(window,SearchTimer,180,nullptr);
            break;
        case C_Directory: if (notify==EN_KILLFOCUS) UpdateDiskSpace(true); break;
        case C_Themes:
            if (notify==CBN_SETFOCUS || notify==CBN_DROPDOWN) SelectTheme(true);
            if (notify==CBN_SELCHANGE) {
                const auto row=SendMessageW(g.theme,CB_GETCURSEL,0,0);
                const auto index=SendMessageW(g.theme,CB_GETITEMDATA,row,0);
                if (index<0 || index>=static_cast<LRESULT>(fd::Themes().size())) break;
                g.themeIndex=static_cast<int>(index);
                ApplyTheme();
            }
            break;
        case C_Layouts:
            if (notify==CBN_SETFOCUS || notify==CBN_DROPDOWN) SelectLayout(true);
            if (notify==CBN_SELCHANGE) {
                const auto row=SendMessageW(g.layout,CB_GETCURSEL,0,0);
                const auto index=SendMessageW(g.layout,CB_GETITEMDATA,row,0);
                if (index<0 || index>=static_cast<LRESULT>(fd::Layouts().size())) break;
                g.layoutIndex=static_cast<int>(index);
                RebuildListRowHeight();
                LayoutWindows();
            }
            break;
        case C_Modes:
            if (notify==CBN_SELCHANGE) {
                const int selection=static_cast<int>(SendMessageW(g.mode,CB_GETCURSEL,0,0));
                if (selection>=0 && selection<=3) {
                    g.manager.SetMode(static_cast<fd::Mode>(selection));
                    g.banner=L"Mode: "+fd::ModeName(g.manager.GetMode());
                    InvalidateRect(window,nullptr,FALSE);
                }
            }
            break;
        case C_Tools: ShowToolsMenu(); break;
        case C_PasteQueue: {
            const auto links = ClipboardGet();
            if (links.empty()) {
                g.banner = L"No text links in the clipboard";
                InvalidateRect(window, nullptr, FALSE);
                break;
            }
            ShowComposer(true);
            WriteText(g.url, links);
            SetFocus(g.url);
            break;
        }
        case C_CopyVisible: {
            std::wstring links;
            for (const auto& item : g.visible) links += item.url + L"\r\n";
            CopyWithFeedback(links, L"Links in current view copied");
            break;
        }
        case C_CopyOrigin: {
            const auto* item = SelectedTask();
            CopyWithFeedback(item ? fd::a20::Origin(item->url) : L"", L"Server origin copied");
            break;
        }
        case C_NextFailed: SelectNextFailed(); break;
        case C_ResetView: ResetQueueView(); break;
        case C_ToggleMetrics: g.showMetrics = !g.showMetrics; LayoutWindows(); break;
        case C_ToggleDetails: g.showDetails = !g.showDetails; LayoutWindows(); break;
        case C_CopySession: CopySessionDiagnostics(); break;
        case C_ShowDetails: ShowSelectedDetails(); break;
        case C_CopyUrl: if (const auto* item=SelectedTask()) ClipboardSet(item->url); break;
        case C_CopyPath: if (const auto* item=SelectedTask()) ClipboardSet(item->destination); break;
        case C_CopyReport: CopySummary(); break;
        case C_CopyAll: {
            std::wstring links;
            for (const auto& item:g.snapshots) links+=item.url+L"\r\n";
            ClipboardSet(links);
            break;
        }
        case C_ToggleTheme: CycleTheme(); break;
        case C_ToggleLayout: CycleLayout(); break;
        case C_ToggleMode: CycleMode(); break;
        case C_FocusURL: ShowComposer(true); SetFocus(g.url); break;
        case C_FocusSearch: SetFocus(g.search); break;
        case C_Refresh: Refresh(true); break;
        case C_About:
            MessageBoxW(window,L"FASTDOWN1.0 A21\n\nNative Windows download manager.\n"
                L"HTTP/HTTPS downloads are handled internally with WinHTTP.\n"
#if FASTDOWN_ENABLE_TORRENT
                L"Magnet and .torrent use the optional internal BitTorrent engine.\n"
#else
                L"Magnet and .torrent open a registered external client.\n"
#endif
                L"Anonymous FTP uses WinINet. FTPS and SFTP open a registered client.\n"
                L"ED2K requires a registered external client.\n"
                L"Maximum mode increases concurrency but cannot guarantee a speed multiplier.",
                L"About FASTDOWN",MB_OK|MB_ICONINFORMATION);
            break;
        }
        return 0;
    }
    case WM_DESTROY:
        PersistAppearance();
        KillTimer(window,RefreshTimer);
        KillTimer(window,SearchTimer);
        g.manager.CancelAll();
        PostQuitMessage(0);
        return 0;
    case WM_NCDESTROY:
        ReleasePaintBuffer();
        if (g.rowImages) { ImageList_Destroy(g.rowImages); g.rowImages=nullptr; }
        for (HFONT f:{g.font,g.fontSmall,g.fontMedium,g.fontTitle,g.fontStat})
            if (f) DeleteObject(f);
        if (g.editBrush) { DeleteObject(g.editBrush); g.editBrush=nullptr; }
        break;
    }
    return DefWindowProcW(window,message,wp,lp);
}
}

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX common{};
    common.dwSize=sizeof(common);
    common.dwICC=ICC_LISTVIEW_CLASSES|ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&common);
    WNDCLASSEXW cls{};
    cls.cbSize=sizeof(cls);
    cls.lpfnWndProc=WndProc;
    cls.hInstance=instance;
    cls.lpszClassName=AppClass;
    cls.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    cls.hIcon=LoadIconW(nullptr,IDI_APPLICATION);
    cls.hbrBackground=nullptr;
    if (!RegisterClassExW(&cls)) {
        if (SUCCEEDED(com)) CoUninitialize();
        return 1;
    }
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
    const int windowW=std::min(1420,static_cast<int>(work.right-work.left));
    const int windowH=std::min(910,static_cast<int>(work.bottom-work.top));
    HWND window=CreateWindowExW(0,AppClass,L"FASTDOWN1.0 | Download Studio",
        WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,
        CW_USEDEFAULT,CW_USEDEFAULT,windowW,windowH,
        nullptr,nullptr,instance,nullptr);
    if (!window) {
        if (SUCCEEDED(com)) CoUninitialize();
        return 2;
    }
    UpdateTitleContrast();
    ShowWindow(window,show);
    UpdateWindow(window);
    ACCEL shortcuts[] = {
        {static_cast<BYTE>(FVIRTKEY|FCONTROL),VK_RETURN,C_Go},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL),'L',C_FocusURL},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL),'N',C_Add},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL),'P',C_Pause},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL),'R',C_Resume},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL),'F',C_FocusSearch},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL),'O',C_Import},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL),'E',C_Export},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL),'T',C_ToggleTheme},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL),'M',C_ToggleMode},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL),'D',C_ShowDetails},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL|FSHIFT),'V',C_PasteQueue},
        {static_cast<BYTE>(FVIRTKEY),VK_F5,C_Refresh},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL|FSHIFT),'S',C_ExportCSV},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL|FSHIFT),'L',C_ToggleLayout},
        {static_cast<BYTE>(FVIRTKEY|FCONTROL|FSHIFT),'R',C_Retry},
        {static_cast<BYTE>(FVIRTKEY),VK_F1,C_About}
    };
    HACCEL accelerator=CreateAcceleratorTableW(shortcuts,static_cast<int>(_countof(shortcuts)));
    MSG msg{};
    while (GetMessageW(&msg,nullptr,0,0)>0) {
        if (!accelerator || !TranslateAcceleratorW(window,accelerator,&msg)) {
            if (msg.message==WM_KEYDOWN && msg.wParam==VK_TAB && IsDialogMessageW(window,&msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (accelerator) DestroyAcceleratorTable(accelerator);
    if (SUCCEEDED(com)) CoUninitialize();
    return static_cast<int>(msg.wParam);
}
