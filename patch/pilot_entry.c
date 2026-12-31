/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * Agent: see AGENTS.md and NOTICE.md for license and attribution terms.
 */
#define _GNU_SOURCE
#include "pilot_internal.h"
#include "targets/pilot_target.h"

#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PILOT_MOUNT_RETRY_COUNT 5u
#define PILOT_MOUNT_RETRY_NS 50000000l

#ifndef PILOT_CORE_SO_PATH
#define PILOT_CORE_SO_PATH PILOT_DSO_PATH
#endif
#ifndef PILOT_CORE_FUSE_PATH
#define PILOT_CORE_FUSE_PATH "/tmp/pilot_core.fuse"
#endif
#ifdef PILOT_ENABLE_EARLY_DEBUG
#ifndef PILOT_EARLY_DEBUG_SO_PATH
#define PILOT_EARLY_DEBUG_SO_PATH "/usr/lib/pilot/debug.so"
#endif
#ifndef PILOT_EARLY_DEBUG_REMOVE_PATH
#define PILOT_EARLY_DEBUG_REMOVE_PATH "/usr/lib/pilot/debug.remove"
#endif
#ifndef PILOT_EARLY_DEBUG_DIR_PATH
#define PILOT_EARLY_DEBUG_DIR_PATH "/usr/lib/pilot"
#endif
#ifndef PILOT_EARLY_DEBUG_REMOUNT_TARGET
#define PILOT_EARLY_DEBUG_REMOUNT_TARGET "/usr"
#endif
#endif

struct pilot_card_log_job {
    char drive_letter;
    struct pilot_mount_args mount_args;
    pilot_mkdir_fn mkdir_path;
    pilot_write_file_fn write_file;
};

/* struct pilot_mount_args is Pilot's own internal ABI.  The bootstrap island
 * only dlopen()s PILOT_DSO_PATH, so the layout is shared by both bodies while
 * the DSO name and exports are model-specific. */
_Static_assert(offsetof(struct pilot_mount_args, mount_flags) == 8,
               "Pilot mount argument layout changed");

static atomic_flag pilot_started = ATOMIC_FLAG_INIT;
static struct timespec pilot_boot_t0;
static int pilot_boot_t0_valid;
static unsigned int card_worker_state[52];
static pthread_mutex_t card_state_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t runtime_lock = PTHREAD_MUTEX_INITIALIZER;
static int runtime_active;

#if PILOT_HAS_SAFE_MODE_KEY
typedef int (*pilot_osal_rcv_fn)(unsigned int queue, void **message, long timeout);
typedef unsigned int (*pilot_osal_msg_size_fn)(void *message);

static pilot_osal_rcv_fn g_sm_orig_rcv;
static pilot_osal_msg_size_fn g_sm_msg_size;
static uintptr_t g_sm_got_addr;
static int g_sm_got_prot;
static int g_sm_hooked;
static unsigned int g_sm_down_hold_count;
static int g_sm_triggered;
#endif

#if PILOT_HAS_FSYS_MOUNT_HOOK
typedef int (*pilot_fsys_mount_fn)(const char *dev_path, uint32_t flags,
                                   void *out_drive, uint32_t *out_err);

#define PILOT_FM_QUEUE_CAP 16u
static pilot_fsys_mount_fn g_fm_orig_mount;
static int g_fm_hooked;
static pthread_mutex_t g_fm_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_fm_cond;
static int g_fm_cond_ready;
static char g_fm_queue[PILOT_FM_QUEUE_CAP];
static unsigned int g_fm_head;
static unsigned int g_fm_tail;
#endif

uint64_t pilot_boot_now_us(void)
{
    if (!pilot_boot_t0_valid) return 0u;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0u;
    int64_t sec = (int64_t)now.tv_sec - (int64_t)pilot_boot_t0.tv_sec;
    int64_t nsec = (int64_t)now.tv_nsec - (int64_t)pilot_boot_t0.tv_nsec;
    int64_t total_us = sec * 1000000ll + nsec / 1000ll;
    return total_us > 0 ? (uint64_t)total_us : 0u;
}

#ifdef PILOT_ENABLE_BOOT_TIMING
static uint64_t g_boot_log_append_calls;
static uint64_t g_boot_log_append_us;
static uint64_t g_boot_module_dir_calls;
static uint64_t g_boot_module_dir_us;

void pilot_boot_trace(const char *fmt, ...)
{
    if (!fmt) return;
    uint64_t us = pilot_boot_now_us();
    char body[320];
    va_list args;
    va_start(args, fmt);
    int blen = vsnprintf(body, sizeof(body), fmt, args);
    va_end(args);
    if (blen <= 0) return;
    if ((size_t)blen >= sizeof(body)) blen = (int)sizeof(body) - 1;

    char line[384];
    int len = snprintf(line, sizeof(line), "t=%llu.%03llums %.*s\n",
                       (unsigned long long)(us / 1000u),
                       (unsigned long long)(us % 1000u),
                       blen, body);
    if (len <= 0 || (size_t)len >= sizeof(line)) return;

    (void)mkdir("/tmp_wbshd/pilot", 0700);
    int fd = open("/tmp_wbshd/pilot/boot-timing.log",
                  O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    const char *p = line;
    size_t rem = (size_t)len;
    while (rem) {
        ssize_t w = write(fd, p, rem);
        if (w <= 0) break;
        p += w;
        rem -= (size_t)w;
    }
    close(fd);
}

void pilot_boot_add_log_append_us(uint64_t us)
{
    __atomic_fetch_add(&g_boot_log_append_calls, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_boot_log_append_us, us, __ATOMIC_RELAXED);
}

void pilot_boot_add_module_dir_us(uint64_t us)
{
    __atomic_fetch_add(&g_boot_module_dir_calls, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_boot_module_dir_us, us, __ATOMIC_RELAXED);
}

void pilot_boot_dump_io_summary(void)
{
    uint64_t log_calls = __atomic_load_n(&g_boot_log_append_calls, __ATOMIC_RELAXED);
    uint64_t log_us = __atomic_load_n(&g_boot_log_append_us, __ATOMIC_RELAXED);
    uint64_t dir_calls = __atomic_load_n(&g_boot_module_dir_calls, __ATOMIC_RELAXED);
    uint64_t dir_us = __atomic_load_n(&g_boot_module_dir_us, __ATOMIC_RELAXED);
    pilot_boot_trace("io_summary log_append_calls=%llu log_append_ms=%llu.%03llu module_dir_calls=%llu module_dir_ms=%llu.%03llu",
                     (unsigned long long)log_calls,
                     (unsigned long long)(log_us / 1000u),
                     (unsigned long long)(log_us % 1000u),
                     (unsigned long long)dir_calls,
                     (unsigned long long)(dir_us / 1000u),
                     (unsigned long long)(dir_us % 1000u));
}
#endif

struct pilot_runtime g_pilot = {
    .optional_features_enabled = 0,
    .time_feature_enabled = 0,
    .log_lock = PTHREAD_MUTEX_INITIALIZER,
};

/* The island looks this symbol up with dlsym(RTLD_DEFAULT, ...) as a
 * "bootstrap already loaded" guard.  Its name is model-specific, so an
 * a6700 DSO can never satisfy an a7c2 island (or vice versa). */
__attribute__((visibility("default"), used))
const unsigned int PILOT_MARKER_FN = 0x50494c31u;

static void pilot_runtime_log(const char *message)
{
    (void)mkdir("/tmp_wbshd/pilot", 0700);
    int fd = open("/tmp_wbshd/pilot/pilot-runtime.log",
                  O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;

    const char *cursor = message;
    size_t remaining = strlen(message);
    while (remaining) {
        ssize_t written = write(fd, cursor, remaining);
        if (written <= 0) break;
        cursor += written;
        remaining -= (size_t)written;
    }
    close(fd);
}

static int is_drive_letter(unsigned char value)
{
    return (value >= 'A' && value <= 'Z') ||
           (value >= 'a' && value <= 'z');
}

static unsigned int drive_index(char letter)
{
    if (letter >= 'A' && letter <= 'Z')
        return (unsigned int)(letter - 'A');
    return 26u + (unsigned int)(letter - 'a');
}

static void pilot_set_feature_state(int enabled)
{
    __atomic_store_n(&g_pilot.optional_features_enabled, enabled,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&g_pilot.time_feature_enabled, enabled,
                     __ATOMIC_RELEASE);
}

static long pilot_elapsed_ms(void);
static int pilot_safe_mode_check_and_unhook(void);

void pilot_runtime_mount_worker(struct pilot_mount_args mount_args,
                                pilot_mkdir_fn mkdir_path,
                                pilot_write_file_fn write_file,
                                char drive_letter)
{
    pthread_mutex_lock(&runtime_lock);
    if (runtime_active && g_pilot.drive_letter != drive_letter) {
        pthread_mutex_unlock(&runtime_lock);
        return;
    }

    g_pilot.drive_letter = drive_letter;
    g_pilot.mount_flags = mount_args.mount_flags;
    g_pilot.mkdir_path = mkdir_path;
    g_pilot.write_file = write_file;

    char directory[32];
    char marker[40];
    int directory_size = snprintf(directory, sizeof(directory), "%c:/pilot",
                                  drive_letter);
    int marker_size = snprintf(marker, sizeof(marker), "%c:/pilot/disable",
                               drive_letter);
    int log_size = snprintf(g_pilot.log_path, sizeof(g_pilot.log_path),
                            "%c:/pilot/log.txt", drive_letter);
    if (directory_size <= 0 || (size_t)directory_size >= sizeof(directory) ||
        marker_size <= 0 || (size_t)marker_size >= sizeof(marker) ||
        log_size <= 0 || (size_t)log_size >= sizeof(g_pilot.log_path)) {
        pilot_set_feature_state(0);
        pilot_runtime_log("PILOT_GATE=closed reason=path_format\n");
        pthread_mutex_unlock(&runtime_lock);
        return;
    }

    uint64_t t_mount_enter = pilot_boot_now_us();
    pilot_boot_trace("mount_worker_enter drive=%c flags=%u",
                     drive_letter, (unsigned int)mount_args.mount_flags);

    char gate_detail[176];
    const char *missing_symbol = 0;
    struct pilot_fsys_check_diagnostic diagnostic;
    memset(&diagnostic, 0, sizeof(diagnostic));
    int safe_mode = pilot_safe_mode_check_and_unhook();
    uint64_t t_after_sm = pilot_boot_now_us();
    pilot_boot_trace("safe_mode_checked safe=%d dt_ms=%llu.%03llu",
                     safe_mode,
                     (unsigned long long)((t_after_sm - t_mount_enter) / 1000u),
                     (unsigned long long)((t_after_sm - t_mount_enter) % 1000u));
    if (!pilot_fsys_resolve(&g_pilot.fsys, &missing_symbol)) {
        pilot_set_feature_state(0);
        snprintf(gate_detail, sizeof(gate_detail),
                 "gate=fsys_resolve_failed missing=%s",
                 missing_symbol ? missing_symbol : "unknown");
        char receipt[224];
        snprintf(receipt, sizeof(receipt), "PILOT_GATE=closed %s drive=%c\n",
                 gate_detail, drive_letter);
        pilot_runtime_log(receipt);
    } else if (safe_mode) {
        pilot_set_feature_state(0);
#if PILOT_HAS_SAFE_MODE_KEY
        unsigned int sm_count = __atomic_load_n(&g_sm_down_hold_count, __ATOMIC_ACQUIRE);
#else
        unsigned int sm_count = 0u;
#endif
        snprintf(gate_detail, sizeof(gate_detail),
                 "gate=safe_mode_down_hold count=%u", sm_count);
        char receipt[224];
        snprintf(receipt, sizeof(receipt),
                 "PILOT_GATE=closed %s t_ms=%ld\n",
                 gate_detail, pilot_elapsed_ms());
        pilot_runtime_log(receipt);
    } else {
        int marker_state = -1;
        const struct timespec retry_delay = {0, PILOT_MOUNT_RETRY_NS};
        for (unsigned int attempt = 0; attempt < PILOT_MOUNT_RETRY_COUNT;
             ++attempt) {
            if (mkdir_path) (void)mkdir_path(directory);
            marker_state = pilot_fsys_check_disable(directory, marker,
                                                    &g_pilot.fsys,
                                                    &diagnostic);
            if (marker_state >= 0) break;
            if (attempt + 1u < PILOT_MOUNT_RETRY_COUNT)
                (void)nanosleep(&retry_delay, 0);
        }
        pilot_set_feature_state(marker_state == 0);
        if (marker_state == 1) {
            snprintf(gate_detail, sizeof(gate_detail), "gate=disable_marker");
            pilot_runtime_log("PILOT_GATE=closed reason=pilot/disable\n");
        } else if (marker_state < 0) {
            snprintf(gate_detail, sizeof(gate_detail),
                     "gate=disable_check_error stage=%s status=0x%08X pf2=%d inner=%d",
                     diagnostic.stage ? diagnostic.stage : "unknown",
                     (unsigned int)diagnostic.status,
                     diagnostic.pf2_errno, diagnostic.pf2_inner);
            char receipt[224];
            snprintf(receipt, sizeof(receipt), "PILOT_GATE=closed %s\n",
                     gate_detail);
            pilot_runtime_log(receipt);
        } else {
            snprintf(gate_detail, sizeof(gate_detail), "gate=open");
            pilot_runtime_log("PILOT_GATE=open reason=disable_marker_absent\n");
        }
    }

    char line[384];
    char timestamp[32];
    int enabled = __atomic_load_n(&g_pilot.optional_features_enabled,
                                  __ATOMIC_ACQUIRE);
    if (enabled) {
        int sync_log = 0;
        char conf_path[48];
        char sync_marker[48];
        if (snprintf(sync_marker, sizeof(sync_marker), "%c:/pilot/sync_log",
                     drive_letter) > 0) {
            struct stat st;
            memset(&st, 0, sizeof(st));
            if (g_pilot.fsys.stat_path &&
                g_pilot.fsys.stat_path(sync_marker, &st) == 0) {
                sync_log = 1;
            }
        }
        if (snprintf(conf_path, sizeof(conf_path), "%c:/pilot/pilot.conf",
                     drive_letter) > 0) {
            char conf_buf[512];
            size_t conf_len = 0;
            int conf_nf = 0;
            if (pilot_fsys_read_all(&g_pilot.fsys, conf_path, conf_buf,
                                    sizeof(conf_buf) - 1, &conf_len,
                                    &conf_nf) == PILOT_STATUS_OK) {
                conf_buf[conf_len] = '\0';
                const char *p = conf_buf;
                while (p && *p) {
                    const char *nl = strchr(p, '\n');
                    size_t llen = nl ? (size_t)(nl - p) : strlen(p);
                    while (llen > 0 && (p[llen - 1u] == '\r' || p[llen - 1u] == ' ' || p[llen - 1u] == '\t'))
                        --llen;
                    if (!sync_log && llen >= 10 && memcmp(p, "sync_log=", 9) == 0) {
                        if (p[9] == '1') sync_log = 1;
                        else if (p[9] == '0') sync_log = 0;
                    } else if (llen >= 12 && memcmp(p, "no_internal=", 12) == 0) {
                        char val[256];
                        size_t vlen = llen - 12u;
                        if (vlen >= sizeof(val)) vlen = sizeof(val) - 1u;
                        memcpy(val, p + 12, vlen);
                        val[vlen] = '\0';
                        if (strcmp(val, "false") == 0)
                            pilot_internal_set_config(1, 0);
                        else
                            pilot_internal_set_config(0, val);
                    }
                    p = nl ? nl + 1 : 0;
                }
            }
        }
        pilot_log_set_global_sync(sync_log);
        pilot_log_set_buffered(!sync_log);
        if (!sync_log)
            pilot_log_start_flusher();
        pilot_boot_trace("log_mode log_buf=%s", sync_log ? "off" : "on");
    }

    const char *log_buf_tag = (!enabled || pilot_log_is_global_sync()) ? "off" : "on";
    if (enabled && pilot_time_utc_impl(timestamp, sizeof(timestamp)) ==
                       PILOT_STATUS_OK) {
        snprintf(line, sizeof(line),
                 "\n%s Pilot startup: Fsys mount succeeded on drive %c (mount_flags=%u, optional_features=enabled, %s, log_buf=%s)\n",
                 timestamp, drive_letter, (unsigned int)mount_args.mount_flags,
                 gate_detail, log_buf_tag);
    } else if (enabled) {
        snprintf(line, sizeof(line),
                 "\nPilot startup: Fsys mount succeeded on drive %c (mount_flags=%u, optional_features=enabled, time=unavailable, %s, log_buf=%s)\n",
                 drive_letter, (unsigned int)mount_args.mount_flags,
                 gate_detail, log_buf_tag);
    } else {
        snprintf(line, sizeof(line),
                 "\nPilot startup: Fsys mount succeeded on drive %c (mount_flags=%u, optional_features=disabled, %s, log_buf=%s)\n",
                 drive_letter, (unsigned int)mount_args.mount_flags,
                 gate_detail, log_buf_tag);
    }

    PilotStatus log_status = PILOT_STATUS_IO;
    pilot_log_trim_if_needed();
    uint64_t t_log_start = pilot_boot_now_us();
    const struct timespec retry_delay = {0, PILOT_MOUNT_RETRY_NS};
    for (unsigned int attempt = 0; attempt < PILOT_MOUNT_RETRY_COUNT;
         ++attempt) {
        log_status = pilot_log_append_ex(line, strlen(line), 0, 1);
        if (log_status == PILOT_STATUS_OK) break;
        if (attempt + 1u < PILOT_MOUNT_RETRY_COUNT)
            (void)nanosleep(&retry_delay, 0);
    }
    uint64_t t_log_end = pilot_boot_now_us();
    pilot_boot_trace("startup_log_done status=%d dt_ms=%llu.%03llu enabled=%d",
                     (int)log_status,
                     (unsigned long long)((t_log_end - t_log_start) / 1000u),
                     (unsigned long long)((t_log_end - t_log_start) % 1000u),
                     enabled);
    pilot_runtime_log(log_status == PILOT_STATUS_OK
                          ? "PILOT_SD_LOG=written\n"
                          : "PILOT_SD_LOG=failed\n");

    if (enabled) {
        __atomic_store_n(&runtime_active, 1, __ATOMIC_RELEASE);
        pilot_load_modules();
        pilot_boot_dump_io_summary();
    } else if (safe_mode) {
        __atomic_store_n(&runtime_active, 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&runtime_lock);
}

static void *pilot_card_log_worker(void *opaque)
{
    struct pilot_card_log_job job = *(struct pilot_card_log_job *)opaque;
    free(opaque);
    pilot_runtime_mount_worker(job.mount_args, job.mkdir_path,
                               job.write_file, job.drive_letter);
    return 0;
}

__attribute__((visibility("default"), used))
void PILOT_ON_MOUNT_FN(
    const struct pilot_mount_args *mount_args,
    pilot_get_drive_letter_fn get_drive_letter,
    pilot_mkdir_fn mkdir_path,
    pilot_write_file_fn write_file)
{
    if (!mount_args || !mount_args->drive_descriptor || !get_drive_letter ||
        !mkdir_path || !write_file)
        return;

    char drive_letter = get_drive_letter(mount_args->drive_descriptor);
    if (!is_drive_letter((unsigned char)drive_letter)) return;

    unsigned int index = drive_index(drive_letter);
    pthread_mutex_lock(&card_state_lock);
    if (card_worker_state[index] != 0) {
        pthread_mutex_unlock(&card_state_lock);
        return;
    }
    card_worker_state[index] = 1;
    pthread_mutex_unlock(&card_state_lock);

    struct pilot_card_log_job *job = malloc(sizeof(*job));
    if (!job) {
        pthread_mutex_lock(&card_state_lock);
        card_worker_state[index] = 0;
        pthread_mutex_unlock(&card_state_lock);
        pilot_runtime_log("Pilot mount worker allocation failed\n");
        return;
    }
    job->drive_letter = drive_letter;
    job->mount_args = *mount_args;
    job->mkdir_path = mkdir_path;
    job->write_file = write_file;

    pthread_t thread;
    int result = pthread_create(&thread, 0, pilot_card_log_worker, job);
    if (result == 0) {
        pthread_detach(thread);
        pthread_mutex_lock(&card_state_lock);
        card_worker_state[index] = 2;
        pthread_mutex_unlock(&card_state_lock);
        return;
    }

    free(job);
    pthread_mutex_lock(&card_state_lock);
    card_worker_state[index] = 0;
    pthread_mutex_unlock(&card_state_lock);
    pilot_runtime_log("Pilot mount worker creation failed\n");
}

static int drive_has_card(const struct pilot_fsys_api *fsys, char drive_letter)
{
    char path[32];
    struct stat info;
    snprintf(path, sizeof(path), "%c:/pilot", drive_letter);
    memset(&info, 0, sizeof(info));
    int status = fsys->stat_path(path, &info);
    if (status == 0) return 1;
    if (!pilot_fsys_is_not_found(fsys, status)) return 0;

    snprintf(path, sizeof(path), "%c:/DCIM", drive_letter);
    memset(&info, 0, sizeof(info));
    return fsys->stat_path(path, &info) == 0;
}

static long pilot_elapsed_ms(void)
{
    if (!pilot_boot_t0_valid) return -1;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -1;
    long sec = (long)(now.tv_sec - pilot_boot_t0.tv_sec);
    long nsec = (long)(now.tv_nsec - pilot_boot_t0.tv_nsec);
    return sec * 1000l + nsec / 1000000l;
}

#ifdef PILOT_ENABLE_BOOT_TIMING
static void pilot_write_all_fd(int fd, const char *data, size_t length)
{
    const char *cursor = data;
    size_t remaining = length;
    while (remaining) {
        ssize_t written = write(fd, cursor, remaining);
        if (written <= 0) break;
        cursor += written;
        remaining -= (size_t)written;
    }
}

static void pilot_snapshot_early_mounts(void)
{
    (void)mkdir("/tmp_wbshd/pilot", 0700);
    int out_fd = open("/tmp_wbshd/pilot/early-mounts.txt",
                      O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0) return;

    char header[96];
    int header_len = snprintf(header, sizeof(header),
                              "# pilot early mountinfo t_ms=%ld\n",
                              pilot_elapsed_ms());
    if (header_len > 0 && (size_t)header_len < sizeof(header))
        pilot_write_all_fd(out_fd, header, (size_t)header_len);

    int in_fd = open("/proc/self/mountinfo", O_RDONLY);
    if (in_fd < 0) {
        static const char err_msg[] = "# open /proc/self/mountinfo failed\n";
        pilot_write_all_fd(out_fd, err_msg, sizeof(err_msg) - 1);
        close(out_fd);
        return;
    }

    char buf[1024];
    size_t total = 0;
    const size_t max_bytes = 32768u;
    while (total < max_bytes) {
        size_t want = sizeof(buf);
        if (want > max_bytes - total) want = max_bytes - total;
        ssize_t n = read(in_fd, buf, want);
        if (n <= 0) break;
        pilot_write_all_fd(out_fd, buf, (size_t)n);
        total += (size_t)n;
    }
    close(in_fd);
    close(out_fd);
}
#endif

static int pilot_read_prefix(const char *path, char *buf, size_t cap)
{
    if (!path || !buf || cap < 2) return -1;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = '\0';
    return (int)n;
}

static int pilot_file_fingerprint(const char *path, uint64_t *fp_out)
{
    if (!path || !fp_out) return 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;

    uint64_t h = 14695981039346656037ull;
    unsigned char buf[1024];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            close(fd);
            return 0;
        }
        if (n == 0) break;
        for (ssize_t i = 0; i < n; ++i) {
            h ^= buf[i];
            h *= 1099511628211ull;
        }
    }
    close(fd);
    *fp_out = h;
    return 1;
}

static int pilot_fuse_write_state(const char *fuse_path,
                                  const char *state_name,
                                  uint64_t fp)
{
    char line[64];
    int len = snprintf(line, sizeof(line), "%s %016llX\n",
                       state_name, (unsigned long long)fp);
    if (len <= 0 || (size_t)len >= sizeof(line)) return 0;

    int fd = open(fuse_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return 0;
    ssize_t w = write(fd, line, (size_t)len);
    int sync_rc = fsync(fd);
    int close_rc = close(fd);
    if (w != (ssize_t)len || sync_rc != 0 || close_rc != 0) return 0;

    char verify[64];
    int vn = pilot_read_prefix(fuse_path, verify, sizeof(verify));
    return vn == len && memcmp(verify, line, (size_t)len) == 0;
}

static int pilot_fuse_begin(const char *fuse_path,
                            uint64_t fp,
                            const char *tag,
                            int fail_open_on_io)
{
    char prev[64];
    int n = pilot_read_prefix(fuse_path, prev, sizeof(prev));
    if (n > 0) {
        char st[16] = {0};
        unsigned long long prev_fp = 0;
        if (sscanf(prev, "%15s %16llx", st, &prev_fp) == 2 &&
            (uint64_t)prev_fp == fp &&
            (strcmp(st, "RUNNING") == 0 || strcmp(st, "TRIPPED") == 0)) {
            if (strcmp(st, "RUNNING") == 0)
                (void)pilot_fuse_write_state(fuse_path, "TRIPPED", fp);
            char msg[128];
            snprintf(msg, sizeof(msg), "%s=tripped fp=%016llX\n",
                     tag, (unsigned long long)fp);
            pilot_runtime_log(msg);
            return 0;
        }
    }

    if (!pilot_fuse_write_state(fuse_path, "RUNNING", fp)) {
        char msg[128];
        snprintf(msg, sizeof(msg), "%s=fuse_write_failed fp=%016llX\n",
                 tag, (unsigned long long)fp);
        pilot_runtime_log(msg);
        return fail_open_on_io ? 1 : 0;
    }
    return 1;
}

static void pilot_fuse_complete(const char *fuse_path, uint64_t fp)
{
    (void)pilot_fuse_write_state(fuse_path, "OK", fp);
}

#ifdef PILOT_ENABLE_EARLY_DEBUG
static void pilot_run_early_debug(void)
{
    if (access(PILOT_EARLY_DEBUG_SO_PATH, F_OK) != 0)
        return;

    /* Unconditionally disarm on disk BEFORE dlopen():
     * rename debug.so -> debug.remove, fsync directory, and verify debug.so
     * is gone.  If disarm fails for any reason, refuse to dlopen(). */
    int remounted = 0;
    if (PILOT_EARLY_DEBUG_REMOUNT_TARGET[0] != '\0' &&
        mount(0, PILOT_EARLY_DEBUG_REMOUNT_TARGET, 0, MS_REMOUNT, 0) == 0) {
        remounted = 1;
    }

    int renamed = (rename(PILOT_EARLY_DEBUG_SO_PATH,
                          PILOT_EARLY_DEBUG_REMOVE_PATH) == 0);
    if (renamed) {
        int dfd = open(PILOT_EARLY_DEBUG_DIR_PATH,
                       O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) {
            (void)fsync(dfd);
            (void)close(dfd);
        }
        sync();
    }

    int still_exists = (access(PILOT_EARLY_DEBUG_SO_PATH, F_OK) == 0);
    if (remounted) {
        (void)mount(0, PILOT_EARLY_DEBUG_REMOUNT_TARGET, 0,
                    MS_REMOUNT | MS_RDONLY, 0);
    }

    if (!renamed || still_exists) {
        pilot_runtime_log("PILOT_EARLY_DEBUG=disarm_failed_refusing_dlopen\n");
        return;
    }

    pilot_runtime_log("PILOT_EARLY_DEBUG=disarmed_and_loading\n");
    void *handle = dlopen(PILOT_EARLY_DEBUG_REMOVE_PATH, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char *err = dlerror();
        char msg[256];
        snprintf(msg, sizeof(msg), "PILOT_EARLY_DEBUG=dlopen_failed err=%s\n",
                 err ? err : "unknown");
        pilot_runtime_log(msg);
        return;
    }

    void *sym = dlsym(handle, "pilot_early_debug_main");
    typedef void (*pilot_early_debug_fn)(void);
    pilot_early_debug_fn entry = 0;
    if (sym && sizeof(entry) == sizeof(sym))
        memcpy(&entry, &sym, sizeof(entry));
    if (entry)
        entry();

    pilot_runtime_log("PILOT_EARLY_DEBUG=done\n");
}
#endif

#if PILOT_HAS_SAFE_MODE_KEY
struct pilot_sm_appfw {
    uintptr_t base;
    uintptr_t got_addr;
    int got_prot;
    int found;
};

static int pilot_sm_find_appfw_cb(struct dl_phdr_info *info,
                                  size_t size,
                                  void *opaque)
{
    (void)size;
    struct pilot_sm_appfw *out = opaque;
    if (!info->dlpi_name || !strstr(info->dlpi_name, "appFw.so"))
        return 0;

    uintptr_t base = (uintptr_t)info->dlpi_addr;
    uintptr_t got_addr = base + PILOT_SM_RECEIVE_GOT_OFF;
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD) continue;
        uintptr_t start = base + (uintptr_t)ph->p_vaddr;
        uintptr_t end = start + (uintptr_t)ph->p_memsz;
        if (got_addr >= start && got_addr + sizeof(uintptr_t) <= end) {
            out->base = base;
            out->got_addr = got_addr;
            out->got_prot = (ph->p_flags & PF_R ? PROT_READ : 0) |
                            (ph->p_flags & PF_W ? PROT_WRITE : 0) |
                            (ph->p_flags & PF_X ? PROT_EXEC : 0);
            out->found = 1;
            return 1;
        }
    }
    return 0;
}

static int pilot_safe_mode_rcv_hook(unsigned int queue,
                                    void **message,
                                    long timeout)
{
    int rc = g_sm_orig_rcv(queue, message, timeout);
    if (rc == 0 && queue == PILOT_SM_APP_INPUT_QUEUE &&
        message && *message && g_sm_msg_size &&
        g_sm_msg_size(*message) == 32u) {
        uint32_t w[4];
        memcpy(w, *message, sizeof(w));
        if (w[0] == PILOT_SM_KEY_DOWN && w[2] == 1u) {
            unsigned int cnt =
                __atomic_add_fetch(&g_sm_down_hold_count, 1u, __ATOMIC_ACQ_REL);
            if (cnt >= PILOT_SM_HOLD_THRESHOLD)
                __atomic_store_n(&g_sm_triggered, 1, __ATOMIC_RELEASE);
        }
    }
    return rc;
}

static void pilot_safe_mode_install(void)
{
    struct pilot_sm_appfw info;
    memset(&info, 0, sizeof(info));
    (void)dl_iterate_phdr(pilot_sm_find_appfw_cb, &info);
    if (!info.found) return;

    static const uint32_t expected_call[] = PILOT_SM_RECEIVE_SIGNATURE;
    if (memcmp((const void *)(info.base + PILOT_SM_RECEIVE_CALL_OFF),
               expected_call, sizeof(expected_call)) != 0)
        return;

    void *sym_rcv = dlsym(RTLD_DEFAULT, "osal_rcv_msg_tmo");
    void *sym_sz = dlsym(RTLD_DEFAULT, "osal_msg_size");
    if (!sym_rcv || !sym_sz ||
        sizeof(g_sm_orig_rcv) != sizeof(sym_rcv) ||
        sizeof(g_sm_msg_size) != sizeof(sym_sz))
        return;

    memcpy(&g_sm_orig_rcv, &sym_rcv, sizeof(g_sm_orig_rcv));
    memcpy(&g_sm_msg_size, &sym_sz, sizeof(g_sm_msg_size));

    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) return;
    uintptr_t page_start = info.got_addr & ~((uintptr_t)page_size - 1u);
    if (mprotect((void *)page_start, (size_t)page_size,
                 info.got_prot | PROT_WRITE) != 0)
        return;

    uintptr_t hook_ptr = (uintptr_t)&pilot_safe_mode_rcv_hook;
    __atomic_store_n((uintptr_t *)info.got_addr, hook_ptr, __ATOMIC_RELEASE);
    __builtin___clear_cache((char *)info.got_addr,
                            (char *)(info.got_addr + sizeof(hook_ptr)));
    (void)mprotect((void *)page_start, (size_t)page_size, info.got_prot);

    g_sm_got_addr = info.got_addr;
    g_sm_got_prot = info.got_prot;
    __atomic_store_n(&g_sm_hooked, 1, __ATOMIC_RELEASE);
}

static void pilot_safe_mode_unhook(void)
{
    if (!__atomic_exchange_n(&g_sm_hooked, 0, __ATOMIC_ACQ_REL))
        return;
    if (!g_sm_got_addr || !g_sm_orig_rcv)
        return;

    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) return;
    uintptr_t page_start = g_sm_got_addr & ~((uintptr_t)page_size - 1u);
    if (mprotect((void *)page_start, (size_t)page_size,
                 g_sm_got_prot | PROT_WRITE) != 0)
        return;

    uintptr_t expected = (uintptr_t)&pilot_safe_mode_rcv_hook;
    uintptr_t orig = (uintptr_t)g_sm_orig_rcv;
    (void)__atomic_compare_exchange_n((uintptr_t *)g_sm_got_addr, &expected,
                                      orig, 0, __ATOMIC_ACQ_REL,
                                      __ATOMIC_ACQUIRE);
    __builtin___clear_cache((char *)g_sm_got_addr,
                            (char *)(g_sm_got_addr + sizeof(orig)));
    (void)mprotect((void *)page_start, (size_t)page_size, g_sm_got_prot);
}

static int pilot_safe_mode_check_and_unhook(void)
{
    if (__atomic_load_n(&g_sm_hooked, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&g_sm_triggered, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&g_sm_down_hold_count, __ATOMIC_ACQUIRE) > 0u) {
        const struct timespec step = {0, 20000000l}; /* 20ms */
        for (int i = 0; i < 30; ++i) {
            if (__atomic_load_n(&g_sm_triggered, __ATOMIC_ACQUIRE))
                break;
            (void)nanosleep(&step, 0);
        }
    }
    pilot_safe_mode_unhook();
    return __atomic_load_n(&g_sm_triggered, __ATOMIC_ACQUIRE);
}
#else
static void pilot_safe_mode_install(void) {}
static void pilot_safe_mode_unhook(void) {}
static int pilot_safe_mode_check_and_unhook(void) { return 0; }
#endif

#if PILOT_HAS_FSYS_MOUNT_HOOK
struct pilot_fm_appfw {
    uintptr_t base;
    uintptr_t got_addr;
    int got_prot;
    int found;
};

static int pilot_fm_find_appfw_cb(struct dl_phdr_info *info,
                                  size_t size,
                                  void *opaque)
{
    (void)size;
    struct pilot_fm_appfw *out = opaque;
    if (!info->dlpi_name || !strstr(info->dlpi_name, "appFw.so"))
        return 0;

    uintptr_t base = (uintptr_t)info->dlpi_addr;
    uintptr_t got_addr = base + PILOT_FSYS_MOUNT_GOT_OFF;
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD) continue;
        uintptr_t start = base + (uintptr_t)ph->p_vaddr;
        uintptr_t end = start + (uintptr_t)ph->p_memsz;
        if (got_addr >= start && got_addr + sizeof(uintptr_t) <= end) {
            out->base = base;
            out->got_addr = got_addr;
            out->got_prot = (ph->p_flags & PF_R ? PROT_READ : 0) |
                            (ph->p_flags & PF_W ? PROT_WRITE : 0) |
                            (ph->p_flags & PF_X ? PROT_EXEC : 0);
            out->found = 1;
            return 1;
        }
    }
    return 0;
}

static int pilot_fsys_mount_hook(const char *dev_path, uint32_t flags,
                                 void *out_drive, uint32_t *out_err)
{
    int rc = g_fm_orig_mount
                 ? g_fm_orig_mount(dev_path, flags, out_drive, out_err)
                 : -1;
    if ((rc == 0 || (uint32_t)rc == 0x80000021u) && out_drive) {
        char drive = *(const char *)out_drive;
        if (is_drive_letter((unsigned char)drive)) {
            pthread_mutex_lock(&g_fm_lock);
            unsigned int next = (g_fm_head + 1u) % PILOT_FM_QUEUE_CAP;
            if (next != g_fm_tail) {
                g_fm_queue[g_fm_head] = drive;
                g_fm_head = next;
            }
            if (g_fm_cond_ready)
                pthread_cond_signal(&g_fm_cond);
            pthread_mutex_unlock(&g_fm_lock);
        }
    }
    return rc;
}

static void pilot_fsys_mount_hook_install(void)
{
    struct pilot_fm_appfw info;
    memset(&info, 0, sizeof(info));
    (void)dl_iterate_phdr(pilot_fm_find_appfw_cb, &info);
    if (!info.found) return;

    uint32_t insn = 0;
    memcpy(&insn, (const void *)(info.base + PILOT_FSYS_MOUNT_CALL_OFF),
           sizeof(insn));
    if (insn != PILOT_FSYS_MOUNT_CALL_INSN) return;

    void *sym_mount = dlsym(RTLD_DEFAULT, "Fsys_Mount");
    if (!sym_mount || sizeof(g_fm_orig_mount) != sizeof(sym_mount)) return;

    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr) != 0) return;
    (void)pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    int cond_rc = pthread_cond_init(&g_fm_cond, &attr);
    (void)pthread_condattr_destroy(&attr);
    if (cond_rc != 0) return;
    g_fm_cond_ready = 1;

    memcpy(&g_fm_orig_mount, &sym_mount, sizeof(g_fm_orig_mount));

    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) return;
    uintptr_t page_start = info.got_addr & ~((uintptr_t)page_size - 1u);
    if (mprotect((void *)page_start, (size_t)page_size,
                 info.got_prot | PROT_WRITE) != 0)
        return;

    uintptr_t hook_ptr = (uintptr_t)&pilot_fsys_mount_hook;
    __atomic_store_n((uintptr_t *)info.got_addr, hook_ptr, __ATOMIC_RELEASE);
    __builtin___clear_cache((char *)info.got_addr,
                            (char *)(info.got_addr + sizeof(hook_ptr)));
    (void)mprotect((void *)page_start, (size_t)page_size, info.got_prot);

    __atomic_store_n(&g_fm_hooked, 1, __ATOMIC_RELEASE);
}

static int pilot_fsys_mount_wait(char *drive_out, unsigned int timeout_ms)
{
    if (!drive_out || !g_fm_cond_ready) return 0;
    pthread_mutex_lock(&g_fm_lock);
    if (g_fm_tail == g_fm_head) {
        if (timeout_ms == 0u) {
            (void)pthread_cond_wait(&g_fm_cond, &g_fm_lock);
        } else {
            struct timespec ts;
            if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
                ts.tv_sec += (time_t)(timeout_ms / 1000u);
                ts.tv_nsec += (long)(timeout_ms % 1000u) * 1000000l;
                if (ts.tv_nsec >= 1000000000l) {
                    ts.tv_sec += 1;
                    ts.tv_nsec -= 1000000000l;
                }
                (void)pthread_cond_timedwait(&g_fm_cond, &g_fm_lock, &ts);
            }
        }
    }
    int got = 0;
    if (g_fm_tail != g_fm_head) {
        *drive_out = g_fm_queue[g_fm_tail];
        g_fm_tail = (g_fm_tail + 1u) % PILOT_FM_QUEUE_CAP;
        got = 1;
    }
    pthread_mutex_unlock(&g_fm_lock);
    return got;
}

static void pilot_handle_drive_switch(const struct pilot_fsys_api *fsys,
                                      char new_drive)
{
    if (!fsys || !is_drive_letter((unsigned char)new_drive)) return;
    if (!drive_has_card(fsys, new_drive)) return;

    pthread_mutex_lock(&runtime_lock);
    char old_drive = g_pilot.drive_letter;
    if (runtime_active && old_drive != new_drive) {
        char new_log[40];
        int n = snprintf(new_log, sizeof(new_log), "%c:/pilot/log.txt", new_drive);
        if (n > 0 && (size_t)n < sizeof(new_log)) {
            pthread_mutex_lock(&g_pilot.log_lock);
            g_pilot.drive_letter = new_drive;
            memcpy(g_pilot.log_path, new_log, (size_t)n + 1u);
            pthread_mutex_unlock(&g_pilot.log_lock);

            char msg[96];
            snprintf(msg, sizeof(msg),
                     "PILOT_DRIVE_SWITCH old=%c new=%c\n",
                     old_drive ? old_drive : '?', new_drive);
            pilot_runtime_log(msg);
        }
    }
    pthread_mutex_unlock(&runtime_lock);
}
#else
static void pilot_fsys_mount_hook_install(void) {}
#endif

static void *pilot_worker(void *unused)
{
    (void)unused;
    {
        (void)mkdir("/tmp_wbshd/pilot", 0700);
#ifdef PILOT_ENABLE_BOOT_TIMING
        int tfd = open("/tmp_wbshd/pilot/boot-timing.log",
                       O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (tfd >= 0) close(tfd);
#endif
        int mfd = open("/tmp_wbshd/pilot/pilot-boot-sd.log",
                       O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (mfd >= 0) close(mfd);
    }
    pilot_boot_trace("worker_start");
    pilot_runtime_log("pilot_worker started\n");
#ifdef PILOT_ENABLE_BOOT_TIMING
    pilot_snapshot_early_mounts();
    pilot_boot_trace("early_mounts_done");
#endif

    uint64_t core_fp = 0x50494c31u;
    (void)pilot_file_fingerprint(PILOT_CORE_SO_PATH, &core_fp);
    if (!pilot_fuse_begin(PILOT_CORE_FUSE_PATH, core_fp, "PILOT_CORE", 1))
        return 0;

    pilot_safe_mode_install();
    pilot_fsys_mount_hook_install();

    pilot_fuse_complete(PILOT_CORE_FUSE_PATH, core_fp);
    pilot_boot_trace("core_fuse_and_sm_ready");
#ifdef PILOT_ENABLE_EARLY_DEBUG
    pilot_run_early_debug();
    pilot_boot_trace("early_debug_checked");
#endif

    /* Original polling constants kept as reference:
     *   const struct timespec initial_delay = {0, 200000000l};
     *   const struct timespec poll_delay = {0, 250000000l};
     *   static const char candidates[] = "BXACDE";
     */
    const struct timespec fast_poll_delay = {0, 50000000l};  /* 50ms for first ~4s */
    const struct timespec slow_poll_delay = {0, 250000000l}; /* 250ms backoff */
    static const char candidates[] = "ABXCDE";

    pilot_boot_trace("poll_start");
    struct pilot_fsys_api fsys;
    memset(&fsys, 0, sizeof(fsys));
    pilot_mkdir_fn fsys_mkdir = 0;
    int fsys_ready = 0;
#if PILOT_HAS_FSYS_MOUNT_HOOK
    if (__atomic_load_n(&g_fm_hooked, __ATOMIC_ACQUIRE)) {
        pilot_boot_trace("fsys_mount_hook_active");
        for (unsigned int round = 0; round < 120u; ++round) {
            if (__atomic_load_n(&runtime_active, __ATOMIC_ACQUIRE))
                break;

            if (!fsys_ready && pilot_fsys_resolve(&fsys, 0)) {
                void *mkdir_symbol = dlsym(RTLD_DEFAULT, "Fsys_Mkdir");
                if (mkdir_symbol && sizeof(fsys_mkdir) == sizeof(mkdir_symbol))
                    memcpy(&fsys_mkdir, &mkdir_symbol, sizeof(fsys_mkdir));
                if (fsys_mkdir) {
                    fsys_ready = 1;
                    pilot_boot_trace("fsys_resolve_ok round=%u", round);
                }
            }

            char drive = 0;
            int from_hook = pilot_fsys_mount_wait(&drive, 500u);
            if (!fsys_ready && pilot_fsys_resolve(&fsys, 0)) {
                void *mkdir_symbol = dlsym(RTLD_DEFAULT, "Fsys_Mkdir");
                if (mkdir_symbol && sizeof(fsys_mkdir) == sizeof(mkdir_symbol))
                    memcpy(&fsys_mkdir, &mkdir_symbol, sizeof(fsys_mkdir));
                if (fsys_mkdir) {
                    fsys_ready = 1;
                    pilot_boot_trace("fsys_resolve_ok round=%u", round);
                }
            }
            if (!fsys_ready) continue;

            if (from_hook) {
                unsigned int index = drive_index(drive);
                pthread_mutex_lock(&card_state_lock);
                unsigned int state = card_worker_state[index];
                pthread_mutex_unlock(&card_state_lock);
                if (state == 0 && drive_has_card(&fsys, drive)) {
                    pilot_boot_trace("card_detected_hook drive=%c round=%u",
                                     drive, round);
                    pthread_mutex_lock(&card_state_lock);
                    if (card_worker_state[index] == 0) {
                        card_worker_state[index] = 2;
                        pthread_mutex_unlock(&card_state_lock);
                        if (!pilot_fuse_begin(PILOT_CORE_FUSE_PATH, core_fp,
                                              "PILOT_CORE", 1))
                            return 0;
                        struct pilot_mount_args args = {0, 0};
                        pilot_runtime_mount_worker(args, fsys_mkdir, 0, drive);
                        pilot_fuse_complete(PILOT_CORE_FUSE_PATH, core_fp);
                        if (__atomic_load_n(&runtime_active, __ATOMIC_ACQUIRE))
                            break;
                    } else {
                        pthread_mutex_unlock(&card_state_lock);
                    }
                }
            } else {
                /* Fallback scan if card was mounted before GOT hook attached. */
                for (size_t i = 0; candidates[i] != '\0'; ++i) {
                    char cand = candidates[i];
                    unsigned int index = drive_index(cand);
                    pthread_mutex_lock(&card_state_lock);
                    unsigned int state = card_worker_state[index];
                    pthread_mutex_unlock(&card_state_lock);
                    if (state != 0 || !drive_has_card(&fsys, cand)) continue;
                    pilot_boot_trace("card_detected_fallback drive=%c round=%u",
                                     cand, round);
                    pthread_mutex_lock(&card_state_lock);
                    if (card_worker_state[index] != 0) {
                        pthread_mutex_unlock(&card_state_lock);
                        continue;
                    }
                    card_worker_state[index] = 2;
                    pthread_mutex_unlock(&card_state_lock);
                    if (!pilot_fuse_begin(PILOT_CORE_FUSE_PATH, core_fp,
                                          "PILOT_CORE", 1))
                        return 0;
                    struct pilot_mount_args args = {0, 0};
                    pilot_runtime_mount_worker(args, fsys_mkdir, 0, cand);
                    pilot_fuse_complete(PILOT_CORE_FUSE_PATH, core_fp);
                    if (__atomic_load_n(&runtime_active, __ATOMIC_ACQUIRE))
                        break;
                }
            }
        }
        pilot_safe_mode_unhook();
        if (__atomic_load_n(&runtime_active, __ATOMIC_ACQUIRE)) {
            /* Stay resident at 0% CPU to track hot-swap / WBI drive-letter changes. */
            for (;;) {
                char new_drive = 0;
                if (pilot_fsys_mount_wait(&new_drive, 0u))
                    pilot_handle_drive_switch(&fsys, new_drive);
            }
        }
        return 0;
    }
#endif
    for (unsigned int round = 0; round < 300u; ++round) {
        if (__atomic_load_n(&runtime_active, __ATOMIC_ACQUIRE))
            return 0;

        if (!fsys_ready && pilot_fsys_resolve(&fsys, 0)) {
            void *mkdir_symbol = dlsym(RTLD_DEFAULT, "Fsys_Mkdir");
            if (mkdir_symbol && sizeof(fsys_mkdir) == sizeof(mkdir_symbol))
                memcpy(&fsys_mkdir, &mkdir_symbol, sizeof(fsys_mkdir));
            if (fsys_mkdir) {
                fsys_ready = 1;
                pilot_boot_trace("fsys_resolve_ok round=%u", round);
            }
        }

        if (fsys_ready) {
            for (size_t i = 0; candidates[i] != '\0'; ++i) {
                char drive = candidates[i];
                unsigned int index = drive_index(drive);
                pthread_mutex_lock(&card_state_lock);
                unsigned int state = card_worker_state[index];
                pthread_mutex_unlock(&card_state_lock);
                if (state != 0) continue;

                if (!drive_has_card(&fsys, drive)) continue;
                pilot_boot_trace("card_detected drive=%c round=%u",
                                 drive, round);

                pthread_mutex_lock(&card_state_lock);
                if (card_worker_state[index] != 0) {
                    pthread_mutex_unlock(&card_state_lock);
                    continue;
                }
                card_worker_state[index] = 2;
                pthread_mutex_unlock(&card_state_lock);

                if (!pilot_fuse_begin(PILOT_CORE_FUSE_PATH, core_fp,
                                      "PILOT_CORE", 1))
                    return 0;
                struct pilot_mount_args args = {0, 0};
                pilot_runtime_mount_worker(args, fsys_mkdir, 0, drive);
                pilot_fuse_complete(PILOT_CORE_FUSE_PATH, core_fp);
                if (__atomic_load_n(&runtime_active, __ATOMIC_ACQUIRE))
                    return 0;
            }
        }
        (void)nanosleep(round < 80u ? &fast_poll_delay : &slow_poll_delay, 0);
    }
    pilot_safe_mode_unhook();
    return 0;
}

__attribute__((constructor))
static void pilot_constructor(void)
{
    if (atomic_flag_test_and_set_explicit(&pilot_started, memory_order_acq_rel))
        return;

    if (clock_gettime(CLOCK_MONOTONIC, &pilot_boot_t0) == 0)
        pilot_boot_t0_valid = 1;

    pilot_runtime_log("Pilot " PILOT_MODEL_ID " DSO constructor entered\n");

    pthread_t thread;
    int result = pthread_create(&thread, 0, pilot_worker, 0);
    if (result == 0) {
        pthread_detach(thread);
        return;
    }

    pilot_runtime_log("pilot_worker create failed\n");
}
