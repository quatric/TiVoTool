/* The on-screen TiVo remote: one table drawn by the macOS, Windows and GTK windows so they look the same.
 * Coordinates are in a 240 x 580 body, origin top left. `key` is a name understood by tt_tivo_remote_legacy / _rpc.
 * Styles: 0 plain, 1 direction pad, 2 red, 3 green, 4 yellow, 5 blue, 6 TiVo button, 7 select dome. */
#ifndef REMOTE_LAYOUT_H
#define REMOTE_LAYOUT_H
#define REMOTE_W    240
#define REMOTE_H    580
#define REMOTE_BODY 0x16202b
typedef struct {
    const char *label, *key;
    short x, y, w, h;
    unsigned char style;
} remote_btn;
static const remote_btn REMOTE[] = {
    {"Standby", "standby", 16, 12, 64, 22, 2},
    {"Zoom", "zoom", 160, 12, 64, 22, 0},
    {"TiVo", "tivo", 62, 40, 116, 40, 6},
    {"Live TV", "livetv", 20, 90, 94, 26, 0},
    {"Guide", "guide", 126, 90, 94, 26, 0},
    {"\xe2\x96\xb2", "up", 88, 124, 64, 30, 1},
    {"\xe2\x97\x80", "left", 26, 156, 58, 58, 1},
    {"\xe2\x96\xb6", "right", 156, 156, 58, 58, 1},
    {"SELECT", "select", 88, 159, 64, 52, 7},
    {"\xe2\x96\xbc", "down", 88, 216, 64, 30, 1},
    {"Thumbs \xe2\x96\xbc", "thumbsdown", 20, 254, 70, 26, 2},
    {"Info", "info", 98, 254, 44, 26, 0},
    {"Thumbs \xe2\x96\xb2", "thumbsup", 150, 254, 70, 26, 3},
    {"Exit", "exit", 20, 286, 64, 24, 0},
    {"List", "nowshowing", 88, 286, 64, 24, 0},
    {"Rec", "record", 156, 286, 64, 24, 2},
    {"Ch +", "channelup", 20, 316, 100, 26, 0},
    {"Ch \xe2\x88\x92", "channeldown", 124, 316, 96, 26, 0},
    {"\xe2\x97\x80\xe2\x97\x80", "reverse", 20, 350, 64, 28, 0},
    {"\xe2\x96\xb6", "play", 88, 350, 64, 28, 3},
    {"\xe2\x96\xb6\xe2\x96\xb6", "forward", 156, 350, 64, 28, 0},
    {"Replay", "replay", 20, 384, 64, 26, 0},
    {"Pause", "pause", 88, 384, 64, 26, 0},
    {"Advance", "advance", 156, 384, 64, 26, 0},
    {"Slow", "slow", 88, 414, 64, 24, 0},
    {"1", "1", 20, 448, 64, 26, 0},
    {"2", "2", 88, 448, 64, 26, 0},
    {"3", "3", 156, 448, 64, 26, 0},
    {"4", "4", 20, 478, 64, 26, 0},
    {"5", "5", 88, 478, 64, 26, 0},
    {"6", "6", 156, 478, 64, 26, 0},
    {"7", "7", 20, 508, 64, 26, 0},
    {"8", "8", 88, 508, 64, 26, 0},
    {"9", "9", 156, 508, 64, 26, 0},
    {"Clear", "clear", 20, 538, 64, 26, 0},
    {"0", "0", 88, 538, 64, 26, 0},
    {"Enter", "enter", 156, 538, 64, 26, 0},
};
#define REMOTE_N ((int)(sizeof REMOTE / sizeof *REMOTE))
/* fill and text colours (0xRRGGBB) per style */
static const unsigned REMOTE_FILL[] = {0x3a4656, 0x516176, 0xc0392b, 0x2e9e55, 0xd4a017, 0x2d6cdf, 0x0f7b8a, 0x6a7a90};
static const unsigned REMOTE_TEXT[] = {0xffffff, 0xffffff, 0xffffff, 0xffffff, 0x101010, 0xffffff, 0xffffff, 0xffffff};
#endif
