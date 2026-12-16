# A7C II (ILCE-7CM2 2.01) menu_ui 移植状态

> **2026-12-17 更新**：本文描述的 A7 C II 旧 menu_ui 后端（`pilot_menu_ui_a7c2.c`，
> `PILOT_A7C2_BACKEND=reported`；legacy 同理）**暂时废弃**。默认后端已改为 Live View
> 菜单（`pilot_menu_ui_a7c2_live.c`），见 [`LIVE_MENU_A7C2.md`](LIVE_MENU_A7C2.md)。
> 以下内容仅作历史参考。

> **2026-12-01 重写。** 本文取代此前 939 行的逐轮日志版；原文完整保留在
> [`A7C2_PORT_STATUS.history.md`](A7C2_PORT_STATUS.history.md)，仅供考据，
> **不再是结论来源**。结论以本文 + [`a7c2_offsets.json`](../a7c2_offsets.json)
> + [`../../modules/menu_ui/a7c2/MENU_UI_A7C2_REPORT.md`](MENU_UI_A7C2_REPORT.md) 为准。
>
> 触发重写的原因：用户指出「已确认的项目也可能被推翻」。用 IDA MCP 对
> `appFw.so.i64` 逐点复核后，旧文档里三条标为「已确认 / 决定性」的结论
> 确实不成立（见第二节）。依 Himpq-Pilot 的 `modules/menu_ui` 全量重移植完成。

---

## 一、当前状态（一句话）

`modules/menu_ui` 已按 Himpq 架构重建：**A6700 侧重新对齐上游源码**，
**A7C II 侧换成「预检 → 克隆 → 修正 → 发布 → 拦截 → 服务能力」六段式后端**，
不再使用 inline prologue hook 和自建 `menu_api` 语义树。旧后端保留为
`PILOT_A7C2_BACKEND=legacy` 可切换。四种构建变体与宿主测试全部通过；
**表修正与按键链尚未在 qemu / 真机验证，因此默认不写固件**。

## 二、被推翻的结论（重要）

| # | 旧文档说法 | 复核结果 | 证据 |
|---|---|---|---|
| 1 | A7C II **没有 layout 数组**，控件按名字创建，A6700 的「改 layout 项」手法失效 | **错** | `scr7001_1004_presenter` ctor `sub_1D1DFCC` 从 GOT `0x5BA3A08`(A) / `0x5B541F0`(B) 取 **12 项 × 0x34** 的 layout 数组，传给 `sub_1AC51C8(...,12)` 与 `sub_1B57FB8(...,12)`；数组 `0x4034A30` / `0x4034788` 每项在 `+0x1C/+0x20` 固定带 `0xB81/0x250E` 标记，`+0x04` 是文本 RID。名字表 `0x4034CD8` 经 GOT `0x5B82BB8` 引用。**这就是 Himpq `APPFW_GOT_LAYOUT_1C3/_293` 的等价物。** |
| 2 | A7C II **没有全局当前组 / 当前项读取函数** | **错** | 运行时全局 `0x7E68AA8`(current item)、`0x7E82E70`(original value)，三份缓存 `0x7CF5D68 / 0x7CEE700 / 0x7CFD510`，以及 `sub_1AC2700` 类别查询。见 a7c2-re `MENU-NATIVE-API.md`。 |
| 3 | A7C II **无法新增自定义菜单条目**（「决定性结论」） | **只对静态菜单表路线成立** | a7c2-re `custom-menu-direct-validation.json`（run-bjiu597c）记录：条目 `0x601`、7 行、一次 ENTER 打开原生页、一次 MENU 返回、原七行保留、`serial_native_text_consumptions=10`。旧文档第十八节后来自己更正过，但第七/十七节仍留着「不可行」标题。 |
| 4 | 全库 `TextSprite::setString` **只有一处调用** | **部分对** | `appFw.so` 的 PLT `0x165EFC0 / 0x165D010 / 0x165EE20` 各只有 1 个 code xref，都在 `view_string::draw 0x1827F8C` 内（IDA 实测）；但其他 DSO 直接解析 libObj 实现，不能推广成「整个进程只有一处」。 |
| 5 | 「A7C II 没有详情页」（第七节） | 旧文档已在 2026-11-29 自我推翻 | `0x2CB` = `scr7001_1004`，presenter getter `0x1D1E1D8` / ctor `0x1D1DFCC`，controller getter `0x1CF7840` / ctor `0x21824B4`；页面表项 `0x5208430` 的 sid=`0x2CB` 已用 IDA 与离线脚本双重核对。 |

> 旧文档把「找不到 A6700 同名的 `No2_bodyinformation` 文本槽表」当成
> 「C2 没有 layout 数组」，是一次**以名字找结构**的误判。C2 的 layout 项
> 不叫那些名字，且 stride 是 `0x34`、不是 A6700 的 `0x60`。

## 三、Himpq 架构与本次重移植

用户的判断成立：Himpq `menu_ui` 之所以能**给其他模块提供依赖能力**
（`pilot_ui_*` 经 `dlsym(RTLD_DEFAULT, …)` 解析，调用方无需链接期依赖），
根源是它先把原厂菜单**截取并修正**了：克隆菜单表/页面工厂表/layout 表 →
改写自有行与 RID → 改 GOT 指针发布 → 再挂工厂、按键、`setString` 钩子。
没有底层拦截点，导出服务就是空壳。

因此本次重移植把「依赖能力」与「拦截后端」显式分层：

| 层 | 文件 | 作用 |
|---|---|---|
| 公共依赖契约 | `pilot_ui.h` | Himpq 全量服务 API（`text_show/clear`、`register_options`、`set_rid_override`、`get_language`、`set_module_desc`、`show_busy/hide_busy`）+ 新增能力查询 |
| 能力发现 | `pilot_ui_capabilities.h` / `_provider.inc` | `pilot_ui_capabilities()` / `pilot_ui_has_capability()` / `pilot_ui_model()`；**能力位由实际装上的拦截阶段在运行时算出** |
| 已验证点位 | `offsets_a7c2.h` / `a7c2_offsets.json` | 全部由 IDA + 字节回放复核；`verify_a7c2_offsets.py` 76 项校验 |
| A6700 后端 | `pilot_menu_ui.c` | 直接以 Himpq 上游源码重建（补齐语言、模块描述、SUBMENU），加机型标记与能力导出 |
| A7C II 后端（新） | `pilot_menu_ui_a7c2.c` | 六段式：预检 → 克隆 → 修正 → 发布 → 截取 → 服务 |
| A7C II 后端（旧） | `pilot_menu_ui_a7c2_legacy.c` + `a7c2_native/` | 保留，仅 `PILOT_A7C2_BACKEND=legacy` 构建 |

### 六段式（新后端）

1. **预检**：17 个 GOT / 工厂槽逐一比对；两张 layout 数组的 12 项标记、
   名字表 12 个偏移、菜单表头（8 类、cat0 1 组、槽 1 全零）、`0x2CB` 页表 sid、
   `view_string::draw` 16 字节序言。**任何一项不符立即退出，零写入。**
2. **克隆**：菜单表 `0x15480`、页面表 `0x360×0x60`、两张 layout `12×0x34`、
   名字表 `0x140` 复制到模块自有静态缓冲；`memory_read` 按 4 KiB 分块
   （Pilot API 单次上限 4096）。
3. **修正**：`TABLE_CORRECTION` 下四张克隆表是**逐字节相同的副本**，
   只验证「克隆 → 发布」这条链路在真机上能站住，不改动任何原生 UI 内容。
   改写 layout 项 RID 的实验放在独立开关 `PILOT_A7C2_LAYOUT_RID_BIND`
   （默认关，且开启时同时写入 override 文本，避免出现无资源的 RID）。
   静态菜单表的克隆只用于离线算术校验，默认不注入、不发布
   （`PILOT_A7C2_MENU_TABLE_GOT` 才注入，且已知不充分）。
4. **发布**：把 4 个 **GOT 可达**的槽（页面表、layout A/B、名字表）改指向
   克隆表；失败按逆序回滚。**菜单表不发布**：`A7C2_PROGRESS.md` §5 已证伪
   「复制菜单表 + 重定向 GOT」——该表有 5 处 `adrp/add` 硬编码读者
   （`0x1B5A278 / 0x1B5ACC8 / 0x1B5B054 / 0x1B5B15C / 0x1B5FC38`）
   加 1 处 GOT 读者，只改 GOT 会让两份数据不一致并在 `sub_1B765B0` 崩溃。
   菜单入口应走 a7c2-re 的运行时缓存路线。实验性开关
   `PILOT_A7C2_MENU_TABLE_GOT` 可单独打开它，仅供对照，**不要上机**。
5. **截取**：hook `TextSprite::setString(uint32_t)` 的 GOT 槽
   `0x5BC1FE8`，为 RID 覆盖服务提供真实后端；事件链
   （`PILOT_A7C2_EVENT_HOOKS`）与运行时缓存
   （`PILOT_A7C2_RUNTIME_CACHE`）为独立可选项。
6. **服务**：按实际装上的阶段计算能力位；无后端的服务返回
   `PILOT_STATUS_DISABLED`，不假装成功。

`PilotUiOption` 已与 Himpq 对齐（新增 `PILOT_UI_OPT_SUBMENU`，两个匿名
union；结构体大小不变，ABI 兼容，`pilot_canvas` 已复验可编译）。

## 四、构建与验证

```bash
# A7C II 默认（安全：只预检，零写入）
PILOT_MODEL=a7c2   bash modules/menu_ui/build.sh <out.so>
# A7C II 开启表修正
PILOT_EXTRA_CFLAGS=-DPILOT_A7C2_TABLE_CORRECTION PILOT_MODEL=a7c2 bash modules/menu_ui/build.sh <out.so>
# A6700（Himpq 对齐版）
PILOT_MODEL=a6700  bash modules/menu_ui/build.sh <out.so>
# 旧后端对照
PILOT_MODEL=a7c2 PILOT_A7C2_BACKEND=legacy bash modules/menu_ui/build.sh <out.so>

# 离线验证（无需相机 / IDA）
python3 modules/menu_ui/verify_a7c2_offsets.py <appFw.so>
bash modules/menu_ui/tests/run_host_tests.sh
```

2026-12-01 实测结果：

| 验证 | 结果 |
|---|---|
| `verify_a7c2_offsets.py`（真实 `appFw.so`，sha `1aaeb8f…31d7`） | **PASS 76/76** |
| 宿主后端测试（默认 / 表修正两种配置） | **全绿**：默认零写入、能力位诚实、未接线服务返回 DISABLED、单个 GOT 被改即零写入中止；表修正配置发布 4 张 GOT 可达的克隆表 |
| WSL `aarch64-linux-gnu-gcc` 四种交叉构建 | **全通过**，AArch64 / 无 TEXTREL / GLIBC ≤ 2.17 |
| 导出符号 | A6700 与 A7C II 均为 14 个 `pilot_*`（含 `pilot_ui_get_capabilities_v1` / `pilot_ui_get_model_v1`） |

产物（`Pilot/build/`，sha256）：

| 产物 | 大小 | sha256 |
|---|---|---|
| `MNUI.a7c2.so` | 70,816 B | `bf6c0742022a172894222c533984de8e95880149c68bf00f255dd1a2cf009ee4` |
| `MNUI.a7c2.corrected.so` | 70,984 B | `55f6b8b59d1e2ee5cfd3d7f5cdbbea958427e81388d6cba07c8a9f054d2db1b0` |
| `MNUI.a7c2.ridtest.so` | 71,040 B | `6b356d5e247931164620026e6de0561741f5a5967f52590f8fc8fbfd741323b0` |
| `MNUI.a6700.so` | 81,152 B | `5f828b1078818ca9c658dfe011dd06be1d295b0249b24c7cd18e25a998f40334` |
| `MNUI.a7c2.legacy.so` | 150,392 B | `c096ec66877d44508d8d981730f46a04890ebdacffd96af3d269af989c129a72` |

### 4.1 真机 / qemu 日志复核（2026-12-01 15:38）

用户装入 `MNUI.a7c2.corrected.so` 后的启动日志（节选）：

```
PILOT_UI_A7C2 preflight: all points verified
PILOT_UI_A7C2 clone: menu/page/layout/name tables copied
PILOT_UI_A7C2 text: setString(uint) GOT hook installed
PILOT_UI_A7C2 publish: menu table NOT published (5 hardcoded readers; ...)
PILOT_UI_A7C2 publish: GOT-reachable cloned tables installed
PILOT_UI_A7C2 ready caps=0x0000093e phases=0x1f
name=MNUI.so Pilot module initialized index=1/2 status=0
PILOT_FUSE state=COMPLETE
```

**结论：日志与 corrected 构建逐位吻合，且是重移植后第一次上机验证。**

- `preflight: all points verified` —— 17 个 GOT/工厂槽 + 两张 layout 标记 +
  菜单/页表 + `view_string::draw` 序言在**真实运行的 appFw 映射**上全部成立
  （离线 76 项校验之外的新证据）。
- `text: setString(uint) GOT hook installed` —— 真机 `dlsym` 拿到了
  libObj 的两个 TextSprite 符号并成功写 `0x5BC1FE8`；宿主测试因无符号
  跳过该阶段，所以真机 caps 比宿主多 `0x8`。
- `publish: GOT-reachable cloned tables installed` + `menu table NOT published`
  —— 证明是 12-01 收紧后的构建（只发 4 张表），不是早期会发 5 张表的版本。
- `caps=0x93e` = `LAYOUT_BIND|DETAIL_PAGE|MODULE_DESC|LANGUAGE|RID_OVERRIDE|
  OPTIONS|MODULE_LIST`；`phases=0x1f` = bits 0..4（预检/克隆/RID 绑定/
  发布/文本钩子），bits 5/6 未置与 `events: hooks disabled`、
  `runtime-cache: not enabled` 一致。宿主 corrected 测试得 `0x936`，
  差值恰为 `RID_OVERRIDE(0x8)` —— 交叉验证通过。
- 无 SEGV/DABT/IABT，`FUSE COMPLETE`，`CANVAS.so` 随后正常初始化 →
  4 次 GOT 写 + setString 钩子在真机站稳，模块 ABI 无回归。

**但日志不等于「菜单可用」**：`caps` 里 `MENU_ENTRY=0`，菜单表按设计未发布，
所以打开菜单找不到 Pilot 是预期行为，不是故障。

### 4.2 由该日志发现并已修的三个问题

| 问题 | 处理 |
|---|---|
| `caps` 里 `DETAIL_PAGE` / `MODULE_LIST` 亮着，但既没有菜单入口、也没有 presenter/factory 钩子，页面从未被验证可见 —— 违背「能力位由实际拦截阶段算出」的契约 | 从 `TABLE_CORRECTION` 置位里移除，只保留 `LAYOUT_BIND`。修复后宿主 `0x834`，预计真机 `0x83c` |
| `TABLE_CORRECTION` 会把 layout item 6..9 的 RID 改成 `0x02FE0010..13`，却**没有写入任何 override 文本** → 进原生详情页时这 4 行可能取到不存在的资源 | RID 改写移到独立开关 `PILOT_A7C2_LAYOUT_RID_BIND`（默认关）；开启时同步写入 override 文本。corrected 版现在是纯 identity clone，不改原生 UI 内容 |
| 日志出现两次 `Pilot module_dir created`（`MNUI` 与 `menu_ui`）—— `ensure_drive_letter()` 传固定名 `"menu_ui"` 导致框架多建一个空目录 | 改用 `dladdr` 从本 DSO 的机型标记解析自身 stem，复用框架已建目录 |

修复后 `phases` 的 bit2 不再由 `TABLE_CORRECTION` 点亮，下次 corrected 启动
预期为 `phases=0x1b`（真机，`0x0b + 0x10` 文本钩子）。
若这些数字不同，说明卡上仍是旧产物，请用上面的 sha256 核对。

### 4.3 复验日志（2026-12-01 15:47）

`ready caps=0x0000083c phases=0x1b` —— **与 §4.2 的预测逐位一致**，
确认卡上已是 `55f6b8b5…` 修复版：

- `0x93e → 0x83c`：少了 `DETAIL_PAGE(0x100)` 与 `MODULE_LIST(0x002)`；
  余下 `LAYOUT_BIND|MODULE_DESC|LANGUAGE|RID_OVERRIDE|OPTIONS` = `0x83c`。
  宿主 corrected 测试 `0x834` + 真机 `RID_OVERRIDE(0x8)` = `0x83c` ✓
- `0x1f → 0x1b`：bit2（layout RID 改写）不再置，bits 0/1/3/4 保留 ✓
- 其余行一致，无崩溃，`FUSE COMPLETE`，`CANVAS.so status=0` → 无回归。

**两处不能当证据的细节（避免下次误判）**：

1. 本次日志里两行 `Pilot module_dir created` 都消失了，**不能**据此判定
   `dladdr` 修复生效。查 `patch/pilot_module_dir.c::is_directory()`：
   `emit_dir_log` 只在目录**真的被 mkdir 新建**时填 `event`；目录已存在时
   `before.status == 0` 直接 `return 1`，不打印。上一次启动已经把
   `A:/pilot/modules/MNUI` 与 `A:/pilot/modules/menu_ui` 都建好了，
   所以这次无论传哪个名字都不会出现该行。真正证明新版的是 caps/phases。
   上次遗留的 `A:/pilot/modules/menu_ui` 空目录可手动删除，不影响功能。
2. `package=73C7049076CBE4B7` 与上次 `821DEFD2898273DE` 不同，
   **不是产物哈希**：`patch/pilot_fsys.c` 里它是外部工具写入 FUSE 状态文件时
   附带的 16 位十六进制标记，与 `.so` 内容无关。核对版本请用 sha256。

## 五、未闭合项（不要当成已验证）

- **表修正已在真机跑通安装链路**（§4.1 日志：预检、4 次 GOT 发布、
  setString 钩子、无崩溃），但只是 **identity clone**：没有菜单入口、
  没有页面呈现验证。事件链 / 运行时缓存仍默认关闭且未验证。
- **详情页显示**仍未在本重移植中验证。a7c2-re 的直达页路线
  （`0x601` → 7 行 depth=1）在其隔离 VM 已实测，Pilot 的旧后端从未复现；
  本后端目前不接该路线，需要一次专门的 qemu 验证把它接到第 5 段。
- **Live View 文本 / 0x260 忙等框**在 A7C II 无等价拦截点，服务已导出但
  返回 `PILOT_STATUS_DISABLED`。不要按旧文档「9–12 缺失」的说法去猜偏移。
- **按键 GOT 签名**（member dispatch / root enter）未钉死，`EVENT_HOOKS`
  目前只是转发占位，默认关闭。
- 所有点位基于 `1aaeb8fb…`（FL23 变体）；`2ea02f7e…`（stock）在 manifest
  接受列表内，但**未对 stock 逐字节复跑**，上机前需各自跑一次 verifier。

## 六、结论

旧文档的「不可行 / 没有 layout / 没有详情页」系列结论已经作废；A7C II
具备 Himpq 式 GOT 级截取与修正所需的全部结构。重移植恢复了架构与依赖契约，
并把「哪些能力真的可用」变成运行时可查询、可回归的事实。剩余工作是
**qemu 上的行为验证**，不是继续猜测偏移。

历史日志：[`A7C2_PORT_STATUS.history.md`](A7C2_PORT_STATUS.history.md) ·
复核报告：[`../../modules/menu_ui/a7c2/MENU_UI_A7C2_REPORT.md`](MENU_UI_A7C2_REPORT.md) ·
逆向笔记更正：[`a7c2_reverse_notes.md`](a7c2_reverse_notes.md)
