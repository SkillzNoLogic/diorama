/* WiniOS compat, force-included (-include) into every Box64 core TU on iOS.
 * Only papers over Linux-only *names* so the build can progress; every item here
 * is listed in docs/m2/translator-port.md as real porting work. */
#ifndef WINIOS_DARWIN_COMPAT_H
#define WINIOS_DARWIN_COMPAT_H
#ifdef __APPLE__
#include <time.h>
#ifndef CLOCK_MONOTONIC_COARSE
#define CLOCK_MONOTONIC_COARSE CLOCK_MONOTONIC_RAW_APPROX
#endif
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
#endif
#endif
