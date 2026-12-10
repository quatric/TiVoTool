/*
 * TiVoTool for old Macs: Mac OS X 10.3 on PowerPC and 10.4 on Intel, up to 10.8 (10.9 and later run the regular
 * app, gui_mac.m and gui_mac_tivo.m). Same features, one file, written for the oldest AppKit: manual
 * retain/release, no blocks, no ARC, no literals or fast enumeration, no layers, no NSInteger, and only
 * AppKit calls that exist in 10.3. Worker threads are NSThreads and report back with performSelectorOnMainThread.
 */
#import <Cocoa/Cocoa.h>
#include "tt.h"
#include "updater.h"
#include "remote_layout.h"
#include "remote_icons.h"

#include <sys/stat.h>
#include <time.h>

#ifdef __clang__
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif

static volatile int g_serve_stop;

/* mkdir -p */
static void mkpath(const char *p)
{
    char b[1200];
    snprintf(b, sizeof b, "%s", p);
    for (char *s = b + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(b, 0755);
            *s = '/';
        }
    mkdir(b, 0755);
}

static NSString *utf8(const char *s) { return [NSString stringWithUTF8String:s ? s : ""]; }

static NSColor *rgb(unsigned c)
{
    return [NSColor colorWithCalibratedRed:((c >> 16) & 255) / 255.0f green:((c >> 8) & 255) / 255.0f blue:(c & 255) / 255.0f alpha:1];
}

static NSBezierPath *rrect(NSRect r, float rad)
{
    NSBezierPath *p = [NSBezierPath bezierPath];
    float x0 = NSMinX(r), y0 = NSMinY(r), x1 = NSMaxX(r), y1 = NSMaxY(r);
    if (rad > NSHeight(r) / 2) rad = NSHeight(r) / 2;
    if (rad > NSWidth(r) / 2) rad = NSWidth(r) / 2;
    [p moveToPoint:NSMakePoint(x0 + rad, y0)];
    [p appendBezierPathWithArcFromPoint:NSMakePoint(x1, y0) toPoint:NSMakePoint(x1, y1) radius:rad];
    [p appendBezierPathWithArcFromPoint:NSMakePoint(x1, y1) toPoint:NSMakePoint(x0, y1) radius:rad];
    [p appendBezierPathWithArcFromPoint:NSMakePoint(x0, y1) toPoint:NSMakePoint(x0, y0) radius:rad];
    [p appendBezierPathWithArcFromPoint:NSMakePoint(x0, y0) toPoint:NSMakePoint(x1, y0) radius:rad];
    [p closePath];
    return p;
}

static NSTextField *label(NSRect f, NSString *s)
{
    NSTextField *t = [[[NSTextField alloc] initWithFrame:f] autorelease];
    [t setBezeled:NO];
    [t setDrawsBackground:NO];
    [t setEditable:NO];
    [t setSelectable:NO];
    [t setStringValue:s];
    return t;
}

static NSButton *pushButton(NSString *title, id target, SEL action, NSRect f)
{
    NSButton *b = [[[NSButton alloc] initWithFrame:f] autorelease];
    [b setTitle:title];
    [b setBezelStyle:NSRoundedBezelStyle];
    [b setTarget:target];
    [b setAction:action];
    return b;
}

/* ------------------------------------------------------------ small modal windows */
@interface TTModal : NSObject {
@public
    NSWindow *w;
    NSTextField *field;
}
- (int)run;
- (void)pick:(id)sender;
@end
@implementation TTModal
- (int)run
{
    int r = [NSApp runModalForWindow:w];
    [w orderOut:nil];
    return r;
}
- (void)pick:(id)sender { [NSApp stopModalWithCode:[sender tag]]; }
@end

/* a text box with up to three buttons; returns the 1-based button pressed (0 = closed) and the text typed */
static int askText(NSString *title, NSString *msg, NSString *initial, NSString *b1, NSString *b2, NSString *b3, NSString **text)
{
    TTModal *m = [[[TTModal alloc] init] autorelease];
    m->w = [[[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 480, 170)
                                        styleMask:NSTitledWindowMask
                                          backing:NSBackingStoreBuffered
                                            defer:NO] autorelease];
    [m->w setReleasedWhenClosed:NO];
    [m->w setTitle:title];
    NSView *cv = [m->w contentView];
    [cv addSubview:label(NSMakeRect(18, 90, 444, 62), msg)];
    m->field = [[[NSTextField alloc] initWithFrame:NSMakeRect(20, 60, 440, 24)] autorelease];
    [m->field setStringValue:initial ? initial : @""];
    [cv addSubview:m->field];
    NSString *bt[3];
    bt[0] = b1; bt[1] = b2; bt[2] = b3;
    float x = 460;
    for (int i = 2; i >= 0; i--) {
        if (!bt[i]) continue;
        float w = [bt[i] length] > 12 ? 130 : 92;
        x -= w;
        NSButton *b = pushButton(bt[i], m, @selector(pick:), NSMakeRect(x, 14, w, 30));
        [b setTag:i + 1];
        if (i == 0) [b setKeyEquivalent:@"\r"];
        [cv addSubview:b];
        x -= 6;
    }
    [m->w center];
    int r = [m run];
    if (text) *text = [[[m->field stringValue] retain] autorelease];
    return r;
}

static void showText(NSString *title, NSString *body)
{
    TTModal *m = [[[TTModal alloc] init] autorelease];
    m->w = [[[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 600, 340)
                                        styleMask:NSTitledWindowMask | NSClosableWindowMask
                                          backing:NSBackingStoreBuffered
                                            defer:NO] autorelease];
    [m->w setReleasedWhenClosed:NO];
    [m->w setTitle:title];
    NSScrollView *sv = [[[NSScrollView alloc] initWithFrame:NSMakeRect(14, 50, 572, 276)] autorelease];
    [sv setHasVerticalScroller:YES];
    [sv setBorderType:NSBezelBorder];
    NSTextView *tv = [[[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 560, 276)] autorelease];
    [tv setEditable:NO];
    [tv setFont:[NSFont userFixedPitchFontOfSize:11]];
    [tv setString:body];
    [sv setDocumentView:tv];
    [[m->w contentView] addSubview:sv];
    NSButton *ok = pushButton(@"OK", m, @selector(pick:), NSMakeRect(494, 12, 92, 30));
    [ok setKeyEquivalent:@"\r"];
    [[m->w contentView] addSubview:ok];
    [m->w center];
    [m run];
}

static void alertBox(NSString *title, NSString *text) { NSRunAlertPanel(title, @"%@", @"OK", nil, nil, text); }

/* ----------------------------------------------------------------- the image tree */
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
- (void)dealloc
{
    [name release];
    [path release];
    [kids release];
    [super dealloc];
}
@end

static NSString *childPath(NSString *parent, NSString *name)
{
    return [parent isEqualToString:@"/"] ? [@"/" stringByAppendingString:name] : [NSString stringWithFormat:@"%@/%@", parent, name];
}

/* ------------------------------------------------------------ the remote's buttons */
@interface TTKey : NSButton {
@public
    unsigned fill, text;
    float radius;
    NSImage *icon;
    NSString *caption, *keyName;
    BOOL big;
}
@end
@implementation TTKey
- (void)dealloc
{
    [icon release];
    [caption release];
    [keyName release];
    [super dealloc];
}
- (void)drawRect:(NSRect)r
{
    NSRect b = [self bounds];
    NSColor *c = rgb(fill);
    if ([[self cell] isHighlighted]) c = [c blendedColorWithFraction:0.35f ofColor:[NSColor whiteColor]];
    [c set];
    [rrect(b, radius) fill];
    if (icon) {
        NSSize s = [icon size];
        [icon drawAtPoint:NSMakePoint(NSMidX(b) - s.width / 2, NSMidY(b) - s.height / 2)
                 fromRect:NSZeroRect
                operation:NSCompositeSourceOver
                 fraction:1];
    } else if (caption) {
        NSMutableParagraphStyle *ps = [[[NSMutableParagraphStyle alloc] init] autorelease];
        [ps setAlignment:NSCenterTextAlignment];
        NSDictionary *at = [NSDictionary dictionaryWithObjectsAndKeys:rgb(text), NSForegroundColorAttributeName, ps,
                                                                      NSParagraphStyleAttributeName,
                                                                      [NSFont boldSystemFontOfSize:big ? 15 : 11],
                                                                      NSFontAttributeName, nil];
        NSSize ts = [caption sizeWithAttributes:at];
        [caption drawInRect:NSMakeRect(b.origin.x, NSMidY(b) - ts.height / 2, b.size.width, ts.height) withAttributes:at];
    }
}
@end

@interface TTRemoteBody : NSView
@end
@implementation TTRemoteBody
- (void)drawRect:(NSRect)r
{
    [rgb(REMOTE_BODY) set];
    [rrect([self bounds], 40) fill];
}
@end

/* ------------------------------------------------------------ the TiVo window */
@interface TTTivo : NSObject {
    NSWindow *w;
    NSTextField *ip, *mak, *msg, *tsn, *stText;
    NSTableView *tv;
    tt_np_item *items;
    int nitems;
    volatile int hmoStop;
    BOOL hmoOn;
    NSButton *hmoBtn;
    NSView *pane1, *pane2;
    NSSegmentedControl *tabs;
}
- (void)show;
@end

@implementation TTTivo
- (void)setMsg:(NSString *)s { [msg setStringValue:s]; }
- (void)say:(NSString *)s { [self performSelectorOnMainThread:@selector(setMsg:) withObject:s waitUntilDone:NO]; }
- (NSString *)macKey
{
    if ([[mak stringValue] length]) return [mak stringValue];
    const char *e = getenv("TIVO_MAK");
    return utf8(e);
}
- (NSButton *)btn:(NSString *)t sel:(SEL)s frame:(NSRect)f
{
    NSButton *b = pushButton(t, self, s, f);
    [pane1 addSubview:b];
    return b;
}
- (NSTextField *)field:(NSRect)f ph:(NSString *)p
{
    NSTextField *t = [[[NSTextField alloc] initWithFrame:f] autorelease];
    [[t cell] setPlaceholderString:p];
    [pane1 addSubview:t];
    return t;
}
- (void)tab:(id)c
{
    [pane1 setHidden:[c selectedSegment] != 0];
    [pane2 setHidden:[c selectedSegment] != 1];
}
- (void)show
{
    if (w) {
        [w makeKeyAndOrderFront:nil];
        return;
    }
    /* fit the screen: use at most the visible height and scale the remote down when it is short */
    float vis = [[NSScreen mainScreen] visibleFrame].size.height - 60, ch = vis < 620 ? (vis < 360 ? 360 : vis) : 620;
    float k = (ch - 40) / REMOTE_H;
    if (k > 1) k = 1;
    ch -= 34; /* the tab strip takes the top 34 points */
    w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1010, ch + 34)
                                    styleMask:NSTitledWindowMask | NSClosableWindowMask | NSResizableWindowMask
                                      backing:NSBackingStoreBuffered
                                        defer:NO];
    [w setTitle:@"TiVo"];
    [w setReleasedWhenClosed:NO];
    NSView *cv = [w contentView];
    pane1 = [[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 1010, ch)] autorelease];
    pane2 = [[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 1010, ch)] autorelease];
    [pane2 setHidden:YES];
    [cv addSubview:pane1];
    [cv addSubview:pane2];
    tabs = [[[NSSegmentedControl alloc] initWithFrame:NSMakeRect(14, ch + 5, 330, 24)] autorelease];
    [tabs setSegmentCount:2];
    [tabs setLabel:@"Remote & Recordings" forSegment:0];
    [tabs setLabel:@"Account Status" forSegment:1];
    [tabs setSelectedSegment:0];
    [tabs setTarget:self];
    [tabs setAction:@selector(tab:)];
    [cv addSubview:tabs];

    /* Account Status tab: look a TiVo's service state up on account.tivodatabase.com by its TSN */
    [pane2 addSubview:label(NSMakeRect(40, ch - 70, 700, 22), @"TiVo service number (TSN), from the sticker at the back of the TiVo:")];
    tsn = [[[NSTextField alloc] initWithFrame:NSMakeRect(40, ch - 104, 300, 26)] autorelease];
    [[tsn cell] setPlaceholderString:@"TSN, e.g. 6500..."];
    [pane2 addSubview:tsn];
    [pane2 addSubview:pushButton(@"Find TiVos", self, @selector(discover:), NSMakeRect(350, ch - 106, 100, 30))];
    [pane2 addSubview:pushButton(@"Check Status", self, @selector(checkStatus:), NSMakeRect(456, ch - 106, 130, 30))];
    stText = label(NSMakeRect(40, ch - 200, 900, 60), @"");
    [stText setFont:[NSFont boldSystemFontOfSize:20]];
    [pane2 addSubview:stText];
    [pane2 addSubview:label(NSMakeRect(40, ch - 300, 900, 80),
                            @"Only the TSN is sent, to account.tivodatabase.com. Find TiVos fills it in for a TiVo on your network. "
                            @"A TiVo with lifetime service is the one you want; \"Never Set Up\" or an inactive state means the TiVo has no subscription.")];

    ip = [self field:NSMakeRect(270, ch - 40, 200, 24) ph:@"TiVo address"];
    mak = [self field:NSMakeRect(478, ch - 40, 150, 24) ph:@"Media Access Key"];
    [self btn:@"Find TiVos" sel:@selector(discover:) frame:NSMakeRect(636, ch - 42, 100, 28)];
    [self btn:@"Now Playing" sel:@selector(nowPlaying:) frame:NSMakeRect(740, ch - 42, 110, 28)];
    [self btn:@"Download" sel:@selector(download:) frame:NSMakeRect(854, ch - 42, 90, 28)];

    /* the remote: a dark body with the buttons from remote_layout.h */
    TTRemoteBody *body = [[[TTRemoteBody alloc] initWithFrame:NSMakeRect(14, 20, REMOTE_W * k, REMOTE_H * k)] autorelease];
    [pane1 addSubview:body];
    for (int i = 0; i < REMOTE_N; i++) {
        const remote_btn *r = &REMOTE[i];
        TTKey *b = [[[TTKey alloc] initWithFrame:NSMakeRect(r->x * k, (REMOTE_H - r->y - r->h) * k, r->w * k, r->h * k)] autorelease];
        [b setBordered:NO];
        [b setButtonType:NSMomentaryChangeButton];
        b->fill = REMOTE_FILL[r->style];
        b->text = REMOTE_TEXT[r->style];
        b->big = r->style == 6;
        b->radius = (r->style == 6 || r->style == 7) ? r->h / 2.0f : (r->style == 1 ? 12 : 8);
        b->keyName = [utf8(r->key) retain];
        int px = (int)((r->h >= 40 ? 28 : 20) * k);
        uint8_t *rgba = remote_icon(r->key, px, REMOTE_TEXT[r->style]);
        if (rgba) { /* icon-only button; the label stays as the tooltip */
            NSBitmapImageRep *rep = [[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                                             pixelsWide:px
                                                                             pixelsHigh:px
                                                                          bitsPerSample:8
                                                                        samplesPerPixel:4
                                                                               hasAlpha:YES
                                                                               isPlanar:NO
                                                                         colorSpaceName:NSCalibratedRGBColorSpace
                                                                            bytesPerRow:px * 4
                                                                           bitsPerPixel:32] autorelease];
            memcpy([rep bitmapData], rgba, (size_t)px * px * 4);
            free(rgba);
            b->icon = [[NSImage alloc] initWithSize:NSMakeSize(px, px)];
            [b->icon addRepresentation:rep];
            [b setToolTip:utf8(r->label)];
        } else
            b->caption = [utf8(r->label) retain];
        [b setTarget:self];
        [b setAction:@selector(key:)];
        [body addSubview:b];
    }
    NSScrollView *sv = [[[NSScrollView alloc] initWithFrame:NSMakeRect(270, 90, 726, ch - 150)] autorelease];
    [sv setHasVerticalScroller:YES];
    tv = [[[NSTableView alloc] initWithFrame:[sv bounds]] autorelease];
    NSString *ids[5] = {@"n", @"date", @"title", @"size", @"min"};
    NSString *hdr[5] = {@"#", @"Recorded", @"Title", @"Size", @"Min"};
    float wid[5] = {36, 130, 360, 90, 50};
    for (int i = 0; i < 5; i++) {
        NSTableColumn *c = [[[NSTableColumn alloc] initWithIdentifier:ids[i]] autorelease];
        [[c headerCell] setStringValue:hdr[i]];
        [c setWidth:wid[i]];
        [tv addTableColumn:c];
    }
    [tv setDataSource:self];
    [sv setDocumentView:tv];
    [pane1 addSubview:sv];
    hmoBtn = [self btn:@"Share Folder to TiVo (HMO)..." sel:@selector(hmo:) frame:NSMakeRect(270, 52, 220, 28)];
    msg = label(NSMakeRect(270, 16, 726, 22),
                @"Enter the TiVo's address (or Find TiVos). The Media Access Key is in Settings > Account & System Info.");
    [pane1 addSubview:msg];
    [w center];
    [w makeKeyAndOrderFront:nil];
}
- (int)numberOfRowsInTableView:(NSTableView *)t { return nitems; }
- (id)tableView:(NSTableView *)t objectValueForTableColumn:(NSTableColumn *)c row:(int)r
{
    if (r < 0 || r >= nitems) return @"";
    tt_np_item *it = &items[r];
    NSString *i = [c identifier];
    if ([i isEqual:@"n"]) return [NSNumber numberWithInt:r + 1];
    if ([i isEqual:@"date"]) return utf8(it->date);
    if ([i isEqual:@"title"]) return [NSString stringWithFormat:@"%s%s%s", it->title, it->episode[0] ? " - " : "", it->episode];
    if ([i isEqual:@"size"]) {
        char b[32];
        tt_fmt_size(it->size, b, sizeof b);
        return utf8(b);
    }
    return [NSNumber numberWithInt:(int)(it->secs / 60)];
}

/* ---- workers: each takes an NSArray, runs on its own thread with its own pool and reports with -say: or a main-thread call */
- (void)checkStatus:(id)s
{
    NSString *t = [[[tsn stringValue] componentsSeparatedByString:@" "] componentsJoinedByString:@""];
    t = [[t componentsSeparatedByString:@"-"] componentsJoinedByString:@""];
    [stText setTextColor:[NSColor grayColor]];
    [stText setStringValue:@"Checking..."];
    [NSThread detachNewThreadSelector:@selector(statusJob:) toTarget:self withObject:t];
}
- (void)statusJob:(NSString *)t
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    char out[300] = "", e[300] = "";
    int rc = tt_tivo_status([t UTF8String], out, sizeof out, e, sizeof e);
    NSString *r = utf8(rc ? e : out);
    BOOL good = !rc && ([r rangeOfString:@"Lifetime" options:NSCaseInsensitiveSearch].location != NSNotFound ||
                        [r rangeOfString:@"Good Standing" options:NSCaseInsensitiveSearch].location != NSNotFound);
    [self performSelectorOnMainThread:@selector(statusDone:)
                           withObject:[NSArray arrayWithObjects:r, [NSNumber numberWithInt:rc ? 2 : (good ? 1 : 0)], nil]
                        waitUntilDone:NO];
    [pool release];
}
- (void)statusDone:(NSArray *)a
{
    int kind = [[a objectAtIndex:1] intValue];
    [stText setTextColor:kind == 2 ? [NSColor colorWithCalibratedRed:0.9f green:0.3f blue:0.3f alpha:1]
                                   : (kind == 1 ? [NSColor colorWithCalibratedRed:0.3f green:0.8f blue:0.45f alpha:1]
                                                : [NSColor colorWithCalibratedRed:0.95f green:0.65f blue:0.2f alpha:1])];
    [stText setStringValue:[a objectAtIndex:0]];
}
- (void)discover:(id)s
{
    [msg setStringValue:@"Looking for TiVos..."];
    [NSThread detachNewThreadSelector:@selector(discoverJob:) toTarget:self withObject:nil];
}
- (void)discoverJob:(id)unused
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    tt_tivo t[16];
    int n = tt_tivo_discover(t, 16, 4000);
    NSArray *r;
    if (n > 0)
        r = [NSArray arrayWithObjects:utf8(t[0].ip), utf8(t[0].tsn),
                                      [NSString stringWithFormat:@"Found %s (%s) at %s", t[0].name, t[0].platform, t[0].ip], nil];
    else
        r = [NSArray array];
    [self performSelectorOnMainThread:@selector(discoverDone:) withObject:r waitUntilDone:NO];
    [pool release];
}
- (void)discoverDone:(NSArray *)r
{
    if (![r count]) {
        [msg setStringValue:@"No TiVo answered; type its address from its network settings."];
        return;
    }
    [ip setStringValue:[r objectAtIndex:0]];
    if ([[r objectAtIndex:1] length]) [tsn setStringValue:[r objectAtIndex:1]];
    [msg setStringValue:[r objectAtIndex:2]];
}
- (void)key:(TTKey *)b
{
    NSString *addr = [ip stringValue];
    if (![addr length]) {
        [msg setStringValue:@"Enter the TiVo's address first."];
        return;
    }
    [NSThread detachNewThreadSelector:@selector(keyJob:)
                             toTarget:self
                           withObject:[NSArray arrayWithObjects:addr, b->keyName, [self macKey], nil]];
}
- (void)keyJob:(NSArray *)a
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSString *addr = [a objectAtIndex:0], *k = [a objectAtIndex:1], *m = [a objectAtIndex:2];
    char e[300] = "";
    const char *keys[1];
    keys[0] = [k UTF8String];
    int rc = tt_tivo_remote_legacy([addr UTF8String], keys, 1, 50, e, sizeof e);
    if (rc && [m length]) rc = tt_tivo_remote_rpc([addr UTF8String], [m UTF8String], NULL, keys, 1, 50, e, sizeof e);
    [self say:rc ? utf8(e) : [NSString stringWithFormat:@"Sent %@", k]];
    [pool release];
}
- (void)nowPlaying:(id)s
{
    NSString *addr = [ip stringValue], *m = [self macKey];
    if (![addr length] || ![m length]) {
        [msg setStringValue:@"The address and Media Access Key are needed."];
        return;
    }
    [msg setStringValue:@"Fetching Now Playing..."];
    [NSThread detachNewThreadSelector:@selector(npJob:) toTarget:self withObject:[NSArray arrayWithObjects:addr, m, nil]];
}
- (void)npJob:(NSArray *)a
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    tt_np_item *it = NULL;
    int n = 0;
    char e[300] = "";
    int rc = tt_tivo_nowplaying([[a objectAtIndex:0] UTF8String], [[a objectAtIndex:1] UTF8String], &it, &n, e, sizeof e);
    [self performSelectorOnMainThread:@selector(npDone:)
                           withObject:[NSArray arrayWithObjects:[NSNumber numberWithInt:rc], utf8(e),
                                                                [NSData dataWithBytes:&it length:sizeof it],
                                                                [NSNumber numberWithInt:n], nil]
                        waitUntilDone:NO];
    [pool release];
}
- (void)npDone:(NSArray *)a
{
    if ([[a objectAtIndex:0] intValue]) {
        [msg setStringValue:[a objectAtIndex:1]];
        return;
    }
    tt_np_item *it;
    [[a objectAtIndex:2] getBytes:&it length:sizeof it];
    int n = [[a objectAtIndex:3] intValue];
    free(items);
    items = it;
    nitems = n;
    [tv reloadData];
    [msg setStringValue:[NSString stringWithFormat:@"%d recordings. Select one and press Download.", n]];
}
- (void)download:(id)s
{
    int r = [tv selectedRow];
    if (r < 0 || r >= nitems) {
        [msg setStringValue:@"Select a recording first."];
        return;
    }
    NSSavePanel *sp = [NSSavePanel savePanel];
    if ([sp runModalForDirectory:nil file:[NSString stringWithFormat:@"%s.TiVo", items[r].title]] != NSOKButton) return;
    [msg setStringValue:@"Downloading (this can take a while)..."];
    [NSThread detachNewThreadSelector:@selector(downloadJob:)
                             toTarget:self
                           withObject:[NSArray arrayWithObjects:[sp filename], [ip stringValue], [self macKey], utf8(items[r].url), nil]];
}
- (void)downloadJob:(NSArray *)a
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSString *out = [a objectAtIndex:0];
    char e[300] = "";
    int rc = tt_tivo_download([[a objectAtIndex:1] UTF8String], [[a objectAtIndex:2] UTF8String], [[a objectAtIndex:3] UTF8String],
                              [out fileSystemRepresentation], 0, e, sizeof e);
    [self say:rc ? utf8(e)
                 : [NSString stringWithFormat:@"Saved %@. Decrypt it from the command line: tivotool decrypt file.TiVo out.mpg --mak KEY", out]];
    [pool release];
}
- (void)hmo:(id)s
{
    if (hmoOn) {
        hmoStop = 1;
        hmoOn = NO;
        [hmoBtn setTitle:@"Share Folder to TiVo (HMO)..."];
        [msg setStringValue:@"HMO sharing stopped."];
        return;
    }
    NSOpenPanel *op = [NSOpenPanel openPanel];
    [op setCanChooseDirectories:YES];
    [op setCanChooseFiles:NO];
    if ([op runModal] != NSOKButton || ![[op filenames] count]) return;
    NSString *dir = [[op filenames] objectAtIndex:0];
    hmoStop = 0;
    hmoOn = YES;
    [hmoBtn setTitle:@"Stop Sharing"];
    [msg setStringValue:[NSString stringWithFormat:@"Sharing %@ on port 7288; look under Now Playing > Music, Photos & More on the TiVo.", dir]];
    [NSThread detachNewThreadSelector:@selector(hmoJob:) toTarget:self withObject:dir];
}
- (void)hmoJob:(NSString *)dir
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    char e[300] = "";
    int rc = tt_hmo_serve([dir fileSystemRepresentation], 7288, "TiVoTool", &hmoStop, e, sizeof e);
    if (rc) {
        [self say:utf8(e)];
        hmoOn = NO;
    }
    [pool release];
}
@end

static void tivo_window_show(void)
{
    static TTTivo *t;
    if (!t) t = [[TTTivo alloc] init];
    [t show];
}

/* ------------------------------------------------------------ the main window */
static void progress_cb(void *ud, uint64_t done, uint64_t total);

@interface TTApp : NSObject {
    NSWindow *win;
    NSOutlineView *tree;
    NSTextField *status;
    NSProgressIndicator *bar;
    NSButton *cancelBtn;
    TTNode *root;
    tt_image *img;
    volatile int cancel;
    volatile int serving;
    volatile int busy;
}
- (void)setProgress:(NSNumber *)n;
@end

@implementation TTApp

- (NSString *)sizeString:(uint64_t)n
{
    char b[32];
    tt_fmt_size(n, b, sizeof b);
    return utf8(b);
}
- (void)setStatus:(NSString *)s { [status setStringValue:s]; }
- (void)setStatusAsync:(NSString *)t { [self performSelectorOnMainThread:@selector(setStatus:) withObject:t waitUntilDone:NO]; }

/* ---------------------------------------------------------------- tree */
- (void)loadKids:(TTNode *)n
{
    if (n->loaded) return;
    n->loaded = YES;
    n->kids = [[NSMutableArray alloc] init];
    if (!img) return;
    tt_dirent *d;
    int cnt;
    if (img->root->readdir(img->root, [n->path UTF8String], &d, &cnt)) return;
    for (int i = 0; i < cnt; i++) {
        TTNode *k = [[[TTNode alloc] init] autorelease];
        k->name = [utf8(d[i].name) retain];
        k->path = [childPath(n->path, k->name) retain];
        k->isDir = d[i].is_dir;
        k->size = d[i].size;
        k->mtime = d[i].mtime;
        [n->kids addObject:k];
    }
    tt_dirents_free(d);
}
- (int)outlineView:(NSOutlineView *)ov numberOfChildrenOfItem:(id)item
{
    TTNode *n = item ? item : root;
    if (!n || !n->isDir) return 0;
    [self loadKids:n];
    return (int)[n->kids count];
}
- (id)outlineView:(NSOutlineView *)ov child:(int)i ofItem:(id)item
{
    TTNode *n = item ? item : root;
    [self loadKids:n];
    return [n->kids objectAtIndex:(unsigned)i];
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
        time_t t = (time_t)n->mtime;
        char b[40];
        strftime(b, sizeof b, "%Y-%m-%d %H:%M", localtime(&t));
        return utf8(b);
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
        alertBox(@"Cannot open image", utf8(err));
        return;
    }
    if (img) tt_image_close(img);
    img = ni;
    [root release];
    root = [[TTNode alloc] init];
    root->name = [[p lastPathComponent] retain];
    root->path = [@"/" retain];
    root->isDir = YES;
    [tree reloadData];
    [win setTitle:[NSString stringWithFormat:@"TiVoTool - %@", [p lastPathComponent]]];
    [self setStatus:utf8(img->info)];
    tt_sfx(TT_SFX_OPEN);
    tt_discord_presence("Browsing a TiVo image", img->fmt);
}
- (void)openImage:(id)s
{
    NSOpenPanel *op = [NSOpenPanel openPanel];
    [op setMessage:@"Choose a TiVo disk image, VHD, zip or .tbk/.bak backup"];
    if ([op runModal] == NSOKButton && [[op filenames] count]) [self openPath:[[op filenames] objectAtIndex:0]];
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
            [t appendFormat:@"%2d  %-26s %-18s %s  %s\n", d->parts[i].num, d->parts[i].name, d->parts[i].type, sz, tt_part_kind(&d->parts[i])];
        }
    showText(@"Image information", t);
}

/* ------------------------------------------------------------ jobs */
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
/* every job ends here on the main thread: a = {rc, ok text, failed text, alert title or "", alert text} */
- (void)jobDone:(NSArray *)a
{
    int rc = [[a objectAtIndex:0] intValue];
    if (rc == -1 && [[a objectAtIndex:3] length]) alertBox([a objectAtIndex:3], [a objectAtIndex:4]);
    [self end:rc == 0 ? [a objectAtIndex:1] : (rc == -2 ? @"Cancelled." : [a objectAtIndex:2]) ok:rc == 0];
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
        progress_cb(self, off, sz);
    }
    free(buf);
    fclose(f);
    return cancel ? -2 : rc;
}
- (int)copyTree:(TTNode *)n to:(NSString *)dest
{
    if (!n->isDir) return [self copyOut:n->path to:dest size:n->size];
    mkpath([dest fileSystemRepresentation]);
    tt_dirent *d;
    int cnt;
    if (img->root->readdir(img->root, [n->path UTF8String], &d, &cnt)) return -1;
    int rc = 0;
    for (int i = 0; i < cnt && !cancel; i++) {
        NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
        TTNode *k = [[[TTNode alloc] init] autorelease];
        k->name = [utf8(d[i].name) retain];
        k->path = [childPath(n->path, k->name) retain];
        k->isDir = d[i].is_dir;
        k->size = d[i].size;
        if ([self copyTree:k to:[dest stringByAppendingPathComponent:k->name]]) rc = -1;
        [pool release];
    }
    tt_dirents_free(d);
    return rc;
}
- (TTNode *)selected
{
    int r = [tree selectedRow];
    return r < 0 ? nil : [tree itemAtRow:r];
}
/* a = {node, dest, ok text, failed text} */
- (void)extractJob:(NSArray *)a
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    int rc = [self copyTree:[a objectAtIndex:0] to:[a objectAtIndex:1]];
    [self performSelectorOnMainThread:@selector(jobDone:)
                           withObject:[NSArray arrayWithObjects:[NSNumber numberWithInt:rc], [a objectAtIndex:2], [a objectAtIndex:3], @"", @"", nil]
                        waitUntilDone:NO];
    [pool release];
}
- (NSString *)pickFolder:(NSString *)prompt
{
    NSOpenPanel *op = [NSOpenPanel openPanel];
    [op setCanChooseFiles:NO];
    [op setCanChooseDirectories:YES];
    [op setPrompt:prompt];
    if ([op runModal] != NSOKButton || ![[op filenames] count]) return nil;
    return [[op filenames] objectAtIndex:0];
}
- (void)extract:(id)s
{
    TTNode *n = [self selected];
    if (!img || !n || busy) return;
    NSString *dir = [self pickFolder:@"Extract Here"];
    if (!dir) return;
    [self begin:[NSString stringWithFormat:@"Extracting %@...", n->name]];
    [NSThread detachNewThreadSelector:@selector(extractJob:)
                             toTarget:self
                           withObject:[NSArray arrayWithObjects:n, [dir stringByAppendingPathComponent:n->name], @"Extracted.", @"Extraction had errors.", nil]];
}
- (void)extractAll:(id)s
{
    if (!img || !root || busy) return;
    NSString *dir = [self pickFolder:@"Extract All Here"];
    if (!dir) return;
    [self begin:@"Extracting everything..."];
    [NSThread detachNewThreadSelector:@selector(extractJob:)
                             toTarget:self
                           withObject:[NSArray arrayWithObjects:root, dir, @"Extracted everything.", @"Extraction had errors.", nil]];
}
/* Write File to MFS...: edit an MFS file in place (see tt_edit_file). Warns first. */
- (void)replaceFile:(id)s
{
    TTNode *n = [self selected];
    if (!img || busy) return;
    /* a file selected: replace it; a folder (or nothing) selected: make a new file in it */
    BOOL create = !n || n->isDir;
    NSString *dirp = n ? n->path : @"/";
    if (create && ![dirp hasPrefix:@"/MFS"]) {
        alertBox(@"Pick a folder inside MFS", @"Select a folder under MFS (or a file to replace) first.");
        return;
    }
    char pv[16] = "";
    if (!(tt_pref_get("edit_warning", pv, sizeof pv) && !strcmp(pv, "off"))) {
        int r = NSRunAlertPanel(create ? @"Create a new file in this image? (experimental)" : @"Edit this image?", @"%@", @"Edit", @"Cancel", @"Edit, Don't Ask Again",
                                create ? [NSString stringWithFormat:@"%s\n\nNew files are limited to 452 bytes for now and have not been tried on a TiVo. Back up the drive first.", TT_EDIT_WARNING] : utf8(TT_EDIT_WARNING));
        if (r == NSAlertOtherReturn) tt_pref_set("edit_warning", "off");
        else if (r != NSAlertDefaultReturn) return;
    }
    NSOpenPanel *op = [NSOpenPanel openPanel];
    [op setPrompt:create ? @"Create From This File" : @"Replace With This File"];
    if ([op runModal] != NSOKButton || ![[op filenames] count]) return;
    NSString *file = [[op filenames] objectAtIndex:0];
    NSData *d = [NSData dataWithContentsOfFile:file];
    if (!d) {
        alertBox(@"Cannot read the file", file);
        return;
    }
    NSString *newName = [file lastPathComponent];
    if (create && [d length] > 452) {
        alertBox(@"File too big", @"New files can hold at most 452 bytes for now.");
        return;
    }
    NSString *image = utf8(img->path), *mp = create ? childPath(dirp, newName) : [[n->path copy] autorelease], *nm = create ? newName : [[n->name copy] autorelease];
    char err[300] = "", done[1100] = "";
    tt_image_close(img);
    img = NULL;
    [root release];
    root = nil;
    [tree reloadData];
    int rc = create ? tt_create_file([image fileSystemRepresentation], [mp UTF8String], [d bytes], [d length], NULL, done, sizeof done, err, sizeof err)
                    : tt_edit_file([image fileSystemRepresentation], [mp UTF8String], [d bytes], [d length], NULL, done, sizeof done, err, sizeof err);
    if (rc) {
        tt_sfx(TT_SFX_ERROR);
        alertBox(create ? @"Create failed" : @"Edit failed", utf8(err));
        [self openPath:image];
        return;
    }
    [self openPath:utf8(done)];
    [self setStatus:[NSString stringWithFormat:@"%@ %@ (%lu bytes) in %s", create ? @"Created" : @"Replaced", nm, (unsigned long)[d length], done]];
}
/* right-click menu: the row under the pointer becomes the selection first */
- (void)menuNeedsUpdate:(NSMenu *)m
{
    int r = [tree clickedRow];
    if (r >= 0) [tree selectRow:r byExtendingSelection:NO];
}
/* a = {node, out path} */
- (void)viewJob:(NSArray *)a
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    TTNode *n = [a objectAtIndex:0];
    NSString *out = [a objectAtIndex:1];
    int rc = [self copyOut:n->path to:out size:n->size];
    char err[256] = "";
    if (rc == 0) {
        [self setStatusAsync:@"Opening in mobipeg (downloaded on first use)..."];
        if (tt_mobipeg_open([out fileSystemRepresentation], err, sizeof err)) rc = -1;
    }
    [self performSelectorOnMainThread:@selector(jobDone:)
                           withObject:[NSArray arrayWithObjects:[NSNumber numberWithInt:rc], @"Opened in mobipeg.", @"Could not open the recording.",
                                                                err[0] ? @"Cannot open in mobipeg" : @"", utf8(err), nil]
                        waitUntilDone:NO];
    [pool release];
}
- (void)viewSelected:(id)s
{
    TTNode *n = [self selected];
    if (!img || !n || n->isDir || busy) return;
    const char *home = getenv("TIVOTOOL_HOME");
    NSString *dir = home ? [NSString stringWithFormat:@"%s/cache", home] : [NSHomeDirectory() stringByAppendingPathComponent:@".tivotool/cache"];
    mkpath([dir fileSystemRepresentation]);
    [self begin:@"Preparing recording..."];
    [NSThread detachNewThreadSelector:@selector(viewJob:)
                             toTarget:self
                           withObject:[NSArray arrayWithObjects:n, [dir stringByAppendingPathComponent:n->name], nil]];
}

/* ------------------------------------------------------- backup / restore */
- (NSString *)askPath:(NSString *)title msg:(NSString *)msg field:(NSString *)initial
{
    NSString *t = nil;
    int r = askText(title, msg, initial, @"Continue", @"Choose File...", @"Cancel", &t);
    if (r == 2) {
        NSOpenPanel *op = [NSOpenPanel openPanel];
        return [op runModal] == NSOKButton && [[op filenames] count] ? [[op filenames] objectAtIndex:0] : nil;
    }
    return r == 1 ? t : nil;
}
/* a = {restore, src, dst, fmt, swab, force} */
- (void)copyJob:(NSArray *)a
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    BOOL restore = [[a objectAtIndex:0] intValue];
    NSString *src = [a objectAtIndex:1], *dst = [a objectAtIndex:2];
    tt_copy_opts o;
    memset(&o, 0, sizeof o);
    o.fmt = (tt_outfmt)[[a objectAtIndex:3] intValue];
    o.swab_out = [[a objectAtIndex:4] intValue];
    o.force = [[a objectAtIndex:5] intValue];
    o.level = 6;
    o.truncate = [[a objectAtIndex:6] intValue];
    o.progress = progress_cb;
    o.ud = self;
    o.cancel = &cancel;
    char err[256] = "";
    int rc;
    if (tt_priv_needed([src fileSystemRepresentation], [dst fileSystemRepresentation])) /* a raw drive: ask for the administrator's password */
        rc = tt_priv_copy(restore, [src fileSystemRepresentation], [dst fileSystemRepresentation], (int)o.fmt, o.truncate, &cancel, progress_cb, self, err, sizeof err);
    else
        rc = restore ? tt_restore([src fileSystemRepresentation], [dst fileSystemRepresentation], &o, err, sizeof err)
                     : tt_backup([src fileSystemRepresentation], [dst fileSystemRepresentation], &o, err, sizeof err);
    if (rc == -1 && !strcmp(err, "cancelled")) rc = -2;
    [self performSelectorOnMainThread:@selector(jobDone:)
                           withObject:[NSArray arrayWithObjects:[NSNumber numberWithInt:rc == -2 ? -2 : (rc ? -1 : 0)],
                                                                restore ? @"Restore complete." : @"Backup complete.", @"Failed.",
                                                                restore ? @"Restore failed" : @"Backup failed", utf8(err), nil]
                        waitUntilDone:NO];
    [pool release];
}
- (void)runCopy:(BOOL)restore src:(NSString *)src dst:(NSString *)dst fmt:(int)fmt swab:(int)swab force:(int)force trunc:(int)trunc
{
    [self begin:restore ? @"Restoring..." : @"Backing up..."];
    [NSThread detachNewThreadSelector:@selector(copyJob:)
                             toTarget:self
                           withObject:[NSArray arrayWithObjects:[NSNumber numberWithInt:restore], src, dst, [NSNumber numberWithInt:fmt],
                                                                [NSNumber numberWithInt:swab], [NSNumber numberWithInt:force], [NSNumber numberWithInt:trunc], nil]];
}
/* drive picker: the whole drives found, or a file chosen with a panel. save: the file is to be written. */
- (NSString *)pickDrive:(NSString *)title msg:(NSString *)msg button:(NSString *)btn save:(BOOL)save
{
    tt_drive dr[32];
    int n = tt_list_drives(dr, 32);
    TTModal *m = [[[TTModal alloc] init] autorelease];
    m->w = [[[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 500, 170)
                                        styleMask:NSTitledWindowMask
                                          backing:NSBackingStoreBuffered
                                            defer:NO] autorelease];
    [m->w setReleasedWhenClosed:NO];
    [m->w setTitle:title];
    NSView *cv = [m->w contentView];
    [cv addSubview:label(NSMakeRect(18, 90, 464, 62), msg)];
    NSPopUpButton *pop = [[[NSPopUpButton alloc] initWithFrame:NSMakeRect(20, 60, 460, 26) pullsDown:NO] autorelease];
    for (int i = 0; i < n; i++) {
        char sz[40] = "size unknown (needs permission)";
        if (dr[i].size) tt_fmt_size(dr[i].size, sz, sizeof sz);
        [pop addItemWithTitle:[NSString stringWithFormat:@"%s - %s%s%s", dr[i].path, sz, dr[i].name[0] ? " - " : "", dr[i].name]];
    }
    [pop addItemWithTitle:save ? @"A file to write..." : @"An image file..."];
    [cv addSubview:pop];
    NSButton *ok = pushButton(btn, m, @selector(pick:), NSMakeRect(318, 14, 162, 30));
    [ok setTag:1];
    [ok setKeyEquivalent:@"\r"];
    [cv addSubview:ok];
    NSButton *no = pushButton(@"Cancel", m, @selector(pick:), NSMakeRect(220, 14, 92, 30));
    [no setTag:2];
    [cv addSubview:no];
    [m->w center];
    if ([m run] != 1) return nil;
    int i = [pop indexOfSelectedItem];
    if (i < n) return utf8(dr[i].path);
    if (save) {
        NSSavePanel *sp = [NSSavePanel savePanel];
        return [sp runModalForDirectory:nil file:@"tivo-restore.img"] == NSOKButton ? [sp filename] : nil;
    }
    NSOpenPanel *op = [NSOpenPanel openPanel];
    return [op runModal] == NSOKButton && [[op filenames] count] ? [[op filenames] objectAtIndex:0] : nil;
}
- (void)backup:(id)s
{
    if (busy) return;
    NSString *src = [self pickDrive:@"Back up" msg:@"Choose the TiVo drive to back up, or an image file. Drives need permission to read; run TiVoTool as an administrator if the size shows as unknown." button:@"Choose Destination..." save:NO];
    if (!src) return;
    NSSavePanel *sp = [NSSavePanel savePanel];
    NSView *acc = [[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 440, 62)] autorelease];
    NSPopUpButton *pop = [[[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 32, 260, 26) pullsDown:NO] autorelease];
    [pop addItemsWithTitles:[NSArray arrayWithObjects:@"Raw image (.img)", @"Virtual hard disk (.vhd)", @"mfstools backup (.tbk, compressed)", nil]];
    NSButton *trunc = [[[NSButton alloc] initWithFrame:NSMakeRect(0, 4, 440, 22)] autorelease];
    [trunc setButtonType:NSSwitchButton];
    [trunc setTitle:@"Truncated: stop after the last used data (raw image only, smaller file)"];
    [acc addSubview:pop];
    [acc addSubview:trunc];
    [sp setAccessoryView:acc];
    if ([sp runModalForDirectory:nil file:@"tivo-backup.img"] != NSOKButton) return;
    int sel = [pop indexOfSelectedItem];
    NSString *dst = [sp filename];
    NSString *ext = sel == 1 ? @"vhd" : sel == 2 ? @"tbk" : nil;
    if (ext && ![[dst pathExtension] isEqualToString:ext]) dst = [[dst stringByDeletingPathExtension] stringByAppendingPathExtension:ext];
    [self runCopy:NO src:src dst:dst fmt:sel == 1 ? TT_OUT_VHD : sel == 2 ? TT_OUT_TBK : TT_OUT_RAW swab:-1 force:0 trunc:sel == 0 && [trunc state] == NSOnState];
}
- (void)restore:(id)s
{
    if (busy) return;
    NSOpenPanel *op = [NSOpenPanel openPanel];
    [op setMessage:@"Choose the image or .tbk/.bak backup to restore"];
    if ([op runModal] != NSOKButton || ![[op filenames] count]) return;
    NSString *src = [[op filenames] objectAtIndex:0];
    NSString *dst = [self pickDrive:@"Restore to" msg:@"Choose the drive to restore onto, or a file to write. Everything on a drive will be overwritten." button:@"Restore" save:YES];
    if (!dst) return;
    int dev = [dst hasPrefix:@"/dev/"];
    if (dev && NSRunCriticalAlertPanel(@"Erase and restore this drive?", @"All data on %@ will be overwritten.", @"Cancel", @"Erase and Restore", nil,
                                       dst) != NSAlertAlternateReturn)
        return;
    [self runCopy:YES src:src dst:dst fmt:TT_OUT_RAW swab:-1 force:dev trunc:0];
}

/* ---------------------------------------------------------------- serve */
- (void)serveJob:(id)unused
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    char err[200] = "";
    int rc = tt_http_serve(img, 8080, "127.0.0.1", &g_serve_stop, err, sizeof err);
    [self performSelectorOnMainThread:@selector(serveDone:) withObject:rc ? utf8(err) : @"Sharing stopped." waitUntilDone:NO];
    [pool release];
}
- (void)serveDone:(NSString *)m
{
    serving = 0;
    [self setStatus:m];
}
- (void)serve:(id)s
{
    if (!img) return;
    if (serving) {
        g_serve_stop = 1;
        return;
    }
    g_serve_stop = 0;
    serving = 1;
    [NSThread detachNewThreadSelector:@selector(serveJob:) toTarget:self withObject:nil];
    [self setStatus:@"Sharing on http://127.0.0.1:8080/ (this Mac only). Choose Share again to stop."];
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:@"http://127.0.0.1:8080/"]];
}

/* ----------------------------------------------------------------- menus */
- (void)tivoWindow:(id)s { tivo_window_show(); }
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
    NSDictionary *o = [NSDictionary dictionaryWithObjectsAndKeys:[[[NSAttributedString alloc] initWithString:credits] autorelease], @"Credits",
                                                                 utf8(TT_VERSION), @"ApplicationVersion", nil];
    [NSApp orderFrontStandardAboutPanelWithOptions:o];
}
- (NSButton *)button:(NSString *)t action:(SEL)a x:(float)x w:(float)w
{
    return pushButton(t, self, a, NSMakeRect(x, 0, w, 28));
}

- (void)applicationDidFinishLaunching:(NSNotification *)n
{
    NSMenu *bar_ = [[[NSMenu alloc] init] autorelease];
    NSMenuItem *appItem = [[[NSMenuItem alloc] init] autorelease];
    [bar_ addItem:appItem];
    NSMenu *am = [[[NSMenu alloc] initWithTitle:@"TiVoTool"] autorelease];
    [am addItemWithTitle:@"About TiVoTool" action:@selector(about:) keyEquivalent:@""];
    [am addItem:[NSMenuItem separatorItem]];
    NSMenuItem *snd = [am addItemWithTitle:@"Sound Effects" action:@selector(toggleSound:) keyEquivalent:@""];
    NSMenuItem *dis = [am addItemWithTitle:@"Discord Presence" action:@selector(togglePresence:) keyEquivalent:@""];
    [am addItem:[NSMenuItem separatorItem]];
    [am addItemWithTitle:@"Quit TiVoTool" action:@selector(terminate:) keyEquivalent:@"q"];
    [appItem setSubmenu:am];
    NSMenuItem *fileItem = [[[NSMenuItem alloc] init] autorelease];
    [bar_ addItem:fileItem];
    NSMenu *fm = [[[NSMenu alloc] initWithTitle:@"File"] autorelease];
    [fm addItemWithTitle:@"Open Image..." action:@selector(openImage:) keyEquivalent:@"o"];
    [fm addItemWithTitle:@"Image Information" action:@selector(showInfo:) keyEquivalent:@"i"];
    [fm addItemWithTitle:@"Extract Selected..." action:@selector(extract:) keyEquivalent:@"e"];
    [fm addItemWithTitle:@"Extract All..." action:@selector(extractAll:) keyEquivalent:@""];
    [fm addItemWithTitle:@"Back Up..." action:@selector(backup:) keyEquivalent:@"b"];
    [fm addItemWithTitle:@"Restore..." action:@selector(restore:) keyEquivalent:@"r"];
    [fm addItemWithTitle:@"Write File to MFS (replace, or new in a folder)..." action:@selector(replaceFile:) keyEquivalent:@""];
    [fm addItemWithTitle:@"TiVo Remote and Recordings..." action:@selector(tivoWindow:) keyEquivalent:@"t"];
    [fileItem setSubmenu:fm];
    [NSApp setMainMenu:bar_];
    if ([NSApp respondsToSelector:@selector(setAppleMenu:)]) [NSApp performSelector:@selector(setAppleMenu:) withObject:am];

    BOOL sfx = [[NSUserDefaults standardUserDefaults] boolForKey:@"sfx"]; /* off by default */
    tt_sfx_enable(sfx);
    [snd setState:sfx ? NSOnState : NSOffState];
    BOOL dp = [[NSUserDefaults standardUserDefaults] boolForKey:@"discord"];
    [dis setState:dp ? NSOnState : NSOffState];
    for (unsigned i = 0; i < [am numberOfItems]; i++) [[am itemAtIndex:i] setTarget:self];
    for (unsigned i = 0; i < [fm numberOfItems]; i++) [[fm itemAtIndex:i] setTarget:self];

    win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1000, 660)
                                      styleMask:NSTitledWindowMask | NSClosableWindowMask | NSMiniaturizableWindowMask | NSResizableWindowMask
                                        backing:NSBackingStoreBuffered
                                          defer:NO];
    [win setTitle:@"TiVoTool"];
    [win setMinSize:NSMakeSize(760, 420)];
    NSView *cv = [win contentView];
    NSImageView *logo = [[[NSImageView alloc] initWithFrame:NSMakeRect(14, 616, 30, 38)] autorelease];
    NSString *lp = [[NSBundle mainBundle] pathForResource:@"tivo-logo" ofType:@"png"];
    if (lp) [logo setImage:[[[NSImage alloc] initWithContentsOfFile:lp] autorelease]];
    [logo setAutoresizingMask:NSViewMinYMargin];
    [cv addSubview:logo];
    NSString *bt[9] = {@"Open Image...", @"Extract...", @"View Recording", @"Back Up...", @"Restore...", @"Write File...", @"Share", @"Info", @"TiVo..."};
    SEL ba[9] = {@selector(openImage:), @selector(extract:), @selector(viewSelected:), @selector(backup:),
                 @selector(restore:), @selector(replaceFile:), @selector(serve:), @selector(showInfo:), @selector(tivoWindow:)};
    float bw[9] = {110, 90, 120, 92, 92, 110, 70, 60, 80};
    float x = 56;
    for (int i = 0; i < 9; i++) {
        NSButton *b = [self button:bt[i] action:ba[i] x:x w:bw[i]];
        [b setFrameOrigin:NSMakePoint(x, 622)];
        [b setAutoresizingMask:NSViewMinYMargin];
        [cv addSubview:b];
        x += bw[i] + 6;
    }
    NSScrollView *sv = [[[NSScrollView alloc] initWithFrame:NSMakeRect(0, 40, 1000, 570)] autorelease];
    [sv setHasVerticalScroller:YES];
    [sv setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
    tree = [[[NSOutlineView alloc] initWithFrame:[sv bounds]] autorelease];
    NSString *cid[4] = {@"name", @"size", @"date", @"kind"};
    NSString *chd[4] = {@"Name", @"Size", @"Modified", @"Kind"};
    float cw[4] = {470, 100, 150, 80};
    for (int i = 0; i < 4; i++) {
        NSTableColumn *c = [[[NSTableColumn alloc] initWithIdentifier:cid[i]] autorelease];
        [[c headerCell] setStringValue:chd[i]];
        [c setWidth:cw[i]];
        [tree addTableColumn:c];
        if (i == 0) [tree setOutlineTableColumn:c];
    }
    NSMenu *cm = [[[NSMenu alloc] initWithTitle:@"Image"] autorelease];
    [cm setDelegate:self];
    [cm addItemWithTitle:@"Extract..." action:@selector(extract:) keyEquivalent:@""];
    [cm addItemWithTitle:@"Extract All..." action:@selector(extractAll:) keyEquivalent:@""];
    [cm addItem:[NSMenuItem separatorItem]];
    [cm addItemWithTitle:@"View Recording" action:@selector(viewSelected:) keyEquivalent:@""];
    [cm addItem:[NSMenuItem separatorItem]];
    [cm addItemWithTitle:@"Write File to MFS..." action:@selector(replaceFile:) keyEquivalent:@""];
    for (unsigned i = 0; i < [cm numberOfItems]; i++) [[cm itemAtIndex:i] setTarget:self];
    [tree setMenu:cm];
    [tree setDataSource:self];
    [tree setDelegate:self];
    [tree setDoubleAction:@selector(viewSelected:)];
    [tree setTarget:self];
    [sv setDocumentView:tree];
    [cv addSubview:sv];
    status = label(NSMakeRect(12, 10, 640, 18),
                   img ? utf8(img->info) : @"Open a TiVo image, VHD, zip or .tbk/.bak backup (File > Open Image).");
    [status setAutoresizingMask:NSViewWidthSizable | NSViewMaxYMargin];
    [cv addSubview:status];
    bar = [[[NSProgressIndicator alloc] initWithFrame:NSMakeRect(680, 12, 220, 14)] autorelease];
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
    if (!tree) { /* launched by double-clicking a file: the window is not built yet */
        char err[256];
        img = tt_image_open([f fileSystemRepresentation], NULL, err, sizeof err);
        if (img) {
            root = [[TTNode alloc] init];
            root->name = [[f lastPathComponent] retain];
            root->path = [@"/" retain];
            root->isDir = YES;
        }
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

/* any thread */
static void progress_cb(void *ud, uint64_t done, uint64_t total)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    double p = total ? 100.0 * (double)done / (double)total : 0;
    [(TTApp *)ud performSelectorOnMainThread:@selector(setProgress:) withObject:[NSNumber numberWithDouble:p] waitUntilDone:NO];
    [pool release];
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
    [typed release];
    typed = [t retain];
    if ([t isEqualToString:@"76543210"]) {
        [typed release];
        typed = nil;
        NSRunAlertPanel(@"Stack smashing detected! Please buy a new one.", @"", @"OK", nil, nil);
    }
}
@end

int main(int argc, const char **argv)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [TTApplication sharedApplication];
    TTApp *d = [[TTApp alloc] init];
    [NSApp setDelegate:d];
    [NSApp run];
    [pool release];
    return 0;
}
