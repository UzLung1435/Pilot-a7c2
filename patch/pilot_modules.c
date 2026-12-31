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
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PILOT_MANIFEST_CAPACITY 8192u
#define PILOT_MODULE_NAME_CAPACITY 65u
#define PILOT_MODULE_MAX_BYTES (2u * 1024u * 1024u)
#define PILOT_MODULE_MAX_TOTAL_BYTES (8u * 1024u * 1024u)
#define PILOT_MODULE_STAGE_DIR "/tmp_wbshd/pilot/modules"
#define PILOT_STAGE_IO_BUF_SIZE (64u * 1024u)
#define PILOT_FNV64_OFFSET 14695981039346656037ull
#define PILOT_FNV64_PRIME 1099511628211ull

struct pilot_loader_workspace {
    char manifest[PILOT_MANIFEST_CAPACITY];
    char seen[PILOT_MODULE_CATALOG_MAX][PILOT_MODULE_NAME_CAPACITY];
    char names[PILOT_MODULE_ACTIVE_MAX][PILOT_MODULE_NAME_CAPACITY];
    char staged_paths[PILOT_MODULE_ACTIVE_MAX][160];
    char vers[PILOT_MODULE_ACTIVE_MAX][32];
    uint8_t src_internal[PILOT_MODULE_ACTIVE_MAX];
    uint8_t cap_internal[PILOT_MODULE_ACTIVE_MAX];
    uint32_t stage_ms[PILOT_MODULE_ACTIVE_MAX];
    uint32_t dlopen_ms[PILOT_MODULE_ACTIVE_MAX];
    uint32_t init_ms[PILOT_MODULE_ACTIVE_MAX];
    uint32_t total_ms[PILOT_MODULE_ACTIVE_MAX];
    char stage_buf[PILOT_STAGE_IO_BUF_SIZE];
};

struct json_cursor {
    const char *cursor;
    const char *end;
};

static void json_skip_space(struct json_cursor *json)
{
    while (json->cursor < json->end &&
           (*json->cursor == ' ' || *json->cursor == '\t' ||
            *json->cursor == '\r' || *json->cursor == '\n'))
        ++json->cursor;
}

static int json_expect(struct json_cursor *json, char expected)
{
    json_skip_space(json);
    if (json->cursor == json->end || *json->cursor != expected) return 0;
    ++json->cursor;
    return 1;
}

static int json_peek(struct json_cursor *json, char *ch_out)
{
    json_skip_space(json);
    if (json->cursor == json->end) return 0;
    *ch_out = *json->cursor;
    return 1;
}

static int json_parse_string(struct json_cursor *json,
                             char *out,
                             size_t cap)
{
    if (!json_expect(json, '"')) return 0;
    size_t len = 0;
    while (json->cursor < json->end && *json->cursor != '"') {
        unsigned char ch = (unsigned char)*json->cursor++;
        if (ch < 0x20 || ch == '\\' || len + 1 >= cap) return 0;
        out[len++] = (char)ch;
    }
    if (json->cursor == json->end || *json->cursor++ != '"') return 0;
    out[len] = '\0';
    return 1;
}

static int json_parse_module_name(struct json_cursor *json,
                                  char out[PILOT_MODULE_NAME_CAPACITY])
{
    if (!json_parse_string(json, out, PILOT_MODULE_NAME_CAPACITY)) return 0;
    size_t len = strlen(out);
    if (len < 4 || strcmp(out + len - 3, ".so") != 0 ||
        out[0] == '.' || strstr(out, ".."))
        return 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char ch = (unsigned char)out[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
              (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' ||
              ch == '.'))
            return 0;
    }
    return 1;
}

static int json_parse_bool(struct json_cursor *json, int *val_out)
{
    json_skip_space(json);
    size_t rem = (size_t)(json->end - json->cursor);
    if (rem >= 4 && memcmp(json->cursor, "true", 4) == 0) {
        json->cursor += 4;
        *val_out = 1;
        return 1;
    }
    if (rem >= 5 && memcmp(json->cursor, "false", 5) == 0) {
        json->cursor += 5;
        *val_out = 0;
        return 1;
    }
    return 0;
}

static int json_parse_module_entry_obj(struct json_cursor *json,
                                       char name[PILOT_MODULE_NAME_CAPACITY],
                                       int *enabled_out)
{
    if (!json_expect(json, '{')) return 0;
    int has_name = 0;
    int enabled = 1;
    char next = 0;
    if (!json_peek(json, &next)) return 0;
    while (next != '}') {
        char key[32];
        if (!json_parse_string(json, key, sizeof(key)) ||
            !json_expect(json, ':'))
            return 0;
        if (strcmp(key, "name") == 0) {
            if (has_name || !json_parse_module_name(json, name)) return 0;
            has_name = 1;
        } else if (strcmp(key, "enabled") == 0) {
            if (!json_parse_bool(json, &enabled)) return 0;
        } else {
            return 0;
        }
        if (!json_peek(json, &next)) return 0;
        if (next == ',') {
            ++json->cursor;
            if (!json_peek(json, &next) || next == '}') return 0;
            continue;
        }
        break;
    }
    if (!has_name || !json_expect(json, '}')) return 0;
    *enabled_out = enabled;
    return 1;
}

static int append_module_name(struct pilot_loader_workspace *ws, size_t *seen_count,
                              size_t *count,
                              const char *name,
                              int enabled)
{
    if (*seen_count >= PILOT_MODULE_CATALOG_MAX) return 0;
    for (size_t i = 0; i < *seen_count; ++i)
        if (strcmp(ws->seen[i], name) == 0) return 0;
    memcpy(ws->seen[(*seen_count)++], name, strlen(name) + 1);
    if (!enabled) return 1;
    if (*count >= PILOT_MODULE_MAX_COUNT) return 0;
    memcpy(ws->names[*count], name, strlen(name) + 1);
    ++(*count);
    return 1;
}

static int parse_modules_json(const char *data,
                              size_t length,
                              struct pilot_loader_workspace *ws,
                              size_t *count_out)
{
    struct json_cursor json = {data, data + length};
    size_t count = 0, seen_count = 0;
    char key[16];
    char container = 0;

    if (!json_expect(&json, '{')) return 0;
    if (!json_parse_string(&json, key, sizeof(key)) ||
        strcmp(key, "modules") != 0 || !json_expect(&json, ':') ||
        !json_peek(&json, &container))
        return 0;

    if (container == '[') {
        ++json.cursor;
        char next = 0;
        if (!json_peek(&json, &next)) return 0;
        while (next != ']') {
            char name[PILOT_MODULE_NAME_CAPACITY];
            int enabled = 1;
            if (next == '"') {
                if (!json_parse_module_name(&json, name)) return 0;
            } else if (next == '{') {
                if (!json_parse_module_entry_obj(&json, name, &enabled))
                    return 0;
            } else {
                return 0;
            }
            if (!append_module_name(ws, &seen_count, &count, name, enabled)) return 0;
            if (!json_peek(&json, &next)) return 0;
            if (next == ',') {
                ++json.cursor;
                if (!json_peek(&json, &next) || next == ']') return 0;
                continue;
            }
            break;
        }
        if (!json_expect(&json, ']')) return 0;
    } else if (container == '{') {
        ++json.cursor;
        char next = 0;
        if (!json_peek(&json, &next)) return 0;
        while (next != '}') {
            char name[PILOT_MODULE_NAME_CAPACITY];
            int enabled = 0;
            if (!json_parse_module_name(&json, name) ||
                !json_expect(&json, ':') ||
                !json_parse_bool(&json, &enabled) ||
                !append_module_name(ws, &seen_count, &count, name, enabled))
                return 0;
            if (!json_peek(&json, &next)) return 0;
            if (next == ',') {
                ++json.cursor;
                if (!json_peek(&json, &next) || next == '}') return 0;
                continue;
            }
            break;
        }
        if (!json_expect(&json, '}')) return 0;
    } else {
        return 0;
    }

    if (!json_expect(&json, '}')) return 0;
    json_skip_space(&json);
    if (json.cursor != json.end) return 0;
    *count_out = count;
    return 1;
}

static int module_data_name(const char *filename,
                            char name[PILOT_MODULE_NAME_CAPACITY])
{
    size_t length = filename ? strlen(filename) : 0;
    if (length <= 3 || strcmp(filename + length - 3, ".so") != 0 ||
        length - 3 >= PILOT_MODULE_NAME_CAPACITY)
        return 0;
    memcpy(name, filename, length - 3);
    name[length - 3] = '\0';
    return 1;
}

static int valid_filename(const char *name)
{
    if (!name || !*name || name[0] == '.' || strstr(name, "..")) return 0;
    size_t length = strlen(name);
    if (length < 4 || length >= PILOT_MODULE_NAME_CAPACITY ||
        strcmp(name + length - 3, ".so") != 0)
        return 0;
    for (size_t i = 0; i < length; ++i) {
        unsigned char ch = (unsigned char)name[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
              (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' ||
              ch == '.'))
            return 0;
    }
    return 1;
}

static void module_log(const char *message)
{
    const PilotApi *api = PILOT_GET_API_FN();
    if (api && api->log && api->log->print)
        (void)api->log->print(message);
}

#ifndef PILOT_MODEL_A6700
static const char *const pilot_known_model_ids[] = PILOT_MODEL_IDS;

/* Check the per-body model tag before calling pilot_module_init().
 * Enabled on non-default bodies (e.g. A7C2) so an untagged or wrong-body
 * module cannot be loaded by mistake, while keeping the A6700 DSO unchanged. */
static int module_model_matches(void *handle,
                                char *found_out,
                                size_t found_capacity)
{
    if (found_out && found_capacity) found_out[0] = '\0';
    if (dlsym(handle, PILOT_MODULE_MODEL_SYMBOL)) return 1;

    for (size_t i = 0; pilot_known_model_ids[i]; ++i) {
        const char *model_id = pilot_known_model_ids[i];
        if (strcmp(model_id, PILOT_MODEL_ID) == 0) continue;
        char candidate[64];
        int length = snprintf(candidate, sizeof(candidate), "%s%s",
                              PILOT_MODULE_MODEL_PREFIX, model_id);
        if (length <= 0 || (size_t)length >= sizeof(candidate)) continue;
        if (dlsym(handle, candidate)) {
            if (found_out && found_capacity)
                snprintf(found_out, found_capacity, "%s", model_id);
            return 0;
        }
    }

    if (found_out && found_capacity)
        snprintf(found_out, found_capacity, "%s", "none");
    return 0;
}
#endif

/* Per-module lines must carry the manifest name: the main log has no other
 * way to tell which module succeeded or failed. Prefixing here keeps every
 * call site consistent and stays below the 768-byte api_log_write() limit. */
static void module_log_named(const char *name, const char *format, ...)
{
    char body[640];
    va_list args;
    va_start(args, format);
    int length = vsnprintf(body, sizeof(body), format, args);
    va_end(args);
    if (length <= 0 || (size_t)length >= sizeof(body)) return;

    char message[768];
    int total = snprintf(message, sizeof(message), "name=%s %s",
                         name ? name : "unknown", body);
    if (total > 0 && (size_t)total < sizeof(message))
        module_log(message);
}

static int ensure_directory(const char *path)
{
    if (mkdir(path, 0700) == 0) return 1;
    int error = errno;
    if (error != EEXIST) return 0;

    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return 0;
    if (close(fd) == 0) return 1;
    return 0;
}

static int ensure_stage_directory(void)
{
    return ensure_directory("/tmp_wbshd/pilot") &&
           ensure_directory(PILOT_MODULE_STAGE_DIR);
}

static void log_system_error(const char *operation, const char *path, int error)
{
    char message[256];
    int length = snprintf(message, sizeof(message),
                          "Pilot %s failed path=%s errno=%d",
                          operation, path, error);
    if (length > 0 && (size_t)length < sizeof(message))
        module_log(message);
}

static uint64_t package_hash_update(uint64_t hash,
                                    const void *data,
                                    size_t length)
{
    const unsigned char *bytes = data;
    for (size_t i = 0; i < length; ++i) {
        hash ^= bytes[i];
        hash *= PILOT_FNV64_PRIME;
    }
    return hash;
}

static PilotStatus stage_module(const char *name,
                                char destination[160],
                                size_t *staged_total_bytes,
                                uint64_t *package_hash,
                                char *io_buf,
                                size_t io_buf_size)
{
    if (!valid_filename(name) || !staged_total_bytes ||
        !package_hash ||
        *staged_total_bytes > PILOT_MODULE_MAX_TOTAL_BYTES)
        return PILOT_STATUS_INVALID_ARGUMENT;

    *package_hash = package_hash_update(*package_hash, name, strlen(name) + 1);

    char source[160];
    int source_size = snprintf(source, sizeof(source), "%c:/pilot/%s",
                               g_pilot.drive_letter, name);
    int destination_size = snprintf(destination, 160,
                                    PILOT_MODULE_STAGE_DIR "/%s",
                                    name);
    if (source_size <= 0 || (size_t)source_size >= sizeof(source) ||
        destination_size <= 0 || destination_size >= 160)
        return PILOT_STATUS_RANGE;

    void *input = 0;
    int open_status = g_pilot.fsys.open_file(source, &input, 1);
    if (open_status != 0 || !input) {
        (void)pilot_fsys_is_not_found(&g_pilot.fsys, open_status);
        char message[224];
        int length = snprintf(message, sizeof(message),
                              "Pilot source open failed path=%s fsys=0x%08x",
                              source, (unsigned int)open_status);
        if (length > 0 && (size_t)length < sizeof(message))
            module_log(message);
        return PILOT_STATUS_IO;
    }

    int output = open(destination, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (output < 0) {
        int error = errno;
        (void)g_pilot.fsys.close_file(input);
        log_system_error("stage open", destination, error);
        return PILOT_STATUS_IO;
    }

    /* char buffer[4096]; -- replaced by heap-allocated 64 KiB io_buf in workspace */
    size_t total = 0;
    PilotStatus result = PILOT_STATUS_OK;
    uint64_t t_stage_start = pilot_boot_now_us();
    uint64_t read_us = 0;
    uint64_t write_us = 0;
    uint32_t read_calls = 0;
    for (;;) {
        uint64_t tr0 = pilot_boot_now_us();
        int count = g_pilot.fsys.read_file(input, io_buf, io_buf_size);
        read_us += pilot_boot_now_us() - tr0;
        ++read_calls;
        if (count < 0) {
            module_log("Pilot source read failed");
            result = PILOT_STATUS_IO;
            break;
        }
        if (count == 0) break;
        if ((size_t)count > io_buf_size ||
            total > PILOT_MODULE_MAX_BYTES - (size_t)count ||
            total > PILOT_MODULE_MAX_TOTAL_BYTES - *staged_total_bytes ||
            (size_t)count > PILOT_MODULE_MAX_TOTAL_BYTES -
                                *staged_total_bytes - total) {
            module_log("Pilot modules exceed 2 MiB per-module or 8 MiB total staging limit");
            result = PILOT_STATUS_RANGE;
            break;
        }

        *package_hash = package_hash_update(*package_hash, io_buf,
                                            (size_t)count);

        size_t remaining = (size_t)count;
        const char *cursor = io_buf;
        uint64_t tw0 = pilot_boot_now_us();
        while (remaining) {
            ssize_t written = write(output, cursor, remaining);
            if (written <= 0) {
                int error = errno;
                log_system_error("stage write", destination, error);
                result = PILOT_STATUS_IO;
                break;
            }
            cursor += written;
            remaining -= (size_t)written;
        }
        write_us += pilot_boot_now_us() - tw0;
        if (result != PILOT_STATUS_OK) break;
        total += (size_t)count;
    }

    uint64_t t_fsync0 = pilot_boot_now_us();
    if (result == PILOT_STATUS_OK && fsync(output) != 0) {
        log_system_error("stage fsync", destination, errno);
        result = PILOT_STATUS_IO;
    }
    uint64_t fsync_us = pilot_boot_now_us() - t_fsync0;
    if (g_pilot.fsys.close_file(input) != 0 && result == PILOT_STATUS_OK)
    {
        module_log("Pilot source close failed");
        result = PILOT_STATUS_IO;
    }
    if (close(output) != 0 && result == PILOT_STATUS_OK) {
        log_system_error("stage close", destination, errno);
        result = PILOT_STATUS_IO;
    }
    if (result != PILOT_STATUS_OK) {
        (void)unlink(destination);
    } else {
        *staged_total_bytes += total;
    }
    uint64_t stage_us = pilot_boot_now_us() - t_stage_start;
    pilot_boot_trace("stage_mod name=%s bytes=%zu calls=%u total_ms=%llu.%03llu read_ms=%llu.%03llu write_ms=%llu.%03llu fsync_ms=%llu.%03llu",
                     name, total, read_calls,
                     (unsigned long long)(stage_us / 1000u),
                     (unsigned long long)(stage_us % 1000u),
                     (unsigned long long)(read_us / 1000u),
                     (unsigned long long)(read_us % 1000u),
                     (unsigned long long)(write_us / 1000u),
                     (unsigned long long)(write_us % 1000u),
                     (unsigned long long)(fsync_us / 1000u),
                     (unsigned long long)(fsync_us % 1000u));
    return result;
}

void pilot_load_modules(void)
{
    if (!__atomic_load_n(&g_pilot.optional_features_enabled, __ATOMIC_ACQUIRE))
        return;

    char manifest_path[64];
    int path_size = snprintf(manifest_path, sizeof(manifest_path),
                             "%c:/pilot/modules.json", g_pilot.drive_letter);
    if (path_size <= 0 || (size_t)path_size >= sizeof(manifest_path)) {
        __atomic_store_n(&g_pilot.optional_features_enabled, 0, __ATOMIC_RELEASE);
        return;
    }

    struct pilot_loader_workspace *ws = calloc(1, sizeof(*ws));
    if (!ws) {
        module_log("Pilot loader workspace allocation failed; optional features disabled");
        __atomic_store_n(&g_pilot.optional_features_enabled, 0, __ATOMIC_RELEASE);
        return;
    }

    if (!pilot_log_is_global_sync())
        pilot_log_set_buffered(1);

    if (pilot_internal_is_disabled())
        pilot_internal_clear_all();

    int loaded_from_internal_fallback = 0;
    size_t count = 0;
    uint64_t package_hash = PILOT_FNV64_OFFSET;
    size_t staged_total_bytes = 0;
    uint64_t t_mount_us = pilot_boot_now_us();
    uint64_t stage_all_ms = 0;

    size_t manifest_length = 0;
    int not_found = 0;
    uint64_t t_man0 = pilot_boot_now_us();
    PilotStatus read_status = pilot_fsys_read_all(&g_pilot.fsys,
                                                  manifest_path,
                                                  ws->manifest,
                                                  sizeof(ws->manifest) - 1,
                                                  &manifest_length,
                                                  &not_found);
    uint64_t man_us = pilot_boot_now_us() - t_man0;
    pilot_boot_trace("manifest_read status=%d bytes=%zu dt_ms=%llu.%03llu",
                     (int)read_status, manifest_length,
                     (unsigned long long)(man_us / 1000u),
                     (unsigned long long)(man_us % 1000u));
    if (read_status != PILOT_STATUS_OK) {
        if (not_found && !pilot_internal_is_disabled()) {
            struct pilot_internal_entry int_entries[PILOT_MODULE_ACTIVE_MAX];
            size_t int_count = pilot_internal_load_manifest(int_entries, PILOT_MODULE_ACTIVE_MAX);
            for (size_t i = 0; i < int_count && count < PILOT_MODULE_ACTIVE_MAX; ++i) {
                char int_path[160];
                if (!pilot_internal_is_excluded(int_entries[i].name) &&
                    pilot_internal_verify_entry(&int_entries[i], int_path)) {
                    memcpy(ws->names[count], int_entries[i].name, strlen(int_entries[i].name) + 1u);
                    memcpy(ws->staged_paths[count], int_path, strlen(int_path) + 1u);
                    snprintf(ws->vers[count], sizeof(ws->vers[count]), "%s", int_entries[i].ver);
                    ws->src_internal[count] = 1u;
                    ws->cap_internal[count] = 1u;
                    package_hash = package_hash_update(package_hash, &int_entries[i].hash,
                                                       sizeof(int_entries[i].hash));
                    ++count;
                }
            }
            if (count > 0) {
                loaded_from_internal_fallback = 1;
                char message[128];
                int length = snprintf(message, sizeof(message),
                                      "Pilot modules.json not found; using internal modules count=%zu",
                                      count);
                if (length > 0 && (size_t)length < sizeof(message))
                    module_log(message);
            }
        }
        if (!loaded_from_internal_fallback) {
            if (not_found) {
                module_log("Pilot modules.json not found; no modules loaded");
                if (pilot_fuse_append_state(PILOT_FUSE_STATE_COMPLETE,
                                            PILOT_FNV64_OFFSET) != PILOT_STATUS_OK)
                    module_log("Pilot module fuse completion record failed");
                goto cleanup;
            }
            __atomic_store_n(&g_pilot.optional_features_enabled, 0, __ATOMIC_RELEASE);
            goto cleanup;
        }
    }

    if (!loaded_from_internal_fallback) {
        ws->manifest[manifest_length] = '\0';

        if (!parse_modules_json(ws->manifest, manifest_length, ws, &count)) {
            module_log("Pilot modules.json rejected; optional features disabled");
            __atomic_store_n(&g_pilot.optional_features_enabled, 0, __ATOMIC_RELEASE);
            goto cleanup;
        }
        {
            char message[128];
            int length = snprintf(message, sizeof(message),
                                  "Pilot modules.json loaded count=%zu", count);
            if (length > 0 && (size_t)length < sizeof(message))
                module_log(message);
        }

        package_hash = package_hash_update(PILOT_FNV64_OFFSET,
                                           ws->manifest, manifest_length);
        if (count == 0) {
            if (pilot_fuse_append_state(PILOT_FUSE_STATE_COMPLETE,
                                        package_hash) != PILOT_STATUS_OK)
                module_log("Pilot module fuse completion record failed");
            goto cleanup;
        }

        if (!ensure_stage_directory()) {
            log_system_error("stage directory", PILOT_MODULE_STAGE_DIR, errno);
            __atomic_store_n(&g_pilot.optional_features_enabled, 0, __ATOMIC_RELEASE);
            goto cleanup;
        }
        struct pilot_internal_entry int_entries[PILOT_MODULE_ACTIVE_MAX];
        size_t int_count = pilot_internal_is_disabled()
            ? 0u
            : pilot_internal_load_manifest(int_entries, PILOT_MODULE_ACTIVE_MAX);

        uint64_t t_stage_all0 = pilot_boot_now_us();
        for (size_t i = 0; i < count; ++i) {
            if (!__atomic_load_n(&g_pilot.optional_features_enabled, __ATOMIC_ACQUIRE))
                goto cleanup;

            uint64_t t_st0 = pilot_boot_now_us();
            size_t prev_staged_bytes = staged_total_bytes;
            PilotStatus stage_status = stage_module(ws->names[i], ws->staged_paths[i],
                                                    &staged_total_bytes,
                                                    &package_hash,
                                                    ws->stage_buf,
                                                    sizeof(ws->stage_buf));
            size_t mod_size = staged_total_bytes - prev_staged_bytes;
            ws->stage_ms[i] = (uint32_t)((pilot_boot_now_us() - t_st0) / 1000u);
            if (stage_status != PILOT_STATUS_OK) {
                module_log_named(ws->names[i], "Pilot module staging failed status=%d; remaining modules skipped",
                                 (int)stage_status);
                __atomic_store_n(&g_pilot.optional_features_enabled, 0, __ATOMIC_RELEASE);
                goto cleanup;
            }

            char sd_ver[32] = "0.0.0";
            int can_int = 0;
            (void)pilot_internal_scan_meta(ws->staged_paths[i], sd_ver, &can_int);
            snprintf(ws->vers[i], sizeof(ws->vers[i]), "%s", sd_ver);
            ws->cap_internal[i] = can_int ? 1u : 0u;

            /* Prefer verified internal copy when not excluded and SD is same/older version. */
            if (can_int && int_count > 0 && !pilot_internal_is_excluded(ws->names[i])) {
                for (size_t k = 0; k < int_count; ++k) {
                    if (strcmp(int_entries[k].name, ws->names[i]) != 0) continue;
                    int cmp = pilot_internal_ver_cmp(sd_ver, int_entries[k].ver);
                    char int_path[160];
                    if (cmp <= 0 && pilot_internal_verify_entry(&int_entries[k], int_path)) {
                        if (cmp < 0 || mod_size == int_entries[k].size) {
                            memcpy(ws->staged_paths[i], int_path, strlen(int_path) + 1u);
                            snprintf(ws->vers[i], sizeof(ws->vers[i]), "%s", int_entries[k].ver);
                            ws->src_internal[i] = 1u;
                        }
                    }
                    break;
                }
            }
        }
        stage_all_ms = (pilot_boot_now_us() - t_stage_all0) / 1000u;
        {
            uint64_t dt = pilot_boot_now_us() - t_stage_all0;
            pilot_boot_trace("stage_all_done count=%zu total_bytes=%zu dt_ms=%llu.%03llu",
                             count, staged_total_bytes,
                             (unsigned long long)(dt / 1000u),
                             (unsigned long long)(dt % 1000u));
        }
    }

    enum pilot_fuse_state previous_state = PILOT_FUSE_STATE_INVALID;
    uint64_t previous_package = 0;
    uint64_t t_fuse0 = pilot_boot_now_us();
    PilotStatus fuse_status = pilot_fuse_read_state(&previous_state,
                                                    &previous_package);
    if (fuse_status != PILOT_STATUS_OK ||
        previous_state == PILOT_FUSE_STATE_INVALID) {
        (void)pilot_fuse_append_state(PILOT_FUSE_STATE_TRIPPED, package_hash);
        module_log("Pilot module fuse state unreadable; optional modules disabled");
        __atomic_store_n(&g_pilot.optional_features_enabled, 0, __ATOMIC_RELEASE);
        goto cleanup;
    }
    if (previous_package == package_hash &&
        (previous_state == PILOT_FUSE_STATE_ARMED ||
         previous_state == PILOT_FUSE_STATE_TRIPPED)) {
        if (previous_state == PILOT_FUSE_STATE_ARMED)
            (void)pilot_fuse_append_state(PILOT_FUSE_STATE_TRIPPED,
                                          package_hash);
        module_log("Pilot module fuse tripped; this module package is quarantined");
        __atomic_store_n(&g_pilot.optional_features_enabled, 0, __ATOMIC_RELEASE);
        goto cleanup;
    }

    /* Flush pre-load ordinary logs to SD before arming fuse and executing module code. */
    (void)pilot_log_flush();

    if (pilot_fuse_append_state(PILOT_FUSE_STATE_ARMED,
                                package_hash) != PILOT_STATUS_OK) {
        module_log("Pilot module fuse arm record failed; modules not loaded");
        __atomic_store_n(&g_pilot.optional_features_enabled, 0, __ATOMIC_RELEASE);
        goto cleanup;
    }
    {
        uint64_t dt = pilot_boot_now_us() - t_fuse0;
        pilot_boot_trace("fuse_read_and_arm_done dt_ms=%llu.%03llu",
                         (unsigned long long)(dt / 1000u),
                         (unsigned long long)(dt % 1000u));
    }

    int traversal_complete = 1;
    uint64_t t_load_all0 = pilot_boot_now_us();
    size_t loaded_count = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!__atomic_load_n(&g_pilot.optional_features_enabled, __ATOMIC_ACQUIRE)) {
            traversal_complete = 0;
            break;
        }

        if (g_pilot.module_count >= PILOT_MODULE_ACTIVE_MAX) {
            module_log_named(ws->names[i], "Pilot module limit reached; remaining modules skipped");
            __atomic_store_n(&g_pilot.optional_features_enabled, 0, __ATOMIC_RELEASE);
            traversal_complete = 0;
            break;
        }

        uint64_t t_m0 = pilot_boot_now_us();
        module_log_named(ws->names[i], "Pilot module loading index=%zu/%zu path=%s",
                         i + 1, count, ws->staged_paths[i]);

        uint64_t t_dl0 = pilot_boot_now_us();
        void *handle = dlopen(ws->staged_paths[i], RTLD_NOW | RTLD_GLOBAL);
        uint64_t dl_us = pilot_boot_now_us() - t_dl0;
        if (!handle) {
            const char *error = dlerror();
            module_log_named(ws->names[i], "Pilot module dlopen failed error=%s; skipped",
                             error ? error : "unknown");
            continue;
        }
        g_pilot.module_handles[g_pilot.module_count++] = handle;

#ifndef PILOT_MODEL_A6700
        char found_model[32];
        if (!module_model_matches(handle, found_model, sizeof(found_model))) {
            module_log_named(ws->names[i],
                             "Pilot module model mismatch expected=%s found=%s; module skipped",
                             PILOT_MODEL_ID,
                             found_model[0] ? found_model : "unknown");
            continue;
        }
#endif

        void *symbol = dlsym(handle, PILOT_MODULE_INIT_SYMBOL);
        PilotModuleInit init = 0;
        if (symbol && sizeof(init) == sizeof(symbol))
            memcpy(&init, &symbol, sizeof(init));
        if (!init) {
            module_log_named(ws->names[i], "Pilot module init symbol missing; skipped");
            continue;
        }

        char data_name[PILOT_MODULE_NAME_CAPACITY];
        const PilotApi *module_api = 0;
        PilotStatus api_status = module_data_name(ws->names[i], data_name)
            ? pilot_api_for_module(data_name, &module_api)
            : PILOT_STATUS_INVALID_ARGUMENT;
        if (api_status != PILOT_STATUS_OK || !module_api) {
            module_log_named(ws->names[i], "Pilot module API binding failed status=%d; skipped",
                             (int)api_status);
            continue;
        }

        /* Create <drive>:/pilot/modules/<stem>/ eagerly, so a module that
         * never calls get_module_dir/file/mlog still gets its data folder.
         * A failure is report-only: it must not skip the module, change the
         * fuse state, disable optional features, or restart the traversal. */
        uint64_t t_dir0 = pilot_boot_now_us();
        {
            char module_data_dir[128];
            PilotStatus dir_status = pilot_get_module_dir_impl(
                data_name, module_data_dir, sizeof(module_data_dir));
            if (dir_status != PILOT_STATUS_OK) {
                module_log_named(ws->names[i], "Pilot module data dir unavailable status=%d",
                                 (int)dir_status);
            }
        }
        uint64_t dir_us = pilot_boot_now_us() - t_dir0;

        uint64_t t_init0 = pilot_boot_now_us();
        PilotStatus init_status = init(module_api);
        uint64_t init_us = pilot_boot_now_us() - t_init0;
        if (init_status != PILOT_STATUS_OK) {
            module_log_named(ws->names[i], "Pilot module initialization failed status=%d; skipped",
                             (int)init_status);
            continue;
        }

        module_log_named(ws->names[i], "Pilot module initialized index=%zu/%zu status=0",
                         i + 1, count);
        uint64_t tot_us = pilot_boot_now_us() - t_m0;
        ws->dlopen_ms[i] = (uint32_t)(dl_us / 1000u);
        ws->init_ms[i] = (uint32_t)(init_us / 1000u);
        ws->total_ms[i] = (uint32_t)(tot_us / 1000u);
        loaded_count = i + 1u;

        /* Sync verified internal=1 modules to /usr/lib/pilot/ after successful init. */
        if (!loaded_from_internal_fallback && !ws->src_internal[i] &&
            !pilot_internal_is_disabled()) {
            char sync_msg[160];
            if (pilot_internal_sync_one(ws->names[i], ws->staged_paths[i], sync_msg) ||
                sync_msg[0]) {
                module_log(sync_msg);
            }
        }
        pilot_boot_trace("mod_load name=%s total_ms=%llu.%03llu dlopen_ms=%llu.%03llu dir_ms=%llu.%03llu init_ms=%llu.%03llu",
                         ws->names[i],
                         (unsigned long long)(tot_us / 1000u),
                         (unsigned long long)(tot_us % 1000u),
                         (unsigned long long)(dl_us / 1000u),
                         (unsigned long long)(dl_us % 1000u),
                         (unsigned long long)(dir_us / 1000u),
                         (unsigned long long)(dir_us % 1000u),
                         (unsigned long long)(init_us / 1000u),
                         (unsigned long long)(init_us % 1000u));
    }

    /* Always write compact per-module boot timing summary to tmpfs for UI/diagnostics. */
    {
        uint64_t t_done_us = pilot_boot_now_us();
        uint64_t load_all_ms = (t_done_us >= t_load_all0) ? ((t_done_us - t_load_all0) / 1000u) : 0u;
        char *tsv = ws->stage_buf;
        size_t cap = sizeof(ws->stage_buf);
        size_t pos = 0;
        int n = snprintf(tsv, cap,
                         "# summary mount_ms=%llu stage_ms=%llu load_ms=%llu total_ms=%llu\n",
                         (unsigned long long)(t_mount_us / 1000u),
                         (unsigned long long)stage_all_ms,
                         (unsigned long long)load_all_ms,
                         (unsigned long long)(t_done_us / 1000u));
        if (n > 0 && (size_t)n < cap) pos = (size_t)n;
        for (size_t i = 0; i < loaded_count && pos + 160u < cap; ++i) {
            n = snprintf(tsv + pos, cap - pos, "%s\t%u\t%u\t%u\t%u\t%s\t%u\t%s\n",
                         ws->names[i],
                         (unsigned)ws->stage_ms[i],
                         (unsigned)ws->dlopen_ms[i],
                         (unsigned)ws->init_ms[i],
                         (unsigned)ws->total_ms[i],
                         ws->src_internal[i] ? "int" : "sd",
                         (unsigned)ws->cap_internal[i],
                         ws->vers[i][0] ? ws->vers[i] : "0.0.0");
            if (n > 0 && pos + (size_t)n < cap) pos += (size_t)n;
        }
        (void)mkdir("/tmp_wbshd/pilot", 0700);
        int fd = open("/tmp_wbshd/pilot/boot-modules.tsv",
                      O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            const char *p = tsv;
            size_t rem = pos;
            while (rem) {
                ssize_t w = write(fd, p, rem);
                if (w <= 0) break;
                p += w;
                rem -= (size_t)w;
            }
            close(fd);
        }
    }

    if (traversal_complete) {
        uint64_t t_fc0 = pilot_boot_now_us();
        if (pilot_fuse_append_state(PILOT_FUSE_STATE_COMPLETE,
                                    package_hash) != PILOT_STATUS_OK)
            module_log("Pilot module fuse completion record failed");
        uint64_t fc_us = pilot_boot_now_us() - t_fc0;
        pilot_boot_trace("fuse_complete_done dt_ms=%llu.%03llu",
                         (unsigned long long)(fc_us / 1000u),
                         (unsigned long long)(fc_us % 1000u));
    }

cleanup:
    (void)pilot_log_flush();
    pilot_module_log_flush_all();
    free(ws);
}
