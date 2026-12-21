/* TiVoTool for macOS (AppKit). Browse images, back up, restore, serve, open recordings. */
#import <Cocoa/Cocoa.h>
#include "tt.h"
#include "updater.h"

#include <pthread.h>

static NSString *childPath_(NSString *parent, NSString *name) { return [parent isEqualToString:@"/"] ? [@"/" stringByAppendingString:name] : [NSString stringWithFormat:@"%@/%@", parent, name]; }

@interface TTNode : NSObject {
@public
    NSString *name, *path;
    BOOL isDir, loaded;
    uint64_t size;
    uint32_t mtime;
    NSMutableArray *kids;
}
@end
@implementation TTNode
@end

@interface TTApp : NSObject <NSApplicationDelegate, NSOutlineViewDataSource, NSOutlineViewDelegate, NSMenuDelegate> {
    NSWindow *win;
    NSOutlineView *outline;
    NSTextField *status;
    NSProgressIndicator *bar;
    NSButton *cancelBtn;
    TTNode *root;
    tt_image *img;
    volatile int cancel;
    volatile int serving;
    volatile int busy;
    NSString *serveURL;
}
@end

static void progress_cb(void *ud, uint64_t done, uint64_t total);
static volatile int g_serve_stop;
void tt_mac_tivo_show(void);

@implementation TTApp

- (NSString *)sizeString:(uint64_t)n
{
    char b[32];
    tt_fmt_size(n, b, sizeof b);
    return [NSString stringWithUTF8String:b];
}

- (void)setStatus:(NSString *)s
{
    [status setStringValue:s];
}

- (void)alert:(NSString *)title text:(NSString *)t
{
    NSAlert *a = [[NSAlert alloc] init];
    [a setMessageText:title];
    [a setInformativeText:t];
    [a runModal];
}

/* ---------------------------------------------------------------- tree */
- (void)loadKids:(TTNode *)n
{
    if (n->loaded) return;
    n->loaded = YES;
    n->kids = [NSMutableArray array];
    if (!img) return;
    tt_dirent *d;
    int cnt;
    if (img->root->readdir(img->root, [n->path UTF8String], &d, &cnt)) return;
    for (int i = 0; i < cnt; i++) {
        TTNode *k = [[TTNode alloc] init];
        k->name = [NSString stringWithUTF8String:d[i].name];
        k->path = [n->path isEqualToString:@"/"] ? [@"/" stringByAppendingString:k->name] : [NSString stringWithFormat:@"%@/%@", n->path, k->name];
        k->isDir = d[i].is_dir;
        k->size = d[i].size;
        k->mtime = d[i].mtime;
        [n->kids addObject:k];
    }
    tt_dirents_free(d);
}

- (NSInteger)outlineView:(NSOutlineView *)ov numberOfChildrenOfItem:(id)item
{
    TTNode *n = item ? item : root;
    if (!n) return 0;
    if (!n->isDir) return 0;
    [self loadKids:n];
    return (NSInteger)[n->kids count];
}
- (id)outlineView:(NSOutlineView *)ov child:(NSInteger)i ofItem:(id)item
{
    TTNode *n = item ? item : root;
    [self loadKids:n];
    return [n->kids objectAtIndex:(NSUInteger)i];
}
- (BOOL)outlineView:(NSOutlineView *)ov isItemExpandable:(id)item { return ((TTNode *)item)->isDir; }
- (id)outlineView:(NSOutlineView *)ov objectValueForTableColumn:(NSTableColumn *)c byItem:(id)item
{
    TTNode *n = item;
    NSString *ident = [c identifier];
    if ([ident isEqualToString:@"name"]) return n->name;
    if ([ident isEqualToString:@"size"]) return n->isDir ? @"" : [self sizeString:n->size];
    if ([ident isEqualToString:@"date"]) {
        if (!n->mtime) return @"";
        NSDateFormatter *f = [[NSDateFormatter alloc] init];
        [f setDateFormat:@"yyyy-MM-dd HH:mm"];
        return [f stringFromDate:[NSDate dateWithTimeIntervalSince1970:n->mtime]];
    }
    return n->isDir ? @"Folder" : @"File";
}

/* ---------------------------------------------------------------- image */
- (void)openPath:(NSString *)p
{
    char err[256] = "";
    tt_image *ni = tt_image_open([p fileSystemRepresentation], NULL, err, sizeof err);
    if (!ni) {
        tt_sfx(TT_SFX_ERROR);
        [self alert:@"Cannot open image" text:[NSString stringWithUTF8String:err]];
        return;
    }
    if (img) tt_image_close(img);
    img = ni;
    root = [[TTNode alloc] init];
    root->name = [p lastPathComponent];
    root->path = @"/";
    root->isDir = YES;
    [outline reloadData];
    [win setTitle:[NSString stringWithFormat:@"TiVoTool - %@", [p lastPathComponent]]];
    [self setStatus:[NSString stringWithUTF8String:img->info]];
    tt_sfx(TT_SFX_OPEN);
    tt_discord_presence("Browsing a TiVo image", img->fmt);
}

/* Open Drive...: browse a plugged-in drive directly; macOS asks for the password */
- (void)openDrive:(id)s
{
    if (busy) return;
    tt_drive dr[32];
    int n = tt_list_drives(dr, 32);
    if (!n) { [self alert:@"No drives found" text:@"Plug the TiVo drive in (by USB, for example) and try again. Drives with mounted volumes are not listed."]; return; }
    NSPopUpButton *pop = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 380, 26) pullsDown:NO];
    for (int i = 0; i < n; i++) {
        char sz[32];
        tt_fmt_size(dr[i].size, sz, sizeof sz);
        [pop addItemWithTitle:[NSString stringWithFormat:@"%s - %s%s%s", dr[i].path, sz, dr[i].name[0] ? " - " : "", dr[i].name]];
    }
    NSAlert *a = [[NSAlert alloc] init];
    [a setMessageText:@"Open a TiVo drive"];
    [a setInformativeText:@"Browse and extract without changing anything. Writing asks again first."];
    [a setAccessoryView:pop];
    [a addButtonWithTitle:@"Open"];
    [a addButtonWithTitle:@"Cancel"];
    if ([a runModal] != NSAlertFirstButtonReturn) return;
    [self openPath:[NSString stringWithUTF8String:dr[[pop indexOfSelectedItem]].path]];
}
- (void)openImage:(id)s
{
    NSOpenPanel *op = [NSOpenPanel openPanel];
    [op setMessage:@"Choose a TiVo disk image, VHD, zip or .tbk/.bak backup"];
    if ([op runModal] == NSFileHandlingPanelOKButton) [self openPath:[[op URL] path]];
}

- (void)showInfo:(id)s
{
    if (!img) return;
    NSMutableString *t = [NSMutableString stringWithFormat:@"%s\n%s\n%s%s\n", img->path, img->info, img->osver, img->osver[0] ? "\n" : ""];
    tt_disk *d = img->disk ? img->disk : (img->bak ? tt_bak_disk(img->bak) : NULL);
    if (d)
        for (int i = 0; i < d->nparts; i++) {
            char sz[32];
            tt_fmt_size(d->parts[i].sectors * 512, sz, sizeof sz);
            [t appendFormat:@"%2d  %-26s %-18s %@  %s\n", d->parts[i].num, d->parts[i].name, d->parts[i].type, [NSString stringWithUTF8String:sz], tt_part_kind(&d->parts[i])];
        }
    NSScrollView *sv = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 560, 260)];
    NSTextView *tv = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 560, 260)];
    [tv setEditable:NO];
    [tv setFont:[NSFont userFixedPitchFontOfSize:11]];
    [tv setString:t];
    [sv setDocumentView:tv];
    [sv setHasVerticalScroller:YES];
    NSAlert *a = [[NSAlert alloc] init];
    [a setMessageText:@"Image information"];
    [a setAccessoryView:sv];
    [a runModal];
}

/* ------------------------------------------------------------ extraction */
- (void)begin:(NSString *)what
{
    busy = 1;
    cancel = 0;
    [self setStatus:what];
    [bar setDoubleValue:0];
    [bar setHidden:NO];
    [cancelBtn setEnabled:YES];
    [cancelBtn setHidden:NO];
}
- (void)end:(NSString *)msg ok:(BOOL)ok
{
    busy = 0;
    [bar setHidden:YES];
    [cancelBtn setHidden:YES];
    [self setStatus:msg];
    tt_sfx(ok ? TT_SFX_DONE : TT_SFX_ERROR);
    if (ok) tt_discord_webhook("TiVoTool: a job finished");
}
- (void)cancelJob:(id)s
{
    cancel = 1;
    g_serve_stop = 1;
    [cancelBtn setEnabled:NO];
    [self setStatus:@"Cancelling... (a drive that is slow to answer can take a moment)"];
}
- (void)setProgress:(NSNumber *)n { [bar setDoubleValue:[n doubleValue]]; }

- (int)copyOut:(NSString *)path to:(NSString *)dest size:(uint64_t)sz
{
    FILE *f = fopen([dest fileSystemRepresentation], "wb");
    if (!f) return -1;
    uint8_t *buf = malloc(1 << 20);
    uint64_t off = 0;
    int rc = 0;
    while (!cancel) {
        int64_t r = img->root->read(img->root, [path UTF8String], off, buf, 1 << 20);
        if (r < 0) { rc = -1; break; }
        if (r == 0) break;
        if (fwrite(buf, 1, (size_t)r, f) != (size_t)r) { rc = -1; break; }
        off += (uint64_t)r;
        double p = sz ? 100.0 * (double)off / (double)sz : 0;
        dispatch_async(dispatch_get_main_queue(), ^{ [self setProgress:[NSNumber numberWithDouble:p]]; });
    }
    free(buf);
    fclose(f);
    return cancel ? -2 : rc;
}

/* A recording stored as a .TiVo container (MAK-encrypted) starts with "TiVo"; ask once per extraction before copying one out */
static int g_enc_answer; /* 0 not asked yet, 1 extract encrypted ones, -1 skip them */
- (BOOL)isEncryptedRecording:(NSString *)path
{
    uint8_t h[4];
    return img->root->read(img->root, [path UTF8String], 0, h, 4) == 4 && !memcmp(h, "TiVo", 4);
}
- (BOOL)confirmEncrypted
{
    if (!g_enc_answer) {
        dispatch_sync(dispatch_get_main_queue(), ^{
            NSAlert *a = [[NSAlert alloc] init];
            [a setMessageText:@"The recording is encrypted, are you sure you want to extract it?"];
            [a addButtonWithTitle:@"Extract"];
            [a addButtonWithTitle:@"Skip"];
            g_enc_answer = [a runModal] == NSAlertFirstButtonReturn ? 1 : -1;
        });
    }
    return g_enc_answer > 0;
}
- (int)copyTree:(TTNode *)n to:(NSString *)dest
{
    if (!n->isDir) {
        if ([self isEncryptedRecording:n->path] && ![self confirmEncrypted]) return 0;
        return [self copyOut:n->path to:dest size:n->size];
    }
    [[NSFileManager defaultManager] createDirectoryAtPath:dest withIntermediateDirectories:YES attributes:nil error:nil];
    tt_dirent *d;
    int cnt;
    if (img->root->readdir(img->root, [n->path UTF8String], &d, &cnt)) return -1;
    int rc = 0;
    for (int i = 0; i < cnt && !cancel; i++) {
        TTNode *k = [[TTNode alloc] init];
        k->name = [NSString stringWithUTF8String:d[i].name];
        k->path = [n->path isEqualToString:@"/"] ? [@"/" stringByAppendingString:k->name] : [NSString stringWithFormat:@"%@/%@", n->path, k->name];
        k->isDir = d[i].is_dir;
        k->size = d[i].size;
        if ([self copyTree:k to:[dest stringByAppendingPathComponent:k->name]]) rc = -1;
    }
    tt_dirents_free(d);
    return rc;
}

- (TTNode *)selected
{
    NSInteger r = [outline selectedRow];
    return r < 0 ? nil : [outline itemAtRow:r];
}

- (void)extract:(id)s
{
    TTNode *n = [self selected];
    if (!img || !n || busy) return;
    NSOpenPanel *op = [NSOpenPanel openPanel];
    [op setCanChooseFiles:NO];
    [op setCanChooseDirectories:YES];
    [op setCanCreateDirectories:YES];
    [op setPrompt:@"Extract Here"];
    if ([op runModal] != NSFileHandlingPanelOKButton) return;
    NSString *dest = [[[op URL] path] stringByAppendingPathComponent:n->name];
    g_enc_answer = 0;
    [self begin:[NSString stringWithFormat:@"Extracting %@...", n->name]];
    dispatch_async(dispatch_get_global_queue(0, 0), ^{
        int rc = [self copyTree:n to:dest];
        dispatch_async(dispatch_get_main_queue(), ^{
            [self end:rc == 0 ? @"Extracted." : (rc == -2 ? @"Cancelled." : @"Extraction had errors.") ok:rc == 0];
        });
    });
}

/* Extract All: the whole volume into a folder you pick */
- (void)extractAll:(id)s
{
    if (!img || !root || busy) return;
    NSOpenPanel *op = [NSOpenPanel openPanel];
    [op setCanChooseFiles:NO];
    [op setCanChooseDirectories:YES];
    [op setCanCreateDirectories:YES];
    [op setPrompt:@"Extract All Here"];
    if ([op runModal] != NSFileHandlingPanelOKButton) return;
    NSString *dest = [[op URL] path];
    TTNode *r = root;
    g_enc_answer = 0;
    [self begin:@"Extracting everything..."];
    dispatch_async(dispatch_get_global_queue(0, 0), ^{
        int rc = [self copyTree:r to:dest];
        dispatch_async(dispatch_get_main_queue(), ^{
            [self end:rc == 0 ? @"Extracted everything." : (rc == -2 ? @"Cancelled." : @"Extraction had errors.") ok:rc == 0];
        });
    });
}
/* Write File to MFS...: edit an MFS file in place (see tt_edit_file). Warns first; the box remembers "don't tell me again". */
- (void)replaceFile:(id)s
{
    TTNode *n = [self selected];
    if (!img || busy) return;
    /* a file selected: replace it; a folder (or nothing) selected: make a new file in it */
    BOOL create = !n || n->isDir;
    NSString *dirp = n ? n->path : @"/";
    if (create && [dirp isEqualToString:@"/"]) { [self alert:@"Pick a folder" text:@"Select a folder inside MFS or a Linux partition (or a file to replace) first."]; return; }
    char pv[16] = "";
    if (!(tt_pref_get("edit_warning", pv, sizeof pv) && !strcmp(pv, "off"))) {
        NSAlert *a = [[NSAlert alloc] init];
        [a setMessageText:create ? @"Create a new file in this image? (experimental)" : @"Edit this image?"];
        [a setInformativeText:create ? [NSString stringWithFormat:@"%s\n\nNew files on MFS are limited to 452 bytes. New files have not been tried on a TiVo. Back up the drive first.", TT_EDIT_WARNING] : [NSString stringWithUTF8String:TT_EDIT_WARNING]];
        [a addButtonWithTitle:@"Edit"];
        [a addButtonWithTitle:@"Cancel"];
        [a setShowsSuppressionButton:YES];
        [[a suppressionButton] setTitle:@"Don't tell me this again"];
        NSInteger r = [a runModal];
        if ([[a suppressionButton] state] == NSOnState && r == NSAlertFirstButtonReturn) tt_pref_set("edit_warning", "off");
        if (r != NSAlertFirstButtonReturn) return;
    }
    if (tt_is_drive_path(img->path)) {
        NSAlert *w = [[NSAlert alloc] init];
        [w setMessageText:@"Write to this drive?"];
        [w setInformativeText:[NSString stringWithUTF8String:TT_DRIVE_WARNING]];
        [w addButtonWithTitle:@"Cancel"]; /* the default */
        [w addButtonWithTitle:@"Write to Drive"];
        if ([w runModal] != NSAlertSecondButtonReturn) return;
    }
    NSOpenPanel *op = [NSOpenPanel openPanel];
    [op setPrompt:create ? @"Create From This File" : @"Replace With This File"];
    if ([op runModal] != NSFileHandlingPanelOKButton) return;
    NSData *d = [NSData dataWithContentsOfFile:[[op URL] path]];
    if (!d) { [self alert:@"Cannot read the file" text:[[op URL] path]]; return; }
    NSString *newName = [[[op URL] path] lastPathComponent];
    NSString *image = [NSString stringWithUTF8String:img->path], *mp = create ? childPath_(dirp, newName) : n->path;
    if (create && [mp hasPrefix:@"/MFS"] && [d length] > 452) { [self alert:@"File too big" text:@"New files can hold at most 452 bytes for now."]; return; }
    char err[300] = "", done[1100] = "";
    tt_image_close(img); img = NULL; root = nil; [outline reloadData];
    int rc = create ? tt_create_file([image fileSystemRepresentation], [mp UTF8String], [d bytes], [d length], NULL, done, sizeof done, err, sizeof err)
                    : tt_edit_file([image fileSystemRepresentation], [mp UTF8String], [d bytes], [d length], NULL, done, sizeof done, err, sizeof err);
    if (rc) { tt_sfx(TT_SFX_ERROR); [self alert:create ? @"Create failed" : @"Edit failed" text:[NSString stringWithUTF8String:err]]; [self openPath:image]; return; }
    [self openPath:[NSString stringWithUTF8String:done]];
    if (tt_last_undo()[0]) [self alert:@"Written to the drive" text:[NSString stringWithFormat:@"The old contents are saved in %s", tt_last_undo()]];
    [self setStatus:[NSString stringWithFormat:@"%@ %@ (%lu bytes) in %s", create ? @"Created" : @"Replaced", create ? newName : n->name, (unsigned long)[d length], done]];
}
/* right-click menu: the row under the pointer becomes the selection first */
- (void)menuNeedsUpdate:(NSMenu *)m
{
    NSInteger r = [outline clickedRow];
    if (r >= 0) [outline selectRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)r] byExtendingSelection:NO];
}
- (void)viewSelected:(id)s
{
    TTNode *n = [self selected];
    if (!img || !n || n->isDir || busy) return;
    const char *home = getenv("TIVOTOOL_HOME");
    NSString *dir = home ? [NSString stringWithFormat:@"%s/cache", home] : [NSHomeDirectory() stringByAppendingPathComponent:@".tivotool/cache"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    NSString *out = [dir stringByAppendingPathComponent:n->name];
    [self begin:@"Preparing recording..."];
    dispatch_async(dispatch_get_global_queue(0, 0), ^{
        int rc = [self copyOut:n->path to:out size:n->size];
        char err[256] = "";
        if (rc == 0) {
            [self setStatusAsync:@"Opening in mobipeg (downloaded on first use)..."];
            if (tt_mobipeg_open([out fileSystemRepresentation], err, sizeof err)) rc = -1;
        }
        NSString *emsg = [NSString stringWithUTF8String:err];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (rc == -1 && [emsg length]) [self alert:@"Cannot open in mobipeg" text:emsg];
            [self end:rc == 0 ? @"Opened in mobipeg." : (rc == -2 ? @"Cancelled." : @"Could not open the recording.") ok:rc == 0];
        });
    });
}
- (void)setStatusAsync:(NSString *)t { dispatch_async(dispatch_get_main_queue(), ^{ [self setStatus:t]; }); }

/* ------------------------------------------------------- backup / restore */
- (NSString *)askPath:(NSString *)title msg:(NSString *)msg field:(NSString *)initial
{
    NSAlert *a = [[NSAlert alloc] init];
    [a setMessageText:title];
    [a setInformativeText:msg];
    NSTextField *tf = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 420, 24)];
    [tf setStringValue:initial ? initial : @""];
    [a setAccessoryView:tf];
    [a addButtonWithTitle:@"Continue"];
    [a addButtonWithTitle:@"Choose File..."];
    [a addButtonWithTitle:@"Cancel"];
    NSInteger r = [a runModal];
    if (r == NSAlertSecondButtonReturn) {
        NSOpenPanel *op = [NSOpenPanel openPanel];
        return [op runModal] == NSFileHandlingPanelOKButton ? [[op URL] path] : nil;
    }
    return r == NSAlertFirstButtonReturn ? [tf stringValue] : nil;
}

- (void)runCopy:(BOOL)restore src:(NSString *)src dst:(NSString *)dst fmt:(int)fmt swab:(int)swab force:(int)force trunc:(int)trunc
{
    [self begin:restore ? @"Restoring..." : @"Backing up..."];
    dispatch_async(dispatch_get_global_queue(0, 0), ^{
        tt_copy_opts o;
        memset(&o, 0, sizeof o);
        o.fmt = (tt_outfmt)fmt;
        o.swab_out = swab;
        o.force = force;
        o.level = 6;
        o.truncate = trunc;
        o.progress = progress_cb;
        o.ud = (__bridge void *)self;
        o.cancel = &cancel;
        char err[256] = "";
        int rc;
        if (tt_priv_needed([src fileSystemRepresentation], [dst fileSystemRepresentation]))   /* a raw drive: ask for the administrator's password */
            rc = tt_priv_copy(restore, [src fileSystemRepresentation], [dst fileSystemRepresentation], fmt, trunc, &cancel, progress_cb, (__bridge void *)self, err, sizeof err);
        else
            rc = restore ? tt_restore([src fileSystemRepresentation], [dst fileSystemRepresentation], &o, err, sizeof err)
                         : tt_backup([src fileSystemRepresentation], [dst fileSystemRepresentation], &o, err, sizeof err);
        if (rc == -1 && !strcmp(err, "cancelled")) rc = -2;
        NSString *emsg = [NSString stringWithUTF8String:err];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (rc == -1) [self alert:restore ? @"Restore failed" : @"Backup failed" text:emsg];
            [self end:rc == -2 ? @"Cancelled." : (rc ? @"Failed." : (restore ? @"Restore complete." : @"Backup complete.")) ok:rc == 0];
        });
    });
}

/* drive picker: the whole drives found, or a file chosen with a panel. save: the file is to be written. */
- (NSString *)pickDrive:(NSString *)title msg:(NSString *)msg button:(NSString *)btn save:(BOOL)save
{
    tt_drive dr[32];
    int n = tt_list_drives(dr, 32);
    NSAlert *a = [[NSAlert alloc] init];
    [a setMessageText:title];
    [a setInformativeText:msg];
    NSPopUpButton *pop = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 420, 26) pullsDown:NO];
    for (int i = 0; i < n; i++) {
        char sz[32] = "size unknown (needs permission)";
        if (dr[i].size) tt_fmt_size(dr[i].size, sz, sizeof sz);
        [pop addItemWithTitle:[NSString stringWithFormat:@"%s - %s%s%s", dr[i].path, sz, dr[i].name[0] ? " - " : "", dr[i].name]];
    }
    [pop addItemWithTitle:save ? @"A file to write..." : @"An image file..."];
    if (!n) [pop selectItemAtIndex:0];
    [a setAccessoryView:pop];
    [a addButtonWithTitle:btn];
    [a addButtonWithTitle:@"Cancel"];
    if ([a runModal] != NSAlertFirstButtonReturn) return nil;
    NSInteger i = [pop indexOfSelectedItem];
    if (i < n) return [NSString stringWithUTF8String:dr[i].path];
    if (save) {
        NSSavePanel *sp = [NSSavePanel savePanel];
        [sp setNameFieldStringValue:@"tivo-restore.img"];
        return [sp runModal] == NSFileHandlingPanelOKButton ? [[sp URL] path] : nil;
    }
    NSOpenPanel *op = [NSOpenPanel openPanel];
    return [op runModal] == NSFileHandlingPanelOKButton ? [[op URL] path] : nil;
}

- (void)backup:(id)s
{
    if (busy) return;
    NSString *src = [self pickDrive:@"Back up" msg:@"Choose the TiVo drive to back up, or an image file. Drives need permission to read; run TiVoTool as an administrator if the size shows as unknown." button:@"Choose Destination..." save:NO];
    if (!src) return;
    NSSavePanel *sp = [NSSavePanel savePanel];
    NSView *acc = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 440, 62)];
    NSPopUpButton *pop = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 32, 260, 26) pullsDown:NO];
    [pop addItemsWithTitles:@[ @"Raw image (.img)", @"Virtual hard disk (.vhd)", @"mfstools backup (.tbk, compressed)" ]];
    NSButton *trunc = [[NSButton alloc] initWithFrame:NSMakeRect(0, 4, 440, 22)];
    [trunc setButtonType:NSSwitchButton];
    [trunc setTitle:@"Truncated: stop after the last used data (raw image only, smaller file)"];
    [acc addSubview:pop];
    [acc addSubview:trunc];
    [sp setAccessoryView:acc];
    [sp setNameFieldStringValue:@"tivo-backup.img"];
    if ([sp runModal] != NSFileHandlingPanelOKButton) return;
    NSInteger sel = [pop indexOfSelectedItem];
    NSString *dst = [[sp URL] path];
    NSString *ext = sel == 1 ? @"vhd" : sel == 2 ? @"tbk" : nil;
    if (ext && ![[dst pathExtension] isEqualToString:ext]) dst = [[dst stringByDeletingPathExtension] stringByAppendingPathExtension:ext];
    [self runCopy:NO src:src dst:dst fmt:sel == 1 ? TT_OUT_VHD : sel == 2 ? TT_OUT_TBK : TT_OUT_RAW swab:-1 force:0 trunc:sel == 0 && [trunc state] == NSOnState];
}

- (void)restore:(id)s
{
    if (busy) return;
    NSOpenPanel *op = [NSOpenPanel openPanel];
    [op setMessage:@"Choose the image or .tbk/.bak backup to restore"];
    if ([op runModal] != NSFileHandlingPanelOKButton) return;
    NSString *src = [[op URL] path];
    NSString *dst = [self pickDrive:@"Restore to" msg:@"Choose the drive to restore onto, or a file to write. Everything on a drive will be overwritten." button:@"Restore" save:YES];
    if (!dst) return;
    int dev = [dst hasPrefix:@"/dev/"];
    if (dev) {
        NSAlert *a = [[NSAlert alloc] init];
        [a setAlertStyle:NSCriticalAlertStyle];
        [a setMessageText:@"Erase and restore this drive?"];
        [a setInformativeText:[NSString stringWithFormat:@"All data on %@ will be overwritten.", dst]];
        [a addButtonWithTitle:@"Cancel"];
        [a addButtonWithTitle:@"Erase and Restore"];
        if ([a runModal] != NSAlertSecondButtonReturn) return;
    }
    [self runCopy:YES src:src dst:dst fmt:TT_OUT_RAW swab:-1 force:dev trunc:0];
}

/* ---------------------------------------------------------------- serve */
static void *serve_thread(void *p)
{
    TTApp *a = (__bridge TTApp *)p;
    [a runServer];
    return NULL;
}
- (void)runServer
{
    char err[200] = "";
    int rc = tt_http_serve(img, 8080, "127.0.0.1", &g_serve_stop, err, sizeof err);
    NSString *emsg = [NSString stringWithUTF8String:err];
    dispatch_async(dispatch_get_main_queue(), ^{
        serving = 0;
        [self setStatus:rc ? emsg : @"Sharing stopped."];
    });
}
- (void)serve:(id)s
{
    if (!img) return;
    if (serving) { g_serve_stop = 1; return; }
    g_serve_stop = 0;
    serving = 1;
    pthread_t t;
    pthread_create(&t, NULL, serve_thread, (__bridge void *)self);
    pthread_detach(t);
    serveURL = @"http://127.0.0.1:8080/";
    [self setStatus:@"Sharing on http://127.0.0.1:8080/ (this Mac only). Choose Share again to stop."];
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:serveURL]];
}

/* ----------------------------------------------------------------- menus */
- (void)tivoWindow:(id)s { tt_mac_tivo_show(); }
- (void)toggleSound:(NSMenuItem *)m
{
    BOOL on = !tt_sfx_enabled();
    tt_sfx_enable(on);
    [m setState:on ? NSOnState : NSOffState];
    [[NSUserDefaults standardUserDefaults] setBool:on forKey:@"sfx"];
    if (on) tt_sfx(TT_SFX_STARTUP);
}
- (void)togglePresence:(NSMenuItem *)m
{
    BOOL on = [m state] != NSOnState;
    [m setState:on ? NSOnState : NSOffState];
    [[NSUserDefaults standardUserDefaults] setBool:on forKey:@"discord"];
    if (on) tt_discord_presence("Using TiVoTool", "TiVo drive tools");
}
- (void)about:(id)s
{
    NSString *credits = @"Back up, restore, browse and serve TiVo drives and images.\n\nBuilt on MFS Tools (Steven Lang, Mike Wiese and the thess maintainers), "
                         "mfs-utils, jmfs, tivodecode and tivodecode-ng, tivolibre, kmttg, cTiVo, pyTivo, TiVoRPCPlus and zlib. See CREDITS.md for everyone.\n\n"
                         "TiVo and the TiVo logo belong to their owners; TiVoTool is not affiliated with TiVo.";
    NSDictionary *o = @{ @"Credits" : [[NSAttributedString alloc] initWithString:credits], @"ApplicationVersion" : [NSString stringWithUTF8String:TT_VERSION] };
    [NSApp orderFrontStandardAboutPanelWithOptions:o];
}

- (NSButton *)button:(NSString *)t action:(SEL)a x:(CGFloat)x w:(CGFloat)w
{
    NSButton *b = [[NSButton alloc] initWithFrame:NSMakeRect(x, 0, w, 28)];
    [b setTitle:t];
    [b setBezelStyle:NSRoundedBezelStyle];
    [b setTarget:self];
    [b setAction:a];
    return b;
}

- (void)applicationDidFinishLaunching:(NSNotification *)n
{
    NSMenu *bar_ = [[NSMenu alloc] init];
    NSMenuItem *appItem = [[NSMenuItem alloc] init];
    [bar_ addItem:appItem];
    NSMenu *am = [[NSMenu alloc] initWithTitle:@"TiVoTool"];
    [am addItemWithTitle:@"About TiVoTool" action:@selector(about:) keyEquivalent:@""];
    [am addItem:[NSMenuItem separatorItem]];
    NSMenuItem *snd = [am addItemWithTitle:@"Sound Effects" action:@selector(toggleSound:) keyEquivalent:@""];
    NSMenuItem *dis = [am addItemWithTitle:@"Discord Presence" action:@selector(togglePresence:) keyEquivalent:@""];
    [am addItem:[NSMenuItem separatorItem]];
    [am addItemWithTitle:@"Quit TiVoTool" action:@selector(terminate:) keyEquivalent:@"q"];
    [appItem setSubmenu:am];
    NSMenuItem *fileItem = [[NSMenuItem alloc] init];
    [bar_ addItem:fileItem];
    NSMenu *fm = [[NSMenu alloc] initWithTitle:@"File"];
    [fm addItemWithTitle:@"Open Image..." action:@selector(openImage:) keyEquivalent:@"o"];
    [fm addItemWithTitle:@"Open Drive..." action:@selector(openDrive:) keyEquivalent:@"d"];
    [fm addItemWithTitle:@"Image Information" action:@selector(showInfo:) keyEquivalent:@"i"];
    [fm addItemWithTitle:@"Extract Selected..." action:@selector(extract:) keyEquivalent:@"e"];
    [fm addItemWithTitle:@"Extract All..." action:@selector(extractAll:) keyEquivalent:@""];
    [fm addItemWithTitle:@"Back Up..." action:@selector(backup:) keyEquivalent:@"b"];
    [fm addItemWithTitle:@"Restore..." action:@selector(restore:) keyEquivalent:@"r"];
    [fm addItemWithTitle:@"Write File to MFS (replace, or new in a folder)..." action:@selector(replaceFile:) keyEquivalent:@""];
    [fm addItemWithTitle:@"TiVo Remote and Recordings..." action:@selector(tivoWindow:) keyEquivalent:@"t"];
    [fileItem setSubmenu:fm];
    [NSApp setMainMenu:bar_];

    BOOL sfx = [[NSUserDefaults standardUserDefaults] boolForKey:@"sfx"]; /* off by default */
    tt_sfx_enable(sfx);
    [snd setState:sfx ? NSOnState : NSOffState];
    BOOL dp = [[NSUserDefaults standardUserDefaults] boolForKey:@"discord"];
    [dis setState:dp ? NSOnState : NSOffState];
    for (NSMenuItem *m in [am itemArray]) [m setTarget:self];
    for (NSMenuItem *m in [fm itemArray]) [m setTarget:self];

    win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1000, 660)
                                      styleMask:NSTitledWindowMask | NSClosableWindowMask | NSMiniaturizableWindowMask | NSResizableWindowMask
                                        backing:NSBackingStoreBuffered
                                          defer:NO];
    [win setTitle:@"TiVoTool"];
    [win setMinSize:NSMakeSize(760, 420)];
    NSView *cv = [win contentView];
    NSImageView *logo = [[NSImageView alloc] initWithFrame:NSMakeRect(14, 616, 30, 38)];
    NSString *lp = [[NSBundle mainBundle] pathForResource:@"tivo-logo" ofType:@"png"];
    if (lp) [logo setImage:[[NSImage alloc] initWithContentsOfFile:lp]];
    [logo setAutoresizingMask:NSViewMinYMargin];
    [cv addSubview:logo];
    struct { NSString *t; SEL a; CGFloat w; } bt[] = {
        {@"Open Image...", @selector(openImage:), 110}, {@"Extract...", @selector(extract:), 90}, {@"View Recording", @selector(viewSelected:), 120},
        {@"Back Up...", @selector(backup:), 92}, {@"Restore...", @selector(restore:), 92}, {@"Write File...", @selector(replaceFile:), 110}, {@"Share", @selector(serve:), 70}, {@"Info", @selector(showInfo:), 60}, {@"TiVo...", @selector(tivoWindow:), 80}};
    CGFloat x = 56;
    for (unsigned i = 0; i < sizeof bt / sizeof bt[0]; i++) {
        NSButton *b = [self button:bt[i].t action:bt[i].a x:x w:bt[i].w];
        [b setFrameOrigin:NSMakePoint(x, 622)];
        [b setAutoresizingMask:NSViewMinYMargin];
        [cv addSubview:b];
        x += bt[i].w + 6;
    }
    NSScrollView *sv = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 40, 1000, 570)];
    [sv setHasVerticalScroller:YES];
    [sv setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
    outline = [[NSOutlineView alloc] initWithFrame:[sv bounds]];
    struct { NSString *id_, *t; CGFloat w; } cols[] = {{@"name", @"Name", 470}, {@"size", @"Size", 100}, {@"date", @"Modified", 150}, {@"kind", @"Kind", 80}};
    for (unsigned i = 0; i < 4; i++) {
        NSTableColumn *c = [[NSTableColumn alloc] initWithIdentifier:cols[i].id_];
        [[c headerCell] setStringValue:cols[i].t];
        [c setWidth:cols[i].w];
        [outline addTableColumn:c];
        if (i == 0) [outline setOutlineTableColumn:c];
    }
    NSMenu *cm = [[NSMenu alloc] initWithTitle:@"Image"];
    [cm setDelegate:self];
    [cm addItemWithTitle:@"Extract..." action:@selector(extract:) keyEquivalent:@""];
    [cm addItemWithTitle:@"Extract All..." action:@selector(extractAll:) keyEquivalent:@""];
    [cm addItem:[NSMenuItem separatorItem]];
    [cm addItemWithTitle:@"View Recording" action:@selector(viewSelected:) keyEquivalent:@""];
    [cm addItem:[NSMenuItem separatorItem]];
    [cm addItemWithTitle:@"Write File to MFS..." action:@selector(replaceFile:) keyEquivalent:@""];
    for (NSMenuItem *mi in [cm itemArray]) [mi setTarget:self];
    [outline setMenu:cm];
    [outline setDataSource:self];
    [outline setDelegate:self];
    [outline setDoubleAction:@selector(viewSelected:)];
    [outline setTarget:self];
    [sv setDocumentView:outline];
    [cv addSubview:sv];
    status = [[NSTextField alloc] initWithFrame:NSMakeRect(12, 10, 640, 18)];
    [status setBezeled:NO];
    [status setDrawsBackground:NO];
    [status setEditable:NO];
    [status setStringValue:img ? [NSString stringWithUTF8String:img->info] : @"Open a TiVo image, VHD, zip or .tbk/.bak backup (File > Open Image)."];
    [status setAutoresizingMask:NSViewWidthSizable | NSViewMaxYMargin];
    [cv addSubview:status];
    bar = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(680, 12, 220, 14)];
    [bar setIndeterminate:NO];
    [bar setMinValue:0];
    [bar setMaxValue:100];
    [bar setHidden:YES];
    [bar setAutoresizingMask:NSViewMinXMargin | NSViewMaxYMargin];
    [cv addSubview:bar];
    cancelBtn = [self button:@"Cancel" action:@selector(cancelJob:) x:910 w:80];
    [cancelBtn setFrameOrigin:NSMakePoint(908, 6)];
    [cancelBtn setHidden:YES];
    [cancelBtn setAutoresizingMask:NSViewMinXMargin | NSViewMaxYMargin];
    [cv addSubview:cancelBtn];
    [win center];
    [win makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    tt_sfx(TT_SFX_STARTUP);
    if (dp) tt_discord_presence("Using TiVoTool", "TiVo drive tools");
    upd_mac_start("TiVoTool");
}

- (BOOL)application:(NSApplication *)a openFile:(NSString *)f
{
    if (!outline) { /* launched by double-clicking a file: the window is not built yet */
        char err[256];
        img = tt_image_open([f fileSystemRepresentation], NULL, err, sizeof err);
        if (img) { root = [[TTNode alloc] init]; root->name = [f lastPathComponent]; root->path = @"/"; root->isDir = YES; }
        return img != NULL;
    }
    [self openPath:f];
    return YES;
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { return YES; }
- (void)applicationWillTerminate:(NSNotification *)n
{
    g_serve_stop = 1;
    if (img) tt_image_close(img);
}
@end

static void progress_cb(void *ud, uint64_t done, uint64_t total)
{
    TTApp *a = (__bridge TTApp *)ud;
    double p = total ? 100.0 * (double)done / (double)total : 0;
    dispatch_async(dispatch_get_main_queue(), ^{ [a setProgress:[NSNumber numberWithDouble:p]]; });
}

/* Easter egg: 76543210 typed anywhere in the program. */
@interface TTApplication : NSApplication {
    NSString *typed;
}
@end
@implementation TTApplication
- (void)sendEvent:(NSEvent *)e
{
    [super sendEvent:e];
    if ([e type] != NSKeyDown) return;
    NSString *c = [e charactersIgnoringModifiers];
    if (![c length]) return;
    NSString *t = [(typed ? typed : @"") stringByAppendingString:c];
    if ([t length] > 8) t = [t substringFromIndex:[t length] - 8];
    typed = t;
    if ([t isEqualToString:@"76543210"]) {
        typed = @"";
        NSRunAlertPanel(@"Stack smashing detected! Please buy a new one.", @"", @"OK", nil, nil);
    }
}
@end

int main(void)
{
    tt_elevate_drives = 1;
    @autoreleasepool {
        NSApplication *app = [TTApplication sharedApplication];
        TTApp *d = [[TTApp alloc] init];
        [app setDelegate:d];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        [app run];
    }
    return 0;
}
