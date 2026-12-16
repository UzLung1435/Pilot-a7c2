# Pilot Menu UI

在相机菜单里提供 Pilot 入口与模块管理界面，并给其他模块提供一组
**通过 `dlsym(RTLD_DEFAULT, …)` 解析的 UI 依赖服务**（调用方不需要
链接 `pilot_menu_ui.so`）。

> **机型文档**：本文件是通用说明；A7 C II 的使用、端口状态与适配记录统一放在 [`a7c2/`](a7c2/)。

> 2026-12-01：本模块按 [Himpq-Pilot](../../../../Himpq-Pilot/modules/menu_ui)
> 的 `menu_ui` 全量重移植。A6700 侧重新对齐上游源码；A7C II 侧换成
> 「预检 → 克隆 → 修正 → 发布 → 截取 → 服务」的 GOT 级后端。
> A7C II 现状与未闭合项见 [`A7C2_PORT_STATUS.md`](a7c2/A7C2_PORT_STATUS.md)
> 与 [`MENU_UI_A7C2_REPORT.md`](a7c2/MENU_UI_A7C2_REPORT.md)。
>
> **2026-12-16：A7C II 新增 Live View 菜单（默认后端）** —— 在 Live View
> 长按 MENU 打开自绘双栏菜单（左：Pilot + 模块列表；右：ENABLED + 模块注册
> 的设置项，支持多级 SUBMENU）；打开后按一下 MENU 关闭。详见
> [`LIVE_MENU_A7C2.md`](a7c2/LIVE_MENU_A7C2.md)。
> 文本使用相机原生 TextSprite 默认菜单字体（中文走固件 MYingHei 字体字模），
> 支持触摸点选开关/设置、左栏显示不带 `.so` 的模块名，并可在 PILOT 概览页
> 切换 English / 中文（`LANGUAGE` 行，写入模块 `config.txt`）。
> 多选（ENUM）设置项按确认会弹出居中的选项窗口（上下选择、确认应用、左取消，
> 触摸可直接点选）。
> PILOT 概览页有 `FONT SIZE / 字体大小` 行：确认会弹出选择窗口
> （NORMAL 100% / LARGE 120% / XL 140%），应用后整套界面（含原生 TextSprite
> 字体）同步放大并保存到 `config.txt`。
> 半按快门也会关闭菜单（并把事件照常交给相机 AF）。
> 清单写回格式与 Himpq-Pilot 上游一致（始终写 pretty 对象映射、enabled=false
> 也保留在清单里）。需要先刷新版 `pilot.so`（含上游 enabled-aware 解析器），
> 否则旧框架读到对象映射会报 `modules.json rejected`。
> **2026-12-17 实机验证**：原生 TextSprite、中英文切换、触摸、字体大小、
> `/pilot/modules.json` + enabled-aware 框架、响应/退出闪烁修复均已实机通过。
> 最新加入的「半按快门关闭菜单」与「FONT SIZE 选择弹窗」目前待实机确认。
>
> 旧的 `reported` / `legacy` 后端源码保留但**暂时废弃**，仅供对照构建
> （`PILOT_A7C2_BACKEND=reported|legacy`），不再推荐或默认启用。

## 安装

1. 把 `pilot_menu_ui.so` 放到 SD 卡 `/pilot/`（比如 `MNUI.so`；2026-12-17 实机也直接用长名 `MNUI.live.a7c2.so` 加载成功，8.3 短名不再是必须）。
2. 在 `/pilot/modules.json` 的 `modules` 数组里加入该 `.so`，**排在依赖它的模块之前**。
3. 完整断电重启。

```json
{ "modules": ["pilot_menu_ui.so"] }
```

## 依赖服务（其他模块怎么用）

公共头：[`pilot_ui.h`](pilot_ui.h)、[`pilot_ui_capabilities.h`](pilot_ui_capabilities.h)。

```c
#include "pilot_ui.h"

/* 先问能力：A7C II 上并不是每个服务都有底层拦截点 */
if (pilot_ui_has_capability(PILOT_UI_CAP_LV_TEXT))
    (void)pilot_ui_show_text("Sensor mode ready", 3000u);

PilotUiOption opts[] = { /* BOOL / ENUM / ACTION / SUBMENU */ };
(void)pilot_ui_register_options("my_module.so", opts, 1);
```

| 服务 | 说明 |
|---|---|
| `pilot_ui_register_options` | 注册本模块的开关 / 枚举 / 动作 / 子菜单，由 Menu UI 呈现在模块页 |
| `pilot_ui_register_menu` | 同上，附带 `PilotUiMenuSpec` 多语言文本表、嵌套 `sub_texts` 与 `on_lang_change`（旧 provider 自动回退到 `register_options`） |
| `pilot_ui_set_rid_override` | 把指定 Sony 文本 RID 换成自定义 UTF-8 文字；传 `NULL` 清除 |
| `pilot_ui_get_language` / `_code` | 查询当前语言编号 / 语言代码（`en` / `zh`） |
| `pilot_ui_set_module_desc` | 运行时更新模块详情页描述 |
| `pilot_ui_show_text` / `clear_text` | Live View 纯文本浮层 |
| `pilot_ui_show_busy` / `hide_busy` | 原生 0x260 忙等对话框 |
| `pilot_ui_capabilities()` / `pilot_ui_model()` | **能力发现**：返回运行时点亮的能力位与机型标签 |

**关键约定**：能力位由实际安装成功的菜单拦截阶段在运行时计算，不是编译期
常量。没有底层钩子的服务仍然能解析到，但返回 `PILOT_STATUS_DISABLED`
而不是假装成功。服务未加载时返回 `PILOT_STATUS_NOT_FOUND`。

`PilotUiOption` 与 Himpq 上游 ABI 一致（56 字节，含 `SUBMENU` 与两个匿名
union）；`pilot_canvas` 等既有模块无需改动即可编译。

## 两种机型 / 两个后端

| `PILOT_MODEL` | 源码 | 状态 |
|---|---|---|
| `a6700` | `pilot_menu_ui.c` | Himpq 上游重建，硬件验证过的原路径；完整能力位 |
| `a7c2`（默认） | `pilot_menu_ui_a7c2_live.c` | **Live View 菜单**：长按 MENU 打开；见 [`LIVE_MENU_A7C2.md`](a7c2/LIVE_MENU_A7C2.md) |
| `a7c2` + `PILOT_A7C2_BACKEND=reported` | `pilot_menu_ui_a7c2.c` | **暂时废弃**：2026-12 的重移植（GOT 克隆，未接通菜单入口），仅作对照 |
| `a7c2` + `PILOT_A7C2_BACKEND=legacy` | `pilot_menu_ui_a7c2_legacy.c` + `a7c2_native/` | **暂时废弃**：旧实现，仅作对照，见 [`a7c2_native/LEGACY.md`](a7c2_native/LEGACY.md) |

构建（需要相机 sysroot）：

```bash
PILOT_MODEL=a7c2  PILOT_SYSROOT=<sysroot> bash build.sh <out.so>
PILOT_MODEL=a6700 PILOT_SYSROOT=<sysroot> bash build.sh <out.so>

# A7C II 可选修正阶段（默认关闭，需 qemu 验证后再开）
PILOT_EXTRA_CFLAGS=-DPILOT_A7C2_TABLE_CORRECTION bash build.sh <out.so>

# 实验性：改写 4 个 layout RID 并同步写入 override 文本（勿上机）
#   -DPILOT_A7C2_LAYOUT_RID_BIND
```

> 以下为**已暂时废弃**的 reported 后端说明，保留备查。
>
> `PILOT_A7C2_MENU_TABLE_GOT` 与 `PILOT_A7C2_LAYOUT_RID_BIND` 仅供对照实验，
> **不要用于相机构建**：前者会与菜单表的 5 处硬编码读者产生两份不一致数据，
> 后者会改动原生详情页控件的文字 RID。
>
> 2026-12-01 上机日志已确认 `TABLE_CORRECTION` 的预检、4 次 GOT 发布与
> `setString` 钩子在真机站稳；但 `MENU_ENTRY` 能力位仍为 0，
> **打开菜单找不到 Pilot 是预期结果**，见 `A7C2_PORT_STATUS.md` §4.1。

## 离线验证（不需要相机 / IDA）

```bash
python3 verify_a7c2_offsets.py <appFw.so>   # 点位字节回放，76 项
bash tests/run_host_tests.sh                 # 后端宿主测试（两种配置）
```

`a7c2_offsets.json` 是唯一权威的点位清单；`offsets_a7c2.h` 是它的 C 镜像。
任何一条点位改动都应先改 manifest 再跑 verifier，避免文档与代码漂移。

## 停用

从 `/pilot/modules.json` 移除该条目并完整断电重启。依赖它的模块会
在 `dlsym` 时得到 `PILOT_STATUS_NOT_FOUND`，不会崩溃。
