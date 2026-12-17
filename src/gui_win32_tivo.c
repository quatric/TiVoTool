/* TiVo window for the Windows app: find a TiVo, remote keys, Now Playing + download, HMO share. */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_IE 0x0600
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tt.h"
#include "remote_layout.h"
#include "remote_icons.h"

enum {
    C_IP = 500,
    C_MAK,
    C_FIND,
    C_NP,
    C_DL,
    C_HMO,
    C_LIST,
    C_MSG,
    C_TABS,
    C_TSLBL,
    C_TSN,
    C_TSFIND,
    C_TSCHK,
    C_TSRES,
    C_TSNOTE,
    C_KEY0 = 600
};
#define WM_STAT (WM_APP + 12)
static HWND g_tsn, g_tsres;
static COLORREF g_tscol = RGB(120, 120, 120);
#define WM_SAY  (WM_APP + 10)
#define WM_LIST (WM_APP + 11)
static HBITMAP g_ic[REMOTE_N]; /* premultiplied 32-bit icon bitmaps, 0 for text-only buttons */
#define ICON_PX(i) (REMOTE[i].h >= 40 ? 28 : 20)
static HWND g_w, g_ip, g_mak, g_list, g_msg, g_hmo;
static tt_np_item *g_items;
static int g_n;
static volatile int g_hmostop, g_hmoon;
static char g_dir[MAX_PATH];

static void say(const char *s)
{
    char *c = _strdup(s);
    PostMessageA(g_w, WM_SAY, 0, (LPARAM)c);
}
typedef struct {
    char ip[64], mak[64], k[32], url[512], out[MAX_PATH];
} job;
static DWORD WINAPI t_find(LPVOID p)
{
    (void)p;
    tt_tivo t[16];
    int n = tt_tivo_discover(t, 16, 4000);
    if (n <= 0) {
        say("No TiVo answered; type its address from its network settings.");
        return 0;
    }
    char b[260];
    snprintf(b, sizeof b, "FOUND %s|Found %s (%s) at %s|%s", t[0].ip, t[0].name, t[0].platform, t[0].ip, t[0].tsn);
    say(b);
    return 0;
}
static DWORD WINAPI t_key(LPVOID p)
{
    job *j = p;
    char e[300] = "", b[320];
    const char *keys[1] = {j->k};
    int rc = tt_tivo_remote_legacy(j->ip, keys, 1, 50, e, sizeof e);
    snprintf(b, sizeof b, rc ? "%s" : "Sent %s", rc ? e : j->k);
    say(b);
    free(j);
    return 0;
}
static DWORD WINAPI t_np(LPVOID p)
{
    job *j = p;
    char e[300];
    tt_np_item *it;
    int n;
    if (tt_tivo_nowplaying(j->ip, j->mak, &it, &n, e, sizeof e))
        say(e);
    else
        PostMessageA(g_w, WM_LIST, (WPARAM)n, (LPARAM)it);
    free(j);
    return 0;
}
static DWORD WINAPI t_dl(LPVOID p)
{
    job *j = p;
    char e[300], b[600];
    int rc = tt_tivo_download(j->ip, j->mak, j->url, j->out, 0, e, sizeof e);
    snprintf(b, sizeof b, rc ? "%s" : "Saved %s (decrypt with: tivotool decrypt file.TiVo out.mpg --mak KEY)",
             rc ? e : j->out);
    say(b);
    free(j);
    return 0;
}
static DWORD WINAPI t_hmo(LPVOID p)
{
    (void)p;
    char e[300] = "";
    if (tt_hmo_serve(g_dir, 7288, "TiVoTool", &g_hmostop, e, sizeof e)) {
        say(e);
        g_hmoon = 0;
    }
    return 0;
}
static DWORD WINAPI t_status(LPVOID p)
{
    char *tsn = p, out[300] = "", e[300] = "";
    int rc = tt_tivo_status(tsn, out, sizeof out, e, sizeof e);
    int good = !rc && (strstr(out, "Lifetime") || strstr(out, "Good Standing"));
    char *m = _strdup(rc ? e : out);
    PostMessageA(g_w, WM_STAT, rc ? 2 : good ? 1 : 0, (LPARAM)m);
    free(tsn);
    return 0;
}
static job *mkjob(void)
{
    job *j = calloc(1, sizeof *j);
    GetWindowTextA(g_ip, j->ip, sizeof j->ip);
    GetWindowTextA(g_mak, j->mak, sizeof j->mak);
    if (!j->mak[0] && getenv("TIVO_MAK")) snprintf(j->mak, sizeof j->mak, "%s", getenv("TIVO_MAK"));
    return j;
}
static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == C_FIND) {
            SetWindowTextA(g_msg, "Looking for TiVos...");
            CloseHandle(CreateThread(NULL, 0, t_find, NULL, 0, NULL));
        } else if (id == C_TSFIND) {
            SetWindowTextA(g_msg, "Looking for TiVos...");
            CloseHandle(CreateThread(NULL, 0, t_find, NULL, 0, NULL));
        } else if (id == C_TSCHK) {
            char raw[64], *t = malloc(64);
            int k = 0;
            GetWindowTextA(g_tsn, raw, sizeof raw);
            for (int i = 0; raw[i] && k < 62; i++)
                if (raw[i] != ' ' && raw[i] != '-') t[k++] = raw[i];
            t[k] = 0;
            g_tscol = RGB(120, 120, 120);
            SetWindowTextA(g_tsres, "Checking...");
            CloseHandle(CreateThread(NULL, 0, t_status, t, 0, NULL));
        } else if (id >= C_KEY0 && id < C_KEY0 + REMOTE_N) {
            job *j = mkjob();
            if (!j->ip[0]) {
                SetWindowTextA(g_msg, "Enter the TiVo's address first.");
                free(j);
                break;
            }
            snprintf(j->k, sizeof j->k, "%s", REMOTE[id - C_KEY0].key);
            CloseHandle(CreateThread(NULL, 0, t_key, j, 0, NULL));
        } else if (id == C_NP) {
            job *j = mkjob();
            if (!j->ip[0] || !j->mak[0]) {
                SetWindowTextA(g_msg, "The address and Media Access Key are needed.");
                free(j);
                break;
            }
            SetWindowTextA(g_msg, "Fetching Now Playing...");
            CloseHandle(CreateThread(NULL, 0, t_np, j, 0, NULL));
        } else if (id == C_DL) {
            int r = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
            if (r < 0 || r >= g_n) {
                SetWindowTextA(g_msg, "Select a recording first.");
                break;
            }
            job *j = mkjob();
            snprintf(j->url, sizeof j->url, "%s", g_items[r].url);
            snprintf(j->out, sizeof j->out, "%s.TiVo", g_items[r].title);
            OPENFILENAMEA o = {sizeof o};
            o.hwndOwner = w;
            o.lpstrFile = j->out;
            o.nMaxFile = sizeof j->out;
            o.Flags = OFN_OVERWRITEPROMPT;
            o.lpstrFilter = "TiVo files\0*.TiVo\0All\0*.*\0";
            if (!GetSaveFileNameA(&o)) {
                free(j);
                break;
            }
            SetWindowTextA(g_msg, "Downloading (this can take a while)...");
            CloseHandle(CreateThread(NULL, 0, t_dl, j, 0, NULL));
        } else if (id == C_HMO) {
            if (g_hmoon) {
                g_hmostop = 1;
                g_hmoon = 0;
                SetWindowTextA(g_hmo, "Share Folder to TiVo (HMO)...");
                SetWindowTextA(g_msg, "HMO sharing stopped.");
                break;
            }
            BROWSEINFOA bi = {0};
            bi.hwndOwner = w;
            LPITEMIDLIST pi = SHBrowseForFolderA(&bi);
            if (!pi) break;
            SHGetPathFromIDListA(pi, g_dir);
            CoTaskMemFree(pi);
            g_hmostop = 0;
            g_hmoon = 1;
            SetWindowTextA(g_hmo, "Stop Sharing");
            SetWindowTextA(g_msg, "Sharing on port 7288; see Now Playing > Music, Photos & More on the TiVo.");
            CloseHandle(CreateThread(NULL, 0, t_hmo, NULL, 0, NULL));
        }
        return 0;
    }
    case WM_SAY: {
        char *s = (char *)lp;
        if (!strncmp(s, "FOUND ", 6)) {
            char *bar = strchr(s, '|');
            *bar = 0;
            SetWindowTextA(g_ip, s + 6);
            char *b2 = strrchr(bar + 1, '|');
            if (b2) {
                *b2 = 0;
                if (b2[1]) SetWindowTextA(g_tsn, b2 + 1);
            }
            SetWindowTextA(g_msg, bar + 1);
        } else
            SetWindowTextA(g_msg, s);
        free(s);
        return 0;
    }
    case WM_LIST: {
        free(g_items);
        g_items = (tt_np_item *)lp;
        g_n = (int)wp;
        ListView_DeleteAllItems(g_list);
        for (int i = 0; i < g_n; i++) {
            char t[400], sz[32], mn[16];
            LVITEMA li = {0};
            li.mask = LVIF_TEXT;
            li.iItem = i;
            li.pszText = g_items[i].date;
            ListView_InsertItem(g_list, &li);
            snprintf(t, sizeof t, "%s%s%s", g_items[i].title, g_items[i].episode[0] ? " - " : "", g_items[i].episode);
            ListView_SetItemText(g_list, i, 1, t);
            tt_fmt_size(g_items[i].size, sz, sizeof sz);
            ListView_SetItemText(g_list, i, 2, sz);
            snprintf(mn, sizeof mn, "%u", g_items[i].secs / 60);
            ListView_SetItemText(g_list, i, 3, mn);
        }
        snprintf(g_dir, sizeof g_dir, "%d recordings. Select one and press Download.", g_n);
        SetWindowTextA(g_msg, g_dir);
        return 0;
    }
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)lp;
        int i = (int)d->CtlID - C_KEY0;
        if (i < 0 || i >= REMOTE_N) break;
        unsigned f = REMOTE_FILL[REMOTE[i].style], t = REMOTE_TEXT[REMOTE[i].style];
        if (d->itemState & ODS_SELECTED) f = (f >> 1) & 0x7f7f7f;
        HBRUSH br = CreateSolidBrush(RGB((f >> 16) & 255, (f >> 8) & 255, f & 255));
        HBRUSH bb = CreateSolidBrush(RGB((REMOTE_BODY >> 16) & 255, (REMOTE_BODY >> 8) & 255, REMOTE_BODY & 255));
        FillRect(d->hDC, &d->rcItem, bb);
        HGDIOBJ ob = SelectObject(d->hDC, br), op = SelectObject(d->hDC, GetStockObject(NULL_PEN));
        int rad = (REMOTE[i].style == 6 || REMOTE[i].style == 7) ? REMOTE[i].h : 14;
        RoundRect(d->hDC, d->rcItem.left, d->rcItem.top, d->rcItem.right, d->rcItem.bottom, rad, rad);
        SelectObject(d->hDC, ob);
        SelectObject(d->hDC, op);
        DeleteObject(br);
        DeleteObject(bb);
        SetBkMode(d->hDC, TRANSPARENT);
        SetTextColor(d->hDC, RGB((t >> 16) & 255, (t >> 8) & 255, t & 255));
        if (g_ic[i]) {
            int px = ICON_PX(i);
            HDC mem = CreateCompatibleDC(d->hDC);
            HGDIOBJ old = SelectObject(mem, g_ic[i]);
            BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            AlphaBlend(d->hDC, d->rcItem.left + (d->rcItem.right - d->rcItem.left - px) / 2,
                       d->rcItem.top + (d->rcItem.bottom - d->rcItem.top - px) / 2, px, px, mem, 0, 0, px, px, bf);
            SelectObject(mem, old);
            DeleteDC(mem);
        } else {
            WCHAR wl[64];
            MultiByteToWideChar(CP_UTF8, 0, REMOTE[i].label, -1, wl, 64);
            DrawTextW(d->hDC, wl, -1, &d->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        return TRUE;
    }
    case WM_STAT: {
        char *m = (char *)lp;
        g_tscol = wp == 2 ? RGB(192, 57, 43) : wp == 1 ? RGB(46, 158, 85) : RGB(217, 138, 0);
        SetWindowTextA(g_tsres, m);
        free(m);
        return 0;
    }
    case WM_NOTIFY: {
        NMHDR *nh = (NMHDR *)lp;
        if (nh->idFrom == C_TABS && nh->code == TCN_SELCHANGE) {
            int sel = TabCtrl_GetCurSel(nh->hwndFrom);
            for (HWND c = GetWindow(w, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
                int id = GetDlgCtrlID(c);
                if (id == C_TABS) continue;
                int st = id >= C_TSLBL && id <= C_TSNOTE;
                ShowWindow(c, (sel == 1) == st ? SW_SHOW : SW_HIDE);
            }
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC:
        if ((HWND)lp == g_tsres) {
            SetTextColor((HDC)wp, g_tscol);
            SetBkMode((HDC)wp, TRANSPARENT);
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        if ((HWND)lp == GetDlgItem(w, 499)) {
            static HBRUSH bb;
            if (!bb) bb = CreateSolidBrush(RGB((REMOTE_BODY >> 16) & 255, (REMOTE_BODY >> 8) & 255, REMOTE_BODY & 255));
            return (LRESULT)bb;
        }
        break;
    case WM_CLOSE:
        ShowWindow(w, SW_HIDE);
        return 0;
    }
    return DefWindowProcA(w, m, wp, lp);
}
void tt_win_tivo_show(HWND parent)
{
    if (g_w) {
        ShowWindow(g_w, SW_SHOW);
        SetForegroundWindow(g_w);
        return;
    }
    WNDCLASSA wc = {0};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandle(NULL);
    wc.lpszClassName = "TiVoToolTivo";
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassA(&wc);
    g_w = CreateWindowA("TiVoToolTivo", "TiVo", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, CW_USEDEFAULT, CW_USEDEFAULT,
                        1030, 700, parent, NULL, wc.hInstance, NULL);
    HINSTANCE hi = wc.hInstance;
    HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
#define OY 32 /* the tab strip */
#define MK(cls, txt, st, x, y, w_, h, id)                                                                              \
    CreateWindowA(cls, txt, WS_CHILD | WS_VISIBLE | (st), x, (y) + OY, w_, h, g_w, (HMENU)(UINT_PTR)(id), hi, NULL)
    /* the remote on the left: a dark body with owner-drawn buttons from remote_layout.h */
    HWND body = MK("STATIC", "", 0, 12, 12, REMOTE_W, REMOTE_H, 499);
    (void)body;
    for (int i = 0; i < REMOTE_N; i++) { /* build each icon as a premultiplied top-down DIB for AlphaBlend */
        int px = ICON_PX(i);
        uint8_t *rgba = remote_icon(REMOTE[i].key, px, REMOTE_TEXT[REMOTE[i].style]);
        if (!rgba) continue;
        BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), px, -px, 1, 32, BI_RGB, 0, 0, 0, 0, 0}};
        void *bits = NULL;
        g_ic[i] = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (g_ic[i] && bits)
            for (int q = 0; q < px * px; q++) {
                uint8_t *o = rgba + q * 4, *dd = (uint8_t *)bits + q * 4;
                dd[0] = (uint8_t)(o[2] * o[3] / 255);
                dd[1] = (uint8_t)(o[1] * o[3] / 255);
                dd[2] = (uint8_t)(o[0] * o[3] / 255);
                dd[3] = o[3];
            }
        free(rgba);
    }
    for (int i = 0; i < REMOTE_N; i++)
        MK("BUTTON", "", BS_OWNERDRAW, 12 + REMOTE[i].x, 12 + REMOTE[i].y, REMOTE[i].w, REMOTE[i].h, C_KEY0 + i);
    g_ip = MK("EDIT", "", WS_BORDER | ES_AUTOHSCROLL, 270, 12, 190, 24, C_IP);
    g_mak = MK("EDIT", "", WS_BORDER | ES_AUTOHSCROLL, 468, 12, 140, 24, C_MAK);
    MK("BUTTON", "Find TiVos", BS_PUSHBUTTON, 618, 10, 100, 28, C_FIND);
    MK("BUTTON", "Now Playing", BS_PUSHBUTTON, 724, 10, 110, 28, C_NP);
    MK("BUTTON", "Download", BS_PUSHBUTTON, 840, 10, 90, 28, C_DL);
    g_list =
        MK(WC_LISTVIEWA, "", WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 270, 48, 740, 470, C_LIST);
    ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT);
    static const struct {
        const char *t;
        int w;
    } cols[] = {{"Recorded", 130}, {"Title", 400}, {"Size", 90}, {"Min", 50}};
    for (int i = 0; i < 4; i++) {
        LVCOLUMNA c = {0};
        c.mask = LVCF_TEXT | LVCF_WIDTH;
        c.pszText = (char *)cols[i].t;
        c.cx = cols[i].w;
        ListView_InsertColumn(g_list, i, &c);
    }
    g_hmo = MK("BUTTON", "Share Folder to TiVo (HMO)...", BS_PUSHBUTTON, 270, 530, 220, 28, C_HMO);
    g_msg = MK("STATIC",
               "Enter the TiVo's address (or Find TiVos). The Media Access Key is in Settings > Account & System Info.",
               0, 270, 570, 740, 20, C_MSG);
    /* tab strip and the Account Status tab (hidden until selected) */
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_TAB_CLASSES};
    InitCommonControlsEx(&icc);
    HWND tabs = CreateWindowA(WC_TABCONTROLA, "", WS_CHILD | WS_VISIBLE | TCS_FOCUSNEVER, 12, 4, 360, 26, g_w,
                              (HMENU)(UINT_PTR)C_TABS, hi, NULL);
    TCITEMA ti = {0};
    ti.mask = TCIF_TEXT;
    ti.pszText = (char *)"Remote and Recordings";
    TabCtrl_InsertItem(tabs, 0, &ti);
    ti.pszText = (char *)"Account Status";
    TabCtrl_InsertItem(tabs, 1, &ti);
    MK("STATIC", "TiVo service number (TSN), from the sticker at the back of the TiVo:", 0, 40, 36, 700, 20, C_TSLBL);
    g_tsn = MK("EDIT", "", WS_BORDER | ES_AUTOHSCROLL, 40, 64, 300, 26, C_TSN);
    MK("BUTTON", "Find TiVos", BS_PUSHBUTTON, 350, 62, 100, 30, C_TSFIND);
    MK("BUTTON", "Check Status", BS_PUSHBUTTON, 456, 62, 120, 30, C_TSCHK);
    g_tsres = MK("STATIC", "", 0, 40, 120, 900, 40, C_TSRES);
    MK("STATIC",
       "Only the TSN is sent, to account.tivodatabase.com. Find TiVos fills it in for a TiVo on your network. A TiVo with lifetime service is the one you want; \"Never Set Up\" or an inactive state means the TiVo has no subscription.",
       0, 40, 190, 900, 60, C_TSNOTE);
    for (int id = C_TSLBL; id <= C_TSNOTE; id++)
        ShowWindow(GetDlgItem(g_w, id), SW_HIDE);
    for (HWND c = GetWindow(g_w, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
        SendMessage(c, WM_SETFONT, (WPARAM)f, TRUE);
    {
        LOGFONTA lf;
        GetObjectA(f, sizeof lf, &lf);
        lf.lfHeight = -20;
        lf.lfWeight = FW_BOLD;
        SendMessage(g_tsres, WM_SETFONT, (WPARAM)CreateFontIndirectA(&lf), TRUE);
    }
    ShowWindow(g_w, SW_SHOW);
}
