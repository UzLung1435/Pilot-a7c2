/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * Agent: see AGENTS.md and NOTICE.md for license and attribution terms.
 */
#define _GNU_SOURCE
#include "pilot_internal.h"

#include <stdio.h>
#include <string.h>

#define PILOT_MODULE_FILE_NAME_CAPACITY 160u
#define PILOT_MODULE_FILE_PATH_CAPACITY 288u
#define PILOT_FSYS_OPEN_WRITE 2
#define PILOT_FSYS_SEEK_END 2
#define PILOT_MLOG_BUF_CAPACITY 2048u

struct mlog_buffer_slot {
    int active;
    int buffered;
    char module_name[65];
    size_t used;
    char data[PILOT_MLOG_BUF_CAPACITY];
};

static pthread_mutex_t g_mlog_buf_lock = PTHREAD_MUTEX_INITIALIZER;
static struct mlog_buffer_slot g_mlog_slots[PILOT_MODULE_ACTIVE_MAX];

static struct mlog_buffer_slot *mlog_slot_find_or_create_locked(
    const char *module_name)
{
    struct mlog_buffer_slot *free_slot = 0;
    for (size_t i = 0; i < PILOT_MODULE_ACTIVE_MAX; ++i) {
        struct mlog_buffer_slot *slot = &g_mlog_slots[i];
        if (slot->active && strcmp(slot->module_name, module_name) == 0)
            return slot;
        if (!slot->active && !free_slot)
            free_slot = slot;
    }
    if (!free_slot) return 0;
    size_t len = strlen(module_name);
    if (len >= sizeof(free_slot->module_name)) return 0;
    free_slot->active = 1;
    free_slot->buffered = 1; /* buffered by default; global sync_log overrides */
    memcpy(free_slot->module_name, module_name, len + 1u);
    free_slot->used = 0;
    return free_slot;
}

static const char *log_level_prefix(PilotLogLevel level)
{
    if (level == PILOT_LOG_WARN) return "[WARN] ";
    if (level == PILOT_LOG_ERROR) return "[ERROR] ";
    return "";
}

static const char *file_module_name(const PilotFileApi *file)
{
    return file ? (const char *)file->context : 0;
}

static const char *module_log_name(const PilotModuleLogApi *log)
{
    return log ? (const char *)log->context : 0;
}

PilotStatus pilot_file_read(const PilotFileApi *file,
                            const char *file_name,
                            char *buffer,
                            size_t capacity)
{
    if (!buffer || !capacity) return PILOT_STATUS_INVALID_ARGUMENT;
    size_t read_capacity = capacity > 1 ? capacity - 1 : capacity;
    size_t length = 0;
    PilotStatus status = pilot_file_read_bytes(file, file_name, buffer,
                                               read_capacity, &length);
    if (status != PILOT_STATUS_OK) return status;
    if (length >= capacity) return PILOT_STATUS_RANGE;
    buffer[length] = '\0';
    return PILOT_STATUS_OK;
}

PilotStatus pilot_file_write(const PilotFileApi *file,
                             const char *file_name,
                             const char *text)
{
    if (!text) return PILOT_STATUS_INVALID_ARGUMENT;
    return pilot_file_write_bytes(file, file_name, text, strlen(text));
}

PilotStatus pilot_file_append(const PilotFileApi *file,
                              const char *file_name,
                              const char *text)
{
    if (!text) return PILOT_STATUS_INVALID_ARGUMENT;
    return pilot_file_append_bytes(file, file_name, text, strlen(text));
}

PilotStatus pilot_file_read_bytes(const PilotFileApi *file,
                                  const char *file_name,
                                  void *buffer,
                                  size_t capacity,
                                  size_t *length_out)
{
    const char *module_name = file_module_name(file);
    if (!module_name) return PILOT_STATUS_INVALID_ARGUMENT;
    return pilot_module_file_read_impl(module_name, file_name, buffer,
                                       capacity, length_out);
}

PilotStatus pilot_file_write_bytes(const PilotFileApi *file,
                                   const char *file_name,
                                   const void *data,
                                   size_t length)
{
    const char *module_name = file_module_name(file);
    if (!module_name) return PILOT_STATUS_INVALID_ARGUMENT;
    return pilot_module_file_write_impl(module_name, file_name, data, length);
}

PilotStatus pilot_file_append_bytes(const PilotFileApi *file,
                                    const char *file_name,
                                    const void *data,
                                    size_t length)
{
    const char *module_name = file_module_name(file);
    if (!module_name) return PILOT_STATUS_INVALID_ARGUMENT;
    return pilot_module_file_append_impl(module_name, file_name, data, length);
}

static PilotStatus mlog_flush_module(const char *module_name)
{
    char snap[PILOT_MLOG_BUF_CAPACITY];
    size_t snap_len = 0;

    pthread_mutex_lock(&g_mlog_buf_lock);
    for (size_t i = 0; i < PILOT_MODULE_ACTIVE_MAX; ++i) {
        struct mlog_buffer_slot *slot = &g_mlog_slots[i];
        if (slot->active && strcmp(slot->module_name, module_name) == 0) {
            if (slot->used > 0) {
                snap_len = slot->used;
                memcpy(snap, slot->data, snap_len);
                slot->used = 0;
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_mlog_buf_lock);

    if (!snap_len) return PILOT_STATUS_OK;
    return pilot_module_file_append_impl(module_name, "module.log",
                                         snap, snap_len);
}

void pilot_module_log_flush_all(void)
{
    for (size_t i = 0; i < PILOT_MODULE_ACTIVE_MAX; ++i) {
        char mod_name[65];
        char snap[PILOT_MLOG_BUF_CAPACITY];
        size_t snap_len = 0;

        pthread_mutex_lock(&g_mlog_buf_lock);
        struct mlog_buffer_slot *slot = &g_mlog_slots[i];
        if (slot->active && slot->used > 0) {
            memcpy(mod_name, slot->module_name, sizeof(mod_name));
            snap_len = slot->used;
            memcpy(snap, slot->data, snap_len);
            slot->used = 0;
        }
        pthread_mutex_unlock(&g_mlog_buf_lock);

        if (snap_len > 0) {
            (void)pilot_module_file_append_impl(mod_name, "module.log",
                                                snap, snap_len);
        }
    }
}

PilotStatus pilot_module_log_set_buffered(const PilotModuleLogApi *log,
                                          int enabled)
{
    const char *module_name = module_log_name(log);
    if (!module_name) return PILOT_STATUS_INVALID_ARGUMENT;

    int need_flush = 0;
    pthread_mutex_lock(&g_mlog_buf_lock);
    struct mlog_buffer_slot *slot = mlog_slot_find_or_create_locked(module_name);
    if (slot) {
        slot->buffered = enabled ? 1 : 0;
        if (!slot->buffered && slot->used > 0)
            need_flush = 1;
    }
    pthread_mutex_unlock(&g_mlog_buf_lock);

    if (need_flush)
        return mlog_flush_module(module_name);
    return slot ? PILOT_STATUS_OK : PILOT_STATUS_RANGE;
}

PilotStatus pilot_module_log_flush(const PilotModuleLogApi *log)
{
    const char *module_name = module_log_name(log);
    if (!module_name) return PILOT_STATUS_INVALID_ARGUMENT;
    return mlog_flush_module(module_name);
}

PilotStatus pilot_module_log_print_ex(const PilotModuleLogApi *log,
                                      PilotLogLevel level,
                                      uint32_t flags,
                                      const char *message)
{
    const char *module_name = module_log_name(log);
    if (!module_name || !message || !*message)
        return PILOT_STATUS_INVALID_ARGUMENT;
    if (!__atomic_load_n(&g_pilot.optional_features_enabled, __ATOMIC_ACQUIRE))
        return PILOT_STATUS_DISABLED;
    size_t message_length = strlen(message);
    if (message_length > 768) return PILOT_STATUS_RANGE;

    char line[912];
    char timestamp[32];
    size_t used = 0;
    if (pilot_time_utc_impl(timestamp, sizeof(timestamp)) == PILOT_STATUS_OK) {
        int count = snprintf(line, sizeof(line), "%s ", timestamp);
        if (count <= 0 || (size_t)count >= sizeof(line))
            return PILOT_STATUS_RANGE;
        used = (size_t)count;
    }
    const char *prefix = log_level_prefix(level);
    size_t prefix_len = strlen(prefix);
    if (prefix_len + message_length > sizeof(line) - used - 2)
        return PILOT_STATUS_RANGE;
    if (prefix_len) {
        memcpy(line + used, prefix, prefix_len);
        used += prefix_len;
    }
    memcpy(line + used, message, message_length);
    used += message_length;
    if (line[used - 1] != '\n') line[used++] = '\n';

    int force_sync = (level >= PILOT_LOG_ERROR) ||
                     ((flags & PILOT_LOG_FLAG_SYNC) != 0u) ||
                     pilot_log_is_global_sync();

    char flush_snap[PILOT_MLOG_BUF_CAPACITY];
    size_t flush_len = 0;
    int stored = 0;

    pthread_mutex_lock(&g_mlog_buf_lock);
    struct mlog_buffer_slot *slot = mlog_slot_find_or_create_locked(module_name);
    if (slot && slot->buffered && !force_sync && used <= PILOT_MLOG_BUF_CAPACITY) {
        if (slot->used + used > PILOT_MLOG_BUF_CAPACITY) {
            flush_len = slot->used;
            memcpy(flush_snap, slot->data, flush_len);
            slot->used = 0;
        }
        memcpy(slot->data + slot->used, line, used);
        slot->used += used;
        stored = 1;
    } else if (slot && slot->used > 0) {
        flush_len = slot->used;
        memcpy(flush_snap, slot->data, flush_len);
        slot->used = 0;
    }
    pthread_mutex_unlock(&g_mlog_buf_lock);

    if (flush_len > 0) {
        PilotStatus rc = pilot_module_file_append_impl(
            module_name, "module.log", flush_snap, flush_len);
        if (rc != PILOT_STATUS_OK && stored)
            return rc;
    }
    if (stored)
        return PILOT_STATUS_OK;

    return pilot_module_file_append_impl(module_name, "module.log",
                                         line, used);
}

PilotStatus pilot_module_log_print(const PilotModuleLogApi *log,
                                   const char *message)
{
    return pilot_module_log_print_ex(log, PILOT_LOG_INFO, 0u, message);
}

static int valid_path_segment(const char *seg, size_t len)
{
    if (!seg || len == 0 || seg[0] == '.') return 0;
    if (len == 2 && seg[0] == '.' && seg[1] == '.') return 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char ch = (unsigned char)seg[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
              (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' ||
              ch == '.'))
            return 0;
    }
    return 1;
}

static int valid_rel_subpath(const char *name)
{
    if (!name || !*name || name[0] == '/') return 0;
    size_t length = strlen(name);
    if (length >= PILOT_MODULE_FILE_NAME_CAPACITY || name[length - 1u] == '/')
        return 0;

    const char *p = name;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t seg_len = slash ? (size_t)(slash - p) : strlen(p);
        if (!valid_path_segment(p, seg_len))
            return 0;
        if (!slash) break;
        p = slash + 1;
    }
    return 1;
}

static void ensure_parent_dirs(const char *full_path)
{
    if (!full_path || !g_pilot.mkdir_path) return;
    /* Expect "<drive>:/..." */
    if (!full_path[0] || full_path[1] != ':' || full_path[2] != '/')
        return;

    char dir_buf[PILOT_MODULE_FILE_PATH_CAPACITY];
    size_t total = strlen(full_path);
    if (total >= sizeof(dir_buf)) return;
    memcpy(dir_buf, full_path, total + 1u);

    for (size_t i = 3u; i < total; ++i) {
        if (dir_buf[i] == '/') {
            dir_buf[i] = '\0';
            (void)g_pilot.mkdir_path(dir_buf);
            dir_buf[i] = '/';
        }
    }
}

static PilotStatus module_file_path(const char *module_name,
                                    const char *file_name,
                                    int for_write,
                                    char path[PILOT_MODULE_FILE_PATH_CAPACITY])
{
    if (!file_name || !*file_name) return PILOT_STATUS_INVALID_ARGUMENT;

    if (file_name[0] == '/') {
        /* Root-relative SD path ("/pilot/...", "/DCIM/..."):
         * - Reads are allowed anywhere on the mounted SD card (no '..').
         * - Writes/appends are restricted to "/pilot/shared/<subpath>". */
        char drive = g_pilot.drive_letter;
        if (!drive) return PILOT_STATUS_DISABLED;
        if (for_write) {
            static const char shared_prefix[] = "/pilot/shared/";
            const size_t prefix_len = sizeof(shared_prefix) - 1u;
            if (strncmp(file_name, shared_prefix, prefix_len) != 0 ||
                !valid_rel_subpath(file_name + prefix_len))
                return PILOT_STATUS_INVALID_ARGUMENT;
        } else {
            if (!valid_rel_subpath(file_name + 1))
                return PILOT_STATUS_INVALID_ARGUMENT;
        }
        int length = snprintf(path, PILOT_MODULE_FILE_PATH_CAPACITY, "%c:%s",
                              drive, file_name);
        if (length <= 0 || (size_t)length >= PILOT_MODULE_FILE_PATH_CAPACITY)
            return PILOT_STATUS_RANGE;
        if (for_write)
            ensure_parent_dirs(path);
        return PILOT_STATUS_OK;
    }

    if (!valid_rel_subpath(file_name)) return PILOT_STATUS_INVALID_ARGUMENT;

    char module_dir[128];
    PilotStatus status = pilot_get_module_dir_impl(module_name, module_dir,
                                                   sizeof(module_dir));
    if (status != PILOT_STATUS_OK) return status;

    int length = snprintf(path, PILOT_MODULE_FILE_PATH_CAPACITY, "%s%s",
                          module_dir, file_name);
    if (length <= 0 ||
        (size_t)length >= PILOT_MODULE_FILE_PATH_CAPACITY)
        return PILOT_STATUS_RANGE;
    if (for_write && strchr(file_name, '/') != 0)
        ensure_parent_dirs(path);
    return PILOT_STATUS_OK;
}

static int file_api_ready(void)
{
    const struct pilot_fsys_api *api = &g_pilot.fsys;
    return api->open_file && api->read_file &&
           api->write_file && api->seek_file && api->flush_file &&
           api->close_file && api->pf2_errnum && api->pf2_inerrnum;
}

static PilotStatus flush_path(const char *path)
{
    struct pilot_fsys_api *api = &g_pilot.fsys;
    void *handle = 0;
    int status = api->open_file(path, &handle, PILOT_FSYS_OPEN_WRITE);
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

static PilotStatus write_all(void *handle, const void *data, size_t length)
{
    struct pilot_fsys_api *api = &g_pilot.fsys;
    const unsigned char *cursor = data;
    size_t written_total = 0;
    while (written_total < length) {
        int written = api->write_file(handle, cursor + written_total,
                                      length - written_total);
        if (written <= 0 || (size_t)written > length - written_total)
            return PILOT_STATUS_IO;
        written_total += (size_t)written;
    }
    return api->flush_file(handle) == 0
        ? PILOT_STATUS_OK : PILOT_STATUS_IO;
}

PilotStatus pilot_module_file_read_impl(const char *module_name,
                                        const char *file_name,
                                        void *buffer,
                                        size_t capacity,
                                        size_t *length_out)
{
    if (length_out) *length_out = 0;
    if (!__atomic_load_n(&g_pilot.optional_features_enabled, __ATOMIC_ACQUIRE))
        return PILOT_STATUS_DISABLED;
    if (!buffer || !capacity || capacity > PILOT_MODULE_FILE_TRANSFER_MAX ||
        !length_out)
        return capacity > PILOT_MODULE_FILE_TRANSFER_MAX
            ? PILOT_STATUS_RANGE : PILOT_STATUS_INVALID_ARGUMENT;
    if (!file_api_ready()) return PILOT_STATUS_UNSUPPORTED;

    if (file_name && strcmp(file_name, "module.log") == 0)
        (void)mlog_flush_module(module_name);

    char path[PILOT_MODULE_FILE_PATH_CAPACITY];
    PilotStatus result = module_file_path(module_name, file_name, 0, path);
    if (result != PILOT_STATUS_OK) return result;

    int not_found = 0;
    pthread_mutex_lock(&g_pilot.log_lock);
    result = pilot_fsys_read_all(&g_pilot.fsys, path, buffer, capacity,
                                 length_out, &not_found);
    pthread_mutex_unlock(&g_pilot.log_lock);
    if (not_found) return PILOT_STATUS_NOT_FOUND;
    return result;
}

PilotStatus pilot_module_file_write_impl(const char *module_name,
                                         const char *file_name,
                                         const void *data,
                                         size_t length)
{
    if (!__atomic_load_n(&g_pilot.optional_features_enabled, __ATOMIC_ACQUIRE))
        return PILOT_STATUS_DISABLED;
    if ((!data && length) || length > PILOT_MODULE_FILE_TRANSFER_MAX)
        return length > PILOT_MODULE_FILE_TRANSFER_MAX
            ? PILOT_STATUS_RANGE : PILOT_STATUS_INVALID_ARGUMENT;
    if (!file_api_ready()) return PILOT_STATUS_UNSUPPORTED;

    if (file_name && strcmp(file_name, "module.log") == 0)
        (void)mlog_flush_module(module_name);

    char path[PILOT_MODULE_FILE_PATH_CAPACITY];
    PilotStatus result = module_file_path(module_name, file_name, 1, path);
    if (result != PILOT_STATUS_OK) return result;

    static const char empty_file = '\0';
    if (!data) data = &empty_file;

    pthread_mutex_lock(&g_pilot.log_lock);
    result = pilot_fsys_write_new_file(path, data, length);
    if (result == PILOT_STATUS_OK && g_pilot.write_file)
        result = flush_path(path);
    pthread_mutex_unlock(&g_pilot.log_lock);
    return result;
}

PilotStatus pilot_module_file_append_impl(const char *module_name,
                                          const char *file_name,
                                          const void *data,
                                          size_t length)
{
    if (!__atomic_load_n(&g_pilot.optional_features_enabled, __ATOMIC_ACQUIRE))
        return PILOT_STATUS_DISABLED;
    if ((!data && length) || length > PILOT_MODULE_FILE_TRANSFER_MAX)
        return length > PILOT_MODULE_FILE_TRANSFER_MAX
            ? PILOT_STATUS_RANGE : PILOT_STATUS_INVALID_ARGUMENT;
    if (!file_api_ready()) return PILOT_STATUS_UNSUPPORTED;

    char path[PILOT_MODULE_FILE_PATH_CAPACITY];
    PilotStatus result = module_file_path(module_name, file_name, 1, path);
    if (result != PILOT_STATUS_OK) return result;
    if (!length) return PILOT_STATUS_OK;

    struct pilot_fsys_api *api = &g_pilot.fsys;
    pthread_mutex_lock(&g_pilot.log_lock);

    void *handle = 0;
    int status = api->open_file(path, &handle, PILOT_FSYS_OPEN_WRITE);
    if (status == 0 && handle) {
        int64_t position = 0;
        status = api->seek_file(handle, 0, PILOT_FSYS_SEEK_END, &position);
        result = status == 0
            ? write_all(handle, data, length) : PILOT_STATUS_IO;
        if (api->close_file(handle) != 0 && result == PILOT_STATUS_OK)
            result = PILOT_STATUS_IO;
    } else if (pilot_fsys_is_not_found(api, status)) {
        result = pilot_fsys_write_new_file(path, data, length);
        if (result == PILOT_STATUS_OK && g_pilot.write_file)
            result = flush_path(path);
    } else {
        result = PILOT_STATUS_IO;
    }

    pthread_mutex_unlock(&g_pilot.log_lock);
    return result;
}
