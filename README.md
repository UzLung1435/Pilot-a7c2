# Pilot

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/Platform-AArch64%20%2F%20BIONZ%20XR-blue)](docs/USAGE.md)

Pilot 是索尼相机的模块化扩展框架，支持运行时访问 AP / CP 内存、写入代码区，并从 SD 卡加载功能模块。

<table>
  <tr>
    <td width="50%"><img width="100%" alt="Pilot 界面" src="https://github.com/user-attachments/assets/01ff953c-8194-448d-98f2-8f38e3fe164e" /></td>
    <td width="50%"><img width="100%" alt="模块列表" src="docs/assets/screenshots/pilot_module_list.png" /></td>
  </tr>
  <tr>
    <td width="50%"><img width="100%" alt="Video Mode 菜单" src="docs/assets/screenshots/videoMode_menu.png" /></td>
    <td width="50%"><img width="100%" alt="实时画面绘图示例" src="docs/assets/screenshots/canvas_ui_sample_v2.png" /></td>
  </tr>
</table>

## Features

- **运行时读写**：读取和修改 AP / CP 内存及代码区；CP 写入走 UIPC v4 批量通道（形态 0 补丁 + `0xC64220` 状态页），已在 A7 C II 实机验证。
- **模块加载**：通过 SD 卡清单选择和组合模块，框架负责加载与初始化。
- **文件与日志**：支持 SD 卡文件读写，以及框架和模块的独立日志。

## Develop

模块只需实现 `pilot_module_init`，即可通过 `PilotApi` 使用文件、日志、时间和内存等能力。`sdk/pilot_mod_util.h` 提供常用辅助函数；通用工具支持补丁描述、模块构建、部署和日志导出。

- [安装与使用](docs/USAGE.md)
- [模块开发与构建](docs/DEVELOPMENT.md)
- [通用补丁工具](tools/README.md)
- [下载模块和框架](https://github.com/Himpq/Pilot/releases)

## 使用方式

[安装、升级与使用指南](docs/USAGE.md)：准备文件、更新框架、安装模块、导出日志及停用恢复。

## 支持机型

| 机型 | 固件 | 补丁映射 | 常驻 DSO / 模块标记 | 状态 |
|---|---|---|---|---|
| Sony ILCE-6700 | 2.00 | `patch.a6700.json` | `pilot.so` / `pilot_module_model_a6700` | 实机验证 |
| Sony ILCE-7CM2（A7C II） | 2.01 | `patch.a7c2.json` | `pilot_a7c2.so` / `pilot_module_model_a7c2` | 实机验证；CP 写通道（形态 0 + `0xC64220` 状态页）2026-11-30 通过 |

A7 C II 的 CP 补丁现状、真机验收与未闭合项见
[CP 补丁状态](docs/A7C2-CP-PATCH-STATUS.md)；静态复核与真机读数的对照见
[CP 补丁复核](docs/A7C2-CP-PATCH-REVIEW.md)。整体适配进度快照见
[A7 C II 进度](docs/A7C2_PROGRESS.md)（历史文档，结论以 CP 补丁状态为准）。
`patch.a7c2.image.json` 是配套的 `pilot.patch.v1` 离线镜像描述。

## 机型隔离

**每个机身有自己的引导产物，不混用。** [`models.json`](models.json) 是机型身份的唯一来源：常驻 DSO 路径与 soname、三个引导导出符号（`pilot_<机型>_v1_marker` / `_v1_on_mount` / `_get_api`）、启动追踪文件、模块标记和刷写器结果头。`patch/pilot_model.h` 是 C 侧的镜像，`tools/pilot_tool/models.py --check` 校验两者一致。

构建时通过 `PILOT_MODEL=a6700|a7c2` 选择机型（默认 `a6700`）；模块必须调用 `PILOT_DECLARE_MODULE_MODEL()` 导出对应标记。刷写前、部署时、运行时各有一次机型校验，装错机型的 DSO 或模块会在加载前被拒绝。A6700 已验证的产物保持原样，A7 C II 使用全套 `a7c2` 命名。

6K 仍是 ILCE-6700 2.00 专用模块（不在本仓库的 `modules/` 内），非 `a6700` 的构建会被脚本拒绝。Pilot Canvas、A7 C II Open Gate 与 A7 C II MenuUI（Live View 菜单）均有 A7 C II 后端，用 `PILOT_MODEL=a7c2` 构建；见下文。

## 特性

- 引导模块精简，常驻部分只负责加载调度
- 挂载成功后按清单加载扩展模块
- 模块先复制到 tmpfs 再加载，不占用可移动介质挂载
- 卡上 `disable` 标记可关闭扩展加载
- `PilotApi` 提供 `file`、`log` 和 `mlog` 命名空间，以及时间、AP/CP 内存接口

## 启动日志

`/pilot/log.txt` 在每次启动记录前写入一个空行，便于区分不同启动。
模块加载记录包含清单文件名、加载顺序和初始化状态；加载失败时记录具体模块及错误。

```text

2026-11-22T00:00:00Z Pilot startup: ...
2026-11-22T00:00:00Z Pilot modules.json loaded count=1
2026-11-22T00:00:00Z name=cp_probe.so Pilot module loading index=1/1 path=/tmp_wbshd/pilot/modules/cp_probe.so
2026-11-22T00:00:00Z name=cp_probe.so Pilot module initialized index=1/1 status=0
```

## 目录结构

| 路径 | 内容 |
|---|---|
| `patch/` | 框架核心、API、机型宏和相机刷写入口；`patch/cp/` 是 CP 侧补丁 |
| `patch.*.json` | 各机型启动补丁映射与离线镜像描述（含 `cp.patch`） |
| `models.json` | 机型注册表（身份、符号、路径、岛字符串） |
| `modules/` | 扩展模块源码及其构建脚本 |
| `tools/` | 通用补丁、模块部署和日志工具 |
| `docs/` | 安装使用文档、机型适配与 CP 补丁状态/复核 |
| `build/` | 构建产物 |
| `patch/tests/` | 测试脚本 |

## 模块

模块导出 `pilot_module_init`，并用 `PILOT_DECLARE_MODULE_MODEL()` 声明适用的机型；接口定义在 `patch/pilot.h`。框架在调用初始化函数前会用 `dlsym` 核对机型标记。

```c
#include "pilot.h"

PILOT_DECLARE_MODULE_MODEL();

PilotStatus pilot_module_init(const PilotApi *api)
{
    if (!api || api->abi_version != PILOT_ABI_VERSION)
        return PILOT_STATUS_UNSUPPORTED;

    api->file->write(api->file, "settings.cfg", "enabled=1\n");
    api->log->print("pilot module loaded");
    api->mlog->print(api->mlog, "module initialized");
    return PILOT_STATUS_OK;
}
```

## 构建

```sh
# A6700（默认）
PILOT_SYSROOT=/path/to/a6700/sysroot bash patch/build_pilot_dso.sh
PILOT_SYSROOT=/path/to/a6700/sysroot bash patch/tests/run_pilot_runtime_smoke.sh

# A7C II：产物 build/pilot_a7c2.so，导出 pilot_a7c2_*
PILOT_MODEL=a7c2 PILOT_SYSROOT=/path/to/a7c2-2.01/sysroot \
    bash patch/build_pilot_dso.sh
```

通过 `PILOT_MODEL`、`PILOT_SYSROOT`、`PILOT_CC` 等环境变量指定机型、sysroot 与交叉编译器。模块构建必须用相同的 `PILOT_MODEL`。

## 模块与工具

### Pilot Canvas

[画布与实时波形模块使用说明](modules/pilot_canvas/README.md)：在 Live View 上叠加 RGB Parade、亮度/RGB 波形与直方图，按 `DISP` 切入 Pilot 虚拟显示页。A6700 2.00 为完整实现；A7 C II 2.01 为自建渲染层后端（`a7c2_host.c` + `a7c2_scope.c`），已实测网格、波形占位、触摸拖动与双击切页。A7 C II 操作：长按并左右滑为放大缩小，双击切换屏幕；卡上模块名必须用 8.3 短名 `CANVAS.so`。

### A7 C II Open Gate

[A7 C II Open Gate 模块说明](modules/a7c2_open_gate/README.md)：在 ILCE-7CM2 2.01 上把 4K/5.7K 录像改成全幅 3:2（3840×2560 / 5760×3840），开机时应用。**冷启动后应用已在真机验证**（五步写入并回读通过）；热启动（不拔电池）无效，每次需要 OG 都要冷启动。模块走 `/dev/mem` / `sen_dma_transfer` / `dmm_alloc` 路径，不依赖 Pilot 的 UIPC 写通道。

### CP 写通道与探测工具（A7 C II）

- [CP 补丁状态](docs/A7C2-CP-PATCH-STATUS.md)：形态 0（`0x4EC 0xD→0xF`）让 cave 可执行，状态页 `0xC64220`、`SELF_END 0xC64240`，窗口按 A7 C II 段表校正（`EXEC 0x128000..0x10C6B84` / `DATA 0x10C7000..0x1B85F5C`）。真机已验证 patch → 读回 → `PTCH` ACK → 恢复，4–2048 B 全部通过。
- [cp_probe](modules/cp_probe/README.md)：只读探测模块。校准 `/dev/pcidma` 地址域，读段头、hook、`osal_msg_size`、cave 占用、状态页，并从 CP 全局取 L1/L2 表基址打印活页表的 XN/AP。
- [cp_write_test](modules/cp_write_test/README.md)：一次性写通道验收模块（4/64/256/1024/2048 B + 状态页核对），测完从清单移除。

### Menu UI

A7 C II 2.01 默认使用 **Live View 菜单**（`modules/menu_ui/pilot_menu_ui_a7c2_live.c`）：
在 Live View 长按 MENU 打开自绘双栏菜单（左：PILOT + 模块列表；右：ENABLED + 模块注册的设置项，
支持包含多级 SUBMENU、ENUM 选择弹窗、字体大小与语言设置、触摸选择与半按快门关闭）。
文本使用相机原生 TextSprite 默认字体；中文走固件 MYingHei 字模。
实机已验证（2026-12-17）：打开/关闭、原生字体、中英文切换、触摸、ENABLED 写回、
字体大小三档。详见 [Live 菜单说明](modules/menu_ui/LIVE_MENU_A7C2.md) 与构建说明。

A6700 2.00 的上游 Menu UI（原生菜单注入）继续保留并实机验证。A7 C II 早先的
`reported` / `legacy` MenuUI 后端源码保留但**暂时废弃**，仅作对照构建
（`PILOT_A7C2_BACKEND=reported|legacy`），不再推荐。旧后端的状态与结论见
[A7 C II 菜单结论](modules/menu_ui/A7C2_PORT_STATUS.md)。

## 许可

仅限在合法授权的设备上使用，本仓库仅供个人研究学习，避免复杂的Jiritsu注入。

## 通用补丁工具

[`tools/README.md`](tools/README.md) 提供补丁描述校验、离线镜像修改、AP/CP RAM 模块构建、SD 模块部署与日志导出。相机刷写通过外部本地配置调用 `on_camera.py`；研究资料与设备记录保留在本机。
