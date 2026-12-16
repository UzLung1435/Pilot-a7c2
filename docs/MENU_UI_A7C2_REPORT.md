# Menu_UI 重移植复核报告（Pilot / A7C II 2.01）

日期：2026-12-01 · 范围：`Pilot/modules/menu_ui` · 状态：**离线复核完成，qemu/真机行为验证待做**

> **2026-12-17 更新**：本报告针对的旧 reported/legacy menu_ui 后端已**暂时废弃**；
> A7 C II 默认后端现为 Live View 菜单，见
> [`../modules/menu_ui/LIVE_MENU_A7C2.md`](../modules/menu_ui/LIVE_MENU_A7C2.md)。
> 以下内容仅作历史参考。

本报告是独立复核记录，不是设计文档。它回答三个问题：
① 旧 `A7C2_PORT_STATUS.md` 里哪些「已确认」结论不成立；
② 为什么「依照 Himpq 的 menu_ui」在 A7C II 上是可行的（用户判断的依据）；
③ 本次重移植改了什么、验证到什么程度、哪些仍未闭合。

相关文件：
- 结论状态：[`../modules/menu_ui/A7C2_PORT_STATUS.md`](../modules/menu_ui/A7C2_PORT_STATUS.md)
- 历史日志（939 行，仅供考据）：[`../modules/menu_ui/A7C2_PORT_STATUS.history.md`](../modules/menu_ui/A7C2_PORT_STATUS.history.md)
- 机器可读点位：[`../modules/menu_ui/a7c2_offsets.json`](../modules/menu_ui/a7c2_offsets.json)
- 可复现校验：[`../modules/menu_ui/verify_a7c2_offsets.py`](../modules/menu_ui/verify_a7c2_offsets.py)

---

## 1. 复核方法

| 手段 | 内容 |
|---|---|
| IDA MCP（`appFw.so.i64`，实例 `ida-58564`） | `get_bytes` / `xrefs_to` / `decompile` / `entity_query`；对 `0x4034A30`、`0x4034CD8`、`0x5208430`、`0x5B4CFD0` 等逐点读值与交叉引用 |
| ELF 字节回放 | 按 PT_LOAD 映射（`PT_LOAD0 VA=off`，`PT_LOAD1 VA=off+0x10000`）直接读 `oldProjects/FlashDir/backup1/candidate/appFw.so`，sha256 `1aaeb8fb…31d7`（FL23 变体） |
| 工作区既有反汇编导出 | `tmp/menu_ui-legacy-docs/ida_tools/ida-output-2.txt` 的 `DATA/GOT REFERENCES` 段（记录了 `sub_1D1DFCC` 的 5 个 GOT 引用） |
| a7c2-re 已实测资料 | `report/2026-11-05-appfw-source-rebuild/`：`CUSTOM-MENU-ENTRY.md`、`MENU-NATIVE-API.md`、`custom-menu-direct-validation.json`（run-bjiu597c）；`docs/extensions/custom-menu/README.md` |
| 交叉构建与宿主测试 | WSL `aarch64-linux-gnu-gcc` + `work/pilot-a7c2/sysroot`；`tests/run_host_tests.sh` |

> 坐标统一为 appFw.so 的虚拟地址（IDA 地址）；运行时需加 `dl_iterate_phdr` 得到的加载基址。
> `0x601` / `0x2CB` / `0xD4` 是菜单/屏幕编号，**不是地址**。

---

## 2. 被推翻的结论

### 2.1 「A7C II 没有 layout 数组」——错，且是关键错判

旧文档（`A7C2_PORT_STATUS.md` 第一节功能对照、`offsets_a7c2.h` 第 238 行、
`a7c2_reverse_notes.md` 第十节附近）把这条列为「已确认」，并据此判定
「A6700 的改 layout 项手法失效」。

IDA 实测：

```
sub_1D1DFCC  (scr7001_1004_presenter ctor, 屏幕 0x2CB)
  0x1D1DFF4  ADRP X1, #off_5B541F0@PAGE
  0x1D1E00C  LDR  X1, [X1,#off_5B541F0@PAGEOFF]   ; layout B 0x4034788
  0x1D1E014  ADRP X2, #off_5BA3A08@PAGE
  0x1D1E020  LDR  X2, [X2,#off_5BA3A08@PAGEOFF]   ; layout A 0x4034A30
  0x1D1E024  CSEL X2, X2, X1, EQ                  ; 按方向二选一
  0x1D1E030  STR  X2, [X19,#0x10]                 ; presenter+0x10 = layout
  0x1D1E05C  MOV  X2, #0xC
  0x1D1E060  BL   sub_1AC51C8                      ; 构造 12 个 widget
  0x1D1E064  MOV  X1, #0x2978
  0x1D1E068  MOV  X2, #0xC
  0x1D1E070  BL   sub_1B57FB8                      ; 再一次，12 个
  0x1D1E0EC  LDR  X7, [X7,#off_5B82BB8@PAGEOFF]   ; 名字表 0x4034CD8
```

- 布局数组：`0x4034A30` / `0x4034788`，**12 项 × 0x34 字节**（0x34 步长由
  12 组 `0xB81 / 0x250E` 标记测出，见 `verify_a7c2_offsets.py`）。
  每项 `+0x04` 是一个文本 RID（样本 `0x020025F4`、`0x02094000`、
  `0x0209402D` …），`+0x28..+0x30` 是打包的坐标/尺寸。
- 名字表 `0x4034CD8`：12 个 u32 偏移（`0x0, 0x2d, 0x42, 0x57, 0x6e, 0x8a,
  0x95, 0xa5, 0xb0, 0xc6, 0xdd, 0xf4`）+ 拼接的 `NoN_*` 字符串。
- 引用它们的 GOT 槽：`0x5BA3A08` / `0x5B541F0` / `0x5B82BB8`，
  另有 `0x5B6D508` → `0x4034D08`（单个 widget 名）、
  `0x5B8C5E0` → `0x5AFAE90`（presenter vtable）。

**这就是 Himpq `APPFW_GOT_LAYOUT_1C3 / APPFW_GOT_LAYOUT_293` 在 A7C II 的等价物**，
只是 stride 从 `0x60` 变成 `0x34`、槽名不同。旧结论是「按 A6700 的槽名
`No2_bodyinformation` 去找，找不到就推断不存在」造成的：那四个字符串
（`0x3F24374` / `0x4080D47`）在 IDA 里确实 xrefs 为空，是 A6700 资源残留，
但不能由此推广到 C2 没有 layout 结构。

### 2.2 「没有全局当前组 / 选中行 / 当前项读取函数」——错

`a7c2-re/report/2026-11-05-appfw-source-rebuild/MENU-NATIVE-API.md` 与
`docs/extensions/custom-menu/README.md` 记录了三份缓存与运行时全局：

| 用途 | VA |
|---|---|
| primary menu cache | `0x7CF5D68` |
| presenter cache | `0x7CEE700` |
| item presenter cache | `0x7CFD510` |
| current item | `0x7E68AA8` |
| original value | `0x7E82E70` |
| presenter pool | `0x7603168` |
| controller pool | `0x7603190` |

三者都是零填充 `.bss`（离线校验确认「在 PT_LOAD 内存范围内但无文件字节」），
由固件启动时填充。旧文档把「没有 A6700 同名函数」写成「没有能力」。

### 2.3 「无法新增自定义菜单条目」——只对静态表路线成立

`a7c2-re/report/2026-11-05-appfw-source-rebuild/custom-menu-direct-validation.json`
（run-bjiu597c）给出的实测判据：

```
original_entry 0x601 / custom_rows 7 / native_depth 1
one_enter_opens_custom_page true / one_menu_returns_to_original true
original_menu_first_seven_preserved true
serial_native_text_consumptions 10
original_parent_pixels_equal_after_both_returns true
```

即一次 ENTER 打开 7 行原生页、一次 MENU 返回、原七行像素不变。
静态菜单表的 gid 查表确实限制自定义 id，但**运行时缓存 + catalog 解析**
可以挂自有条目。旧文档第七/十七节曾写「不可行」，第十八节后来自己更正，
但两处结论并存、互相矛盾。

### 2.4 「全库只有一处 `setString` 调用」——需要限定范围

IDA `xrefs_to` 实测：

| PLT | 唯一 code xref |
|---|---|
| `_ZN2ux6gfxeng10TextSprite9setStringEj` (`0x165EFC0`) | `0x1828498` |
| `…setStringEPKc` (`0x165D010`) | `0x1828634` |
| `ResourceManager::prefetchTextImage` (`0x165EE20`) | `0x18286EC` |

三处都落在 `sub_1827F8C`（`view_string::draw`），该函数有 134 个调用者。
结论对 **appFw.so 的 PLT** 成立；但其他 DSO 直接解析 libObj 的实现，
不能说「整个进程只有一处」。另外 `get_bytes` 显示 IDA 中 `.got.plt` 已被
重定位到 `extern` 段 `__imp_*`（`0x098A3390` / `0x098A2918`），
而原始文件里是 PLT 桩 `0x165CFD0` —— 这正是旧文档「hook 时 orig 必须
用 dlsym」教训的来源，本次新后端沿用了 dlsym 取原函数。

### 2.5 「A7C II 没有详情页」——旧文档已自我推翻，本次复核确认

页面表项 `0x5208430`（sid `0x2CB`）= presenter getter `0x1D1E1D8` /
controller getter `0x1CF7840`；`0x52083D0`（sid `0x2CA`）=
`0x1D1D3D0` / `0x1CF7668`；`0x5204410`（sid `0x220`）= `0x1E0F6E4` / `0x1CE3AF8`。
ctor 反编译确认 `scr7001_1004_presenter` 正常构造 12 个 widget 并调用
原厂 `update_screen_i()`。**「显示不出来」是 Pilot 后端的问题，不是固件没有详情页。**

---

## 3. 为什么「依照 Himpq 的 menu_ui」成立

用户判断：Himpq 的 `menu_ui` 之所以能让其他模块依赖它，是因为它先
**截取并修正了原厂菜单**。复核支持这个判断：

Himpq `pilot_menu_ui.c::install_pilot_menu_ui()` 的七步全部是**指针级**操作，
没有 inline 代码补丁：

1. 读 15 个 GOT 槽并逐项比对期望值（不符即退出、零写入）；
2. 克隆菜单表 `0xF908` → 在空槽注入 Pilot 行 → 改 `APPFW_GOT_MENU_TABLE`；
3. 克隆页面工厂表 → 替换 `0x1C3 / 0x293 / 0x292 / 0x260` 的 view/controller
   factory → 改 `APPFW_GOT_PAGE_TABLE`；
4. 克隆 `0x1C3 / 0x293` layout 与 ctrl items → 改写 RID / 矩形；
5. hook `TextSprite::setString(uint32_t)` 的 GOT 做 RID 文本覆盖，
   hook 6 个按键 handler GOT；
6. 用 `tree_insert` 把自有 group/item id 注册进 non-setting 运行时树；
7. 通过 `dlsym(RTLD_DEFAULT, …)` 导出 `pilot_ui_*` 服务，调用方无链接期依赖。

A7C II 的等价点位（全部经 IDA + 字节回放复核）：

| Himpq (A6700) | A7C II | 证据 |
|---|---|---|
| `APPFW_GOT_MENU_TABLE 0x4EA8A68` | `0x5B80EC0 → 0x51DF8C8` | menu table `0x15480`，8 类 × `0x2B30` |
| `APPFW_GOT_PAGE_TABLE 0x4E48818` | `0x5B4CFD0 → 0x51F7810` | stride `0x60`，sid 在 `+0x20` |
| `APPFW_GOT_LAYOUT_1C3/_293` | `0x5BA3A08 / 0x5B541F0` | 12 × `0x34` layout 数组 |
| layout 的名字/控件表 | `0x5B82BB8 → 0x4034CD8` | 12 个 widget 名 |
| `APPFW_GOT_SET_STRING_RID 0x4F1FE98` | `0x5BC1FE8` | PLT 桩 `0x165CFD0` |
| 按键 handler GOT ×6 | `0x5921EF0`（member dispatch）/ `0x5B13598`（root enter）/ `0x5BC2B60`（key records）/ `0x5928090`（handler 表） | `sub_1934974` LIST_DISPATCH |
| non-setting 运行时树 | 三份缓存的第 8 保留槽 | a7c2-re `CUSTOM-MENU-ENTRY.md` |
| factory 槽 | `0x5204410 / 0x5208430 / 0x5208438` | `0x1E0F6E4 / 0x1D1E1D8 / 0x1CF7840` |

所以「重新移植」不是照抄 A6700 偏移，而是**把同一套架构映射到 C2 的
等价点位上**。旧 A7C II 后端恰恰偏离了这里：它用 inline prologue hook +
自建 `menu_api` 语义树，19 轮 qemu 迭代里内部日志全部正确但画面始终不变。

### 3.1 一处必须保留的历史约束

`A7C2_PROGRESS.md` §5 与 §3.2 记录：菜单表被 **5 处 `adrp/add` 硬编码**
（`0x1B5A278 / 0x1B5ACC8 / 0x1B5B054 / 0x1B5B15C / 0x1B5FC38`）
加 **1 处 GOT** 读取；「复制整表 → 改副本 → 只重定向 GOT」会让 1/6 的
读者看到副本、5/6 仍看原生表，对照实验显示按 Menu 崩在 `sub_1B765B0`。
因此新后端**不通过 GOT 发布菜单表**，只发布确实由 GOT 可达的页面表 /
layout / 名字表；菜单入口仍应走 a7c2-re 的运行时缓存路线。该开关
`PILOT_A7C2_MENU_TABLE_GOT` 仅作对照，默认关闭并标注「不要上机」。

---

## 4. 本次改动清单

| 文件 | 改动 |
|---|---|
| `pilot_ui.h` | 以 Himpq 上游重建：补齐 `PILOT_UI_OPT_SUBMENU`、`get_language`、`set_module_desc`；新增能力查询契约 |
| `pilot_ui_capabilities.h` / `_provider.inc`（新） | `pilot_ui_capabilities()` / `pilot_ui_has_capability()` / `pilot_ui_model()`；能力位由**实际装上的拦截阶段运行时计算** |
| `pilot_menu_ui.c` | 直接以 Himpq 源码重建 A6700 后端，补 `PILOT_DECLARE_MODULE_MODEL()` 与能力导出；同步 `localization.h` / `pilot_ui_navigation.inc`；语言 inc 改为自包含（本仓库 canvas 头字段不同） |
| `pilot_menu_ui_a7c2.c` | **重写**：六段式（预检 → 克隆 → 修正 → 发布 → 截取 → 服务），纯 GOT 指针级、无 inline hook、无自建语义树；全部写入 guarded + 逆序回滚 |
| `pilot_menu_ui_a7c2_legacy.c`（新） | 旧后端完整保留，可用 `PILOT_A7C2_BACKEND=legacy` 构建对照 |
| `a7c2_native/` | 保留不动，增加 `LEGACY.md` 说明其定位 |
| `offsets_a7c2.h` | 重写：118 个已验证宏，删掉「0 = 未定位」猜测位；末尾一组别名让 legacy 后端共用同一份清单 |
| `a7c2_offsets.json` / `verify_a7c2_offsets.py`（新） | 机器可读点位 + 76 项可复现字节校验，含 `overturned` 记录 |
| `tests/test_a7c2_backend.c` / `run_host_tests.sh`（新） | 宿主内存模型驱动安装阶段：零写入、能力诚实、DISABLED、单槽损坏即中止、表修正发布 4 张表 |
| `build.sh` | 默认新后端；legacy 可切换；表修正/事件链/运行时缓存为显式编译开关 |
| 文档 | `A7C2_PORT_STATUS.md` 重写、旧版存为 `.history.md`；`a7c2_reverse_notes.md` 与 `docs/A7C2_PROGRESS.md` 加更正框；`config.txt` 更新；本报告 |

### 4.1 依赖契约的关键变化

过去 A7C II 只导出 2 个 `pilot_ui_*`，其他模块无法知道哪些服务真的有后端。
现在两个机型都导出 14 个 `pilot_*` 符号，并新增：

```c
if (pilot_ui_has_capability(PILOT_UI_CAP_LV_TEXT))
    (void)pilot_ui_show_text("ready", 3000u);
```

没有底层钩子的服务**仍然导出**，但返回 `PILOT_STATUS_DISABLED`，不假装成功。
能力位不是编译期常量：`pilot_ui_get_capabilities_v1()` 返回安装阶段实际
点亮的位。这把「用户判断：依赖能力基于菜单截取与修正」变成了可检查的契约。

---

## 5. 验证结果

| 项目 | 结果 |
|---|---|
| `verify_a7c2_offsets.py`（真实 `appFw.so`，`1aaeb8fb…31d7`） | **PASS 76/76** |
| 宿主测试（默认 / 表修正两配置） | **全绿**（5 + 5 项断言） |
| WSL 交叉构建 | 4 个变体全通过，AArch64 / 无 TEXTREL / GLIBC ≤ 2.17 |
| 导出符号 | A6700 与 A7C II 均 14 个 `pilot_*` |

产物（`Pilot/build/`）：

| 产物 | 大小 | sha256 |
|---|---|---|
| `MNUI.a7c2.so` | 70,816 B | `bf6c0742022a172894222c533984de8e95880149c68bf00f255dd1a2cf009ee4` |
| `MNUI.a7c2.corrected.so` | 70,984 B | `55f6b8b59d1e2ee5cfd3d7f5cdbbea958427e81388d6cba07c8a9f054d2db1b0` |
| `MNUI.a7c2.ridtest.so` | 71,040 B | `6b356d5e247931164620026e6de0561741f5a5967f52590f8fc8fbfd741323b0` |
| `MNUI.a6700.so` | 81,152 B | `5f828b1078818ca9c658dfe011dd06be1d295b0249b24c7cd18e25a998f40334` |
| `MNUI.a7c2.legacy.so` | 150,392 B | `c096ec66877d44508d8d981730f46a04890ebdacffd96af3d269af989c129a72` |

> 以上为 2026-12-01 15:38 依据真机日志收紧后的最终构建批次。

### 5.1 上机日志复核（2026-12-01 15:38）

用户装入 `MNUI.a7c2.corrected.so` 后回报的启动日志确认了三件事：

1. `preflight: all points verified` —— 本报告第 2 节的点位清单在**真实运行的
   appFw 映射**上成立，不只是静态字节回放。
2. `text: setString(uint) GOT hook installed` + 4 次 GOT publish +
   `FUSE COMPLETE` + `CANVAS.so status=0` —— 纯指针级拦截链在真机站稳，
   无崩溃、无模块 ABI 回归。
3. `caps=0x93e / phases=0x1f` 与宿主 corrected 测试 `0x936` 的差值恰为
   `RID_OVERRIDE(0x8)`（真机 dlsym 拿到 TextSprite，宿主没有），
   说明能力位与阶段位两套记账自洽。

**该日志同时暴露了三个代码缺陷，已修复并重构建**（详见
`A7C2_PORT_STATUS.md` §4.2）：

- `DETAIL_PAGE` / `MODULE_LIST` 能力位在没有菜单入口、没有 presenter 钩子
  时被点亮 → 移除，只留 `LAYOUT_BIND`（修复后宿主 `0x834`，真机应 `0x83c`）。
- `TABLE_CORRECTION` 改写四个 layout RID 却没有配套 override 文本 →
  把改写移到独立开关 `PILOT_A7C2_LAYOUT_RID_BIND`，且开启时同步写入文本；
  corrected 版现在是纯 identity clone，不改动原生 UI 内容。
- `ensure_drive_letter()` 传固定名 `"menu_ui"` 使框架多建一个空目录 →
  改用 `dladdr` 解析本 DSO 的 stem。

修复后 corrected 的 `phases` 预期从 `0x1f` 变为 `0x1b`（bit2 不再置）。
日志逐项解读见 `A7C2_PORT_STATUS.md` §4.1。

**注意**：日志里 `menu table NOT published` 是设计使然，`MENU_ENTRY` 能力位
为 0，所以「打开菜单找不到 Pilot」是预期结果，不是故障。这批产物验证的是
「拦截机制可用」，不是「菜单功能可用」。

**复验（15:47）**：第二份上机日志给出 `caps=0x0000083c phases=0x1b`，与上面的
修复预测逐位一致，确认部署的是 `55f6b8b5…` 修复版；无崩溃、`FUSE COMPLETE`、
`CANVAS.so status=0`。需特别注意两处**不能**当作版本证据的现象：
`Pilot module_dir created` 行消失是因为目录上次已建好（`is_directory()` 只在
真正 mkdir 时才打日志），`PILOT_FUSE package=…` 是 `patch/pilot_fsys.c` 由外部
工具写入的状态标记而非产物哈希。详见 `A7C2_PORT_STATUS.md` §4.3。

---

## 6. 未闭合边界（重要）

1. **默认构建零写入**。`TABLE_CORRECTION` 在真机上已跑通安装链路，但只是
   identity clone；`EVENT_HOOKS` / `RUNTIME_CACHE` / `LAYOUT_RID_BIND`
   仍默认关闭。这不是「功能完成」，是「架构就位且不会误改原生 UI」。
2. **详情页呈现仍未验证**。a7c2-re 的直达页在其隔离 VM 实测通过，
   Pilot 旧后端从未复现；本重移植未接该路线，需要一次专门的 qemu 验证
   把运行时缓存阶段接到第 5 段。
3. **按键 GOT 签名未钉死**，`EVENT_HOOKS` 目前只是转发占位。
4. **Live View 文本 / 0x260 忙等框**在 C2 无已验证等价点，导出但返回
   `PILOT_STATUS_DISABLED`。
5. **基线**：所有点位基于 `1aaeb8fb…`（FL23）。`2ea02f7e…`（stock）在
   manifest 接受列表里，但**未逐字节复跑**，上机前需各自跑 verifier。
6. 本报告只覆盖 `Pilot` 内部文档；`a7c2-re` 与 `a7c2-knowledge-base`
   未改动（按本次确认的范围）。

## 7. 结论

旧文档的「没有 layout / 没有当前组 / 无法新增条目 / 没有详情页」系列结论
已经作废；A7C II 具备 Himpq 式 GOT 级截取与修正所需的全部结构，
用户的判断成立。重移植恢复了架构与依赖契约，并把「哪些能力真的可用」
变成运行时可查询、可回归的事实。剩余工作是 **qemu 上的行为验证**，
不再是继续猜偏移。
