/* Small Win32 launcher window for TimeBandit.exe */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "launcher.h"
#include <ctype.h>
#include "net.h"

enum {
    ID_IMG = 100, ID_BROWSE, ID_LOCAL, ID_HOST, ID_JOIN, ID_HOSTIP, ID_PORT,
    ID_VIEW, ID_DELAY, ID_ROLLBACK, ID_FULL, ID_PLAY, ID_QUIT, ID_MYIP, ID_PLAYERS, ID_SPLIT, ID_DIRECT, ID_ONLINE, ID_HOSTLBL, ID_PLHINT
};

static launch_opts_t *O;
static char g_dir[1100], g_ini[1200];
static HWND g_wnd; static HFONT g_font, g_bold;
static int g_result, g_done;
static double S = 1.0;   /* DPI scale */

static int sc(int v) { return (int)(v * S + 0.5); }

static HWND mk(const char *cls, const char *txt, DWORD style, int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExA(!strcmp(cls, "EDIT") ? WS_EX_CLIENTEDGE : 0, cls, txt, WS_CHILD | WS_VISIBLE | style,
                             sc(x), sc(y), sc(w), sc(h), g_wnd, (HMENU)(INT_PTR)id, GetModuleHandle(NULL), NULL);
    SendMessage(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    return c;
}
static HWND item(int id) { return GetDlgItem(g_wnd, id); }

static void ini_load(void) {
    char b[1100];
    GetPrivateProfileStringA("Launcher", "Image", "", b, sizeof b, g_ini);
    if (b[0] && !O->img[0]) {
        if (strchr(b, '\\') || strchr(b, '/')) snprintf(O->img, sizeof O->img, "%s", b);
        else snprintf(O->img, sizeof O->img, "%s\\%s", g_dir, b);
        if (GetFileAttributesA(O->img) == INVALID_FILE_ATTRIBUTES) O->img[0] = 0;
    }
    O->mode = GetPrivateProfileIntA("Launcher", "Mode", O->mode, g_ini);
    { char hb[256]; GetPrivateProfileStringA("Launcher", "Host", O->host, hb, sizeof hb, g_ini);
      snprintf(O->host, sizeof O->host, "%s", hb); }
    O->port = GetPrivateProfileIntA("Launcher", "Port", O->port, g_ini);
    O->own_view = GetPrivateProfileIntA("Launcher", "View", O->own_view, g_ini);
    if (O->own_view < 0 || O->own_view > 4) O->own_view = 0;
    O->delay = GetPrivateProfileIntA("Launcher", "Delay", O->delay, g_ini);
    O->rollback = GetPrivateProfileIntA("Launcher", "Rollback", O->rollback, g_ini);
    if (GetPrivateProfileIntA("Launcher", "SettingsVersion", 1, g_ini) < 2 && O->rollback == 12) O->rollback = 8;  /* old default */
    O->fullscreen = GetPrivateProfileIntA("Launcher", "Fullscreen", O->fullscreen, g_ini);
    O->players = GetPrivateProfileIntA("Launcher", "Players", 2, g_ini);
    O->split_layout = GetPrivateProfileIntA("Launcher", "SplitWide", 0, g_ini);   /* 2 = side by side */
    if (O->split_layout < 0 || O->split_layout > 2) O->split_layout = 0;
    O->online = GetPrivateProfileIntA("Launcher", "Online", 0, g_ini) ? 1 : 0;
    GetPrivateProfileStringA("Launcher", "Room", "", O->room, sizeof O->room, g_ini);
    { char t[512]; GetPrivateProfileStringA("Launcher", "RelayURL", O->relay, t, sizeof t, g_ini); snprintf(O->relay, sizeof O->relay, "%s", t); }
    if (O->players < 2 || O->players > 4) O->players = 2;
    if (O->mode < 0 || O->mode > 2) O->mode = 0;
}
static void ini_save(void) {
    char b[32]; const char *img = O->img;
    size_t dl = strlen(g_dir);
    if (!_strnicmp(img, g_dir, dl) && (img[dl] == '\\' || img[dl] == '/')) img += dl + 1;  /* keep it relative */
    WritePrivateProfileStringA("Launcher", "Image", img, g_ini);
    snprintf(b, sizeof b, "%d", O->mode);      WritePrivateProfileStringA("Launcher", "Mode", b, g_ini);
    WritePrivateProfileStringA("Launcher", "Host", O->host, g_ini);
    snprintf(b, sizeof b, "%d", O->port);      WritePrivateProfileStringA("Launcher", "Port", b, g_ini);
    snprintf(b, sizeof b, "%d", O->own_view);  WritePrivateProfileStringA("Launcher", "View", b, g_ini);
    snprintf(b, sizeof b, "%d", O->delay);     WritePrivateProfileStringA("Launcher", "Delay", b, g_ini);
    snprintf(b, sizeof b, "%d", O->rollback);  WritePrivateProfileStringA("Launcher", "Rollback", b, g_ini);
    snprintf(b, sizeof b, "%d", O->fullscreen);WritePrivateProfileStringA("Launcher", "Fullscreen", b, g_ini);
    snprintf(b, sizeof b, "%d", O->players);   WritePrivateProfileStringA("Launcher", "Players", b, g_ini);
    snprintf(b, sizeof b, "%d", O->split_layout);WritePrivateProfileStringA("Launcher", "SplitWide", b, g_ini);
    snprintf(b, sizeof b, "%d", O->online);    WritePrivateProfileStringA("Launcher", "Online", b, g_ini);
    WritePrivateProfileStringA("Launcher", "Room", O->room, g_ini);
    WritePrivateProfileStringA("Launcher", "SettingsVersion", "2", g_ini);
}

/* fill the image list with *.stx / *.st from the exe folder (plus the current choice) */
static void fill_images(void) {
    HWND cb = item(ID_IMG);
    SendMessageA(cb, CB_RESETCONTENT, 0, 0);
    int sel = -1;
    static const char *pats[] = { "*.stx", "*.st", NULL };
    for (int i = 0; pats[i]; i++) {
        char pat[1200]; snprintf(pat, sizeof pat, "%s\\%s", g_dir, pats[i]);
        WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            size_t L = strlen(fd.cFileName);
            int ok = (i == 0 && L > 4 && !_stricmp(fd.cFileName + L - 4, ".stx")) ||
                     (i == 1 && L > 3 && !_stricmp(fd.cFileName + L - 3, ".st"));
            if (!ok) continue;
            char full[1200]; snprintf(full, sizeof full, "%s\\%s", g_dir, fd.cFileName);
            int idx = (int)SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)full);
            if (O->img[0] && !_stricmp(full, O->img)) sel = idx;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (O->img[0] && sel < 0) sel = (int)SendMessageA(cb, CB_ADDSTRING, 0, (LPARAM)O->img);
    if (sel < 0 && SendMessageA(cb, CB_GETCOUNT, 0, 0) > 0) sel = 0;   /* .stx files come first */
    SendMessageA(cb, CB_SETCURSEL, sel, 0);
}

static char g_ipline[320];
static int g_online_shown = -1;
static void update_enabled(void) {
    int host = IsDlgButtonChecked(g_wnd, ID_HOST) == BST_CHECKED;
    int join = IsDlgButtonChecked(g_wnd, ID_JOIN) == BST_CHECKED;
    int online = IsDlgButtonChecked(g_wnd, ID_ONLINE) == BST_CHECKED;
    if (online != g_online_shown) {      /* the one box holds the IP or the room code */
        if (g_online_shown >= 0) {
            char b[256]; GetWindowTextA(item(ID_HOSTIP), b, sizeof b);
            snprintf(g_online_shown ? O->room : O->host, g_online_shown ? sizeof O->room : sizeof O->host, "%s", b);
        }
        SetWindowTextA(item(ID_HOSTIP), online ? O->room : O->host);
        g_online_shown = online;
    }
    SetWindowTextA(item(ID_HOSTLBL), online ? "Room code:" : "Host IP:");
    SetWindowTextA(item(ID_MYIP), online ? "The game shows your room code - give it to the others." : g_ipline);
    EnableWindow(item(ID_HOSTIP), join);
    EnableWindow(item(ID_DIRECT), host || join);
    EnableWindow(item(ID_ONLINE), host || join);
    EnableWindow(item(ID_PORT), (host || join) && !online);
    EnableWindow(item(ID_MYIP), host);
    EnableWindow(item(ID_PLAYERS), !join);
    EnableWindow(item(ID_PLHINT), !join);
    EnableWindow(item(ID_DELAY), host);
    EnableWindow(item(ID_ROLLBACK), host);
    SetWindowTextA(item(ID_PLAY), host ? "Host game" : join ? "Join game" : "Play");
}

static int get_int(int id, int def, int lo, int hi) {
    char b[32]; GetWindowTextA(item(id), b, sizeof b);
    char *e; long v = strtol(b, &e, 10);
    if (e == b) return def;
    return v < lo ? lo : v > hi ? hi : (int)v;
}

/* the layout list; side by side is only offered for 3 players */
static int g_split_n;                    /* entries in the list now */
static void keep_split(void) {
    int s = (int)SendMessageA(item(ID_SPLIT), CB_GETCURSEL, 0, 0);
    if (g_split_n == 2 && O->split_layout == 2 && s == 0) return;     /* hidden, not deselected */
    if (s >= 0) O->split_layout = s;
}
static void fill_split(void) {
    HWND sp = item(ID_SPLIT);
    if (g_split_n) keep_split();
    g_split_n = SendMessageA(item(ID_PLAYERS), CB_GETCURSEL, 0, 0) == 1 ? 3 : 2;
    SendMessageA(sp, CB_RESETCONTENT, 0, 0);
    SendMessageA(sp, CB_ADDSTRING, 0, (LPARAM)"Classic split (status beside each view)");
    SendMessageA(sp, CB_ADDSTRING, 0, (LPARAM)"Wide views, status underneath");
    if (g_split_n == 3) SendMessageA(sp, CB_ADDSTRING, 0, (LPARAM)"Side by side, status underneath");
    SendMessageA(sp, CB_SETCURSEL, O->split_layout < g_split_n ? O->split_layout : 0, 0);
}

static int collect(void) {
    HWND cb = item(ID_IMG);
    int sel = (int)SendMessageA(cb, CB_GETCURSEL, 0, 0);
    if (sel < 0) { MessageBoxA(g_wnd, "Pick your Time Bandit v2.0 disk image (.stx).\nUse Browse... if it isn't in the list.", "Time Bandit", MB_ICONINFORMATION); return 0; }
    SendMessageA(cb, CB_GETLBTEXT, sel, (LPARAM)O->img);
    O->mode = IsDlgButtonChecked(g_wnd, ID_HOST) == BST_CHECKED ? 1 : IsDlgButtonChecked(g_wnd, ID_JOIN) == BST_CHECKED ? 2 : 0;
    O->online = IsDlgButtonChecked(g_wnd, ID_ONLINE) == BST_CHECKED;
    { char b[256]; GetWindowTextA(item(ID_HOSTIP), b, sizeof b);
      char *p = b; while (*p == ' ') p++; size_t L = strlen(p); while (L && p[L - 1] == ' ') p[--L] = 0;
      if (O->online) { size_t o = 0; for (; *p && o < sizeof O->room - 1; p++) if (*p != ' ' && *p != '-') O->room[o++] = (char)toupper((unsigned char)*p); O->room[o] = 0; }
      else snprintf(O->host, sizeof O->host, "%s", p); }
    O->port = get_int(ID_PORT, 26850, 1, 65535);
    O->own_view = (int)SendMessageA(item(ID_VIEW), CB_GETCURSEL, 0, 0);
    if (O->own_view < 0) O->own_view = 0;
    O->delay = get_int(ID_DELAY, 2, 1, 30);
    O->rollback = get_int(ID_ROLLBACK, 12, 0, 30);
    O->fullscreen = IsDlgButtonChecked(g_wnd, ID_FULL) == BST_CHECKED;
    O->players = 2 + (int)SendMessageA(item(ID_PLAYERS), CB_GETCURSEL, 0, 0);
    if (O->players < 2 || O->players > 4) O->players = 2;
    keep_split();
    if (O->mode == 2 && O->online && !O->room[0]) { MessageBoxA(g_wnd, "Type the room code the host gave you.", "Time Bandit", MB_ICONINFORMATION); SetFocus(item(ID_HOSTIP)); return 0; }
    if (O->mode == 2 && !O->online && !O->host[0]) { MessageBoxA(g_wnd, "Type the host's IP address.", "Time Bandit", MB_ICONINFORMATION); SetFocus(item(ID_HOSTIP)); return 0; }
    /* "1.2.3.4:5000" typed into the IP box */
    char *c = strrchr(O->host, ':'); if (c && O->mode == 2 && !O->online) { O->port = atoi(c + 1); *c = 0; }
    return 1;
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == ID_LOCAL || id == ID_HOST || id == ID_JOIN || id == ID_DIRECT || id == ID_ONLINE) update_enabled();
        else if (id == ID_PLAYERS && HIWORD(wp) == CBN_SELCHANGE) fill_split();
        else if (id == ID_BROWSE) {
            char f[1100] = "";
            OPENFILENAMEA ofn; memset(&ofn, 0, sizeof ofn);
            ofn.lStructSize = sizeof ofn; ofn.hwndOwner = h;
            ofn.lpstrFilter = "Atari ST disk images (*.stx;*.st)\0*.stx;*.st\0All files\0*.*\0";
            ofn.lpstrFile = f; ofn.nMaxFile = sizeof f; ofn.lpstrInitialDir = g_dir;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
            if (GetOpenFileNameA(&ofn)) { snprintf(O->img, sizeof O->img, "%s", f); fill_images(); }
        } else if (id == ID_PLAY || id == IDOK) {
            if (collect()) { ini_save(); g_result = 1; DestroyWindow(h); }
        } else if (id == ID_QUIT || id == IDCANCEL) { g_result = 0; DestroyWindow(h); }
        return 0; }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp; SetBkMode(dc, TRANSPARENT);
        if ((HWND)lp == item(ID_MYIP)) SetTextColor(dc, RGB(0, 90, 160));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW); }
    case WM_CLOSE: g_result = 0; DestroyWindow(h); return 0;
    case WM_DESTROY: g_done = 1; return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

int run_launcher(const char *dir, launch_opts_t *opts) {
    O = opts;
    snprintf(g_dir, sizeof g_dir, "%s", dir);
    for (char *p = g_dir; *p; p++) if (*p == '/') *p = '\\';
    snprintf(g_ini, sizeof g_ini, "%s\\TimeBandit.ini", g_dir);
    ini_load();

    HDC sdc = GetDC(NULL); S = GetDeviceCaps(sdc, LOGPIXELSX) / 96.0; ReleaseDC(NULL, sdc);
    if (S < 1.0) S = 1.0;

    WNDCLASSA wc; memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandle(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW); wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.hIcon = LoadIconA(wc.hInstance, MAKEINTRESOURCEA(1));
    wc.lpszClassName = "TimeBanditLauncher";
    RegisterClassA(&wc);

    NONCLIENTMETRICSA ncm; ncm.cbSize = sizeof ncm;
    SystemParametersInfoA(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
    g_font = CreateFontIndirectA(&ncm.lfMessageFont);
    LOGFONTA bl = ncm.lfMessageFont; bl.lfWeight = FW_BOLD; bl.lfHeight = bl.lfHeight * 3 / 2;
    g_bold = CreateFontIndirectA(&bl);

    RECT r = { 0, 0, sc(460), sc(544) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&r, style, FALSE);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    extern uint32_t st_game_build(void);
    char wtitle[80]; snprintf(wtitle, sizeof wtitle, "Time Bandit  -  version %08X", (unsigned)st_game_build());
    g_wnd = CreateWindowExA(0, wc.lpszClassName, wtitle, style,
                            (GetSystemMetrics(SM_CXSCREEN) - ww) / 2, (GetSystemMetrics(SM_CYSCREEN) - wh) / 2,
                            ww, wh, NULL, NULL, wc.hInstance, NULL);

    HWND t = mk("STATIC", "Time Bandit", 0, 16, 12, 300, 28, 0); SendMessage(t, WM_SETFONT, (WPARAM)g_bold, TRUE);
    mk("STATIC", "Atari ST, 1985 - native Windows port", 0, 16, 40, 420, 18, 0);

    mk("STATIC", "Disk image:", 0, 16, 70, 420, 18, 0);
    mk("COMBOBOX", "", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 16, 90, 340, 200, ID_IMG);
    mk("BUTTON", "Browse...", BS_PUSHBUTTON | WS_TABSTOP, 364, 89, 80, 25, ID_BROWSE);

    mk("BUTTON", "Game", BS_GROUPBOX, 16, 124, 428, 212, 0);
    mk("STATIC", "Players:", 0, 30, 149, 60, 18, 0);
    mk("STATIC", "on this PC, or when hosting (joiners get the host's)", 0, 258, 149, 180, 34, ID_PLHINT);
    mk("BUTTON", "Play on this PC", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 30, 186, 250, 20, ID_LOCAL);
    HWND pc = mk("COMBOBOX", "", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 96, 146, 152, 200, ID_PLAYERS);
    SendMessageA(pc, CB_ADDSTRING, 0, (LPARAM)"1 or 2 players");
    SendMessageA(pc, CB_ADDSTRING, 0, (LPARAM)"3 players");
    SendMessageA(pc, CB_ADDSTRING, 0, (LPARAM)"4 players");
    mk("BUTTON", "Host a network game (you are Bandit 1)", BS_AUTORADIOBUTTON, 30, 210, 400, 20, ID_HOST);
    SendMessageA(pc, CB_SETCURSEL, O->players - 2, 0);
    char ips[256] = "", line[320];
    if (!net_init()) net_local_ips(ips, sizeof ips);
    snprintf(line, sizeof line, "Your IP: %s", ips[0] ? ips : "unknown");
    snprintf(g_ipline, sizeof g_ipline, "%s", line);
    mk("STATIC", line, SS_ENDELLIPSIS, 50, 232, 380, 18, ID_MYIP);
    mk("BUTTON", "Join a network game (the host's game decides your bandit)", BS_AUTORADIOBUTTON, 30, 254, 400, 20, ID_JOIN);
    mk("STATIC", "Host IP:", 0, 40, 282, 70, 18, ID_HOSTLBL);
    mk("EDIT", O->host, ES_AUTOHSCROLL | WS_TABSTOP | WS_GROUP, 112, 279, 170, 24, ID_HOSTIP);
    mk("STATIC", "Port:", 0, 300, 282, 40, 18, 0);
    char pb[16]; snprintf(pb, sizeof pb, "%d", O->port);
    mk("EDIT", pb, ES_NUMBER | WS_TABSTOP, 342, 279, 80, 24, ID_PORT);
    mk("STATIC", "Connection:", 0, 30, 315, 80, 18, 0);
    mk("BUTTON", "Direct IP", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 112, 314, 90, 20, ID_DIRECT);
    mk("BUTTON", "Online relay (no port forward needed)", BS_AUTORADIOBUTTON, 206, 314, 232, 20, ID_ONLINE);
    CheckDlgButton(g_wnd, O->online ? ID_ONLINE : ID_DIRECT, BST_CHECKED);

    mk("BUTTON", "View (F9 switches during the game)", BS_GROUPBOX, 16, 346, 428, 106, 0);
    HWND vc = mk("COMBOBOX", "", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP, 30, 366, 400, 200, ID_VIEW);
    static const char *views[] = {
        "Original (the game's own screen / split screen)",
        "Own view - single-player size, follows your bandit (network)",
        "Full screen - 20 x 12 tiles",
        "Large - 28 x 18 tiles",
        "Widescreen - 40 x 20 tiles", NULL };
    for (int i = 0; views[i]; i++) SendMessageA(vc, CB_ADDSTRING, 0, (LPARAM)views[i]);
    mk("STATIC", "3-4 players on this PC:", 0, 30, 399, 140, 18, 0);
    mk("COMBOBOX", "", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 172, 396, 258, 200, ID_SPLIT);
    fill_split();
    mk("STATIC", "Bigger views show more of the level. Each player picks their own.", 0, 30, 426, 410, 18, 0);

    mk("STATIC", "Input delay:", 0, 16, 466, 80, 18, 0);
    char db[16]; snprintf(db, sizeof db, "%d", O->delay);
    mk("EDIT", db, ES_NUMBER | WS_TABSTOP | WS_GROUP, 98, 463, 40, 24, ID_DELAY);
    mk("STATIC", "Rollback:", 0, 156, 466, 64, 18, 0);
    char rb[16]; snprintf(rb, sizeof rb, "%d", O->rollback);
    mk("EDIT", rb, ES_NUMBER | WS_TABSTOP, 222, 463, 40, 24, ID_ROLLBACK);
    mk("STATIC", "frames (host sets these)", 0, 270, 466, 180, 18, 0);

    mk("BUTTON", "Start in fullscreen", BS_AUTOCHECKBOX | WS_TABSTOP, 16, 502, 160, 20, ID_FULL);
    mk("BUTTON", "Play", BS_DEFPUSHBUTTON | WS_TABSTOP, 254, 498, 100, 30, ID_PLAY);
    mk("BUTTON", "Quit", BS_PUSHBUTTON | WS_TABSTOP, 362, 498, 82, 30, ID_QUIT);

    fill_images();
    CheckDlgButton(g_wnd, O->mode == 1 ? ID_HOST : O->mode == 2 ? ID_JOIN : ID_LOCAL, BST_CHECKED);
    SendMessageA(item(ID_VIEW), CB_SETCURSEL, O->own_view, 0);
    if (O->fullscreen) CheckDlgButton(g_wnd, ID_FULL, BST_CHECKED);
    update_enabled();

    ShowWindow(g_wnd, SW_SHOW); SetForegroundWindow(g_wnd);
    SetFocus(item(ID_PLAY));
    MSG m;
    g_done = 0; g_result = 0;
    while (!g_done && GetMessageA(&m, NULL, 0, 0) > 0) {
        if (!IsDialogMessageA(g_wnd, &m)) { TranslateMessage(&m); DispatchMessageA(&m); }
    }
    DeleteObject(g_font); DeleteObject(g_bold);
    return g_result;
}
#endif
