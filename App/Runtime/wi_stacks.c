// See wi_stacks.h. Frames are read through the frame pointers with vm_read_overwrite, so a wrong pointer
// can't crash the app. Addresses in PE files are logged as they are: the "Loaded ... at" lines of the log
// (WINEDEBUG=+loaddll) say which DLL they belong to.
#include "wi_stacks.h"
#include "wi_wine.h"

#include <dlfcn.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define FRAMES 28

#define MAX_THREADS 400
static struct stack_entry {
    char name[64];
    int user_ms, state, suspended, n;
    uint64_t sp, x0, x1, pc[FRAMES];
} g_threads[MAX_THREADS];

static uint64_t strip(uint64_t pc) { return pc & 0x0000007fffffffffull; }

/// Takes no lock that a stuck thread could hold: raw addresses first. dladdr() needs dyld's lock.
static void dump(void) {
    thread_act_array_t list;
    mach_msg_type_number_t n = 0;
    mach_port_t self = mach_thread_self();
    int used = 0;
    if (task_threads(mach_task_self(), &list, &n)) return;
    for (mach_msg_type_number_t i = 0; i < n; i++) {
        arm_thread_state64_t st;
        mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT, bc = THREAD_BASIC_INFO_COUNT;
        thread_basic_info_data_t bi = {0};
        struct stack_entry *e = &g_threads[used];
        if (used < MAX_THREADS && list[i] != self && !thread_get_state(list[i], ARM_THREAD_STATE64, (thread_state_t)&st, &count)) {
            memset(e, 0, sizeof *e);
            pthread_t th = pthread_from_mach_thread_np(list[i]);
            if (th) pthread_getname_np(th, e->name, sizeof e->name);
            thread_info(list[i], THREAD_BASIC_INFO, (thread_info_t)&bi, &bc);
            e->user_ms = bi.user_time.seconds * 1000 + bi.user_time.microseconds / 1000;
            e->state = bi.run_state;
            e->suspended = bi.suspend_count;
            e->sp = (uint64_t)arm_thread_state64_get_sp(st);
            e->x0 = st.__x[0];
            e->x1 = st.__x[1];
            e->pc[e->n++] = strip((uint64_t)arm_thread_state64_get_pc(st));
            e->pc[e->n++] = strip((uint64_t)arm_thread_state64_get_lr(st));
            uint64_t fp = (uint64_t)arm_thread_state64_get_fp(st);
            while (e->n < FRAMES && fp && !(fp & 7)) {
                uint64_t frame[2];
                vm_size_t got = 0;
                if (vm_read_overwrite(mach_task_self(), (vm_address_t)fp, sizeof frame, (vm_address_t)frame, &got) || !frame[1]) break;
                e->pc[e->n++] = strip(frame[1]);
                if (frame[0] <= fp) break;
                fp = frame[0];
            }
            used++;
        }
        mach_port_deallocate(mach_task_self(), list[i]);
    }
    vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof *list);
    mach_port_deallocate(mach_task_self(), self);

    char line[2400];
    wi_wine_log("stacks: %d threads", used);
    for (int i = 0; i < used; i++) {
        struct stack_entry *e = &g_threads[i];
        int len = snprintf(line, sizeof line, "stack %d '%s' cpu %d ms, state %d, suspended %d, sp %llx, x0 %llx x1 %llx:", i, e->name,
                           e->user_ms, e->state, e->suspended, e->sp, e->x0, e->x1);
        for (int k = 0; k < e->n; k++) len += snprintf(line + len, sizeof line - (size_t)len, " %llx", e->pc[k]);
        wi_wine_log("%s", line);
    }
    // the names; stops here for good if a stuck thread holds dyld's lock
    for (int i = 0; i < used; i++) {
        struct stack_entry *e = &g_threads[i];
        int len = snprintf(line, sizeof line, "names %d:", i);
        for (int k = 0; k < e->n && len < (int)sizeof line - 200; k++) {
            Dl_info info;
            const char *file = dladdr((void *)e->pc[k], &info) && info.dli_fname ? strrchr(info.dli_fname, '/') : NULL;
            if (!file) len += snprintf(line + len, sizeof line - (size_t)len, " %llx", e->pc[k]);
            else if (info.dli_sname && info.dli_sname[0] != '<')
                len += snprintf(line + len, sizeof line - (size_t)len, " %.80s+%llu", info.dli_sname, e->pc[k] - (uint64_t)info.dli_saddr);
            else len += snprintf(line + len, sizeof line - (size_t)len, " %.60s:0x%llx", file + 1, e->pc[k] - (uint64_t)info.dli_fbase);
        }
        wi_wine_log("%s", line);
    }
}

static void *later(void *arg) {
    pthread_setname_np("wine-stacks");
    sleep((unsigned)(intptr_t)arg);
    dump();
    sleep(2);
    dump();
    return NULL;
}

void wi_stacks_at(int seconds) {
    pthread_t th;
    if (seconds > 0 && !pthread_create(&th, NULL, later, (void *)(intptr_t)seconds)) pthread_detach(th);
}
