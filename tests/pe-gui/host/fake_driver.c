// A wineuikit.so that does nothing by itself: two.c plays the Windows process behind it.
#include "winios_display.h"
#include "winios_input.h"

#define EXPORT __attribute__((visibility("default")))
EXPORT const struct winios_display_host *fake_host;
EXPORT int fake_running, fake_events, fake_last_x;

EXPORT int __wine_uikit_set_host(const struct winios_display_host *host) { fake_host = host; return 0; }
EXPORT int __wine_uikit_is_running(void) { return fake_running; }
EXPORT int __wine_uikit_pointer_event(int x, int y, unsigned int flags, int wheel) { fake_events++; fake_last_x = x; return 0; }
EXPORT int __wine_uikit_key_event(unsigned int scancode, unsigned int flags) { fake_events++; return 0; }
EXPORT int __wine_uikit_mouse_event(int x, int y, unsigned int flags, int data) { fake_events++; return 0; }
