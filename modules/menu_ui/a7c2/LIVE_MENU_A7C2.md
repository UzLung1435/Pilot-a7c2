# A7C II Live Menu UI（实时取景界面菜单）

适用机型：**Sony ILCE-7CM2（A7C II）固件 2.01**（`2ea02f7e…` stock / `1aaeb8fb…` FL23）。
后端源文件：[`pilot_menu_ui_a7c2_live.c`](../pilot_menu_ui_a7c2_live.c)。自 2026-12-16 起
`PILOT_MODEL=a7c2` 的默认构建是 Live 后端；旧的 GOT/表克隆后端仍可用
`PILOT_A7C2_BACKEND=reported` 构建，`legacy` 亦保留。

QEMU（ILCE-7CM2 2.01 + a7c2-qemu，TCG）实测截图：

<table>
  <tr>
    <td width="50%"><img width="100%" alt="QEMU：英文 Live 菜单概览页" src="assets/live_menu_qemu_overview.png" /></td>
    <td width="50%"><img width="100%" alt="QEMU：英文模块设置页" src="assets/live_menu_qemu_settings.png" /></td>
  </tr>
  <tr>
    <td width="50%"><img width="100%" alt="QEMU：字体大小 LARGE（120%）" src="assets/live_menu_qemu_large.png" /></td>
    <td width="50%"><img width="100%" alt="QEMU：字体大小 XL（140%）" src="assets/live_menu_qemu_xl.png" /></td>
  </tr>
  <tr>
    <td width="50%"><img width="100%" alt="QEMU：中文 + XL 字体" src="assets/live_menu_qemu_zh_overview.png" /></td>
    <td width="50%"></td>
  </tr>
</table>

## 操作

| 场景 | 按键 / 触摸 | 结果 |
|---|---|---|
| Live View（主屏 `0x343`） | **长按 MENU ≥ 600 ms** | 打开 Pilot Live Menu |
| Live View | 短按 MENU | 原样交给相机（照常打开机身菜单） |
| 菜单已打开 | **按一下 MENU** | 关闭 Live Menu（不会被机身菜单接管） |
| 菜单已打开 | **半按快门** | 关闭 Live Menu，并把半按事件原样交给相机（正常 AF 半按生效） |
| 菜单已打开 | 上 / 下（控制轮） | 在当前栏移动光标 |
| 菜单已打开 | 右 / 中央确认 | 进入右栏设置 / 切换 BOOL / 打开 ENUM 选项弹窗 / 执行 ACTION / 进入 SUBMENU |
| 菜单已打开 | 左 / 删除(C2) | 子菜单回上一级；右栏回到左栏 |
| 菜单已打开 | **触摸左栏模块名** | 选中该模块并进入它的设置页 |
| 菜单已打开 | **触摸右栏一行** | 选中并执行：ENABLED 开关 / BOOL / 打开 ENUM 弹窗 / ACTION / 进入子菜单 |
| ENUM 选项弹窗 | 上 / 下 | 在候选列表中移动（超过 8 项自动滚动，标题右侧显示 `起点/总数`） |
| ENUM 选项弹窗 | 确认 / 右 | 应用当前高亮选项并关闭弹窗（值变化时调用 `on_change`） |
| ENUM 选项弹窗 | 左 / 删除 / **触摸弹窗外部** | 取消，值保持不变，不调用 `on_change` |
| ENUM 选项弹窗 | **触摸任一选项行** | 直接选中并应用该选项 |
| 子菜单已打开 | 触摸右栏标题（面包屑）区域 | 返回上一级子菜单 |
| PILOT 概览页 | 确认或触摸 `LANGUAGE / 语言` 行 | English ↔ 中文 切换（写入 `config.txt`，立即生效） |
| PILOT 概览页 | 确认或触摸 `FONT SIZE / 字体大小` 行 | 弹出与 ENUM 相同的选择窗口（`NORMAL / LARGE / XL`），确认后应用并写入 `config.txt` |
| 非 Live View 界面 | MENU | 完全透传，行为与原厂一致 |

- 长按判定阈值见 `LIVE_LONGPRESS_MS`（默认 600 ms，`LIVE_POLL_MS=20ms` 轮询）。
- 菜单打开时，光标所在的导航键会被吞掉；**其他键（如快门）不拦截**。
- 触摸用 `WidgetSystem::postMousePress/Move/Release` 的 GOT 钩子链（与
  `pilot_canvas` 的触摸钩子共存：先装的当其 `orig`，后装的由 worker 每 ~0.6 s
  自动重新包一层）。菜单打开时触摸被消费；关闭时全部透传。
- 离开主屏（`open_screen` 切屏）会自动关闭菜单并清除长按状态。
- 菜单关闭时宿主层是 **inactive** 的：不绘制、也不参与触摸命中。
- 只做“点击”手势；拖动（位移 >24 px）不触发任何菜单动作。

## 界面

```
┌──────────────────────── PILOT  LIVE MENU ──────────────── A7C II ┐
│  PILOT            │  MODULE                                      │
│  MODULE_A         │  description / MODULE SETTINGS               │
│  MODULE_B         │  ─────────────────────────────────────────── │
│  …                │  ENABLED                              ON    │  ← 第 0 行：是否启用
│                   │  FEATURE                              OFF   │  ← 模块注册的选项
│                   │  MODE                              HIGH    │
│                   │  RESET                            APPLY    │
│                   │  ADVANCED                             >    │
│                   │  ─────────────────────────────────────────── │
│  UP/DN: MOVE   ENTER: OK   LEFT: BACK   MENU: CLOSE            │
└──────────────────────────────────────────────────────────────────┘
```

- **左栏**：第 1 项固定为 `PILOT`（概览页），下面按 `/pilot/modules.json`
  顺序列出模块的**显示名**（清单里的 `MODULE_A.so` 显示为 `MODULE_A`，不显示
  `.so` 后缀）。
- 左栏宽度从上一版的 33% 缩到 **26%**（640×480 下约 160 px），右侧设置页得到更宽的空间。
- **右栏**：所选模块的设置页。`ENABLED` 固定为第 1 行，其后是模块通过
  `pilot_ui_register_options_v1` / `pilot_ui_register_menu_v1` 注册的设置项。
  标题显示模块名（同样不带 `.so`），副标题是模块描述或 `MODULE SETTINGS`（中文
  `模块设置`）；进入 `SUBMENU` 后标题为子菜单标题，副标题为模块名 / 子菜单。
- 左右两栏超过可见行数时按光标自动滚动。
- **字体**：
  - ASCII 文本使用相机原生 **TextSprite / MultiLineTextSprite** 与默认菜单字体
    （`setFont({0x0207A018, 0x0207A000})`，与 Himpq a6700 `canvas_text` 相同的字体表），
    外观接近机身默认菜单。
  - 含中文的文本使用由 A7C II 固件简体中文字体 **MYingHeiC-GB18030-SJ**
    离线光栅化出的 1-bit 字模（`live_zh_font.h`，16 px，随模块内嵌）。原因是
    QEMU 验证时当前激活的拉丁字体集不含 CJK 字形（原生 TextSprite 直接画中文
    会变方框）。字模覆盖 **菜单自身的全部中文文案 + 可打印 ASCII（145 个字符）**；
    第三方模块若在选项文本里使用这 50 个汉字以外的中文，不会显示（可扩充生成
    脚本重新生成该头文件）。
- 只有在视图内容变化时才重绘矩形与重新排版 TextSprite，空闲时不刷屏。

## 字体大小（NORMAL / LARGE / XL）

PILOT 概览页新增 `FONT SIZE / 字体大小` 行，确认/触摸会弹出与 ENUM 相同的选择窗口
（`NORMAL / LARGE / XL`，当前档位前有 `*`）；确认后应用，左/删除/点弹窗外取消：

| 档位 | 缩放 | 说明 |
|---|---|---|
| NORMAL | 100% | 默认，640×480 下与上一版一致 |
| LARGE | 120% | 整屏放大 1.2 倍，方便阅读 |
| XL | 140% | 最大档（640×480 逻辑尺寸 457×342） |

- 实现：`Widget::setLocalScale({s,s})` 统一缩放整套自绘部件（矩形、原生
  TextSprite、中文位图字模一起放大），并用 `setSize` 把逻辑画布改为 `屏幕/s`；
  布局、触摸坐标换算、可见行数都按逻辑尺寸动态计算。
- 放大后可见行数变少（640×480：NORMAL 左 12 / 右 10 行，LARGE 左 9 / 右 7 行，
  XL 左 7 / 右 5 行）；设置项多时靠光标滚动。
- XL 时 PILOT 概览页放不下的提示行会自动省略（`版本`、`长按 MENU 打开`、
  `按一下 MENU 关闭` 之后的行会被裁掉）。
- 档位保存在模块目录 `config.txt`（`font=0/1/2`，与 `lang=` 一起），下次启动沿用。
- 中英文界面都可用；中文位图字模随整体缩放一起变大。
- （探索记录：曾尝试用 `FontAttributeWriter::setFontSize` + `createFont` 生成更大的
  原生字体；`createFont` 能成功返回 RID，但把新字体传给 `TextSprite::setFont`
  后不显示任何文字，最终改用 widget 统一缩放方案。）

## ENUM 选项弹窗

对于 `PILOT_UI_OPT_ENUM` 类型（有多个候选值的设置项），在设置行按 `确认/右`
或触摸该行不再直接循环取值，而是弹出一个居中的选择窗口：

```
        ┌──────────────  MODE  ───────────── 1/3 ┐
        │  * STD                                  │
        │    HIGH                                 │   ← 蓝色高亮行 = 当前光标
        │    LOW                                  │
        │  UP/DN: SELECT  ENTER: OK  LEFT: CANCEL │
        └─────────────────────────────────────────┘
```

- 选项来源 `PilotUiOption.choices`，若注册了 `PilotUiLangTexts` 的
  `choices`（`PilotUiOptionText.choices`）则优先使用本地化文本，否则用
  `PilotUiOption.choices`。
- 行首 `*` 表示**当前生效值**，蓝色高亮表示光标；两者可以不同（在确认之前
  原值不变）。
- 候选超过 8 个时窗口自动滚动，标题右侧显示 `起点/总数`。
- 确认时若选中的下标与原 `value` 不同：写入 `value`，调用
  `on_change(opt, opt->user)`；若确认的是原来的值，仅关闭弹窗，不调用回调。
- 弹窗打开时背后菜单的文字被隐藏（只画弹窗 + 暗色遮罩），关闭后恢复。
- 弹窗期间的 MENU 键仍然是"关闭整个菜单"。

## 语言（English / 中文）

- `PILOT` 概览页新增 `LANGUAGE` 行（中文为 `语言`）：键盘 `右/确认` 或触摸该行
  即可在 `ENGLISH` ↔ `中文` 之间切换，立即刷新整个菜单。
- 切换写入模块目录的 `config.txt`（`lang=en` / `lang=zh`），下次启动自动读取。
- 菜单自身的文案（标题、提示、`ENABLED`/`ON`/`OFF`、`MODULE SETTINGS` 等）在
  `k_live_strings[2]` 中英双语。
- 模块通过 `PilotUiMenuSpec.langs` 注册的语言表会按当前语言解析
  （`pilot_ui_get_language_v1()` / `pilot_ui_get_language_code_v1()` 返回当前语言）；
  没有对应语言时回退到 `en` 或第 0 个语言表。

## 启用开关（ENABLED）

- 初始值来自 `/pilot/modules.json` 的 `enabled` 字段（字符串数组写法视为全部
  enabled），缺省为 `true`。
- 在 `ENABLED` 行按确认或触摸：翻转该模块的 enabled，并立刻写回
  `/pilot/modules.json`。写卡失败会自动回滚内存状态。
- **改动在下一次完整断电重启后生效**（已加载的模块不会被热卸载；重启后禁用的
  模块不再加载，其注册的设置项也不再出现在右栏）。
- 菜单写回的清单格式与 **Himpq-Pilot 上游** `modules/menu_ui/pilot_menu_ui.c`
  的 `format_modules_json()` 完全一致：**总是**写下面这个 pretty 对象映射
  （即使全部 enabled 也不写字符串数组）：

```json
{
  "modules": {
    "MNUI.so": true,
    "CANVAS.so": true,
    "DEMO.so": false
  }
}
```

  上游的解析器同时接受数组写法 / 数组里混用对象：
  `{"modules": ["A.so", {"name": "B.so", "enabled": false}]}`；
  但那只是兼容输入，**不是菜单写出的格式**。

> **框架配套（按上游设计）**：Himpq-Pilot 的
> `patch/pilot_modules.c::parse_modules_json` 本来就是 enabled-aware 的
> （数组 / 对象映射两种写法都接受，`false` 的条目不 stage、不加载）；
> a7c2 fork 以前用的是旧版解析器，所以需要刷本次的
> `build/a7c2-live/pilot.so`（sha `c7c331f4…`）到 `/usr/lib/pilot.so`。
>
> ⚠️ **旧框架只能读字符串数组**。2026-12-17 实机日志出现过
> `Pilot modules.json rejected; optional features disabled`：在菜单里把 CANVAS
> 关掉又打开后，菜单写了“对象映射”的清单，而机内还是旧 `pilot.so` →
> 重启后所有模块都不加载。**恢复办法**：把 `/pilot/modules.json` 改回
> `{"modules": ["MNUI.live.a7c2.so", "CANVAS.so"]}` 这样的字符串数组
> （或安装新版 `pilot.so`）。
>
> 之前曾试过“全部 enabled 时改写成字符串数组”来兼容旧框架——那**偏离了
> 上游 menu_ui 的写出格式**，现已撤掉：菜单写回恢复为始终对象映射，与上游一致；
> 兼容问题由升级框架解析器解决。
> 新 `pilot.so` 产物：`build/pilot_a7c2_enabled.so`（sha256 见文末）。
> 2026-12-16 修复了该解析器在逗号后含空格的数组/对象清单上会拒绝的问题
> （`{"modules": ["MNUI.so", "CANVAS.so"]}` 现在可正常加载）。
> 清单文件名与上游一致，使用 `/pilot/modules.json`。历史上 a7c2 fork 曾误判
> Fsys 不能读 `.json` 而临时改名为 `modules.txt`；2026-12-17 实机确认 Fsys 可读
> `.json` 后已恢复上游名字（加载时仍会回退旧的 `modules.txt` 以兼容旧卡，写回始终
> 用 `modules.json`）。

## 模块如何适配（导出接口）

公共头文件：[`pilot_ui.h`](../pilot_ui.h)。协议照搬 Himpq-Pilot 的
`PilotUiOption` / `PilotUiMenuSpec`，**模块不需要绘制任何东西**，也不需要链接
`pilot_menu_ui.so` —— 调用都是头文件里的 `dlsym(RTLD_DEFAULT, …)` 内联包装。

```c
#include "pilot_ui.h"   /* 只需包含这个头文件 */

/* ---- 多级子菜单：声明嵌套的 PilotUiOption 数组即可 ---- */
static const char *const k_modes[] = { "OFF", "LOW", "HIGH" };

static PilotUiOption deep_opts[] = {
    { .label = "Deep switch", .kind = PILOT_UI_OPT_BOOL, .value = 0,
      .on_change = on_change_cb },
};

static PilotUiOption adv_opts[] = {
    { .label = "Sub switch", .kind = PILOT_UI_OPT_BOOL, .value = 1,
      .on_change = on_change_cb },
    { .label = "Sub mode", .kind = PILOT_UI_OPT_ENUM, .value = 0,
      .choices = k_modes, .choice_count = 3, .on_change = on_change_cb },
    { .label = "Deeper", .kind = PILOT_UI_OPT_SUBMENU,
      .sub_options = deep_opts, .sub_count = 1 },   /* 最多 4 级 */
};

static PilotUiOption top_opts[] = {
    { .label = "Feature", .kind = PILOT_UI_OPT_BOOL, .value = 0,
      .on_change = on_change_cb, .user = my_ctx },
    { .label = "Mode", .kind = PILOT_UI_OPT_ENUM, .value = 1,
      .choices = k_modes, .choice_count = 3, .on_change = on_change_cb },
    { .label = "Do reset", .kind = PILOT_UI_OPT_ACTION, .value = 0,
      .action_text = "APPLY", .on_change = on_change_cb },
    { .label = "Advanced", .kind = PILOT_UI_OPT_SUBMENU,
      .sub_options = adv_opts, .sub_count = 3 },
};

/* 注册（在 pilot_module_init 中调用；模块名 = modules.json 里的文件名） */
(void)pilot_ui_register_options("MYMOD.so", top_opts, 4);
```

四类选项的交互（与 Himpq menu_ui 一致）：

| kind | 确认/触摸行为 | `value` |
|---|---|---|
| `PILOT_UI_OPT_BOOL` | 0/1 翻转，然后 `on_change(opt, user)` | 0 或 1 |
| `PILOT_UI_OPT_ENUM` | 打开**选项弹窗**：上下选择，确认后写入；左/外部取消不改变值；选回同一值不调 `on_change` | 选中下标 |
| `PILOT_UI_OPT_ACTION` | `value += 1`，`on_change` | 递增计数 |
| `PILOT_UI_OPT_SUBMENU` | 进入下一级页面，不调用 `on_change` | 未使用 |

`on_change` **由菜单在相机 UI 线程里同步调用**，模块在其中保存配置、写入
自己的配置文件或执行动作即可。菜单只负责 `value` 的变更与回调，**不会替模块
持久化选项**——这和 Himpq 的 `pilot_ui_register_options` 语义相同。

### 多语言 / 描述

`pilot_ui_register_menu_v1` 接受 `PilotUiMenuSpec`（含 `PilotUiLangTexts`
语言表和 `PilotUiOptionText` 多级文本表，结构见 `pilot_ui.h`）：

```c
static PilotUiMenuSpec spec = {
    .struct_size = sizeof(spec),
    .options = top_opts, .option_count = 4,
    .langs = my_langs, .lang_count = 2,   /* "en" / "zh"；子菜单用 sub_texts */
};
(void)pilot_ui_register_menu("MYMOD.so", &spec);

/* 运行时更新右栏下面的行模块描述（传 NULL/"" 清除） */
(void)pilot_ui_set_module_desc("MYMOD.so", "Live menu demo module");
```

- 语言表按 `pilot_ui_get_language_code()`（`"en"` / `"zh"`）选择，缺省回退
  `"en"`，再回退到数组第 0 项 / `PilotUiOption` 自身字段。
- 嵌套文本：`PilotUiOptionText.sub_texts` / `sub_text_count`，层级与
  `PilotUiOption.sub_options` 一一对应（最多 4 层）。
- 中文选项文本可被 `live_resolve_text` 正确解析并进入视图；显示时若含中文会
  走内嵌中文字模（字符集见上；超出字模的中文不会显示）。

### 能力查询（A7C II Live 后端）

```c
uint32_t caps = pilot_ui_capabilities();
/* 有：LIVE_MENU | LIVE_NAV | ENABLE_TOGGLE | OPTIONS | SUBMENU | LANGUAGE | MODULE_DESC
 * 无：MENU_ENTRY(原厂菜单入口) / LV_TEXT / BUSY_DIALOG / RID_OVERRIDE /
 *     DETAIL_PAGE / NAVIGATION / LAYOUT_BIND —— 对应导出返回 PILOT_STATUS_DISABLED。 */
```

新增能力位（`pilot_ui_capabilities.h`）：`PILOT_UI_CAP_LIVE_MENU (1<<12)`、
`PILOT_UI_CAP_ENABLE_TOGGLE (1<<13)`、`PILOT_UI_CAP_LIVE_NAV (1<<14)`。
`pilot_ui_model()` 返回 `"a7c2"`。

## 构建

```bash
# A7C II Live 后端（默认）
cd Pilot
PILOT_MODEL=a7c2 PILOT_SYSROOT=../work/pilot-a7c2/sysroot \
    bash modules/menu_ui/build.sh build/MNUI.live.a7c2.so

# 框架 DSO（包含 enabled-aware manifest parser）
PILOT_MODEL=a7c2 PILOT_SYSROOT=../work/pilot-a7c2/sysroot \
    PILOT_CC=aarch64-linux-gnu-gcc \
    bash patch/build_pilot_dso.sh
```

宿主测试（不需要相机 / IDA）：

```bash
PILOT_A7C2_APPFW=<appFw.so> bash modules/menu_ui/tests/run_host_tests.sh
# 包含 tests/test_live_menu.c：清单解析、视图模型、中文/英文文本与 LANGUAGE 行、
# ENABLED 写回与回滚、BOOL/ENUM/ACTION/SUBMENU 导航、ENUM 弹窗的滚动/确认/取消/
# 触摸选择、长按/短按 MENU 钩子、App::main dispatch 回放、触摸点击（PILOT 语言/字体行）、
# 字体大小三档切换与逻辑缩放、列表滚动窗口。
```

## 安装

1. 新 `MNUI.so`（源 = `build/MNUI.live.a7c2.so`；也可用长名 `MNUI.live.a7c2.so`，2026-12-17 实机正常加载）放到 SD 卡 `/pilot/`；
   `/pilot/modules.json` 里保留 `"MNUI.so"`（并排在依赖它的模块之前）。
2. 若要使用 ENABLED 开关：同时用 `build/pilot_a7c2_enabled.so` 替换 `pilot.so` 并
   重刷 AP target（`tools/pilot_tool` / 原刷写流程）；首次装新框架后完整断电重启。
3. 开机后进 Live View，**长按 MENU**。切换语言：左栏选 `PILOT` → 右栏 `LANGUAGE`
   → `确认`（或直接触摸该行）。

## 实现要点 / 已证点位

| 项 | 值 | 说明 |
|---|---|---|
| key_status 事件入口 | `0x01794F30`（vtable `0x058DBC68` slot 10 也指向它） | **App::main 是直接 `BL 0x1794F30`**，只改 vtable 槽无效；在函数入口做 16 字节绝对跳转，前 4 条非 PC 相对指令复制到 trampoline |
| `open_screen` vtable 槽 | `0x05B0C498` | 与 `pilot_canvas` 的链式钩子兼容（谁先装谁在外层） |
| App → UXEngine 偏移 | `App+48` (key_status) → `App+1816` = `+1768` | 用于短按 MENU 时回放 `App::main` 的 `sub_1E7A054` 分发 |
| 主屏 id | `0x343` | 非主屏时 MENU 全部透传 |
| UIBIZ 键 | MENU `0x13`、UP `0x02`、DOWN `0x06`、LEFT `0x04`、RIGHT `0x16`、ENTER `0x14`、DELETE `0x23` | a7c2-re 手册 12；同时接受 raw 码做一次归一化别名 |
| 控制轮/拨盘键 | `0x2F6`（控制轮）、`0x2F5` 前、`0x2EA` 后左、`0x2EF` 后右 | status = 有符号增量 |
| 触摸 GOT 槽 | postMouseMove `0x05BC21F8`、postMousePress `0x05BC2AC8`、postMouseRelease `0x05BC20B8` | 链式：原值若是 appFw PLT 桩用 `dlsym` 的真实现，否则作为上一钩子调用；worker 每 32 圈检测重新包装 |
| 渲染 | `WidgetSystem::createLayer` + `ux::wgtsys::Widget` + `gfxeng::Sprite` RECT（`initSprite`，容量 12000）；独立 worker 线程 50 Hz | 复用 `a7c2_host.c` 验证过的链路 |
| 文本 | `MultiLineTextSprite` + `widget_init_node` + `setFont({0x0207A018,0x0207A000})` + `setString` + `drawText` + `freezeDrawText` | 与 a6700 `canvas_text` 相同的原生 TextSprite 用法；只对变化的槽重新排版 |
| 中文 | `live_zh_font.h`：官方 MYingHeiC-GB18030-SJ 16px 1-bit 字模（50 汉字 + ASCII） | 含非 ASCII 的文本走 RECT 位图回退；纯 ASCII 走原生 TextSprite |
| ENUM 弹窗 | `g_ui.popup/popup_cursor` + `LiveView.popup_*` + `live_popup_layout` | 确认后写值并回调；左/外部取消；超过 8 项滚动；触摸行直接确认 |
| 语言 | `k_live_strings[2]`、`live_resolve_text`、`config.txt` 的 `lang=` | PILOT 概览页的 LANGUAGE 行，确认/触摸切换；`pilot_ui_get_language*` 返回当前语言 |
| 字体大小 | `g_font_level` + `Widget::setLocalScale` + 逻辑布局 | `config.txt` 的 `font=0/1/2`；NORMAL 100% / LARGE 120% / XL 140%；按逻辑尺寸重算可见行数与触摸坐标 |
| 隐藏 | 菜单关闭时 `Layer` setActive(0) | 不绘制、不参与触摸命中；重绘仅发生在视图变化时 |

短按 MENU 的处理：按下时先吞下并记录；若在阈值内松开，则按 `App::main` 的原顺序
回放 `key_status::on_key_event(press)` → `sub_1E7A054(...)` → 同理 release，然后
吞掉原始 release 事件。这样短按 MENU 仍能打开机身菜单；长按达到阈值则由 worker
打开 Live Menu，release 被吞掉。

## 实机反馈修复（2026-12-17）：响应变慢 / 退出闪烁

- **响应变慢**：`live_key_event_hook` 原先在菜单打开时对*每个*按键事件都写一行
  `key=%#x status=…` 日志。触摸移动以 `key=0x30e` 的高频率出现，每条还会同时写
  SD 日志和 `/dev/kmsg`，操作久了主线程被日志拖慢。现已只记录 MENU 边沿
  （`menu key=…`），不再记录触摸移动 / 导航键。
- **退出闪烁**：关闭菜单时不再先 `live_canvas_begin/commit` 把 sprite 清空
  （此时 layer 仍 active，会闪出空菜单帧）再 `notifyDraw`；改为直接
  `live_layer_configure(g_layer, 0)` 隐藏后只发一次 `live_notify_draw()`。
  打开时也把 `notifyDraw` 统一放到本帧 render 之后，不在激活 layer 时先刷旧像素。

## 验证状态与边界

### 已实机验证（A7 C II 2.01，截至 2026-12-17）

- Live View 长按 MENU 打开、按一下 MENU 关闭、短按 MENU 仍打开机身菜单。
- 原生 TextSprite 字体、中文 / English 切换；中文位图字模显示正常。
- 触摸点选左栏模块、点选 ENABLED / 设置行；`ENABLED` 开关与清单写回。
- 字体大小 NORMAL / LARGE / XL 三档实机生效（旧版为直接循环切换，现改为弹窗）。
- 2026-12-17：恢复上游 `/pilot/modules.json` + enabled-aware 框架（`c7c331f4…`）
  后实机验证通过；`ENABLED` 写回的 pretty 对象映射可被新框架重新加载。
- 实机反馈「菜单操作久了响应变慢」与「按 MENU 退出后 Live View 闪几下」：
  对应 `f62b8bdb…` 构建（去掉逐键日志、退出不再清空 active sprite）——
  用户确认 **「ok了」**。原因与修法见上节。

### 宿主 / 交叉编译 / QEMU

- ✅ 宿主：`tests/run_host_tests.sh` 全绿（`test_live_menu.c` 覆盖中英文文案 /
  LANGUAGE、FONT SIZE 弹窗、ENABLED 写回、BOOL/ENUM/ACTION/SUBMENU、ENUM 弹窗
  滚动/确认/取消/触摸选择、半按快门退出并转发、MENU 长按/短按钩子、滚动窗口）。
- ✅ `tools/tests/test_deploy.py` 12 项通过（上游 enabled-aware 部署工具；
  数组 / 对象映射、64 catalog / 32 active、保留 model tag 校验）。
- ✅ 交叉编译：AArch64 / 无 TEXTREL / `GLIBC ≤ 2.17`；导出 15 个 `pilot_*` 符号。
- ✅ **QEMU（2026-12-16 ~ 17，a7c2-qemu，ILCE-7CM2 2.01）实测**：
  - 长按 MENU 打开、原生 TextSprite 排版、DOWN/ENTER 导航、ENABLED 翻转并写回。
  - 菜单按 MENU 关闭恢复 Live View；关闭后短按 MENU 仍打开原厂菜单。
  - LANGUAGE 切中文、中文 UI 与「启用 / 开」显示；触摸左栏/ENABLED 行。
  - 字体大小三档（NORMAL 100% / LARGE 120% / XL 140%）：整屏缩放、可见行数
    7/5、XL 时 PILOT 提示行自动裁切、中文 + XL 均正常（见上方截图）。
  - 双模块（MNUI.so + CANVAS.so）启动/长按/键盘正常。
  - 新版框架 + 对象映射清单只加载 enabled=true；旧框架对对象映射清单不加载（对照）。
  - 中文显示：QEMU 当前激活的拉丁字体无 CJK 字形（原生 TextSprite 中文变豆腐块），
    故中文走官方 MYingHei 字模；字符集以外的中文选项文本不显示。

### 尚未验证 / 限制

- ⚠️ 最新构建 `cdf04591…` 新增的 **半按快门关闭菜单**（UIBIZ `0x1d` / raw
  `0x1f1`）与 **FONT SIZE 选择弹窗** 目前只有宿主测试；尚未收到实机确认。
- ⚠️ `ENUM` 选项弹窗 只有宿主逻辑 / 几何测试，没有在 QEMU 或真机上看过画面
  （没有注册了选项的实机模块可点）。
- ⚠️ 选项（BOOL / ENUM / ACTION / SUBMENU）路径在 QEMU 里没有注册了选项的
  模块可点；实机完整交互验证需接入一个调用 `pilot_ui_register_menu` 的模块。
- 已知限制：触摸仅支持点击，无滑动；`ENABLED` 需重启后生效；原厂菜单入口
  (`MENU_ENTRY`) 不提供；中文字模仅覆盖内置文案的 50 个汉字。
- 用 `pilot_canvas` 时：canvas 层在 menu_ui 之后创建会显示在本菜单之上
  （半透明面板下可见其内容）；这是层顺序问题，后续可让 canvas 在菜单打开时暂停。
- QEMU 中渲染 / 线程调度很慢（长按需保持更久、画面更新有延迟），真机 A35 实时。

## 本次产物（`Pilot/build/a7c2-live/`）

| 文件 | 说明 | SHA-256 |
|---|---|---|
| `MNUI.so` | A7C II Live Menu 后端（= `build/MNUI.live.a7c2.so`，75,208 B） | `cdf045914be5282298c8a3f59f548356508bb9c9424abaff8d06aadc838e8f87` |
| `pilot.so` | enabled-aware 框架 DSO（= `build/pilot_a7c2_enabled.so`，52,000 B） | `c7c331f459faf174b0f886596c95b6584211ca27504ac85bdd8c967698bf8650` |

`MNUI.so` 放 SD 卡 `/pilot/`；`pilot.so` 替换 `/usr/lib/pilot.so`。清单文件名已恢复为
上游的 `/pilot/modules.json`，**必须**配套新版 `pilot.so`（`c7c331f4…`，含
enabled-aware 解析器）；只换 `MNUI.so` 时旧框架找不到 `modules.json`。
