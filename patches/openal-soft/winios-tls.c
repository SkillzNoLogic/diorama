/* Thread-local storage without x18 for OpenAL Soft on WiniOS (scripts/build-openal-soft.sh).
 *
 * WiniOS keeps no TEB in x18 (iOS zeroes it), so native Windows TLS access ([x18, #0x58])
 * faults. OpenAL Soft is built with -femulated-tls, and this file, also built with it, provides
 *  - __emutls_get_address (ARM64EC only: llvm-mingw's arm64ec runtime has none; TlsAlloc slot
 *    holding a per-thread array of objects, control block layout of compiler-rt's emutls.c;
 *    objects of a thread are not freed when it ends: OpenAL creates few threads);
 *  - __cxa_get_globals / __cxa_get_globals_fast, which replace libc++abi's (prebuilt with native
 *    TLS) so that throwing a C++ exception does not touch x18 either. */
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>

#ifdef __arm64ec__
typedef struct __emutls_control
{
    size_t size;
    size_t align;
    union { uintptr_t index; void *address; } object;
    void *value;
} __emutls_control;

struct emutls_array { size_t count; void *data[]; };

static DWORD emutls_slot = TLS_OUT_OF_INDEXES;
static INIT_ONCE emutls_once = INIT_ONCE_STATIC_INIT;
static LONG emutls_next;

static BOOL CALLBACK emutls_init(INIT_ONCE *once, void *param, void **ctx)
{
    emutls_slot = TlsAlloc();
    return emutls_slot != TLS_OUT_OF_INDEXES;
}

void *__emutls_get_address(__emutls_control *c)
{
    DWORD err = GetLastError();
    uintptr_t index = __atomic_load_n(&c->object.index, __ATOMIC_ACQUIRE);
    struct emutls_array *a;
    void *obj;

    InitOnceExecuteOnce(&emutls_once, emutls_init, NULL, NULL);
    if (!index)
    {
        uintptr_t expected = 0, mine = (uintptr_t)InterlockedIncrement(&emutls_next);
        index = __atomic_compare_exchange_n(&c->object.index, &expected, mine, 0, __ATOMIC_ACQ_REL,
                                            __ATOMIC_ACQUIRE) ? mine : expected;
    }
    a = TlsGetValue(emutls_slot);
    if (!a || a->count < index)
    {
        size_t old = a ? a->count : 0, n = old * 2 > index ? old * 2 : index + 16;
        struct emutls_array *b = realloc(a, sizeof(*b) + n * sizeof(void *));
        if (!b) abort();
        memset(b->data + old, 0, (n - old) * sizeof(void *));
        b->count = n;
        TlsSetValue(emutls_slot, b);
        a = b;
    }
    if (!(obj = a->data[index - 1]))
    {
        size_t align = c->align < sizeof(void *) ? sizeof(void *) : c->align;
        if (!(obj = _aligned_malloc(c->size ? c->size : 1, align))) abort();
        if (c->value) memcpy(obj, c->value, c->size);
        else memset(obj, 0, c->size);
        a->data[index - 1] = obj;
    }
    SetLastError(err);
    return obj;
}
#endif

/* libc++abi's per-thread exception state (struct __cxa_eh_globals) */
struct winios_eh_globals { void *caught_exceptions; unsigned int uncaught_exceptions; };
static __thread struct winios_eh_globals winios_eh_globals;

void *__cxa_get_globals(void) { return &winios_eh_globals; }
void *__cxa_get_globals_fast(void) { return &winios_eh_globals; }
