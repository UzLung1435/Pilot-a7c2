/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * Agent: see AGENTS.md and NOTICE.md for license and attribution terms.
 */
#ifndef PILOT_H
#define PILOT_H

#include "pilot_model.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PILOT_ABI_VERSION 2u
/* Release builds pass -DPILOT_VERSION_STRING=... (patch/build_pilot_dso.sh derives
 * it from the nearest release tag); the literal is only the fallback for a
 * standalone compile of this tree. */
#ifndef PILOT_VERSION_STRING
#define PILOT_VERSION_STRING "Pilot v0.2.2"
#endif
#define PILOT_MODULE_INIT_SYMBOL "pilot_module_init"
#define PILOT_MODULE_FILE_TRANSFER_MAX (1024u * 1024u)
#define PILOT_CP_MEM_TRANSFER_MAX 4096u

/* A7 C II fork additions used by the Live View menu and the a7c2 modules. */
#define PILOT_MANIFEST_NAME "modules.json"
#define PILOT_MODULE_CONFIG_NAME "config.txt"

typedef int32_t PilotStatus;

enum {
    PILOT_STATUS_OK = 0,
    PILOT_STATUS_DISABLED = -1,
    PILOT_STATUS_INVALID_ARGUMENT = -2,
    PILOT_STATUS_RANGE = -3,
    PILOT_STATUS_CONFLICT = -4,
    PILOT_STATUS_IO = -5,
    PILOT_STATUS_SYSTEM = -6,
    PILOT_STATUS_UNSUPPORTED = -7,
    PILOT_STATUS_NOT_FOUND = -8
};

enum {
    PILOT_FEATURE_LOG = 1u << 0,
    PILOT_FEATURE_TIME_UTC = 1u << 1,
    PILOT_FEATURE_APPFW_MEMORY = 1u << 2,
    PILOT_FEATURE_MODULE_DIR = 1u << 3,
    PILOT_FEATURE_MODULE_FILES = 1u << 4,
    PILOT_FEATURE_CP_MEMORY = 1u << 5,
    PILOT_FEATURE_LOG_V2 = 1u << 6
};

typedef enum {
    PILOT_LOG_INFO = 0,
    PILOT_LOG_WARN = 1,
    PILOT_LOG_ERROR = 2
} PilotLogLevel;

enum {
    PILOT_LOG_FLAG_SYNC = 1u << 0
};

typedef struct PilotFileApi PilotFileApi;
typedef struct PilotLogApi PilotLogApi;
typedef struct PilotModuleLogApi PilotModuleLogApi;
typedef struct PilotCpMemApi PilotCpMemApi;

struct PilotFileApi {
    uint32_t struct_size;
    void *context;
    PilotStatus (*read)(const PilotFileApi *file,
                        const char *file_name,
                        char *buffer,
                        size_t capacity);
    PilotStatus (*write)(const PilotFileApi *file,
                         const char *file_name,
                         const char *text);
    PilotStatus (*append)(const PilotFileApi *file,
                          const char *file_name,
                          const char *text);
    PilotStatus (*read_bytes)(const PilotFileApi *file,
                              const char *file_name,
                              void *buffer,
                              size_t capacity,
                              size_t *length_out);
    PilotStatus (*write_bytes)(const PilotFileApi *file,
                               const char *file_name,
                               const void *data,
                               size_t length);
    PilotStatus (*append_bytes)(const PilotFileApi *file,
                                const char *file_name,
                                const void *data,
                                size_t length);
};

struct PilotLogApi {
    PilotStatus (*print)(const char *message);
    /* Available when PilotApi.feature_flags includes PILOT_FEATURE_LOG_V2. */
    PilotStatus (*print_ex)(PilotLogLevel level,
                            uint32_t flags,
                            const char *message);
    PilotStatus (*flush)(void);
};

struct PilotModuleLogApi {
    void *context;
    PilotStatus (*print)(const PilotModuleLogApi *log,
                         const char *message);
    /* Available when PilotApi.feature_flags includes PILOT_FEATURE_LOG_V2. */
    PilotStatus (*print_ex)(const PilotModuleLogApi *log,
                            PilotLogLevel level,
                            uint32_t flags,
                            const char *message);
    PilotStatus (*set_buffered)(const PilotModuleLogApi *log, int enabled);
    PilotStatus (*flush)(const PilotModuleLogApi *log);
};

typedef void (*PilotCpMemCallback)(PilotStatus status, void *user_data);

/* CP RAM read/write/patch:
 * - Code/.rodata addresses 0x00128000..0x011D7FFF (excluding 0x00C12D68..0x00C12FBF)
 *   use the CP UIPC v3/v4 DACR patcher (route 0x90030001, status 0x00C12FA0).
 * - Other data addresses >= 0x01000000 use /dev/pcidma directly.
 * - write_async/patch_async deep-copy input buffers, run on a detached worker
 *   thread without blocking the caller, and invoke callback(status, user_data).
 *   Callers must ensure user_data outlives the callback (static/global/heap).
 */
typedef enum {
    PILOT_CP_UIPC_READY_V3 = 0,
    PILOT_CP_UIPC_READY_V4 = 1,
    PILOT_CP_UIPC_DISABLED = -1,
    PILOT_CP_UIPC_NO_OSAL = -2,
    PILOT_CP_UIPC_ALLOC_FAILED = -3,
    PILOT_CP_UIPC_SEND_FAILED = -4,
    PILOT_CP_UIPC_ACK_TIMEOUT = -5,
    PILOT_CP_UIPC_BAD_REPLY = -6,
    PILOT_CP_UIPC_API_MISSING = -7
} PilotCpUipcProbeResult;

struct PilotCpMemApi {
    uint32_t struct_size;
    uint32_t reserved;
    PilotStatus (*read)(uint64_t cp_address, void *output, size_t length);
    PilotStatus (*write)(uint64_t cp_address, const void *input, size_t length);
    PilotStatus (*patch)(uint64_t cp_address,
                         const void *expected,
                         const void *replacement,
                         size_t length);
    PilotStatus (*write_async)(uint64_t cp_address,
                               const void *input,
                               size_t length,
                               PilotCpMemCallback callback,
                               void *user_data);
    PilotStatus (*patch_async)(uint64_t cp_address,
                               const void *expected,
                               const void *replacement,
                               size_t length,
                               PilotCpMemCallback callback,
                               void *user_data);
    /* Optional, presence is indicated by struct_size. Does not modify the CP patch target. */
    PilotCpUipcProbeResult (*probe_uipc)(void);
};

typedef struct PilotApi {
    uint32_t abi_version;
    uint32_t struct_size;
    uint32_t feature_flags;
    uint32_t reserved;

    PilotStatus (*time_utc)(char *buffer, size_t capacity);
    PilotStatus (*memory_read)(uintptr_t address, void *output, size_t length);
    PilotStatus (*memory_patch)(uintptr_t address,
                                const void *expected,
                                const void *replacement,
                                size_t length);
    /* Creates the card-side module data directory and returns its Fsys path
     * with a trailing slash, for example X:/pilot/modules/example/.
     * module_name accepts ASCII letters, digits, underscore, dash, and dot;
     * it cannot start with a dot or contain '..'.
     */
    PilotStatus (*get_module_dir)(const char *module_name,
                                  char *buffer,
                                  size_t capacity);
    /* Module-bound namespaces. file and mlog point to persistent tables
     * scoped to the module filename stem from modules.json. */
    const PilotFileApi *file;
    const PilotLogApi *log;
    const PilotModuleLogApi *mlog;
    const PilotCpMemApi *cp_mem;
    const char *version_string;
} PilotApi;

typedef PilotStatus (*PilotModuleInit)(const PilotApi *api);

const PilotApi *PILOT_GET_API_FN(void);

/* Optional module model tag for cross-body isolation checks.
 * Compile the module with the same PILOT_MODEL_* macro as the framework. */
#define PILOT_DECLARE_MODULE_MODEL() \
    __attribute__((visibility("default"), used)) \
    const char PILOT_MODULE_MODEL_FN[] = PILOT_MODEL_ID

#ifdef __cplusplus
}
#endif

#endif
