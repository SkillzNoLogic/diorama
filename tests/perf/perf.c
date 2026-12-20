/* WiniOS CPU / runtime micro-benchmarks (console). Docs: docs/perf/benchmarks.md
 *
 * One line per test: "[perf] <name> <value> <unit>" (see perf_harness.h for the timing
 * rules and the settings PERF_MS / PERF_FILTER / PERF_VERBOSE). Built for x86_64 (runs
 * through box64ec), aarch64 (native baseline) and arm64ec by build.sh.
 *
 * Three kinds of test:
 *   - code that is all inside this exe (crc32 ... simd_pd, xorcopy_1M, coldcode_*): on
 *     x86_64 this is what Box64 translates or interprets;
 *   - calls into the C runtime (mem*, str*, malloc, snprintf, libm, qsort): the callee is
 *     Wine's native ARM64EC ucrtbase, so these measure the emulated-to-native call
 *     transition plus native work (qsort also the callback back into emulated code);
 *   - Win32 calls, from user-mode only ones (GetTickCount) to syscalls into Wine's Unix
 *     side (NtQueryPerformanceCounter, file I/O) and wineserver requests (events).
 *
 * Tests marked PERF_CHECK return the same checksum on every architecture; a mismatch
 * means wrong results (an emulator bug), not a slow run.
 */
#include "perf_harness.h"
#include <math.h>

#pragma STDC FP_CONTRACT OFF   /* no fused multiply-add: same float results on x86_64 and aarch64 */

#if defined(__x86_64__) && !defined(__arm64ec__)
#include <emmintrin.h>
#define SIMD_SSE2 1
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#define SIMD_NEON 1
#endif

#define MB 0x100000u
#define SLACK 0x10000u

static uint8_t *buf_a, *buf_b, *buf_c, *buf_s;      /* 1 MB each + slack; buf_s has no zero byte */

static uint64_t rng_state = 0x9E3779B97F4A7C15ull;
static uint64_t rng(void)
{
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 0x2545F4914F6CDD1Dull;
}

/* ---- integer hashing --------------------------------------------------------------------- */

static uint32_t crc_tab[256];

static uint32_t crc32_buf(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    while (n--) crc = crc_tab[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

static uint64_t t_crc32(uint64_t n)     /* unit: 16 KB */
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++) acc += crc32_buf((uint32_t)i, buf_a + (i & 63) * 16384, 16384);
    return acc;
}

static const uint32_t sha_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
static const uint32_t sha_iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };

#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(uint32_t st[8], const uint8_t *p)
{
    uint32_t w[64], a, b, c, d, e, f, g, h, t1, t2;
    int i;

    for (i = 0; i < 16; i++, p += 4)
        w[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    for (; i < 64; i++)
        w[i] = w[i - 16] + w[i - 7] + (ROR32(w[i - 15], 7) ^ ROR32(w[i - 15], 18) ^ (w[i - 15] >> 3))
               + (ROR32(w[i - 2], 17) ^ ROR32(w[i - 2], 19) ^ (w[i - 2] >> 10));
    a = st[0]; b = st[1]; c = st[2]; d = st[3]; e = st[4]; f = st[5]; g = st[6]; h = st[7];
    for (i = 0; i < 64; i++)
    {
        t1 = h + (ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25)) + ((e & f) ^ (~e & g)) + sha_k[i] + w[i];
        t2 = (ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d; st[4] += e; st[5] += f; st[6] += g; st[7] += h;
}

static uint64_t t_sha256(uint64_t n)    /* unit: 4 KB = 64 blocks */
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++)
    {
        const uint8_t *p = buf_a + (i & 255) * 4096;
        uint32_t st[8];
        int k;
        memcpy(st, sha_iv, sizeof(st));
        st[0] ^= (uint32_t)i;
        for (k = 0; k < 64; k++) sha256_block(st, p + k * 64);
        acc += st[0] ^ ((uint64_t)st[7] << 32);
    }
    return acc;
}

/* self-test with the standard vectors: checks the code and whatever executes it */
static int setup_hash(void)
{
    static const uint8_t abc[64] = { 'a', 'b', 'c', 0x80, [63] = 24 };
    uint32_t st[8], c, i;
    int k;

    for (i = 0; i < 256; i++)
    {
        for (c = i, k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_tab[i] = c;
    }
    memcpy(st, sha_iv, sizeof(st));
    sha256_block(st, abc);
    if (crc32_buf(0, (const uint8_t *)"123456789", 9) != 0xCBF43926u || st[0] != 0xba7816bfu || st[7] != 0xf20015adu)
    {
        perf_mismatches++;
        perf_out("[perf] # CHECKSUM MISMATCH hash self-test: crc32 %08x sha256 %08x..%08x",
                 crc32_buf(0, (const uint8_t *)"123456789", 9), st[0], st[7]);
    }
    return 1;
}

static uint64_t t_divmod(uint64_t n)    /* unit: 64 x (one 64-bit unsigned and one 32-bit signed division) */
{
    uint64_t acc = 0, i;
    int k;
    for (i = 0; i < n; i++)
    {
        uint64_t s = 0x9E3779B97F4A7C15ull + i;
        for (k = 0; k < 64; k++)
        {
            uint64_t d = (s >> 41) | 1, q = s / d, r = s % d;
            int32_t a = (int32_t)(s >> 7), b = (int32_t)(r | 3);
            acc += q + r + (uint64_t)(int64_t)(a / b);
            acc ^= (uint32_t)(a % b);
            s = s * 6364136223846793005ull + 1442695040888963407ull;
        }
    }
    return acc;
}

/* ---- sorting ----------------------------------------------------------------------------- */

#define SORT_N 2048
static uint32_t sort_src[SORT_N], sort_work[SORT_N];

static int cmp_u32(const void *pa, const void *pb)
{
    uint32_t a = *(const uint32_t *)pa, b = *(const uint32_t *)pb;
    return (a > b) - (a < b);
}

static void sort_u32(uint32_t *a, int lo, int hi)   /* quicksort, median of three, insertion sort below 13 */
{
    uint32_t p, t;
    int i, j;

    while (hi - lo > 12)
    {
        int mid = lo + (hi - lo) / 2;
        if (a[mid] < a[lo]) { t = a[mid]; a[mid] = a[lo]; a[lo] = t; }
        if (a[hi] < a[lo]) { t = a[hi]; a[hi] = a[lo]; a[lo] = t; }
        if (a[hi] < a[mid]) { t = a[hi]; a[hi] = a[mid]; a[mid] = t; }
        p = a[mid];
        i = lo; j = hi;
        while (i <= j)
        {
            while (a[i] < p) i++;
            while (a[j] > p) j--;
            if (i <= j) { t = a[i]; a[i] = a[j]; a[j] = t; i++; j--; }
        }
        if (j - lo < hi - i) { sort_u32(a, lo, j); lo = i; }
        else { sort_u32(a, i, hi); hi = j; }
    }
    for (i = lo + 1; i <= hi; i++)
    {
        t = a[i];
        for (j = i - 1; j >= lo && a[j] > t; j--) a[j + 1] = a[j];
        a[j + 1] = t;
    }
}

static uint64_t sort_check(uint64_t i)
{
    uint64_t acc = 0;
    int k;
    (void)i;
    for (k = 0; k < SORT_N; k += 61) acc = acc * 31 + sort_work[k];
    return acc + sort_work[SORT_N - 1];
}

static void sort_fill(uint64_t i)
{
    uint32_t x = (uint32_t)i * 0x9E3779B9u;
    int k;
    for (k = 0; k < SORT_N; k++) sort_work[k] = sort_src[k] ^ x;
}

static uint64_t t_sort_qsort(uint64_t n)    /* unit: one sort of 2048 uint32; the compare function is a callback from the CRT */
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++)
    {
        sort_fill(i);
        qsort(sort_work, SORT_N, sizeof(uint32_t), cmp_u32);
        acc += sort_check(i);
    }
    return acc;
}

static uint64_t t_sort_inline(uint64_t n)   /* unit: the same sort with everything inside the exe */
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++)
    {
        sort_fill(i);
        sort_u32(sort_work, 0, SORT_N - 1);
        acc += sort_check(i);
    }
    return acc;
}

static int setup_sort(void)
{
    int k;
    for (k = 0; k < SORT_N; k++) sort_src[k] = (uint32_t)(rng() >> 32);
    return 1;
}

/* ---- calls: recursion, bytecode dispatch, virtual calls -------------------------------------- */

#define FIB_N 20
#define FIB_CALLS 21891      /* calls made by fib(20) */

#ifdef __clang__
__attribute__((disable_tail_calls))     /* keep both recursive calls: no loop conversion */
#endif
NOINLINE static uint32_t fib(uint32_t n)
{
    return n < 2 ? n : fib(n - 1) + fib(n - 2);
}

static volatile uint32_t fib_n = FIB_N;

static uint64_t t_fib(uint64_t n)
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++) acc += fib(fib_n) + i;
    return acc;
}

enum { OP_LOADI, OP_ADD, OP_SUB, OP_MUL, OP_XOR, OP_SHRI, OP_ANDI, OP_LOAD, OP_STORE, OP_DEC, OP_JNZ, OP_HALT, OP_COUNT };
#define INS(op, a, b, c) ((uint32_t)(op) | ((uint32_t)(a) << 8) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 24))
#define VM_LOOPS 250
#define VM_OPS (3 + 10 * VM_LOOPS + 1)      /* instructions executed by one run of vm_code */

static uint32_t vm_code[] = {
    INS(OP_LOADI, 0, VM_LOOPS & 0xff, VM_LOOPS >> 8),   /* r0 = loop counter */
    INS(OP_LOADI, 1, 1, 0),
    INS(OP_LOADI, 2, 31, 0),
    INS(OP_MUL, 1, 1, 2),                               /* 3: loop */
    INS(OP_ADD, 1, 1, 0),
    INS(OP_SHRI, 4, 1, 7),
    INS(OP_XOR, 1, 1, 4),
    INS(OP_ANDI, 5, 1, 63),
    INS(OP_LOAD, 7, 5, 0),
    INS(OP_SUB, 7, 7, 1),
    INS(OP_STORE, 5, 7, 0),
    INS(OP_DEC, 0, 0, 0),
    INS(OP_JNZ, 0, 3, 0),
    INS(OP_HALT, 0, 0, 0),
};

NOINLINE static uint64_t vm_run_switch(uint64_t seed)
{
    uint64_t r[8] = { 0 }, mem[64];
    uint32_t pc = 0;
    int k;

    for (k = 0; k < 64; k++) mem[k] = seed + k;
    for (;;)
    {
        uint32_t ins = vm_code[pc++];
        unsigned a = (ins >> 8) & 7, b = (ins >> 16) & 0xff, c = ins >> 24;
        switch (ins & 0xff)
        {
        case OP_LOADI: r[a] = b | (c << 8); break;
        case OP_ADD:   r[a] = r[b & 7] + r[c & 7]; break;
        case OP_SUB:   r[a] = r[b & 7] - r[c & 7]; break;
        case OP_MUL:   r[a] = r[b & 7] * r[c & 7]; break;
        case OP_XOR:   r[a] = r[b & 7] ^ r[c & 7]; break;
        case OP_SHRI:  r[a] = r[b & 7] >> (c & 63); break;
        case OP_ANDI:  r[a] = r[b & 7] & c; break;
        case OP_LOAD:  r[a] = mem[r[b & 7] & 63]; break;
        case OP_STORE: mem[r[a] & 63] = r[b & 7]; break;
        case OP_DEC:   r[a]--; break;
        case OP_JNZ:   if (r[a]) pc = b; break;
        default:       return r[1] ^ mem[r[1] & 63];
        }
    }
}

struct vm { uint64_t r[8], mem[64]; uint32_t pc, halt; };
typedef void (*vm_handler)(struct vm *v, uint32_t ins);
#define VA ((ins >> 8) & 7)
#define VB ((ins >> 16) & 0xff)
#define VC (ins >> 24)
static void h_loadi(struct vm *v, uint32_t ins) { v->r[VA] = VB | (VC << 8); }
static void h_add(struct vm *v, uint32_t ins)   { v->r[VA] = v->r[VB & 7] + v->r[VC & 7]; }
static void h_sub(struct vm *v, uint32_t ins)   { v->r[VA] = v->r[VB & 7] - v->r[VC & 7]; }
static void h_mul(struct vm *v, uint32_t ins)   { v->r[VA] = v->r[VB & 7] * v->r[VC & 7]; }
static void h_xor(struct vm *v, uint32_t ins)   { v->r[VA] = v->r[VB & 7] ^ v->r[VC & 7]; }
static void h_shri(struct vm *v, uint32_t ins)  { v->r[VA] = v->r[VB & 7] >> (VC & 63); }
static void h_andi(struct vm *v, uint32_t ins)  { v->r[VA] = v->r[VB & 7] & VC; }
static void h_load(struct vm *v, uint32_t ins)  { v->r[VA] = v->mem[v->r[VB & 7] & 63]; }
static void h_store(struct vm *v, uint32_t ins) { v->mem[v->r[VA] & 63] = v->r[VB & 7]; }
static void h_dec(struct vm *v, uint32_t ins)   { v->r[VA]--; }
static void h_jnz(struct vm *v, uint32_t ins)   { if (v->r[VA]) v->pc = VB; }
static void h_halt(struct vm *v, uint32_t ins)  { (void)ins; v->halt = 1; }
static vm_handler vm_handlers[OP_COUNT];

NOINLINE static uint64_t vm_run_indirect(uint64_t seed)
{
    struct vm v;
    int k;

    memset(&v, 0, sizeof(v));
    for (k = 0; k < 64; k++) v.mem[k] = seed + k;
    while (!v.halt)
    {
        uint32_t ins = vm_code[v.pc++];
        vm_handlers[ins & 0xff](&v, ins);
    }
    return v.r[1] ^ v.mem[v.r[1] & 63];
}

static int setup_vm(void)
{
    static const vm_handler h[OP_COUNT] = { h_loadi, h_add, h_sub, h_mul, h_xor, h_shri, h_andi,
                                            h_load, h_store, h_dec, h_jnz, h_halt };
    memcpy(vm_handlers, h, sizeof(h));
    return 1;
}

static uint64_t t_vm_switch(uint64_t n)     /* unit: 2504 bytecode instructions, switch dispatch */
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++) acc += vm_run_switch(i);
    return acc;
}

static uint64_t t_vm_indirect(uint64_t n)   /* unit: the same program, one indirect call per instruction */
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++) acc += vm_run_indirect(i);
    return acc;
}

/* C++-style objects: a vtable pointer per object, three classes, two virtual methods */
struct obj;
struct obj_vtbl { uint64_t (*step)(struct obj *o); uint64_t (*peek)(const struct obj *o); };
struct obj { const struct obj_vtbl *vt; uint64_t s; };
static uint64_t a_step(struct obj *o) { o->s = o->s * 6364136223846793005ull + 1; return o->s >> 32; }
static uint64_t a_peek(const struct obj *o) { return o->s & 0xff; }
static uint64_t b_step(struct obj *o) { o->s ^= o->s << 13; o->s ^= o->s >> 7; o->s ^= o->s << 17; return o->s; }
static uint64_t b_peek(const struct obj *o) { return o->s >> 56; }
static uint64_t c_step(struct obj *o) { o->s += 0x9E3779B97F4A7C15ull; return o->s ^ (o->s >> 29); }
static uint64_t c_peek(const struct obj *o) { return (o->s >> 20) & 0xfff; }
static const struct obj_vtbl obj_vtbls[3] = { { a_step, a_peek }, { b_step, b_peek }, { c_step, c_peek } };
#define OBJ_N 64
static struct obj objs[OBJ_N];

static int setup_vcall(void)
{
    int k;
    for (k = 0; k < OBJ_N; k++) objs[k].vt = &obj_vtbls[(rng() >> 33) % 3];
    return 1;
}

static uint64_t t_vcall(uint64_t n)     /* unit: 128 virtual calls */
{
    uint64_t acc = 0, i;
    int k;
    for (i = 0; i < n; i++)
    {
        for (k = 0; k < OBJ_N; k++) objs[k].s = (k + 1) * 0x9E3779B97F4A7C15ull + i;
        for (k = 0; k < OBJ_N; k++)
        {
            acc += objs[k].vt->step(&objs[k]);
            acc ^= objs[k].vt->peek(&objs[k]);
        }
    }
    return acc;
}

/* ---- scalar double ----------------------------------------------------------------------- */

#define NBODY_STEPS 10
static const double nbody_init[5][7] = {    /* x y z vx vy vz mass (Sun, Jupiter, Saturn, Uranus, Neptune) */
    { 0, 0, 0, 0, 0, 0, 39.47841760435743 },
    { 4.84143144246472090e+00, -1.16032004402742839e+00, -1.03622044471123109e-01,
      1.66007664274403694e-03 * 365.24, 7.69901118419740425e-03 * 365.24, -6.90460016972063023e-05 * 365.24,
      9.54791938424326609e-04 * 39.47841760435743 },
    { 8.34336671824457987e+00, 4.12479856412430479e+00, -4.03523417114321381e-01,
      -2.76742510726862411e-03 * 365.24, 4.99852801234917238e-03 * 365.24, 2.30417297573763929e-05 * 365.24,
      2.85885980666130812e-04 * 39.47841760435743 },
    { 1.28943695621391310e+01, -1.51111514016986312e+01, -2.23307578892655734e-01,
      2.96460137564761618e-03 * 365.24, 2.37847173959480950e-03 * 365.24, -2.96589568540237556e-05 * 365.24,
      4.36624404335156298e-05 * 39.47841760435743 },
    { 1.53796971148509165e+01, -2.59193146099879641e+01, 1.79258772950371181e-01,
      2.68067772490389322e-03 * 365.24, 1.62824170038242295e-03 * 365.24, -9.51592254519715870e-05 * 365.24,
      5.15138902046611451e-05 * 39.47841760435743 } };

static uint64_t t_nbody(uint64_t n)     /* unit: 10 time steps of 5 bodies (100 pair interactions, each with a sqrt and a division) */
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++)
    {
        double b[5][7], dt = 0.01 + (double)(i & 3) * 1e-7, e = 0.0;
        int s, j, k;

        memcpy(b, nbody_init, sizeof(b));
        for (s = 0; s < NBODY_STEPS; s++)
        {
            for (j = 0; j < 5; j++)
                for (k = j + 1; k < 5; k++)
                {
                    double dx = b[j][0] - b[k][0], dy = b[j][1] - b[k][1], dz = b[j][2] - b[k][2];
                    double d2 = dx * dx + dy * dy + dz * dz;
                    double mag = dt / (d2 * __builtin_sqrt(d2));
                    b[j][3] -= dx * b[k][6] * mag; b[j][4] -= dy * b[k][6] * mag; b[j][5] -= dz * b[k][6] * mag;
                    b[k][3] += dx * b[j][6] * mag; b[k][4] += dy * b[j][6] * mag; b[k][5] += dz * b[j][6] * mag;
                }
            for (j = 0; j < 5; j++)
            {
                b[j][0] += dt * b[j][3]; b[j][1] += dt * b[j][4]; b[j][2] += dt * b[j][5];
            }
        }
        for (j = 0; j < 5; j++) e += 0.5 * b[j][6] * (b[j][3] * b[j][3] + b[j][4] * b[j][4] + b[j][5] * b[j][5]);
        acc += (uint64_t)(int64_t)(e * 1e9);
    }
    return acc;
}

static uint64_t t_mandelbrot(uint64_t n)    /* unit: one 32 x 32 frame, at most 64 iterations per pixel */
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++)
    {
        double shift = (double)(i & 7) * 1e-9;
        int x, y, it;
        for (y = 0; y < 32; y++)
            for (x = 0; x < 32; x++)
            {
                double cr = -2.0 + x * (3.0 / 32) + shift, ci = -1.5 + y * (3.0 / 32), zr = 0.0, zi = 0.0;
                for (it = 0; it < 64 && zr * zr + zi * zi <= 4.0; it++)
                {
                    double t = zr * zr - zi * zi + cr;
                    zi = 2.0 * zr * zi + ci;
                    zr = t;
                }
                acc += it;
            }
    }
    return acc;
}

static uint64_t t_libm(uint64_t n)      /* unit: 16 x (sin, exp, log, pow) from the C runtime */
{
    uint64_t i;
    double sum = 0.0;
    int k;
    for (i = 0; i < n; i++)
        for (k = 0; k < 16; k++)
        {
            double x = 0.1 + k * 0.37 + (double)(i & 15) * 1e-6;
            sum += sin(x) + exp(x * 0.1) + log(x + 1.0) + pow(x, 1.5);
        }
    return (uint64_t)(int64_t)(sum * 1e6);
}

/* ---- packed SIMD: SSE2 on x86_64, the same operations with NEON on ARM -------------------- */

#define SIMD_INT_N 65536
#define SIMD_FLT_N 4096
#define SIMD_DBL_N 2048
static float flt_x[SIMD_FLT_N] __attribute__((aligned(16))), flt_y[SIMD_FLT_N] __attribute__((aligned(16))),
             flt_z[SIMD_FLT_N] __attribute__((aligned(16)));
static double dbl_x[SIMD_DBL_N] __attribute__((aligned(16))), dbl_y[SIMD_DBL_N] __attribute__((aligned(16))),
              dbl_z[SIMD_DBL_N] __attribute__((aligned(16)));

/* per 16 bytes: alpha blend a and b in 16-bit lanes (unpack, multiply, shift, pack), saturating
 * add, signed compare + mask, rounding average, sum of absolute differences, aligned store */
NOINLINE static uint64_t simd_int_pass(const uint8_t *a, const uint8_t *b, uint8_t *d, size_t n, unsigned w)
{
    size_t k;
#if defined(SIMD_SSE2)
    const __m128i zero = _mm_setzero_si128(), vw = _mm_set1_epi16((short)w), vi = _mm_set1_epi16((short)(256 - w));
    __m128i sad = zero;
    for (k = 0; k < n; k += 16)
    {
        __m128i va = _mm_load_si128((const __m128i *)(a + k)), vb = _mm_loadu_si128((const __m128i *)(b + k));
        __m128i lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(va, zero), vw),
                                                  _mm_mullo_epi16(_mm_unpacklo_epi8(vb, zero), vi)), 8);
        __m128i hi = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(va, zero), vw),
                                                  _mm_mullo_epi16(_mm_unpackhi_epi8(vb, zero), vi)), 8);
        __m128i c = _mm_adds_epu8(_mm_packus_epi16(lo, hi), va);
        __m128i m = _mm_cmpgt_epi8(vb, c);
        c = _mm_xor_si128(c, _mm_and_si128(m, vb));
        c = _mm_avg_epu8(c, vb);
        sad = _mm_add_epi64(sad, _mm_sad_epu8(c, va));
        _mm_store_si128((__m128i *)(d + k), c);
    }
    return (uint64_t)_mm_cvtsi128_si64(sad) + (uint64_t)_mm_cvtsi128_si64(_mm_srli_si128(sad, 8));
#elif defined(SIMD_NEON)
    const uint16x8_t vw = vdupq_n_u16((uint16_t)w), vi = vdupq_n_u16((uint16_t)(256 - w));
    uint64x2_t sad = vdupq_n_u64(0);
    for (k = 0; k < n; k += 16)
    {
        uint8x16_t va = vld1q_u8(a + k), vb = vld1q_u8(b + k);
        uint16x8_t lo = vshrq_n_u16(vaddq_u16(vmulq_u16(vmovl_u8(vget_low_u8(va)), vw),
                                              vmulq_u16(vmovl_u8(vget_low_u8(vb)), vi)), 8);
        uint16x8_t hi = vshrq_n_u16(vaddq_u16(vmulq_u16(vmovl_u8(vget_high_u8(va)), vw),
                                              vmulq_u16(vmovl_u8(vget_high_u8(vb)), vi)), 8);
        uint8x16_t c = vqaddq_u8(vcombine_u8(vqmovun_s16(vreinterpretq_s16_u16(lo)),
                                             vqmovun_s16(vreinterpretq_s16_u16(hi))), va);
        uint8x16_t m = vcgtq_s8(vreinterpretq_s8_u8(vb), vreinterpretq_s8_u8(c));
        c = veorq_u8(c, vandq_u8(m, vb));
        c = vrhaddq_u8(c, vb);
        sad = vaddq_u64(sad, vpaddlq_u32(vpaddlq_u16(vpaddlq_u8(vabdq_u8(c, va)))));
        vst1q_u8(d + k, c);
    }
    return vgetq_lane_u64(sad, 0) + vgetq_lane_u64(sad, 1);
#else
    uint64_t sad = 0;
    for (k = 0; k < n; k++)
    {
        unsigned c = ((a[k] * w + b[k] * (256 - w)) & 0xffff) >> 8, s;
        s = c + a[k]; c = s > 255 ? 255 : s;
        if ((int8_t)b[k] > (int8_t)c) c ^= b[k];
        c = (c + b[k] + 1) >> 1;
        sad += c > a[k] ? c - a[k] : a[k] - c;
        d[k] = (uint8_t)c;
    }
    return sad;
#endif
}

static uint64_t t_simd_int(uint64_t n)      /* unit: 64 KB of each input */
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++)
        acc += simd_int_pass(buf_a + (i & 7) * SIMD_INT_N, buf_b + (i & 7) * SIMD_INT_N + 1, buf_c,
                             SIMD_INT_N, 1 + (unsigned)(i % 255));
    return acc + buf_c[SIMD_INT_N - 1];
}

/* per 4 floats: multiply-add, min/max clamp, sqrt, divide, truncating float -> int32 */
NOINLINE static uint64_t simd_ps_pass(const float *x, const float *y, float *z, size_t n, float a)
{
    float s[4], q[4];
    int32_t iv[4];
    size_t k;
#if defined(SIMD_SSE2)
    const __m128 va = _mm_set1_ps(a), half = _mm_set1_ps(0.5f), lo = _mm_set1_ps(0.25f), hi = _mm_set1_ps(1.5f),
                 one = _mm_set1_ps(1.0f), scale = _mm_set1_ps(1024.0f);
    __m128 s1 = _mm_setzero_ps(), s2 = _mm_setzero_ps();
    __m128i isum = _mm_setzero_si128();
    for (k = 0; k < n; k += 4)
    {
        __m128 vx = _mm_load_ps(x + k), vy = _mm_load_ps(y + k);
        __m128 t = _mm_add_ps(_mm_mul_ps(vy, half), _mm_mul_ps(vx, va)), r;
        t = _mm_min_ps(_mm_max_ps(t, lo), hi);
        s1 = _mm_add_ps(s1, _mm_mul_ps(t, vx));
        r = _mm_div_ps(_mm_sqrt_ps(t), _mm_add_ps(vx, one));
        s2 = _mm_add_ps(s2, r);
        isum = _mm_add_epi32(isum, _mm_cvttps_epi32(_mm_mul_ps(t, scale)));
        _mm_store_ps(z + k, r);
    }
    _mm_storeu_ps(s, s1); _mm_storeu_ps(q, s2); _mm_storeu_si128((__m128i *)iv, isum);
#elif defined(SIMD_NEON)
    const float32x4_t va = vdupq_n_f32(a), half = vdupq_n_f32(0.5f), lo = vdupq_n_f32(0.25f), hi = vdupq_n_f32(1.5f),
                      one = vdupq_n_f32(1.0f), scale = vdupq_n_f32(1024.0f);
    float32x4_t s1 = vdupq_n_f32(0.0f), s2 = vdupq_n_f32(0.0f);
    int32x4_t isum = vdupq_n_s32(0);
    for (k = 0; k < n; k += 4)
    {
        float32x4_t vx = vld1q_f32(x + k), vy = vld1q_f32(y + k);
        float32x4_t t = vaddq_f32(vmulq_f32(vy, half), vmulq_f32(vx, va)), r;
        t = vminq_f32(vmaxq_f32(t, lo), hi);
        s1 = vaddq_f32(s1, vmulq_f32(t, vx));
        r = vdivq_f32(vsqrtq_f32(t), vaddq_f32(vx, one));
        s2 = vaddq_f32(s2, r);
        isum = vaddq_s32(isum, vcvtq_s32_f32(vmulq_f32(t, scale)));
        vst1q_f32(z + k, r);
    }
    vst1q_f32(s, s1); vst1q_f32(q, s2); vst1q_s32(iv, isum);
#else
    int j;
    for (j = 0; j < 4; j++) { s[j] = q[j] = 0.0f; iv[j] = 0; }
    for (k = 0; k < n; k++)
    {
        float t = y[k] * 0.5f + x[k] * a, r;
        t = t < 0.25f ? 0.25f : t; t = t > 1.5f ? 1.5f : t;
        s[k & 3] += t * x[k];
        r = __builtin_sqrtf(t) / (x[k] + 1.0f);
        q[k & 3] += r;
        iv[k & 3] += (int32_t)(t * 1024.0f);
        z[k] = r;
    }
#endif
    return (uint64_t)(int64_t)(((double)s[0] + s[1] + s[2] + s[3]) * 16.0)
           + (uint64_t)(int64_t)(((double)q[0] + q[1] + q[2] + q[3]) * 16.0)
           + (uint64_t)((int64_t)iv[0] + iv[1] + iv[2] + iv[3]);
}

static uint64_t t_simd_ps(uint64_t n)       /* unit: 4096 floats of each input (32 KB read) */
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++) acc += simd_ps_pass(flt_x, flt_y, flt_z, SIMD_FLT_N, 1.0f + (float)(i & 7) * 0.001f);
    return acc;
}

/* per 2 doubles: multiply-add, sqrt, divide, min/max */
NOINLINE static uint64_t simd_pd_pass(const double *x, const double *y, double *z, size_t n, double a)
{
    double s[2], q[2];
    size_t k;
#if defined(SIMD_SSE2)
    const __m128d va = _mm_set1_pd(a), one = _mm_set1_pd(1.0), lo = _mm_set1_pd(0.125);
    __m128d s1 = _mm_setzero_pd(), s2 = _mm_setzero_pd();
    for (k = 0; k < n; k += 2)
    {
        __m128d vx = _mm_load_pd(x + k), vy = _mm_load_pd(y + k);
        __m128d t = _mm_add_pd(_mm_mul_pd(vx, va), vy);
        __m128d r = _mm_div_pd(_mm_sqrt_pd(t), _mm_add_pd(vy, one));
        s1 = _mm_add_pd(s1, r);
        s2 = _mm_add_pd(s2, _mm_mul_pd(_mm_max_pd(_mm_min_pd(vx, vy), lo), t));
        _mm_store_pd(z + k, r);
    }
    _mm_storeu_pd(s, s1); _mm_storeu_pd(q, s2);
#elif defined(SIMD_NEON)
    const float64x2_t va = vdupq_n_f64(a), one = vdupq_n_f64(1.0), lo = vdupq_n_f64(0.125);
    float64x2_t s1 = vdupq_n_f64(0.0), s2 = vdupq_n_f64(0.0);
    for (k = 0; k < n; k += 2)
    {
        float64x2_t vx = vld1q_f64(x + k), vy = vld1q_f64(y + k);
        float64x2_t t = vaddq_f64(vmulq_f64(vx, va), vy);
        float64x2_t r = vdivq_f64(vsqrtq_f64(t), vaddq_f64(vy, one));
        s1 = vaddq_f64(s1, r);
        s2 = vaddq_f64(s2, vmulq_f64(vmaxq_f64(vminq_f64(vx, vy), lo), t));
        vst1q_f64(z + k, r);
    }
    vst1q_f64(s, s1); vst1q_f64(q, s2);
#else
    s[0] = s[1] = q[0] = q[1] = 0.0;
    for (k = 0; k < n; k++)
    {
        double t = x[k] * a + y[k], r = __builtin_sqrt(t) / (y[k] + 1.0), m = x[k] < y[k] ? x[k] : y[k];
        s[k & 1] += r;
        q[k & 1] += (m > 0.125 ? m : 0.125) * t;
        z[k] = r;
    }
#endif
    return (uint64_t)(int64_t)((s[0] + s[1]) * 1024.0) + (uint64_t)(int64_t)((q[0] + q[1]) * 1024.0);
}

static uint64_t t_simd_pd(uint64_t n)       /* unit: 2048 doubles of each input (32 KB read) */
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++) acc += simd_pd_pass(dbl_x, dbl_y, dbl_z, SIMD_DBL_N, 1.0 + (double)(i & 7) * 0.001);
    return acc;
}

static int setup_simd(void)
{
    int k;
    for (k = 0; k < SIMD_FLT_N; k++)
    {
        flt_x[k] = (float)(rng() >> 40) / 16777216.0f;
        flt_y[k] = (float)(rng() >> 40) / 16777216.0f;
    }
    for (k = 0; k < SIMD_DBL_N; k++)
    {
        dbl_x[k] = (double)(rng() >> 11) / 9007199254740992.0;
        dbl_y[k] = (double)(rng() >> 11) / 9007199254740992.0;
    }
    return 1;
}

/* ---- memory and string functions of the C runtime ------------------------------------------ */

/* through volatile pointers: always a real call into the CRT, never inlined or removed */
static void *(*volatile p_memcpy)(void *, const void *, size_t) = memcpy;
static void *(*volatile p_memset)(void *, int, size_t) = memset;
static size_t (*volatile p_strlen)(const char *) = strlen;

static uint64_t mem_check(uint64_t i)     /* a few bytes of the 1 MB destination */
{
    return buf_c[(i * 4099) & (MB - 1)] + 3u * buf_c[0] + 5u * buf_c[MB / 2 + 1] + 7u * buf_c[MB - 1];
}

static uint64_t t_memcpy_1m(uint64_t n)
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++)
    {
        p_memcpy(buf_c, (i & 1) ? buf_b : buf_a, MB);
        acc += mem_check(i);
    }
    return acc;
}

static uint64_t t_memset_1m(uint64_t n)
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++)
    {
        p_memset(buf_c, (int)(i & 0xff) + 1, MB);
        acc += mem_check(i);
    }
    return acc;
}

static uint64_t t_strlen_1m(uint64_t n)
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++) acc += p_strlen((const char *)buf_s + (i & 15));
    return acc;
}

static uint64_t t_xorcopy_1m(uint64_t n)    /* a byte loop compiled into the exe (the compiler vectorises it) */
{
    uint64_t acc = 0, i;
    size_t k;
    for (i = 0; i < n; i++)
    {
        const uint8_t *src = (i & 1) ? buf_b : buf_a;
        uint8_t key = (uint8_t)(0x5a + i);
        for (k = 0; k < MB; k++) buf_c[k] = src[k] ^ key;
        acc += mem_check(i);
    }
    return acc;
}

static uint64_t t_memcpy_small(uint64_t n)  /* unit: 64 calls, 16 to 64 bytes */
{
    uint64_t acc = 0, i;
    unsigned k;
    for (i = 0; i < n; i++)
    {
        for (k = 0; k < 64; k++) p_memcpy(buf_c + k * 64, buf_a + k * 64 + (i & 7), 16 + (k * 13 + (unsigned)i) % 49);
        acc += buf_c[(i & 63) * 64] + 3u * buf_c[((i + 17) & 63) * 64 + 15] + 5u * buf_c[63 * 64 + 9];
    }
    return acc;
}

static uint64_t t_memset_small(uint64_t n)  /* unit: 64 calls, 16 to 64 bytes */
{
    uint64_t acc = 0, i;
    unsigned k;
    for (i = 0; i < n; i++)
    {
        for (k = 0; k < 64; k++) p_memset(buf_c + k * 64, (int)(k + i), 16 + (k * 13 + (unsigned)i) % 49);
        acc += buf_c[(i & 63) * 64] + 3u * buf_c[((i + 17) & 63) * 64 + 15] + 5u * buf_c[63 * 64 + 9];
    }
    return acc;
}

static char small_str[64][64];

static int setup_small_str(void)
{
    unsigned k, j, len;
    for (k = 0; k < 64; k++)
    {
        len = 16 + (k * 37) % 48;
        for (j = 0; j < len; j++) small_str[k][j] = (char)('a' + (k + j) % 26);
        small_str[k][len] = 0;
    }
    return 1;
}

static uint64_t t_strlen_small(uint64_t n)  /* unit: 64 calls, 16 to 63 characters */
{
    uint64_t acc = 0, i;
    unsigned k;
    for (i = 0; i < n; i++)
        for (k = 0; k < 64; k++) acc += p_strlen(small_str[(k + i) & 63]);
    return acc;
}

/* ---- heap -------------------------------------------------------------------------------- */

static uint64_t t_malloc_free(uint64_t n)   /* unit: 32 x malloc(16..1024) + free in another order */
{
    uint64_t acc = 0, i;
    unsigned k;
    char *p[32];
    for (i = 0; i < n; i++)
    {
        for (k = 0; k < 32; k++)
        {
            size_t size = 16 + (k * 73 + (unsigned)i * 7) % 1009;
            if (!(p[k] = malloc(size))) return 0;
            p[k][0] = (char)k;
            p[k][size - 1] = (char)i;
            acc += size;
        }
        for (k = 0; k < 32; k++) free(p[(k * 5 + 3) & 31]);
    }
    return acc;
}

static uint64_t t_heapalloc_free(uint64_t n)    /* unit: the same with HeapAlloc / HeapFree on the process heap */
{
    HANDLE heap = GetProcessHeap();
    uint64_t acc = 0, i;
    unsigned k;
    char *p[32];
    for (i = 0; i < n; i++)
    {
        for (k = 0; k < 32; k++)
        {
            size_t size = 16 + (k * 73 + (unsigned)i * 7) % 1009;
            if (!(p[k] = HeapAlloc(heap, 0, size))) return 0;
            p[k][0] = (char)k;
            p[k][size - 1] = (char)i;
            acc += size;
        }
        for (k = 0; k < 32; k++) HeapFree(heap, 0, p[(k * 5 + 3) & 31]);
    }
    return acc;
}

static uint64_t t_virtualalloc_free(uint64_t n)     /* unit: reserve + commit 64 KB, touch it, release */
{
    uint64_t acc = 0, i;
    for (i = 0; i < n; i++)
    {
        volatile char *p = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!p) return 0;
        p[0] = 1; p[0xffff] = 2;
        acc += p[0] + p[0xffff];
        VirtualFree((void *)p, 0, MEM_RELEASE);
    }
    return acc;
}

/* ---- Win32 call overhead ----------------------------------------------------------------- */

__declspec(dllimport) LONG __stdcall NtQueryPerformanceCounter(LARGE_INTEGER *counter, LARGE_INTEGER *frequency);

static uint64_t t_gettickcount(uint64_t n)      /* user mode only: reads KUSER_SHARED_DATA */
{
    uint64_t i;
    DWORD x = 0;
    for (i = 0; i < n; i++) x |= GetTickCount();
    perf_sink += x;
    return n;
}

static uint64_t t_getcurrentthreadid(uint64_t n)    /* user mode only: reads the TEB */
{
    uint64_t i;
    DWORD x = 0;
    for (i = 0; i < n; i++) x |= GetCurrentThreadId();
    perf_sink += x;
    return n;
}

static CRITICAL_SECTION crit;
static int setup_critsec(void) { InitializeCriticalSection(&crit); return 1; }

static uint64_t t_critsec(uint64_t n)       /* uncontended Enter + Leave: user mode only */
{
    uint64_t i;
    for (i = 0; i < n; i++)
    {
        EnterCriticalSection(&crit);
        perf_sink++;
        LeaveCriticalSection(&crit);
    }
    return n;
}

static uint64_t t_qpc(uint64_t n)           /* QueryPerformanceCounter as programs call it */
{
    LARGE_INTEGER c;
    uint64_t i, x = 0;
    for (i = 0; i < n; i++) { QueryPerformanceCounter(&c); x |= (uint64_t)c.QuadPart; }
    perf_sink += x;
    return n;
}

static uint64_t t_ntqpc(uint64_t n)         /* a cheap syscall into Wine's Unix side, no wineserver request */
{
    LARGE_INTEGER c;
    uint64_t i, x = 0;
    for (i = 0; i < n; i++) { NtQueryPerformanceCounter(&c, NULL); x |= (uint64_t)c.QuadPart; }
    perf_sink += x;
    return n;
}

static HANDLE h_event = NULL;
static int setup_event(void) { return (h_event = CreateEventA(NULL, FALSE, FALSE, NULL)) != NULL; }

static uint64_t t_setevent_wait(uint64_t n)     /* SetEvent + WaitForSingleObject(0) on an auto-reset event */
{
    uint64_t i, ok = 0;
    for (i = 0; i < n; i++)
    {
        SetEvent(h_event);
        ok += WaitForSingleObject(h_event, 0) == WAIT_OBJECT_0;
    }
    return ok;
}

static uint64_t t_createevent_close(uint64_t n) /* a kernel object created and closed (wineserver requests) */
{
    uint64_t i, ok = 0;
    for (i = 0; i < n; i++)
    {
        HANDLE h = CreateEventA(NULL, TRUE, FALSE, NULL);
        if (h) { ok++; CloseHandle(h); }
    }
    return ok;
}

static HANDLE h_nul = INVALID_HANDLE_VALUE, h_tmp = INVALID_HANDLE_VALUE;

static int setup_writefile(void)
{
    h_nul = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    return h_nul != INVALID_HANDLE_VALUE;
}

static uint64_t t_writefile_nul(uint64_t n)     /* WriteFile of 64 bytes to the NUL device */
{
    uint64_t i, total = 0;
    DWORD written;
    for (i = 0; i < n; i++)
    {
        written = 0;
        WriteFile(h_nul, buf_a + (i & 1023), 64, &written, NULL);
        total += written;
    }
    return total;
}

static int setup_readfile(void)     /* a 64 KB file in the temp directory, the current directory or C:\ */
{
    char dirs[3][MAX_PATH] = { "", ".\\", "C:\\" }, path[MAX_PATH + 32];
    DWORD written, n = GetTempPathA(MAX_PATH, dirs[0]);
    int k;

    if (!n || n >= MAX_PATH) dirs[0][0] = 0;
    for (k = 0; k < 3; k++)
    {
        if (!dirs[k][0]) continue;
        snprintf(path, sizeof(path), "%swinios-perf-%lu.tmp", dirs[k], GetCurrentProcessId());
        h_tmp = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
        if (h_tmp == INVALID_HANDLE_VALUE) continue;
        if (WriteFile(h_tmp, buf_a, 0x10000, &written, NULL) && written == 0x10000)
        {
            if (perf_verbose) perf_out("[perf] # readfile_tmp uses %s", path);
            return 1;
        }
        CloseHandle(h_tmp);
        h_tmp = INVALID_HANDLE_VALUE;
    }
    return 0;
}

static uint64_t t_readfile_tmp(uint64_t n)      /* unit: SetFilePointer to 0, then 16 x ReadFile of 4 KB */
{
    uint64_t i, total = 0;
    DWORD got;
    int k;
    for (i = 0; i < n; i++)
    {
        SetFilePointer(h_tmp, 0, NULL, FILE_BEGIN);
        for (k = 0; k < 16; k++)
        {
            got = 0;
            ReadFile(h_tmp, buf_c, 4096, &got, NULL);
            total += got + buf_c[k];
        }
    }
    return total;
}

/* ---- formatting and text conversion ---------------------------------------------------------- */

static uint64_t t_snprintf_int(uint64_t n)
{
    uint64_t acc = 0, i;
    char buf[128];
    for (i = 0; i < n; i++)
    {
        int len = snprintf(buf, sizeof(buf), "%d %u %08x %s %c", (int)i - 1000, (unsigned)(i * 2654435761u),
                           (unsigned)(i * 40503u), small_str[i & 63], (int)('A' + (i & 15)));
        acc += (uint64_t)len + (unsigned char)buf[0] + 256u * (unsigned char)buf[len / 2] + 65536u * (unsigned char)buf[len - 1];
    }
    return acc;
}

static uint64_t t_snprintf_float(uint64_t n)
{
    uint64_t acc = 0, i;
    char buf[128];
    for (i = 0; i < n; i++)
    {
        double x = (double)(i & 1023) * 1.25 + 0.3;
        int len = snprintf(buf, sizeof(buf), "%.6f %g %.3e", x, x * 1e-3, x * 12345.678);
        acc += (uint64_t)len + (unsigned char)buf[0] + 256u * (unsigned char)buf[len / 2] + 65536u * (unsigned char)buf[len - 1];
    }
    return acc;
}

static char utf8_text[256];
static int setup_utf8(void)     /* ASCII with a two-byte and a three-byte character every 16 bytes */
{
    static const char piece[] = "WiniOS text \xc3\xa9\xe2\x82\xac";   /* 12 + 2 + 3 = 17 bytes */
    unsigned k;
    for (k = 0; k + sizeof(piece) - 1 <= sizeof(utf8_text); k += sizeof(piece) - 1)
        memcpy(utf8_text + k, piece, sizeof(piece) - 1);
    for (; k < sizeof(utf8_text); k++) utf8_text[k] = ' ';
    return 1;
}

static uint64_t t_mbtowc_utf8(uint64_t n)       /* MultiByteToWideChar(CP_UTF8) of 256 bytes */
{
    uint64_t acc = 0, i;
    WCHAR wide[256];
    for (i = 0; i < n; i++)
    {
        int len = MultiByteToWideChar(CP_UTF8, 0, utf8_text, sizeof(utf8_text), wide, 256);
        acc += (uint64_t)len + wide[i & 127];
    }
    return acc;
}

/* ---- cold code: 4096 different small functions ------------------------------------------------ */
/* What an application's start-up looks like to a translator: a lot of code that runs once.
 * coldcode_first is one timed pass over all of them before anything was executed (with the
 * dynarec that is mostly translation time), coldcode_warm the same pass repeated. */

#define COLD_FN(p) \
    NOINLINE static uint32_t cold_##p(uint32_t x) \
    { \
        uint32_t a = x ^ ((p) * 2654435761u), k; \
        if ((p) & 1) \
        { \
            for (k = 0; k < (x & 3) + 1; k++) a = (a << (((p) % 11) + 1)) + (a >> (((p) % 7) + 3)) + k * ((p) + 3); \
        } \
        else \
        { \
            if (a & (1u << ((p) % 9))) a += (p) * 40503u; else a ^= a >> (((p) % 5) + 2); \
            if (a > (p) * 1000003u) a -= (p) + 1; \
        } \
        switch ((p) % 4) \
        { \
        case 0: a = a * 9u + (p); break; \
        case 1: a ^= a << 5; break; \
        case 2: a = (a >> 3) | (a << 29); break; \
        default: a += a >> 11; break; \
        } \
        return a + (p); \
    }
#define COLD_REF(p) cold_##p,
#define X16(M, p) M(p##0) M(p##1) M(p##2) M(p##3) M(p##4) M(p##5) M(p##6) M(p##7) \
                  M(p##8) M(p##9) M(p##a) M(p##b) M(p##c) M(p##d) M(p##e) M(p##f)
#define X256(M, p) X16(M, p##0) X16(M, p##1) X16(M, p##2) X16(M, p##3) X16(M, p##4) X16(M, p##5) X16(M, p##6) X16(M, p##7) \
                   X16(M, p##8) X16(M, p##9) X16(M, p##a) X16(M, p##b) X16(M, p##c) X16(M, p##d) X16(M, p##e) X16(M, p##f)
#define X4096(M, p) X256(M, p##0) X256(M, p##1) X256(M, p##2) X256(M, p##3) X256(M, p##4) X256(M, p##5) X256(M, p##6) X256(M, p##7) \
                    X256(M, p##8) X256(M, p##9) X256(M, p##a) X256(M, p##b) X256(M, p##c) X256(M, p##d) X256(M, p##e) X256(M, p##f)

X4096(COLD_FN, 0x)

#define COLD_N 4096
typedef uint32_t (*cold_fn)(uint32_t);
static cold_fn cold_tab[COLD_N] = { X4096(COLD_REF, 0x) };
static cold_fn *volatile cold_ptr = cold_tab;

static uint64_t t_coldcode(uint64_t n)      /* unit: one call of each of the 4096 functions */
{
    cold_fn *tab = cold_ptr;
    uint64_t acc = 0, i;
    uint32_t a = 1;
    int k;
    for (i = 0; i < n; i++)
    {
        for (k = 0; k < COLD_N; k++) a = tab[k](a + (uint32_t)k);
        acc += a;
    }
    return acc;
}

/* ---- main -------------------------------------------------------------------------------- */

static int setup_buffers(void)
{
    uint8_t *base = VirtualAlloc(NULL, 4 * (MB + SLACK), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    uint64_t *q;
    size_t k;

    if (!base) return 0;
    buf_a = base; buf_b = base + (MB + SLACK); buf_c = base + 2 * (MB + SLACK); buf_s = base + 3 * (MB + SLACK);
    for (q = (uint64_t *)buf_a, k = 0; k < (MB + SLACK) / 8; k++) q[k] = rng();
    for (k = 0; k < MB + SLACK; k++)
    {
        buf_b[k] = buf_a[k] ^ (uint8_t)(k * 7 + 3);
        buf_s[k] = buf_a[k] | 1;
    }
    buf_s[MB - 1] = 0;
    /* all test data is made here, in a fixed order, whatever PERF_FILTER selects */
    return setup_hash() && setup_sort() && setup_vm() && setup_vcall() && setup_simd() && setup_small_str() && setup_utf8();
}

static const struct perf_test tests[] = {
    /* name               function            first  scale               unit       setup            flags       expect */
    { "crc32",            t_crc32,            2,     16384.0 / MB,       "MB/s",    NULL,            PERF_CHECK, 0x00000000af624a87ull },
    { "sha256",           t_sha256,           2,     4096.0 / MB,        "MB/s",    NULL,            PERF_CHECK, 0xa7c7fa6d824fb1ebull },
    { "int_divmod",       t_divmod,           32,    64,                 "it/s",    NULL,            PERF_CHECK, 0x00008002feada273ull },
    { "sort_qsort",       t_sort_qsort,       1,     1,                  "sorts/s", NULL,            PERF_CHECK, 0xdbc82363b579883full },
    { "sort_inline",      t_sort_inline,      1,     1,                  "sorts/s", NULL,            PERF_CHECK, 0xdbc82363b579883full },
    { "fib_recursive",    t_fib,              1,     FIB_CALLS,          "calls/s", NULL,            PERF_CHECK, 0x0000000000001a6dull },
    { "vm_switch",        t_vm_switch,        8,     VM_OPS,             "ops/s",   NULL,            PERF_CHECK, 0x17d431993d6255d7ull },
    { "vm_indirect",      t_vm_indirect,      8,     VM_OPS,             "ops/s",   NULL,            PERF_CHECK, 0x17d431993d6255d7ull },
    { "vcall",            t_vcall,            64,    2 * OBJ_N,          "calls/s", NULL,            PERF_CHECK, 0x65ca48c381656543ull },
    { "nbody",            t_nbody,            16,    NBODY_STEPS,        "steps/s", NULL,            PERF_CHECK, 0x000000000af7ce56ull },
    { "mandelbrot",       t_mandelbrot,       1,     1,                  "frames/s", NULL,           PERF_CHECK, 0x0000000000003bcfull },
    { "libm",             t_libm,             16,    64,                 "calls/s", NULL,            0,          0 },
    { "simd_int",         t_simd_int,         1,     65536.0 / MB,       "MB/s",    NULL,            PERF_CHECK, 0x00000000004ce4a2ull },
    { "simd_ps",          t_simd_ps,          4,     32768.0 / MB,       "MB/s",    NULL,            PERF_CHECK, 0x0000000000313aabull },
    { "simd_pd",          t_simd_pd,          4,     32768.0 / MB,       "MB/s",    NULL,            PERF_CHECK, 0x0000000000223483ull },
    { "memcpy_1M",        t_memcpy_1m,        1,     1,                  "MB/s",    NULL,            PERF_CHECK, 0x0000000000000b2dull },
    { "memset_1M",        t_memset_1m,        1,     1,                  "MB/s",    NULL,            PERF_CHECK, 0x0000000000000010ull },
    { "strlen_1M",        t_strlen_1m,        1,     1,                  "MB/s",    NULL,            PERF_CHECK, 0x00000000000fffffull },
    { "xorcopy_1M",       t_xorcopy_1m,       1,     1,                  "MB/s",    NULL,            PERF_CHECK, 0x0000000000000aa9ull },
    { "memcpy_small",     t_memcpy_small,     16,    64,                 "calls/s", NULL,            PERF_CHECK, 0x00000000000004c2ull },
    { "memset_small",     t_memset_small,     16,    64,                 "calls/s", NULL,            PERF_CHECK, 0x000000000000016eull },
    { "strlen_small",     t_strlen_small,     16,    64,                 "calls/s", NULL,            PERF_CHECK, 0x00000000000009d0ull },
    { "malloc_free",      t_malloc_free,      4,     32,                 "pairs/s", NULL,            PERF_CHECK, 0x00000000000038baull },
    { "heapalloc_free",   t_heapalloc_free,   4,     32,                 "pairs/s", NULL,            PERF_CHECK, 0x00000000000038baull },
    { "virtualalloc_free", t_virtualalloc_free, 2,   1,                  "pairs/s", NULL,            0,          0 },
    { "gettickcount",     t_gettickcount,     1000,  1,                  "calls/s", NULL,            0,          0 },
    { "getcurrentthreadid", t_getcurrentthreadid, 1000, 1,               "calls/s", NULL,            0,          0 },
    { "critsec",          t_critsec,          1000,  1,                  "pairs/s", setup_critsec,   0,          0 },
    { "qpc",              t_qpc,              500,   1,                  "calls/s", NULL,            0,          0 },
    { "ntqpc",            t_ntqpc,            200,   1,                  "calls/s", NULL,            0,          0 },
    { "setevent_wait",    t_setevent_wait,    20,    1,                  "pairs/s", setup_event,     0,          0 },
    { "createevent_close", t_createevent_close, 20,  1,                  "pairs/s", NULL,            0,          0 },
    { "writefile_nul",    t_writefile_nul,    50,    1,                  "calls/s", setup_writefile, 0,          0 },
    { "readfile_tmp",     t_readfile_tmp,     4,     16,                 "calls/s", setup_readfile,  0,          0 },
    { "snprintf_int",     t_snprintf_int,     100,   1,                  "calls/s", NULL,            PERF_CHECK, 0x0000000000416150ull },
    { "snprintf_float",   t_snprintf_float,   50,    1,                  "calls/s", NULL,            PERF_CHECK, 0x0000000000333049ull },
    { "mbtowc_utf8",      t_mbtowc_utf8,      50,    1,                  "calls/s", NULL,            PERF_CHECK, 0x000000000000012aull },
    /* the cold-code pair stays last: coldcode_first must be the first execution of that code */
    { "coldcode_first",   t_coldcode,         1,     COLD_N,             "fn/s",    NULL,            PERF_ONESHOT | PERF_CHECK, 0x00000000a080edd2ull },
    { "coldcode_warm",    t_coldcode,         1,     COLD_N,             "fn/s",    NULL,            PERF_CHECK, 0x00000000a080edd2ull },
};

int main(int argc, char **argv)
{
    unsigned i;

    perf_init(argc, argv, "");
    if (!setup_buffers())
    {
        perf_out("[perf] # cannot allocate the test buffers (error %lu)", GetLastError());
        return 1;
    }
    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) perf_run(&tests[i]);
    perf_finish();
    return perf_mismatches ? 3 : 0;
}
