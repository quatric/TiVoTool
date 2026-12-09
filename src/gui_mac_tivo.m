/* TiVo window for the macOS app: find a TiVo, press remote keys, list and download recordings, share a folder (HMO). */
#import <Cocoa/Cocoa.h>
#include "tt.h"
#include "remote_layout.h"
#include "remote_icons.h"

@interface TTTivo : NSObject <NSTableViewDataSource> {
    NSWindow *w;
    NSTextField *ip, *mak, *msg;
    NSTableView *tv;
    NSMutableArray *rows;
    tt_np_item *items;
    int nitems;
    volatile int hmoStop;
    BOOL hmoOn;
    NSButton *hmoBtn;
}
@end

@implementation TTTivo
- (void)say:(NSString *)s { dispatch_async(dispatch_get_main_queue(), ^{ [self->msg setStringValue:s]; }); }
- (NSString *)macKey { return [[mak stringValue] length] ? [mak stringValue] : [NSString stringWithUTF8String:getenv("TIVO_MAK") ?: ""]; }
- (NSButton *)btn:(NSString *)t sel:(SEL)s frame:(NSRect)f
{
    NSButton *b = [[NSButton alloc] initWithFrame:f];
    [b setTitle:t]; [b setBezelStyle:NSRoundedBezelStyle]; [b setTarget:self]; [b setAction:s];
    [[w contentView] addSubview:b];
    return b;
}
- (NSColor *)rgb:(unsigned)c { return [NSColor colorWithCalibratedRed:((c >> 16) & 255) / 255.0 green:((c >> 8) & 255) / 255.0 blue:(c & 255) / 255.0 alpha:1]; }
- (NSTextField *)field:(NSRect)f ph:(NSString *)p
{
    NSTextField *t = [[NSTextField alloc] initWithFrame:f];
    [t setPlaceholderString:p];
    [[w contentView] addSubview:t];
    return t;
}
- (void)show
{
    if (w) { [w makeKeyAndOrderFront:nil]; return; }
    /* fit the screen: use at most the visible height (minus the title bar) and scale the remote down when it is short */
    CGFloat vis = [[NSScreen mainScreen] visibleFrame].size.height - 60, ch = vis < 620 ? (vis < 360 ? 360 : vis) : 620;
    CGFloat k = (ch - 40) / REMOTE_H; if (k > 1) k = 1;
    w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1010, ch) styleMask:NSTitledWindowMask | NSClosableWindowMask | NSResizableWindowMask backing:NSBackingStoreBuffered defer:NO];
    [w setTitle:@"TiVo"]; [w setReleasedWhenClosed:NO];
    ip = [self field:NSMakeRect(270, ch - 40, 200, 24) ph:@"TiVo address"];
    mak = [self field:NSMakeRect(478, ch - 40, 150, 24) ph:@"Media Access Key"];
    [self btn:@"Find TiVos" sel:@selector(discover:) frame:NSMakeRect(636, ch - 42, 100, 28)];
    [self btn:@"Now Playing" sel:@selector(nowPlaying:) frame:NSMakeRect(740, ch - 42, 110, 28)];
    [self btn:@"Download" sel:@selector(download:) frame:NSMakeRect(854, ch - 42, 90, 28)];
    /* the remote: a dark body with the buttons from remote_layout.h */
    NSView *body = [[NSView alloc] initWithFrame:NSMakeRect(14, 20, REMOTE_W * k, REMOTE_H * k)];
    [body setWantsLayer:YES];
    body.layer.backgroundColor = [self rgb:REMOTE_BODY].CGColor;
    body.layer.cornerRadius = 40;
    [[w contentView] addSubview:body];
    for (int i = 0; i < REMOTE_N; i++) {
        const remote_btn *r = &REMOTE[i];
        NSButton *b = [[NSButton alloc] initWithFrame:NSMakeRect(r->x * k, (REMOTE_H - r->y - r->h) * k, r->w * k, r->h * k)];
        [b setBordered:NO]; [b setFocusRingType:NSFocusRingTypeNone]; [b setButtonType:NSMomentaryChangeButton]; [b setWantsLayer:YES];
        b.layer.backgroundColor = [self rgb:REMOTE_FILL[r->style]].CGColor;
        b.layer.cornerRadius = (r->style == 6 || r->style == 7) ? r->h / 2.0 : (r->style == 1 ? 12 : 8);
        NSMutableParagraphStyle *ps = [[NSMutableParagraphStyle alloc] init]; [ps setAlignment:NSCenterTextAlignment];
        NSDictionary *at = @{NSForegroundColorAttributeName: [self rgb:REMOTE_TEXT[r->style]], NSParagraphStyleAttributeName: ps,
                             NSFontAttributeName: [NSFont boldSystemFontOfSize:(r->style == 6 ? 15 : 11)]};
        int px = (int)((r->h >= 40 ? 28 : 20) * k) * 2;
        uint8_t *rgba = remote_icon(r->key, px, REMOTE_TEXT[r->style]);
        if (rgba) {   /* icon-only button; the old label stays as the tooltip */
            CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
            for (int q = 0; q < px * px; q++) { uint8_t *o = rgba + q * 4; o[0] = (uint8_t)(o[0] * o[3] / 255); o[1] = (uint8_t)(o[1] * o[3] / 255); o[2] = (uint8_t)(o[2] * o[3] / 255); }
            CGContextRef cx = CGBitmapContextCreate(rgba, px, px, 8, px * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
            CGImageRef ci = CGBitmapContextCreateImage(cx);
            NSImage *im = [[NSImage alloc] initWithCGImage:ci size:NSMakeSize(px / 2, px / 2)];
            CGImageRelease(ci); CGContextRelease(cx); CGColorSpaceRelease(cs); free(rgba);
            [b setImage:im]; [b setImagePosition:NSImageOnly]; [b setImageScaling:NSImageScaleNone];
            [b setToolTip:[NSString stringWithUTF8String:r->label]];
        } else
        [b setAttributedTitle:[[NSAttributedString alloc] initWithString:[NSString stringWithUTF8String:r->label] attributes:at]];
        [b setTarget:self]; [b setAction:@selector(key:)];
        [b setIdentifier:[NSString stringWithUTF8String:r->key]];
        [body addSubview:b];
    }
    NSScrollView *sv = [[NSScrollView alloc] initWithFrame:NSMakeRect(270, 90, 726, ch - 150)];
    [sv setHasVerticalScroller:YES];
    tv = [[NSTableView alloc] initWithFrame:[sv bounds]];
    struct { NSString *i, *t; CGFloat w; } cols[] = {{@"n", @"#", 36}, {@"date", @"Recorded", 130}, {@"title", @"Title", 360}, {@"size", @"Size", 90}, {@"min", @"Min", 50}};
    for (unsigned i = 0; i < 5; i++) {
        NSTableColumn *c = [[NSTableColumn alloc] initWithIdentifier:cols[i].i];
        [[c headerCell] setStringValue:cols[i].t]; [c setWidth:cols[i].w]; [tv addTableColumn:c];
    }
    [tv setDataSource:self];
    [sv setDocumentView:tv];
    [[w contentView] addSubview:sv];
    hmoBtn = [self btn:@"Share Folder to TiVo (HMO)..." sel:@selector(hmo:) frame:NSMakeRect(270, 52, 220, 28)];
    msg = [[NSTextField alloc] initWithFrame:NSMakeRect(270, 16, 726, 22)];
    [msg setBezeled:NO]; [msg setDrawsBackground:NO]; [msg setEditable:NO];
    [msg setStringValue:@"Enter the TiVo's address (or Find TiVos). The Media Access Key is in Settings > Account & System Info."];
    [[w contentView] addSubview:msg];
    [w center]; [w makeKeyAndOrderFront:nil];
}
- (NSInteger)numberOfRowsInTableView:(NSTableView *)t { return nitems; }
- (id)tableView:(NSTableView *)t objectValueForTableColumn:(NSTableColumn *)c row:(NSInteger)r
{
    tt_np_item *it = &items[r];
    NSString *i = [c identifier];
    if ([i isEqual:@"n"]) return @(r + 1);
    if ([i isEqual:@"date"]) return [NSString stringWithUTF8String:it->date];
    if ([i isEqual:@"title"]) return [NSString stringWithFormat:@"%s%s%s", it->title, it->episode[0] ? " - " : "", it->episode];
    if ([i isEqual:@"size"]) { char b[32]; tt_fmt_size(it->size, b, sizeof b); return [NSString stringWithUTF8String:b]; }
    return @(it->secs / 60);
}
- (void)discover:(id)s
{
    [msg setStringValue:@"Looking for TiVos..."];
    dispatch_async(dispatch_get_global_queue(0, 0), ^{
        tt_tivo t[16];
        int n = tt_tivo_discover(t, 16, 4000);
        NSString *a = n > 0 ? [NSString stringWithUTF8String:t[0].ip] : nil;
        NSString *d = n > 0 ? [NSString stringWithFormat:@"Found %s (%s) at %s", t[0].name, t[0].platform, t[0].ip] : nil;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!a) { [self->msg setStringValue:@"No TiVo answered; type its address from its network settings."]; return; }
            [self->ip setStringValue:a];
            [self->msg setStringValue:d];
        });
    });
}
- (void)key:(NSButton *)b
{
    NSString *addr = [ip stringValue], *k = [b identifier], *m = [self macKey];
    if (![addr length]) { [msg setStringValue:@"Enter the TiVo's address first."]; return; }
    dispatch_async(dispatch_get_global_queue(0, 0), ^{
        char e[300] = "";
        const char *keys[1] = {[k UTF8String]};
        int rc = tt_tivo_remote_legacy([addr UTF8String], keys, 1, 50, e, sizeof e);
        if (rc && [m length]) rc = tt_tivo_remote_rpc([addr UTF8String], [m UTF8String], NULL, keys, 1, 50, e, sizeof e);
        [self say:rc ? [NSString stringWithUTF8String:e] : [NSString stringWithFormat:@"Sent %@", k]];
    });
}
- (void)nowPlaying:(id)s
{
    NSString *addr = [ip stringValue], *m = [self macKey];
    if (![addr length] || ![m length]) { [msg setStringValue:@"The address and Media Access Key are needed."]; return; }
    [msg setStringValue:@"Fetching Now Playing..."];
    dispatch_async(dispatch_get_global_queue(0, 0), ^{
        tt_np_item *it; int n; char e[300];
        int rc = tt_tivo_nowplaying([addr UTF8String], [m UTF8String], &it, &n, e, sizeof e);
        NSString *em = rc ? [NSString stringWithUTF8String:e] : nil;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (rc) { [self->msg setStringValue:em]; return; }
            free(self->items); self->items = it; self->nitems = n;
            [self->tv reloadData];
            [self->msg setStringValue:[NSString stringWithFormat:@"%d recordings. Select one and press Download.", n]];
        });
    });
}
- (void)download:(id)s
{
    NSInteger r = [tv selectedRow];
    if (r < 0 || r >= nitems) { [msg setStringValue:@"Select a recording first."]; return; }
    NSSavePanel *sp = [NSSavePanel savePanel];
    [sp setNameFieldStringValue:[NSString stringWithFormat:@"%s.TiVo", items[r].title]];
    if ([sp runModal] != NSModalResponseOK) return;
    NSString *out = [[sp URL] path], *addr = [ip stringValue], *m = [self macKey];
    NSString *url = [NSString stringWithUTF8String:items[r].url];
    [msg setStringValue:@"Downloading (this can take a while)..."];
    dispatch_async(dispatch_get_global_queue(0, 0), ^{
        char e[300];
        int rc = tt_tivo_download([addr UTF8String], [m UTF8String], [url UTF8String], [out fileSystemRepresentation], 0, e, sizeof e);
        [self say:rc ? [NSString stringWithUTF8String:e] : [NSString stringWithFormat:@"Saved %@. Decrypt it from the command line: tivotool decrypt file.TiVo out.mpg --mak KEY", out]];
    });
}
- (void)hmo:(id)s
{
    if (hmoOn) { hmoStop = 1; hmoOn = NO; [hmoBtn setTitle:@"Share Folder to TiVo (HMO)..."]; [msg setStringValue:@"HMO sharing stopped."]; return; }
    NSOpenPanel *op = [NSOpenPanel openPanel];
    [op setCanChooseDirectories:YES]; [op setCanChooseFiles:NO];
    if ([op runModal] != NSModalResponseOK) return;
    NSString *dir = [[op URL] path];
    hmoStop = 0; hmoOn = YES;
    [hmoBtn setTitle:@"Stop Sharing"];
    [msg setStringValue:[NSString stringWithFormat:@"Sharing %@ on port 7288; look under Now Playing > Music, Photos & More on the TiVo.", dir]];
    dispatch_async(dispatch_get_global_queue(0, 0), ^{
        char e[300] = "";
        int rc = tt_hmo_serve([dir fileSystemRepresentation], 7288, "TiVoTool", &self->hmoStop, e, sizeof e);
        if (rc) { [self say:[NSString stringWithUTF8String:e]]; self->hmoOn = NO; }
    });
}
@end

void tt_mac_tivo_show(void)
{
    static TTTivo *t;
    if (!t) t = [[TTTivo alloc] init];
    [t show];
}
