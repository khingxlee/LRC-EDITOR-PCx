// LRC Editor - native Win32 application (no WebView, no HTML, no .NET).
// Derived from the idea of Spikatrix's LRC Editor (GPL-3.0).
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <mfplay.h>
#include <mferror.h>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cwchar>

#ifdef _MSC_VER
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

struct Line { long long ms; std::wstring text; };   // ms < 0 means "not stamped"

enum {
    ID_AUDIO = 100, ID_OPEN, ID_PASTE, ID_SAVE, ID_PLAY, ID_BACK, ID_FWD, ID_STAMP,
    ID_MINUS, ID_PLUS, ID_JUMP, ID_CLEAR, ID_INSERT, ID_DELETE, ID_APPLY, ID_SHIFT,
    ID_LIST, ID_SEEK, ID_SPEED, ID_TEXT, ID_TITLE, ID_ARTIST, ID_ALBUM, ID_SHIFTVAL,
    ID_SELALL
};

static HWND g_main, g_list, g_seek, g_speed, g_text, g_title, g_artist, g_album, g_shift, g_time, g_status;
static IMFPMediaPlayer* g_player;
static std::vector<Line> g_lines;
static std::vector<std::wstring> g_otherTags;
static std::wstring g_lrcPath, g_autoPath;
static bool g_dirty, g_hasAudio, g_dragging;
static int g_dpi = 96;
static HFONT g_font, g_big;

static int S(int v) { return MulDiv(v, g_dpi, 96); }
static void Status(const std::wstring& s) { SetWindowTextW(g_status, s.c_str()); }

static std::wstring GetText(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s(n + 1, L'\0');
    GetWindowTextW(h, &s[0], n + 1);
    s.resize(n);
    return s;
}

static std::wstring Stamp(long long ms) {
    wchar_t b[32];
    swprintf(b, 32, L"%02d:%02d.%02d", (int)(ms / 60000), (int)(ms / 1000 % 60), (int)(ms % 1000 / 10));
    return b;
}

// ---------- audio ----------
class Callback : public IMFPMediaPlayerCallback {
public:
    STDMETHODIMP QueryInterface(REFIID riid, void** p) override {
        if (riid == __uuidof(IMFPMediaPlayerCallback) || riid == IID_IUnknown) { *p = this; return S_OK; }
        *p = nullptr; return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 1; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP_(void) OnMediaPlayerEvent(MFP_EVENT_HEADER* e) override {
        if (FAILED(e->hrEvent)) { g_hasAudio = false; Status(L"Could not play this audio file."); }
        else if (e->eEventType == MFP_EVENT_TYPE_MEDIAITEM_SET) { g_hasAudio = true; Status(L"Audio ready. Space = play, Enter = stamp."); }
    }
};
static Callback g_callback;

static long long Position() {
    if (!g_player || !g_hasAudio) return 0;
    PROPVARIANT v; PropVariantInit(&v);
    long long ms = 0;
    if (SUCCEEDED(g_player->GetPosition(GUID_NULL, &v))) ms = v.hVal.QuadPart / 10000;
    PropVariantClear(&v);
    return ms;
}
static long long Duration() {
    if (!g_player || !g_hasAudio) return 0;
    PROPVARIANT v; PropVariantInit(&v);
    long long ms = 0;
    if (SUCCEEDED(g_player->GetDuration(GUID_NULL, &v))) ms = v.uhVal.QuadPart / 10000;
    PropVariantClear(&v);
    return ms;
}
static void Seek(long long ms) {
    if (!g_player || !g_hasAudio) return;
    ms = std::max(0LL, std::min(ms, Duration()));
    PROPVARIANT v; PropVariantInit(&v);
    v.vt = VT_I8; v.hVal.QuadPart = ms * 10000;
    g_player->SetPosition(GUID_NULL, &v);
}
static bool Playing() {
    MFP_MEDIAPLAYER_STATE st = MFP_MEDIAPLAYER_STATE_EMPTY;
    return g_player && SUCCEEDED(g_player->GetState(&st)) && st == MFP_MEDIAPLAYER_STATE_PLAYING;
}
static void TogglePlay() {
    if (!g_hasAudio) { Status(L"Open an audio file first."); return; }
    if (Playing()) g_player->Pause(); else g_player->Play();
}

// ---------- list ----------
static void RefreshRow(int i) {
    std::wstring t = g_lines[i].ms < 0 ? L"--:--.--" : Stamp(g_lines[i].ms);
    ListView_SetItemText(g_list, i, 0, &t[0]);
    ListView_SetItemText(g_list, i, 1, const_cast<wchar_t*>(g_lines[i].text.c_str()));
}
static void Select(int i) {
    ListView_SetItemState(g_list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    if (i < 0 || i >= (int)g_lines.size()) return;
    ListView_SetItemState(g_list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(g_list, i, FALSE);
}
static void Rebuild(int sel) {
    ListView_DeleteAllItems(g_list);
    for (int i = 0; i < (int)g_lines.size(); i++) {
        LVITEMW it = {}; it.iItem = i;
        ListView_InsertItem(g_list, &it);
        RefreshRow(i);
    }
    Select(sel);
}
static std::vector<int> Selection() {
    std::vector<int> r;
    for (int i = -1; (i = ListView_GetNextItem(g_list, i, LVNI_SELECTED)) >= 0;) r.push_back(i);
    return r;
}

// ---------- files ----------
static std::wstring Decode(const std::string& s) {
    if (s.size() >= 2 && (unsigned char)s[0] == 0xFF && (unsigned char)s[1] == 0xFE)
        return std::wstring((const wchar_t*)(s.data() + 2), (s.size() - 2) / 2);
    size_t off = s.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    if (s.size() == off) return L"";
    UINT cp = CP_UTF8; DWORD fl = MB_ERR_INVALID_CHARS;
    int len = (int)(s.size() - off);
    int n = MultiByteToWideChar(cp, fl, s.data() + off, len, nullptr, 0);
    if (!n) { cp = CP_ACP; fl = 0; n = MultiByteToWideChar(cp, fl, s.data() + off, len, nullptr, 0); }
    std::wstring w(n, L'\0');
    MultiByteToWideChar(cp, fl, s.data() + off, len, &w[0], n);
    return w;
}

static bool ParseTime(const std::wstring& t, long long& ms) {
    int m = 0, used = 0; double s = 0;
    if (swscanf(t.c_str(), L"%d:%lf%n", &m, &s, &used) != 2 || used != (int)t.size() || m < 0 || s < 0) return false;
    ms = m * 60000LL + (long long)(s * 1000 + 0.5);
    return true;
}

static void Parse(const std::wstring& all) {
    g_lines.clear(); g_otherTags.clear();
    SetWindowTextW(g_title, L""); SetWindowTextW(g_artist, L""); SetWindowTextW(g_album, L"");
    long long offset = 0;
    size_t p = 0;
    while (p < all.size()) {
        size_t e = all.find(L'\n', p);
        if (e == std::wstring::npos) e = all.size();
        std::wstring line = all.substr(p, e - p);
        p = e + 1;
        while (!line.empty() && line.back() == L'\r') line.pop_back();
        std::vector<long long> times;
        bool tag = false;
        while (!line.empty() && line[0] == L'[') {
            size_t c = line.find(L']');
            if (c == std::wstring::npos) break;
            std::wstring in = line.substr(1, c - 1);
            long long ms;
            if (ParseTime(in, ms)) times.push_back(ms);
            else if (in.compare(0, 3, L"ti:") == 0) { SetWindowTextW(g_title, in.c_str() + 3); tag = true; }
            else if (in.compare(0, 3, L"ar:") == 0) { SetWindowTextW(g_artist, in.c_str() + 3); tag = true; }
            else if (in.compare(0, 3, L"al:") == 0) { SetWindowTextW(g_album, in.c_str() + 3); tag = true; }
            else if (in.compare(0, 7, L"offset:") == 0) { offset = _wtoi(in.c_str() + 7); tag = true; }
            else if (in.compare(0, 3, L"by:") == 0 || in.compare(0, 3, L"au:") == 0 || in.compare(0, 3, L"re:") == 0) {
                g_otherTags.push_back(L"[" + in + L"]"); tag = true;
            }
            else break;
            line.erase(0, c + 1);
        }
        if (times.empty()) { if (!tag && !line.empty()) g_lines.push_back({-1, line}); }
        else for (long long t : times) g_lines.push_back({t, line});
    }
    for (auto& l : g_lines) if (l.ms >= 0) l.ms = std::max(0LL, l.ms - offset);
    bool allTimed = std::all_of(g_lines.begin(), g_lines.end(), [](const Line& l) { return l.ms >= 0; });
    if (allTimed) std::stable_sort(g_lines.begin(), g_lines.end(), [](const Line& a, const Line& b) { return a.ms < b.ms; });
    Rebuild(0);
}

static bool ReadAll(const std::wstring& path, std::wstring& out) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    std::string s; char b[4096]; size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
    fclose(f);
    out = Decode(s);
    return true;
}

// keepUnstamped is used by the auto-save so no line is ever lost
static bool WriteLrc(const std::wstring& path, bool keepUnstamped) {
    std::wstring o;
    auto tag = [&](const wchar_t* k, HWND h) { std::wstring v = GetText(h); if (!v.empty()) o += L"[" + std::wstring(k) + L":" + v + L"]\r\n"; };
    tag(L"ti", g_title); tag(L"ar", g_artist); tag(L"al", g_album);
    for (auto& t : g_otherTags) o += t + L"\r\n";
    for (auto& l : g_lines) {
        if (l.ms >= 0) o += L"[" + Stamp(l.ms) + L"]" + l.text + L"\r\n";
        else if (keepUnstamped) o += l.text + L"\r\n";
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, o.c_str(), (int)o.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n, '\0');
    if (n) WideCharToMultiByte(CP_UTF8, 0, o.c_str(), (int)o.size(), &u[0], n, nullptr, nullptr);
    std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    bool ok = fwrite(u.data(), 1, u.size(), f) == u.size();
    ok = fclose(f) == 0 && ok;
    return ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

static bool PickFile(bool save, const wchar_t* filter, std::wstring& path) {
    wchar_t buf[32768] = L"";
    if (save) wcsncpy(buf, path.c_str(), 32767);
    OPENFILENAMEW o = {sizeof o};
    o.hwndOwner = g_main; o.lpstrFilter = filter; o.lpstrFile = buf; o.nMaxFile = 32768;
    o.lpstrDefExt = L"lrc";
    o.Flags = OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (!(save ? GetSaveFileNameW(&o) : GetOpenFileNameW(&o))) return false;
    path = buf;
    return true;
}

static bool SaveAs() {
    int missing = (int)std::count_if(g_lines.begin(), g_lines.end(), [](const Line& l) { return l.ms < 0; });
    if (missing) {
        std::wstring m = std::to_wstring(missing) + L" line(s) have no time and will be left out of the .lrc file. Save anyway?";
        if (MessageBoxW(g_main, m.c_str(), L"LRC Editor", MB_YESNO | MB_ICONQUESTION) != IDYES) return false;
    }
    std::wstring p = g_lrcPath;
    if (!PickFile(true, L"LRC files\0*.lrc\0All files\0*.*\0", p)) return false;
    if (!WriteLrc(p, false)) { MessageBoxW(g_main, L"The file could not be saved.", L"LRC Editor", MB_ICONERROR); return false; }
    g_lrcPath = p; g_dirty = false;
    Status(L"Saved: " + p);
    return true;
}

static bool ConfirmDiscard() {
    if (!g_dirty) return true;
    int r = MessageBoxW(g_main, L"Save your changes first?", L"LRC Editor", MB_YESNOCANCEL | MB_ICONQUESTION);
    return r == IDNO || (r == IDYES && SaveAs());
}

static void PasteLyrics() {
    if (!ConfirmDiscard() || !OpenClipboard(g_main)) return;
    std::wstring s;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* p = (const wchar_t*)GlobalLock(h)) { s = p; GlobalUnlock(h); }
    }
    CloseClipboard();
    if (s.empty()) { Status(L"Copy the lyrics first, then click Paste lyrics."); return; }
    g_lrcPath.clear();
    Parse(s); g_dirty = true;
    Status(std::to_wstring(g_lines.size()) + L" lines pasted.");
}

// ---------- editing ----------
static void Command(int id) {
    std::vector<int> sel = Selection();
    int first = sel.empty() ? -1 : sel[0];
    switch (id) {
    case ID_AUDIO: {
        std::wstring p;
        if (!PickFile(false, L"Audio files\0*.mp3;*.wav;*.m4a;*.aac;*.flac;*.wma\0All files\0*.*\0", p)) return;
        g_hasAudio = false;
        if (g_player) { g_player->Shutdown(); g_player->Release(); g_player = nullptr; }
        if (FAILED(MFPCreateMediaPlayer(p.c_str(), FALSE, MFP_OPTION_NONE, &g_callback, g_main, &g_player)))
            Status(L"Could not open this audio file.");
        else {
            g_player->SetRate(ComboBox_GetCurSel(g_speed) * 0.25f + 0.5f);
            Status(L"Loading audio...");
        }
        return;
    }
    case ID_OPEN: {
        std::wstring p, s;
        if (!ConfirmDiscard() || !PickFile(false, L"Lyrics\0*.lrc;*.txt\0All files\0*.*\0", p)) return;
        if (!ReadAll(p, s)) { Status(L"Could not read that file."); return; }
        Parse(s); g_lrcPath = p; g_dirty = false;
        Status(L"Opened: " + p);
        return;
    }
    case ID_PASTE: PasteLyrics(); return;
    case ID_SAVE: SaveAs(); return;
    case ID_PLAY: TogglePlay(); return;
    case ID_BACK: Seek(Position() - 5000); return;
    case ID_FWD: Seek(Position() + 5000); return;
    case ID_STAMP: {
        if (!g_hasAudio) { Status(L"Open an audio file first."); return; }
        int i = first;
        if (i < 0) for (int k = 0; k < (int)g_lines.size(); k++) if (g_lines[k].ms < 0) { i = k; break; }
        if (i < 0) return;
        g_lines[i].ms = Position(); RefreshRow(i);
        if (i + 1 < (int)g_lines.size()) Select(i + 1);
        break;
    }
    case ID_MINUS: case ID_PLUS:
        if (sel.empty()) return;
        for (int i : sel) if (g_lines[i].ms >= 0) { g_lines[i].ms = std::max(0LL, g_lines[i].ms + (id == ID_PLUS ? 100 : -100)); RefreshRow(i); }
        break;
    case ID_JUMP:
        if (first >= 0 && g_lines[first].ms >= 0 && g_hasAudio) { Seek(g_lines[first].ms); g_player->Play(); }
        return;
    case ID_CLEAR:
        if (sel.empty()) return;
        for (int i : sel) { g_lines[i].ms = -1; RefreshRow(i); }
        break;
    case ID_INSERT: {
        int at = sel.empty() ? (int)g_lines.size() : sel.back() + 1;
        g_lines.insert(g_lines.begin() + at, {-1, GetText(g_text)});
        Rebuild(at);
        break;
    }
    case ID_DELETE:
        if (sel.empty()) return;
        for (auto it = sel.rbegin(); it != sel.rend(); ++it) g_lines.erase(g_lines.begin() + *it);
        Rebuild(std::min(first, (int)g_lines.size() - 1));
        break;
    case ID_APPLY:
        if (first < 0) return;
        g_lines[first].text = GetText(g_text); RefreshRow(first);
        break;
    case ID_SHIFT: {
        long long d = _wtoi(GetText(g_shift).c_str());
        if (!d) { Status(L"Type a shift in milliseconds, for example 250 or -250."); return; }
        bool any = !sel.empty();
        for (int i = 0; i < (int)g_lines.size(); i++) {
            if (any && std::find(sel.begin(), sel.end(), i) == sel.end()) continue;
            if (g_lines[i].ms >= 0) { g_lines[i].ms = std::max(0LL, g_lines[i].ms + d); RefreshRow(i); }
        }
        break;
    }
    case ID_SELALL: ListView_SetItemState(g_list, -1, LVIS_SELECTED, LVIS_SELECTED); return;
    default: return;
    }
    g_dirty = true;
}

// ---------- window ----------
static HWND Make(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h),
                             g_main, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    return c;
}
static void Button(const wchar_t* t, int x, int y, int w, int id) { Make(L"BUTTON", t, WS_TABSTOP, x, y, w, 30, id); }
static HWND Edit(int x, int y, int w, int id) { return Make(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, x, y, w, 26, id, WS_EX_CLIENTEDGE); }

static void CreateControls() {
    Button(L"Open audio...", 12, 10, 130, ID_AUDIO);
    Button(L"Open lyrics...", 148, 10, 130, ID_OPEN);
    Button(L"Paste lyrics", 284, 10, 120, ID_PASTE);
    Button(L"Save LRC...", 628, 10, 120, ID_SAVE);
    Make(L"STATIC", L"Title", 0, 12, 52, 40, 20, 0);   g_title = Edit(52, 48, 210, ID_TITLE);
    Make(L"STATIC", L"Artist", 0, 272, 52, 40, 20, 0); g_artist = Edit(314, 48, 190, ID_ARTIST);
    Make(L"STATIC", L"Album", 0, 514, 52, 45, 20, 0);  g_album = Edit(560, 48, 188, ID_ALBUM);
    g_seek = Make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS, 8, 82, 600, 30, ID_SEEK);
    SendMessageW(g_seek, TBM_SETRANGEMAX, TRUE, 1000);
    g_time = Make(L"STATIC", L"00:00.00 / 00:00.00", SS_RIGHT, 608, 88, 140, 20, 0);
    Button(L"-5 s", 12, 116, 60, ID_BACK);
    Button(L"Play / Pause", 78, 116, 120, ID_PLAY);
    Button(L"+5 s", 204, 116, 60, ID_FWD);
    Button(L"Stamp (Enter)", 280, 116, 140, ID_STAMP);
    Make(L"STATIC", L"Speed", 0, 604, 122, 45, 20, 0);
    g_speed = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 653, 118, 95, 200, ID_SPEED);
    for (const wchar_t* s : {L"50%", L"75%", L"100%", L"125%", L"150%", L"175%", L"200%"}) ComboBox_AddString(g_speed, s);
    ComboBox_SetCurSel(g_speed, 2);
    g_list = Make(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | WS_TABSTOP, 12, 154, 736, 320, ID_LIST, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW c = {}; c.mask = LVCF_TEXT | LVCF_WIDTH;
    c.pszText = const_cast<wchar_t*>(L"Time");  c.cx = S(100); ListView_InsertColumn(g_list, 0, &c);
    c.pszText = const_cast<wchar_t*>(L"Lyric"); c.cx = S(610); ListView_InsertColumn(g_list, 1, &c);
    g_text = Edit(12, 482, 620, ID_TEXT);
    Button(L"Update line", 638, 480, 110, ID_APPLY);
    Button(L"-0.1 s", 12, 516, 70, ID_MINUS);
    Button(L"+0.1 s", 86, 516, 70, ID_PLUS);
    Button(L"Play line", 160, 516, 90, ID_JUMP);
    Button(L"Clear time", 254, 516, 90, ID_CLEAR);
    Button(L"Insert line", 348, 516, 90, ID_INSERT);
    Button(L"Delete line", 442, 516, 90, ID_DELETE);
    g_shift = Edit(560, 518, 70, ID_SHIFTVAL);
    Button(L"Shift (ms)", 638, 516, 110, ID_SHIFT);
    g_status = Make(L"STATIC", L"Open an audio file and paste or open your lyrics.", SS_NOPREFIX | SS_PATHELLIPSIS, 12, 556, 736, 20, 0);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COMMAND: {
        int id = LOWORD(w), code = HIWORD(w);
        if (id == ID_SPEED) { if (code == CBN_SELCHANGE && g_player) g_player->SetRate(ComboBox_GetCurSel(g_speed) * 0.25f + 0.5f); }
        else if (id == ID_TITLE || id == ID_ARTIST || id == ID_ALBUM) { if (code == EN_CHANGE && GetFocus() == (HWND)l) g_dirty = true; }
        else if (id != ID_TEXT && id != ID_SHIFTVAL && code == BN_CLICKED) { Command(id); if (id != ID_SELALL) SetFocus(g_list); }
        return 0;
    }
    case WM_NOTIFY: {
        NMHDR* n = (NMHDR*)l;
        if (n->idFrom == ID_LIST && n->code == LVN_ITEMCHANGED) {
            NMLISTVIEW* v = (NMLISTVIEW*)l;
            if ((v->uNewState & LVIS_FOCUSED) && v->iItem >= 0 && v->iItem < (int)g_lines.size())
                SetWindowTextW(g_text, g_lines[v->iItem].text.c_str());
        } else if (n->idFrom == ID_LIST && n->code == NM_DBLCLK) { SetFocus(g_text); Edit_SetSel(g_text, 0, -1); }
        return 0;
    }
    case WM_HSCROLL:
        if ((HWND)l == g_seek) {
            g_dragging = LOWORD(w) == TB_THUMBTRACK;
            if (!g_dragging && LOWORD(w) != TB_ENDTRACK)
                Seek(SendMessageW(g_seek, TBM_GETPOS, 0, 0) * Duration() / 1000);
        }
        return 0;
    case WM_TIMER:
        if (w == 1) {
            long long p = Position(), d = Duration();
            std::wstring t = Stamp(p) + L" / " + Stamp(d);
            if (t != GetText(g_time)) SetWindowTextW(g_time, t.c_str());
            if (!g_dragging) SendMessageW(g_seek, TBM_SETPOS, TRUE, d ? (LPARAM)(p * 1000 / d) : 0);
        } else if (g_dirty) WriteLrc(g_autoPath, true);
        return 0;
    case WM_CTLCOLORSTATIC:
        SetBkMode((HDC)w, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    case WM_CLOSE:
        if (ConfirmDiscard()) { DeleteFileW(g_autoPath.c_str()); DestroyWindow(h); }
        return 0;
    case WM_QUERYENDSESSION:
        if (g_dirty) WriteLrc(g_autoPath, true);
        return TRUE;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static bool Shortcut(const MSG& msg) {
    if (msg.message != WM_KEYDOWN || (msg.hwnd != g_main && !IsChild(g_main, msg.hwnd))) return false;
    HWND f = GetFocus();
    bool typing = f == g_text || f == g_title || f == g_artist || f == g_album || f == g_shift;
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    if (ctrl && msg.wParam == 'S') { Command(ID_SAVE); return true; }
    if (typing) {
        if (msg.wParam == VK_RETURN && f == g_text) { Command(ID_APPLY); SetFocus(g_list); return true; }
        if (ctrl && msg.wParam == 'A') { Edit_SetSel(f, 0, -1); return true; }
        return false;
    }
    if (f == g_speed) return false;
    if (ctrl && msg.wParam == 'A') { Command(ID_SELALL); return true; }
    if (ctrl && msg.wParam == 'V') { Command(ID_PASTE); return true; }
    switch (msg.wParam) {
    case VK_SPACE:  if (!(msg.lParam & (1 << 30))) TogglePlay(); return true;
    case VK_RETURN: if (!(msg.lParam & (1 << 30))) Command(ID_STAMP); return true;
    case VK_LEFT:   Command(ID_BACK); return true;
    case VK_RIGHT:  Command(ID_FWD); return true;
    case VK_DELETE: Command(ID_DELETE); return true;
    case VK_ESCAPE: Select(-1); return true;
    }
    return false;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    typedef BOOL(WINAPI * DpiFn)(HANDLE);
    FARPROC proc = GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext");
    if (proc) reinterpret_cast<DpiFn>(reinterpret_cast<void*>(proc))((HANDLE)-2);   // system DPI aware
    else SetProcessDPIAware();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    HDC dc = GetDC(nullptr); g_dpi = GetDeviceCaps(dc, LOGPIXELSY); ReleaseDC(nullptr, dc);
    g_font = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

    wchar_t env[MAX_PATH] = L".";
    GetEnvironmentVariableW(L"LOCALAPPDATA", env, MAX_PATH);
    std::wstring dir = std::wstring(env) + L"\\LRCEditor";
    CreateDirectoryW(dir.c_str(), nullptr);
    g_autoPath = dir + L"\\autosave.lrc";

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = L"LRCEditorWindow";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW); wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassW(&wc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT r = {0, 0, S(760), S(584)};
    AdjustWindowRect(&r, style, FALSE);
    g_main = CreateWindowW(wc.lpszClassName, L"LRC Editor", style, CW_USEDEFAULT, CW_USEDEFAULT,
                           r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    CreateControls();
    ShowWindow(g_main, show);

    std::wstring saved;
    if (ReadAll(g_autoPath, saved) && !saved.empty() &&
        MessageBoxW(g_main, L"Restore your last unsaved session?", L"LRC Editor", MB_YESNO | MB_ICONQUESTION) == IDYES) {
        Parse(saved); g_dirty = true;
    }
    SetTimer(g_main, 1, 50, nullptr);
    SetTimer(g_main, 2, 5000, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (Shortcut(msg)) continue;
        if (IsDialogMessageW(g_main, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_player) { g_player->Shutdown(); g_player->Release(); }
    CoUninitialize();
    return 0;
}
