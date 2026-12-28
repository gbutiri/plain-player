// Plain Player: plays a video or a song. One menu, one optional list, one row of controls.
// The playing itself is libmpv. License: GPL, see LICENSE.txt.
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <objidl.h>
#include <gdiplus.h>
#include <math.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <functional>
#include <algorithm>
#include <mpv/client.h>
#include "resource.h"

using std::wstring;
using std::string;
typedef std::vector<wstring> Paths;

enum { WM_MPV = WM_APP + 1, WM_CHECKED, WM_GONE };
enum { TIMER_CHECK = 1, TIMER_CURSOR, TIMER_QUIT, TIMER_SHOW, TIMER_DRAG };
enum { GOT_COVER = 1000, GOT_WIDTH, GOT_HEIGHT, SEE_TIME, SEE_LENGTH, SEE_PAUSE };
static const wchar_t *APP = L"Plain Player";

static HINSTANCE g_inst;
static HWND g_main, g_video, g_list, g_bar, g_float, g_tip;
static HMENU g_menu;
static HFONT g_font, g_bold;
static mpv_handle *g_mpv;

static bool g_listOn, g_full, g_closing;
static bool g_closeAtEnd;            // opened by a double-click: close when it ends
static bool g_sized;                 // the window has taken the size of its first video
static bool g_shown;
static bool g_inList;                // the keys belong to the list when the window comes back
static int g_show;
static wstring g_now;                // what is playing, empty if nothing
static bool g_fromList;              // it was started from the list
static uint64_t g_request;           // the newest loadfile
static int64_t g_entry = -1;         // mpv's number for what is playing
static int64_t g_width, g_height;

enum { LOOP_OFF, LOOP_LIST, LOOP_ONE };
static int g_loop;
static bool g_shuffle;
static double g_time, g_length;      // seconds
static int g_paused;
static bool g_seeking;               // mpv is still on its way to where it was sent
static int g_at = -1;                // the place on the list of what is playing
static wstring g_last;               // what played last, for the play button
static Paths g_past;                 // what shuffle has played, in order
static size_t g_pastAt;              // where in that order we are
static size_t g_round;               // where in it this round began
static int g_cover;
static WINDOWPLACEMENT g_place = { sizeof(WINDOWPLACEMENT) };

struct Item { wstring path; bool missing, played; };   // played: by shuffle, in this round
static std::vector<Item> g_items;
static FILETIME g_listTime;
static bool g_checking;

// ---------------------------------------------------------------- text and files

static string utf8(const wstring &w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), 0, 0, 0, 0);
    string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, 0, 0);
    return s;
}
static wstring wide(const string &s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), 0, 0);
    wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}
static wstring nameOf(const wstring &p) {
    size_t i = p.find_last_of(L"\\/");
    return i == wstring::npos ? p : p.substr(i + 1);
}
static bool same(const wstring &a, const wstring &b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}
// The same path in any mix of capitals gives the same key.
static wstring folded(wstring p) {
    CharUpperBuffW(&p[0], (DWORD)p.size());
    return p;
}
static bool isFile(const wstring &p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static wstring fullPath(const wstring &p) {
    DWORD n = GetFullPathNameW(p.c_str(), 0, 0, 0);
    if (!n) return p;
    wstring s(n, 0);
    s.resize(GetFullPathNameW(p.c_str(), n, &s[0], 0));
    return s;
}

// ---------------------------------------------------------------- the saved list
// One path per line in %APPDATA%\Plain Player\list.txt. Only references, never the files.

static wstring dataFile(const wchar_t *name) {
    wchar_t *dir = 0;
    wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, 0, &dir))) s = dir;
    CoTaskMemFree(dir);
    s += L"\\Plain Player";
    CreateDirectoryW(s.c_str(), 0);
    return s + L"\\" + name;
}
static wstring listFile() { return dataFile(L"list.txt"); }
static FILETIME listTime() {
    WIN32_FILE_ATTRIBUTE_DATA d = {};
    GetFileAttributesExW(listFile().c_str(), GetFileExInfoStandard, &d);
    return d.ftLastWriteTime;
}
static Paths once(const Paths &p) {
    Paths out;
    std::unordered_map<wstring, bool> seen;
    for (auto &x : p) if (seen.emplace(folded(x), true).second) out.push_back(x);
    return out;
}
static bool readFile(const wstring &file, string &s) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           0, OPEN_EXISTING, 0, 0);
    if (h == INVALID_HANDLE_VALUE) return false;
    char buf[65536];
    DWORD n;
    BOOL ok;
    while ((ok = ReadFile(h, buf, sizeof buf, &n, 0)) && n) s.append(buf, n);
    DWORD e = GetLastError();
    CloseHandle(h);
    SetLastError(e);
    return ok;
}
// Written beside the old file first, so that a failure never leaves half a list.
static bool writeFile(const wstring &file, const string &s) {
    wstring tmp = file + L".new";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n;
    bool ok = WriteFile(h, s.data(), (DWORD)s.size(), &n, 0) && n == s.size() && FlushFileBuffers(h);
    CloseHandle(h);
    if (ok && MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(tmp.c_str());
    return false;
}

static string listText(const Paths &paths) {
    string s = "\xEF\xBB\xBF";
    for (auto &p : paths) s += utf8(p) + "\r\n";
    return s;
}
static Paths textList(const wstring &s) {
    Paths out;
    size_t a = 0;
    while (a < s.size()) {
        size_t b = s.find(L'\n', a);
        if (b == wstring::npos) b = s.size();
        wstring line = s.substr(a, b - a);
        while (!line.empty() && line.back() == L'\r') line.pop_back();
        if (!line.empty()) out.push_back(line);
        a = b + 1;
    }
    return out;
}
// False if the list is there but can't be read, so it is never saved over.
static bool readList(Paths &out) {
    string s;
    if (!readFile(listFile(), s)) return GetLastError() == ERROR_FILE_NOT_FOUND;
    if (s.compare(0, 3, "\xEF\xBB\xBF") == 0) s.erase(0, 3);
    out = textList(wide(s));
    return true;
}
static bool writeList(const Paths &paths) { return writeFile(listFile(), listText(paths)); }

// What shuffle has played in this round, kept beside the list so that a long list survives closing.
typedef std::unordered_map<wstring, bool> Set;
static Set readPlayed() {
    string s;
    Set out;
    readFile(dataFile(L"played.txt"), s);
    if (s.compare(0, 3, "\xEF\xBB\xBF") == 0) s.erase(0, 3);
    for (auto &p : textList(wide(s))) out[folded(p)] = true;
    return out;
}
static void writePlayed() {
    Paths p;
    for (auto &i : g_items) if (i.played) p.push_back(i.path);
    writeFile(dataFile(L"played.txt"), listText(p));
}

// ---------------------------------------------------------------- playlists, as text or JSON

static string listJson(const Paths &paths) {
    string s = "{\r\n  \"files\": [";
    for (size_t i = 0; i < paths.size(); i++) {
        s += i ? ",\r\n    \"" : "\r\n    \"";
        for (char c : utf8(paths[i])) {
            if (c == '"' || c == '\\') s += '\\';
            s += c;                     // a path has no control characters
        }
        s += '"';
    }
    return s + (paths.empty() ? "]\r\n}\r\n" : "\r\n  ]\r\n}\r\n");
}
// Takes {"files": [...]}, a bare [...], and entries like {"path": "..."}.
struct Json {
    const wstring &s;
    size_t i = 0;
    Paths out;
    void space() { while (i < s.size() && wcschr(L" \t\r\n", s[i])) i++; }
    bool take(wchar_t c) { space(); if (i < s.size() && s[i] == c) { i++; return true; } return false; }
    bool text(wstring &t) {
        if (!take(L'"')) return false;
        while (i < s.size() && s[i] != L'"') {
            wchar_t c = s[i++];
            if (c == L'\\') {
                if (i >= s.size()) return false;
                c = s[i++];
                if (c == L'u') {
                    if (i + 4 > s.size()) return false;
                    c = (wchar_t)wcstoul(s.substr(i, 4).c_str(), 0, 16);
                    i += 4;
                } else if (c == L'n') c = L'\n';
                else if (c == L't') c = L'\t';
                else if (c == L'r') c = L'\r';
                else if (c == L'b') c = L'\b';
                else if (c == L'f') c = L'\f';
            }
            t += c;
        }
        return take(L'"');
    }
    bool value(bool wanted, int depth) {
        wstring t;
        space();
        if (i >= s.size() || depth > 50) return false;
        if (s[i] == L'"') {
            if (!text(t)) return false;
            if (wanted && !t.empty()) out.push_back(t);
            return true;
        }
        if (take(L'[')) {
            if (take(L']')) return true;
            do if (!value(true, depth + 1)) return false; while (take(L','));
            return take(L']');
        }
        if (take(L'{')) {
            if (take(L'}')) return true;
            do {
                t.clear();
                if (!text(t) || !take(L':')) return false;
                if (!value(t == L"path" || t == L"file", depth + 1)) return false;
            } while (take(L','));
            return take(L'}');
        }
        size_t a = i;                   // a number, true, false or null
        while (i < s.size() && !wcschr(L",]} \t\r\n", s[i])) i++;
        return i > a;
    }
    bool all() { bool ok = value(false, 0); space(); return ok && i == s.size(); }
};
static bool isJsonName(const wstring &file) { return file.size() > 5 && same(file.substr(file.size() - 5), L".json"); }

static bool readPlaylist(const wstring &file, Paths &out) {
    string s;
    if (!readFile(file, s)) return false;
    wstring w;
    if (s.compare(0, 2, "\xFF\xFE") == 0) w.assign((const wchar_t *)(s.data() + 2), (s.size() - 2) / 2);
    else {
        if (s.compare(0, 3, "\xEF\xBB\xBF") == 0) s.erase(0, 3);
        bool u8 = s.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), (int)s.size(), 0, 0);
        if (u8) w = wide(s);
        else {
            w.resize(MultiByteToWideChar(CP_ACP, 0, s.c_str(), (int)s.size(), 0, 0));
            MultiByteToWideChar(CP_ACP, 0, s.c_str(), (int)s.size(), &w[0], (int)w.size());
        }
    }
    if (w.find(L'\0') != wstring::npos) return false;      // not text at all
    Json j = { w };
    if (j.all()) out = j.out;
    else if (isJsonName(file)) return false;
    else out = textList(w);
    wstring dir = file.substr(0, file.find_last_of(L"\\/") + 1);
    for (auto &p : out) {
        size_t a = p.find_first_not_of(L" \t\""), b = p.find_last_not_of(L" \t\"");   // "Copy as path" adds quotes
        p = a == wstring::npos ? L"" : p.substr(a, b - a + 1);
        bool whole = p.size() > 1 && (p[1] == L':' || (wcschr(L"\\/", p[0]) && wcschr(L"\\/", p[1])));
        if (!p.empty()) p = fullPath(whole ? p : dir + p);  // a bare name is looked for beside the playlist
    }
    out.erase(std::remove(out.begin(), out.end(), wstring()), out.end());
    out = once(out);
    return true;
}

static void startCheck();

static void showPaths(const Paths &paths) {
    std::vector<Item> items;
    std::unordered_map<wstring, bool> missing;
    for (auto &old : g_items) missing[folded(old.path)] = old.missing;
    Set played = readPlayed();
    for (auto &p : paths) items.push_back({ p, missing[folded(p)], played.count(folded(p)) != 0 });
    g_items.swap(items);
    ListView_SetItemCountEx(g_list, (int)g_items.size(), LVSICF_NOSCROLL);
    InvalidateRect(g_list, 0, TRUE);
    InvalidateRect(g_bar, 0, FALSE);
    startCheck();
}
static void loadList() {
    Paths p;
    FILETIME t = listTime();
    if (!readList(p)) return;
    g_listTime = t;
    showPaths(p);
}
// Two windows can be open, so each change starts from what is saved now.
static bool changeList(std::function<void(Paths &)> change, bool allNew = false) {
    HANDLE m = CreateMutexW(0, FALSE, L"PlainPlayerList");
    WaitForSingleObject(m, 2000);
    Paths p;
    bool ok = readList(p);
    if (ok) {
        change(p);
        p = once(p);
        ok = writeList(p);
    }
    ReleaseMutex(m);
    CloseHandle(m);
    if (ok) {
        g_listTime = listTime();
        showPaths(p);
        if (allNew) for (auto &i : g_items) i.played = false;
        writePlayed();                  // what left the list is forgotten, and comes back unplayed
    } else {
        MessageBoxW(g_main, L"The list couldn't be saved.", APP, MB_OK | MB_ICONWARNING);
    }
    return ok;
}
static void drop(Paths &from, const Paths &gone) {
    std::unordered_map<wstring, bool> g;
    for (auto &x : gone) g[folded(x)] = true;
    from.erase(std::remove_if(from.begin(), from.end(), [&](const wstring &x) { return g.count(folded(x)) != 0; }), from.end());
}

// Looking for a file on a sleeping or unplugged drive can take seconds, so it is done aside.
struct Checked { Paths paths; std::vector<bool> missing; };
static DWORD WINAPI checkThread(void *arg) {
    Checked *c = (Checked *)arg;
    for (auto &p : c->paths) c->missing.push_back(!isFile(p));
    if (!PostMessageW(g_main, WM_CHECKED, 0, (LPARAM)c)) delete c;
    return 0;
}
static void startCheck() {
    if (g_checking || !g_listOn || g_items.empty()) return;
    Checked *c = new Checked;
    for (auto &i : g_items) c->paths.push_back(i.path);
    HANDLE t = CreateThread(0, 0, checkThread, c, 0, 0);
    if (!t) { delete c; return; }
    CloseHandle(t);
    g_checking = true;
}
static void checked(Checked *c) {
    g_checking = false;
    bool changed = false, all = c->paths.size() == g_items.size();
    for (size_t i = 0; i < g_items.size(); i++) {
        size_t j = i < c->paths.size() && c->paths[i] == g_items[i].path ? i : 0;
        while (j < c->paths.size() && c->paths[j] != g_items[i].path) j++;
        if (j == c->paths.size()) { all = false; continue; }
        if (g_items[i].missing != c->missing[j]) { g_items[i].missing = c->missing[j]; changed = true; }
    }
    delete c;
    if (changed) InvalidateRect(g_list, 0, TRUE);
    if (!all) startCheck();
}

// ---------------------------------------------------------------- the window

static int dpi(int v) {
    static int d = 0;
    if (!d) {
        HDC dc = GetDC(0);
        d = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(0, dc);
    }
    return MulDiv(v, d, 96);
}
static int listWidth() { return dpi(280); }
static int barHeight() { return dpi(66); }
static void layoutBar();

static void setTitle(const wstring &s) { SetWindowTextW(g_main, s.empty() ? APP : s.c_str()); }

static void layout() {
    RECT r;
    GetClientRect(g_main, &r);
    int w = (g_listOn && !g_full) ? std::max(0, std::min(listWidth(), (int)r.right - dpi(300))) : 0;
    int h = g_full ? 0 : barHeight();
    ShowWindow(g_list, w ? SW_SHOW : SW_HIDE);
    MoveWindow(g_video, 0, 0, r.right - w, std::max(0, (int)r.bottom - h), TRUE);
    if (h) MoveWindow(g_bar, 0, r.bottom - h, r.right - w, h, TRUE);
    layoutBar();
    if (w) {
        MoveWindow(g_list, r.right - w, 0, w, r.bottom, TRUE);
        RECT c;
        GetClientRect(g_list, &c);
        ListView_SetColumnWidth(g_list, 0, c.right);
    }
}
static RECT workArea() {
    MONITORINFO m = { sizeof m };
    GetMonitorInfoW(MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST), &m);
    return m.rcWork;
}
// Give the whole client area this size, kept on the screen around the same center.
static void sizeClient(int w, int h) {
    RECT r = { 0, 0, w, h }, old, wa = workArea();
    GetWindowRect(g_main, &old);
    AdjustWindowRect(&r, GetWindowLongW(g_main, GWL_STYLE), TRUE);
    int W = std::min(r.right - r.left, wa.right - wa.left), H = std::min(r.bottom - r.top, wa.bottom - wa.top);
    int x = (old.left + old.right - W) / 2, y = (old.top + old.bottom - H) / 2;
    x = std::max((int)wa.left, std::min(x, (int)wa.right - W));
    y = std::max((int)wa.top, std::min(y, (int)wa.bottom - H));
    SetWindowPos(g_main, 0, x, y, W, H, SWP_NOZORDER | SWP_NOACTIVATE);
}
// A double-clicked video opens at its own size at once, so the window waits for it a moment.
static void reveal() {
    if (g_shown) return;
    g_shown = true;
    KillTimer(g_main, TIMER_SHOW);
    ShowWindow(g_main, g_show);
    SetForegroundWindow(g_main);
}
static void fitToVideo() {
    int64_t w = g_width, h = g_height;
    if (g_sized || g_cover || w <= 0 || h <= 0) return;
    g_sized = true;
    if (g_full || IsZoomed(g_main)) return;
    RECT wa = workArea();
    int side = g_listOn ? listWidth() : 0;
    double k = std::min(1.0, std::min(((wa.right - wa.left) * 0.9 - side) / w, ((wa.bottom - wa.top) * 0.9 - barHeight()) / h));
    sizeClient(std::max((int)(w * k), dpi(300)) + side, std::max((int)(h * k), dpi(120)) + barHeight());
    reveal();
}
static void showList(bool on) {
    if (g_listOn == on) return;
    g_listOn = on;
    CheckMenuItem(g_menu, ID_LIST, on ? MF_CHECKED : MF_UNCHECKED);
    if (on) loadList();
    if (!g_full && !IsZoomed(g_main) && !IsIconic(g_main)) {
        RECT r;
        GetClientRect(g_main, &r);
        sizeClient(r.right + (on ? listWidth() : -listWidth()), r.bottom);
    }
    layout();
    if (on) { SetTimer(g_main, TIMER_CHECK, 2000, 0); SetFocus(g_list); }
    else { KillTimer(g_main, TIMER_CHECK); g_inList = false; SetFocus(g_main); }
}
static void fullscreen(bool on) {
    if (g_full == on) return;
    g_full = on;
    LONG style = GetWindowLongW(g_main, GWL_STYLE);
    if (on) {
        GetWindowPlacement(g_main, &g_place);
        MONITORINFO m = { sizeof m };
        GetMonitorInfoW(MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST), &m);
        SetMenu(g_main, 0);
        SetWindowLongW(g_main, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(g_main, HWND_TOP, m.rcMonitor.left, m.rcMonitor.top, m.rcMonitor.right - m.rcMonitor.left,
                     m.rcMonitor.bottom - m.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        SetFocus(g_main);
        // The controls float over the picture while the mouse moves.
        int W = std::min(dpi(760), (int)(m.rcMonitor.right - m.rcMonitor.left)), H = barHeight();
        MoveWindow(g_float, (m.rcMonitor.left + m.rcMonitor.right - W) / 2, m.rcMonitor.bottom - H - dpi(24), W, H, FALSE);
        SetParent(g_bar, g_float);
        MoveWindow(g_bar, 0, 0, W, H, FALSE);
    } else {
        ShowWindow(g_float, SW_HIDE);
        SetParent(g_bar, g_main);
        SetWindowLongW(g_main, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetMenu(g_main, g_menu);
        SetWindowPlacement(g_main, &g_place);
        SetWindowPos(g_main, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    layout();
}

// ---------------------------------------------------------------- playing
// mpv makes and removes its picture window inside ours, and that needs this thread to answer.
// So nothing here may wait for mpv: every call is an async one.

static void command(const char *a, const char *b = 0, const char *c = 0) {
    const char *cmd[] = { a, b, c, 0 };
    mpv_command_async(g_mpv, 0, cmd);
}
// A few words on the picture for a second or so.
static void say(const wstring &text) { command("show-text", utf8(text).c_str(), "1200"); }

static wstring clock(double t) {
    int n = (int)std::max(0.0, t);
    wchar_t b[32];
    if (n >= 3600) wsprintfW(b, L"%d:%02d:%02d", n / 3600, n / 60 % 60, n % 60);
    else wsprintfW(b, L"%d:%02d", n / 60, n % 60);
    return b;
}
static void redrawBar() { InvalidateRect(g_bar, 0, FALSE); }

// The place on the list, so that the next start picks up there. A file opened by itself doesn't count.
static const wchar_t *KEY = L"Software\\PlainPlayer";
static double g_kept = -1;           // the time last written
static void keepPlace() {
    if (!g_fromList || g_now.empty()) return;
    g_kept = g_time;
    wstring t = std::to_wstring(g_time);
    RegSetKeyValueW(HKEY_CURRENT_USER, KEY, L"PlaceFile", REG_SZ, g_now.c_str(), (DWORD)(g_now.size() + 1) * 2);
    RegSetKeyValueW(HKEY_CURRENT_USER, KEY, L"PlaceTime", REG_SZ, t.c_str(), (DWORD)(t.size() + 1) * 2);
}
static void forgetPlace() {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, KEY, L"PlaceFile");
    RegDeleteKeyValueW(HKEY_CURRENT_USER, KEY, L"PlaceTime");
}
static wstring readKey(const wchar_t *name) {
    std::vector<wchar_t> b(32768);
    DWORD n = (DWORD)b.size() * 2;
    return RegGetValueW(HKEY_CURRENT_USER, KEY, name, RRF_RT_REG_SZ, 0, b.data(), &n) ? L"" : b.data();
}

static bool listReady() { return !g_items.empty() && (g_listOn || g_fromList); }
static int find(const wstring &p) {
    for (size_t i = 0; i < g_items.size(); i++) if (same(g_items[i].path, p)) return (int)i;
    return -1;
}

static double g_resume;              // go here once the file is open
static void play(const wstring &path, bool fromList, double at = 0, bool paused = false) {
    if (!g_now.empty() || fromList) g_closeAtEnd = false;
    g_now = g_last = path;
    g_fromList = fromList;
    g_at = fromList ? find(path) : -1;
    g_entry = -1;
    g_time = g_resume = at;
    g_length = 0;
    g_seeking = at > 0;
    g_paused = paused;
    mpv_set_property_async(g_mpv, 0, "pause", MPV_FORMAT_FLAG, &g_paused);
    string p = utf8(path);
    const char *cmd[] = { "loadfile", p.c_str(), 0 };
    mpv_command_async(g_mpv, g_request += 10000, cmd);
    setTitle(nameOf(path));
    if (g_listOn) {
        if (g_at >= 0) ListView_EnsureVisible(g_list, g_at, FALSE);
        InvalidateRect(g_list, 0, TRUE);
    }
    keepPlace();
    redrawBar();
}
// Shuffle remembers its order, so that Previous goes back through it.
static void remember(const wstring &path) {
    if (!g_past.empty()) g_past.resize(g_pastAt + 1);
    g_round = std::min(g_round, g_past.size());
    g_past.push_back(path);
    g_pastAt = g_past.size() - 1;
}
static bool playItem(int i) {
    if (i < 0 || i >= (int)g_items.size()) return false;
    wstring p = g_items[i].path;
    if (!isFile(p)) { g_items[i].missing = true; InvalidateRect(g_list, 0, TRUE); return false; }
    if (g_shuffle) remember(p);
    play(p, true);
    return true;
}
// Only what shuffle plays by itself counts as played, never what the user picks or skips to.
static bool shuffleOn(bool byItself, bool wrap) {
    while (!byItself && g_pastAt + 1 < g_past.size()) {
        wstring p = g_past[++g_pastAt];
        if (find(p) >= 0 && isFile(p)) { play(p, true); return true; }
    }
    Set played = readPlayed();
    for (auto &i : g_items) i.played = played.count(folded(i.path)) != 0;
    for (int round = 0; round < 2; round++) {
        Set heard;
        for (size_t i = g_round; i < g_past.size(); i++) heard[folded(g_past[i])] = true;
        // First what wasn't heard at all, then what is still unplayed, then the one that just ended.
        std::vector<int> group[3];
        for (size_t i = 0; i < g_items.size(); i++) {
            bool last = same(g_items[i].path, g_last);
            if (byItself && g_items[i].played) continue;
            group[last ? 2 : !g_items[i].played && !heard.count(folded(g_items[i].path)) ? 0 : 1].push_back((int)i);
        }
        for (int k = 0; k < (byItself ? 3 : 2); k++) {
            while (!group[k].empty()) {
                size_t n = rand() % group[k].size();
                int i = group[k][n];
                if (playItem(i)) {
                    if (byItself) { g_items[i].played = true; writePlayed(); InvalidateRect(g_list, 0, TRUE); }
                    return true;
                }
                group[k].erase(group[k].begin() + n);
            }
        }
        if (!byItself) return false;
        // Every one has been played: all start over.
        for (auto &i : g_items) i.played = false;
        writePlayed();
        g_round = g_past.size();
        if (!wrap) return false;
    }
    return false;
}
static bool step(int way, bool wrap, bool byItself = false) {
    if (!listReady()) return false;
    if (g_shuffle && way > 0) return shuffleOn(byItself, wrap);
    if (g_shuffle) {
        while (g_pastAt > 0) {
            wstring p = g_past[--g_pastAt];
            if (find(p) >= 0 && isFile(p)) { play(p, true); return true; }
        }
        return false;
    }
    int n = (int)g_items.size(), at = g_fromList ? find(g_last) : -1;
    if (at < 0) at = !g_fromList ? (way > 0 ? -1 : n) : way > 0 ? g_at - 1 : g_at;   // it was taken off the list
    for (int k = 0; k < n; k++) {
        at += way;
        if (at < 0 || at >= n) {
            if (!wrap) return false;
            at = at < 0 ? n - 1 : 0;
        }
        if (playItem(at)) return true;
    }
    return false;
}
static void ended(bool failed) {
    wstring was = g_now;
    g_now.clear();
    if (g_fromList) {
        if (step(1, g_loop == LOOP_LIST, true)) return;
    } else if (g_loop == LOOP_LIST && !failed) {
        play(was, false);
        return;
    } else if (g_closeAtEnd && !g_listOn && !failed) {
        PostMessageW(g_main, WM_CLOSE, 0, 0);
        return;
    }
    if (g_fromList) forgetPlace();      // played to the end: next time starts fresh
    g_time = g_length = 0;
    reveal();
    setTitle(failed ? L"Can't play " + nameOf(was) : L"");
    InvalidateRect(g_list, 0, TRUE);
    redrawBar();
}

// ---------------------------------------------------------------- what the keys and buttons do

static void doPlay() {
    if (g_now.empty()) {
        int i = g_listOn ? ListView_GetNextItem(g_list, -1, LVNI_SELECTED) : -1;
        if (i >= 0 && playItem(i)) return;
        if (!g_last.empty() && isFile(g_last)) play(g_last, g_fromList && find(g_last) >= 0);
        else step(1, false);
        return;
    }
    g_paused = !g_paused;
    mpv_set_property_async(g_mpv, 0, "pause", MPV_FORMAT_FLAG, &g_paused);
    keepPlace();
    say(g_paused ? L"Pause" : L"Play");
    redrawBar();
}
static void doSkip(int seconds) {
    if (g_now.empty()) return;
    wchar_t b[16];
    wsprintfW(b, L"%s%d s", seconds < 0 ? L"-" : L"+", abs(seconds));
    wstring text = b;
    if (g_length > 0) {
        g_time = std::max(0.0, std::min(g_time + seconds, g_length));
        text += L"   " + clock(g_time) + L" / " + clock(g_length);
    }
    g_seeking = true;
    command("seek", std::to_string(seconds).c_str(), "relative+exact");
    say(text);
    redrawBar();
}
static void doStep(int way) {
    bool on = !g_now.empty();
    if (step(way, g_loop == LOOP_LIST)) say(nameOf(g_now));
    else if (way < 0 && on) {               // nothing before it: back to its start
        g_time = 0;
        g_seeking = true;
        command("seek", "0", "absolute+exact");
        say(nameOf(g_now));
    } else if (on && listReady()) say(way > 0 ? L"Last one" : L"First one");
    redrawBar();
}
static void doLoop() {
    static const wchar_t *text[] = { L"Loop off", L"Loop list", L"Loop one" };
    g_loop = (g_loop + 1) % 3;
    const char *one = g_loop == LOOP_ONE ? "inf" : "no";
    mpv_set_property_async(g_mpv, 0, "loop-file", MPV_FORMAT_STRING, &one);
    say(text[g_loop]);
    redrawBar();
}
static void doShuffle() {
    g_shuffle = !g_shuffle;
    g_past.clear();
    g_pastAt = g_round = 0;
    if (g_shuffle && g_fromList && !g_now.empty()) remember(g_now);
    int n = 0;
    for (auto &i : g_items) n += i.played;
    say(!g_shuffle ? L"Shuffle off" : !n ? L"Shuffle on"
        : L"Shuffle on, " + std::to_wstring(n) + L" of " + std::to_wstring(g_items.size()) + L" played");
    InvalidateRect(g_list, 0, TRUE);
    redrawBar();
}
static bool g_drag;                  // the slider is held
static void timeMoved(double t);
static void sliderArrived();

static void drainMpv() {
    while (!g_closing) {
        mpv_event *e = mpv_wait_event(g_mpv, 0);
        if (e->event_id == MPV_EVENT_NONE) return;
        if (e->event_id == MPV_EVENT_FILE_LOADED) {
            if (g_resume > 0) {
                g_seeking = true;
                command("seek", std::to_string(g_resume).c_str(), "absolute+exact");
                g_resume = 0;
            }
        } else if (e->event_id == MPV_EVENT_VIDEO_RECONFIG) {
            // The picture's own window hands the mouse to ours.
            for (HWND c = GetWindow(g_video, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) EnableWindow(c, FALSE);
            mpv_get_property_async(g_mpv, GOT_COVER, "current-tracks/video/albumart", MPV_FORMAT_FLAG);
            mpv_get_property_async(g_mpv, GOT_WIDTH, "dwidth", MPV_FORMAT_INT64);
            mpv_get_property_async(g_mpv, GOT_HEIGHT, "dheight", MPV_FORMAT_INT64);
        } else if (e->event_id == MPV_EVENT_GET_PROPERTY_REPLY) {
            void *d = e->error >= 0 ? ((mpv_event_property *)e->data)->data : 0;
            if (e->reply_userdata == GOT_COVER) g_cover = d ? *(int *)d : 0;
            if (e->reply_userdata == GOT_WIDTH) g_width = d ? *(int64_t *)d : 0;
            if (e->reply_userdata == GOT_HEIGHT) { g_height = d ? *(int64_t *)d : 0; fitToVideo(); }
        } else if (e->event_id == MPV_EVENT_PLAYBACK_RESTART) {
            g_seeking = false;
            reveal();
            sliderArrived();
        } else if (e->event_id == MPV_EVENT_PROPERTY_CHANGE) {
            mpv_event_property *p = (mpv_event_property *)e->data;
            double v = p->format == MPV_FORMAT_DOUBLE ? *(double *)p->data : 0;
            if (e->reply_userdata == SEE_PAUSE) {
                if (p->format == MPV_FORMAT_FLAG && !g_drag) { g_paused = *(int *)p->data; redrawBar(); }
            } else if (g_now.empty()) {
                // nothing is playing
            } else if (e->reply_userdata == SEE_LENGTH) {
                g_length = v;
                redrawBar();
            } else if (!g_seeking && !g_drag && p->format == MPV_FORMAT_DOUBLE) {
                timeMoved(v);
            }
        } else if (e->event_id == MPV_EVENT_COMMAND_REPLY) {
            mpv_node &n = ((mpv_event_command *)e->data)->result;
            if (e->reply_userdata == g_request && e->error >= 0 && n.format == MPV_FORMAT_NODE_MAP)
                for (int i = 0; i < n.u.list->num; i++)
                    if (!strcmp(n.u.list->keys[i], "playlist_entry_id")) g_entry = n.u.list->values[i].u.int64;
        } else if (e->event_id == MPV_EVENT_END_FILE) {
            mpv_event_end_file *f = (mpv_event_end_file *)e->data;
            bool failed = f->reason == MPV_END_FILE_REASON_ERROR;
            if (f->playlist_entry_id == g_entry && !g_now.empty() && (failed || f->reason == MPV_END_FILE_REASON_EOF))
                ended(failed);
        }
    }
}
static void wakeup(void *) { PostMessageW(g_main, WM_MPV, 0, 0); }

static bool startMpv() {
    g_mpv = mpv_create();
    if (!g_mpv) return false;
    int64_t wid = (int64_t)(intptr_t)g_video;
    mpv_set_option(g_mpv, "wid", MPV_FORMAT_INT64, &wid);
    static const char *opt[][2] = {
        { "config", "no" }, { "terminal", "no" }, { "idle", "yes" }, { "force-window", "yes" }, { "keep-open", "no" },
        { "osc", "no" }, { "osd-level", "0" }, { "osd-bar", "no" }, { "osd-font-size", "38" }, { "ytdl", "no" }, { "load-scripts", "no" },
        { "load-stats-overlay", "no" }, { "load-console", "no" }, { "load-select", "no" }, { "load-commands", "no" },
        { "load-positioning", "no" }, { "load-context-menu", "no" }, { "media-controls", "no" },
        { "taskbar-progress", "no" }, { "input-default-bindings", "no" }, { "input-vo-keyboard", "no" },
        { "input-cursor", "no" }, { "cursor-autohide", "no" }, { "drag-and-drop", "no" }, { "hwdec", "auto-safe" },
    };
    for (auto &o : opt) mpv_set_option_string(g_mpv, o[0], o[1]);
    wchar_t log[MAX_PATH];
    if (GetEnvironmentVariableW(L"PLAINPLAYER_LOG", log, MAX_PATH)) mpv_set_option_string(g_mpv, "log-file", utf8(log).c_str());
    if (mpv_initialize(g_mpv) < 0) return false;
    mpv_observe_property(g_mpv, SEE_TIME, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(g_mpv, SEE_LENGTH, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(g_mpv, SEE_PAUSE, "pause", MPV_FORMAT_FLAG);
    mpv_set_wakeup_callback(g_mpv, wakeup, 0);
    return true;
}
static DWORD WINAPI stopMpv(void *) {
    mpv_terminate_destroy(g_mpv);
    PostMessageW(g_main, WM_GONE, 0, 0);
    return 0;
}
// ---------------------------------------------------------------- the controls

enum { B_SHUFFLE, B_PREV, B_BACK, B_PLAY, B_FORWARD, B_NEXT, B_LOOP, B_COUNT };
static RECT g_button[B_COUNT], g_slider;
static int g_hot = -1, g_down = -1;
static bool g_wasPaused, g_sent;
static double g_wanted = -1;         // where the slider wants to be next

static wstring tipText(int b) {
    static const wchar_t *t[] = { L"Shuffle (S)", L"Previous (P)", L"Back 10 seconds (Left)", L"Play or pause (Space)",
                                  L"Forward 10 seconds (Right)", L"Next (N)" };
    if (b < B_LOOP) return t[b];
    return g_loop == LOOP_OFF ? L"Loop: off (L)" : g_loop == LOOP_LIST ? L"Loop: list (L)" : L"Loop: one (L)";
}
static void layoutBar() {
    RECT r;
    GetClientRect(g_bar, &r);
    int side = dpi(r.right > dpi(420) ? 66 : 56);
    g_slider = { side, dpi(6), std::max((int)r.right - side, side + 1), dpi(26) };
    int w = dpi(38), x = (r.right - w * B_COUNT) / 2;
    for (int i = 0; i < B_COUNT; i++, x += w) {
        g_button[i] = { x, dpi(28), x + w, dpi(62) };
        TOOLINFOW t = { TTTOOLINFOW_V1_SIZE };
        t.hwnd = g_bar;
        t.uId = i;
        t.rect = g_button[i];
        SendMessageW(g_tip, TTM_NEWTOOLRECTW, 0, (LPARAM)&t);
    }
    redrawBar();
}
static int sliderX(double t) {
    int w = g_slider.right - g_slider.left;
    return g_slider.left + (g_length > 0 ? (int)(w * std::min(1.0, std::max(0.0, t / g_length))) : 0);
}
static void timeMoved(double t) {
    // A repaint only when it would show.
    bool same = (int)t == (int)g_time && sliderX(t) == sliderX(g_time);
    g_time = t;
    if (fabs(t - g_kept) >= 5) keepPlace();     // now and then, in case Windows goes down
    if (!same) redrawBar();
}

static void drawIcon(Gdiplus::Graphics &g, int b, const RECT &r, Gdiplus::Color color) {
    using namespace Gdiplus;
    // Drawn on a 20 by 20 field in the middle of the button.
    float k = dpi(100) / 100.0f;
    GraphicsState old = g.Save();
    g.TranslateTransform((r.left + r.right) / 2.0f, (r.top + r.bottom) / 2.0f);
    g.ScaleTransform(k, k);
    SolidBrush fill(color);
    Pen pen(color, 1.8f);
    pen.SetLineJoin(LineJoinRound);
    auto tri = [&](float x, float w, float h) {   // points right if w > 0
        PointF p[] = { PointF(x, -h), PointF(x + w, 0), PointF(x, h) };
        g.FillPolygon(&fill, p, 3);
    };
    switch (b) {
    case B_PREV: tri(6, -10, 6); g.FillRectangle(&fill, -7.0f, -6.0f, 2.4f, 12.0f); break;
    case B_NEXT: tri(-6, 10, 6); g.FillRectangle(&fill, 4.6f, -6.0f, 2.4f, 12.0f); break;
    case B_BACK: tri(0, -8, 6); tri(8, -8, 6); break;
    case B_FORWARD: tri(-8, 8, 6); tri(0, 8, 6); break;
    case B_PLAY:
        if (g_now.empty() || g_paused) tri(-6, 14, 9);
        else { g.FillRectangle(&fill, -6.5f, -8.0f, 4.5f, 16.0f); g.FillRectangle(&fill, 2.0f, -8.0f, 4.5f, 16.0f); }
        break;
    case B_SHUFFLE: {
        PointF a[] = { PointF(-9, -4.5f), PointF(-5, -4.5f), PointF(2, 4.5f), PointF(6, 4.5f) };
        PointF c[] = { PointF(-9, 4.5f), PointF(-5, 4.5f), PointF(2, -4.5f), PointF(6, -4.5f) };
        g.DrawLines(&pen, a, 4);
        g.DrawLines(&pen, c, 4);
        for (float y : { -4.5f, 4.5f }) {
            PointF h[] = { PointF(5, y - 3.5f), PointF(10, y), PointF(5, y + 3.5f) };
            g.FillPolygon(&fill, h, 3);
        }
        break;
    }
    case B_LOOP: {
        PointF a[] = { PointF(-9.5f, 1), PointF(-9.5f, -6.5f), PointF(5.5f, -6.5f) };
        PointF c[] = { PointF(9.5f, -1), PointF(9.5f, 6.5f), PointF(-5.5f, 6.5f) };
        g.DrawLines(&pen, a, 3);
        g.DrawLines(&pen, c, 3);
        PointF h[] = { PointF(5, -10), PointF(10, -6.5f), PointF(5, -3) };
        PointF j[] = { PointF(-5, 3), PointF(-10, 6.5f), PointF(-5, 10) };
        g.FillPolygon(&fill, h, 3);
        g.FillPolygon(&fill, j, 3);
        if (g_loop == LOOP_ONE) {
            PointF one[] = { PointF(-2.4f, -1.4f), PointF(0.2f, -3), PointF(0.2f, 3.8f) };
            g.DrawLines(&pen, one, 3);
        }
        break;
    }
    }
    g.Restore(old);
}
static void paintBar(HDC dc, const RECT &r) {
    using namespace Gdiplus;
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.Clear(Color(240, 240, 240));
    const Color ink(40, 40, 40), faint(175, 175, 175), blue(0, 103, 192);

    // The line, the part played, the knob
    bool on = !g_now.empty() && g_length > 0;
    float y = (g_slider.top + g_slider.bottom) / 2.0f, h = (float)dpi(4), x = (float)sliderX(g_time), d = (float)dpi(14);
    SolidBrush back(Color(200, 200, 200)), played(blue);
    g.FillRectangle(&back, (float)g_slider.left, y - h / 2, (float)(g_slider.right - g_slider.left), h);
    if (on) {
        g.FillRectangle(&played, (float)g_slider.left, y - h / 2, x - g_slider.left, h);
        g.FillEllipse(&played, x - d / 2, y - d / 2, d, d);
    }
    bool steps = listReady();
    for (int i = 0; i < B_COUNT; i++) {
        const RECT &b = g_button[i];
        bool dead = ((i == B_NEXT || i == B_PREV) && !steps) || ((i == B_BACK || i == B_FORWARD) && g_now.empty()) ||
                    (i == B_PLAY && g_now.empty() && g_last.empty() && !steps);
        bool lit = (i == B_SHUFFLE && g_shuffle) || (i == B_LOOP && g_loop);
        if (i == g_hot && !dead) {
            SolidBrush hot(i == g_down ? Color(205, 205, 205) : Color(224, 224, 224));
            g.FillRectangle(&hot, (float)b.left + 1, (float)b.top, (float)(b.right - b.left - 2), (float)(b.bottom - b.top));
        }
        drawIcon(g, i, b, dead ? faint : lit ? blue : ink);
        if (lit) g.FillRectangle(&played, (b.left + b.right) / 2.0f - dpi(7), (float)b.bottom - dpi(4), (float)dpi(14), (float)dpi(2));
    }
    g.Flush(FlushIntentionSync);

    HGDIOBJ old = SelectObject(dc, g_font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(40, 40, 40));
    RECT a = { 0, g_slider.top, g_slider.left - dpi(10), g_slider.bottom }, z = { g_slider.right + dpi(10), g_slider.top, r.right, g_slider.bottom };
    if (!g_now.empty()) DrawTextW(dc, clock(g_time).c_str(), -1, &a, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    if (on) DrawTextW(dc, clock(g_length).c_str(), -1, &z, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    SelectObject(dc, old);
}

// Holding the slider pauses, so that the end is not run into. One move at a time goes to mpv.
static void sliderSend(double t) {
    g_wanted = -1;
    g_seeking = g_sent = true;
    command("seek", std::to_string(t).c_str(), "absolute+exact");
}
static void sliderArrived() {
    g_sent = false;
    if (g_drag && g_wanted >= 0) sliderSend(g_wanted);
}
static void sliderTo(int x) {
    double t = g_length * (x - g_slider.left) / std::max(1L, g_slider.right - g_slider.left);
    g_time = std::max(0.0, std::min(t, std::max(0.0, g_length - 0.3)));
    if (g_sent) g_wanted = g_time; else sliderSend(g_time);
    redrawBar();
}
static void sliderEnd(bool commit) {
    if (!g_drag) return;
    g_drag = false;
    if (g_now.empty()) return;
    if (commit) sliderSend(g_time);
    int pause = g_wasPaused;
    mpv_set_property_async(g_mpv, 0, "pause", MPV_FORMAT_FLAG, &pause);
}
static void press(int b) {
    switch (b) {
    case B_SHUFFLE: doShuffle(); break;
    case B_PREV: if (listReady()) doStep(-1); break;
    case B_BACK: doSkip(-10); break;
    case B_PLAY: doPlay(); break;
    case B_FORWARD: doSkip(10); break;
    case B_NEXT: if (listReady()) doStep(1); break;
    case B_LOOP: doLoop(); break;
    }
}
static LRESULT CALLBACK barProc(HWND w, UINT m, WPARAM a, LPARAM b) {
    POINT p = { GET_X_LPARAM(b), GET_Y_LPARAM(b) };
    auto over = [&] {
        for (int i = 0; i < B_COUNT; i++) if (PtInRect(&g_button[i], p)) return i;
        return -1;
    };
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT r;
        GetClientRect(w, &r);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, std::max(1L, r.right), std::max(1L, r.bottom));
        HGDIOBJ old = SelectObject(mem, bmp);
        paintBar(mem, r);
        BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_MOUSEACTIVATE: return g_full ? MA_NOACTIVATE : MA_ACTIVATE;
    case WM_LBUTTONDOWN: {
        SetCapture(w);
        RECT s = g_slider;
        InflateRect(&s, dpi(8), dpi(4));
        if (PtInRect(&s, p) && !g_now.empty() && g_length > 0) {
            g_drag = true;
            g_wasPaused = g_paused;
            int on = 1;
            mpv_set_property_async(g_mpv, 0, "pause", MPV_FORMAT_FLAG, &on);
            sliderTo(p.x);
        } else {
            g_down = over();
        }
        redrawBar();
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (g_drag) { sliderTo(p.x); return 0; }
        int hot = over();
        if (hot != g_hot) { g_hot = hot; redrawBar(); }
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, w, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE: g_hot = -1; redrawBar(); return 0;
    case WM_LBUTTONUP: {
        int b = g_down;
        g_down = -1;
        sliderEnd(true);
        ReleaseCapture();
        if (b >= 0 && b == over()) press(b);
        redrawBar();
        return 0;
    }
    case WM_CAPTURECHANGED: sliderEnd(true); g_down = -1; redrawBar(); return 0;
    case WM_NOTIFY:
        if (((NMHDR *)b)->code == TTN_GETDISPINFOW) {
            NMTTDISPINFOW *t = (NMTTDISPINFOW *)b;
            lstrcpynW(t->szText, tipText((int)t->hdr.idFrom).c_str(), 80);
            t->lpszText = t->szText;
        }
        return 0;
    }
    return DefWindowProcW(w, m, a, b);
}
static void makeBar(WNDCLASSEXW c) {
    c.lpfnWndProc = barProc;
    c.style = 0;
    c.lpszClassName = L"PlainPlayerBar";
    RegisterClassExW(&c);
    c.lpfnWndProc = DefWindowProcW;
    c.lpszClassName = L"PlainPlayerFloat";
    RegisterClassExW(&c);
    g_float = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"PlainPlayerFloat", L"", WS_POPUP, 0, 0, 1, 1, g_main, 0, g_inst, 0);
    g_bar = CreateWindowExW(0, L"PlainPlayerBar", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 1, 1, g_main, 0, g_inst, 0);
    g_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, 0, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, 0, 0, 0, 0, g_main, 0, g_inst, 0);
    for (int i = 0; i < B_COUNT; i++) {
        TOOLINFOW t = { TTTOOLINFOW_V1_SIZE };
        t.uFlags = TTF_SUBCLASS;
        t.hwnd = g_bar;
        t.uId = i;
        t.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(g_tip, TTM_ADDTOOLW, 0, (LPARAM)&t);
    }
}

// ---------------------------------------------------------------- the menu

// With the list showing, files go on the list. One file without the list just plays.
static void openFiles(Paths files) {
    files.erase(std::remove_if(files.begin(), files.end(), [](const wstring &p) { return !isFile(p); }), files.end());
    if (files.empty()) return;
    if (files.size() > 1) showList(true);
    if (g_listOn) changeList([&](Paths &p) { p.insert(p.end(), files.begin(), files.end()); });
    if (!g_listOn || !playItem(find(files[0]))) play(files[0], false);
}
static void fileOpen() {
    std::vector<wchar_t> buf(1 << 20);
    OPENFILENAMEW o = { sizeof o };
    o.hwndOwner = g_main;
    o.lpstrFilter = L"Videos and songs\0"
        L"*.mp4;*.m4v;*.mov;*.mkv;*.webm;*.avi;*.wmv;*.mpg;*.mpeg;*.m2ts;*.mts;*.ts;*.vob;*.flv;*.3gp;*.ogv;"
        L"*.mp3;*.wav;*.flac;*.m4a;*.aac;*.ogg;*.opus;*.wma;*.aif;*.aiff\0All files\0*.*\0";
    o.lpstrFile = buf.data();
    o.nMaxFile = (DWORD)buf.size();
    o.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_ALLOWMULTISELECT | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&o)) return;
    Paths files;
    wstring first = buf.data();
    const wchar_t *p = buf.data() + first.size() + 1;
    if (!*p) files.push_back(first);
    for (; *p; p += wcslen(p) + 1) files.push_back(first + (first.back() == L'\\' ? L"" : L"\\") + p);
    openFiles(files);
}
// The list can be named and kept, as text or as JSON.
static const wchar_t *LAST = L"LastPlaylist";       // the one last saved or loaded
static void setLast(const wstring &file) {
    RegSetKeyValueW(HKEY_CURRENT_USER, KEY, LAST, REG_SZ, file.c_str(), (DWORD)(file.size() + 1) * 2);
}
static bool askFile(bool save, wstring &file) {
    std::vector<wchar_t> buf(32768);
    OPENFILENAMEW o = { sizeof o };
    o.hwndOwner = g_main;
    o.lpstrFilter = save ? L"Text\0*.txt\0JSON\0*.json\0" : L"Playlists\0*.txt;*.json\0All files\0*.*\0";
    o.lpstrFile = buf.data();
    o.nMaxFile = (DWORD)buf.size();
    o.lpstrTitle = save ? L"Save list as" : L"Load list";
    o.lpstrDefExt = save ? L"txt" : 0;
    o.Flags = OFN_EXPLORER | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST : OFN_FILEMUSTEXIST);
    if (!(save ? GetSaveFileNameW(&o) : GetOpenFileNameW(&o))) return false;
    file = buf.data();
    return true;
}
static bool listSave() {
    Paths p;
    wstring file;
    if (!readList(p) || !askFile(true, file)) return false;
    if (!writeFile(file, isJsonName(file) ? listJson(p) : listText(p))) {
        MessageBoxW(g_main, (L"Couldn't save " + nameOf(file) + L".").c_str(), APP, MB_OK | MB_ICONWARNING);
        return false;
    }
    setLast(file);
    return true;
}
static void listLoad() {
    Paths fresh, now, kept;
    wstring file;
    if (!askFile(false, file)) return;
    if (!readPlaylist(file, fresh)) {
        MessageBoxW(g_main, (nameOf(file) + L" isn't a list Plain Player can read.").c_str(), APP, MB_OK | MB_ICONWARNING);
        return;
    }
    // The list that is there now is only asked about when it isn't saved.
    if (readList(now) && !now.empty() && now != fresh && !(readPlaylist(readKey(LAST), kept) && kept == now)) {
        int a = MessageBoxW(g_main, L"The list you have now isn't saved. Save it first?", APP, MB_YESNOCANCEL | MB_ICONQUESTION);
        if (a == IDCANCEL || (a == IDYES && !listSave())) return;
    }
    if (!changeList([&](Paths &p) { p = fresh; }, true)) return;
    setLast(file);
    if (g_full) fullscreen(false);
    showList(true);
    SetFocus(g_list);
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED);
    if (!g_items.empty()) {
        ListView_SetItemState(g_list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(g_list, 0, FALSE);
    }
}

// The About window: name, keys, license. It sizes itself to what it says.
static const struct { const wchar_t *keys, *what; } ABOUT[] = {
    { L"Space", L"Play or pause" }, { L"Left|Right", L"Skip 10 seconds" }, { L"P|N", L"Previous, next" },
    { L"L", L"Loop: list, one, off" }, { L"S", L"Shuffle" }, { L"F", L"Full screen" }, { L"Esc", L"Close" },
    { 0, L"On the list" }, { L"Drag", L"Move a file" }, { L"Delete", L"Take a file off" },
};
static HFONT g_big;
static HWND g_about;

static SIZE textSize(HDC dc, HFONT f, const wstring &t) {
    HGDIOBJ old = SelectObject(dc, f);
    SIZE s;
    GetTextExtentPoint32W(dc, t.c_str(), (int)t.size(), &s);
    SelectObject(dc, old);
    return s;
}
// Draws it, or with no room given yet only measures it.
static SIZE paintAbout(HDC dc, int width) {
    const int pad = dpi(24), row = dpi(30), icon = dpi(64), col = dpi(132);
    const COLORREF ink = RGB(32, 32, 32), soft = RGB(105, 105, 105);
    int y = pad, right = 0;
    auto text = [&](int x, int cy, HFONT f, COLORREF c, const wstring &t) {
        SIZE s = textSize(dc, f, t);
        if (width) {
            HGDIOBJ old = SelectObject(dc, f);
            SetTextColor(dc, c);
            TextOutW(dc, x, cy - s.cy / 2, t.c_str(), (int)t.size());
            SelectObject(dc, old);
        }
        right = std::max(right, x + (int)s.cx);
        return (int)s.cx;
    };
    auto line = [&](int at) {
        RECT r = { pad, at, width - pad, at + 1 };
        HBRUSH b = CreateSolidBrush(RGB(225, 225, 225));
        if (width) FillRect(dc, &r, b);
        DeleteObject(b);
    };
    SetBkMode(dc, TRANSPARENT);
    if (width) {
        HICON i = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(ID_ICON), IMAGE_ICON, icon, icon, 0);
        DrawIconEx(dc, pad, y, i, icon, icon, 0, 0, DI_NORMAL);
        DestroyIcon(i);
    }
    int x = pad + icon + dpi(16);
    text(x, y + dpi(20), g_big, ink, L"Plain Player");
    text(x, y + dpi(48), g_font, soft, L"Version 1.4");
    y += icon + dpi(16);
    text(pad, y + dpi(8), g_font, ink, L"Plays a video or a song. Nothing else.");
    y += dpi(32);
    line(y);
    y += dpi(10);
    for (auto &k : ABOUT) {
        if (!k.keys) {
            y += dpi(8);
            line(y);
            y += dpi(10);
            text(pad, y + row / 2, g_bold, ink, k.what);
            y += row;
            continue;
        }
        // Each key in its own little box
        int at = pad;
        wstring all = k.keys;
        for (size_t i = 0; i <= all.size();) {
            size_t j = std::min(all.find(L'|', i), all.size());
            wstring t = all.substr(i, j - i);
            int w = std::max(dpi(26), (int)textSize(dc, g_font, t).cx + dpi(14));
            if (width) {
                HPEN pen = CreatePen(PS_SOLID, 1, RGB(190, 190, 190));
                HBRUSH face = CreateSolidBrush(RGB(247, 247, 247));
                HGDIOBJ p0 = SelectObject(dc, pen), b0 = SelectObject(dc, face);
                RoundRect(dc, at, y + dpi(3), at + w, y + row - dpi(3), dpi(6), dpi(6));
                SelectObject(dc, p0);
                SelectObject(dc, b0);
                DeleteObject(pen);
                DeleteObject(face);
            }
            text(at + (w - textSize(dc, g_font, t).cx) / 2, y + row / 2, g_font, ink, t);
            at += w + dpi(6);
            i = j + 1;
        }
        text(pad + col, y + row / 2, g_font, ink, k.what);
        y += row;
    }
    y += dpi(8);
    line(y);
    y += dpi(20);
    text(pad, y, g_font, soft, L"Free software under the GPL.");
    y += dpi(20);
    text(pad, y, g_font, soft, L"Made with mpv (mpv.io).");
    y += dpi(12) + pad;
    return { right + pad, y };
}
static LRESULT CALLBACK aboutProc(HWND w, UINT m, WPARAM a, LPARAM b) {
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT r;
        GetClientRect(w, &r);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, r.right, r.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        FillRect(mem, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
        paintAbout(mem, r.right);
        BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_CTLCOLORBTN: return (LRESULT)GetStockObject(WHITE_BRUSH);
    case WM_COMMAND: if (LOWORD(a) == IDOK || LOWORD(a) == IDCANCEL) SendMessageW(w, WM_CLOSE, 0, 0); return 0;
    case WM_CLOSE:
        EnableWindow(g_main, TRUE);     // before it goes, so that the player comes back to the front
        DestroyWindow(w);
        return 0;
    case WM_DESTROY: g_about = 0; return 0;
    }
    return DefWindowProcW(w, m, a, b);
}
static void about() {
    if (g_about) return;
    if (!g_big) {
        LOGFONTW f;
        GetObjectW(g_font, sizeof f, &f);
        f.lfHeight = f.lfHeight * 19 / 10;
        f.lfWeight = FW_SEMIBOLD;
        g_big = CreateFontIndirectW(&f);
        WNDCLASSEXW c = { sizeof c };
        c.lpfnWndProc = aboutProc;
        c.hInstance = g_inst;
        c.hCursor = LoadCursor(0, IDC_ARROW);
        c.lpszClassName = L"PlainPlayerAbout";
        RegisterClassExW(&c);
    }
    HDC dc = GetDC(g_main);
    SIZE s = paintAbout(dc, 0);
    ReleaseDC(g_main, dc);
    s.cx = std::max(s.cx, (LONG)dpi(340));
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT r = { 0, 0, s.cx, s.cy }, o, wa = workArea();
    AdjustWindowRectEx(&r, style, FALSE, WS_EX_DLGMODALFRAME);
    GetWindowRect(g_main, &o);
    int W = r.right - r.left, H = r.bottom - r.top;
    int x = std::max((int)wa.left, std::min((int)(o.left + o.right - W) / 2, (int)wa.right - W));
    int y = std::max((int)wa.top, std::min((int)(o.top + o.bottom - H) / 2, (int)wa.bottom - H));
    g_about = CreateWindowExW(WS_EX_DLGMODALFRAME, L"PlainPlayerAbout", L"About Plain Player", style, x, y, W, H, g_main, 0, g_inst, 0);
    int bw = dpi(80), bh = dpi(28);
    HWND ok = CreateWindowExW(0, L"BUTTON", L"OK", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                              s.cx - dpi(24) - bw, s.cy - dpi(24) - bh, bw, bh, g_about, (HMENU)IDOK, g_inst, 0);
    SendMessageW(ok, WM_SETFONT, (WPARAM)g_font, 0);
    EnableWindow(g_main, FALSE);
    ShowWindow(g_about, SW_SHOW);
    SetFocus(ok);
}

// ---------------------------------------------------------------- moving files on the list

static Paths g_moving;               // what is being dragged
static int g_drop = -1;              // it would land before this one

static Paths selected() {
    Paths p;
    for (int i = -1; (i = ListView_GetNextItem(g_list, i, LVNI_SELECTED)) >= 0;) p.push_back(g_items[i].path);
    return p;
}
static void dragOver() {
    POINT p;
    RECT r, row;
    GetCursorPos(&p);
    ScreenToClient(g_list, &p);
    GetClientRect(g_list, &r);
    int top = ListView_GetTopIndex(g_list), n = (int)g_items.size();
    if (!n || !ListView_GetItemRect(g_list, top, &row, LVIR_BOUNDS)) return;
    int h = std::max(1L, row.bottom - row.top);
    if (p.y < r.top) ListView_Scroll(g_list, 0, -h);
    if (p.y >= r.bottom) ListView_Scroll(g_list, 0, h);
    int y = std::max(r.top, std::min(p.y, r.bottom));
    int at = std::max(0, std::min(n, ListView_GetTopIndex(g_list) + (int)(y - row.top + h / 2) / h));
    if (at != g_drop) { g_drop = at; InvalidateRect(g_list, 0, FALSE); }
}
static void dragStart() {
    g_moving = selected();
    if (g_moving.empty()) return;
    SetCapture(g_main);
    SetTimer(g_main, TIMER_DRAG, 60, 0);
    dragOver();
}
static void dragEnd(bool move) {
    if (g_moving.empty()) return;
    Paths m;
    m.swap(g_moving);
    int at = g_drop;
    g_drop = -1;
    KillTimer(g_main, TIMER_DRAG);
    ReleaseCapture();
    InvalidateRect(g_list, 0, FALSE);
    if (!move || at < 0) return;
    // It goes before the first file from there on that isn't moving itself.
    auto moves = [&](const wstring &x) { return std::any_of(m.begin(), m.end(), [&](const wstring &y) { return same(x, y); }); };
    while (at < (int)g_items.size() && moves(g_items[at].path)) at++;
    wstring before = at < (int)g_items.size() ? g_items[at].path : L"";
    changeList([&](Paths &p) {
        drop(p, m);
        size_t i = 0;
        while (i < p.size() && (before.empty() || !same(p[i], before))) i++;
        p.insert(p.begin() + i, m.begin(), m.end());
    });
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED);
    for (size_t i = 0; i < m.size(); i++)
        ListView_SetItemState(g_list, find(m[i]), LVIS_SELECTED | (i ? 0 : LVIS_FOCUSED), LVIS_SELECTED | (i ? 0 : LVIS_FOCUSED));
}

// ---------------------------------------------------------------- mouse and keys

static bool key(WPARAM k, bool repeat) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0, list = GetFocus() == g_list;
    if (ctrl) {
        if (k == 'O') SendMessageW(g_main, WM_COMMAND, ID_OPEN, 0);
        else if (k == 'L') SendMessageW(g_main, WM_COMMAND, ID_LIST, 0);
        else if (k == 'S') SendMessageW(g_main, WM_COMMAND, ID_SAVE, 0);
        else return false;
        return true;
    }
    if (repeat && (k == VK_SPACE || k == VK_RETURN || k == 'F' || k == 'L' || k == 'S')) return true;
    switch (k) {
    case VK_ESCAPE:
        if (!g_moving.empty()) dragEnd(false); else PostMessageW(g_main, WM_CLOSE, 0, 0);
        return true;
    case VK_SPACE: doPlay(); return true;
    case VK_LEFT: doSkip(-10); return true;
    case VK_RIGHT: doSkip(10); return true;
    case 'P': press(B_PREV); return true;
    case 'N': press(B_NEXT); return true;
    case 'L': doLoop(); return true;
    case 'S': doShuffle(); return true;
    case 'F': fullscreen(!g_full); return true;
    case VK_RETURN:
        if (list && !playItem(ListView_GetNextItem(g_list, -1, LVNI_FOCUSED))) MessageBeep(MB_OK);
        return true;
    case VK_DELETE:
        if (list) {
            Paths gone = selected();
            int first = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
            if (!gone.empty()) {
                changeList([&](Paths &p) { drop(p, gone); });
                ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED);
                first = std::min(first, (int)g_items.size() - 1);
                if (first >= 0) ListView_SetItemState(g_list, first, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            }
        }
        return true;
    }
    return false;
}

static LRESULT CALLBACK videoProc(HWND w, UINT m, WPARAM a, LPARAM b) {
    static POINT down, last;
    static bool held, hidden;
    switch (m) {
    case WM_ERASEBKGND: {
        RECT r;
        GetClientRect(w, &r);
        FillRect((HDC)a, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
        return 1;
    }
    case WM_LBUTTONDBLCLK: held = false; ReleaseCapture(); fullscreen(!g_full); return 0;
    case WM_LBUTTONDOWN: held = true; GetCursorPos(&down); SetCapture(w); g_inList = false; SetFocus(g_main); return 0;
    case WM_LBUTTONUP: held = false; ReleaseCapture(); return 0;
    case WM_CAPTURECHANGED: held = false; return 0;
    case WM_MOUSEMOVE: {
        POINT p;
        GetCursorPos(&p);
        if (p.x != last.x || p.y != last.y) {
            last = p;
            if (hidden) { hidden = false; SetCursor(LoadCursor(0, IDC_ARROW)); }
            SetTimer(w, TIMER_CURSOR, g_full ? 1800 : 700, 0);
            if (g_full && !IsWindowVisible(g_float)) ShowWindow(g_float, SW_SHOWNOACTIVATE);
        }
        if (held && !g_full && !IsZoomed(g_main) && (abs(p.x - down.x) > 4 || abs(p.y - down.y) > 4)) {
            held = false;
            ReleaseCapture();
            SendMessageW(g_main, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(p.x, p.y));
        }
        return 0;
    }
    case WM_TIMER: {
        POINT p;
        GetCursorPos(&p);
        HWND under = WindowFromPoint(p);
        if (g_full && (under == g_bar || g_drag)) return 0;   // stays while the mouse is on it
        KillTimer(w, TIMER_CURSOR);
        if (g_full) ShowWindow(g_float, SW_HIDE);
        if (!g_now.empty() && (under == w || IsChild(w, under)) && GetForegroundWindow() == g_main) { hidden = true; SetCursor(0); }
        return 0;
    }
    case WM_SETCURSOR:
        SetCursor(hidden ? 0 : LoadCursor(0, IDC_ARROW));
        return TRUE;
    }
    return DefWindowProcW(w, m, a, b);
}

// Room for the longest number, in bold
static int numberWidth() {
    HDC dc = GetDC(g_list);
    HGDIOBJ old = SelectObject(dc, g_bold);
    wstring t(std::to_wstring(g_items.size()).size(), L'0');
    SIZE s;
    GetTextExtentPoint32W(dc, t.c_str(), (int)t.size(), &s);
    SelectObject(dc, old);
    ReleaseDC(g_list, dc);
    return dpi(10) + s.cx;
}
static LRESULT listNotify(NMHDR *h) {
    switch (h->code) {
    case LVN_GETDISPINFOW: {
        LVITEMW &i = ((NMLVDISPINFOW *)h)->item;
        if ((i.mask & LVIF_TEXT) && i.iItem < (int)g_items.size())
            lstrcpynW(i.pszText, nameOf(g_items[i.iItem].path).c_str(), i.cchTextMax);
        return 0;
    }
    case LVN_GETINFOTIPW: {
        NMLVGETINFOTIPW *t = (NMLVGETINFOTIPW *)h;
        if (t->iItem < (int)g_items.size()) lstrcpynW(t->pszText, g_items[t->iItem].path.c_str(), t->cchTextMax);
        return 0;
    }
    case NM_SETFOCUS: g_inList = true; return 0;
    case LVN_BEGINDRAG: dragStart(); return 0;
    case LVN_ITEMACTIVATE: if (!playItem(((NMITEMACTIVATE *)h)->iItem)) MessageBeep(MB_OK); return 0;
    case NM_CUSTOMDRAW: {
        NMLVCUSTOMDRAW *d = (NMLVCUSTOMDRAW *)h;
        if (d->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        if (d->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
            size_t i = d->nmcd.dwItemSpec;
            if (i >= g_items.size()) return CDRF_DODEFAULT;
            // Drawn here, so that a missing file stays red when it is selected too.
            RECT r;
            ListView_GetItemRect(g_list, (int)i, &r, LVIR_BOUNDS);
            bool sel = ListView_GetItemState(g_list, (int)i, LVIS_SELECTED) != 0;
            HBRUSH b = CreateSolidBrush(sel ? RGB(205, 226, 247) : RGB(255, 255, 255));
            FillRect(d->nmcd.hdc, &r, b);
            DeleteObject(b);
            HGDIOBJ old = SelectObject(d->nmcd.hdc, !g_now.empty() && same(g_items[i].path, g_now) ? g_bold : g_font);
            SetBkMode(d->nmcd.hdc, TRANSPARENT);
            SetTextColor(d->nmcd.hdc, g_items[i].missing ? RGB(208, 0, 0) : RGB(0, 0, 0));
            RECT num = r;
            num.right = r.left + numberWidth();
            r.left = num.right + dpi(10);
            r.right -= dpi(g_shuffle ? 26 : 8);
            if (g_shuffle && g_items[i].played) {
                HPEN pen = CreatePen(PS_SOLID, dpi(2), RGB(0, 103, 192));
                HGDIOBJ was = SelectObject(d->nmcd.hdc, pen);
                int x = r.right + dpi(6), y = (r.top + r.bottom) / 2;
                POINT tick[] = { { x, y }, { x + dpi(4), y + dpi(4) }, { x + dpi(11), y - dpi(5) } };
                Polyline(d->nmcd.hdc, tick, 3);
                SelectObject(d->nmcd.hdc, was);
                DeleteObject(pen);
            }
            COLORREF name = SetTextColor(d->nmcd.hdc, g_items[i].missing ? RGB(208, 0, 0) : RGB(120, 120, 120));
            DrawTextW(d->nmcd.hdc, std::to_wstring(i + 1).c_str(), -1, &num, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
            SetTextColor(d->nmcd.hdc, name);
            DrawTextW(d->nmcd.hdc, nameOf(g_items[i].path).c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            SelectObject(d->nmcd.hdc, old);
            // Where a dragged file would land
            bool above = g_drop == (int)i, below = g_drop == (int)g_items.size() && i + 1 == g_items.size();
            if (above || below) {
                RECT line;
                ListView_GetItemRect(g_list, (int)i, &line, LVIR_BOUNDS);
                if (above) line.bottom = line.top + dpi(2); else line.top = line.bottom - dpi(2);
                HBRUSH blue = CreateSolidBrush(RGB(0, 103, 192));
                FillRect(d->nmcd.hdc, &line, blue);
                DeleteObject(blue);
            }
            return CDRF_SKIPDEFAULT;
        }
    }
    }
    return 0;
}

static LRESULT CALLBACK mainProc(HWND w, UINT m, WPARAM a, LPARAM b) {
    switch (m) {
    case WM_MPV: drainMpv(); return 0;
    case WM_CHECKED: checked((Checked *)b); return 0;
    case WM_SIZE: if (a != SIZE_MINIMIZED && g_list) layout(); return 0;
    case WM_SETFOCUS: if (g_listOn && g_inList && !g_full) SetFocus(g_list); return 0;
    case WM_MOUSEMOVE: if (!g_moving.empty()) dragOver(); return 0;
    case WM_LBUTTONUP: dragEnd(true); return 0;
    case WM_CAPTURECHANGED: dragEnd(false); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_GETMINMAXINFO: {
        RECT r = { 0, 0, dpi(300), dpi(80) + barHeight() };
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, TRUE);
        ((MINMAXINFO *)b)->ptMinTrackSize = { r.right - r.left, r.bottom - r.top };
        return 0;
    }
    case WM_TIMER:
        if (a == TIMER_QUIT) ExitProcess(1);
        if (a == TIMER_SHOW) reveal();
        if (a == TIMER_DRAG) dragOver();
        if (a == TIMER_CHECK && g_moving.empty()) {
            FILETIME t = listTime();
            if (CompareFileTime(&t, &g_listTime)) loadList(); else startCheck();
        }
        return 0;
    case WM_NOTIFY:
        if (((NMHDR *)b)->hwndFrom == g_list) return listNotify((NMHDR *)b);
        break;
    case WM_DROPFILES: {
        Paths files;
        UINT n = DragQueryFileW((HDROP)a, 0xFFFFFFFF, 0, 0);
        for (UINT i = 0; i < n; i++) {
            wstring s(DragQueryFileW((HDROP)a, i, 0, 0) + 1, 0);
            s.resize(DragQueryFileW((HDROP)a, i, &s[0], (UINT)s.size()));
            files.push_back(s);
        }
        DragFinish((HDROP)a);
        SetForegroundWindow(w);
        openFiles(files);
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(a)) {
        case ID_OPEN: fileOpen(); return 0;
        case ID_LOAD: listLoad(); return 0;
        case ID_SAVE: listSave(); return 0;
        case ID_EXIT: PostMessageW(w, WM_CLOSE, 0, 0); return 0;
        case ID_LIST: if (g_full) fullscreen(false); showList(!g_listOn); return 0;
        case ID_ABOUT: about(); return 0;
        }
        break;
    case WM_CLOSE:
        // mpv lets go of our window first, then the window goes.
        if (g_closing) return 0;
        keepPlace();
        g_closing = true;
        ShowWindow(g_float, SW_HIDE);
        ShowWindow(w, SW_HIDE);
        SetTimer(w, TIMER_QUIT, 3000, 0);
        CloseHandle(CreateThread(0, 0, stopMpv, 0, 0, 0));
        return 0;
    case WM_ENDSESSION: if (a) keepPlace(); return 0;
    case WM_GONE: DestroyWindow(w); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, a, b);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int show) {
    g_inst = inst;
    g_show = show;
    SetErrorMode(SEM_FAILCRITICALERRORS);   // no "insert a disk" boxes for unplugged drives
    CoInitializeEx(0, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);
    Gdiplus::GdiplusStartupInput gdi;
    ULONG_PTR token;
    Gdiplus::GdiplusStartup(&token, &gdi, 0);
    srand(GetTickCount());

    wstring file;
    int argc;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc && file.empty(); i++)
        if (wcscmp(argv[i], L"--")) file = fullPath(argv[i]);
    LocalFree(argv);

    WNDCLASSEXW c = { sizeof c };
    c.hInstance = inst;
    c.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(ID_ICON));
    c.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(ID_ICON), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    c.hCursor = LoadCursor(0, IDC_ARROW);
    c.lpfnWndProc = mainProc;
    c.lpszClassName = L"PlainPlayer";
    RegisterClassExW(&c);
    c.lpfnWndProc = videoProc;
    c.style = CS_DBLCLKS;
    c.lpszClassName = L"PlainPlayerVideo";
    RegisterClassExW(&c);

    g_menu = LoadMenuW(inst, MAKEINTRESOURCEW(ID_MENU));
    g_main = CreateWindowExW(WS_EX_ACCEPTFILES, L"PlainPlayer", APP, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, 640, 400, 0, g_menu, inst, 0);
    g_video = CreateWindowExW(0, L"PlainPlayerVideo", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 1, 1, g_main, 0, inst, 0);
    g_list = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_CLIPSIBLINGS | LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_OWNERDATA | LVS_SHOWSELALWAYS,
                             0, 0, 1, 1, g_main, 0, inst, 0);
    ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_INFOTIP | LVS_EX_DOUBLEBUFFER);
    NONCLIENTMETRICSW nm = { sizeof nm };
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof nm, &nm, 0);
    g_font = CreateFontIndirectW(&nm.lfMessageFont);
    nm.lfMessageFont.lfWeight = FW_BOLD;
    g_bold = CreateFontIndirectW(&nm.lfMessageFont);
    makeBar(c);
    SendMessageW(g_list, WM_SETFONT, (WPARAM)g_font, 0);
    ListView_SetImageList(g_list, ImageList_Create(1, dpi(24), ILC_COLOR, 1, 1), LVSIL_SMALL);  // row height
    LVCOLUMNW col = { LVCF_WIDTH };
    ListView_InsertColumn(g_list, 0, &col);

    if (!startMpv()) {
        MessageBoxW(0, L"The player couldn't start.", APP, MB_OK | MB_ICONERROR);
        return 1;
    }
    RECT wa = workArea();
    RECT at;
    GetWindowRect(g_main, &at);
    SetWindowPos(g_main, 0, (wa.left + wa.right - at.right + at.left) / 2, (wa.top + wa.bottom - at.bottom + at.top) / 2,
                 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    sizeClient(std::min(dpi(640), (int)(wa.right - wa.left)), dpi(360) + barHeight());
    layout();
    if (!file.empty()) {
        play(file, false);
        g_closeAtEnd = true;
        SetTimer(g_main, TIMER_SHOW, 800, 0);
    } else {
        Paths p;
        if (readList(p) && !p.empty()) showList(true);
        // Back to the same file and time, paused, so that nothing starts by itself.
        int i = find(readKey(L"PlaceFile"));
        if (i >= 0) ListView_SetItemState(g_list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        if (i >= 0 && isFile(g_items[i].path)) {
            SetTimer(g_main, TIMER_SHOW, 800, 0);
            play(g_items[i].path, true, std::max(0.0, _wtof(readKey(L"PlaceTime").c_str())), true);
        } else {
            if (i >= 0) ListView_EnsureVisible(g_list, i, FALSE);
            reveal();
        }
    }

    MSG msg;
    while (GetMessageW(&msg, 0, 0, 0) > 0) {
        if (g_about && IsDialogMessageW(g_about, &msg)) continue;     // Enter and Esc close it
        if (msg.message == WM_KEYDOWN && (msg.hwnd == g_main || IsChild(g_main, msg.hwnd)) && key(msg.wParam, (msg.lParam >> 30) & 1)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    ExitProcess(0);
}
