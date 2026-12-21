/* TiVoTool for Linux (GTK 3). */
#include <gtk/gtk.h>
#include <stdlib.h>
#include <string.h>

#include "tt.h"
#include "remote_layout.h"
#include "remote_icons.h"

enum { C_NAME, C_SIZE, C_PATH, C_DIR, C_LOADED, C_N };

static GtkWidget *g_win, *g_status, *g_bar, *g_cancel, *g_view;
static GtkTreeStore *g_store;
static tt_image *g_img;
static volatile int g_cancelf, g_busy, g_serving, g_stop;

typedef struct {
    int kind;
    char src[1100], dst[1100], path[1100];
    int dir;
    uint64_t size, fmt, force;
    char msg[300];
    int rc;
} job_t;

static void set_status(const char *s)
{
    gtk_label_set_text(GTK_LABEL(g_status), s);
}

static void alert(const char *title, const char *msg, GtkMessageType t)
{
    GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(g_win), GTK_DIALOG_MODAL, t, GTK_BUTTONS_OK, "%s", title);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", msg);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

static void fill(GtkTreeIter *parent, const char *path)
{
    tt_dirent *d;
    int n;
    if (!g_img || g_img->root->readdir(g_img->root, path, &d, &n)) return;
    for (int i = 0; i < n; i++) {
        char p[1200], sz[32] = "";
        snprintf(p, sizeof p, "%s%s%s", path, strcmp(path, "/") ? "/" : "", d[i].name);
        if (!d[i].is_dir) tt_fmt_size(d[i].size, sz, sizeof sz);
        GtkTreeIter it, dummy;
        gtk_tree_store_append(g_store, &it, parent);
        gtk_tree_store_set(g_store, &it, C_NAME, d[i].name, C_SIZE, sz, C_PATH, p, C_DIR, d[i].is_dir, C_LOADED, FALSE,
                           -1);
        if (d[i].is_dir) gtk_tree_store_append(g_store, &dummy, &it); /* placeholder so the row can expand */
    }
    tt_dirents_free(d);
}

static gboolean on_expand(GtkTreeView *v, GtkTreeIter *it, GtkTreePath *p, gpointer u)
{
    (void)v;
    (void)p;
    (void)u;
    gboolean loaded;
    gchar *path;
    gtk_tree_model_get(GTK_TREE_MODEL(g_store), it, C_LOADED, &loaded, C_PATH, &path, -1);
    if (!loaded) {
        GtkTreeIter child;
        while (gtk_tree_model_iter_children(GTK_TREE_MODEL(g_store), &child, it))
            gtk_tree_store_remove(g_store, &child);
        fill(it, path);
        gtk_tree_store_set(g_store, it, C_LOADED, TRUE, -1);
    }
    g_free(path);
    return FALSE;
}

static void open_path(const char *p)
{
    char err[256] = "";
    tt_image *ni = tt_image_open(p, NULL, err, sizeof err);
    if (!ni) {
        tt_sfx(TT_SFX_ERROR);
        alert("Cannot open image", err, GTK_MESSAGE_ERROR);
        return;
    }
    if (g_img) tt_image_close(g_img);
    g_img = ni;
    gtk_tree_store_clear(g_store);
    fill(NULL, "/");
    set_status(g_img->info);
    tt_sfx(TT_SFX_OPEN);
    tt_discord_presence("Browsing a TiVo image", g_img->fmt);
}

static char *choose(const char *title, GtkFileChooserAction act, const char *accept)
{
    GtkWidget *d = gtk_file_chooser_dialog_new(title, GTK_WINDOW(g_win), act, "_Cancel", GTK_RESPONSE_CANCEL, accept,
                                               GTK_RESPONSE_ACCEPT, NULL);
    if (act == GTK_FILE_CHOOSER_ACTION_SAVE) gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(d), TRUE);
    char *r = NULL;
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) r = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
    gtk_widget_destroy(d);
    return r;
}

static void on_open(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    char *f = choose("Open a TiVo image, VHD, zip or backup", GTK_FILE_CHOOSER_ACTION_OPEN, "_Open");
    if (f) {
        open_path(f);
        g_free(f);
    }
}

static void on_open_drive(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    tt_drive d[16];
    int n = tt_list_drives(d, 16);
    if (!n) {
        alert("No drives found", "Plug the TiVo drive in and try again. Drives in use by this computer are not listed.",
              GTK_MESSAGE_INFO);
        return;
    }
    GtkWidget *dlg = gtk_dialog_new_with_buttons("Open a TiVo drive", NULL, GTK_DIALOG_MODAL, "_Cancel",
                                                 GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_YES, NULL);
    GtkWidget *box = gtk_combo_box_text_new();
    for (int i = 0; i < n; i++) {
        char sz[32], line[200];
        tt_fmt_size(d[i].size, sz, sizeof sz);
        snprintf(line, sizeof line, "%s - %s %s", d[i].path, sz, d[i].name);
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(box), line);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(box), 0);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), box);
    gtk_widget_show(box);
    int r = gtk_dialog_run(GTK_DIALOG(dlg)), i = gtk_combo_box_get_active(GTK_COMBO_BOX(box));
    gtk_widget_destroy(dlg);
    if (r == GTK_RESPONSE_YES && i >= 0 && i < n) open_path(d[i].path);
}

static void on_info(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    if (!g_img) return;
    GString *s = g_string_new(NULL);
    g_string_append_printf(s, "%s\n%s\n%s%s\n", g_img->path, g_img->info, g_img->osver, g_img->osver[0] ? "\n" : "");
    tt_disk *d = g_img->disk ? g_img->disk : (g_img->bak ? tt_bak_disk(g_img->bak) : NULL);
    if (d)
        for (int i = 0; i < d->nparts; i++) {
            char sz[32];
            tt_fmt_size(d->parts[i].sectors * 512, sz, sizeof sz);
            g_string_append_printf(s, "%2d  %-26s %-18s %10s  %s\n", d->parts[i].num, d->parts[i].name,
                                   d->parts[i].type, sz, tt_part_kind(&d->parts[i]));
        }
    alert("Image information", s->str, GTK_MESSAGE_INFO);
    g_string_free(s, TRUE);
}

/* ------------------------------------------------------------------ jobs */
static gboolean ui_prog(gpointer p)
{
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(g_bar), (double)GPOINTER_TO_INT(p) / 1000.0);
    return G_SOURCE_REMOVE;
}
static void prog(void *ud, uint64_t d, uint64_t t)
{
    (void)ud;
    g_idle_add(ui_prog, GINT_TO_POINTER(t ? (int)(d * 1000 / t) : 0));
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
        if (fwrite(buf, 1, (size_t)r, f) != (size_t)r) {
            rc = -1;
            break;
        }
        off += (uint64_t)r;
        g_idle_add(ui_prog, GINT_TO_POINTER(size ? (int)(off * 1000 / size) : 0));
    }
    free(buf);
    fclose(f);
    return g_cancelf ? -2 : rc;
}
static int copy_tree(const char *path, const char *dest, int dir, uint64_t size)
{
    if (!dir) return copy_one(path, dest, size);
    g_mkdir_with_parents(dest, 0755);
    tt_dirent *d;
    int n, rc = 0;
    if (g_img->root->readdir(g_img->root, path, &d, &n)) return -1;
    for (int i = 0; i < n && !g_cancelf; i++) {
        char *sp = g_strdup_printf("%s%s%s", path, strcmp(path, "/") ? "/" : "", d[i].name);
        char *dp = g_build_filename(dest, d[i].name, NULL);
        if (copy_tree(sp, dp, d[i].is_dir, d[i].size)) rc = -1;
        g_free(sp);
        g_free(dp);
    }
    tt_dirents_free(d);
    return rc;
}

static gboolean job_done(gpointer p)
{
    job_t *j = p;
    g_busy = 0;
    gtk_widget_hide(g_bar);
    gtk_widget_hide(g_cancel);
    if (j->rc && j->msg[0]) alert("TiVoTool", j->msg, GTK_MESSAGE_ERROR);
    set_status(j->rc == 0 ? "Done." : (g_cancelf ? "Cancelled." : "Failed."));
    tt_sfx(j->rc == 0 ? TT_SFX_DONE : TT_SFX_ERROR);
    g_free(j);
    return G_SOURCE_REMOVE;
}
static gpointer job_main(gpointer p)
{
    job_t *j = p;
    if (j->kind == 1 || j->kind == 2) {
        tt_copy_opts o;
        memset(&o, 0, sizeof o);
        o.fmt = (tt_outfmt)j->fmt;
        o.swab_out = -1;
        o.force = (int)j->force;
        o.level = 6;
        o.progress = prog;
        o.cancel = &g_cancelf;
        j->rc = j->kind == 1 ? tt_backup(j->src, j->dst, &o, j->msg, sizeof j->msg)
                             : tt_restore(j->src, j->dst, &o, j->msg, sizeof j->msg);
    } else
        j->rc = copy_tree(j->path, j->dst, j->dir, j->size);
    g_idle_add(job_done, j);
    return NULL;
}
static void start_job(job_t *j, const char *what)
{
    if (g_busy) {
        g_free(j);
        return;
    }
    g_busy = 1;
    g_cancelf = 0;
    set_status(what);
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(g_bar), 0);
    gtk_widget_show(g_bar);
    gtk_widget_show(g_cancel);
    g_thread_unref(g_thread_new("job", job_main, j));
}

static void on_cancel(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    g_cancelf = 1;
}

static void on_backup(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    GtkWidget *d = gtk_dialog_new_with_buttons("Back up a drive or image", GTK_WINDOW(g_win), GTK_DIALOG_MODAL,
                                               "_Cancel", GTK_RESPONSE_CANCEL, "_Continue", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
    gtk_container_add(GTK_CONTAINER(box),
                      gtk_label_new("Source: a TiVo drive (e.g. /dev/sdb, needs permission) or an image file"));
    GtkWidget *en = gtk_entry_new();
    if (g_img) gtk_entry_set_text(GTK_ENTRY(en), g_img->path);
    gtk_container_add(GTK_CONTAINER(box), en);
    GtkWidget *cb = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(cb), "Raw image (.img)");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(cb), "Virtual hard disk (.vhd)");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(cb), "mfstools backup (.tbk)");
    gtk_combo_box_set_active(GTK_COMBO_BOX(cb), 0);
    gtk_container_add(GTK_CONTAINER(box), cb);
    gtk_widget_show_all(d);
    int ok = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT;
    char *src = g_strdup(gtk_entry_get_text(GTK_ENTRY(en)));
    int fmt = gtk_combo_box_get_active(GTK_COMBO_BOX(cb));
    gtk_widget_destroy(d);
    if (!ok || !src[0]) {
        g_free(src);
        return;
    }
    char *dst = choose("Save backup as", GTK_FILE_CHOOSER_ACTION_SAVE, "_Save");
    if (!dst) {
        g_free(src);
        return;
    }
    job_t *j = g_new0(job_t, 1);
    j->kind = 1;
    snprintf(j->src, sizeof j->src, "%s", src);
    snprintf(j->dst, sizeof j->dst, "%s", dst);
    j->fmt = fmt == 1 ? TT_OUT_VHD : fmt == 2 ? TT_OUT_TBK : TT_OUT_RAW;
    g_free(src);
    g_free(dst);
    start_job(j, "Backing up...");
}

static void on_restore(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    char *src = choose("Choose the image or backup to restore", GTK_FILE_CHOOSER_ACTION_OPEN, "_Open");
    if (!src) return;
    GtkWidget *d = gtk_dialog_new_with_buttons("Restore to", GTK_WINDOW(g_win), GTK_DIALOG_MODAL, "_Cancel",
                                               GTK_RESPONSE_CANCEL, "_Continue", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
    gtk_container_add(
        GTK_CONTAINER(box),
        gtk_label_new("Target drive (e.g. /dev/sdb) or a file to write. A drive is overwritten completely."));
    GtkWidget *en = gtk_entry_new();
    gtk_container_add(GTK_CONTAINER(box), en);
    gtk_widget_show_all(d);
    int ok = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT;
    char *dst = g_strdup(gtk_entry_get_text(GTK_ENTRY(en)));
    gtk_widget_destroy(d);
    if (!ok || !dst[0]) {
        g_free(src);
        g_free(dst);
        return;
    }
    int dev = strncmp(dst, "/dev/", 5) == 0;
    if (dev) {
        GtkWidget *a = gtk_message_dialog_new(GTK_WINDOW(g_win), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING,
                                              GTK_BUTTONS_NONE, "Erase and restore this drive?");
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(a), "All data on %s will be overwritten.", dst);
        gtk_dialog_add_buttons(GTK_DIALOG(a), "_Cancel", GTK_RESPONSE_CANCEL, "_Erase and Restore", GTK_RESPONSE_ACCEPT,
                               NULL);
        int r = gtk_dialog_run(GTK_DIALOG(a));
        gtk_widget_destroy(a);
        if (r != GTK_RESPONSE_ACCEPT) {
            g_free(src);
            g_free(dst);
            return;
        }
    }
    job_t *j = g_new0(job_t, 1);
    j->kind = 2;
    j->force = (uint64_t)dev;
    j->fmt = TT_OUT_RAW;
    snprintf(j->src, sizeof j->src, "%s", src);
    snprintf(j->dst, sizeof j->dst, "%s", dst);
    g_free(src);
    g_free(dst);
    start_job(j, "Restoring...");
}

static int selected(char **path, int *dir, uint64_t *size)
{
    GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(g_view));
    GtkTreeModel *m;
    GtkTreeIter it;
    if (!gtk_tree_selection_get_selected(s, &m, &it)) return 0;
    gchar *sz = NULL;
    gtk_tree_model_get(m, &it, C_PATH, path, C_DIR, dir, C_SIZE, &sz, -1);
    g_free(sz);
    *size = 0;
    if (!*dir && g_img) {
        tt_dirent st;
        if (!g_img->root->stat(g_img->root, *path, &st)) *size = st.size;
    }
    return 1;
}

static void on_extract(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    char *path = NULL;
    int dir;
    uint64_t size;
    if (!g_img || !selected(&path, &dir, &size)) return;
    char *to = choose("Extract into folder", GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "_Extract Here");
    if (!to) {
        g_free(path);
        return;
    }
    const char *b = strrchr(path, '/');
    job_t *j = g_new0(job_t, 1);
    j->kind = 3;
    j->dir = dir;
    j->size = size;
    snprintf(j->path, sizeof j->path, "%s", path);
    char *dp = g_build_filename(to, b && b[1] ? b + 1 : "image", NULL);
    snprintf(j->dst, sizeof j->dst, "%s", dp);
    g_free(dp);
    g_free(to);
    g_free(path);
    start_job(j, "Extracting...");
}

static void on_extract_all(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    if (!g_img) return;
    char *to = choose("Extract everything into folder", GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "_Extract All Here");
    if (!to) return;
    job_t *j = g_new0(job_t, 1);
    j->kind = 3;
    j->dir = 1;
    j->size = 0;
    snprintf(j->path, sizeof j->path, "/");
    snprintf(j->dst, sizeof j->dst, "%s", to);
    g_free(to);
    start_job(j, "Extracting everything...");
}
/* Replace With File...: warn (with a "Don't tell me this again" box), pick a file, edit the image */
static void on_replace(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    char *path = NULL, pv[16] = "";
    int dir;
    uint64_t size;
    if (!g_img || !selected(&path, &dir, &size)) return;
    if (!(tt_pref_get("edit_warning", pv, sizeof pv) && !strcmp(pv, "off"))) {
        GtkWidget *dlg = gtk_message_dialog_new(NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s",
                                                TT_EDIT_WARNING);
        gtk_dialog_add_buttons(GTK_DIALOG(dlg), "_Cancel", GTK_RESPONSE_CANCEL, "_Edit", GTK_RESPONSE_YES, NULL);
        GtkWidget *cb = gtk_check_button_new_with_label("Don't tell me this again");
        gtk_box_pack_start(GTK_BOX(gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(dlg))), cb, FALSE, FALSE, 4);
        gtk_widget_show(cb);
        int r = gtk_dialog_run(GTK_DIALOG(dlg));
        if (r == GTK_RESPONSE_YES && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(cb)))
            tt_pref_set("edit_warning", "off");
        gtk_widget_destroy(dlg);
        if (r != GTK_RESPONSE_YES) {
            g_free(path);
            return;
        }
    }
    if (tt_is_drive_path(g_img->path)) {
        GtkWidget *dlg = gtk_message_dialog_new(NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_OK_CANCEL,
                                                "%s", TT_DRIVE_WARNING);
        gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_CANCEL);
        int r = gtk_dialog_run(GTK_DIALOG(dlg));
        gtk_widget_destroy(dlg);
        if (r != GTK_RESPONSE_OK) {
            g_free(path);
            return;
        }
    }
    char *f = choose("Replace with file", GTK_FILE_CHOOSER_ACTION_OPEN, "_Replace");
    if (!f) {
        g_free(path);
        return;
    }
    gchar *data = NULL;
    gsize len = 0;
    if (!g_file_get_contents(f, &data, &len, NULL)) {
        alert("Edit failed", "Cannot read that file.", GTK_MESSAGE_ERROR);
        g_free(f);
        g_free(path);
        return;
    }
    if (dir) { /* a folder: add the file to it */
        char *base = g_path_get_basename(f), *full = g_strdup_printf("%s/%s", path, base);
        g_free(base);
        g_free(path);
        path = full;
    }
    g_free(f);
    char image[1100], err[300] = "", done[1100] = "";
    snprintf(image, sizeof image, "%s", g_img->path);
    tt_image_close(g_img);
    g_img = NULL;
    int rc = dir ? tt_create_file(image, path, data, len, NULL, done, sizeof done, err, sizeof err)
                 : tt_edit_file(image, path, data, len, NULL, done, sizeof done, err, sizeof err);
    if (rc) {
        tt_sfx(TT_SFX_ERROR);
        alert("Edit failed", err, GTK_MESSAGE_ERROR);
        open_path(image);
    } else {
        open_path(done);
        if (tt_last_undo()[0]) alert("Written to the drive; old contents saved", tt_last_undo(), GTK_MESSAGE_INFO);
        char m[1300];
        snprintf(m, sizeof m, "%s %s (%lu bytes) in %s", dir ? "Created" : "Replaced", path, (unsigned long)len, done);
        set_status(m);
    }
    g_free(data);
    g_free(path);
}
/* right-click in the image browser: select the row under the pointer, then Extract / Extract All */
static gboolean on_view_click(GtkWidget *wd, GdkEventButton *ev, gpointer u)
{
    (void)u;
    if (ev->type != GDK_BUTTON_PRESS || ev->button != 3) return FALSE;
    GtkTreePath *tp = NULL;
    if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(wd), (gint)ev->x, (gint)ev->y, &tp, NULL, NULL, NULL)) {
        gtk_tree_selection_select_path(gtk_tree_view_get_selection(GTK_TREE_VIEW(wd)), tp);
        gtk_tree_path_free(tp);
    }
    GtkWidget *m = gtk_menu_new();
    GtkWidget *a = gtk_menu_item_new_with_label("Extract..."), *b = gtk_menu_item_new_with_label("Extract All...");
    g_signal_connect(a, "activate", G_CALLBACK(on_extract), NULL);
    g_signal_connect(b, "activate", G_CALLBACK(on_extract_all), NULL);
    gtk_widget_set_sensitive(a, g_img != NULL && tp != NULL);
    gtk_widget_set_sensitive(b, g_img != NULL);
    GtkWidget *c = gtk_menu_item_new_with_label("Replace With File... (on a folder: add a file)");
    g_signal_connect(c, "activate", G_CALLBACK(on_replace), NULL);
    gtk_widget_set_sensitive(c, g_img != NULL && tp != NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(m), a);
    gtk_menu_shell_append(GTK_MENU_SHELL(m), b);
    gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
    gtk_menu_shell_append(GTK_MENU_SHELL(m), c);
    gtk_widget_show_all(m);
    gtk_menu_popup_at_pointer(GTK_MENU(m), (GdkEvent *)ev);
    return TRUE;
}
static void on_view(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    alert(
        "View recording",
        "Extract the recording, then open it with mobipeg (github.com/quatric/mobipeg). In-app download of mobipeg is not wired into the GTK build yet.",
        GTK_MESSAGE_INFO);
}

static gpointer serve_main(gpointer p)
{
    (void)p;
    char err[200] = "";
    tt_http_serve(g_img, 8080, "127.0.0.1", &g_stop, err, sizeof err);
    g_serving = 0;
    return NULL;
}
static void on_share(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    if (!g_img) return;
    if (g_serving) {
        g_stop = 1;
        set_status("Sharing stopped.");
        return;
    }
    g_stop = 0;
    g_serving = 1;
    g_thread_unref(g_thread_new("serve", serve_main, NULL));
    set_status("Sharing on http://127.0.0.1:8080/ (this computer only). Choose Share again to stop.");
    gtk_show_uri_on_window(GTK_WINDOW(g_win), "http://127.0.0.1:8080/", GDK_CURRENT_TIME, NULL);
}

static void on_sound(GtkCheckMenuItem *m, gpointer u)
{
    (void)u;
    int on = gtk_check_menu_item_get_active(m);
    tt_sfx_enable(on);
    if (on) tt_sfx(TT_SFX_STARTUP);
}
static void on_discord(GtkCheckMenuItem *m, gpointer u)
{
    (void)u;
    if (gtk_check_menu_item_get_active(m)) tt_discord_presence("Using TiVoTool", "TiVo drive tools");
}
static void on_about(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    GtkWidget *d = gtk_about_dialog_new();
    gtk_about_dialog_set_program_name(GTK_ABOUT_DIALOG(d), "TiVoTool");
    gtk_about_dialog_set_version(GTK_ABOUT_DIALOG(d), TT_VERSION);
    gtk_about_dialog_set_comments(
        GTK_ABOUT_DIALOG(d),
        "Back up, restore, browse and serve TiVo drives and images.\n\nBuilt on MFS Tools (Steven Lang and the thess maintainers), mfs-utils, jmfs, tivodecode, tivolibre, kmttg, cTiVo, pyTivo, TiVoRPCPlus and zlib. See CREDITS.md.\nTiVo and the TiVo logo belong to their owners; TiVoTool is not affiliated with TiVo.");
    gtk_about_dialog_set_license_type(GTK_ABOUT_DIALOG(d), GTK_LICENSE_GPL_3_0);
    gtk_about_dialog_set_website(GTK_ABOUT_DIALOG(d), "https://github.com/quatric/TiVoTool");
    gtk_window_set_transient_for(GTK_WINDOW(d), GTK_WINDOW(g_win));
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

static GtkWidget *btn(GtkWidget *box, const char *t, GCallback cb)
{
    GtkWidget *b = gtk_button_new_with_label(t);
    g_signal_connect(b, "clicked", cb, NULL);
    gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
    return b;
}


/* ---- TiVo window: find, remote keys, Now Playing + download, HMO share */
static GtkWidget *tv_win, *tv_ip, *tv_mak, *tv_msg, *tv_tree, *tv_hmo;
static GtkListStore *tv_store;
static tt_np_item *tv_items;
static int tv_n;
static volatile int tv_hmostop, tv_hmoon;
static char tv_dir[1024];
typedef struct {
    char ip[64], mak[64], k[32], url[512], out[1024], msg[400];
    tt_np_item *it;
    int n;
} tvjob;
static GtkWidget *tv_tsn, *tv_st;
static char tv_found_tsn[24];
static gboolean tv_say_idle(gpointer p)
{
    tvjob *j = p;
    gtk_label_set_text(GTK_LABEL(tv_msg), j->msg);
    if (j->k[0] == '@') {
        gtk_entry_set_text(GTK_ENTRY(tv_ip), j->ip);
        if (tv_found_tsn[0] && tv_tsn) gtk_entry_set_text(GTK_ENTRY(tv_tsn), tv_found_tsn);
    }
    g_free(j);
    return FALSE;
}
static void tv_say(const char *m, const char *ip)
{
    tvjob *j = g_new0(tvjob, 1);
    snprintf(j->msg, sizeof j->msg, "%s", m);
    if (ip) {
        snprintf(j->ip, sizeof j->ip, "%s", ip);
        j->k[0] = '@';
    }
    g_idle_add(tv_say_idle, j);
}
static gboolean tv_list_idle(gpointer p)
{
    tvjob *j = p;
    free(tv_items);
    tv_items = j->it;
    tv_n = j->n;
    gtk_list_store_clear(tv_store);
    for (int i = 0; i < tv_n; i++) {
        char t[400], sz[32];
        snprintf(t, sizeof t, "%s%s%s", tv_items[i].title, tv_items[i].episode[0] ? " - " : "", tv_items[i].episode);
        tt_fmt_size(tv_items[i].size, sz, sizeof sz);
        GtkTreeIter it;
        gtk_list_store_append(tv_store, &it);
        gtk_list_store_set(tv_store, &it, 0, tv_items[i].date, 1, t, 2, sz, 3, (int)(tv_items[i].secs / 60), -1);
    }
    snprintf(j->msg, sizeof j->msg, "%d recordings. Select one and press Download.", tv_n);
    gtk_label_set_text(GTK_LABEL(tv_msg), j->msg);
    g_free(j);
    return FALSE;
}
static gpointer tv_find_main(gpointer u)
{
    (void)u;
    tt_tivo t[16];
    int n = tt_tivo_discover(t, 16, 4000);
    if (n <= 0) {
        tv_say("No TiVo answered; type its address from its network settings.", NULL);
        return NULL;
    }
    char b[200];
    snprintf(b, sizeof b, "Found %s (%s) at %s", t[0].name, t[0].platform, t[0].ip);
    snprintf(tv_found_tsn, sizeof tv_found_tsn, "%s", t[0].tsn);
    tv_say(b, t[0].ip);
    return NULL;
}
static gpointer tv_key_main(gpointer p)
{
    tvjob *j = p;
    char e[300] = "", b[340];
    const char *keys[1] = {j->k};
    int rc = tt_tivo_remote_legacy(j->ip, keys, 1, 50, e, sizeof e);
    snprintf(b, sizeof b, rc ? "%s" : "Sent %s", rc ? e : j->k);
    tv_say(b, NULL);
    g_free(j);
    return NULL;
}
static gpointer tv_np_main(gpointer p)
{
    tvjob *j = p;
    char e[300];
    tt_np_item *it;
    int n;
    if (tt_tivo_nowplaying(j->ip, j->mak, &it, &n, e, sizeof e)) {
        tv_say(e, NULL);
        g_free(j);
        return NULL;
    }
    j->it = it;
    j->n = n;
    g_idle_add(tv_list_idle, j);
    return NULL;
}
static gpointer tv_dl_main(gpointer p)
{
    tvjob *j = p;
    char e[300], b[1400];
    int rc = tt_tivo_download(j->ip, j->mak, j->url, j->out, 0, e, sizeof e);
    snprintf(b, sizeof b, rc ? "%s" : "Saved %s (decrypt with: tivotool decrypt file.TiVo out.mpg --mak KEY)",
             rc ? e : j->out);
    tv_say(b, NULL);
    g_free(j);
    return NULL;
}
static gpointer tv_hmo_main(gpointer u)
{
    (void)u;
    char e[300] = "";
    if (tt_hmo_serve(tv_dir, 7288, "TiVoTool", (volatile int *)&tv_hmostop, e, sizeof e)) {
        tv_say(e, NULL);
        tv_hmoon = 0;
    }
    return NULL;
}
static tvjob *tv_mkjob(void)
{
    tvjob *j = g_new0(tvjob, 1);
    snprintf(j->ip, sizeof j->ip, "%s", gtk_entry_get_text(GTK_ENTRY(tv_ip)));
    snprintf(j->mak, sizeof j->mak, "%s", gtk_entry_get_text(GTK_ENTRY(tv_mak)));
    if (!j->mak[0] && getenv("TIVO_MAK")) snprintf(j->mak, sizeof j->mak, "%s", getenv("TIVO_MAK"));
    return j;
}
typedef struct {
    char tsn[40], msg[320];
    int rc, good;
} stjob;
static gboolean tv_st_idle(gpointer p)
{
    stjob *j = p;
    char *esc = g_markup_escape_text(j->msg, -1);
    char *mk = g_strdup_printf("<span size=\"x-large\" weight=\"bold\" foreground=\"%s\">%s</span>",
                               j->rc ? "#c0392b" : (j->good ? "#2e9e55" : "#d98a00"), esc);
    gtk_label_set_markup(GTK_LABEL(tv_st), mk);
    g_free(esc);
    g_free(mk);
    g_free(j);
    return FALSE;
}
static gpointer tv_st_main(gpointer p)
{
    stjob *j = p;
    char out[300] = "", e[300] = "";
    j->rc = tt_tivo_status(j->tsn, out, sizeof out, e, sizeof e);
    snprintf(j->msg, sizeof j->msg, "%s", j->rc ? e : out);
    j->good = !j->rc && (strcasestr(out, "Lifetime") || strcasestr(out, "Good Standing"));
    g_idle_add(tv_st_idle, j);
    return NULL;
}
static void tv_on_status(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    stjob *j = g_new0(stjob, 1);
    const char *t = gtk_entry_get_text(GTK_ENTRY(tv_tsn));
    for (size_t i = 0, k = 0; t[i] && k + 1 < sizeof j->tsn; i++)
        if (t[i] != ' ' && t[i] != '-') j->tsn[k++] = t[i];
    gtk_label_set_text(GTK_LABEL(tv_st), "Checking...");
    g_thread_unref(g_thread_new("status", tv_st_main, j));
}
static void tv_on_find(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    gtk_label_set_text(GTK_LABEL(tv_msg), "Looking for TiVos...");
    g_thread_unref(g_thread_new("find", tv_find_main, NULL));
}
static void tv_on_key(GtkWidget *w, gpointer u)
{
    (void)w;
    tvjob *j = tv_mkjob();
    if (!j->ip[0]) {
        gtk_label_set_text(GTK_LABEL(tv_msg), "Enter the TiVo's address first.");
        g_free(j);
        return;
    }
    snprintf(j->k, sizeof j->k, "%s", (const char *)u);
    g_thread_unref(g_thread_new("key", tv_key_main, j));
}
static void tv_on_np(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    tvjob *j = tv_mkjob();
    if (!j->ip[0] || !j->mak[0]) {
        gtk_label_set_text(GTK_LABEL(tv_msg), "The address and Media Access Key are needed.");
        g_free(j);
        return;
    }
    gtk_label_set_text(GTK_LABEL(tv_msg), "Fetching Now Playing...");
    g_thread_unref(g_thread_new("np", tv_np_main, j));
}
static void tv_on_dl(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    GtkTreeModel *m;
    GtkTreeIter it;
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(tv_tree));
    if (!gtk_tree_selection_get_selected(sel, &m, &it)) {
        gtk_label_set_text(GTK_LABEL(tv_msg), "Select a recording first.");
        return;
    }
    GtkTreePath *tp = gtk_tree_model_get_path(m, &it);
    int r = gtk_tree_path_get_indices(tp)[0];
    gtk_tree_path_free(tp);
    if (r < 0 || r >= tv_n) return;
    GtkWidget *d = gtk_file_chooser_dialog_new("Save recording", GTK_WINDOW(tv_win), GTK_FILE_CHOOSER_ACTION_SAVE,
                                               "Cancel", GTK_RESPONSE_CANCEL, "Save", GTK_RESPONSE_ACCEPT, NULL);
    char nm[200];
    snprintf(nm, sizeof nm, "%s.TiVo", tv_items[r].title);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d), nm);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        tvjob *j = tv_mkjob();
        char *f = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        snprintf(j->out, sizeof j->out, "%s", f);
        g_free(f);
        snprintf(j->url, sizeof j->url, "%s", tv_items[r].url);
        gtk_label_set_text(GTK_LABEL(tv_msg), "Downloading (this can take a while)...");
        g_thread_unref(g_thread_new("dl", tv_dl_main, j));
    }
    gtk_widget_destroy(d);
}
static void tv_on_hmo(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    if (tv_hmoon) {
        tv_hmostop = 1;
        tv_hmoon = 0;
        gtk_button_set_label(GTK_BUTTON(tv_hmo), "Share Folder to TiVo (HMO)...");
        gtk_label_set_text(GTK_LABEL(tv_msg), "HMO sharing stopped.");
        return;
    }
    GtkWidget *d =
        gtk_file_chooser_dialog_new("Folder to share", GTK_WINDOW(tv_win), GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
                                    "Cancel", GTK_RESPONSE_CANCEL, "Share", GTK_RESPONSE_ACCEPT, NULL);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        char *f = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        snprintf(tv_dir, sizeof tv_dir, "%s", f);
        g_free(f);
        tv_hmostop = 0;
        tv_hmoon = 1;
        gtk_button_set_label(GTK_BUTTON(tv_hmo), "Stop Sharing");
        gtk_label_set_text(GTK_LABEL(tv_msg),
                           "Sharing on port 7288; see Now Playing > Music, Photos & More on the TiVo.");
        g_thread_unref(g_thread_new("hmo", tv_hmo_main, NULL));
    }
    gtk_widget_destroy(d);
}
static void free_pixels(guchar *p, gpointer d)
{
    (void)d;
    free(p);
}
static void on_tivo(GtkWidget *w, gpointer u)
{
    (void)w;
    (void)u;
    if (tv_win) {
        gtk_window_present(GTK_WINDOW(tv_win));
        return;
    }
    tv_win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(tv_win), "TiVo");
    gtk_window_set_default_size(GTK_WINDOW(tv_win), 1030, 640);
    g_signal_connect(tv_win, "delete-event", G_CALLBACK(gtk_widget_hide_on_delete), NULL);
    GtkWidget *vb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6), *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(vb), 8);
    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(outer), 8);
    GtkWidget *nb = gtk_notebook_new();
    gtk_container_add(GTK_CONTAINER(tv_win), nb);
    gtk_notebook_append_page(GTK_NOTEBOOK(nb), outer, gtk_label_new("Remote & Recordings"));
    /* Account Status tab: a TiVo's service state from account.tivodatabase.com, looked up by its TSN */
    GtkWidget *sp = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10), *srow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(sp), 24);
    gtk_box_pack_start(GTK_BOX(sp),
                       gtk_label_new("TiVo service number (TSN), from the sticker at the back of the TiVo:"), FALSE,
                       FALSE, 0);
    gtk_label_set_xalign(GTK_LABEL(gtk_container_get_children(GTK_CONTAINER(sp))->data), 0);
    tv_tsn = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(tv_tsn), "TSN, e.g. 6500...");
    gtk_widget_set_size_request(tv_tsn, 300, -1);
    GtkWidget *sfind = gtk_button_new_with_label("Find TiVos"), *scheck = gtk_button_new_with_label("Check Status");
    g_signal_connect(sfind, "clicked", G_CALLBACK(tv_on_find), NULL);
    g_signal_connect(scheck, "clicked", G_CALLBACK(tv_on_status), NULL);
    gtk_box_pack_start(GTK_BOX(srow), tv_tsn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(srow), sfind, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(srow), scheck, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sp), srow, FALSE, FALSE, 0);
    tv_st = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(tv_st), 0);
    gtk_box_pack_start(GTK_BOX(sp), tv_st, FALSE, FALSE, 16);
    GtkWidget *note = gtk_label_new(
        "Only the TSN is sent, to account.tivodatabase.com. Find TiVos fills it in for a TiVo on your network. A TiVo with lifetime service is the one you want; \"Never Set Up\" or an inactive state means the TiVo has no subscription.");
    gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
    gtk_label_set_xalign(GTK_LABEL(note), 0);
    gtk_box_pack_start(GTK_BOX(sp), note, FALSE, FALSE, 0);
    gtk_notebook_append_page(GTK_NOTEBOOK(nb), sp, gtk_label_new("Account Status"));
    /* the remote: a dark body with the buttons from remote_layout.h, coloured with CSS */
    GtkWidget *fx = gtk_fixed_new();
    gtk_widget_set_size_request(fx, REMOTE_W, REMOTE_H);
    GtkWidget *eb = gtk_event_box_new();
    gtk_widget_set_name(eb, "remotebody");
    gtk_container_add(GTK_CONTAINER(eb), fx);
    GString *css = g_string_new(
        "#remotebody { background: #16202b; border-radius: 40px; } #remotebody button { border-radius: 8px; border: none; box-shadow: none; text-shadow: none; padding: 0; font-weight: bold; font-size: 11px; }\n");
    for (int i = 0; i < 8; i++)
        g_string_append_printf(
            css,
            "#remotebody button.rs%d { background: #%06x; color: #%06x; } #remotebody button.rs%d:active { background: #%06x; }\n",
            i, REMOTE_FILL[i], REMOTE_TEXT[i], i, (REMOTE_FILL[i] >> 1) & 0x7f7f7f);
    g_string_append(
        css,
        "#remotebody button.rs6, #remotebody button.rs7 { border-radius: 26px; font-size: 14px; } #remotebody button.rs1 { border-radius: 12px; }\n");
    GtkCssProvider *cp = gtk_css_provider_new();
    gtk_css_provider_load_from_data(cp, css->str, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(cp),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_string_free(css, TRUE);
    for (int i = 0; i < REMOTE_N; i++) {
        GtkWidget *b = gtk_button_new_with_label(REMOTE[i].label);
        int px = REMOTE[i].h >= 40 ? 28 : 20;
        uint8_t *rgba = remote_icon(REMOTE[i].key, px, REMOTE_TEXT[REMOTE[i].style]);
        if (rgba) { /* icon-only button; the label becomes the tooltip */
            GdkPixbuf *pb = gdk_pixbuf_new_from_data(rgba, GDK_COLORSPACE_RGB, TRUE, 8, px, px, px * 4,
                                                     (GdkPixbufDestroyNotify)free_pixels, NULL);
            GtkWidget *im = gtk_image_new_from_pixbuf(pb);
            g_object_unref(pb);
            gtk_button_set_label(GTK_BUTTON(b), "");
            gtk_button_set_image(GTK_BUTTON(b), im);
            gtk_button_set_always_show_image(GTK_BUTTON(b), TRUE);
            gtk_widget_set_tooltip_text(b, REMOTE[i].label);
        }
        char cls[8];
        snprintf(cls, sizeof cls, "rs%d", REMOTE[i].style);
        gtk_style_context_add_class(gtk_widget_get_style_context(b), cls);
        gtk_widget_set_size_request(b, REMOTE[i].w, REMOTE[i].h);
        gtk_widget_set_can_focus(b, FALSE);
        g_signal_connect(b, "clicked", G_CALLBACK(tv_on_key), (gpointer)REMOTE[i].key);
        gtk_fixed_put(GTK_FIXED(fx), b, REMOTE[i].x, REMOTE[i].y);
    }
    gtk_box_pack_start(GTK_BOX(outer), eb, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(outer), vb, TRUE, TRUE, 0);
    tv_ip = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(tv_ip), "TiVo address");
    tv_mak = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(tv_mak), "Media Access Key");
    gtk_box_pack_start(GTK_BOX(top), tv_ip, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(top), tv_mak, TRUE, TRUE, 0);
    struct {
        const char *t;
        GCallback cb;
    } tb[] = {{"Find TiVos", G_CALLBACK(tv_on_find)},
              {"Now Playing", G_CALLBACK(tv_on_np)},
              {"Download", G_CALLBACK(tv_on_dl)}};
    for (int i = 0; i < 3; i++) {
        GtkWidget *b = gtk_button_new_with_label(tb[i].t);
        g_signal_connect(b, "clicked", tb[i].cb, NULL);
        gtk_box_pack_start(GTK_BOX(top), b, FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(vb), top, FALSE, FALSE, 0);
    tv_store = gtk_list_store_new(4, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_INT);
    tv_tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(tv_store));
    const char *ct[] = {"Recorded", "Title", "Size", "Min"};
    for (int i = 0; i < 4; i++)
        gtk_tree_view_append_column(GTK_TREE_VIEW(tv_tree), gtk_tree_view_column_new_with_attributes(
                                                                ct[i], gtk_cell_renderer_text_new(), "text", i, NULL));
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(sw), tv_tree);
    gtk_box_pack_start(GTK_BOX(vb), sw, TRUE, TRUE, 0);
    tv_hmo = gtk_button_new_with_label("Share Folder to TiVo (HMO)...");
    g_signal_connect(tv_hmo, "clicked", G_CALLBACK(tv_on_hmo), NULL);
    gtk_box_pack_start(GTK_BOX(vb), tv_hmo, FALSE, FALSE, 0);
    tv_msg = gtk_label_new(
        "Enter the TiVo's address (or Find TiVos). The Media Access Key is in Settings > Account & System Info.");
    gtk_label_set_xalign(GTK_LABEL(tv_msg), 0);
    gtk_box_pack_start(GTK_BOX(vb), tv_msg, FALSE, FALSE, 0);
    gtk_widget_show_all(tv_win);
}

static void on_activate(GtkApplication *app, gpointer u)
{
    (void)u;
    g_win = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(g_win), "TiVoTool");
    gtk_window_set_default_size(GTK_WINDOW(g_win), 960, 640);
    GtkWidget *vb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_add(GTK_CONTAINER(g_win), vb);

    GtkWidget *mb = gtk_menu_bar_new(), *fm = gtk_menu_new(), *om = gtk_menu_new(), *hm = gtk_menu_new();
    struct {
        GtkWidget *menu;
        const char *t;
        GCallback cb;
        int check;
    } mi[] = {{fm, "Open Image...", G_CALLBACK(on_open), 0},
              {fm, "Open Drive...", G_CALLBACK(on_open_drive), 0},
              {fm, "Image Information", G_CALLBACK(on_info), 0},
              {fm, "Extract Selected...", G_CALLBACK(on_extract), 0},
              {fm, "Extract All...", G_CALLBACK(on_extract_all), 0},
              {fm, "Back Up...", G_CALLBACK(on_backup), 0},
              {fm, "Restore...", G_CALLBACK(on_restore), 0},
              {fm, "TiVo Remote and Recordings...", G_CALLBACK(on_tivo), 0},
              {om, "Sound Effects", G_CALLBACK(on_sound), 1},
              {om, "Discord Presence", G_CALLBACK(on_discord), 1},
              {hm, "About TiVoTool", G_CALLBACK(on_about), 0}};
    for (unsigned i = 0; i < sizeof mi / sizeof *mi; i++) {
        GtkWidget *it =
            mi[i].check ? gtk_check_menu_item_new_with_label(mi[i].t) : gtk_menu_item_new_with_label(mi[i].t);
        g_signal_connect(it, mi[i].check ? "toggled" : "activate", mi[i].cb, NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(mi[i].menu), it);
    }
    const char *names[] = {"File", "Options", "Help"};
    GtkWidget *menus[] = {fm, om, hm};
    for (int i = 0; i < 3; i++) {
        GtkWidget *top = gtk_menu_item_new_with_label(names[i]);
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(top), menus[i]);
        gtk_menu_shell_append(GTK_MENU_SHELL(mb), top);
    }
    gtk_box_pack_start(GTK_BOX(vb), mb, FALSE, FALSE, 0);

    GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_start(tb, 8);
    btn(tb, "Open Image...", G_CALLBACK(on_open));
    btn(tb, "Open Drive...", G_CALLBACK(on_open_drive));
    btn(tb, "Extract...", G_CALLBACK(on_extract));
    btn(tb, "View Recording", G_CALLBACK(on_view));
    btn(tb, "Back Up...", G_CALLBACK(on_backup));
    btn(tb, "Restore...", G_CALLBACK(on_restore));
    btn(tb, "Share", G_CALLBACK(on_share));
    btn(tb, "Info", G_CALLBACK(on_info));
    gtk_box_pack_start(GTK_BOX(vb), tb, FALSE, FALSE, 0);

    g_store = gtk_tree_store_new(C_N, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN);
    g_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(g_store));
    const char *cn[] = {"Name", "Size"};
    for (int i = 0; i < 2; i++) {
        GtkTreeViewColumn *c =
            gtk_tree_view_column_new_with_attributes(cn[i], gtk_cell_renderer_text_new(), "text", i, NULL);
        gtk_tree_view_column_set_resizable(c, TRUE);
        if (i == 0) gtk_tree_view_column_set_min_width(c, 520);
        gtk_tree_view_append_column(GTK_TREE_VIEW(g_view), c);
    }
    g_signal_connect(g_view, "test-expand-row", G_CALLBACK(on_expand), NULL);
    g_signal_connect(g_view, "button-press-event", G_CALLBACK(on_view_click), NULL);
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(sw), g_view);
    gtk_box_pack_start(GTK_BOX(vb), sw, TRUE, TRUE, 0);

    GtkWidget *sb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    g_status = gtk_label_new("Open a TiVo image, VHD, zip or .tbk/.bak backup (File > Open Image).");
    gtk_label_set_xalign(GTK_LABEL(g_status), 0);
    gtk_widget_set_margin_start(g_status, 8);
    gtk_box_pack_start(GTK_BOX(sb), g_status, TRUE, TRUE, 0);
    g_bar = gtk_progress_bar_new();
    gtk_widget_set_size_request(g_bar, 220, -1);
    gtk_box_pack_start(GTK_BOX(sb), g_bar, FALSE, FALSE, 0);
    g_cancel = gtk_button_new_with_label("Cancel");
    g_signal_connect(g_cancel, "clicked", G_CALLBACK(on_cancel), NULL);
    gtk_box_pack_start(GTK_BOX(sb), g_cancel, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(vb), sb, FALSE, FALSE, 4);

    gtk_widget_show_all(g_win);
    gtk_widget_hide(g_bar);
    gtk_widget_hide(g_cancel);
    tt_sfx_enable(0); /* off by default */
}

static void on_open_files(GApplication *app, GFile **files, int n, const char *hint, gpointer u)
{
    (void)hint;
    (void)u;
    g_application_activate(app);
    if (n > 0) {
        char *p = g_file_get_path(files[0]);
        if (p) {
            open_path(p);
            g_free(p);
        }
    }
}

int main(int argc, char **argv)
{
    tt_elevate_drives = 1;
    GtkApplication *app = gtk_application_new("com.quatric.TiVoTool", G_APPLICATION_HANDLES_OPEN);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(app, "open", G_CALLBACK(on_open_files), NULL);
    int rc = g_application_run(G_APPLICATION(app), argc, argv);
    g_stop = 1;
    if (g_img) tt_image_close(g_img);
    g_object_unref(app);
    return rc;
}
