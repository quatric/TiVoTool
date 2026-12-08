/* Sound effects (off by default). Platform players live in tt_sfx_mac.m etc.; this file keeps the id table. */
#include "tt.h"
const char *tt_sfx_name(int id)
{
    static const char *n[TT_SFX_COUNT] = {"click", "open", "done", "error", "startup"};
    return id >= 0 && id < TT_SFX_COUNT ? n[id] : "";
}
