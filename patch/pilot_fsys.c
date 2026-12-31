/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * Agent: see AGENTS.md and NOTICE.md for license and attribution terms.
 */
#define _GNU_SOURCE
#include "pilot_internal.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* A modern host toolchain (glibc 2.38+ headers) redirects sscanf/strtoull to
 * __isoc23_* when _GNU_SOURCE is defined; the camera runs glibc 2.25 and has
 * no such entry points, so the DSO would fail to load there.  Drop the
 * redirects in this file: the plain exported symbols exist in both libcs and
 * keep the DSO linkable against the camera's libc. */
#undef sscanf
#undef strtoull

#define PILOT_FSYS_NOT_FOUND_STATUS 0x80000051u
#define PILOT_FSYS_OPEN_READ 1
#define PILOT_FSYS_OPEN_WRITE 2
#define PILOT_FSYS_OPEN_CREATE 0xE
#define PILOT_FSYS_SEEK_SET 0
#define PILOT_FSYS_SEEK_END 2
#define PILOT_LOG_BUF_CAPACITY 8192u
#define PILOT_LOG_TRIM_THRESHOLD (1024u * 1024u) /* 1 MiB */
#define PILOT_LOG_TRIM_KEEP      (64u * 1024u)   /* keep last 64 KiB */

static char g_log_buf[PILOT_LOG_BUF_CAPACITY];
static size_t g_log_buf_used;
static int g_log_buffered;
static int g_log_global_sync;
static int g_log_flusher_started;

static int resolve_symbol(const char *name,
                          void *destination,
                          size_t size,
                          const char **missing_symbol_out)
{
    void *symbol = dlsym(RTLD_DEFAULT, name);
    if (!symbol || size != sizeof(symbol)) {
        if (missing_symbol_out && !*missing_symbol_out)
            *missing_symbol_out = name;
        return 0;
    }
    memcpy(destination, &symbol, size);
    return 1;
}

int pilot_fsys_resolve(struct pilot_fsys_api *api,
                       const char **missing_symbol_out)
{
    if (missing_symbol_out) *missing_symbol_out = 0;
    if (!api) {
        if (missing_symbol_out) *missing_symbol_out = "<api>";
        return 0;
    }
    memset(api, 0, sizeof(*api));

    int ok = 1;
    ok &= resolve_symbol("Fsys_Stat", &api->stat_path,
                         sizeof(api->stat_path), missing_symbol_out);
    ok &= resolve_symbol("Fsys_Open", &api->open_file,
                         sizeof(api->open_file), missing_symbol_out);
    ok &= resolve_symbol("Fsys_Read", &api->read_file,
                         sizeof(api->read_file), missing_symbol_out);
    ok &= resolve_symbol("Fsys_Write", &api->write_file,
                         sizeof(api->write_file), missing_symbol_out);
    ok &= resolve_symbol("Fsys_Seek", &api->seek_file,
                         sizeof(api->seek_file), missing_symbol_out);
    ok &= resolve_symbol("Fsys_Flush", &api->flush_file,
                         sizeof(api->flush_file), missing_symbol_out);
    ok &= resolve_symbol("Fsys_Close", &api->close_file,
                         sizeof(api->close_file), missing_symbol_out);
    ok &= resolve_symbol("pf2_errnum", &api->pf2_errnum,
                         sizeof(api->pf2_errnum), missing_symbol_out);
    ok &= resolve_symbol("pf2_inerrnum", &api->pf2_inerrnum,
                         sizeof(api->pf2_inerrnum), missing_symbol_out);
    return ok;
}

static void set_check_diagnostic(
    struct pilot_fsys_check_diagnostic *diagnostic,
    const char *stage,
    int status,
    const struct pilot_fsys_api *api)
{
    if (!diagnostic) return;
    diagnostic->stage = stage;
    diagnostic->status = status;
    diagnostic->pf2_errno = api && api->pf2_errnum
        ? api->pf2_errnum() : -1;
    diagnostic->pf2_inner = api && api->pf2_inerrnum
        ? api->pf2_inerrnum() : -1;
}

int pilot_fsys_is_not_found(const struct pilot_fsys_api *api, int status)
{
    if (!api || (uint32_t)status != PILOT_FSYS_NOT_FOUND_STATUS)
        return 0;

    /* Fsys_Open can return NOT_FOUND while the PF2 error pair remains 0/0. */
    if (api->pf2_errnum) (void)api->pf2_errnum();
    if (api->pf2_inerrnum) (void)api->pf2_inerrnum();
    return 1;
}

int pilot_fsys_check_disable(const char *directory,
                             const char *marker,
                             const struct pilot_fsys_api *api,
                             struct pilot_fsys_check_diagnostic *diagnostic)
{
    if (diagnostic) {
        diagnostic->stage = "none";
        diagnostic->status = 0;
        diagnostic->pf2_errno = 0;
        diagnostic->pf2_inner = 0;
    }
    if (!directory || !marker || !api || !api->stat_path ||
        !api->open_file || !api->close_file || !api->pf2_errnum ||
        !api->pf2_inerrnum) {
        set_check_diagnostic(diagnostic, "invalid_args", -1, api);
        return -1;
    }

    struct stat parent_stat;
    memset(&parent_stat, 0, sizeof(parent_stat));
    int stat_status = api->stat_path(directory, &parent_stat);
    if (stat_status != 0) {
        set_check_diagnostic(diagnostic, "stat_directory", stat_status, api);
        return -1;
    }

    void *handle = 0;
    int status = api->open_file(marker, &handle, PILOT_FSYS_OPEN_READ);
    if (status == 0 && handle) {
        int close_status = api->close_file(handle);
        if (close_status == 0) return 1;
        set_check_diagnostic(diagnostic, "close_marker", close_status, api);
        return -1;
    }

    /* Read the thread-local PF2 error pair before making another Fsys call. */
    int not_found = pilot_fsys_is_not_found(api, status);
    set_check_diagnostic(diagnostic, "open_marker", status, api);
    if (not_found) {
        if (diagnostic) diagnostic->stage = "marker_absent";
        return 0;
    }
    return -1;
}

static PilotStatus read_status_to_pilot(int status)
{
    return status < 0 ? PILOT_STATUS_IO : PILOT_STATUS_OK;
}

PilotStatus pilot_fsys_read_all(const struct pilot_fsys_api *api,
                                const char *path,
                                void *buffer,
                                size_t capacity,
                                size_t *length_out,
                                int *not_found_out)
{
    if (length_out) *length_out = 0;
    if (not_found_out) *not_found_out = 0;
    if (!api || !api->open_file || !api->read_file || !api->close_file ||
        !path || !buffer || !capacity || !length_out)
        return PILOT_STATUS_INVALID_ARGUMENT;

    void *handle = 0;
    int status = api->open_file(path, &handle, PILOT_FSYS_OPEN_READ);
    if (status != 0 || !handle) {
        int not_found = pilot_fsys_is_not_found(api, status);
        if (not_found_out) *not_found_out = not_found;
        return not_found ? PILOT_STATUS_UNSUPPORTED : PILOT_STATUS_IO;
    }

    size_t used = 0;
    PilotStatus result = PILOT_STATUS_OK;
    while (used < capacity) {
        int count = api->read_file(handle, (char *)buffer + used,
                                   capacity - used);
        if (count < 0) {
            result = PILOT_STATUS_IO;
            break;
        }
        if (count == 0) break;
        if ((size_t)count > capacity - used) {
            result = PILOT_STATUS_IO;
            break;
        }
        used += (size_t)count;
    }

    if (result == PILOT_STATUS_OK && used == capacity) {
        unsigned char extra;
        int count = api->read_file(handle, &extra, sizeof(extra));
        if (count < 0) result = PILOT_STATUS_IO;
        else if (count > 0) result = PILOT_STATUS_RANGE;
    }

    int close_status = api->close_file(handle);
    if (result == PILOT_STATUS_OK && close_status != 0)
        result = read_status_to_pilot(close_status);
    if (result == PILOT_STATUS_OK) *length_out = used;
    return result;
}

static PilotStatus write_all(struct pilot_fsys_api *api,
                             void *handle,
                             const char *line,
                             size_t length)
{
    size_t written_total = 0;
    while (written_total < length) {
        int written = api->write_file(handle, line + written_total,
                                      length - written_total);
        if (written <= 0 || (size_t)written > length - written_total)
            return PILOT_STATUS_IO;
        written_total += (size_t)written;
    }
    if (api->flush_file(handle) != 0) return PILOT_STATUS_IO;
    return PILOT_STATUS_OK;
}

PilotStatus pilot_fsys_write_new_file(const char *path,
                                      const void *data,
                                      size_t length)
{
    if (!path || (!data && length)) return PILOT_STATUS_INVALID_ARGUMENT;
    if (g_pilot.write_file) {
        return g_pilot.write_file(path, data, length) == 0
            ? PILOT_STATUS_OK : PILOT_STATUS_IO;
    }

    struct pilot_fsys_api *api = &g_pilot.fsys;
    if (!api->open_file || !api->write_file || !api->flush_file ||
        !api->close_file)
        return PILOT_STATUS_IO;

    void *handle = 0;
    int status = api->open_file(path, &handle, PILOT_FSYS_OPEN_CREATE);
    if (status != 0 || !handle) return PILOT_STATUS_IO;

    PilotStatus result = PILOT_STATUS_OK;
    if (length) {
        size_t written_total = 0;
        const char *cursor = (const char *)data;
        while (written_total < length) {
            int written = api->write_file(handle, cursor + written_total,
                                          length - written_total);
            if (written <= 0 || (size_t)written > length - written_total) {
                result = PILOT_STATUS_IO;
                break;
            }
            written_total += (size_t)written;
        }
    }
    if (result == PILOT_STATUS_OK && api->flush_file(handle) != 0)
        result = PILOT_STATUS_IO;
    if (api->close_file(handle) != 0 && result == PILOT_STATUS_OK)
        result = PILOT_STATUS_IO;
    return result;
}

static PilotStatus append_path_locked(const char *path,
                                      const char *line,
                                      size_t length)
{
    struct pilot_fsys_api *api = &g_pilot.fsys;
    if (!path || !line || !length || length > 1024 ||
        !api->open_file || !api->seek_file ||
        !api->write_file || !api->flush_file || !api->close_file ||
        !api->pf2_errnum || !api->pf2_inerrnum)
        return PILOT_STATUS_INVALID_ARGUMENT;

    void *handle = 0;
    int status = api->open_file(path, &handle, PILOT_FSYS_OPEN_WRITE);
    if (status == 0 && handle) {
        int64_t position = 0;
        status = api->seek_file(handle, 0, PILOT_FSYS_SEEK_END, &position);
        PilotStatus result = status == 0
            ? write_all(api, handle, line, length) : PILOT_STATUS_IO;
        if (api->close_file(handle) != 0 && result == PILOT_STATUS_OK)
            result = PILOT_STATUS_IO;
        return result;
    }

    if (!pilot_fsys_is_not_found(api, status)) return PILOT_STATUS_IO;
    if (pilot_fsys_write_new_file(path, line, length) != PILOT_STATUS_OK)
        return PILOT_STATUS_IO;

    /* The mount helper creates a new file; reopen it so Fsys_Flush confirms
       the initial record before the caller enters any module code. */
    handle = 0;
    status = api->open_file(path, &handle, PILOT_FSYS_OPEN_WRITE);
    if (status != 0 || !handle) {
        (void)pilot_fsys_is_not_found(api, status);
        return PILOT_STATUS_IO;
    }
    PilotStatus result = api->flush_file(handle) == 0
        ? PILOT_STATUS_OK : PILOT_STATUS_IO;
    if (api->close_file(handle) != 0 && result == PILOT_STATUS_OK)
        result = PILOT_STATUS_IO;
    return result;
}

static void set_fuse_state(enum pilot_fuse_state state,
                           uint64_t package,
                           enum pilot_fuse_state *state_out,
                           uint64_t *package_out)
{
    *state_out = state;
    *package_out = package;
}

/* Parse "PILOT_FUSE state=<name> package=<16 hex>" without sscanf/strtoull.
 * Modern host toolchains (glibc 2.38+ headers) redirect both to __isoc23_*
 * entry points, which the camera's glibc 2.25 does not export.  Keeping the
 * parser local makes the DSO linkable against the camera libc and keeps the
 * accepted format identical to what pilot_fuse_append_state() writes. */
static int pilot_parse_fuse_line(const char *line, size_t length,
                                 char *state, size_t state_capacity,
                                 char *package_text, size_t package_capacity,
                                 unsigned long long *package_value)
{
    static const char prefix[] = "PILOT_FUSE state=";
    static const char middle[] = " package=";
    const size_t prefix_length = sizeof(prefix) - 1u;
    const size_t middle_length = sizeof(middle) - 1u;
    size_t state_length;
    unsigned long long value = 0u;
    size_t i;

    if (length < prefix_length + 1u + middle_length + 16u)
        return 0;
    if (memcmp(line, prefix, prefix_length) != 0)
        return 0;
    line += prefix_length;
    length -= prefix_length;

    state_length = 0u;
    while (state_length < length && line[state_length] != ' ')
        ++state_length;
    if (state_length == 0u || state_length > 15u ||
        state_length >= state_capacity)
        return 0;
    memcpy(state, line, state_length);
    state[state_length] = '\0';
    line += state_length;
    length -= state_length;

    if (length != middle_length + 16u ||
        memcmp(line, middle, middle_length) != 0)
        return 0;
    line += middle_length;

    for (i = 0u; i < 16u; ++i) {
        char c = line[i];
        unsigned digit;
        if (c >= '0' && c <= '9')
            digit = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digit = (unsigned)(c - 'A' + 10);
        else
            return 0;
        value = (value << 4) | digit;
    }
    if (package_capacity < 17u)
        return 0;
    memcpy(package_text, line, 16u);
    package_text[16] = '\0';
    *package_value = value;
    return 1;
}

PilotStatus pilot_fuse_read_state(enum pilot_fuse_state *state_out,
                                  uint64_t *package_out)
{
    if (state_out) *state_out = PILOT_FUSE_STATE_INVALID;
    if (package_out) *package_out = 0;
    if (!state_out || !package_out || !g_pilot.drive_letter)
        return PILOT_STATUS_INVALID_ARGUMENT;

    char path[48];
    int path_length = snprintf(path, sizeof(path), "%c:/pilot/fuse.log",
                               g_pilot.drive_letter);
    if (path_length <= 0 || (size_t)path_length >= sizeof(path))
        return PILOT_STATUS_RANGE;

    struct pilot_fsys_api *api = &g_pilot.fsys;
    if (!api->open_file || !api->read_file || !api->seek_file ||
        !api->close_file || !api->pf2_errnum || !api->pf2_inerrnum)
        return PILOT_STATUS_UNSUPPORTED;

    void *handle = 0;
    int status = api->open_file(path, &handle, PILOT_FSYS_OPEN_READ);
    if (status != 0 || !handle) {
        if (pilot_fsys_is_not_found(api, status)) {
            set_fuse_state(PILOT_FUSE_STATE_NONE, 0,
                           state_out, package_out);
            return PILOT_STATUS_OK;
        }
        return PILOT_STATUS_IO;
    }

    int64_t end = 0;
    status = api->seek_file(handle, 0, PILOT_FSYS_SEEK_END, &end);
    if (status != 0 || end < 0) {
        (void)api->close_file(handle);
        return PILOT_STATUS_IO;
    }
    if (end == 0) {
        int close_status = api->close_file(handle);
        if (close_status != 0) return PILOT_STATUS_IO;
        set_fuse_state(PILOT_FUSE_STATE_NONE, 0, state_out, package_out);
        return PILOT_STATUS_OK;
    }

    char tail[257];
    const size_t capacity = sizeof(tail) - 1;
    int64_t start = end > (int64_t)capacity
        ? end - (int64_t)capacity : 0;
    int64_t position = 0;
    status = api->seek_file(handle, start, 0, &position);
    size_t used = 0;
    PilotStatus read_result = status == 0 ? PILOT_STATUS_OK : PILOT_STATUS_IO;
    while (read_result == PILOT_STATUS_OK && used < capacity) {
        int count = api->read_file(handle, tail + used, capacity - used);
        if (count < 0 || (size_t)count > capacity - used) {
            read_result = PILOT_STATUS_IO;
            break;
        }
        if (count == 0) break;
        used += (size_t)count;
    }
    if (api->close_file(handle) != 0 && read_result == PILOT_STATUS_OK)
        read_result = PILOT_STATUS_IO;
    if (read_result != PILOT_STATUS_OK) return read_result;
    if (!used) {
        set_fuse_state(PILOT_FUSE_STATE_INVALID, 0, state_out, package_out);
        return PILOT_STATUS_OK;
    }
    tail[used] = '\0';
    if (tail[used - 1] != '\n') {
        set_fuse_state(PILOT_FUSE_STATE_INVALID, 0, state_out, package_out);
        return PILOT_STATUS_OK;
    }

    size_t line_end = used - 1;
    size_t line_start = line_end;
    while (line_start > 0 && tail[line_start - 1] != '\n') --line_start;
    size_t line_length = line_end - line_start;
    if (!line_length || line_length >= 128) {
        set_fuse_state(PILOT_FUSE_STATE_INVALID, 0, state_out, package_out);
        return PILOT_STATUS_OK;
    }

    char line[128];
    memcpy(line, tail + line_start, line_length);
    line[line_length] = '\0';
    char state_name[16] = {0};
    char package_text[17] = {0};
    unsigned long long package = 0;
    if (!pilot_parse_fuse_line(line, line_length, state_name,
                               sizeof(state_name), package_text,
                               sizeof(package_text), &package)) {
        set_fuse_state(PILOT_FUSE_STATE_INVALID, 0, state_out, package_out);
        return PILOT_STATUS_OK;
    }

    if (strcmp(state_name, "ARMED") == 0) {
        set_fuse_state(PILOT_FUSE_STATE_ARMED, (uint64_t)package,
                       state_out, package_out);
    } else if (strcmp(state_name, "COMPLETE") == 0) {
        set_fuse_state(PILOT_FUSE_STATE_COMPLETE, (uint64_t)package,
                       state_out, package_out);
    } else if (strcmp(state_name, "TRIPPED") == 0) {
        set_fuse_state(PILOT_FUSE_STATE_TRIPPED, (uint64_t)package,
                       state_out, package_out);
    } else {
        set_fuse_state(PILOT_FUSE_STATE_INVALID, 0, state_out, package_out);
    }
    return PILOT_STATUS_OK;
}

PilotStatus pilot_fuse_append_state(enum pilot_fuse_state state,
                                    uint64_t package)
{
    const char *state_name = state == PILOT_FUSE_STATE_ARMED ? "ARMED"
        : state == PILOT_FUSE_STATE_COMPLETE ? "COMPLETE"
        : state == PILOT_FUSE_STATE_TRIPPED ? "TRIPPED" : 0;
    if (!state_name || !g_pilot.drive_letter)
        return PILOT_STATUS_INVALID_ARGUMENT;

    char path[48];
    char record[96];
    char visible_line[96];
    int path_length = snprintf(path, sizeof(path), "%c:/pilot/fuse.log",
                               g_pilot.drive_letter);
    int record_length = snprintf(record, sizeof(record),
                               "\nPILOT_FUSE state=%s package=%016llX\n",
                               state_name, (unsigned long long)package);
    int visible_length = snprintf(visible_line, sizeof(visible_line),
                                 "PILOT_FUSE state=%s package=%016llX\n",
                                 state_name, (unsigned long long)package);
    if (path_length <= 0 || (size_t)path_length >= sizeof(path) ||
        record_length <= 0 || (size_t)record_length >= sizeof(record) ||
        visible_length <= 0 || (size_t)visible_length >= sizeof(visible_line))
        return PILOT_STATUS_RANGE;

    pthread_mutex_lock(&g_pilot.log_lock);
    PilotStatus result = append_path_locked(path, record,
                                            (size_t)record_length);
    pthread_mutex_unlock(&g_pilot.log_lock);
    if (result != PILOT_STATUS_OK) return result;

    /* Keep the fuse transitions visible alongside the ordinary Pilot log. */
    (void)pilot_log_append(visible_line, (size_t)visible_length, 0);
    return PILOT_STATUS_OK;
}

void pilot_log_trim_if_needed(void)
{
    struct pilot_fsys_api *api = &g_pilot.fsys;
    if (!g_pilot.log_path[0] || !api->open_file || !api->read_file ||
        !api->write_file || !api->seek_file || !api->flush_file ||
        !api->close_file)
        return;

    pthread_mutex_lock(&g_pilot.log_lock);

    void *handle = 0;
    int status = api->open_file(g_pilot.log_path, &handle, PILOT_FSYS_OPEN_READ);
    if (status != 0 || !handle) {
        (void)pilot_fsys_is_not_found(api, status);
        pthread_mutex_unlock(&g_pilot.log_lock);
        return;
    }

    int64_t file_size = 0;
    status = api->seek_file(handle, 0, PILOT_FSYS_SEEK_END, &file_size);
    if (status != 0 || file_size <= (int64_t)PILOT_LOG_TRIM_THRESHOLD) {
        (void)api->close_file(handle);
        pthread_mutex_unlock(&g_pilot.log_lock);
        return;
    }

    int64_t start_off = file_size - (int64_t)PILOT_LOG_TRIM_KEEP;
    if (start_off < 0) start_off = 0;
    int64_t seek_pos = 0;
    status = api->seek_file(handle, start_off, PILOT_FSYS_SEEK_SET, &seek_pos);
    char *tail = (status == 0) ? (char *)malloc(PILOT_LOG_TRIM_KEEP) : 0;
    size_t read_total = 0;
    if (tail) {
        while (read_total < PILOT_LOG_TRIM_KEEP) {
            int n = api->read_file(handle, tail + read_total,
                                   PILOT_LOG_TRIM_KEEP - read_total);
            if (n <= 0) break;
            read_total += (size_t)n;
        }
    }
    (void)api->close_file(handle);

    if (tail && read_total > 0) {
        size_t skip = 0;
        if (start_off > 0) {
            const char *nl = memchr(tail, '\n', read_total);
            if (nl && (size_t)(nl - tail) + 1u < read_total)
                skip = (size_t)(nl - tail) + 1u;
        }

        static const char banner[] = "[Pilot log trimmed to last 64 KiB]\n";
        void *out = 0;
        if (api->open_file(g_pilot.log_path, &out, PILOT_FSYS_OPEN_CREATE) == 0 && out) {
            (void)write_all(api, out, banner, sizeof(banner) - 1u);
            (void)write_all(api, out, tail + skip, read_total - skip);
            (void)api->close_file(out);
        }
    }
    free(tail);

    pthread_mutex_unlock(&g_pilot.log_lock);
}

static PilotStatus log_write_direct_locked(const char *data, size_t length)
{
    if (!data || !length || !g_pilot.log_path[0])
        return PILOT_STATUS_IO;

    struct pilot_fsys_api *api = &g_pilot.fsys;
    PilotStatus result = PILOT_STATUS_IO;
    if (api->open_file && api->write_file && api->seek_file &&
        api->flush_file && api->close_file && api->pf2_errnum &&
        api->pf2_inerrnum) {
        void *handle = 0;
        int status = api->open_file(g_pilot.log_path, &handle,
                                    PILOT_FSYS_OPEN_WRITE);
        if (status == 0 && handle) {
            int64_t position = 0;
            status = api->seek_file(handle, 0, PILOT_FSYS_SEEK_END, &position);
            if (status == 0)
                result = write_all(api, handle, data, length);
            if (api->close_file(handle) != 0 && result == PILOT_STATUS_OK)
                result = PILOT_STATUS_IO;
        } else {
            /* Fsys_Open failure state belongs to this worker; consume it now. */
            int not_found = pilot_fsys_is_not_found(api, status);
            if (not_found && g_pilot.write_file) {
                result = g_pilot.write_file(g_pilot.log_path, data, length) == 0
                    ? PILOT_STATUS_OK : PILOT_STATUS_IO;
            } else if (not_found) {
                void *create_handle = 0;
                int create_status = api->open_file(g_pilot.log_path,
                                                   &create_handle,
                                                   PILOT_FSYS_OPEN_CREATE);
                if (create_status == 0 && create_handle) {
                    result = write_all(api, create_handle, data, length);
                    if (api->close_file(create_handle) != 0 &&
                        result == PILOT_STATUS_OK)
                        result = PILOT_STATUS_IO;
                }
            }
        }
    } else if (g_pilot.write_file) {
        result = g_pilot.write_file(g_pilot.log_path, data, length) == 0
            ? PILOT_STATUS_OK : PILOT_STATUS_IO;
    }
    return result;
}

static void log_mirror_tmpfs(const char *data, size_t length)
{
    int fd = open("/tmp_wbshd/pilot/pilot-boot-sd.log",
                  O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    const char *p = data;
    size_t rem = length;
    while (rem) {
        ssize_t w = write(fd, p, rem);
        if (w <= 0) break;
        p += w;
        rem -= (size_t)w;
    }
    close(fd);
}

static PilotStatus log_flush_locked(void)
{
    if (!g_log_buf_used) return PILOT_STATUS_OK;
    PilotStatus result = log_write_direct_locked(g_log_buf, g_log_buf_used);
    if (result == PILOT_STATUS_OK)
        g_log_buf_used = 0;
    return result;
}

void pilot_log_set_global_sync(int sync_only)
{
    __atomic_store_n(&g_log_global_sync, sync_only ? 1 : 0, __ATOMIC_RELEASE);
    if (sync_only)
        pilot_log_set_buffered(0);
}

int pilot_log_is_global_sync(void)
{
    return __atomic_load_n(&g_log_global_sync, __ATOMIC_ACQUIRE);
}

void pilot_log_set_buffered(int enabled)
{
    int eff = (enabled && !pilot_log_is_global_sync()) ? 1 : 0;
    pthread_mutex_lock(&g_pilot.log_lock);
    if (!eff && g_log_buf_used)
        (void)log_flush_locked();
    g_log_buffered = eff;
    pthread_mutex_unlock(&g_pilot.log_lock);
}

PilotStatus pilot_log_flush(void)
{
    uint64_t t_log0 = pilot_boot_now_us();
    pthread_mutex_lock(&g_pilot.log_lock);
    int had_data = g_log_buf_used > 0;
    PilotStatus result = log_flush_locked();
    pthread_mutex_unlock(&g_pilot.log_lock);
    if (had_data)
        pilot_boot_add_log_append_us(pilot_boot_now_us() - t_log0);
    return result;
}

static void *log_flusher_thread(void *unused)
{
    (void)unused;
    const struct timespec interval = {1, 0}; /* 1s periodic flush */
    for (;;) {
        (void)nanosleep(&interval, 0);
        if (!__atomic_load_n(&g_pilot.optional_features_enabled, __ATOMIC_ACQUIRE))
            continue;
        (void)pilot_log_flush();
        pilot_module_log_flush_all();
    }
    return 0;
}

void pilot_log_start_flusher(void)
{
    if (__atomic_exchange_n(&g_log_flusher_started, 1, __ATOMIC_ACQ_REL))
        return;
    pthread_t tid;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) {
        __atomic_store_n(&g_log_flusher_started, 0, __ATOMIC_RELEASE);
        return;
    }
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&tid, &attr, log_flusher_thread, 0) != 0)
        __atomic_store_n(&g_log_flusher_started, 0, __ATOMIC_RELEASE);
    pthread_attr_destroy(&attr);
}

PilotStatus pilot_log_append_ex(const char *line,
                                size_t length,
                                int optional_api_call,
                                int force_sync)
{
    if (!line || !length || length > 1024) return PILOT_STATUS_INVALID_ARGUMENT;
    if (optional_api_call && !g_pilot.optional_features_enabled)
        return PILOT_STATUS_DISABLED;
    if (!g_pilot.log_path[0])
        return PILOT_STATUS_IO;

    uint64_t t_log0 = pilot_boot_now_us();
    int sync_now = force_sync || pilot_log_is_global_sync();
    pthread_mutex_lock(&g_pilot.log_lock);
    PilotStatus result = PILOT_STATUS_OK;
    if (g_log_buffered && !sync_now) {
        log_mirror_tmpfs(line, length);
        if (g_log_buf_used + length > sizeof(g_log_buf)) {
            result = log_flush_locked();
        }
        if (result == PILOT_STATUS_OK &&
            g_log_buf_used + length <= sizeof(g_log_buf)) {
            memcpy(g_log_buf + g_log_buf_used, line, length);
            g_log_buf_used += length;
        } else if (result == PILOT_STATUS_OK) {
            result = log_write_direct_locked(line, length);
        }
    } else {
        if (g_log_buf_used)
            (void)log_flush_locked();
        result = log_write_direct_locked(line, length);
    }
    pthread_mutex_unlock(&g_pilot.log_lock);
    pilot_boot_add_log_append_us(pilot_boot_now_us() - t_log0);
    return result;
}

PilotStatus pilot_log_append(const char *line,
                             size_t length,
                             int optional_api_call)
{
    return pilot_log_append_ex(line, length, optional_api_call, 0);
}
