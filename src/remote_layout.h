/* The on-screen TiVo remote: one table drawn by the macOS, Windows and GTK windows so they look the same.
 * Coordinates are in a 240 x 650 body, origin top left. `key` is a name understood by tt_tivo_remote_legacy / _rpc.
 * Styles: 0 plain, 1 direction pad, 2 red, 3 green, 4 yellow, 5 blue, 6 TiVo button, 7 select dome. */
#ifndef REMOTE_LAYOUT_H
#define REMOTE_LAYOUT_H
#define REMOTE_W 240
#define REMOTE_H 650
#define REMOTE_BODY 0x16202b
typedef struct { const char *label, *key; short x, y, w, h; unsigned char style; } remote_btn;
static const remote_btn REMOTE[] = {
    {"Standby", "standby", 16, 14, 64, 24, 2},        {"Zoom", "zoom", 160, 14, 64, 24, 0},
    {"TiVo", "tivo", 62, 48, 116, 46, 6},
    {"Live TV", "livetv", 20, 106, 94, 28, 0},        {"Guide", "guide", 126, 106, 94, 28, 0},
    {"\xe2\x96\xb2", "up", 88, 146, 64, 34, 1},
    {"\xe2\x97\x80", "left", 26, 182, 58, 66, 1},     {"\xe2\x96\xb6", "right", 156, 182, 58, 66, 1},
    {"SELECT", "select", 88, 186, 64, 58, 7},
    {"\xe2\x96\xbc", "down", 88, 250, 64, 34, 1},
    {"Thumbs \xe2\x96\xbc", "thumbsdown", 20, 294, 70, 28, 2}, {"Info", "info", 98, 294, 44, 28, 0}, {"Thumbs \xe2\x96\xb2", "thumbsup", 150, 294, 70, 28, 3},
    {"Exit", "exit", 20, 330, 64, 26, 0},             {"List", "nowshowing", 88, 330, 64, 26, 0}, {"Rec", "record", 156, 330, 64, 26, 2},
    {"Ch +", "channelup", 20, 366, 100, 28, 0},       {"Ch \xe2\x88\x92", "channeldown", 124, 366, 96, 28, 0},
    {"\xe2\x97\x80\xe2\x97\x80", "reverse", 20, 404, 64, 30, 0}, {"\xe2\x96\xb6", "play", 88, 404, 64, 30, 3}, {"\xe2\x96\xb6\xe2\x96\xb6", "forward", 156, 404, 64, 30, 0},
    {"Replay", "replay", 20, 440, 64, 28, 0},         {"Pause", "pause", 88, 440, 64, 28, 0},     {"Advance", "advance", 156, 440, 64, 28, 0},
    {"Slow", "slow", 88, 474, 64, 26, 0},
    {"1", "1", 20, 510, 64, 28, 0}, {"2", "2", 88, 510, 64, 28, 0}, {"3", "3", 156, 510, 64, 28, 0},
    {"4", "4", 20, 542, 64, 28, 0}, {"5", "5", 88, 542, 64, 28, 0}, {"6", "6", 156, 542, 64, 28, 0},
    {"7", "7", 20, 574, 64, 28, 0}, {"8", "8", 88, 574, 64, 28, 0}, {"9", "9", 156, 574, 64, 28, 0},
    {"Clear", "clear", 20, 606, 64, 28, 0}, {"0", "0", 88, 606, 64, 28, 0}, {"Enter", "enter", 156, 606, 64, 28, 0},
};
#define REMOTE_N ((int)(sizeof REMOTE / sizeof *REMOTE))
/* fill and text colours (0xRRGGBB) per style */
static const unsigned REMOTE_FILL[] = {0x3a4656, 0x516176, 0xc0392b, 0x2e9e55, 0xd4a017, 0x2d6cdf, 0x0f7b8a, 0x6a7a90};
static const unsigned REMOTE_TEXT[] = {0xffffff, 0xffffff, 0xffffff, 0xffffff, 0x101010, 0xffffff, 0xffffff, 0xffffff};
#endif
