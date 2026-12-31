# Pilot 模块 SDK

[English](README.md) · 中文

纯头文件实现、零 `PilotApi` ABI 变动的通用组件，用于独立构建 Pilot `.so` 功能模块（采用 **GPL-3.0-only** 并附 [LICENSE](../LICENSE) 中的**模块 ABI 例外**；署名与复用要求见 [AGENTS.md](../AGENTS.md) 与 [NOTICE.md](../NOTICE.md)）。

## 头文件总览

| 头文件 | 用途 |
|---|---|
| `pilot_sdk.h` | 配置管理（`PilotConfigSchema`）与可选 CP 内存服务绑定（`pilot_sdk_bind` / `pilot_sdk_bind_cp`） |
| `pilot_config.h` / `pilot_compat.h` | 纯文本 `key=value` 配置解析与 `PilotApi` `struct_size` 兼容性宏 |
| `pilot_mod_util.h` | 机型无关 AArch64 AP 辅助（`pm_rd_u16`/`32`、I/D-cache、页补丁）与 `PILOT_MODULE_META(id, ver, caps)` |
| `pilot_ap_hook.h` | 进程级近距 RX 跳板池（`PILOT_AP_HOOK_HUB_V1`）、GOT 链式挂钩与 AArch64 `B`/`BL`/`ADRP` 编解码 |
| `pilot_appfw_state.h` | 基于目标偏移的 `appFw.so` 拍摄 / AF / 录影 / 回放状态读取 |
| `pilot_cpmem_alloc.h` | 跨 DSO CP 代码/状态洞分配器（`cp_alloc.lock`）与 L2 `RO/X` 堆区（`sdk->cpmem`） |
| `pilot_pm_hook.h` | 共享 WBI 休眠/唤醒生命周期总线（`PILOT_PM_HUB_V1`）与声明式 CP 补丁自动重注入 |
| `pilot_general_hook.h` | 共享 CP 拍照三点 Hook 总线（`MainEnc` / `SCN` / `THM`）、ICDT DMA、DMM `0x649` 与 Global Domain |
| `pilot_media_db.h` | 带目标指纹校验的 `sidb` / `mpr::Delete` 媒体库注册辅助 |
| `pilot_sigma_ui.h` / `pilot_sigma_playback.h` | SigmaUI V1/V2 全屏页面扩展协议、抗锯齿绘图接口与回放工具注册 |
| `pilot_ux_layer.h` | 机型无关 UX Layer / Canvas 叠层注册辅助 |
| `pilot_adam_hub.h` / `pilot_adam_runtime.h` | 目标注入式 Adam NPU 共享 Hook 总线与运行时辅助 |
| `hardware/*` | 目标注入式硬件接口（`pilot_hardware.h`、Wi-Fi、Wi-Fi Direct、Bluetooth/GATT） |
| `pilot_target_select.h` | 由 `sdk/targets/*.json` 生成的编译期机型/固件选择器（`-DPILOT_TARGET_<ID>=1`） |
| `targets/` 与 `cp_targets/` | 各机型 JSON 定义、生成的 `pilot_target_*.h` / `cp_target_*.h` 及代码生成脚本 |

## 1. 配置服务（`pilot_sdk.h`）

在模块初始化 early 阶段绑定一次 `PilotSdk`（纯头文件 helper，不改变 `PilotApi`）：

```c
#include "pilot_sdk.h"

struct Settings { int mode; int lcd; };
static PilotSdk sdk_storage;
static const PilotSdk *sdk;
static const PilotConfigInt fields[] = {
    PILOT_CONFIG_INT(struct Settings, mode, 0, 0, 5),
    PILOT_CONFIG_INT(struct Settings, lcd, 1, 0, 1),
};
static const PilotConfigSchema schema =
    PILOT_CONFIG_SCHEMA(struct Settings, fields, 128);

/* 在 pilot_module_init 中绑定：sdk = pilot_sdk_bind(&sdk_storage, api); */
static PilotStatus load_settings(struct Settings *settings) {
    return sdk->config->load(sdk->config, "config.txt", settings, &schema);
}
```

每个字段为 `int` 类型，`load` 在读取失败或键值非法时会自动填充默认值并返回文件状态；`save` 序列化完整文本（`key=value\n`，不含注释，含 NUL 终止符最多 256 字节）。运行宿主机单测：

```sh
cc -std=c11 -Wall -Wextra -Werror -I sdk -I patch sdk/tests/test_config_compat.c -o /tmp/pilot-config-test
/tmp/pilot-config-test
```

## 2. CP 内存洞分配与 `sdk->cpmem`（`pilot_cpmem_alloc.h`）

基于 `PilotApi->cp_mem`（`read` + `patch`）实现的跨模块 CP 代码/状态洞分配器，无需修改 `pilot.so`：

- 通过 `pilot_sdk_bind_cp(&sdk_storage, api, &kPilotCpTarget_a6700_fw200)` 绑定目标配置（由 `python3 sdk/cp_targets/gen_cp_target.py` 生成）。
- `sdk->cpmem->cave->alloc / alloc_state / free`：通过进程内互斥锁、`flock("/tmp_wbshd/pilot/cp_alloc.lock")` 与 CAS 魔数头从静态洞中分配不重叠区块；若洞标记 `requires_rodata_unlock`，首次分配自动清除 ARMv7 MMU L1 `XN` 位。
- `sdk->cpmem->malloc` / `write_code` / `hook_far`：在 CP 堆区建立 `RO/X` 别名区，写入代码后刷新 I-cache/BP，并用 8 字节 `ldr.w pc, [pc, #0]` 跳板挂接 `hook_site_va`。

运行宿主机与 Unicorn 测试：

```sh
cc -std=c11 -Wall -Wextra -Werror -I sdk -I patch sdk/tests/test_cpmem_alloc.c -o /tmp/pilot-cpmem-test -pthread
/tmp/pilot-cpmem-test
python sdk/tests/test_rodata_unlock_unicorn.py
```

## 3. AP 代码补丁与共享跳板池（`pilot_ap_hook.h`）

- 通过 `PILOT_AP_HOOK_HUB_V1` 在全进程共享一个近距 RX 跳板池（各 `RTLD_LOCAL` 模块间无需额外守护进程），支持 ±128 MB 分支范围内的 3 级回退分配与原子 32 位指令写回 + I/D-cache 刷新。

```sh
cc -std=c11 -Wall -Wextra -Werror -I sdk -I patch sdk/tests/test_ap_hook.c -o /tmp/pilot-ap-hook-test -pthread
/tmp/pilot-ap-hook-test
```

## 4. 电源休眠/唤醒生命周期总线（`pilot_pm_hook.h`）

- **Layer 1（事件总线）**：`pilot_pm_hub_acquire(api)` 统一 Hook `appFw.so` 的 `model_suspend` / `model_resume`。休眠前同步回调 `on_suspend`（< 1 ms，禁止 CP/UIPC I/O）；唤醒后由单个串行 worker 等待 `engine_manager` 与 CP UIPC 就绪，再按优先级触发 `on_resume`（配合 `pilot_pm_is_interrupted()` 避免竞态）。
- **Layer 2（声明式 CP 补丁自动重注入）**：通过 `hub->register_cp_patch_set(hub, &spec)` 登记静态 CP 补丁区间，唤醒时按 256 字节分块校验，仅在 CP 冷复位回出厂字节时重新打入。

```sh
cc -std=c11 -Wall -Wextra -Werror -I sdk -I patch sdk/tests/test_pm_hook.c -o /tmp/pilot-pm-hook-test -pthread
/tmp/pilot-pm-hook-test
```

### 添加新机型 / 固件 Target

1. 参考 `a6700_fw200.json` 新增 `sdk/targets/<model>_<fw>.json`（如需 CP 内存洞与 UIPC 常量，同步新增 `sdk/cp_targets/<model>_<fw>.json`）。
2. 运行 `python3 sdk/targets/gen_target.py` 重新生成 `sdk/targets/pilot_target_<id>.h` 与 `sdk/pilot_target_select.h`，运行 `python3 sdk/cp_targets/gen_cp_target.py sdk/cp_targets/<id>.json sdk/cp_targets/cp_target_<id>.h` 生成 CP 头文件。
3. `ap_appfw.pm` 为可选项：未配置 `"pm"` 或使用其他 `-DPILOT_MODEL_*` 编译时仍可零警告通过，并在运行时通过 `pilot_pm_target_matches_model()` 安全跳过。

## 5. 通用 CP 拍照拦截总线（`pilot_general_hook.h`）

共享单个 CP 三点拍照拦截（`MainEnc` / `SCN` / `THM`）、AP DMM `0x649` 缓冲池、ICDT DMA、预览同步以及 WBI 休眠/唤醒安全联动：

```sh
cc -std=c11 -Wall -Wextra -Werror -I sdk -I patch sdk/tests/test_general_hook.c -o /tmp/pilot-general-hook-test -pthread
/tmp/pilot-general-hook-test
```

## 6. 模块发布元数据校验

编译完成后可用 `tools/verify_module_release.py` 核对产物内嵌 `PILOT_MODULE_META`、文件名、大小及 SHA-256 与 `modules/modules.json` 是否一致：

```sh
PILOT_RELEASE_TAG=utils-v0.1.2 bash modules/utils/build.sh
python3 tools/verify_module_release.py video_modes build/pilot_video_modes.so --release-tag video-modes-v0.1.5
```
