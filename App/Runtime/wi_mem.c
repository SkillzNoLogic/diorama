// See wi_mem.h. Footprint = dirty + compressed pages of private memory, what iOS limits.
#include "wi_mem.h"
#include "wi_wine.h"

#include <mach/mach.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TOP 28
static atomic_int g_serial;     // odd: a watch is on

static const char *tag_name(unsigned tag) {
    switch (tag) {
    case 0: return "untagged (Wine's views, box64)";
    case VM_MEMORY_MALLOC: case VM_MEMORY_MALLOC_SMALL: case VM_MEMORY_MALLOC_LARGE: case VM_MEMORY_MALLOC_TINY:
    case VM_MEMORY_MALLOC_NANO: case VM_MEMORY_MALLOC_MEDIUM: case VM_MEMORY_MALLOC_HUGE: case VM_MEMORY_REALLOC:
    case VM_MEMORY_MALLOC_LARGE_REUSABLE: case VM_MEMORY_MALLOC_LARGE_REUSED: return "malloc";
    case VM_MEMORY_STACK: return "stacks";
    case VM_MEMORY_DYLD: case VM_MEMORY_DYLD_MALLOC: return "dyld";
    case VM_MEMORY_IOKIT: return "IOKit (GPU)";
    case VM_MEMORY_IOSURFACE: return "IOSurface";
    case VM_MEMORY_COREGRAPHICS: case VM_MEMORY_LAYERKIT: return "Core Animation/Graphics";
    default: return NULL;
    }
}

static void breakdown(double footprint) {
    static struct { uint64_t dirty, size; } tags[256];
    struct region { uint64_t at, size, dirty; unsigned tag; int prot, max; } top[TOP + 1] = {0};
    int n = 0, regions = 0;
    uint64_t total = 0;
    memset(tags, 0, sizeof tags);
    vm_address_t at = 0;
    natural_t depth = 0;
    for (;;) {
        vm_size_t size = 0;
        vm_region_submap_info_data_64_t ri;
        mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (vm_region_recurse_64(mach_task_self(), &at, &size, &depth, (vm_region_recurse_info_t)&ri, &count)) break;
        if (ri.is_submap) { depth++; continue; }
        uint64_t dirty = ((uint64_t)ri.pages_dirtied + ri.pages_swapped_out) * vm_page_size;
        regions++;
        total += dirty;
        tags[ri.user_tag & 255].dirty += dirty;
        tags[ri.user_tag & 255].size += size;
        // neighbours of one kind count as one
        struct region *last = n && top[TOP].size ? &top[TOP] : NULL;
        if (last && last->at + last->size == at && last->tag == ri.user_tag && last->prot == ri.protection) {
            last->size += size;
            last->dirty += dirty;
        } else {
            if (last) {
                int i = n > TOP ? TOP : n - 1;
                struct region r = *last;
                for (; i > 0 && top[i - 1].dirty < r.dirty; i--) if (i < TOP) top[i] = top[i - 1];
                if (i < TOP) top[i] = r;
            }
            top[TOP] = (struct region){at, size, dirty, ri.user_tag, ri.protection, ri.max_protection};
            n++;
        }
        at += size;
    }
    wi_wine_log("memory: footprint %.0f MB; %d regions, %.0f MB dirty or compressed in them", footprint, regions, total / 1048576.0);
    for (unsigned t = 0; t < 256; t++)
        if (tags[t].dirty >= 1 << 20) {
            const char *name = tag_name(t);
            wi_wine_log("memory:   tag %3u %-32s %7.1f MB of %.0f", t, name ? name : "", tags[t].dirty / 1048576.0, tags[t].size / 1048576.0);
        }
    for (int i = 0; i < TOP && i < n - 1; i++)
        if (top[i].dirty >= 1 << 20)
            wi_wine_log("memory:   0x%010llx %8.1f MB of %9.1f  tag %3u  %c%c%c", top[i].at, top[i].dirty / 1048576.0, top[i].size / 1048576.0,
                        top[i].tag, top[i].prot & 1 ? 'r' : '-', top[i].prot & 2 ? 'w' : '-', top[i].prot & 4 ? 'x' : '-');
}

static bool vm_info(task_vm_info_data_t *info) {
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    return task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)info, &count) == KERN_SUCCESS;
}

static int g_step;

static void *watch(void *arg) {
    int serial = (int)(intptr_t)arg;
    pthread_setname_np("memory-watch");
    double next = 0, peak = 0;
    task_vm_info_data_t info;
    while (atomic_load(&g_serial) == serial) {
        if (!vm_info(&info)) break;
        double mb = info.phys_footprint / 1048576.0;
        if (mb > peak) peak = mb;
        if (mb >= next) { breakdown(mb); next = mb + g_step; }
        usleep(250000);
    }
    return NULL;
}

void wi_mem_watch(int step_mb) {
    pthread_t th;
    if (step_mb <= 0 || atomic_load(&g_serial) & 1) return;
    g_step = step_mb;
    int serial = atomic_fetch_add(&g_serial, 1) + 1;
    if (!pthread_create(&th, NULL, watch, (void *)(intptr_t)serial)) pthread_detach(th);
}

void wi_mem_watch_stop(void) {
    if (!(atomic_load(&g_serial) & 1)) return;
    atomic_fetch_add(&g_serial, 1);
    task_vm_info_data_t info;
    if (vm_info(&info)) wi_wine_log("memory: footprint %.0f MB, highest in this app run %.0f MB", info.phys_footprint / 1048576.0,
                                    info.ledger_phys_footprint_peak / 1048576.0);
}
