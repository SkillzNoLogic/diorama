# M5: a suspended thread that never delivers its context, 2026-12-22

Agent: Suspend-Hang. The results below are Mac only; what the phone showed later is in the next section.

## On the phone, 2026-12-22 night

The patch (`0043`) is in the phone's build. Deepest Sword was started by Steam again and again:

| Build | Starts | Game did not come up |
|---|---|---|
| without `0043` (some with changed Box64 settings) | about 52 | 4 |
| with `0043` | 18 | 0 |

One of the 4 is this bug for certain (`ad1`: `Loading.PreloadManager` in mono waits in `NtGetContextThread`, the main thread sits in
`wait_suspend`). In one the game crashed first and Unity's crash handler hung the same way (`acm2`). `abn2` (no thread dump) and `acm3`
(main thread waits for a job, all workers idle) are **not explained**. 18 good starts can be luck (about 1 in 4 at the old rate).
`suspend_hang` itself has not run on the phone.
Patch: `patches/wine/mp/0043` (ntdll unix side and server, on top of `0042`). No Box64 change.

## Verdict

| Form | Cause | State |
|---|---|---|
| 1. `NtGetContextThread` waits forever (K4) | With a debugger attached, SIGUSR1 gets lost or goes to another thread | Shown on the Mac; for the phone inferred from the same stacks. Fixed for lost signals |
| Found on the way | `usr1_handler` freezes a thread that holds a unix lock, and the sampler then needs that lock | Shown on the Mac, fixed |
| 2. Everybody waits for one section in box64ec (J9, H1) | The section is `mutex_dyndump`, the block-build lock. Why its owner stops is **not proven** | Same picture seen on the Mac only with lldb attached. **Still happens with the patch**, later and less often |

The idea that a thread enters a blocking call before it sees the doorbell was not confirmed: no such
path found in the code, and no hang without a debugger in 300,000 samples (waits, DLLs, fresh code).

## Lost and swapped signals

`build/suspend-hang/signal-misdelivery.c` has no Wine in it: 200 SIGUSR1 to one thread while three others
fault. lldb is attached as in `device-jit-test.sh` (signals passed on). One run each:

| Target | Debugger | Not handled in 50 ms | SIGUSR1 on another thread | SIGBUS on the target |
|---|---|---|---|---|
| running | no | 0 | 0 | 0 |
| in `read()` | no | 0 | 0 | 0 |
| running | lldb | 18 | 12 | 18 |
| in `read()` | lldb | 115 | 16 | 30 |

Likely reason (from memory of the XNU source, not checked): the signal shown to the debugger is kept once
per process (`p_xstat`). If so, StikDebug has the same problem.

## The patch

| Change | For |
|---|---|
| The server sends SIGUSR1 again after 50 ms, then every 100 to 200 ms, until the thread reacts | lost SIGUSR1 |
| It also wakes a thread that sleeps in a server wait, which then raises the signal itself | same |
| SIGUSR2 is raised until it arrives, and ignored if this thread did not raise it | lost or swapped SIGUSR2 |
| SIGSEGV, SIGBUS, SIGILL are ignored if the last exception was a system call | swapped fault signals (33 of 35 in a test had this mark) |
| Inside unix code the suspend waits for the end of the system call. Lock-free waits still stop at once, and so does a thread still inside at the third signal | frozen unix locks |
| The cookie of an earlier suspend is cleared | found by reading, no failure seen |

## Results: `suspend_hang` in tests/pe-exceptions

Hangs / runs. "Full" is the default `HANG_MODE` 415, "basic" is 31 (no file name lookups).

| Test | Before, dynarec | Before, interpreter | After, dynarec | After, interpreter |
|---|---|---|---|---|
| Full, 20,000 samples, no debugger | 9/10 | 9/10 | 0/5 | 0/5 |
| Basic, 3,000 samples, 30 % of SIGUSR1 dropped on purpose (temporary code) | 5/5 | not run | 0/5 * | 0/5 * |
| Full, the same | 5/5 | not run | 0/5 * | not run |
| Basic, 2,000 samples, lldb | 5/5, after 3 to 32 samples | 0/5 | **4/10**, after 480 or more; 3 finished, 3 ran out of time without a verdict | 0/3 |

\* Before the last change (ignored fault signals) was added. An earlier patch version also passed the first
row 10 of 10 in both modes.

The full-mode hangs before the patch are all the unix lock: both threads in `NtQueryAttributesFile`, the
target frozen in `get_dir_case_sensitivity` with its mutex, the sampler waiting for that mutex.

| Regression, after, no debugger | Dynarec | Interpreter |
|---|---|---|
| `suspend_context` (5,000), `suspend_state` (5,000), `suspend_set` | ok | ok |
| `veh_continue`, `cxx`, `nested` | ok | ok |
| `calltest` | 0 failures, 2 of 2 | 0 failures, 2 of 2 |

## Open

- The remaining hangs with lldb. In one, the thread kept answering the signal but never came to the
  doorbell; in others the target owned `mutex_dyndump` or the loader lock. Swapped signals that the patch
  can't recognise are a possible cause, not shown.
- A misdelivered SIGQUIT would end the wrong thread. Handled in `App/Runtime/wi_slots.c` since: a thread without an entry in the
  quitter's list ignores it, and the log counts them. None seen on the phone in 32 starts.
- Read only, not reproduced: box64ec takes `mutex_dyndump` for a fault in native code with `InSimulation`
  0, so the thread can be frozen with the lock.
- A thread that holds a unix lock for more than about 150 ms (a slow `dlopen`) can still be frozen with it.
- `0027` turns off the stack profiler in Steam's web helper. Keep that until this ran on the phone.
