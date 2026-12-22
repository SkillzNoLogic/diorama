#ifndef WINIOS_WI_STACKS_H
#define WINIOS_WI_STACKS_H
// Where every thread of the app is, for finding hangs: -wine-stacks-at=<seconds>.

/// Logs all threads `seconds` after the call, and once more 2 s later (a thread that is at the same
/// place both times is stuck or waits). 0: nothing.
void wi_stacks_at(int seconds);
#endif
