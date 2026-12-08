#ifndef TT_APM_H
#define TT_APM_H
#include "tt.h"
/* Build the n Apple-partition-map sectors for parts[0..n); parts[0] should be the map itself.
 * le selects the little-endian layout used by Roamio and later. Returns n. */
int tt_apm_build(const tt_part *p, int n, int le, uint8_t *out);
int tt_bak_swapped(tt_bak *b);
#endif
