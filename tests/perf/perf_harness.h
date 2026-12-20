/* WiniOS performance tests: the shared timing harness of perf.c and perfgui.c.
 *
 * Output, one line per test on stdout (written unbuffered with WriteFile, so a run that is
 * cut off by a timeout still shows what finished):
 *   [perf] <name> <value> <unit>
 * Lines starting with "[perf] #" are comments (PERF_VERBOSE details, skipped tests,
 * checksum mismatches).
 *
 * Every test is a function doing n "units" of work. The harness calls it once with n = 1
 * (warm-up; its return value is the test's checksum), then in batches sized from the
 * measured speed until the per-test time is used up. Run time is bounded by the wall
 * clock and not by an iteration count: a test costs warm-up + first batch + target + at
 * most one more unit, whatever the speed of the machine or emulator.
 *
 * Settings: argv[1] / env PERF_MS = milliseconds per test (default 300),
 *           argv[2] / env PERF_FILTER = only tests whose name contains this,
 *           env PERF_VERBOSE = also print checksums and batch statistics,
 *           env PERF_DELAY_MS = sleep this long before the first test (time to attach a profiler).
 */
#ifndef PERF_HARNESS_H
#define PERF_HARNESS_H

#include <windows.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__arm64ec__) || defined(_M_ARM64EC)
#define PERF_ARCH "arm64ec"
#elif defined(__aarch64__)
#define PERF_ARCH "aarch64"
#elif defined(__x86_64__)
#define PERF_ARCH "x86_64"
#else
#define PERF_ARCH "unknown"
#endif

#define NOINLINE __attribute__((noinline))

typedef uint64_t (*perf_fn)(uint64_t n);

#define PERF_ONESHOT 1   /* call fn(1) exactly once, timed, with no warm-up (cold-code cost) */
#define PERF_CHECK   2   /* the checksum must equal .expect on every architecture */

struct perf_test
{
    const char *name;
    perf_fn     fn;
    unsigned    first;      /* first batch: small enough to take well under 1 s at 1/100 of native speed */
    double      scale;      /* reported value = units * scale / seconds */
    const char *unit;
    int       (*setup)(void);   /* optional; 0 = cannot run here, the test is reported as 0.0 */
    unsigned    flags;
    uint64_t    expect;
};

static volatile uint64_t perf_sink;
static LARGE_INTEGER perf_freq, perf_start;
static double perf_target = 0.3;
static const char *perf_filter;
static int perf_verbose, perf_mismatches;

static void perf_out(const char *fmt, ...)
{
    char buf[512];
    DWORD written;
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    if (n > (int)sizeof(buf) - 2) n = sizeof(buf) - 2;
    buf[n++] = '\n';
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf, n, &written, NULL);
}

static double perf_seconds(LARGE_INTEGER from, LARGE_INTEGER to)
{
    return (double)(to.QuadPart - from.QuadPart) / (double)perf_freq.QuadPart;
}

static void perf_init(int argc, char **argv, const char *what)
{
    const char *ms = argc > 1 ? argv[1] : getenv("PERF_MS");
    const char *filter = argc > 2 ? argv[2] : getenv("PERF_FILTER");

    QueryPerformanceFrequency(&perf_freq);
    QueryPerformanceCounter(&perf_start);
    if (ms && atof(ms) >= 1.0) perf_target = atof(ms) / 1000.0;
    if (filter && *filter) perf_filter = filter;
    perf_verbose = getenv("PERF_VERBOSE") != NULL;
    if (getenv("PERF_DELAY_MS")) Sleep(atoi(getenv("PERF_DELAY_MS")));
    perf_out("[perf] %sarch %s ptr %d qpf %lld", what, PERF_ARCH, (int)sizeof(void *) * 8,
             (long long)perf_freq.QuadPart);
    if (perf_verbose)
        perf_out("[perf] # %.0f ms per test, filter %s", perf_target * 1000.0, perf_filter ? perf_filter : "(none)");
}

static void perf_run(const struct perf_test *t)
{
    LARGE_INTEGER t0, prev, now;
    uint64_t check, batch, units = 0, batches = 0;
    double elapsed, dt;

    if (perf_filter && !strstr(t->name, perf_filter)) return;
    if (t->setup && !t->setup())
    {
        perf_out("[perf] %s 0.0 %s", t->name, t->unit);
        perf_out("[perf] # %s skipped: setup failed (error %lu)", t->name, GetLastError());
        return;
    }

    if (t->flags & PERF_ONESHOT)
    {
        QueryPerformanceCounter(&t0);
        check = t->fn(1);
        QueryPerformanceCounter(&now);
        elapsed = perf_seconds(t0, now);
        units = batches = 1;
    }
    else
    {
        check = t->fn(1);
        batch = t->first ? t->first : 1;
        QueryPerformanceCounter(&t0);
        prev = t0;
        for (;;)
        {
            double want, next;

            perf_sink += t->fn(batch);
            QueryPerformanceCounter(&now);
            dt = perf_seconds(prev, now);
            elapsed = perf_seconds(t0, now);
            prev = now;
            units += batch;
            batches++;
            if (elapsed >= perf_target) break;
            /* next batch: about a tenth of the test time, never more than what is left */
            want = perf_target / 10.0;
            if (want > perf_target - elapsed) want = perf_target - elapsed;
            next = dt > 0.0 ? (double)batch * want / dt : (double)batch * 8.0;
            if (next > (double)batch * 8.0) next = (double)batch * 8.0;
            batch = next < 1.0 ? 1 : (uint64_t)next;
        }
    }
    perf_sink += check;
    if (elapsed <= 0.0) elapsed = 1.0 / (double)perf_freq.QuadPart;
    perf_out("[perf] %s %.1f %s", t->name, (double)units * t->scale / elapsed, t->unit);
    if (perf_verbose)
        perf_out("[perf] # %s checksum %016llx units %llu batches %llu seconds %.3f", t->name,
                 (unsigned long long)check, (unsigned long long)units, (unsigned long long)batches, elapsed);
    if ((t->flags & PERF_CHECK) && check != t->expect)
    {
        perf_mismatches++;
        perf_out("[perf] # CHECKSUM MISMATCH %s: got %016llx, expected %016llx", t->name,
                 (unsigned long long)check, (unsigned long long)t->expect);
    }
}

static void perf_finish(void)
{
    LARGE_INTEGER now;

    QueryPerformanceCounter(&now);
    if (perf_mismatches) perf_out("[perf] # %d checksum mismatch(es): wrong results on this CPU/emulator", perf_mismatches);
    perf_out("[perf] total %.2f s", perf_seconds(perf_start, now));
    perf_out("[perf] done");
}

#endif /* PERF_HARNESS_H */
