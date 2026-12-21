/* TiVoTool for Windows (Win32 + common controls). */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_IE 0x0600
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tt.h"
#include "updater.h"

enum {
    ID_OPEN = 100,
    ID_EXTRACT,
    ID_VIEW,
    ID_BACKUP,
    ID_RESTORE,
    ID_SHARE,
    ID_INFO,
    ID_CANCEL,
    ID_SOUND,
    ID_DISCORD,
    ID_ABOUT,
    ID_TREE,
    ID_TIVO,
    ID_EXTRACTALL,
    ID_REPLACE,
    ID_OPENDRIVE,
    ID_DRIVE0 = 300
};
#define WM_PROG (WM_APP + 1)
#define WM_DONE (WM_APP + 2)

void tt_win_tivo_show(HWND parent);
static HWND g_wnd, g_tree, g_status, g_bar, g_cancel;
static tt_image *g_img;
static volatile int g_cancelf, g_busy, g_serving, g_stop;
static char g_msg[512];
static HANDLE g_job;

static void to8(const wchar_t *w, char *o, int n)
{
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, o, n, NULL, NULL)) o[0] = 0;
}
static void to16(const char *s, wchar_t *w, int n)
{
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n)) w[0] = 0;
}
static void status(const char *s)
{
    wchar_t w[600];
    to16(s, w, 600);
    SetWindowTextW(g_status, w);
}

typedef struct {
    char path[1024];
    int dir;
    uint64_t size;
} node;

static void add_item(HTREEITEM parent, const char *name, const char *path, int dir, uint64_t size)
{
    node *n = calloc(1, sizeof *n);
    snprintf(n->path, sizeof n->path, "%s", path);
    n->dir = dir;
    n->size = size;
    wchar_t label[600], nm[300];
    to16(name, nm, 300);
    if (dir)
        _snwprintf(label, 600, L"%ls", nm);
    else {
        char sz[32];
        wchar_t wsz[40];
        tt_fmt_size(size, sz, sizeof sz);
        to16(sz, wsz, 40);
        _snwprintf(label, 600, L"%ls   (%ls)", nm, wsz);
    }
    TVINSERTSTRUCTW ins;
    memset(&ins, 0, sizeof ins);
    ins.hParent = parent;
    ins.hInsertAfter = TVI_LAST;
    ins.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
    ins.item.pszText = label;
    ins.item.lParam = (LPARAM)n;
    ins.item.cChildren = dir ? 1 : 0;
    TreeView_InsertItem(g_tree, &ins);
}

static void fill(HTREEITEM it, const char *path)
{
    tt_dirent *d;
    int n;
    if (!g_img || g_img->root->readdir(g_img->root, path, &d, &n)) return;
    for (int i = 0; i < n; i++) {
        char p[1200];
        snprintf(p, sizeof p, "%s%s%s", path, strcmp(path, "/") ? "/" : "", d[i].name);
        add_item(it, d[i].name, p, d[i].is_dir, d[i].size);
    }
    tt_dirents_free(d);
}

static void open_path(const wchar_t *wp)
{
    char p[1100], err[256] = "";
    to8(wp, p, sizeof p);
    tt_image *ni = tt_image_open(p, NULL, err, sizeof err);
    if (!ni) {
        tt_sfx(TT_SFX_ERROR);
        MessageBoxA(g_wnd, err, "Cannot open image", MB_ICONERROR);
        return;
    }
    if (g_img) tt_image_close(g_img);
    g_img = ni;
    TreeView_DeleteAllItems(g_tree);
    fill(TVI_ROOT, "/");
    status(g_img->info);
    tt_sfx(TT_SFX_OPEN);
    tt_discord_presence("Browsing a TiVo image", g_img->fmt);
}

static int pick_file(HWND w, wchar_t *out, int save, const wchar_t *filter)
{
    OPENFILENAMEW o;
    memset(&o, 0, sizeof o);
    out[0] = 0;
    o.lStructSize = sizeof o;
    o.hwndOwner = w;
    o.lpstrFile = out;
    o.nMaxFile = MAX_PATH;
    o.lpstrFilter = filter;
    o.Flags = OFN_EXPLORER | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    return save ? GetSaveFileNameW(&o) : GetOpenFileNameW(&o);
}
static int pick_folder(HWND w, wchar_t *out)
{
    BROWSEINFOW b;
    memset(&b, 0, sizeof b);
    b.hwndOwner = w;
    b.lpszTitle = L"Choose a folder";
    LPITEMIDLIST l = SHBrowseForFolderW(&b);
    if (!l) return 0;
    SHGetPathFromIDListW(l, out);
    CoTaskMemFree(l);
    return 1;
}

typedef struct {
    int kind;
    char src[1100], dst[1100], path[1100];
    int dir;
    uint64_t size;
    int fmt, force;
} job_t;
static job_t g_jobd;

static void prog(void *ud, uint64_t d, uint64_t t)
{
    (void)ud;
    PostMessage(g_wnd, WM_PROG, t ? (WPARAM)(d * 100 / t) : 0, 0);
}

static int copy_one(const char *path, const char *dest, uint64_t size)
{
    FILE *f = fopen(dest, "wb");
    if (!f) return -1;
    uint8_t *buf = malloc(1 << 20);
    uint64_t off = 0;
    int rc = 0;
    while (!g_cancelf) {
        int64_t r = g_img->root->read(g_img->root, path, off, buf, 1 << 20);
        if (r < 0) {
            rc = -1;
            break;
        }
        if (!r) break;
        fwrite(buf, 1, (size_t)r, f);
        off += (uint64_t)r;
        PostMessage(g_wnd, WM_PROG, size ? (WPARAM)(off * 100 / size) : 0, 0);
    }
    free(buf);
    fclose(f);
    return g_cancelf ? -2 : rc;
}
static int copy_tree(const char *path, const char *dest, int dir, uint64_t size)
{
    if (!dir) return copy_one(path, dest, size);
    CreateDirectoryA(dest, NULL);
    tt_dirent *d;
    int n, rc = 0;
    if (g_img->root->readdir(g_img->root, path, &d, &n)) return -1;
    for (int i = 0; i < n && !g_cancelf; i++) {
        char sp[1200], dp[1200];
        snprintf(sp, sizeof sp, "%s%s%s", path, strcmp(path, "/") ? "/" : "", d[i].name);
        snprintf(dp, sizeof dp, "%s\\%s", dest, d[i].name);
        if (copy_tree(sp, dp, d[i].is_dir, d[i].size)) rc = -1;
    }
    tt_dirents_free(d);
    return rc;
}

static DWORD WINAPI job_main(LPVOID p)
{
    job_t *j = p;
    int rc = 0;
    g_msg[0] = 0;
    if (j->kind == 1 || j->kind == 2) {
        tt_copy_opts o;
        memset(&o, 0, sizeof o);
        o.fmt = (tt_outfmt)j->fmt;
        o.swab_out = -1;
        o.force = j->force;
        o.level = 6;
        o.progress = prog;
        o.cancel = &g_cancelf;
        rc = j->kind == 1 ? tt_backup(j->src, j->dst, &o, g_msg, sizeof g_msg)
                          : tt_restore(j->src, j->dst, &o, g_msg, sizeof g_msg);
    } else if (j->kind == 3)
        rc = copy_tree(j->path, j->dst, j->dir, j->size);
    PostMessage(g_wnd, WM_DONE, (WPARAM)rc, (LPARAM)j->kind);
    return 0;
}
static void start_job(job_t *j, const char *what)
{
    if (g_busy) return;
    g_jobd = *j;
    g_busy = 1;
    g_cancelf = 0;
    status(what);
    SendMessage(g_bar, PBM_SETPOS, 0, 0);
    ShowWindow(g_bar, SW_SHOW);
    ShowWindow(g_cancel, SW_SHOW);
    g_job = CreateThread(NULL, 0, job_main, &g_jobd, 0, NULL);
}

static node *selected(void)
{
    HTREEITEM it = TreeView_GetSelection(g_tree);
    if (!it) return NULL;
    TVITEMW t;
    memset(&t, 0, sizeof t);
    t.mask = TVIF_PARAM;
    t.hItem = it;
    TreeView_GetItem(g_tree, &t);
    return (node *)t.lParam;
}

static DWORD WINAPI serve_main(LPVOID p)
{
    (void)p;
    char err[200] = "";
    tt_http_serve(g_img, 8080, "127.0.0.1", &g_stop, err, sizeof err);
    g_serving = 0;
    return 0;
}

static void choose_source(HWND w, char *out, size_t n)
{
    /* popup of detected physical drives, then a file option */
    HMENU m = CreatePopupMenu();
    char names[16][64];
    int found = 0;
    for (int i = 0; i < 16; i++) {
        char p[64];
        snprintf(p, sizeof p, "\\\\.\\PhysicalDrive%d", i);
        tt_src *s = tt_src_file(p, 0);
        if (!s) continue;
        char sz[32];
        tt_fmt_size(s->size > 0 ? (uint64_t)s->size : 0, sz, sizeof sz);
        snprintf(names[i], sizeof names[i], "Drive %d (%s)", i, sz);
        AppendMenuA(m, MF_STRING, ID_DRIVE0 + i, names[i]);
        tt_close(s);
        found++;
    }
    if (found) AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    AppendMenuA(m, MF_STRING, ID_DRIVE0 + 99, "Image file...");
    POINT pt;
    GetCursorPos(&pt);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, w, NULL);
    DestroyMenu(m);
    out[0] = 0;
    if (cmd >= ID_DRIVE0 && cmd < ID_DRIVE0 + 16)
        snprintf(out, n, "\\\\.\\PhysicalDrive%d", cmd - ID_DRIVE0);
    else if (cmd == ID_DRIVE0 + 99) {
        wchar_t f[MAX_PATH];
        if (pick_file(w, f, 0, L"All files\0*.*\0")) to8(f, out, (int)n);
    }
}

/* Raw drives need an administrator: offer to start again as one */
static void do_open_drive(HWND w)
{
    tt_drive d[4];
    if (!tt_list_drives(d, 4)) {
        if (MessageBoxW(w, L"Opening drives needs administrator rights. Restart TiVoTool as administrator?",
                        L"Open Drive", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return;
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        if ((INT_PTR)ShellExecuteW(w, L"runas", exe, NULL, NULL, SW_SHOWNORMAL) > 32) DestroyWindow(w);
        return;
    }
    char path[1100] = "";
    choose_source(w, path, sizeof path);
    if (!path[0]) return;
    wchar_t wp[1100];
    to16(path, wp, 1100);
    open_path(wp);
}

static void do_backup(HWND w)
{
    job_t j;
    memset(&j, 0, sizeof j);
    choose_source(w, j.src, sizeof j.src);
    if (!j.src[0]) return;
    wchar_t f[MAX_PATH];
    if (!pick_file(w, f, 1, L"Raw image (*.img)\0*.img\0Virtual disk (*.vhd)\0*.vhd\0mfstools backup (*.tbk)\0*.tbk\0"))
        return;
    to8(f, j.dst, sizeof j.dst);
    size_t l = strlen(j.dst);
    j.fmt = (l > 4 && !_stricmp(j.dst + l - 4, ".vhd"))   ? TT_OUT_VHD
            : (l > 4 && !_stricmp(j.dst + l - 4, ".tbk")) ? TT_OUT_TBK
                                                          : TT_OUT_RAW;
    j.kind = 1;
    start_job(&j, "Backing up...");
}
static void do_restore(HWND w)
{
    job_t j;
    memset(&j, 0, sizeof j);
    wchar_t f[MAX_PATH];
    if (!pick_file(w, f, 0, L"Images and backups\0*.img;*.vhd;*.tbk;*.bak;*.zip;*.gz\0All files\0*.*\0")) return;
    to8(f, j.src, sizeof j.src);
    MessageBoxA(w, "Next, choose the target. Pick a drive to overwrite it completely, or a file to write an image.",
                "Restore", MB_OK);
    choose_source(w, j.dst, sizeof j.dst);
    if (!j.dst[0]) return;
    j.force = strncmp(j.dst, "\\\\.\\", 4) == 0;
    if (j.force) {
        char m[300];
        snprintf(m, sizeof m, "All data on %s will be overwritten. Continue?", j.dst);
        if (MessageBoxA(w, m, "Erase and restore this drive?", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES)
            return;
    }
    j.kind = 2;
    start_job(&j, "Restoring...");
}

/* The edit warning. Uses a task dialog with a "Don't tell me this again" box when comctl32 v6 is loaded, else a plain
 * Yes/No box. */
static int confirm_edit(HWND w)
{
    char pv[16] = "";
    if (tt_pref_get("edit_warning", pv, sizeof pv) && !strcmp(pv, "off")) return 1;
    wchar_t msg[400];
    to16(TT_EDIT_WARNING, msg, 400);
    typedef HRESULT(WINAPI * tdi_t)(const TASKDIALOGCONFIG *, int *, int *, BOOL *);
    HMODULE cc = LoadLibraryA("comctl32.dll");
    tdi_t tdi = cc ? (tdi_t)GetProcAddress(cc, "TaskDialogIndirect") : NULL;
    if (tdi) {
        TASKDIALOGCONFIG c;
        memset(&c, 0, sizeof c);
        c.cbSize = sizeof c;
        c.hwndParent = w;
        c.dwCommonButtons = TDCBF_YES_BUTTON | TDCBF_NO_BUTTON;
        c.pszWindowTitle = L"Edit this image?";
        c.pszMainIcon = TD_WARNING_ICON;
        c.pszContent = msg;
        c.pszVerificationText = L"Don't tell me this again";
        int btn = 0;
        BOOL chk = FALSE;
        if (SUCCEEDED(tdi(&c, &btn, NULL, &chk))) {
            if (btn == IDYES && chk) tt_pref_set("edit_warning", "off");
            return btn == IDYES;
        }
    }
    return MessageBoxW(w, msg, L"Edit this image?", MB_YESNO | MB_ICONWARNING) == IDYES;
}

static void do_replace(HWND w)
{
    node *n = selected();
    if (!g_img || !n) return;
    int create = n->dir; /* a folder: add a new file to it */
    if (!confirm_edit(w)) return;
    if (tt_is_drive_path(g_img->path) &&
        MessageBoxA(w, TT_DRIVE_WARNING, "Write to this drive?", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) != IDOK)
        return;
    wchar_t f[MAX_PATH] = L"";
    if (!pick_file(w, f, 0, L"All files\0*.*\0")) return;
    char lp[1100], image[1100], mp[1200], err[300] = "", done[1100] = "";
    to8(f, lp, sizeof lp);
    snprintf(image, sizeof image, "%s", g_img->path);
    if (create) {
        const char *base = strrchr(lp, '\\');
        const char *fs = strrchr(lp, '/');
        if (fs > base) base = fs;
        snprintf(mp, sizeof mp, "%s/%s", n->path, base ? base + 1 : lp);
    } else
        snprintf(mp, sizeof mp, "%s", n->path);
    FILE *fp = fopen(lp, "rb");
    if (!fp) {
        MessageBoxA(w, "Cannot read that file.", "Edit failed", MB_ICONERROR);
        return;
    }
    fseek(fp, 0, SEEK_END);
    long l = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *d = malloc(l > 0 ? (size_t)l : 1);
    if (!d || (l > 0 && fread(d, 1, (size_t)l, fp) != (size_t)l)) {
        fclose(fp);
        free(d);
        MessageBoxA(w, "Cannot read that file.", "Edit failed", MB_ICONERROR);
        return;
    }
    fclose(fp);
    tt_image_close(g_img);
    g_img = NULL;
    TreeView_DeleteAllItems(g_tree);
    int rc = create ? tt_create_file(image, mp, d, (size_t)l, NULL, done, sizeof done, err, sizeof err)
                    : tt_edit_file(image, mp, d, (size_t)l, NULL, done, sizeof done, err, sizeof err);
    free(d);
    wchar_t wp[1100];
    if (rc) {
        tt_sfx(TT_SFX_ERROR);
        MessageBoxA(w, err, "Edit failed", MB_ICONERROR);
        to16(image, wp, 1100);
    } else
        to16(done, wp, 1100);
    open_path(wp);
    if (!rc) {
        char m[1300];
        snprintf(m, sizeof m, "%s %s (%ld bytes) in %s", create ? "Created" : "Replaced", mp, l, done);
        status(m);
        if (tt_last_undo()[0]) {
            snprintf(m, sizeof m, "Written to the drive. The old contents are saved in %s", tt_last_undo());
            MessageBoxA(w, m, "TiVoTool", MB_ICONINFORMATION);
        }
    }
}

static void do_info(HWND w)
{
    if (!g_img) return;
    char t[8192];
    size_t o = (size_t)snprintf(t, sizeof t, "%s\r\n%s\r\n", g_img->path, g_img->info);
    for (const char *c = g_img->osver; *c && o < sizeof t - 400; c++) {
        if (*c == '\n') t[o++] = '\r';
        t[o++] = *c;
    }
    if (g_img->osver[0]) {
        t[o++] = '\r';
        t[o++] = '\n';
    }
    t[o++] = '\r';
    t[o++] = '\n';
    t[o] = 0;
    tt_disk *d = g_img->disk ? g_img->disk : (g_img->bak ? tt_bak_disk(g_img->bak) : NULL);
    if (d)
        for (int i = 0; i < d->nparts && o < sizeof t - 200; i++) {
            char sz[32];
            tt_fmt_size(d->parts[i].sectors * 512, sz, sizeof sz);
            o += (size_t)snprintf(t + o, sizeof t - o, "%2d  %-26s %-18s %10s  %s\r\n", d->parts[i].num,
                                  d->parts[i].name, d->parts[i].type, sz, tt_part_kind(&d->parts[i]));
        }
    MessageBoxA(w, t, "Image information", MB_OK);
}

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_OPENDRIVE:
            do_open_drive(w);
            break;
        case ID_OPEN: {
            wchar_t f[MAX_PATH];
            if (pick_file(w, f, 0,
                          L"TiVo images and backups\0*.img;*.vhd;*.tbk;*.bak;*.zip;*.gz;*.bin\0All files\0*.*\0"))
                open_path(f);
        } break;
        case ID_INFO:
            do_info(w);
            break;
        case ID_TIVO:
            tt_win_tivo_show(w);
            break;
        case ID_BACKUP:
            do_backup(w);
            break;
        case ID_RESTORE:
            do_restore(w);
            break;
        case ID_EXTRACT: {
            node *n = selected();
            wchar_t d[MAX_PATH];
            if (!g_img || !n || !pick_folder(w, d)) break;
            job_t j;
            memset(&j, 0, sizeof j);
            char dir[1100];
            to8(d, dir, sizeof dir);
            const char *b = strrchr(n->path, '/');
            snprintf(j.dst, sizeof j.dst, "%s\\%s", dir, b && b[1] ? b + 1 : "image");
            snprintf(j.path, sizeof j.path, "%s", n->path);
            j.dir = n->dir;
            j.size = n->size;
            j.kind = 3;
            start_job(&j, "Extracting...");
        } break;
        case ID_REPLACE:
            do_replace(w);
            break;
        case ID_EXTRACTALL: { /* the whole volume into a folder */
            wchar_t d[MAX_PATH];
            if (!g_img || !pick_folder(w, d)) break;
            job_t j;
            memset(&j, 0, sizeof j);
            to8(d, j.dst, sizeof j.dst);
            snprintf(j.path, sizeof j.path, "/");
            j.dir = 1;
            j.size = 0;
            j.kind = 3;
            start_job(&j, "Extracting everything...");
        } break;
        case ID_VIEW: {
            node *n = selected();
            if (!g_img || !n || n->dir) break;
            MessageBoxA(
                w,
                "Extract the recording first, then open it with mobipeg (github.com/quatric/mobipeg). In-app mobipeg download is not available in the Windows build yet.",
                "View recording", MB_OK);
        } break;
        case ID_SHARE:
            if (!g_img) break;
            if (g_serving) {
                g_stop = 1;
                break;
            }
            g_stop = 0;
            g_serving = 1;
            CreateThread(NULL, 0, serve_main, NULL, 0, NULL);
            status("Sharing on http://127.0.0.1:8080/ (this PC only). Choose Share again to stop.");
            ShellExecuteA(w, "open", "http://127.0.0.1:8080/", NULL, NULL, SW_SHOW);
            break;
        case ID_CANCEL:
            g_cancelf = 1;
            break;
        case ID_SOUND: {
            int on = !tt_sfx_enabled();
            tt_sfx_enable(on);
            CheckMenuItem(GetMenu(w), ID_SOUND, MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED));
            if (on) tt_sfx(TT_SFX_STARTUP);
        } break;
        case ID_DISCORD: {
            UINT st = GetMenuState(GetMenu(w), ID_DISCORD, MF_BYCOMMAND);
            int on = !(st & MF_CHECKED);
            CheckMenuItem(GetMenu(w), ID_DISCORD, MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED));
            if (on) tt_discord_presence("Using TiVoTool", "TiVo drive tools");
        } break;
        case ID_ABOUT:
            MessageBoxA(
                w,
                TT_NAME
                " " TT_VERSION
                "\r\n\r\nBack up, restore, browse and serve TiVo drives and images.\r\n\r\nBuilt on MFS Tools (Steven Lang and the thess maintainers), mfs-utils, jmfs, tivodecode, tivolibre, kmttg, cTiVo, pyTivo, TiVoRPCPlus and zlib. See CREDITS.md.\r\n\r\nTiVo and the TiVo logo belong to their owners; TiVoTool is not affiliated with TiVo.",
                "About TiVoTool", MB_OK);
            break;
        }
        return 0;
    case WM_CONTEXTMENU: /* right-click in the image browser: Extract / Extract All */
        if ((HWND)wp == g_tree) {
            POINT pt = {(short)LOWORD(lp), (short)HIWORD(lp)};
            if (pt.x == -1 && pt.y == -1) GetCursorPos(&pt);
            POINT cp = pt;
            ScreenToClient(g_tree, &cp);
            TVHITTESTINFO hi = {cp, 0, NULL};
            HTREEITEM hit = TreeView_HitTest(g_tree, &hi);
            if (hit) TreeView_SelectItem(g_tree, hit);
            HMENU pm = CreatePopupMenu();
            AppendMenuW(pm, MF_STRING | (hit && g_img ? 0 : MF_GRAYED), ID_EXTRACT, L"Extract...");
            AppendMenuW(pm, MF_STRING | (g_img ? 0 : MF_GRAYED), ID_EXTRACTALL, L"Extract All...");
            AppendMenuW(pm, MF_SEPARATOR, 0, NULL);
            AppendMenuW(pm, MF_STRING | (hit && g_img ? 0 : MF_GRAYED), ID_REPLACE,
                        L"Replace With File... (on a folder: add a file)");
            TrackPopupMenu(pm, TPM_RIGHTBUTTON, pt.x, pt.y, 0, w, NULL);
            DestroyMenu(pm);
            return 0;
        }
        break;
    case WM_NOTIFY: {
        NMHDR *h = (NMHDR *)lp;
        if (h->hwndFrom == g_tree && h->code == TVN_ITEMEXPANDINGW) {
            NMTREEVIEWW *t = (NMTREEVIEWW *)lp;
            if (t->action == TVE_EXPAND) {
                TVITEMW it;
                memset(&it, 0, sizeof it);
                it.mask = TVIF_PARAM | TVIF_STATE;
                it.hItem = t->itemNew.hItem;
                it.stateMask = TVIS_EXPANDEDONCE;
                TreeView_GetItem(g_tree, &it);
                node *n = (node *)it.lParam;
                if (n && !(it.state & TVIS_EXPANDEDONCE)) fill(t->itemNew.hItem, n->path);
            }
        }
        return 0;
    }
    case WM_PROG:
        SendMessage(g_bar, PBM_SETPOS, wp, 0);
        return 0;
    case WM_DONE:
        g_busy = 0;
        ShowWindow(g_bar, SW_HIDE);
        ShowWindow(g_cancel, SW_HIDE);
        if (wp && g_msg[0]) MessageBoxA(w, g_msg, "TiVoTool", MB_ICONERROR);
        status(wp == 0 ? "Done." : (g_cancelf ? "Cancelled." : "Failed."));
        tt_sfx(wp == 0 ? TT_SFX_DONE : TT_SFX_ERROR);
        return 0;
    case WM_SIZE: {
        RECT r;
        GetClientRect(w, &r);
        MoveWindow(g_tree, 0, 40, r.right, r.bottom - 70, TRUE);
        MoveWindow(g_status, 8, r.bottom - 24, r.right - 330, 20, TRUE);
        MoveWindow(g_bar, r.right - 310, r.bottom - 24, 220, 16, TRUE);
        MoveWindow(g_cancel, r.right - 80, r.bottom - 28, 70, 24, TRUE);
        return 0;
    }
    case WM_DROPFILES: {
        wchar_t f[MAX_PATH];
        if (DragQueryFileW((HDROP)wp, 0, f, MAX_PATH)) open_path(f);
        DragFinish((HDROP)wp);
        return 0;
    }
    case WM_DESTROY:
        g_stop = 1;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

int WINAPI WinMain(HINSTANCE hi, HINSTANCE prev, LPSTR cmd, int show)
{
    (void)prev;
    (void)cmd;
    INITCOMMONCONTROLSEX ic = {sizeof ic, ICC_TREEVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_BAR_CLASSES};
    InitCommonControlsEx(&ic);
    CoInitialize(NULL);
    WNDCLASSW wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = hi;
    wc.lpszClassName = L"TiVoToolWnd";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hIcon = LoadIcon(hi, MAKEINTRESOURCE(1));
    RegisterClassW(&wc);

    HMENU mb = CreateMenu(), file = CreatePopupMenu(), opt = CreatePopupMenu(), help = CreatePopupMenu();
    AppendMenuW(file, MF_STRING, ID_OPEN, L"&Open Image...");
    AppendMenuW(file, MF_STRING, ID_OPENDRIVE, L"Open &Drive...");
    AppendMenuW(file, MF_STRING, ID_INFO, L"&Image Information");
    AppendMenuW(file, MF_STRING, ID_EXTRACT, L"&Extract Selected...");
    AppendMenuW(file, MF_STRING, ID_EXTRACTALL, L"Extract &All...");
    AppendMenuW(file, MF_STRING, ID_BACKUP, L"&Back Up...");
    AppendMenuW(file, MF_STRING, ID_RESTORE, L"&Restore...");
    AppendMenuW(file, MF_STRING, ID_TIVO, L"&TiVo Remote and Recordings...");
    AppendMenuW(opt, MF_STRING, ID_SOUND, L"&Sound Effects");
    AppendMenuW(opt, MF_STRING, ID_DISCORD, L"&Discord Presence");
    AppendMenuW(help, MF_STRING, ID_ABOUT, L"&About TiVoTool");
    AppendMenuW(mb, MF_POPUP, (UINT_PTR)file, L"&File");
    AppendMenuW(mb, MF_POPUP, (UINT_PTR)opt, L"&Options");
    AppendMenuW(mb, MF_POPUP, (UINT_PTR)help, L"&Help");

    g_wnd = CreateWindowExW(WS_EX_ACCEPTFILES, L"TiVoToolWnd", L"TiVoTool", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                            CW_USEDEFAULT, 960, 640, NULL, mb, hi, NULL);
    static const struct {
        const wchar_t *t;
        int id, w;
    } bt[] = {{L"Open Image...", ID_OPEN, 100},
              {L"Extract...", ID_EXTRACT, 80},
              {L"View", ID_VIEW, 60},
              {L"Back Up...", ID_BACKUP, 90},
              {L"Restore...", ID_RESTORE, 90},
              {L"Share", ID_SHARE, 70},
              {L"Info", ID_INFO, 60}};
    int x = 8;
    for (unsigned i = 0; i < sizeof bt / sizeof *bt; i++) {
        CreateWindowW(L"BUTTON", bt[i].t, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, x, 8, bt[i].w, 26, g_wnd,
                      (HMENU)(UINT_PTR)bt[i].id, hi, NULL);
        x += bt[i].w + 6;
    }
    g_tree =
        CreateWindowExW(WS_EX_CLIENTEDGE, WC_TREEVIEWW, L"",
                        WS_CHILD | WS_VISIBLE | TVS_HASBUTTONS | TVS_HASLINES | TVS_LINESATROOT | TVS_SHOWSELALWAYS, 0,
                        40, 100, 100, g_wnd, (HMENU)ID_TREE, hi, NULL);
    g_status = CreateWindowW(L"STATIC",
                             L"Open a TiVo image, VHD, zip or .tbk/.bak backup (File > Open Image), or drop one here.",
                             WS_CHILD | WS_VISIBLE, 0, 0, 100, 20, g_wnd, NULL, hi, NULL);
    g_bar = CreateWindowW(PROGRESS_CLASSW, L"", WS_CHILD, 0, 0, 100, 16, g_wnd, NULL, hi, NULL);
    g_cancel =
        CreateWindowW(L"BUTTON", L"Cancel", WS_CHILD | BS_PUSHBUTTON, 0, 0, 70, 24, g_wnd, (HMENU)ID_CANCEL, hi, NULL);
    SendMessage(g_bar, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
    SendMessage(g_wnd, WM_SIZE, 0, 0);
    ShowWindow(g_wnd, show);
    upd_win_start(g_wnd, "TiVoTool");
    int argc;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc > 1) open_path(argv[1]);
    MSG msg;
    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    if (g_img) tt_image_close(g_img);
    return 0;
}
