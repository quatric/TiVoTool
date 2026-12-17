/* Included into every legacy (Mac OS X 10.3 to 10.8) compile with -include: things the 10.4u SDK headers lack. */
#ifndef LEGACY_COMPAT_H
#define LEGACY_COMPAT_H
#include <stddef.h>
#include <string.h>

/* strnlen arrived in Mac OS X 10.7 */
static inline size_t legacy_strnlen(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n && s[i])
        i++;
    return i;
}
#define strnlen legacy_strnlen

#endif
