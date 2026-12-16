# Pilot API 参考

适用版本：`PILOT_ABI_VERSION = 2`，`Pilot v0.2.0`。

本文描述**模块开发者**能看到的 Pilot API：模块如何被加载、拿到什么能力、每个函数怎么用、限制是什么。框架内部实现在 `patch/`，模块只需 `#include "pilot.h"`（以及可选 `sdk/pilot_mod_util.h`）。

> 计划中的通用 hook API 尚未实现，见 `docs/HOOK-API-DESIGN.md`。当前模块仍自行用 `memory_patch` 实现 GOT/函数指针 hook。

## 1. 模块生命周期

1. SD 卡 `/pilot/modules.json` 是 JSON 内容（与 Himpq-Pilot 上游一致；实机确认 Fsys 可读 `.json`）。
2. 框架把每个 `.so` 暂存到 `/tmp_wbshd/pilot/modules/`，校验文件名与包哈希。
3. 在调用模块的 init 之前，框架对模块做 `dlsym(PILOT_MODULE_MODEL_SYMBOL)` 机型校验；机型不符直接跳过。
4. `dlopen(RTLD_NOW | RTLD_GLOBAL)` 后，框架调用模块导出的：

   ```c
   PilotStatus pilot_module_init(const PilotApi *api);
   ```

5. 模块返回 `PILOT_STATUS_OK` 表示加载成功；非 OK 会中止后续模块加载。
6. `dlopen` 的 handle 常驻，模块不会在运行中被卸载。模块若起后台线程，需自行管理生命周期。
7. PILOT_FUSE 会记录 ARMED/COMPLETE/TRIPPED；同一包哈希在 TRIPPED 后会被隔离，避免坏包反复触发崩溃。

### 模块必须满足

- 导出 `pilot_module_init`，且有默认可见性：

  ```c
  __attribute__((visibility("default")))
  PilotStatus pilot_module_init(const PilotApi *api);
  ```

- 用 `PILOT_DECLARE_MODULE_MODEL()` 声明机型 tag（展开为 `pilot_module_model_<id>` 符号）。编译模块的 `PILOT_MODEL_*` 必须与框架一致。
- 先检查 ABI：

  ```c
  if (!api || api->abi_version != PILOT_ABI_VERSION ||
      api->struct_size < sizeof(PilotApi))
      return PILOT_STATUS_UNSUPPORTED;
  ```

- 使用某组能力前检查对应 `feature_flags` 和函数指针非空。

### 模块名与目录

- 模块名来自 `modules.json` 里的文件名，允许 ASCII 字母、数字、`_`、`-`、`.`；不能以 `.` 开头，不能含 `..`。
- 最多 16 个模块（`PILOT_MODULE_MAX_COUNT`）。
- 每个模块的配置目录是 `/pilot/modules/<文件名不含扩展名>/`，例如模块 `pilot_a7c2_open_gate.so` 对应 `/pilot/modules/pilot_a7c2_open_gate/`。
- 配置文件名固定为 `config.txt`（内容仍是 JSON）。

## 2. `PilotApi` 总览

```c
typedef struct PilotApi {
    uint32_t abi_version;
    uint32_t struct_size;
    uint32_t feature_flags;
    uint32_t reserved;

    PilotStatus (*time_utc)(char *buffer, size_t capacity);
    PilotStatus (*memory_read)(uintptr_t address, void *output, size_t length);
    PilotStatus (*memory_patch)(uintptr_t address, const void *expected,
                                const void *replacement, size_t length);
    PilotStatus (*get_module_dir)(const char *module_name, char *buffer,
                                  size_t capacity);
    const PilotFileApi *file;
    const PilotLogApi *log;
    const PilotModuleLogApi *mlog;
    const PilotCpMemApi *cp_mem;
    const char *version_string;
} PilotApi;
```

### Feature flags

| Flag | 值 | 含义 |
|---|---:|---|
| `PILOT_FEATURE_LOG` | `1<<0` | 全局日志可用 |
| `PILOT_FEATURE_TIME_UTC` | `1<<1` | `time_utc()` 可用 |
| `PILOT_FEATURE_APPFW_MEMORY` | `1<<2` | `memory_read` / `memory_patch` 可用 |
| `PILOT_FEATURE_MODULE_DIR` | `1<<3` | `get_module_dir()` 可用 |
| `PILOT_FEATURE_MODULE_FILES` | `1<<4` | `api->file` 可用（仅模块级 API） |
| `PILOT_FEATURE_CP_MEMORY` | `1<<5` | `api->cp_mem` 可用 |

`PILOT_GET_API_FN()` 返回的是框架级 API，不含 `MODULE_FILES`；模块收到的是 `pilot_api_for_module()` 构造的每模块副本，含 `MODULE_FILES`，并绑定私有的 `file` / `mlog` 上下文。模块通常不应自己调用 `PILOT_GET_API_FN()`。

### 状态码

| 值 | 名称 | 含义 |
|---:|---|---|
| 0 | `PILOT_STATUS_OK` | 成功 |
| -1 | `PILOT_STATUS_DISABLED` | 可选能力未启用 |
| -2 | `PILOT_STATUS_INVALID_ARGUMENT` | 参数非法 |
| -3 | `PILOT_STATUS_RANGE` | 地址/长度越界 |
| -4 | `PILOT_STATUS_CONFLICT` | expected 不匹配，或资源冲突 |
| -5 | `PILOT_STATUS_IO` | 底层 I/O 失败 |
| -6 | `PILOT_STATUS_SYSTEM` | 系统调用失败（如 `mprotect`） |
| -7 | `PILOT_STATUS_UNSUPPORTED` | 能力不支持 |
| -8 | `PILOT_STATUS_NOT_FOUND` | 文件/对象不存在 |

## 3. 时间与版本

### `time_utc`

```c
PilotStatus time_utc(char *buffer, size_t capacity);
```

把 UTC 时间写成字符串（如 `2026-11-30T09:00:00Z`）。相机没有 RTC 时可能得到 `1970-01-01T00:00:07Z`，这是正常现象，不要把它当作绝对时间使用。

### `version_string`

```c
const char *version_string;   /* "Pilot v0.2.0" */
```

仅用于日志/诊断，不要解析其内容。

## 4. appFw 内存

### `memory_read`

```c
PilotStatus memory_read(uintptr_t address, void *output, size_t length);
```

- 地址必须落在 `appFw.so` 的某个可读 `PT_LOAD` 段内，按 `p_memsz` 计算（因此 `.bss` 也可读）。
- `length <= 4096`，不能为 0。
- 框架不提供任意进程内存读；别用它读其他 DSO 或匿名映射。

### `memory_patch`

```c
PilotStatus memory_patch(uintptr_t address, const void *expected,
                         const void *replacement, size_t length);
```

语义是**受保护的等长覆写**：

1. `length <= 64`，不能为 0；`expected` / `replacement` 都不能为空。
2. 地址必须在 appFw 可读 `PT_LOAD` 段内。
3. 比较当前内存与 `expected`，不一致返回 `PILOT_STATUS_CONFLICT`，一个字节都不写。
4. `mprotect` 加 `PROT_WRITE`，`memcpy`，`__builtin___clear_cache()`，恢复原保护。
5. 全程持锁，与 `memory_read` 不冲突。

常见用途：GOT hook、vtable/函数指针改写、表和标志位补丁。A7 C II 的 `.data.rel.ro` / `.data` 段虚拟地址 = 文件偏移 + `0x10000`。

> 同值 patch（`expected == replacement` 且当前值相同）仍会返回 OK，但框架不会触发任何外部副作用。不要指望“写一个相同值”来通知 CP 或其他模块。

## 5. 模块目录与文件

### `get_module_dir`

```c
PilotStatus get_module_dir(const char *module_name, char *buffer, size_t capacity);
```

创建并返回模块数据目录的 Fsys 路径，带结尾 `/`，例如 `A:/pilot/modules/example/`。`module_name` 遵循前述命名规则。

### `PilotFileApi`

```c
struct PilotFileApi {
    uint32_t struct_size;
    void *context;
    PilotStatus (*read)(const PilotFileApi *, const char *name,
                        char *buffer, size_t capacity);
    PilotStatus (*write)(const PilotFileApi *, const char *name,
                         const char *text);
    PilotStatus (*append)(const PilotFileApi *, const char *name,
                          const char *text);
    PilotStatus (*read_bytes)(const PilotFileApi *, const char *name,
                              void *buffer, size_t capacity, size_t *length_out);
    PilotStatus (*write_bytes)(const PilotFileApi *, const char *name,
                               const void *data, size_t length);
    PilotStatus (*append_bytes)(const PilotFileApi *, const char *name,
                                const void *data, size_t length);
};
```

- 路径参数是**模块私有目录内的短文件名**，不能带目录或 `..`。
- `read()` 文本读取，自动补结尾 `'\0'`；文件不存在返回 `PILOT_STATUS_NOT_FOUND`。
- `read_bytes()` 需要 `length_out`，`capacity <= 1 MiB`（`PILOT_MODULE_FILE_TRANSFER_MAX`）。
- `write*` / `append*` 同样受 1 MiB 限制。
- 常用文件：`config.txt`（模块配置）、`state.txt`（模块自写状态）。

## 6. 日志

### `PilotLogApi`

```c
struct PilotLogApi {
    PilotStatus (*print)(const char *message);
};
```

写全局日志 `/pilot/log.txt`。

### `PilotModuleLogApi`

```c
struct PilotModuleLogApi {
    void *context;
    PilotStatus (*print)(const PilotModuleLogApi *log, const char *message);
};
```

写模块私有日志 `/pilot/modules/<stem>/module.log`，带时间戳。单行上限 768 字节，超长返回 `PILOT_STATUS_RANGE`。

> 推荐用 `sdk/pilot_mod_util.h` 的 `pm_emit_log(api, text)`，它会同时写全局日志和模块日志。

## 7. CP 内存（协处理器）

```c
typedef void (*PilotCpMemCallback)(PilotStatus status, void *user_data);

struct PilotCpMemApi {
    uint32_t struct_size;
    uint32_t reserved;
    PilotStatus (*read)(uint64_t cp_address, void *output, size_t length);
    PilotStatus (*write)(uint64_t cp_address, const void *input, size_t length);
    PilotStatus (*patch)(uint64_t cp_address, const void *expected,
                         const void *replacement, size_t length);
    PilotStatus (*write_async)(uint64_t cp_address, const void *input,
                               size_t length, PilotCpMemCallback callback,
                               void *user_data);
    PilotStatus (*patch_async)(uint64_t cp_address, const void *expected,
                               const void *replacement, size_t length,
                               PilotCpMemCallback callback, void *user_data);
};
```

### 地址窗口

| 机型 | 区域 | 范围 / 机制 |
|---|---|---|
| A7 C II | code / EXEC | `0x00128000..0x010C6B84`，排除 handler `0x00C63EA4..0x00C64240`，走 UIPC v4 |
| A7 C II | UIPC 状态页 | `0x00C64220`，LE32 magic `0x50544348`（字节 `48 43 54 50`） |
| A7 C II | DATA | `>= 0x01000000`（实测段到 `0x01B85F5C`），走 `/dev/pcidma` |
| 其他机型 | code / EXEC | `0x00128000..0x011D8000`，排除 `0x00C12D68..0x00C12FC0` |
| 其他机型 | UIPC 状态页 | `0x00C12FA0` |

`patch()` / `write()` 单次最多 `PILOT_CP_MEM_TRANSFER_MAX = 4096` 字节；UIPC v4 单帧内联上限 2048 字节，更大的写入由框架拆帧。

### `patch()` 语义

- 先读当前值并与 `expected` 比较，不一致返回 `PILOT_STATUS_CONFLICT`，不写。
- 只发送真正有差异的字节；**同值时直接返回 OK，不发 UIPC 包**。
- 写后整段读回校验。
- code 窗口的写会先探测 UIPC v3/v4 并盖上状态页 magic。状态页为 `PTCH` 才说明写通道可用；仅有 CP 补丁镜像不等于通道可用。
- 触发一次真实握手需要一次**差异写**到 code 窗口内的 scratch 地址；写同值无效。

### 异步接口

`write_async()` / `patch_async()` 会深拷贝输入，在 detached 线程执行，完成后调用 `callback(status, user_data)`。调用方必须保证 `user_data` 活到回调之后（静态/全局/堆）。不要在回调里假设调用线程。

## 8. SDK 辅助函数

`sdk/pilot_mod_util.h` 提供模块内 `static inline` 工具，不需要额外链接：

| 函数 | 用途 |
|---|---|
| `pm_emit_log()` | 同时写全局和模块日志 |
| `pm_sleep_us()` / `pm_sleep_ms()` | 延时 |
| `pm_rd_u16/u32()`、`pm_wr_u16/u32()` | 小端读写 |
| `pm_dcache_clean_inval()` | AArch64 数据缓存维护 |
| `pm_phys_write_verify()` | `/dev/mem` 物理写 + `pread` 回读 |
| `pm_find_so_base()` | 在 `/proc/self/maps` 中找 DSO 基址 |
| `pm_ap_patch_ro_multi()` | 多处 RO 段同值等长 patch |
| `pm_cp_wait_nonzero_u16()` | 轮询 CP 探针 |
| `pm_cp_patch_idempotent()` | 基于 `cp_mem->patch` 的幂等补丁 |

## 9. 构建约束

模块 DSO 必须从相机 sysroot 构建：

- AArch64 目标，`-fPIC -fvisibility=hidden`，显式导出入口和机型符号。
- 不使用 `__isoc23_*`，动态符号版本不超过 `GLIBC_2.25`。
- 不产生 `TEXTREL`，用 `--no-undefined` 链接。
- 参考 `modules/*/build.sh`；例如：

  ```sh
  PILOT_SYSROOT=../work/pilot-a7c2/sysroot bash build.sh
  ```

## 10. 最小模块骨架

```c
#define _GNU_SOURCE
#include "pilot.h"

PILOT_DECLARE_MODULE_MODEL();

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api)
{
    if (!api || api->abi_version != PILOT_ABI_VERSION ||
        api->struct_size < sizeof(PilotApi))
        return PILOT_STATUS_UNSUPPORTED;

    if (!(api->feature_flags & PILOT_FEATURE_LOG) || !api->log ||
        !api->log->print)
        return PILOT_STATUS_UNSUPPORTED;

    (void)api->log->print("my module: loaded");
    return PILOT_STATUS_OK;
}
```

需要后台工作时，用 pthread 起 worker 并 `pthread_detach`；模块 DSO 常驻，不需要在 init 返回前完成所有工作。

## 11. 兼容性规则

- `PilotApi` 只能**追加字段**，不能重排或删除；模块用 `struct_size` 做前向兼容。
- 新增能力用 `feature_flags` 声明，模块必须检查后再用。
- 状态码不要复用或改值。
- 修改 CP 窗口/状态页布局时，必须同步 `patch/pilot_cp_mem.c` 中的机型宏和所有依赖它的模块表。
- `pilot.h` 中 CP 地址注释目前仍保留旧机型文案，实际边界以 `patch/pilot_cp_mem.c` 为准。

## 12. 相关文档

- `docs/DEVELOPMENT.md`：构建、刷写、调试流程。
- `docs/USAGE.md`：SD 卡目录与 `modules.json` 格式。
- `docs/HOOK-API-DESIGN.md`：计划中的通用 hook API（未实现）。
- `docs/a7c2/A7C2-CP-PATCH-STATUS.md`：A7 C II UIPC v4 补丁状态与真机验证记录。
- `modules/a7c2_open_gate/README.md`：一个完整使用本 API 的模块实例（含 CP UIPC v4 与 appFw 注入）。
