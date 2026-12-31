/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * Agent: see AGENTS.md and NOTICE.md for license and attribution terms.
 *
 * A7C II (ILCE-7CM2) FW 2.01 variant of pilot_early_key_probe.c.
 * Verbatim copy except three A7C II offsets (see patch/targets/
 * pilot_a7c2_fw201.h): receive call site 0x1799A34 (App::recv_event_i),
 * osal_rcv_msg_tmo GOT slot 0x5BC1CA8, and the BL encoding 0x97FB13BF.
 * Queue constants are unchanged: the app input queue id 0x5503E0 is the
 * same on both bodies.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define APPFW_RECEIVE_CALL_OFF  0x01799A34u
#define APPFW_RECEIVE_GOT_OFF   0x05BC1CA8u
#define APP_INPUT_QUEUE         0x005503E0u
#define INFRA_WRAPPER_QUEUE     0x80830450u

#define LOG_PATH                "/tmp_wbshd/pilot/early-keys.log"
#define RING_CAP                256u

typedef int (*ReceiveMessageFn)(unsigned int queue, void **message, long timeout);
typedef unsigned int (*MessageSizeFn)(void *message);
typedef unsigned int (*GetMsgSrcFn)(void *message);

struct key_event {
    long ts_ms;
    uint32_t queue;
    uint32_t src;
    uint32_t size;
    uint32_t w[4];
};

static struct timespec g_t0;
static ReceiveMessageFn g_orig_receive;
static MessageSizeFn g_msg_size;
static GetMsgSrcFn g_msg_src;

static pthread_mutex_t g_ring_lock = PTHREAD_MUTEX_INITIALIZER;
static struct key_event g_ring[RING_CAP];
static uint32_t g_ring_head;
static uint32_t g_ring_tail;
static uint32_t g_total_calls;
static uint32_t g_other_logged;
static uint32_t g_dropped;

static long now_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -1;
    return (long)(now.tv_sec - g_t0.tv_sec) * 1000l +
           (long)(now.tv_nsec - g_t0.tv_nsec) / 1000000l;
}

static void log_line(const char *line)
{
    int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    size_t len = strlen(line);
    const char *p = line;
    while (len) {
        ssize_t w = write(fd, p, len);
        if (w <= 0) break;
        p += w;
        len -= (size_t)w;
    }
    close(fd);
}

struct appfw_info {
    uintptr_t base;
    uintptr_t got_seg_start;
    uintptr_t got_seg_end;
    int got_prot;
    int found;
};

static int find_appfw_cb(struct dl_phdr_info *info, size_t size, void *opaque)
{
    (void)size;
    struct appfw_info *out = opaque;
    if (!info->dlpi_name || !strstr(info->dlpi_name, "appFw.so"))
        return 0;

    uintptr_t base = (uintptr_t)info->dlpi_addr;
    uintptr_t got_addr = base + APPFW_RECEIVE_GOT_OFF;
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD) continue;
        uintptr_t start = base + (uintptr_t)ph->p_vaddr;
        uintptr_t end = start + (uintptr_t)ph->p_memsz;
        if (got_addr >= start && got_addr + sizeof(uintptr_t) <= end) {
            out->base = base;
            out->got_seg_start = start;
            out->got_seg_end = end;
            out->got_prot = (ph->p_flags & PF_R ? PROT_READ : 0) |
                            (ph->p_flags & PF_W ? PROT_WRITE : 0) |
                            (ph->p_flags & PF_X ? PROT_EXEC : 0);
            out->found = 1;
            return 1;
        }
    }
    return 0;
}

static int early_receive_hook(unsigned int queue, void **message, long timeout)
{
    int rc = g_orig_receive(queue, message, timeout);
    __atomic_fetch_add(&g_total_calls, 1u, __ATOMIC_RELAXED);

    if (rc == 0 && message && *message) {
        int interesting = (queue == APP_INPUT_QUEUE || queue == INFRA_WRAPPER_QUEUE);
        if (!interesting) {
            uint32_t prev = __atomic_fetch_add(&g_other_logged, 1u, __ATOMIC_RELAXED);
            if (prev < 16u)
                interesting = 1;
        }
        if (interesting) {
            struct key_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.ts_ms = now_ms();
            ev.queue = queue;
            ev.size = g_msg_size ? g_msg_size(*message) : 0u;
            ev.src = g_msg_src ? g_msg_src(*message) : 0u;
            size_t copy_bytes = ev.size < sizeof(ev.w) ? ev.size : sizeof(ev.w);
            if (copy_bytes > 0)
                memcpy(ev.w, *message, copy_bytes);

            pthread_mutex_lock(&g_ring_lock);
            uint32_t next = (g_ring_head + 1u) % RING_CAP;
            if (next != g_ring_tail) {
                g_ring[g_ring_head] = ev;
                g_ring_head = next;
            } else {
                ++g_dropped;
            }
            pthread_mutex_unlock(&g_ring_lock);
        }
    }
    return rc;
}

static void *flusher_thread(void *unused)
{
    (void)unused;
    for (int tick = 0; tick < 200; ++tick) {
        struct timespec ts = {0, 100000000l}; /* 100ms */
        nanosleep(&ts, NULL);

        for (;;) {
            struct key_event ev;
            int has = 0;
            pthread_mutex_lock(&g_ring_lock);
            if (g_ring_tail != g_ring_head) {
                ev = g_ring[g_ring_tail];
                g_ring_tail = (g_ring_tail + 1u) % RING_CAP;
                has = 1;
            }
            pthread_mutex_unlock(&g_ring_lock);
            if (!has) break;

            const char *tag = (ev.queue == APP_INPUT_QUEUE) ? "APP_INPUT"
                            : (ev.queue == INFRA_WRAPPER_QUEUE) ? "INFRA"
                            : "OTHER";
            char line[256];
            snprintf(line, sizeof(line),
                     "t=%ldms %s q=0x%08x src=0x%08x sz=%u w=0x%08x,0x%08x,0x%08x,0x%08x\n",
                     ev.ts_ms, tag, ev.queue, ev.src, ev.size,
                     ev.w[0], ev.w[1], ev.w[2], ev.w[3]);
            log_line(line);
        }
    }

    char summary[160];
    snprintf(summary, sizeof(summary),
             "# flusher_done t=%ldms total_calls=%u dropped=%u\n",
             now_ms(),
             __atomic_load_n(&g_total_calls, __ATOMIC_RELAXED),
             g_dropped);
    log_line(summary);
    return NULL;
}

__attribute__((visibility("default")))
void pilot_early_debug_main(void)
{
    clock_gettime(CLOCK_MONOTONIC, &g_t0);

    int trunc_fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (trunc_fd >= 0) close(trunc_fd);

    struct appfw_info info;
    memset(&info, 0, sizeof(info));
    dl_iterate_phdr(find_appfw_cb, &info);

    char msg[256];
    if (!info.found) {
        snprintf(msg, sizeof(msg), "# appFw.so not found t=%ldms\n", now_ms());
        log_line(msg);
        return;
    }

    static const uint32_t expected_call[] = {
        0x12800002u, 0xAA1303E1u, 0x52807C00u, 0x72A00AA0u, 0x97FB13BFu,
    };
    const void *call_ptr = (const void *)(info.base + APPFW_RECEIVE_CALL_OFF);
    if (memcmp(call_ptr, expected_call, sizeof(expected_call)) != 0) {
        snprintf(msg, sizeof(msg), "# signature mismatch base=0x%lx t=%ldms\n",
                 (unsigned long)info.base, now_ms());
        log_line(msg);
        return;
    }

    void *sym_rcv = dlsym(RTLD_DEFAULT, "osal_rcv_msg_tmo");
    void *sym_sz  = dlsym(RTLD_DEFAULT, "osal_msg_size");
    void *sym_src = dlsym(RTLD_DEFAULT, "osal_get_msg_src");
    uintptr_t got_addr = info.base + APPFW_RECEIVE_GOT_OFF;
    uintptr_t got_before = 0;
    memcpy(&got_before, (const void *)got_addr, sizeof(got_before));

    snprintf(msg, sizeof(msg),
             "# init t=%ldms base=0x%lx got_before=0x%lx sym_rcv=0x%lx sym_sz=0x%lx sym_src=0x%lx prot=0x%x\n",
             now_ms(), (unsigned long)info.base, (unsigned long)got_before,
             (unsigned long)(uintptr_t)sym_rcv, (unsigned long)(uintptr_t)sym_sz,
             (unsigned long)(uintptr_t)sym_src, info.got_prot);
    log_line(msg);

    if (!sym_rcv) {
        log_line("# osal_rcv_msg_tmo unavailable\n");
        return;
    }

    memcpy(&g_orig_receive, &sym_rcv, sizeof(g_orig_receive));
    if (sym_sz) memcpy(&g_msg_size, &sym_sz, sizeof(g_msg_size));
    if (sym_src) memcpy(&g_msg_src, &sym_src, sizeof(g_msg_src));

    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) return;
    uintptr_t page_start = got_addr & ~((uintptr_t)page_size - 1u);
    if (mprotect((void *)page_start, (size_t)page_size, info.got_prot | PROT_WRITE) != 0) {
        log_line("# mprotect rw failed\n");
        return;
    }

    uintptr_t hook_ptr = (uintptr_t)&early_receive_hook;
    __atomic_store_n((uintptr_t *)got_addr, hook_ptr, __ATOMIC_RELEASE);
    __builtin___clear_cache((char *)got_addr, (char *)(got_addr + sizeof(hook_ptr)));
    (void)mprotect((void *)page_start, (size_t)page_size, info.got_prot);

    snprintf(msg, sizeof(msg), "# hooked got=0x%lx hook=0x%lx t=%ldms\n",
             (unsigned long)got_addr, (unsigned long)hook_ptr, now_ms());
    log_line(msg);

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    (void)pthread_create(&tid, &attr, flusher_thread, NULL);
    pthread_attr_destroy(&attr);
}
