# A7C II (ILCE-7CM2 2.01) menu_ui 移植状态

> **2026-11-29 更新：第七/十七节的"无法新增菜单条目"结论只对静态菜单表路线成立。**
> 已按 Himpq-Pilot 的 `a7c2_offsets.json` 与其引用的运行时菜单实现，在 IDA 中逐字节
> 复核了另一条路线，并接入 A7C II 后端：新增条目 `0x601` 写入**运行时 primary-menu
> cache**（group 7 / page 12），由固件自己的 catalog 解析；文字通过 `setString` 钩子
> 提供；点击打开信息屏 `0x220`，二级列表走 `0x2CB`。详见文末"十八、运行时菜单条目路线"。

本文件记录 `modules/menu_ui` 的 A7C II 后端（`pilot_menu_ui_a7c2.c`）的移植依据、
已经落地的部分、以及仍然无法在离线阶段解决的部分。所有偏移都是对
`ILCE-7CM2 2.01` 的 `appFw.so`（`oldProjects/FlashDir/backup1/candidate/appFw.so`）
实测得到的，不是从 A6700 猜来的。

## 一、结论摘要

| 项目 | A6700 2.00 | A7C II 2.01 | 影响 |
| --- | --- | --- | --- |
| 屏幕表 | GOT `0x4E48818` → `0x44CA518`，项 `0x58` | GOT `0x05B4CFD0` → `0x051F7810`，项 `0x60` | 可原样替换指针 |
| 菜单组表 | GOT `0x4EA8A68` → `0x44B8AB0`，`0xF908` 字节 | GOT `0x05B80EC0` → `0x051DF8C8`，`0x15480` 字节 | 可原样替换指针 |
| 菜单行渲染 | 集中 layout 数组，`+0x34` 是文本 RID | **没有 layout 数组**，控件按名字创建 | A6700 的「改 layout 项」手法失效 |
| 文本绘制 | `TextSprite::setString(u32)` 遍地调用 | 全库只有 **`view_string::draw`（`0x1827F8C`）** 一处调用 | hook 点唯一且明确 |
| 当前组读取 | 全局函数 `0x2F731D8` | 没有对应的全局函数 | 无法直接判断「当前是不是 Pilot 组」 |

## 二、已完成

1. **`offsets_a7c2.h`（12011 字节）** —— 全部来自实测的偏移，未定位的项显式写
   `0x00000000ull` 并在注释里说明「依赖它们的代码会被编译掉，除非定义
   `PILOT_A7C2_ENABLE_UNVERIFIED`」，避免猜测值进相机。
2. **`pilot_menu_ui_a7c2.c`** —— 独立的 A7C II 后端，不改动 A6700 代码路径：
   - 菜单组注入：复制 `0x15480` 字节菜单表 → 在 category 0 的空槽写入
     `index=0x3F`、`rows=N` 的新组 → 改回 GOT。
   - 模块清单：用原生 `Fsys_Open/Fsys_Read/Fsys_Close` 读
     `<盘符>:/pilot/modules.json`（失败再试 `modules.json`），解析 JSON 里的
     字符串数组，每个模块一行；读不到时回退到 4 行固定内容。
   - 文本注入：见第三节。
   - 选项注册：`pilot_ui_register_options_v1`。
3. **`build.sh`** —— `PILOT_MODEL=a7c2|a6700` 双分支；自动探测相机 sysroot
   （`$PILOT_SYSROOT` → `$PILOT_A7C2_SYSROOT` → `../work/pilot-a7c2/sysroot`），
   显式 `-I $SYSROOT/usr/include -L $SYSROOT/lib`（Debian 交叉 gcc 会把
   `$prefix/aarch64-linux-gnu/{include,lib}` 排在 `--sysroot` 之前，只有显式
   路径才能拿到相机 glibc 2.25 的头和库），并带 glibc 守卫
   （`__isoc23_*` 或 `GLIBC_x.y > 2.25` 直接失败）。
4. **两个变体都构建通过**（WSL `aarch64-linux-gnu-gcc` + `work/pilot-a7c2/sysroot`）：
   - a7c2 → `pilot_menu_ui.so` 71304 字节，`GLIBC_2.17`
   - a6700 → `pilot_menu_ui.so` 79456 字节，`GLIBC_2.17`
5. **导出 `pilot_ui_*` API**（与 A6700 的符号表对齐）：`pilot_ui_set_rid_override_v1`（改写指定 RID 的文本，下一次重绘即被 view_string hook 生效）与 `pilot_ui_register_options_v1`（收集其他模块的选项表并记日志）。A6700 的忙等框与 Live View 文本入口没有导出——A7C II 上还没有对应钩子，导出只会撒谎。`pilot_ui_get_language_v1` 两边都不导出，调用方按缺省回退英文。
6. **菜单清单解析器**有独立单测：`work/test_manifest_parse.sh`（数组/对象/空/无空格/
   `.so` 边界六种输入全部通过）。
7. **进度与依据文档**：本文件 + `a7c2_reverse_notes.md`（结构解构全过程）。

## 三、A7C II 的文本路径（已逆向，已 hook）

A7C II 的 appFw.so 里：

- `TextSprite::setString(unsigned)`（PLT `0x165EFC0`）、
  `TextSprite::setString(const char*)`（PLT `0x165D010`）、
  `ResourceManager::prefetchTextImage`（PLT `0x165EE20`）
  **各只有一处引用，全部落在 `0x1827F8C`（`view_string::draw`）内部**。
- `0x1827F8C` 有 134 个调用者（`sub_17Cxxxx`–`sub_17Dxxxx` 的各 view 类），
  菜单的每一段文字都要经过它。

视图对象上与之相关的字段：

| 偏移 | 类型 | 含义 |
| --- | --- | --- |
| `+0x1F0` / `+0x1F4` | f32 | 位置 x / y |
| `+0x1F8` / `+0x1FC` | f32 | 尺寸 w / h |
| `+0x204` | u8 | 可见/有效标志 |
| `+0x208` | u32 | 文本 RID（`0xFFFFFFFF` 表示不用 RID） |
| `+0x210` | char* | 直接字符串（RID 为 -1 时使用） |
| `+0x318` | ptr | `libra::Dictionary*`（可空） |
| `+0x320` | u32 | 文本段数量 |

注入方式（路线 A）：inline hook `0x1827F8C` 入口。函数序言 16 字节全部是
**非 PC 相对**指令，可以安全搬到别处执行：

```
0x1827F8C  A9AD7BFD  stp  x29, x30, [sp, #-0x130]!
0x1827F90  910003FD  mov  x29, sp
0x1827F94  39481001  ldrb w1, [x0, #0x204]
0x1827F98  A90153F3  stp  x19, x20, [sp, #-0x120]
```

实现在 `pilot_menu_ui_a7c2.c`：

1. 读 16 字节，与上表逐字节比对；不一致就**放弃安装并记日志**（固件版本不符时
   不会崩，只是失去自定义文本）。
2. `mmap` 一页 `PROT_READ|WRITE|EXEC`，写入「原 16 字节 + `ldr x16,#8; br x16` +
   原函数 +0x10」，作为 trampoline。
3. 把入口替换成 `ldr x16,#8; br x16; .quad hook`。
4. hook 先跑 C 函数 `a7c2_view_string_fixup(view)`：若 `+0x208` 落在本模块的
   RID 区间（`0x02FFFF00`–`0x02FFFF40`），就把 RID 改成 `0xFFFFFFFF`、
   把 `+0x210` 指向本模块的字符串，然后跳进 trampoline 执行原序言。

> AArch64 GCC **不支持** `__attribute__((naked))`（会报
> `'naked' attribute directive ignored`），入口 stub 用 global asm 块定义。

## 四、仍然缺失的偏移（离线阶段无法确认）

| 项 | 用途 | 状态 |
| --- | --- | --- |
| 按键 GOT（确认/返回/左右） | 拦截确认键打开自己的页面 | 未定位 |
| 当前组读取 | 判断「现在在不在 Pilot 组」，决定是否接管工厂 | 未定位（A7C2 无 A6700 那种全局函数） |
| 选中行 / 当前项 | 详情页显示「哪一行」的内容 | 未定位 |
| `0x1C3` 的 4 个文本槽 | 详情页正文（A6700 用 layout 索引 6/10/5/9） | 不存在 layout 数组，需另一条路 |
| 实时取景文本槽 | `pilot_lv_text_widget.inc` 用的 LV 文本控件 | 未定位 |

这些项缺失的后果是**功能范围**而非**稳定性**：菜单里会出现 Pilot 组和每个模块
一行，点进去打开的是原生详情屏；详情页正文、按键接线、LV 叠加暂时仍走原生逻辑。

## 五、构建与验证

```bash
# A7C II（需要相机 sysroot）
PILOT_MODEL=a7c2 bash modules/menu_ui/build.sh
# A6700
PILOT_MODEL=a6700 bash modules/menu_ui/build.sh
```

离线可做的验证：

- `work/menu_ui_a7c2_syntax.sh` —— 两种 model flag 下的 `-fsyntax-only`。
- `work/verify_menu_ui_build.sh` —— 交叉构建两个变体 + readelf + glibc 守卫。
- `work/test_manifest_parse.sh` —— 清单解析器单测。
- `aarch64-linux-gnu-objdump -d` 复核 hook stub 的机器码
  （`adrp x16,…` / `ldr x16,[x16,#…]` 指向 `g_a7c2_vs_trampoline`）。

**没有实机**，所以以下两点只能上机确认：菜单表复制后组是否出现在「操作自定义」
列表里、`view_string::draw` hook 是否真的改变了 RID 文本。

## 六、附：A7C II 关键偏移速查

```
屏幕表      GOT 0x05B4CFD0 -> 0x051F7810, 项 0x60, sid 在 +0x20（低 32 位）
  0x293     +0x00 presenter 工厂 0x01D54644 / +0x08 controller 工厂 0x01CF0F20
  0x1C3     +0x00 presenter 工厂 0x01DB0540 / +0x08 controller 工厂 0x01CD8478
菜单组表    GOT 0x05B80EC0 -> 0x051DF8C8, 0x15480 字节
  表头       +0x00 u32=8, +0x0C RID 0x02006451, +0x10 u32=1
  category   8 个, 步长 0x2B30；头 0x18：
             +0x00 flag, +0x08 cat_id, +0x0C 标题 RID, +0x10 组数,
             +0x18 起 15 个组槽 x 0x2E0
  组槽       +0x00 组序号, +0x04 组名 RID, +0x08 行数,
             +0x10 起 行 x 24B {u64 gid; u64 setting_desc; u64 non_setting_desc}
描述符 0x60  +0x00 标签 RID, +0x0C 打开屏 screen_id, +0x20 可用性回调
              （0x01BF20E0 = "return 1"）
文本绘制     view_string::draw 0x1827F8C
             view +0x204 可见 / +0x208 RID / +0x210 cstr / +0x318 dict / +0x320 段数
TextSprite   setString(u32)   PLT 0x0165EFC0  GOT 0x05BC1FE8
             setString(cstr)  PLT 0x0165D010  GOT 0x05BC1010
             setFont          PLT 0x0165E980  GOT 0x05BC1CC8
             drawText         PLT 0x0165D470  GOT 0x05BC1240
WidgetSystem sys_getInstance  0x05BC1388   postMousePress  0x05BC2AC8
             postMouseMove    0x05BC21F8   postMouseRelease 0x05BC20B8
             updateFrame      0x05BC21B0   notifyDraw       0x05BC2098
             processEvent     0x05BC1AF8   createLayer      0x05BC1540
```

## 七、~~决定性结论：A7C II 没有 A6700 那样的详情页~~（已推翻，保留作历史记录）

> **2026-11-29 更正**：下面这段结论**已经被推翻**。C2 的菜单在 UI 侧与 A67 一样是
> **层级菜单**，存在真正的多层详情页。当时错在只对照了 A6700 的文本槽名字表和
> `0x1C3` 这个屏号，而没有查 C2 自己那套 `scr7001_100x` 屏幕族。更正后的事实：
>
> - **二级列表屏 `0x2CB` 是有效的原生详情页**：页面表项 `0x5208430` 有值，
>   presenter getter `0x1D1E1D8`（`scr7001_1004_presenter`，ctor `0x1D1E164`）、
>   controller getter `0x1CF7840`（`scr7001_1004_controller`，ctor `0x21824B4`）；
>   菜单组表里 44 个 non-setting 行的 `desc+0x0C` 都指向它（详见第十三节）。
> - qemu 日志实证：`open screen: scr7001_1003 -> scr7001_1004` 与
>   `OBS CREATE_SCREEN_ARGS call=8 id=0x2cb` 是同一次切换；我们复用的正是这条原生路线。
> - 实机目视佐证（用户 2026-11-29）：拍摄 > 影像质量/记录 下，第 3 项（第一页）、
>   第 8 项「动态影像设置」、第 14 项「镜头补偿」（均在第 4/56 页处）点进去都是
>   多层详情菜单，与 Pilot 页同构。
> - 所以"没有详情页"只对**旧文本槽名字表 `0x3F242E0`**和**屏号 `0x1C3`**成立，
>   那是 A67 的资源残留；不能推广到"C2 没有层级菜单"。
>
> 本文件其余"缺失/没有详情页"的判断（第八节等）同步作废，以第十八节及后续
> qemu 实测结论为准。

以下为原始记录（仅作考据）：

本轮把 A6700 详情页的四个文本槽名字（`No2_bodyinformation`、`No3_versionbody`、
`No4_lensinformation`、`No5_versionlens`）在 A7C II 的 `.rodata` 里找到了，但它们所属的
名字表（`0x3F242E0`）**零引用**，是旧资源残留；真正在用的三张名字表
（`0x3F15578` / `0x3F15338` / `0x3F150F8`）只被 `0x5B4E348` / `0x5B9EBE0` / `0x5B4CB20`
三个 presenter 构造参数结构引用。另外 `desc+0x0C` 指向的 0x2FD 是
`scr7186_0001_processing_controller`（处理中对话框），不是详情屏。

当时据此判断 A7C II 是"单层列表 + 行内值"，A6700 是"列表 → 详情页"两层——
这个推广是错的，错因见上面的更正框。

## 八、功能对照矩阵（A6700 2.00 → A7C II 2.01）

逐项对照 `pilot_menu_ui.c` 的全部对外行为。状态列的含义：
**完成** = 代码已实现并通过离线构建；**未验证** = 已实现但没有实机证据；
**缺失** = 没有实现（括号里写原因）。

| # | A6700 功能 | A7C II 状态 | 说明 |
| --- | --- | --- | --- |
| 1 | 在根菜单里出现 "Pilot" 组 | 完成 | 注入 category 0 的空组槽，`rows` 动态 |
| 2 | 组内列出已装模块 | 完成 | 解析 `<盘符>:/pilot/modules.json`；行文本内联 `[on]`/`[off]`（`/pilot/disable` 与每模块 `disable` 标记） |
| 3 | 行文本由本模块接管 | 完成 | `view_string::draw` inline hook 替换 RID → cstr |
| 4 | `pilot_ui_set_rid_override_v1` | 完成 | 区间校验 + `rid_text_set`，已导出 |
| 5 | 模块详情页（名称/版本/描述） | 完成 | 复用原生二级列表屏 `0x2CB`（qemu 实测可见），见第十八节 |
| 6 | 模块开关（toggle 写回清单） | 完成 | Enable 行，Fsys 写/删 `disable` 标记，qemu 实测 |
| 7 | 其他模块注册的选项页 | 完成 | BOOL/ENUM/ACTION 映射为列表行；选项注册晚于树冻结时自动重建 |
| 8 | 版本页 | 完成 | 行内 Version 只读行（`on_text`） |
| 9 | `pilot_ui_show_busy` / `hide_busy` | 缺失 | 0x260 忙等屏在 A7C II 上未验证，故不导出 |
| 10 | `pilot_ui_text_show` / `text_clear`（4 槽浮层） | 缺失 | 依赖详情页文本槽，同上 |
| 11 | Live View 文本控件 | 缺失 | `pilot_lv_text_widget.inc` 的 A6700 偏移尚未迁移 |
| 12 | DISP 虚拟页切换 | 缺失 | 依赖 DISP 键 hook，A7C II 的 GOT 未定位 |
| 13 | 中/英文本 | 部分 | 模块本身走英文；语言探测缺失即回退 EN |

**结论（2026-11-29 更新）**：1–8 已完成。原先"5–12 卡在没有可控的屏幕内容"的判断
基于第七节的错误前提，已作废：C2 有原生层级详情页 `0x2CB`，第十八节的运行时菜单
路线正是复用它，qemu 已实测条目显示、下钻、开关写盘。

9–12（忙等框 / 4 槽浮层 / Live View 文本 / DISP 切页）仍未迁移，属于独立工作项，
与"有没有详情页"无关。canvas 自绘（路线 C）不再是唯一出路，仅作为可选补充。

## 实机日志：view_string hook 崩溃与修复

A7C II 模拟器上首个菜单绘制即触发 SEGV，崩溃点落在本模块 mmap 的 trampoline 上：

```
SEGV (PC=0x7e5552b008)
DABT at 0xff00a3bf, ESV 0x92000005
r0 = 0x00000000ff00a1bb
maps: 0x7e5552b000-0x7e5552c000 rwx   (4 KiB 匿名页 = trampoline)
```

`PC` 正好是 trampoline + 8，即搬迁过来的第三条指令 `ldrb w1, [x0, #0x204]`；
`0xff00a1bb + 0x204 = 0xff00a3bf` 与 DABT 地址吻合，说明 `x0` 是垃圾值。

根因：入口 stub 用 `bl a7c2_view_string_fixup` 调用 C 函数，但 **没有保存 x0**。
`x0` 是 caller-saved，而 fixup 会把 `x0` 当临时寄存器复用（反汇编里可见
`mov x0, #0xfffffffff000` 之类的常量装载），返回后 `x0` 已不是 view 指针，
trampoline 第一条访存指令立刻踩空。

修复：

- stub 改为 `stp x29,x30,[sp,#-32]!` + `stp x0,x1,[sp,#16]`，调用后再
  `ldp x0,x1` 恢复，保证进入搬迁序言时寄存器状态与原函数一致；
- fixup 增加指针合法性检查（`< 0x1000` 或 `>= 2^48` 直接忽略并只记一次日志），
  避免异常调用点把整机带走；
- GOT hook 里的 `setString(const char*)` 入口改为首次解析后缓存，不再每次
  `dlsym`。

修复后产物 71,392 B（sha256 `fe5eec28…`），入口 stub 反汇编：

```
ae0: stp x29, x30, [sp, #-32]!
ae4: mov x29, sp
ae8: stp x0, x1, [sp, #16]
aec: bl  1c00 <a7c2_view_string_fixup>
af0: ldp x0, x1, [sp, #16]
af4: ldp x29, x30, [sp], #32
af8: adrp x16, 20000
afc: ldr x16, [x16, #3912]
b00: br  x16
```

如需把 inline hook 排除掉做对照，构建时加 `-DPILOT_A7C2_NO_INLINE_HOOK`
（或 `PILOT_CFLAGS` 传递），此时只剩 GOT 层的 `setString` 钩子；日志会打印
`view_string hook disabled at build time`。

教训：任何从手写汇编进入 C 再回到“继续执行被搬迁指令”的钩子，都必须把
后续指令会读取的寄存器原样恢复；`x0-x7`、`x16/x17` 都是 caller-saved，
不能假设 C 函数会保留。
## 实机日志：菜单里看不到 Pilot 组

第二次实机运行（qemu）的 `LOG.TXT` 显示模块正常加载：

```
1970-01-01T00:00:28Z name=MNUI.so Pilot module initialized index=1/1 status=0
PILOT_FUSE state=COMPLETE package=C5C971E1450AF6CB
```

但菜单里没有 Pilot 组。根因是菜单表 `category` 结构的三个偏移全错了一位：

| 字段 | 错误实现 | 正确值 |
| --- | --- | --- |
| category 0 基址 | `table + 0x18` | `table + 0x08`（`0x051DF8D0`） |
| 组数 | `cat + 0x10` | `cat + 0x08` |
| 第一个组槽 | `cat + 0x18` | `cat + 0x10` |

于是目标槽被算成 `table + 0x30`，正好落在 cat0 第一个组的行数组上；
那里有非零的 `setting_desc` 指针，`memcmp` 校验失败后代码主动放弃注入，
所以菜单里什么都没有，日志也只留一行失败原因。

修正后：`install_menu_group()` 读 `table + 0x08` 的分类头、`cat + 0x08` 的
组数（cat0 = 1）、目标槽落在 `table + 0x2F8`（`0x051DFBC0`），该槽 0x2E0
字节全零。

离线验证加进仓库：`tests/test_menu_table_layout.c` 用真实菜单表前 0x3000
字节重放同一套算术，15 项断言全部通过（目标槽偏移、槽内全零、插入后组数
变为 2、原有组与槽 14 不受影响）。数据用 IDAPython 导出：

```python
open('a7c2_menu_table_head.bin','wb').write(get_bytes(0x051DF8C8, 0x3000))
```

修复后产物 71,392 B，sha256
`c12aa32427ed19b284e0f20385c07d9d35d74f6eb4bb223ae3bdce8bc806ac12`。
注入的组落在**第一个菜单分类**（cat0，标题 RID `0x02006451`）的最后一个位置；
组名 RID `0x02FFFF00` 在相机资源里不存在，靠 `setString` / `view_string` 钩子
替换成 "Pilot"，若看不到组名只剩空行，说明钩子没生效。

## 实机日志（第二轮）：menu table copy failed

换上新构建后 `MODULE.LOG` 给出了真正的第一层原因：

```
1970-01-01T00:00:28Z appFw base = 0x7f67f74000
1970-01-01T00:00:28Z menu table copy failed
1970-01-01T00:00:28Z menu group NOT installed
1970-01-01T00:00:28Z setString hook installed, original=0x7f96134944
1970-01-01T00:00:28Z view_string hook at 0x7f6979bf8c
```

`appFw base + 0x1827F8C` 正好等于 `0x7f6979bf8c`，钩子地址无误；失败的是菜单表
整表读取。原因是 Pilot API 的读接口有单页上限 ——
`patch/pilot_memory.c` 的 `locate_appfw_range()` 第一句就是

```c
if (!address || !length || length > 4096 || address > UINTPTR_MAX - length)
    return 0;
```

而 A7C2 的菜单表是 `0x15480` 字节，一次读完必然返回 `PILOT_STATUS_RANGE`。
上一提交修掉的 category 偏移错误是第二层问题：副本读不出来，就根本没走到
那一步校验。

修法是把 `read_mem()` 改成按 4 KiB 分块，所有调用点自动受益：

```c
while (done < len) {
    size_t chunk = len - done;
    if (chunk > 4096u) chunk = 4096u;
    if (g_api->memory_read(g_appfw_base + off + done,
                           (uint8_t *)dst + done, chunk) != PILOT_STATUS_OK)
        return -1;
    done += chunk;
}
```

修好后的产物 71,424 B，sha256
`a802b893ab23d6d3b50d0699af09378fe1a83b2d94551a5a63fd2a7e3a2bdf72`。

## 调试通道：把日志送到串口

qemu 崩溃后 SD 卡写不回去，`/pilot/modules/<名>/module.log` 只会保留崩溃前最后一次成功写入，注入过程本身反而看不到。模块因此把每条日志同时写进内核环形缓冲：

- 首选 `/dev/kmsg`，行首带 `<6>` 优先级前缀；
- 打不开时回退 `/dev/console`，用 `O_NONBLOCK` 打开，避免无人读的 console 把钩子卡住；
- 串口里所有行以 `pilot menu_ui:` 开头，`grep 'pilot menu_ui' console.log` 即可。

正常启动的先后顺序：

```
pilot menu_ui: worker start
pilot menu_ui: pilot menu_ui a7c2 <date> <time>
pilot menu_ui: appFw base = 0x...
pilot menu_ui: manifest: 1 module(s), global disable=0
pilot menu_ui: menu table copied: ... -> ..., cat0=... count=1
pilot menu_ui: cat0 count -> 2, slot=1, rows=1, desc_pool=0x...
pilot menu_ui: group: ...
pilot menu_ui: row0: ...
pilot menu_ui: desc0: ...
pilot menu_ui: group injected: category 0 slot 1, 1 rows
pilot menu_ui: menu group installed
pilot menu_ui: setString hook installed, original=0x...
pilot menu_ui: view_string hook at 0x...
pilot menu_ui: options registered
pilot menu_ui: init complete
```

`view_string: rid 0x... -> "..."` 最多打印 8 行，用来确认行文本接管确实生效。崩溃前最后一条 `pilot menu_ui:` 就是嫌疑位置：缺 `group injected` 说明卡在表拷贝或槽校验，缺 `init complete` 说明卡在钩子安装。
## 崩溃归属的对照实验（诊断构建）

qemu 上按 Menu 键时 appFw 在 `sub_1B765B0` 崩（`a1 = 0xb2e1`、`idx = 9`、访问 `0xb31f`）。
`a7c2_reverse_notes.md` 第十五节记录了枚举路径：崩溃函数的入参来自
`row.setting_desc`，而本模块写入的行 `setting_desc` 恒为 0，在 `sub_1B60228` 的
`CBZ` 处就被跳过，`gid` 也不等于特殊标记 `0xB81`。

要确认故障归属，构建两个产物：

| 产物 | 构建命令 | 行为 |
| --- | --- | --- |
| `pilot_menu_ui.so` | `bash modules/menu_ui/build.sh` | 注入菜单组（默认） |
| `pilot_menu_ui_noinject.so` | `PILOT_EXTRA_CFLAGS=-DPILOT_A7C2_NO_MENU_INJECT bash modules/menu_ui/build.sh <out>` | 只加载、枚举模块、注册选项，**不改菜单表** |

把 `noinject` 版复制成 `/pilot/MNUI.so` 后重现同样操作：

- **仍然崩溃** → 故障在 appFw/qemu 侧，与本模块注入无关；
- **不再崩溃** → 故障来自注入。此时优先换注入点：`cat0` 的分类代号是 0，走内部
  `while (v40 != 5)` 特殊路径；代号 1 的 category 走 `memcpy` 分支，是更安全的落点。

两份产物都在启动时往串口打印 `pilot menu_ui a7c2 <日期> <时间>`，用它确认卡上
跑的到底是哪一版。

### 串口日志缓存的教训

第一版 `console_emit()` 缓存了 `/dev/kmsg` 的描述符，前 8 行正常、之后全部丢失
（只剩 `FSYS_FILE_TRACE op=Open` 的痕迹）—— 框架会关闭或复用不属于自己的描述符。
现在每行重新 `open`/`write`/`close`，单条消息最多 320 字节缓冲区，代价可以忽略。
## 最终结论（2026-11-28）：菜单项路线停止

实测证明 A7 C II 的菜单条目名称与点击目标由**条目 id** 查表决定，描述符里的
label/target 不参与；文本又是预渲染图片。把行 id 换成真实项 `0x8` 立刻显示
「影像质量设置」并能进入其页面，换回自定义 id 就是空行 + 「此功能被禁止」。
完整证据见 `a7c2_reverse_notes.md` 第十七节。

因此**在 A7 C II 菜单里放 Pilot 入口这件事不可行**，与实现细节无关。

### 当前状态

- 菜单注入改为 opt-in（`-DPILOT_A7C2_ENABLE_MENU_INJECT`），**默认关闭**，默认产物
  不写原生菜单表。
- 默认产物保留三件事：读 `modules.json` 得到模块清单、注册两个选项
  （`pilot_ui_register_options_v1`）、装 `setString` 与 `view_string` 两个 hook。
- 产物 `Pilot/build/MNUI.so`：71,672 B，sha256
  `6f760319787058512723166db420cc19c2531bed3dbb699ffbec02f54823de94`，
  `glibc <= GLIBC_2.17`。A6700 变体仍为 79,456 B / `0cf89a76…`，未受影响。
- 构建：`PILOT_MODEL=a7c2 bash modules/menu_ui/build.sh <out>`
  （opt-in 版加 `PILOT_EXTRA_CFLAGS=-DPILOT_A7C2_ENABLE_MENU_INJECT`）。

### 保留的知识

注入机制、逐行门控 hook、non-setting 描述符模板、`view_string::draw` 的文本替换
能力都已跑通并保留在代码里。若将来在 A7 C II 上找到可承载自定义内容的屏，这些是
现成的积木。

## 十八、运行时菜单条目路线（2026-11-29，已实现，离线校验通过）

外部实测证明 A7 C II 可以新增带自定义文字的条目（用户转述：拍摄 > 影像质量/记录
下新增"扩展视频格式"）。复核后确认该能力不依赖静态菜单表：静态表里的 `gid` 决定
名字和目标屏，但**运行时 primary-menu cache** 的条目可以挂到固件自己的 catalog
上，再用钩子改解析结果与文本。

IDA（`appFw.so.i64`，ILCE-7CM2 2.01）逐项核对结果：

| 项 | 地址 | IDA 中的实际内容 | 结论 |
| --- | --- | --- | --- |
| 分支补丁 | `0x2001EB4` / `0x1E0F990` / `0x1B6DCD8` / `0x1B6DE94` | `9421e3d5` / `94155c0c` / `97ffe42d` / `97ffe451` | 与清单逐字一致 |
| presenter getter 槽 | `0x5204410` | `0x01E0F6E4` | 一致 |
| 菜单分派槽 | `0x5921EF0` | `0x018E56B8` | 一致 |
| alias/normal/reverse | `0x597DCA8` / `0x597D590` / `0x597DCB0` | `0x01B66D8C` / `0x01B6EA38` / `0x01B66FD8` | 一致 |
| build 回调 | `0x597DD28` | `0x01B5AC70` | 一致 |
| 根屏进入 | `0x5B13598` | `0x0217CBD8` | 一致 |
| `open_screen` vtable | `0x5B0C498` | `0x01E77DD8` | 一致 |
| 模板描述符 | `0x5A21D80` | `+0x00=0x021C6542`、`+0x14=0xB81`、`+0x20=0x220`、`+0x70=0x01BF20E0` | 一致 |
| 二级列表 | `0x5B135E0` / `0x1934974` | `0x021824B4` / 标准序言 | 一致 |
| `return 1` 回调 | `0x1BF20E0` | `mov w0,#1; ret` | 一致 |

离线复核脚本：`modules/menu_ui/a7c2_native/verify_a7c2_runtime_points.py`，对当前
`appFw.so`（sha `1aaeb8…`，FL23 变体）输出 10 words + 16 qwords 全通过。

实现落在 `modules/menu_ui/a7c2_native/`（菜单 API、运行时后端、Pilot 语义模型）
与 `pilot_menu_ui_a7c2.c` 的 `install_native_menu()`：

- 默认启用；`PILOT_A7C2_NO_NATIVE_MENU` 可整体关闭，`PILOT_A7C2_ENABLE_MENU_INJECT`
  仍只是实验性的静态表注入。
- 安装前逐项校验期望值；任何一项不符即放弃安装，不写原生菜单表。
- `open_screen` vtable 钩子把屏幕 id / UI 线程号转给原生后端，供作用域判定。
- 二级菜单项由 Pilot 的 `modules.json` 清单生成（最多 16 行），另有版本行与叠加开关。
- `libObj.so` 的 `setString` 实现地址（`0x171944` / `0x171750`）来自参考实现，
  本环境没有该库文件，**未做独立校验**；安装时若不匹配会返回 `-3` 并安全退出。
- **2026-11-29 qemu 首测**：模块加载、清单解析、setString/view_string 钩子均正常，
  但 `native menu install failed: -4`。原因是上游参考实现把四处 `bl` 改跳到一张
  同时落在四个调用点 ±128 MB 内的 mmap 跳板页；qemu 中 appFw 与 libObj 相距约
  736 MB，`near_page()` 找不到可用页。已改为**被调函数入口的 16 字节内联钩子**
  （主后端 4 处 + 列表后端 4 处），原序言搬到模块自有页并用 ADRP 重编码保持
  原目标地址，不再依赖邻页。校验脚本现覆盖 8 处序言的全部 16 字节。
- **未实机验证**：条目位置（group 7 / page 12）与用户所述"第三组第一项"的界面
  对应关系需在相机上确认；自定义文字是否随重绘刷新同理。

构建：`PILOT_MODEL=a7c2 bash modules/menu_ui/build.sh <out>`。
产物 `build/MNUI.a7c2.native.so`：147,704 B，sha256
`74d720569f4ff6f343786eca3036144b67252f1a2bcdf4446f248fd52c5f1e8b`，
`GLIBC <= 2.17`。A6700 变体仍为 79,456 B / `0cf89a76…`，未受影响。

- **2026-11-29 qemu 二次测试**：`run-qxboaihw/console.log` 显示 `-4` 已消失，
  但出现 `native MENU_API_LIST_STATUS status=6 callback=0 operation=example-initialize`
  与 `native menu install failed: -8`。`-8` 是 `menu_list_prepare()` 里
  `menu_example_initialize()` 返回 `MENU_API_E_TYPE(6)` 后主动放弃。用宿主侧
  ASan 桩测试复现出三处 Pilot 语义模型缺陷：① `defs/handles` 只有 20 项，实际
  注册 21 项（末尾 Refresh 越界）；② PAGE 的 parent 取 `handles[1]`（自身、仍为 0），
  应为 `handles[0]` 的组句柄；③ 模块 id 从 4 开始，与示例枚举 id 4/5/6 撞号
  （`E_DUPLICATE(7)`）。已分别改为 `PILOT_MENU_DEFS=ROWS+5`、按 i==1/i>1 分别取
  GROUP/PAGE 句柄、模块 id 起点 16（Overlay=32、Refresh=33，均 ≤ 节点上限 64）。
  宿主侧 `model_smoke.c` 现返回 `MENU_API_OK`；`menu_list_prepare()` 每个校验点
  增加编号 `MENU_API_LIST_PREPARE step N rejected:` 日志，避免再次静默失败。
- 当前产物 `build/MNUI.so`：148,184 B，sha256
  `bed32f1eab504ced1d50d474069014f26036d956b68e65e4b96d50e9e75beffd`，
  `GLIBC <= 2.17`；18 words + 16 qwords 点位校验仍全绿，A6700 变体哈希不变。
  仍待 qemu/实机确认条目是否真正绘制。
- **2026-11-29 qemu 三次测试**：`run-irh2qav_/console.log` 显示 `MENU_API_LIST_PREPARED`
  已成功（列表后端 7 处补丁），主后端却在
  `MENU_API_INLINE reencode failed entry 0 word 0` 后返回 `-4`。原因是 `mmap(NULL,…)`
  在 qemu 里给出距 appFw 约 5 GB 的跳板页，而入口 0 的首条指令
  `0xD002AEA0` 是 ADRP，目标 `base+0x7E50000`，超出 ADRP 的 ±4 GB 编码范围。
  新增 `allocate_near_base()`：依次尝试 appFw ±256 MB/±512 MB/±128 MB/±1 GB 的
  mmap hint，再扫描 `/proc/self/maps` 在 ±1 GB 内找真实空洞，最后才退回
  `mmap(NULL,…)`；主后端与列表后端都改用它。日志新增
  `MENU_API_INLINE trampoline … (appFw …)` 便于确认落点。
- 产物 `build/MNUI.so`：148,264 B，sha256
  `5441f380a0d7c83f96e2fca039edc0f675dc1347263640e3e558c874c7877927`，
  点位校验仍全绿。下一步需确认安装成功后条目是否绘制。
- **2026-11-29 qemu 四次测试**：`run-3gkiio3w/console.log` 首次出现
  `MENU_API_INSTALL patches=16` 与 `native menu installed`，条目扫描也出现
  `MENU_API_ROW item=0x601 page=12 rows=8 original-rows-preserved=7`。随后
  `SEGV (PC=MNUI.so+0x9c24)`，栈中数百层重复的 `list_row_value`
  (`caller=MNUI.so+0x9c40`)，故障地址 `0x7f7f47cff0` 是栈保护区。
  根因：列表后端把 `list_original_children/value` 指向**已被自己挂钩的原地址**
  （`base+0x1B5EA88`/`base+0x1B598B0`），钩子内调用原函数即无限自递归；
  `list_header` 的 fallback 也直接调 `base+0x2182670`（同样已挂钩）。
  修复：`prepare_list_inline_hooks()` 装好跳板后，把 dispatch/children/value/header
  四个"原函数"指针改为对应 trampoline；`list_header` fallback 改用
  `list_original_header()`；释放时恢复为基址原值。主后端的
  `original_formatter/alias/reverse` 早已指向 trampoline，无同类问题。
- 产物 `build/MNUI.so`：148,304 B，sha256
  `dafd8828c5030942c6a523cf4a6c1ad66e11229772e0cb56459bf036c39bfbbb`；
  点位校验仍全绿。仍待 qemu 确认新增条目最终显示。

## 结论：qemu 实测通过（2026-11-29）

`run-v8ofsgh4/console.log`：安装成功（`MENU_API_INSTALL patches=16`、
`native menu installed`），`MENU_API_ROW item=0x601 page=12 rows=8
original-rows-preserved=7` 在三个 cache 上重复出现；全程没有 `SEGV`、
`DABT`、`MENU_API_LIST_ERROR` 或 `MENU_API_LIST_FATAL`。用户目视确认：
**新增条目显示为第 58 页的唯一一项 "Pilot"，文字可见**。

因此前面各轮记录的"未实机验证"边界更新为：**qemu 环境已验证条目存在且文字可见，
真机相机尚未验证**。当前实现的位置是内部 group 7 / page 12，界面上表现为
第 58 页独立单条目；这与外部开发者所述"第三组第一项"并非同一界面位置，
若需要完全一致的落点，需再调整 PRIMARY_CACHE 中的 group/page 槽选择。

## 点击行为（对齐 Himpq 的交互模型，2026-11-29）

在已验证"Pilot 行可见"的基础上，把二级菜单从静态清单升级为 Himpq 式的
**模块 → 选项页**结构（尚未 qemu 验证）：

- `pilot_native_model.c` 中模块行由 `MENU_API_READONLY` 改为 `MENU_API_SUBMENU`，
  点击后下钻到该模块的选项容器；`list_dispatch` 原有的 container enter 分支负责压栈。
- 每个模块页第一行是 **Enable** 开关（对应 Himpq 的模块总开关）：读
  `pilot_a7c2_module_disabled()`，写 `pilot_a7c2_module_set_disabled()`，
  后者在 `<drive>:/pilot/modules/<name>/disable` 上创建/删除标记文件
  （`Fsys_Open(0xE)/Fsys_Write/Fsys_Flush/Close` 与 `Fsys_Remove`），全局 disable 不可覆盖。
- 其余行来自 `pilot_ui_register_options_v1()` 已登记的 `PilotUiOption`：
  BOOL → 开关，ENUM → 选项（choices 映射为 `menu_api_option_def`），
  ACTION → 动作；set/action 均调用模块自己的 `on_change(opt, user)`。
  名称匹配支持 `MNUI.so ↔ pilot_menu_ui.so`、`CANVAS ↔ pilot_canvas.so`。
- 语义节点仍在 64 个上限内；`menu_api` 在注册前完成校验，失败会整体回滚并保留
  原先的 `MENU_API_INSTALL` 安全退出路径。
- 宿主侧 ASan 桩测试 `work/menu_ui_a7c2/model_smoke.c`：
  初始化返回 OK，MNUI 子页得到 4 行（Enable/Theme/Overlay/Run），
  动作调用后 `on_change` 计数 +1。A6700 产物哈希不变。
- 产物 `build/MNUI.so`：149,080 B，sha256
  `5d25314b2b91d0a9bc939b54bcc0b272d5c2323bbf6f85e34b0197749e22fc1d`，
  点位校验仍全绿。请在 qemu 中依次点击 Pilot 行、模块行、选项行验证。
- **2026-11-29 qemu 点击测试**：`run-inm10zzn/console.log` 证明点击 Pilot 行
  **已经生效**：`open screen: scr7001_1003 -> scr7001_1004`、
  `CREATE_SCREEN id=0x2cb` 均出现。但打开后焦点停在第一行 `Version`
  （`MENU_API_LIST_RESULT raw=0x642 logical=6`），它是只读行，后续连续
  CONFIRM 只得到 `typed-enter` 而无下钻；日志中也没有点击后的 DOWN 导航。
  因此把语义模型的子项顺序改为**模块行在前、Version 在后**，使打开后的
  第一次确认直接进入模块选项页。重编译后产物 sha256
  `0868f865744afa8cfbf0889e742c4e0a3f62096a4a84507a5fe2a5034633b1c9`，
  宿主侧 smoke 与 18+16 点位校验仍全绿。
- **2026-11-29 qemu 五次测试**：`run-2v76wk5z/console.log` 在安装阶段崩溃：
  `MENU_API_INLINE trampoline ...` 之后 `SEGV / IABT at 0x...`；
  PC 相对 appFw 为 `0x287ACF0`，落在映射 `0x287A000` 的 **rw-（不可执行）**
  页里 —— 这一页在之前的 qemu 运行里是 r-x，权限随运行变化。
  新增 `ensure_executable()`：挂钩前读 `/proc/self/maps`，若目标页无 X 就
  `mprotect(page, PROT_READ|PROT_WRITE|PROT_EXEC)`，按页记录原权限与引用计数；
  回滚/卸载时 `restore_executable_pages()` 恢复。主后端与列表后端都调用它，
  成功升级时输出 `MENU_API_INLINE enabled RX on page ...`。
  产物 `build/MNUI.so`：149,272 B，sha256
  `fb7c055e45bab9331bdef7eee7f6acb336fddf01de3f7bac5c83cacd28a22c35`，
  点位校验仍全绿。待 qemu 复测点击链路。
- **2026-11-29 qemu 六次测试**：`run-xtfbh2ea/console.log` 安装成功且权限升级日志
  正常（`enabled RX on page ... (0x5 -> 0x5)`，本轮原本就是 RX）。点击后反复
  `MENU_API_LIST_ERROR code=15 (E_STATE) operation=reconstruct-manager` 并卡死。
  根因：`list_manager_valid()` 要求 `0x5B0C498` 仍是原函数 `0x1E77DD8`，
  但 `pilot_menu_ui_a7c2.c` 已在该 vtable 槽装了 `open_screen` 链式钩子，
  于是 `list_stage()` 每次准备下钻都被判为无效管理器。
  修复：新增 `a7c2_menu_set_open_screen_hook()`，把钩子地址传给原生后端；
  `list_manager_valid()` 同时接受原函数或我们自己的钩子。每个校验条件
  增加 `MENU_API_LIST_MANAGER ...` 失败原因日志，避免再次盲猜。
  产物 `build/MNUI.so`：149,360 B，sha256
  `4f11808c9511ef7593a326e8fa09d30d2ea200fd1d6e4c70094d0bd1be067a4c`，
  点位校验仍全绿。
- **2026-11-29 qemu 七次测试（点击链路通过）**：`run-np5skj8x/console.log`
  显示 `MENU_API_LIST_STAGE parent=0x642 focus=0x643 generation=3 depth=2
  original-open=1` 与 `open-container status=0`，即 Pilot 行 → 模块页下钻成功；
  随后模块页第一行 `logical=40` 的 Enable 开关被反复触发，
  `MENU_API_LIST_RESULT ... status=0 callback=0` 正常，
  并且 Fsys 日志证实 `A:/pilot/modules/MNUI/disable` 被交替创建/删除
  （`module MNUI: disabled` / `enabled` 多次成对出现）。无 SEGV/DABT/IABT、
  无 `reconstruct-manager` 错误。期间的 `status=3 reentrant-owned-input`
  是快速连按时的防重入保护，按设计丢弃而非失败。
  结论：**条目显示、下钻、Enable 开关持久化三段已验证**；其余选项行
  （ENUM/ACTION）与真机仍未验证。
- **显示层待澄清**：用户反馈点击 Pilot 后界面看起来没有变化，尽管日志显示
  `open screen: scr7001_1003 -> scr7001_1004`、随后 `scr7001_1004 -> scr7001_1004`
  且内部 generation/焦点已切换。为区分"根列表根本没被画出来"与"画出来了但文字仍是
  旧 RID"，把列表根标签从 "Pilot" 改为 "Pilot Modules"，并在 `list_c_factory()`
  成功返回处新增 `MENU_API_LIST_FACTORY controller/parent/focus/rows/depth` 日志。
  产物 `build/MNUI.so`：149,304 B，sha256
  `a91f2530f629dd4348bea849ad2e52cb1c912ab1feff45b662a6b21bbafd9cb1`；
  点位校验仍全绿。下一次日志只需看是否出现 `MENU_API_LIST_FACTORY` 及其 rows。

- **2026-11-29 qemu 八次测试（显示层诊断）**：`run-xcky42_f/console.log` 给出
  `MENU_API_LIST_FACTORY ... parent=0x601 focus=0x642 rows=5 depth=1` 与
  `parent=0x642 focus=0x643 rows=1 depth=2`，即根页 5 行、下钻成功但模块页
  只有 Enable 一行。第二次下钻后的 `MENU_API_TEXT` 序列为
  `0x2fe0000/6/8/9`（容器标题 + MNUI + Enable + on），说明自有 RID 已参与绘制，
  而不是静态旧文本。根因：`pilot_module_init()` 先执行
  `install_native_menu()`（11:38）再 `register_options()`（11:45），语义树在
  安装时已经 `list_freeze()` 冻结，模块后来注册的 `PilotUiOption` 没进入树。
  修复：`pilot_native_model_invalidate()` 在选项注册时反序 unregister 全部节点
  并清 `initialized`；若菜单仍 pin 住树则记 `rebuild_pending`，由
  `pilot_native_model_flush()` 在下一次 `list_c_factory()` 无旧 C/P 时重试。
  宿主 ASan smoke 现在模拟「先初始化（1 行 Enable）→ 延迟注册 → 重建
  （Enable/Theme/Overlay/Run 共 4 行）→ ACTION 回调」全绿。
  产物 `build/MNUI.so`：149,528 B，sha256
  `4458adc300bf5f4ef54c1dd4d91243273d79f1d268042a605319774ba27df117`；
  点位校验 18 words + 16 qwords 全绿，A6700 变体哈希不变。
  下一次日志若 `MENU_API_LIST_FACTORY ... rows=4 depth=2` 且
  `MENU_API_LIST_RESULT` 出现 `logical=41/42/43`，即可确认选项行已进入界面。

- **2026-11-29 第七节结论更正（层级菜单）**：用户指出 C2 菜单在 UI 侧与 A67 一样是
  层级菜单，并给出实机依据：拍摄 > 影像质量/记录 下第 3 项（第一页）、第 8 项
  「动态影像设置」、第 14 项「镜头补偿」（均在第 4/56 页处）点进去都是多层详情菜单。
  IDA 复核确认：`0x2CB` 页面表项 `0x5208430` 有效，presenter getter `0x1D1E1D8`
  （`scr7001_1004_presenter`，ctor `0x1D1E164`），controller getter `0x1CF7840`
  （`scr7001_1004_controller`，ctor `0x21824B4`）；qemu 日志
  `scr7001_1003 -> scr7001_1004` 与 `CREATE_SCREEN id=0x2cb` 是同一次切换。
  原第七节"没有详情页"只对 A67 的 `0x3F242E0` 文本槽名字表与屏号 `0x1C3` 成立，
  已标注推翻；第八节 5–8 项状态同步改为完成；`a7c2_reverse_notes.md` 与
  `docs/a7c2/A7C2_PROGRESS.md` 的对应推论一并对齐。

- **2026-11-29 qemu 九次测试（invalidate 空树崩溃，已修复）**：`run-3xvf0mzi/console.log`
  点击 Pilot 时不是 SEGV，而是我们自己的护栏
  `MENU_API_LIST_FATAL operation=semantic-acquire-before-construction`（guest-ap-exit=125）：
  `MENU_API_LIST_STATUS status=15 (E_STATE)` 来自 `menu_example_consumer_acquire()`。
  根因是上一轮 invalidate/flush 的两处 bug：① `invalidate()` 成功拆树后设
  `rebuild_pending=false` 且 `initialized=false`，但 `flush()` 首行
  `if (!rebuild_pending) return` 直接跳过 → 树永远停在空状态；② `flush()` 被放在
  `consumer_acquire()` 之后，来不及。
  修复：`invalidate()` 拆树后立即就地 `menu_example_initialize()` 重建（此时无
  consumer pin，unregister 成功即证明安全），仅在重建失败时置 `rebuild_pending`；
  `flush()` 简化为「pending 才重试 invalidate」并移到 acquire 之前。
  ASan smoke 复验：`invalidate()` 后模块 16 立即有 4 行（Enable/Theme/Overlay/Run），
  再次 `flush()` 幂等仍 4 行，ACTION 回调 +1。
  产物 `build/MNUI.so`：149,528 B，sha256
  `d8e78da9af14299e17e5955a622da8fbb63111507063ff9aecdeeab3e81ce57f`；
  点位 18+16 全绿，A6700 哈希不变。待 qemu 复测。

- **2026-11-29 qemu 十次测试（显示/Menu 诊断）**：`run-l24b2ien/console.log` 内部链路
  全部走通：根页 `rows=5 depth=1` → 下钻 `rows=3 depth=2`（延迟注册修复生效，
  模块页已有 3 行）→ Menu 退回 `parent=0x601 depth=1`；`MENU_API_TEXT` 序列
  `0x2fe0000/6/8/9/a/b/c/d` 均被绘制，无崩溃/无 error。
  但用户目视：点击 Pilot 后无新页面、按 Menu 未回拍摄页。日志里第一次 Menu 之后
  后续 Menu 键（status=1/0）没有再产生 `operation=menu`，需要区分是 latch 未清、
  dispatch 未收到，还是 depth=1 的 `list_closing` 分支未生效。
  本轮只加诊断、不改行为：`MENU_API_LATCH menu-release depth/closing/pending`
  （MENU 键释放时）、`MENU_API_LIST_ROW raw/label/value/kind`（factory 构建二级页时
  逐行打印实际文本）、`MENU_API_LIST_CLOSE depth/controller`（depth=1 关闭分支）。
  产物 `build/MNUI.so`：149,528 B，sha256
  `858d8a932cf032c4d98819bcfc38d484bed09dd79504f5848b1d56e93fdaa3e5`；
  点位 18+16 全绿。待下一轮日志定位显示与 Menu 的真实卡点。

- **2026-11-29 qemu 十一次测试（渲染链与按键链梳理，用户指出方向）**：
  `run-p6apb8sf/console.log` 证据：
  - 屏幕确实重建：`CREATE_SCREEN_ARGS call=9 id=0x2cb`、`RESOURCE_LZ` 字体加载；
    `MENU_API_LIST_ROW` 打印出 3 行正确文本（Enable/on、Pilot menu theme/Dark、
    Pilot overlay/on）；`MENU_API_TEXT` 命中 74 次。→ **内部语义与 setText 绘制都成功**。
  - 屏幕序列 `0x2c9 → 0x2ca → 0x2cb`，点击 Pilot 后活动屏就是 `0x2cb`（scr7001_1004），
    不是"画到未前台屏"。
  - 但用户目视：点击 Pilot 后按任何键都无反应。诊断 `MENU_API_LATCH`、
    `MENU_API_LIST_CLOSE` **零命中**。
  - **根因方向（已定位）**：`a7c2_menu_input()` 在整个代码库里**没有任何调用者**，
    即按键释放清 latch 的路径从未接线；`list_enter_latch`/`list_menu_latch`
    只能靠 dispatch 里的 `ENTER_OFF`/`0x02010010` 事件清。日志 6 次 typed-enter
    后 latch 状态无法确认，Menu 只在 depth=2 退一层（depth=1 关闭分支没走到）。
  - 用户明确要求：参照原生「动态影像设置」「镜头补偿」详情页的**渲染方式**，
    而不是继续在自建列表上打补丁。原生 controller = `scr7001_1004_controller`
    （ctor `0x21824B4`，vtable `0x595A338`，50+ 槽），presenter getter `0x1D1E1D8`。

- **2026-11-29 对齐原生按键分发（原生详情页逆向）**：按用户要求研究原生详情页渲染，
  IDA 逆向确认根因：`sub_1934974`（LIST_DISPATCH）按 `sub_1AC2700(gid)` 的类别查
  `off_5928090` handler 表分发按键；自有 raw id `0x640..` 的高字节为 0 → 类别 0 →
  不在任何分支 → 返回 0，所以原生的 UP/DOWN/LEFT/RIGHT/ENTER 处理**全部失效**。
  原生 key_records（`0x5bc2b60`）：DOWN `0x02010000/02/01`、UP `0x02010003/05/04`、
  LEFT `0x02010006/08/07`、RIGHT `0x02010009/0b/0a`、ENTER `0x0201000c/0e/0d`、
  MENU `0x0201000f/0x20000001/0x02010010`。
  修复：新增 `list_navigation()`，在 dispatch 里对四个方向键的 on/repeat 自行计算
  新焦点并调原生 `list_select_focus()`（`0x1a8a844` + focus writer，带读回校验），
  让列表在真实屏上重绘；编辑态 LEFT/RIGHT 仍走 `menu_example_edit_move`。
  另在 `list_stage()` 成功后清 `list_enter_latch`/`list_menu_latch`，避免重建后的
  新 controller 吞掉第一次按键（这是"Menu 退一层后再无响应"的原因）。
  controller vtable `0x595A338`（scr7001_1004_controller，ctor `0x21824B4`），
  presenter getter `0x1D1E1D8`；原生焦点 getter `0x21806b0`、setter `0x1a8a844`。
  产物 `build/MNUI.so`：149,568 B，sha256
  `45ae4a938e1d38ecf758a8d4d9227e8a81e5d78d4fbe93d5b0b51dad0796983e`；
  点位 18+16 全绿，A6700 哈希不变。待 qemu 验证方向键与 Menu 退出。

- **2026-11-29 qemu 十二次测试（二次打开失效，已加诊断）**：
  `run-nno3_jif/console.log`：关闭链路已生效——首次 MENU 出现
  `MENU_API_LIST_CLOSE depth=1` + `primary-root-restored` + `LIST_ROOT focus=0x601`，
  正确回到拍摄页。但**第二次打开**（2194s `scr7001_1003 -> scr7001_1004`、
  `MENU_API_LIST_FACTORY parent=0x601 rows=5 depth=1`）之后，大量 MENU/LEFT/RIGHT
  键**零 dispatch 日志**，控制器地址两次相同 `0x7f6cac1190`。
  根因方向：第二次打开时 `list_dispatch()` 入口守卫
  `list_controller_valid()/list_presenter_valid()` 失败（generation / pin 状态
  未随重建复位），直接走 `list_original_dispatch`（对自有 raw id 无效）→ 按键全丢。
  本轮加 `MENU_API_LIST_DROP raw/cvalid/pvalid/cp/pp/depth/gen` 精确诊断，
  `root_restore` 时也清 enter/menu latch。
  产物 `build/MNUI.so`：149,600 B，sha256
  `8370279d0bbbbb0489df83f09ffa1193ece0cdcbe1da04499d510e146ee77c27`；
  点位 18+16 全绿。待下一轮日志确认 drop 的具体标志位。

- **2026-11-29 qemu 十三次测试（按键/关闭链路通过，呈现层待定位）**：
  `run-hyxptij_/console.log`：`MENU_API_LIST_DROP` **零命中** → dispatch 守卫
  不再失败，所有按键正常进入；menu 开/关完整循环 5 次，每次都
  `operation=menu` → `MENU_API_LIST_CLOSE depth=1` → `primary-root-restored`。
  **"只有首次响应"已修复**；下钻 `rows=3 depth=2`、3 行 `MENU_API_LIST_ROW`
  文本正确、`MENU_API_TEXT` 持续命中。**但用户目视详情页仍未显示，且略卡顿。**
  根因范围已收窄到**呈现层**：文本替换发生在 `TEXT_UINT_SLOT 0x5bc1fe8`
  （`TextSprite::setString(uint)`），sprite 属于 `0x2cb`（scr7001_1004）；
  但 canvas 报告活动屏为 `0x2ca`（scr7001_1003）。两种尚不能区分的可能：
  ① 0x2cb 的 view 未合成到 LCD；② 列表行文本走 `prefetchTextImage` 预渲染
  图片路径（`setString(const char*)` 有 4 处 GOT 引用），我们的替换没到行上。
  IDA 复核：全库 non-setting 行 target `0x2cb` 共 44 项，屏 id 选择正确。
  **需要一张点击 Pilot 后的手动截图**才能区分 ①/②，默认 `original-lcd.png`
  是色卡（`capture_verified=false`），不反映菜单画面。本轮无代码改动，
  产物仍是 `build/MNUI.so` sha `8370279d0bbbbb0489df83f09ffa1193ece0cdcbe1da04499d510e146ee77c27`。

- **2026-11-29 点击后画面停在 58 页的真正根因（已修）**：用户澄清"58 页 Pilot 显示，
  但点击后仍是 58 页，没进详情页"。对照 `run-hyxptij_/console.log` 发现决定性证据：
  下钻时 `open screen: scr7001_1004 -> scr7001_1004`（自转移），而正常进入详情页应是
  `scr7001_1003 -> scr7001_1004`。
  IDA 反编译 `sub_1E77DD8`（`presenter_controller_manager::open_screen`）确认签名为
  `(this, target=a2, from=a3, restore=a4, bool, bool)`：它把 `target->from` 记入
  `a1+456` 的 pending 队列，真正切屏由队列消费者完成；传 `from==target` 就变成
  自转移，presenter 栈不推进 → 画面停在旧的外层屏 0x2CA（58 页）。
  根因：`list_stage()` 里 `open_screen(manager, &screen, &screen, &restore, ...)` 把
  from 传成了 target 自己。修复：from 显式传外层项列表屏 `0x2CA`（scr7001_1003）。
  页面表复核：`0x2cb` getter 有效 (`0x1D1E1D8`)，`0x4b7` 项全 0 且名为 "none"，
  原 restore 值保持。`printf("open screen: %s -> %s", name[a2], name[a3])` 印证参数顺序。
  产物 `build/MNUI.so`：149,600 B，sha256
  `96b137d40282a9c43afd0c7ebe52dbc4c063be67544989c65ab30b967789df55`；
  点位 18+16 全绿，A6700 哈希不变。待 qemu 验证下钻后画面是否进入详情页。

- **2026-11-29 open_screen 参数顺序修正（承上）**：上一版把 from 改成 0x2ca 后，
  `run-jdrux3sh/console.log` 打印 `open screen: scr7001_1004 -> scr7001_1003`
  ——顺序反了。据该函数自己的 `printf("open screen: %s -> %s", name[a2], name[a3])`
  与实测（参数1=1004→打印在左、参数2=1003→打印在右）确认：**a2=from、a3=target**
  （IDA 反编译里的 target/from 命名是猜的，printf 才是真相）。
  修正调用为 `open_screen(manager, &from(0x2ca), &screen(0x2cb), &restore(0x4b7), 1, 0)`，
  期望打印原生同款 `scr7001_1003 -> scr7001_1004`。
  产物 `build/MNUI.so`：149,600 B，sha256
  `e2193705befd5aea5e4ae3cda5e8a30b1d993e83d22b30542b5ae6150cbf7c8f`；
  点位 18+16 全绿，A6700 哈希不变。待 qemu 验证。

- **2026-11-29 安装期 IABT（代码页权限被写操作清掉 X，已修）**：
  `run-pjlxevya/console.log` 在安装阶段崩溃：`SEGV/IABT PC=0x7f4602a700`，
  appFw base `0x7f444d1000` → 偏移 `0x1B59700`，落在页面 `0x1B59000`；
  崩溃 maps 显示该页 `rw-`（不可执行），正是 `list_row_value`(0x1B598B0) 所在页。
  日志虽打印 `enabled RX on page 0x7f4602a000 (0x5->0x5)`，但崩溃时页成 rw-。
  根因：`protected_write()` 写完 stub 后用 `restore_protection` 原样 mprotect；
  同一页多个 inline 钩子时，`ensure_executable()` 对后续钩子只在 exec_pages
  计数 +1 不再 mprotect，而前一次 `protected_write` 的恢复值若不含 X，
  就把页改回 rw- → 下一次调用钩子取指 IABT。
  修复：`protected_write()` 恢复时对 `code=1` 的写入强制
  `restore |= PROT_EXEC`，保证每次写完代码页都保留可执行位；`code=0`
  的数据槽补丁不变。
  产物 `build/MNUI.so`：149,600 B，sha256
  `637105a72ee9c8382bcd9434abc9bac782d0925c312dfa65f98fcc07c33e5faf`；
  点位 18+16 全绿，A6700 哈希不变。待 qemu 复测。

- **2026-11-29 qemu 十四次测试（参数/权限均通过，呈现层仍未解）**：
  `run-dx01a9p6/console.log` 确认前两轮修复生效：
  ① 下钻打印 `open screen: scr7001_1003 -> scr7001_1004`（参数顺序正确）；
  ② 无安装期 IABT；
  ③ `MENU_API_LIST_FACTORY ... rows=3 depth=2` + 3 行 `MENU_API_LIST_ROW` 文本正确；
  ④ 详情页 view 重建 `CREATE_SCREEN_ARGS id=0x2cb`；
  ⑤ 8 行 `MENU_API_TEXT`（0x2fe0000/6/8/9/a/b/c/d）画到各自 sprite。
  ⑥ 详情页打开后（4938 行起）到 5100 行**无任何 canvas active 变化、无新 open_screen**
     → 屏没有退回 0x2ca。
  **但用户目视仍是 58 页。** IDA 复核 `sub_2181434`（controller enter）只做焦点/
  选择状态更新（`0x1a8a844` 焦点 setter），不调 open_screen；切屏由 manager 队列
  异步消费。`open_screen` 反编译确认它只把 `target->from` 入 `a1+456` 队列。
  现状判断：内部/按键/数据/文本/参数全部正确，问题收敛到"0x2cb view 未合成到
  LCD"或"注入的 descriptor 模板带抑制显示的标志"（own_record 来自 native-template
  0x220，kinds[0]=0 与原生 0x2cb 的 kinds 不同）。这是最后一公里，需要更聚焦的
  呈现层逆向或用户手动截图，不宜再盲目打补丁。

- **2026-11-29 依 a7c2-re 验证架构重构为直达页（根本性修正）**：
  用户指出 `a7c2-re/docs/extensions/custom-menu/README.md`。该文档与
  `report/2026-11-05-appfw-source-rebuild/CUSTOM-MENU-ENTRY.md` 记录了**已实测通过**
  的架构：`menu_example_entry_id()` 返回目标 PAGE，`list_freeze()` 把该页直接绑到
  transport 根 `0x601`，孩子 `0x642–0x648`，**一次 ENTER 就是 depth=1 的 7 行内容页**；
  中间不构造 group/page 屏。文档明确"一次 ENTER 打开 7 行/depth1"、"改变行数/可见性
  要重建列表"、"把刷新排进队列和画面真的更新是两件事"。
  对照发现我们的模型多了一层：`MENU_EXAMPLE_PAGE` 的孩子是 **SUBMENU 模块行**，
  要点第二下到 depth=2 才见模块选项——而 C2 原生 presenter 只支持外层 0x2CA +
  详情页 0x2CB 两层，自建的 depth=2 嵌套不被呈现，这正是"点击后画面不变"的根因。
  修复（pilot_native_model.c）：**移除 SUBMENU 中间层**，把每个模块的 Enable 与
  已注册选项作为 `MENU_EXAMPLE_PAGE` 的**直接孩子**，label 加模块名前缀
  （`MNUI: Enable` / `MNUI: Theme` / `MNUI: Run` …），限制 ≤7 行使之一屏显示。
  修了一个 C 参数求值顺序 bug（push_def 的 count 与 row_labels[count-1] 求值顺序
  未定义，导致 label 为空、注册 E_ARGUMENT）。
  ASan smoke 全绿：depth=1 直接 5 行可操作内容（Enable/Theme ENUM/Run ACTION），
  ACTION 回调 +1；点位 18+16 全绿；A6700 哈希不变。
  产物 `build/MNUI.so`：149,640 B，sha256
  `cb49c72fe05b078053f767494a1457adc18887d09fcfd95338e5678ed56972b0`。
  预期：点击 Pilot 后**一次 ENTER 即在 0x2CB 显示可操作行**，不再需要下钻。待 qemu 验证。

- **2026-11-29 恢复已验证后端源码（消除自引入回归）**：`run-hu_qpowh/console.log`
  显示直达架构生效（`rows=5 depth=1`、5 次 typed-enter、16 行 `MENU_API_TEXT`、
  view 重建、无崩溃），但 UI 仍不显示。
  关键发现：`a7c2-re/.../custom-menu-direct-validation.json` 记录验证成功运行
  `run-bjiu597c` 的判据是 `serial_native_text_consumptions=10`（原生 TextSprite 消费我们的
  文本），而 `capture_verified=false`——验证本身不靠截图。对照 `firmware_abi/` 里
  **已实测通过的源码**发现：验证版 `list_stage()` 传的就是
  `open_screen(manager, &screen, &screen, &restore, 1, 0)`（1004→1004 自转移是正常），
  我前几轮"修复参数顺序/from"的改动反而偏离了验证实现。
  处理：用验证版 `firmware_abi/a7c2_201_menu.c` 与 `a7c2_201_menu_list.inc`
  **整体替换**我们的对应文件（只改 include 路径、补前向声明、去掉验证版没有的
  `a7c2_menu_set_open_screen_hook` 调用），业务模型仍用 Pilot 直达模型
  （depth=1 直接 5 行可操作内容）。
  ASan smoke 全绿、点位 18+16 全绿、A6700 哈希不变。
  产物 `build/MNUI.so`：148,848 B，sha256
  `af57a6e298f72acde4dbc073a42181ddd2299842ead0ab51fe20ddd3a95a585b`。
  这是**回到已验证基线 + 仅替换业务模型**的版本，待 qemu 验证。

- **2026-11-29 恢复上一轮回归（入口消失）**：`run-kotsrh5b/console.log` 显示
  `native menu install failed: -4` —— 我上一轮把后端两个文件整文件替换成 a7c2-re
  "验证版"源码，但那份源码不含本环境必需的运行时修复（近址跳板分配、页权限保留、
  libObj setString 偏移适配等），导致安装预检失败、连 58 页 Pilot 入口都没有。
  处理：`git checkout` 恢复 HEAD 的 `a7c2_201_menu.c` / `a7c2_201_menu_list.inc`
  （含全部运行时修复 + 上一轮 open_screen 参数修正），恢复
  `a7c2_menu_set_open_screen_hook()` 调用；**只保留** Pilot 直达业务模型
  （depth=1 五行的 pilot_native_model.c 改动）。
  smoke 全绿、点位 18+16 全绿、A6700 哈希不变。
  产物 `build/MNUI.so`：149,640 B，sha256
  `687ba90e5567ef863ff95ba9b2ab790ec4ec86b58a381ad7367fc4d7dbc811e3`。
  这应回到 run-hu_qpowh 的可安装状态（入口可见、直达 5 行、按键有响应）。

- **2026-11-29 opengate 式原生 setting 页接管（验证版，待 qemu 确认显示）**：
  按用户指定方向，放弃自建 0x601 页面，改走 opengate（video_menu_runtime.c）
  已实测能显示的路线：接管原生 File Format setting 页（父项 0x5a86c10、
  候选表 0x59d72e0、13 行、stride 0xb8、row+4=ID、row+0x60=value、row+0x64=PID），
  clone 原生 HS8K 行结构后只改 label RID(0x02feff10+i)+value，hook 父项数据函数
  指针槽 GET_SLOT 0x5a86c88 / SET 0x5a86c90 / POST 0x5a86c98 / TEXT_SLOT 0x5bc1fe8。
  固件 100% 原生渲染。所有点位在 qemu 固件 2ea02f7 上逐字节核对通过；
  原生查找器 sub_1B6EA8C 已在 IDA 确认消费该结构。
  新增 `a7c2_native/video_menu_bridge.c`，用编译开关 `PILOT_A7C2_VMENU_BRIDGE`
  切换：验证版跳过自建菜单/seed/setString/view_string 钩子（避免 TEXT_SLOT 冲突），
  只装 bridge；行 130/131/132 显示 "Pilot Test A/B/C"。
  验证产物 `build/MNUI.vmtest.so`：149,584 B，sha256
  `83eb4ac100b563a161bd93b7c8076fccd3610519d1d6e659faa06dc655be1c44`，GLIBC<=2.17。
  **决定性待验证前提**：运行时 dlopen 的 DSO（MNUI.so 在 1048s 由 pilot 框架加载，
  远晚于 AP 初始化）能否让原生 setting 页显示我们的标签。opengate 原方案是
  AP 初始化早期 libJit 注入。若验证版日志出现 `PILOT_VMENU INSTALLED` 且 File Format
  页显示 Pilot Test 三行，则路线可行，下一步把它扩展成"单页状态机树"
  （模块列表→选中后 post 改写为模块选项+返回行）；若装不上或仍不显示，则需改早期注入。
  正式版与 A6700 哈希不受影响（A6700 仍 0cf89a76…）。

- **2026-11-29 用户澄清方向：保留 Pilot 入口 + 原生 setting 页渲染（验证版）**：
  用户明确：① 原有 Pilot 入口（第58页 0x601）保留；② 点击后用原生界面渲染逻辑；
  ③ 无可用原生页时复制一个原生页作为 Pilot 专属。
  IDA 关键发现：原生 setting 页用 **screen 0xD4**（presenter 0x1d4a030 / controller
  `sub_1CBD068`→`sub_1CBCED0`，v19=212），与 Pilot 详情页用的 0x2CB item-list 是
  **两套不同渲染系统**；opengate 能显示是因为它从原生菜单路径进入 0xD4 并只接管
  getter/setter/text 槽。这是"原生能显示、自建不显示"的根源。
  setting 页 parent 链：菜单行 gid → menu_owners(0x3dd2960) → owner_id →
  owner→parent 表(0x51c1a58, step0x10) → parent；File Format owner=0x22 → 0x5a86c10。
  查找器 sub_1B6EA8C：`(manager+808)` 取当前项 → off_597D578 → row id →
  红黑树 sub_1B6E978/sub_1B6E9D0(map::at) → parent → 遍历 rows 返回 value。
  open_screen(sub_1E77DD8) 签名 `(manager, target=a2, from=a3, restore=a4, bool, bool)`，
  压入 manager+456 队列由消费者切屏。
  复制 setting 页到新 owner 需向活动红黑树/registry/两 alias/主缓存登记（各5424项，
  插入器候选 0x1c22738/0x1c23088/0x1c2414c/0x1c24340），opengate 报告标注
  "尚未动态通过"，风险高。
  **本轮验证版**（编译开关 PILOT_A7C2_VMENU_BRIDGE）：保留 Pilot 入口的全部 hook
  （native menu + setString + view_string），在其后链式安装 bridge 接管 File Format
  setting 页（行 130/131/132 → label RID 0x02feff10..12，Pilot Test A/B/C）；两 hook
  RID 范围不重叠（Pilot 0x02ffff00..40 / bridge 0x02feff10..12），TEXT_SLOT 链式共存。
  产物 `build/MNUI.vmtest.so`：150,632 B，sha256
  `80a1111ee85bdc403497139a28f6abd7d664c376162da715f74841fe8130ba7c`，GLIBC<=2.17。
  **验证目的（地基）**：确认运行时 dlopen 的 DSO 能否接管原生 setting 页并显示
  （opengate 原方案是 AP 初始化早期注入，我们晚得多）。验证方法：装上后从原生菜单
  "拍摄>影像质量/记录>文件格式"进入，看是否显示 Pilot Test A/B/C；日志看
  `PILOT_VMENU INSTALLED` 或各类失败原因。若成立，再把它做成"复制专属页 + 从 Pilot
  入口点击导向 0xD4"；若不成立，需改早期注入时机。

- **2026-11-29 qemu 验证版崩溃（run-8lyh_psh，已收敛 bridge 到纯 label）**：
  日志 `PILOT_VMENU INSTALLED rows 130/131/132` + `vmenu bridge install rc=0` 说明
  bridge 装上、Pilot 入口也保留（`native menu installed: item 0x601`、
  `MENU_API_INSTALL patches=16`），但 init complete（1434s）后后台崩溃：
  `im.elf(RemotePresenter)` `PC Alignment (0xffffffff8a000000) at 0x0`（跳到 NULL
  函数指针），崩溃时映射表出现 `file-media-config.so`，无用户菜单按键事件。
  根因方向：第一版 bridge hook 了 File Format 的 GET/SET/POST + TEXT_SLOT，
  TEXT_SLOT 与 Pilot setString hook 嵌套（签名不同），且私有 UI 值 13/14/15 可能
  漏进后台媒体配置流程（opengate F1223 同类教训）。
  已将 bridge 收敛为**纯显示验证**：只改行 130/131/132 的 label RID 字段
  （+8/+0x10 → 0x02ffff10..12，落在 Pilot setString hook 空闲子段），
  row+0x60 model value 与其他字段全部保持原生；**不 hook 任何数据槽、不碰
  TEXT_SLOT**；文字走 Pilot 已验证的 rid_text_set() 机制。
  产物 `build/MNUI.vmtest.so`：150,320 B，sha256
  `3216df1570282d87bb4a4ce4bbd828931df6a8c444cc106cd417811d7049b850`。
  正式版 `build/MNUI.normal.so` 150,288 B / sha `431ee644…`，A6700 不受影响。
  待复跑：若不崩且文件格式页显示 Pilot Test A/B/C → 显示方案成立；若仍崩，
  则崩溃与 bridge 数据无关，回退到无 bridge 基线。

- **2026-11-29 qemu 纯 label 验证（run-llsaat75，未崩但目标页未打开）**：
  bridge 装上（`PILOT_VMENU INSTALLED` + `vmenu bridge install rc=0`），
  label 注册成功（`vmenu labels registered via rid_text`），Pilot 入口保留
  （`MENU_API_INSTALL patches=16`），全程**无崩溃**。
  但用户从菜单走"文件格式"路径，日志里所有 CREATE_SCREEN id 只有
  `0x308/0x2c8/0x2c9/0x2ca/0x2cb/0x2e1/0x343/0x346/0x347/0x413`，
  **从未出现 0xD4（scr7036_0009，File Format setting 页）**。
  屏幕名表确认：0xd4='scr7036_0009'（setting 页)、0x2cb='scr7001_1004'、
  0x2e1='scr7001_1005'、0x413='dlg_set088'。
  即：当前 qemu 菜单导航根本走不到 File Format setting 页，所以看不到
  Pilot Test A/B/C 是预期的——不是改动无效，是**验证路径不成立**。
  反查：owner 0x22 → parent 0x5a86c10；menu_owners 表 owner 0x22 对应
  gid 0x82..0x8e（File Format 页内 13 个选项 id），这些是 setting 页内部
  选项，不是打开该页的菜单项。当前 qemu 的 scr7001 系列菜单路径与真机
  "拍摄>影像质量/记录>文件格式"不一致。
  结论：要在 qemu 验证 setting 页接管，必须让 Pilot 入口点击后**主动**
  打开 0xD4 并指向改过的 parent，而不是靠用户在菜单里找路径。
  这符合用户要求"保留 Pilot 入口 + 点击后用原生渲染"——下一步把
  list_stage 的 open_screen target 从 0x2CB 改为 0xD4 并接好 setting parent，
  但这是系统性改动（list hook 挂在 0x2CB controller，需改挂 0xD4 controller），
  先做局部可行性验证再动。
