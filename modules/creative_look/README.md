# Pilot Creative Look（创意外观滤镜模块，`pilot_creative_look.so`）

适用机型：**Sony ILCE-7CM2（A7C II）· 固件 2.01**

把相机**现有的 6 个自定义创意外观槽（Custom 1–6）**直接变成可自定义的「外观滤镜槽」：从 SD 卡读取 `.a7look` 文件导入滤镜，在 MenuUI 或 SigmaUI 中为每个槽挑选文件，并在相机原生创意外观菜单里把槽名显示为该滤镜的**滤镜名**（文件内的 `name` 字段），而不是文件名。

本模块**纯运行时写入 RAM**，不改写固件镜像、不新增 ELF 段、不刷写 CP/AP，也不改变 CP 固件哈希；断电重启后固件回到原生状态，模块在下次启动时按保存的选择自动重新加载。

---

## 1. 准备滤镜文件（.a7look）

- 滤镜资源库：**<https://hearts-ace.github.io/sony-a7r5-custom-firmware/#c2>**（页面中机型选 **C2**，下载单款 `.a7look` 文件）。
- 把下载好的 `.a7look` 文件放到 SD 卡以下目录（目录不存在请手动新建）：

```text
SD:/pilot/data/creativelook/a7look/
```

  对应 Fsys 路径为 `<盘符>:/pilot/data/creativelook/a7look/`。
- 仅接受扩展名为 `.a7look` 的有效编译文件（顶层 JSON 含 `name` 和合法的 `table_base64` 1215 字节 int7 网格，取值范围 `-64..63`）。格式不符的文件在扫描时会跳过并写入模块日志（`CL_SKIP ... reason=...`）。
- 最多列出 **128 个**有效滤镜文件，单个文件最大 512 KB。
- 放入新文件后，在菜单里点一次 **「重新扫描滤镜目录」** 即可更新列表，无需重启相机。

## 2. 安装模块

1. 将 `pilot_creative_look.so` 拷贝到 SD 卡 `/pilot/`。
2. 在 `/pilot/modules.json` 中把 `pilot_creative_look.so` 放在 `pilot_menu_ui.so` 和 `pilot_sigma_ui.so` 之后加载，参考 `modules.example.json`。
3. 重启相机（或正常加载模块）。模块只影响 A7C II（含机型标记隔离）。

## 3. 菜单使用说明

### MenuUI / SigmaUI 快捷菜单

本模块在 MenuUI 注册 **8 项**（无独立「启用」开关）：

- `Custom 1` ～ `Custom 6`（中文：`自定义槽 1` ～ `自定义槽 6`）：
  - 首项为 **默认（原厂行为） / Default (stock)**，即需求中的「留空」。
  - 其余选项为目录中扫描到的 `.a7look` **文件名**（方便挑选与区分）。选中后立即生效并持久化到模块目录 `slots.txt`。
- `重新扫描滤镜目录 / Rescan .a7look folder`：重新枚举并解析目录中的 `.a7look` 文件；已选文件若仍存在则保留选择，被删除则自动回到默认。
- `强制刷新模块锁 / Force reset module lock`：恢复可用默认档位 `stage=2`、`mc_stage=2`，清零 `guard.txt` 的 `attempts` 并解除安全锁，写回 `config.txt` 后立即重新同步应用；已保存的 6 个槽位选择保持不变。

菜单文本按相机语言解析（`en` / `zh`，与 MenuUI 的语言代码一致）；相机设为简体中文时全部菜单项显示中文。

### SigmaUI Live UI 页面

SigmaUI 中另有全屏页面 **Creative Look / 创意外观滤镜**（6 槽可视化浏览与选择 + 强制刷新模块锁按钮）：

- 主视图：6 个槽位行下方新增一行 **强制刷新模块锁** 按钮。上下/导航拨盘移动高亮行；槽位行上左/右键或值滚轮直接切换文件，按 **OK**（或点击该行）打开该槽的滤镜文件选择子列表；按钮行上按 **OK** / 点击 / 任意调值键都会执行强制刷新（重置 `stage=2`、`mc_stage=2`、`attempts=0` 并清除安全锁）。锁定时按钮与底部提示呈琥珀色，状态栏显示 `[安全锁]`。
- 子列表视图：上下键/拨轮移动光标，顶部实时显示对应的**完整滤镜名**；按 **OK**（或点击某行）确认选择并返回；按 **BACK** 或右上角 **取消** 放弃修改。
- 留空的槽在原生菜单里保留原厂名称与原厂外观行为。

## 4. 生效方式与原生菜单名称

1. 进入相机原生 **「创意外观」** 菜单，选择 **Custom 1–6** 中你已在 Pilot 里加载了滤镜的那个槽。
2. 被选中加载滤镜的槽在相机原生创意外观菜单中的名称会自动替换为该 `.a7look` 文件里的 `"name"` 字段（例如 `Canon Autumn Hues` 或 `Elite Fuji Pro160NS B (linear)`），由 `menu_ui` 的全局 `TextSprite::setString(rid)` RID override 实现（最多 63 字节 UTF-8）。未选文件的槽继续使用原厂标题。
3. 模块通过 AP 转换器（`0x35287F0` 官方 64 模板）把激活槽映射为 CP selector **249–254（0xF9–0xFE）**，未激活槽走原厂转换分支；CP 侧使用 jackZhou 6 槽 helper/checker 把对应 1215 字节网格装载到取景/LUT 管道（并经 `PCIDMA` 写数据 + CP 端 `DCIMVAC` D-cache 刷新保证 CPU 读取一致）。
4. 若在同一槽更换了另一个滤镜且画面未立刻刷新，切换一下原生外观或切到别的自定义槽再切回即可触发完整 LUT 重传。

## 5. 当前支持范围与边界（重要）

- **加载的颜色内容**：每个 `.a7look` 的 **`table_base64`（1215B 5×9×9 int7 色彩修正网格）**。资源库单款滤镜的主拟合模型即为该 5×9×9 网格（对应其 `A7Look /1` 与 `/2` 的 `table_base64`）。
- **暂未挂载的扩展阶段**：`/2` 文件中的 `edit_native`（完整曲线/矩阵/色度重写）与 `native_photo` 原生曲线矩阵阶段、拍摄时照片 ID（B020/SR2/B029）、回放历史图标/文字及 Lightroom DCP 自动匹配均**不写入**。原因：这些扩展依赖固件冷启动前缀装载、静态曲线表区或 Frame 元数据链，纯运行时写入难以保证物理内存寿命与缓存一致性。如果需要完整拍摄身份与回放元数据，应使用 jackZhou 的固件构建方案。
- **运行时内存、不写分区**：本模块不写 BK4 设置分区、不改固件分区的语言资源文件（避免非原厂名称持久留在相机设置里）；选择结果只保存在模块自身目录的 `slots.txt`。相机原生「创意外观」当前槽位的选择本身属于相机原生设置。
- **回滚与冲突保护**：
  - 当 6 个槽全部回到「默认」时，v0.4.9 起模块进入**软关闭直通**：清 header 魔数与 gamma/MC 生效标志、把 AP converter/标题/标签恢复为原厂字节并清除 RID 覆盖，CP 立即走原生路径；CP 代码 Hook 与代码洞保持驻留不再拆写（详见 v0.4.9 说明）。
  - 首次安装前做严格预检：CP hook 窗口必须匹配已知的 stock / FL23 基线，自建代码洞穴必须全零；任何未知占用都会拒绝写入并在日志输出 `CL_CONFLICT` / `CL_ABORT`，不会硬覆盖。
- **与 `pilot_screen_color.so` 共存**：为避免与屏幕色彩模块冲突，本模块没有沿用原 `0xC2F490`/`0xC2F500` 洞穴地址，而是整体重定位到独立空闲区（helper `0xC2FB00`、checker `0xC2FC40`、D-cache wrapper `0xC2FD00`），离线反汇编测试断言与 `screen_color` 零重叠。实机共存效果仍建议首次各自单独验证后再同时开启。
- **实机验证状态**：v0.1.0 首次实机仅「全默认不补丁」路径稳定；加载自定义滤镜路径因上述 `0x110000` 问题崩溃。v0.1.1 已针对该根因彻底重构并通过离线测试，**待重新实机验收**。另外：切换自定义槽后第一次是后台捕获并缓存网格，若画面未立即刷新，请在原生创意外观菜单里再切换一次槽位（或改动一下微调参数）触发 LUT 重传。

## 6. 构建与离线测试

模块代码目录：`Pilot/modules/creative_look/`。

```bash
# 生成表头（使用带 keystone 的 Python；原地址重建断言与 jackZhou runtime-v1.json 完全一致）
python gen_tables.py

# 机器码反汇编与布局/共存校验（需要 capstone）
python tests/verify_tables.py

# 基于真实 appFw.so 与 CP 镜像的安装/卸载字节级可逆模拟
python tests/verify_roundtrip.py

# 宿主单元测试（gcc，覆盖真实 .a7look 样本、中文名/转义/截断、FNV 网格与持久化）
bash tests/run_host.sh

# 交叉编译相机模块（使用相机 sysroot，校验仅依赖 GLIBC_2.17 与模块元数据）
bash build.sh
```

构建产物：`Pilot/build/pilot_creative_look.so`（v0.1.1）。

---

## 崩溃排查与 v0.1.1 安全重构说明（重要）

v0.1.0 实机测试中：首次启动（全默认）正常，但在 **Slot 1 选中 `CAH.a7look` 后相机立即崩溃重启**，随后因 `slots.txt` 记住了 `CAH.a7look` 每次开机约 10.5 秒自动重载时连续崩溃。根因定位：

1. **误用了未保留的前缀地址 `0x110000`**：CP 镜像里的 `0x108000..0x128000` 属于 BOOT 启动引导区，原厂运行时启动后会回收/擦除这段 bootstrap 映射，且实机中 `0x110000` 附近存在多处代码引用。旧版 jackZhou `six.py` 的前缀表布局依赖「整文件预装与生命周期」，从未通过实机验证。模块把 helper 指向 `0x110000` 后，CP 执行 `ldr` 读表立即触发 MMU Data Abort 导致整机死机重启。
2. **自建 PCIDMA 绕过 Pilot 全局锁**：模块自己调用 `/dev/pcidma`（DMAC 通道 7）写数据，与 `pilot.so` 的 `g_cp_mem_lock` 互斥保护之外并发跑，撞上开机第 10 秒 `screen_color` 安装引擎的 UIPC/DMA 写入。

**v0.1.1 修复措施：**
- **彻底删除自建 PCIDMA** 和 `0x110000`：所有 CP 代码与数据读写一律走 `api->cp_mem->patch()`（在 `pilot.so` 全局锁内串行执行，由 UIPC v4 DACR 写入并自带 D-cache 清理和 I-cache 维护）。
- **单网格按需缓存 + 极简 hook**：CP 常驻只存 **1 份 1215B 网格**（放在已验证、与 `screen_color` 零重叠的 UIPC 可写洞 `0xC2FB10`，代码仅 68B 位于 `0xC2FA80`，控制字在 `0xC2FB00`）。只在 `0x23D4B8` 一个点打 18 字节 `b.w` hook，激活与原生两条分支执行同一套原厂 store 指令并跳回原函数 `0x23D4CA`，不改栈/lr、不动其它 CP hook。
- **动态装载逻辑**：后台每 150ms 读取 hook 上报的 `last_selector`（CP 当前请求的槽标记），自动把该槽选中的滤镜网格写入缓存并置 `allowed_slot`；其它未匹配请求一律走原厂行为。
- **防启动循环熔断器（`guard.txt`）**：每次打补丁前记录 `attempts` 到模块目录 `guard.txt`；若上次打补丁后 **45 秒内相机重启**（计数器未清零），下一次开机模块**自动进入安全锁定态（只扫描文件，绝不写 CP/AP，全部槽按默认处理）**。用户在菜单里手动改一下任意槽即可解除锁定重试。因此最坏情况也只是单次重启后自动恢复，不会再卡死循环。
- **分级开关 `stage` 与 `mc_stage`**（仍保留在 `config.txt` 内供诊断/兼容读取）：`stage`：0=软关闭直通、1=仅网格静态、2=完整（含原生曲线/矩阵层与 AP 菜单适配）；`mc_stage`：0=关 MC（已驻留 MC hook 则 flags=0）、1=直通 hook 测试（flags=0）、2=完整覆盖。v0.4.14 起 MenuUI/SigmaUI 不再暴露这两个枚举项，而是在两个界面提供「强制刷新模块锁 / Force reset module lock」按钮，一键把 `stage`、`mc_stage`、`attempts` 重置为可用值（2/2/0）并清除安全锁。若本次开机尚未写入任何补丁，`stage=0`/安全锁定态不写任何 CP/AP 字节；一旦写入后，切换关闭只改 RAM 标志。
- **逐步实时日志**：安装/还原的每一步都会写 `CL_STEP ...` / `CL_RESTORE_...` 日志，便于从最后一行精确定位。

> **若旧版 `v0.1.0` 已在重启循环**：先用电脑把 SD 卡 `/pilot/modules/pilot_creative_look/slots.txt` 改成全空（6 个空行），或从 `/pilot/modules.json` 临时移除 `pilot_creative_look.so`，再换新版的 `pilot_creative_look.so`。

---

## v0.1.2 修复说明（SigmaUI 切换滤镜闪 3,5 灯死机）

v0.1.1 实机现象：在 SigmaUI 给 Slot 1 选滤镜后，日志停在 `CL_STEP inline_hook_ok va=0x23D4B8`，相机**不自动重启、黑屏闪错误灯 3,5**（CP 硬故障特征），随后熔断器 `guard.txt` 正确拦截了下一次开机的自动重载（保护生效，没有再连续重启）。

**根因**：v0.1.1 的 68 字节 hook 里有一句 `strb.w r3, [ip, #1]`，向 `0xC2FB01` 写入 `last_selector`。而 `0xC2FB00` 位于 **CP 代码映射区（只读页权限）**。UIPC `patch()` 之所以能写代码区，是因为 `patch_handler` 在写之前临时把 DACR（域访问控制寄存器）改成了 `0xFFFFFFFF`（Manager 模式绕过全部权限），写完立即恢复原 DACR；当 CP 正常运行执行到我们的 hook 时，普通 `strb` 受页表只读权限约束，第一条执行就触发 **Permission/Data Abort**，CP 当场死机并触发 3,5 灯诊断码。此外，`cp_mem->read` 底层是 PCIDMA（直接读物理内存），本来也读不到仍驻留在 CP L1 D-cache 里的 `strb` 结果。

**v0.1.2 架构修正**：
1. **CP hook 零内存写入**：hook（76 字节，`0xC2FA80`）只做 `ldr`/`ldrb` 读取静态表，外加原函数本来就有的 3 条对 `[r5,...]` 的存储，再 `b.w 0x23D4CA` 返回。反汇编测试硬性断言：**除这 3 条 `[r5]` 存储外，不存在任何写内存指令**，也不碰栈/`lr`（仅用死寄存器 `r3` 和 `ip`）。
2. **静态 6 网格直读、取消单网格轮询**：6 份 1215B 网格和 6 字节启用标志一次性预载到 `0xCFA800` 开始的干净数据洞（8000B 全零区，4 字节对齐指针、`movw/movt`、`ADR` 引用扫描全部为 0，已通过 UIPC 和 PCIDMA 范围检查）。CP 根据当前 selector（249–254）自己算偏移 `flags[idx]` 和 `grids_base + idx*1215`，选哪个滤镜直接由 CP 读到，不需要模块后台每 100ms 换表。
3. **换滤镜无半写窗口**：更新滤镜或卸载时，先把 6 个启用标志全部清 0（CP 立即走原厂行为），再通过 `cp_mem->patch` 写入对应槽的网格数据，最后才把启用的槽标志置 1。CP 永远不会读到写了一半的网格。
4. **两档诊断验证**：`config.txt` 里 `stage=1` 只安装 CP 纯只读 hook 和静态数据（不改 AP，画面应保持原厂不变、不崩溃）；`stage=2`（默认）再叠加 AP 转换器与原生菜单滤镜名标题。首次仍保留熔断器保护，稳定运行满 45 秒自动清零 `guard.txt`。

---

## v0.2.0 色彩偏差修复：换回原版完整 runtime-v1 引擎（不改动任何 .a7look 参数）

v0.1.2 实机已确认**稳定不崩、热切换正常**，但用户反馈「色彩不太对」。对比原版 `runtime-v1.json` 与实机 CP 备份后确认：你的 CP 带有 FL23 原生预补丁，它已经包含了 `runtime-v1` 的 **45/59 个基础设施窗口**（查找表边界扩展、`0x1209480` Gamma 指针表重定向等），但缺少自定义 LUT 的核心运行部件；而 v0.1.2 只移植了一个表指针 hook，造成三处导致颜色不一致的缺失：

1. **Gamma 曲线行索引错误（底色曲线错）**：`0x42B172` / `0x42B298` 在实机上执行 `bl #0x240832`，随后用 `r1 + r0*8` 索引 Gamma 模式表。实机的 `0x240832` 被 FL23 改成 NOP 不修改 `r0`，于是自定义 selector `249..254` 被当成行号 **249–254** 去索引小表（读到表外内存当曲线指针）。原版在此调用 helper 内置的 `gamma` stub（`helper+0x70`），把 `249..254` 强制映射为行 `0`（ST 基底曲线）。
2. **缺少上传切换桥接（`0x23D8C8` bridge）**：原版在 `0x23D8C8` 放入 `b.w bridge`（`checker+0x60`），检查上下文 `[+1]==0`、selector `249..254`、以及主函数写入的 `[+0x188]==1`/`[+0x189]==2` 标志后，以 `r1=4, lr=4` 跳到 `0x23D8CC` 按自定义 LUT 类型上传；缺失时落到原厂 `movs r5,#0` 分支。
3. **缺少状态机衔接（guard）**：原版 `0x23D4D2`/`0x23D4E2` 跳向 `0x23D4E4` 的 `b.w guard`（`helper+0x90`），处理自定义上传与原厂计数器状态机（`[r0,#0x28]`/`[ctx,#0x27]`）的交接。

**v0.2.0 改动**：
- 直接对 `runtime-v1.json` 中原始的 **254B helper、154B checker+bridge、48B 内联窗口和 3 个跳转窗口做字段级精确重定位**（重定位脚本在原始地址自检零字节差异，并断言所有非洞区外部跳转目标与原版完全一致）。
- 重定位地址：helper 在 **`0xC2FA80`**（内含 `+0x70` gamma、`+0x90` guard、`+0xc8` gate），checker+bridge 在 **`0xC2FB80`**（bridge 在 `+0x60`）——全部避开 `screen_color` 占用的 `≤0xC2FA7A` 区域。
- 6 份 1215B 表与 32B 校验头（`0x364C3741` / `0x10006` + 6 个 FNV-1a 32 校验值，与原版 `six.prefix` 完全同格式）放在干净只读数据洞 **`0xCFA800`**（表从 `0xCFA820` 起）；CP 代码只 `ldr/ldrb` 读取，不向静态内存写数据。数据先写表、最后写头，避免校验窗口读到半写数据。
- 安装顺序：代码块 → 6 表与校验头 → Gamma/Bridge 窗口 → 最后装 `0x23D4B8` 主窗口。卸载顺序相反（先拆主窗口，再拆桥接/Gamma，精确恢复保存的原机字节并清零洞区）。
- **未修改 `.a7look` 文件本身**（保留原始 `name` 与 `table_base64`）。如更换同一槽的滤镜后画面未刷新，在原生创意外观菜单切换一下外观即可强制重传 LUT。

---

## v0.3.0 原生 Gamma 曲线覆盖（解决阴影抬高、曲线接近 ST）

v0.2.0 实机反馈：整体色调曲线接近 ST、阴影比 LutGo 走机内管线的结果抬高不少、部分色彩近似正确。经 `sdb` 连接实机 CP 内存核实（补丁窗口、helper、FNV 表头均正确生效，且实时 RAM 已具备 `runtime-v1` 的 45 个基础窗口）后确认：

- 当前生效的 `table_base64` 1215B 表在 `/2` 格式中是叠加在 `edit_native` 原生曲线/矩阵之上的**残差修正表**；v0.2.0 把自定义 selector 的 Gamma 强制收敛到行 0（ST 曲线），没有加载 `.a7look` 内的 `edit_native` Gamma 曲线，因此暗部底色停留在 ST 曲线，暗部修正幅度不足以复现深阴影。
- 实测了 `.a7look` 字段：例如测试样本中 `fitted.gamma_7806_y` 第 1 点仅为 `258`/`682`，而 baseline 为 `2098`；同时机内原生 CP 曲线最大 ordinate `130946` 恰好是 RAW/edit `261892` 的一半，确认 `edit_native` 曲线写入 CP 原生曲线记录时需 `v/2`（与 `photofull.authored` 一致）。

**v0.3.0 方案（保留已稳定的残差表链路，新增原生 Gamma 曲线覆盖）：**
1. 模块解析 `.a7look` 时同时提取 `edit_native.fitted.gamma_7806_y`（严格区分同名的 `baseline` 字段，校验 128 点单调非降）。
2. 安装/更新滤镜时，从相机实时 RAM 的 `0x1209480` 读取 3 个原生 ST 曲线模板记录，按原生 `replace_gamma_values` 规则（`gamma_y/2` 写入前 128 个 u32、`max(模板终点, 末点)` 写入第 129 点与 `0x220` 元数据）为每个启用槽生成 **3 份原生格式 576B 曲线记录**（14 个原始指针位置经实测仅对应 3 种元数据模板，全部指向这 3 份记录即可保证指针 100% 有效）。
3. 在机内实时已验证全零的干净区 **`0xD01E80`** 构建 **62 行自定义 Gamma 指针表**（前 50 行原样复制自 `0x1209480`，第 50–61 行指向各槽的 3 份曲线记录）+ 行号对表（`(50+2i, 51+2i)`）。把机内 5 组读取该表的 `movw/movt` 指令重定向到这张表，并把 3 处行上限 `cmp #50` 改为 `cmp #62`。
4. 自定义 selector `249–254` 的 Gamma 选择改由 `0xC2FC40` 的新 `gamma_selector` 处理：启用槽返回其专属行号（`50..61`），未选滤镜的自定义槽回落到行 0（ST），非自定义 selector 直接跳回原 `0x240832`（保留原生/FL23 行为）。
5. **零半写与精确回滚**：每次更新先把启用标志全部清 0（CP 立即走原生路径），再写曲线与表，最后发布启用标志；13 个新增小窗口与 2 个 Gamma `bl` 窗口的原始字节在首次安装时全部保存，卸载逐字节恢复并清零洞区。所有写入均走 `api->cp_mem->patch`（Pilot 全局锁 + UIPC 缓存维护）。

---

## v0.4.0 原生颜色矩阵与 CC1 色度覆盖（修复红黄蓝过艳与色相偏移）

v0.3.0 实机反馈：Gamma 曲线已对上（阴影恢复正常），但红色、黄色比预期鲜艳并带少量色相偏移、蓝色饱和度也偏高。原因是 `/2` 格式滤镜的主色彩由三大部分组成——**Gamma 曲线 + 颜色矩阵（`matrix_780f_hex`）+ 色度 CC1（`cc1_direct_raw`）**，而 `table_base64`（1215B）只是残差表；v0.3.0 只补上了曲线，原生 ST 颜色矩阵仍在起主导作用（实测样本的拟合矩阵系数与 ST 基线相差高达 ±1800，CC1 色度相差 ±570）。

v0.4.0 把矩阵和色度也交给**相机自己的原生构建函数**（与 LutGo 机内管线同源）：

1. **原生矩阵增量（`0x75036C` 调用点 hook）**：CP 函数 `0x751092` 每次按 selector `0..15` 生成 3 个平面 × 9 个 halfword（共 27 个 halfword）。模块在调用点把 `bl 0x751092` 改为 `bl matrix_wrap`（代码洞 `0xC2FC80` 起）：包装器确认上下文选择器在 `249..254` 且该槽已启用矩阵覆盖后，先调用原版 `0x751092` 保留原生行和/用户微调，再叠加该滤镜相对 ST 基线的 16×3×9 矩阵增量。
2. **原生色度增量（`0x7512E4` / `0x75163C` 入口 hook）**：两个色度构建函数入口各改为 `b.w wrapper`（8 字节窗口），跳板回放原 prologue 后跳回原函数体 `+4` 偏移处执行；主色度叠加 24 个 halfword 增量（3 平面 × 8），次色度叠加首平面 8 个 halfword 增量。门控条件为 `parameter == 0`、context 有效且 selector 为 `249..254` 且对应槽标志已启用，其它原生/FL23 外观完全走原厂逻辑。
3. **参数换算与 `photofull.authored` 完全一致**：
   - 矩阵 6 系数从 `matrix_780f_hex` 偏移 `24 + 2*(16*k + (s^1))` 读有符号半字右移 2 位；色度 8 值取 `cc1_direct_raw` 的 `[1,2,3,0, 5/2,6/2,7/2,4/2]`。
   - 基线 `bank` 直接从机内实时 RAM 原生单元读取（`matrix_unit = 0x17960B0`、`chroma_unit = 0x1793BB0`，`color_parameter = 0` 查槽号），矩阵增量与色度增量只减基线，保留原生用户微调量。
   - 矩阵/CC1 C 解析结果已与 Python 参考实现做逐值精确比对通过。
4. **安全存储与诊断计数器**：
   - 启用标志（16B，`MCUR` 标记）在 `0xD04E00`，6 份增量数据（共 5,472B）在 `0xD04E40`，包装器代码在 `0xC2FC80`（768B 全零洞，机内 SDB 已确认全零）。每次热切换**先清启用标志 → 写增量数据 → 最后发布启用标志**，CP 不会读到半写增量。
   - 包装器在已验证 RW 数据区的 `0xD063C0`（64B）写入命中计数和最近参数值，并通过 `DCCMVAC` 清理缓存行，便于通过 SDB `cpmem read 0xD063C0 64` 直接验证三路 hook 的实际命中次数与参数（仅写这 2 个专用 RW 缓存行，不碰代码页或配置区）。
   - 所有读写均走 `api->cp_mem->patch` / `read`；卸载先清标志，再逆序恢复原机 hook 字节并清零代码/数据洞；若 MC 预检遇到外来字节冲突，只跳过 MC 层（`CL_MC_SKIP`），不影响已稳定的曲线与残差表引擎。

---

## v0.4.1 修复矩阵/色度数据区与曲线区重叠导致的跳过加载

SDB 实机排查发现：v0.4.0 的 `module.log` 中矩阵/色度层每次都输出 `CL_MC_SKIP data cave non-zero at +0x0`，`0xD063C0` 诊断计数全为 0——即矩阵/色度包装器根本没有安装（这也是 v0.4.0 颜色与 v0.3.0 几乎一致的原因）。

根因：v0.4.0 把 MC 增量数据洞选在了 `0xD04E00`，但自定义曲线区实际占 `0xD025E0..0xD04E60`（6 槽 × 3 份 × 576B = 10,368B），模块先写曲线、再跑 MC 预检，`0xD04E00` 已被模块自己写入的模板曲线平台值（`0x1de00`）占据。预检按防冲突设计安全跳过（未崩溃，曲线与残差表正常）。

同时通过 SDB 核对确认：
- 自定义 Gamma 曲线已正确加载并生效（行 50 指针指向 `0xD025E0`，`GCUR` 启用标志正常，曲线 ordinate 数值与模板端点合理）；
- `NC.a7look`（`CLASSIC Neg.`）的拟合矩阵系数 `[-678,64,-1097,24,-1101,199]` 与机内 ST 基线矩阵 `[134,-131,-118,-14,-125,41]` 相差达 `-812..-979`，CC1 目标色度 `[-428,-70,-651,...]` 与 ST 基线 `[-211,-259,-204,...]` 相差也大——装上矩阵与色度增量后色彩模型才会完整。

**v0.4.1 改动：**
- MC 只读数据（启用标志 + 6 份增量）移到段间对齐间隙 **`0x10C6BC0`（标志 16B）与 `0x10C6C00`（6 × 128B 增量块）**，严格位于 rodata 段结束 `0x10C6B84` 与 data 段起始 `0x10C7000` 之间。该 1,148B 间隙经 SDB 确认机内实时全零、原厂文件全零、全镜像 4 字节对齐指针引用为 0，固件堆与加载器均不使用，也不与任何曲线/表区重叠。
- 经反汇编核实 `0x750366` 传给矩阵构建器的 selector `r1` 恒为 0（`r5` 在 `0x750252` 置 0 后直达调用点未改写），每槽只存 selector 0 的 27 个 int16 矩阵增量（54B，偏移 0）+ 24 个 int16 色度增量（48B，偏移 56），每槽紧凑为 128B。
- MC 包装器诊断计数区移到 `0x1268B40`（64B RW BSS 区，`screen_color` 的 64B 状态页为 `0x1268AE0..0x1268B20`，不重叠，且该区域经 SDB 确认全零、零引用、CPU 可写），仍带 DCCMVAC 缓存清理，可用 `sdb cpmem read 0x1268B40 64` 直接读取。

---

## v0.4.2 纯只读极简包装器（修复 v0.4.1 安装/应用后崩溃）

v0.4.1 实机两次在 MC hook 安装后崩溃：第一次停在 `mc_hooks_ok` 后、`CL_MC_OK` 前（此时 flags 全 0），第二次在 `CL_MC_OK`/`CL_APPLIED` 后崩溃。对比两条路径发现，无论 flags 是否为 0，v0.4.1 包装器一进入都会先执行**无条件诊断写入块**（向 `0x1268B40` `str` 写计数器，随后执行特权协处理器指令 `mcr p15, ... DCCMVAC` 和 `dsb sy`）——若 CP 图像管线线程处于非特权模式，`mcr p15` 会立即触发异常。另外矩阵活动路径使用了 `push {r0,ip,ip,lr}`（汇编器将重复寄存器 `ip` 去重后实际只压入 3 个字 = 12B），而收尾按 `add sp,#16` 恢复，导致栈失衡、`lr` 取错地址。

**v0.4.2 修复（以反汇编 + CFG 符号栈遍历强制证明）：**
1. **彻底移除所有 `mcr`/`mrc`/`dsb`/`dmb`/`isb` 指令与诊断内存写入**：包装器对静态配置区只做 `ldr/ldrb` 读取，全代码块唯一的存储指令是增量循环里的 3 条 `strh r1,[r0]`（只写原生构建函数自己的输出缓冲区）。
2. **无重复寄存器的精确 16B/24B 栈帧**：矩阵路径用 `push {r0,r1,ip,lr}`（4 个不同寄存器 = 16B，8 字节对齐），`r3` 参数在入栈前已证明为 0 故入栈后用 `movs r3,#0` 恢复；色度路径用 `push {r0,r1,r2,r3,ip,lr}`（24B）。离线 CFG 遍历全部条件/无条件分支路径，确认每个 `bx lr` 与每个原生尾部跳转点的栈偏移都精确为 0。
3. **门控前置且不压栈**：未选中自定义槽、参数非 0 或该槽标志为 0 时，包装器只做几条纯读指令后直接 `b.w` 跳回原函数/原生 prologue 跳板，不碰栈。
4. **新增 `mc_stage` 分级诊断开关**（模块目录 `config.txt`，与 `stage` 分行独立解析）：
   - `mc_stage=2`（默认）：完整矩阵/色度增量覆盖；
   - `mc_stage=1`：只安装纯只读 hook 并强制 flags=0（纯直通验证 hook 本身安全性，不改变任何颜色）；
   - `mc_stage=0`：完全关闭 MC 层（退回仅曲线 + 残差表）。
5. 安装内部新增逐步日志（`CL_MC_STEP code_written` / `slots_written` / `mc_hooks_ok`），崩溃时主日志最后一行可直接指到子步骤。

---

## v0.4.3 根因修复：入口 hook 宽度覆盖掉原生 `push.w` 导致弹栈跳飞

v0.4.2（已去除 `mcr`、已验证纯直通与全路径栈平衡）实机仍在 `CL_STEP mc_hooks_ok` 后立即崩溃（flags 全 0 也会崩），证明问题出在 hook 布局本身而非包装器逻辑。

根因：主色度 `0x7512E4` 和次色度 `0x75163C` 的原生入口指令为：
- `+0`：`push {r4,r5,r6,r7,lr}`（2 字节）+ `+2`：`add r7,sp,#12`（2 字节）= **共 4 字节**；
- `+4`（即 `0x7512E8` / `0x751640`）：`push.w {r8,sb,fp}`（4 字节 `2d e9 00 0b`）。

跳板只回放前两条（`push`+`add`），然后跳回 `site+4` 继续执行原生第三条指令 `push.w`。但 v0.4.1/v0.4.2 把入口补丁做成了 **8 字节**（4B `b.w` + 两个 `nop`），把内存里 `site+4` 处的 `push.w {r8,sb,fp}` 覆盖成了 NOP！结果原生函数没压 `{r8,sb,fp}`，函数末尾却照样 `pop.w {r8,sb,fp}` 再 `pop {r4-r7,pc}`——多弹 12 字节栈帧，PC 从错误栈位置弹出垃圾地址，hook 一装上下一次调用必崩（与 flags 是否为 0、`mcr` 是否存在无关）。jackZhou `photofull.py` 原本只覆盖 4 字节正是这个原因。

**v0.4.3 修复**：主/次色度入口 hook 窗口改为 **4 字节**（仅一个 `b.w wrapper`，无 NOP），完整保留内存中原生的 `push.w {r8,sb,fp}`；离线测试在原厂 CP 镜像副本上模拟打补丁并断言 `site+4` 起后续 128 字节与原文件**逐字节一致**且首条反汇编为 `push.w {r8,sb,fp}`。

---

## v0.4.4 纯 `str` 命中诊断计数器与 `table_grid` 隔离开关

v0.4.3 不再崩溃且色相出现明显变化（棕偏绿），证明矩阵/色度包装器已运行。SDB 核对机内增量数据与 `CAH` 预期值逐字节一致，说明写入的数据本身无误，问题转向**运行时门控命中情况或残差表重复叠加**。

- 三个包装器在命中自定义 selector（`249..254` 且上下文检查通过）时，用**普通 `str` 指令**（不含任何 `mcr`/`dsb` 特权指令）向 RW BSS 区 **`0x1268B40`** 写入 9 个计数/状态字（仍写专用 64B 区，不碰配置数据）：
  - `u32[0..2]`：矩阵 `seen`（进入自定义门控次数）、`last_param`（最后见到的参数 `r3`）、`applied`（实际叠加矩阵增量次数）；
  - `u32[3..5]`：主色度对应三项（`r1` 参数）；`u32[6..8]`：次色度对应三项。
- 新增 `config.txt` 配置 `table_grid`（默认 `1`）：设为 `0` 时给自定义槽写入全零中性 1215B 网格（FNV 合法但零修正），保留自定义 selector、原生 Gamma 曲线和矩阵/色度管线，用于隔离 `table_base64` 残差表是否与原生参数发生重复叠加。

---

## v0.4.5 按 16 个子 selector 分别应用矩阵增量（修复棕变绿）

通过 v0.4.4 纯 `str` 计数器在 SDB 实机读取确认：矩阵 `seen=18688 / applied=18688`、主色度 `seen=1168 / applied=1168`（比值恰好 16:1）、`last_param` 均为 0——三路门控本身全部命中。进一步追踪矩阵调用函数 `0x74FFF0` 的外层循环发现：`0x7507B4 adds r5,#1; cmp r5,#0x10; bne.w #0x7502FE` 的回跳目标 `0x7502FE` **绕过了循环外的 `0x750252 movs r5,#0`**，因此矩阵调用处 `r1 = uxtb(r5)` 在每次 LUT 构建中会遍历 **0..15 共 16 个子 selector**（对应 `matrix_780f_hex` 里 16 组互不相同的矩阵行）。

而 v0.4.1～v0.4.4 误以为 `r1` 恒为 0，只存了第 0 组矩阵增量并对全部 16 组子矩阵都加上了第 0 组增量，导致矩阵 1～15 全部失真，引发严重色相偏移。通过 SDB 实时测试中性残差网格（排除 1215B 残差表因素）后确认色差依旧很大，与这一根因吻合。

**v0.4.5 修复：**
- 矩阵增量恢复为完整的 **16 组 selector × 27 个 int16（864B/槽）**，包装器按真实入参 `r1`（限制在 `0..15`，越界回退 0）以 54 字节步长索引对应组增量，不再混用第 0 组。
- 新数据区放在曲线区末端 `0xD04E60` 之后的同一原厂零洞尾部：flags（16B）在 `0xD04E80`，6 份增量（每槽 1024B 步长：矩阵 864B @0 + 色度 48B @864，共 6,144B）在 `0xD05000`（结束于 `0xD06800`）。该 `0xD04E80..0xD06E80` 区域经 SDB 逐字节读取确认实时全零、原厂文件全零、`movw/movt` 引用为 0，且不与曲线区重叠。
- 保留纯 `str` 计数器（`0x1268B40`，无 `mcr`/`dsb`）与 `table_grid` 开关（默认 `1` 启用原厂残差表，`0` 可关闭残差表仅测原生参数）。

---

## v0.4.6 热切换稳定性与原生 LUT 强制重传机制

针对两个问题：① 热重启后切换槽位滤镜偶发崩溃；② 快速切换滤镜时出现颜色/gamma 不一致（卡在旧 LUT 或混合状态）。

根因定位：
1. **热切换重复改写运行中的代码**：`cl_do_sync` 每次同步（包括只改滤镜的热切换）都会对 `0x23D4B8`（48B）、`0x42B172`、`0x42B298`、`0x23D8C8` 以及 gamma selector 代码块无条件重复调用 `cp_mem->patch`。UIPC 写代码虽关本地中断，但多核 CP 的另一颗核/另一个线程可能在写入途中执行到半新半旧的指令，造成偶发致命异常（且发生在开机 45 秒熔断保护窗口之外，所以日志停在 `runtime_hooks_ok` 后）。
2. **切完参数没有触发 CP 重新上传 LUT**：热切换中途 flags 清零/表头 FNV 未更新时，CP 可能已按原生/ST 跑了一次 LUT 并缓存；模块写完后原生 selector（如 249）没有变化，CP 不会主动重传，导致画面停在 ST gamma 或上一组混合参数直到用户手动切换原生外观。
3. **快速滚动产生大量中间态同步**：180ms 防抖会让快速滑动过程中的每一次停顿都触发一次大补丁更新，放大瞬时混态和代码重写风险。

**v0.4.6 修复：**
- **热切换零代码写入**：4 个主 hook 窗口与 gamma selector 代码块在字节已等于目标值时一律跳过 `patch`；刷新触发器代码也仅在初次安装时写入一次。热切换只更新数据区。
- **接入原生 LUT 重建握手（`0x179D950`）**：在 `0x23D380` 内 `bl 0x23D80C` 调用点（`0x23D4EA`，4B）挂一个极小的只读令牌消费桩 `refresh_stub`（放在独立代码洞 `0xC2FF80`）。模块在全部网格（先临时失效表头 magic 再写入、最后发布完整 FNV 头）、Gamma 曲线与矩阵/色度增量写完之后，用 `cp_mem->patch`（UIPC 写，自带缓存维护）递增 `0xD04E90` 处的令牌字。CP 下次进入 `0x23D4EA` 时，`refresh_stub` 比对到令牌变化就用 CP 自身 CPU `strb` 将原生强制重建标志字节 `0x179D950` 置 1，随后尾跳回 `0x23D80C`——`0x23D80C` 原生读到该字节非 0 即强制返回「参数变化」，上层立即调用原生 `0x23DC2C` 重建并上传完整一致的 LUT，随后原生流程自动清零该标志。
- **防抖加长到 450ms**：快速连滑滤镜时合并为一次最终应用，减少中间态切换次数；若连滑后仍有队列更新，完成后会按最新快照再收敛一次并再次触发原生重传。

---

## v0.4.7 支持「CP 单独热重启」自愈看门狗（修复热重启后切槽画面无变化）

**SDB 实机诊断**：用户安装 v0.4.6 后做一次热重启，随后切换原生 Custom 槽画面无变化（未崩）。SDB 读取发现：
- AP（Linux / `appFw.so`）侧我们的 converter 和标签补丁**仍然存在**，`log.txt` 没有第二次 Pilot 启动记录——**AP 与 Pilot 模块进程从未重启**。
- CP（图像处理器）侧我们的主 hook（`0x23D4B8`）、helper（`0xC2FA80`）、刷新桩（`0xC2FF80`）、矩阵/色度增量和 Gamma 覆盖标志**全部被重置为原厂/零**（连 `screen_color` 的引擎 `0xC2F500` 也一并被清零）。
- 原因是该机型的「热重启」只重载了 CP 固件 RAM，而模块内部 `g_installed`/`g_cp_code_owned` 仍为 1，以为自己已装好，因此既不重新安装，也不会在 CP 已回到原厂的情况下响应原生槽位切换。

**v0.4.7 修复：**
1. **CP 掉补丁自愈看门狗**（worker 每 2 秒以 `pthread_mutex_trylock` 非阻塞只读检查 `0x23D4B8` 主 hook 头 4B 和 helper 头 16B，不影响同步线程）：
   - 连续 3 次检测到补丁缺失且持续 ≥6 秒，同时确认 CP 原生 Gamma 指针表 `0x1209480` 首指针非零且连续两次读数稳定（确保 CP 已完成自身表初始化），才进入恢复；
   - 先调用 `cl_uninstall_runtime` 把 AP converter/标签恢复回原厂并复位所有 `*_owned/installed` 标志（避免 CP 丢补丁但 AP 残留补丁导致 `fresh_install` 的 AP pre-image 守卫拒绝）；
   - 再按当前 `g_sel` 快照执行完整全新安装（含 preflight、helper/checker、表与曲线、矩阵/色度、AP 窗口），结束时自动调用 `cl_queue_lut_refresh()` 通过原生标志触发一次完整 LUT 重建；
   - 每次恢复后进入 20 秒冷却期，防止异常情况下密集重装。全过程有 `CL_WD_CP_LOST` / `CL_WD_CP_RECOVER` 日志。
2. **`cl_do_sync` 入口兜底自检**：即使在看门狗触发前用户手动改了选项，`cl_do_sync` 也会在 `g_cp_code_owned=1` 但 CP 实际 hook 缺失时先走干净卸载复位再全新安装，绝不会只补主 hook 而跳过写 helper 代码（避免跳向全零代码洞）。

---

## v0.4.8 修复大文件 `edit_native` 解析（槽位切换概率性色彩异常的根因）

**SDB 实机诊断**：用户反馈槽位间切换概率性色彩异常（现场：取景异常但按快门照片色彩正常）。抓取现场发现数据层完全自洽（6 份网格 FNV 全部匹配、RAM 与 SD 文件逐字节一致、刷新令牌已被消费、CP 以 ~1000 次/秒重建 LUT），但机内 Gamma/MC 标志与日志 mask 不一致：`mask=0x3E`（槽 2-6）而 flags=0x3C（槽 3-6）——**槽 2（hasselblad-natural.a7look）始终没有 Gamma/矩阵/色度覆盖，只有残差网格生效**。

根因：该文件 24,774,525 字节，`table_base64` 在 offset 201（头部），但 `menu_icon` 内嵌约 24MB 图片把 `edit_native`（gamma_7806_y / matrix_780f_hex / cc1_direct_raw）挤到 **offset 24,767,039**（文件末尾）。模块按 `CL_MAX_A7LOOK_SIZE=512KB` 读取头部，`edit_native` 解析失败 → 该槽被排除在 Gamma/MC 之外 → 切到 Custom 2 时呈现「原生 ST 底色 + 残差网格」的混合异常色。

**v0.4.8 修复：**
1. `Fsys_Seek`（SEEK_SET=0 / SEEK_END=2）加入 Fsys 封装；新增 `cl_fsys_read_tail` 读取文件末尾 64KB。
2. `cl_core` 新增 `cl_parse_edit_native_tail`：在任意窗口内定位 `"edit_native":` 键（校验后随 `:` 与 `{`），用 `json_skip_value` 取完整对象span，重组为合成顶层文档后复用现有解析器——现有解析函数零改动。
3. 扫描逻辑：头部解析缺 gamma/mc 时自动尾读补解析；若 `/2` 格式（`cl_a7look_is_v2` 检测 schema）最终仍缺 `edit_native`，**整文件拒绝**（`CL_SKIP ... v2 missing usable edit_native`），绝不应用「只有残差网格」的混合态；`/1` 纯网格文件不受影响。
4. 验证：宿主测试新增 v2 识别与尾部解析用例（尾部窗口从 menu_icon 中间开始、不以 `{` 开头也能解析且与全文档解析逐字节一致）；实机重启后 `CL_MC_OK table_mask=0x3E mc_mask=0x3E`、机内 flags `00 01 01 01 01 01`（槽 2-6 全启用），hasselblad 槽位的 Gamma/矩阵/色度全部生效。

## v0.4.14 移除 Stage/MC Stage 界面控件，改为「强制刷新模块锁」按钮 + 菜单项汉化修复

- **为什么改**：v0.4.9 引入的 `stage` / `mc_stage` 枚举项与 SigmaUI 两行控件会暴露内部诊断档位，安全锁触发后用户还可能误把 `stage` 调成 0/1 而以为模块损坏。v0.4.14 将两个界面里的 `Stage` / `MC Stage` 控件全部移除：
  - **MenuUI**：选项回到 8 项（`Custom 1..6` + 重新扫描 + **强制刷新模块锁 / Force reset module lock**），第 8 项为 ACTION。
  - **SigmaUI Live 页面**：主视图改为 6 个槽位行 + 一行 **强制刷新模块锁** 按钮；聚焦按钮后按 `OK`、触控点击、方向键或值拨轮都会执行刷新。状态栏不再显示 `stage=`/`mc=`，锁定时显示 `[安全锁]` 与琥珀色提示。
  - **强制刷新语义**（`cl_force_refresh_lock()`）：`stage=2`、`mc_stage=2`、`guard.attempts=0`、清除 `g_guard_lockout`；同时写回 `config.txt` 与 `guard.txt` 并触发应用；不会清空已保存的槽位选择。
  - **槽位改选不再自动清锁**：安全锁只能通过强制刷新按钮解除（避免选一下滤镜就绕过熔断器保护）；45 秒稳定运行后的自动清零逻辑保留。
- **菜单项汉化修复**：`PilotUiLangTexts.language` 之前误写为 `"zh-CN"`，而 MenuUI 的语言代码是 `"zh"`（`strcmp` 精确匹配），导致中文相机实际回退到 `en_texts` 显示英文。已改为 `"zh"`，并补齐 8 个菜单项的中文标签/动作文本（含「强制刷新模块锁 / 重置」）；`on_lang_change` 同时刷新模块描述与选项指针。
- **测试**：宿主核心测试 + 运行时集成测试更新并通过（强制刷新按钮经 MenuUI 回调、SigmaUI OK / 触控 / 拨轮均验证 `stage=2 mc_stage=2 attempts=0` 与解锁；槽位改选不清锁；渲染探针验证中文按钮绘制且旧 Stage/mc_stage 控件不再出现；语言表断言 `"en"`/`"zh"` 与中文标签）。`verify_tables.py`、`verify_roundtrip.py` 通过；AArch64 交叉编译通过。

---

## v0.4.13 根因定案：CP flash 里的旧 UIPC v4 handler 与新核心协议不匹配

v0.4.12 的 `trace.log` 显示 `CL_UIPC_OK handler=30787e28 branch=b0f3cbb1`（CP handler 在！），但仍在`CL_P helper wr off=0 n=32` 的第一次 `cp->patch()` 内崩。进一步比对仓库历史与相机 CP 备份确认：

- 相机 CP flash 里仍是 **2026-11-30 旧构建的 884 B handler**（`git 11ae550/e002034/f694857`，前 16 B `30787e28 04d008b1 00f0a2b9 00f09ab9`，`STATUS_VA=0xC64220`、`SELF_END=0xC64240`）。
- 当前 `pilot.so` 核心（2026-12-17 `5ebbb4f` 之后重建，`PILOT_CP_UIPC_STAT_VA=0xC64230`、`PILOT_CP_SELF_END=0xC64250`）轮询的是 **新状态槽 `0xC64230`**（新 900 B handler 前 16 B `30787e28 04d008b1 00f0aab9 00f0a2b9`）。
- 后果链条：核心发 v4 20 B 探针 → 旧 handler 把 ACK 写到旧槽 `0xC64220` → 核心在 `0xC64230` 永远读不到 → 核心判定 v4 不可用，退回 **v3 20 B 字写入** → 旧 handler 的 v3 应用路径把 `length - 8 = 12`（而不是 `ent_len = 6 + sz`）传给 `run_entries`，apply 完第一个 entry 后还剩 2 B `< PATCH_V4_ENT(6)` → **提前 `return PATCH_BAD_LENGTH`，跳过恢复 DACR / 重新开中断的尾部** → CP 永久停在 IRQ 屏蔽 + manager 模式 → 相机在第一笔 `cp->patch()` 内当场死机。这正是 `5ebbb4f` 提交说明里 "CP handler: v3 uses ent_len and restores IRQ/DACR on malformed length" 修掉的旧 bug。
- 时间线吻合：12-31 11:41 之前的成功运行用的是旧核心（备份 `41968 B`，12-17 01:18，轮询旧槽 `0xC64220`，与旧 handler 匹配）；核心更新到 `59792 B` 新构建后（轮询 `0xC64230`）所有版本模块都在同一位置崩。

**修复（按顺序）：重新刷写 CP 固件 UIPC v4 补丁到当前 900 B handler。**
1. `python tools/pilot.py flash cp-check --map ./targets/a7c2/patch.json --transport-root ./patch --state-dir ./build/device-state`
   —— 旧 884 B handler 在 900 B 零窗口内既非 baseline 也非新 target，预计显示 `corrupt_windows`。
2. 按提示先恢复原厂窗口：`python tools/pilot.py flash cp-repair-restore --map ./targets/a7c2/patch.json --transport-root ./patch --state-dir ./build/device-state --yes`
3. 再安装新补丁：`python tools/pilot.py flash cp-install --map ./targets/a7c2/patch.json --transport-root ./patch --state-dir ./build/device-state --yes`
4. 完全断电（拔电池 ≥10 秒）后开机，`cp-check` 应显示 `patched`；`module.log` 应出现 `CL_UIPC_OK handler=30787e28 branch=b0f3cbb1`（不再有 `CL_UIPC_OLD`）。然后选槽即可正常安装 Creative Look。

**v0.4.13 模块侧防护：** `cl_cp_uipc_verify()` 改为读取 16 B handler 头，识别旧 884 B 构建并打 `CL_UIPC_OLD … (CP flash handler outdated vs pilot core; refusing CP writes — re-flash CP UIPC v4)`，直接拒绝任何 `cp->patch()`（`CL_PF state … uipc=OLD`，状态提示 `CP UIPC handler outdated (re-flash CP)`），保证没重刷 CP 之前不再把相机打崩。宿主测试新增「旧 handler 拒写」用例。

---

## v0.4.12 修复：先校验 CP 侧 UIPC v4 处理器存在，缺失时拒绝写入（`trace.log` 精确锁定）

v0.4.11 实机 `trace.log` 逐行定位（连续 4 次开机）：`CL_PF state code=zero hdr=zero win_ours=0x0`（CP 侧确实全新原厂）→ `CL_P helper probe va=0xC2FA80 len=256`（PCIDMA 读成功）→ **`CL_P helper wr off=0 n=32` 后在第一次 `cp->patch()` 内崩溃**。即使首写拆成 32 B / 46 B UIPC 消息也必崩，说明与负载长度、helper 内容、栈均无关：问题出在 `cp_mem->patch()` 发出的第一条 UIPC v4 消息本身（`cp_mem` 走 CP 侧 OSAL 消息路由 0x90030001，需 CP flash 常驻的 UIPC v4 处理器）。

CP 侧 UIPC v4 能力来自 **CP flash 持久补丁**（Pilot「UIPC v4」刷写步骤，`targets/a7c2/patch.json` → `cp.patch`）：
- `receiver-hook`：VA `0x004B3B0A` 处 `b.w 0xC63EA4`（`b0 f3 cb b1`）
- `uipc-v4-handler`：VA `0x00C63EA4` 起 900 B handler（前 8 字节 `30 78 7e 28 04 d0 08 b1`）

该补丁在 `cpapp-b.bin`（CP 固件）里，**不在 `appFw.so` / `pilot.so` 里**；如果相机 CP flash 被还原/更新/恢复了原厂，或此前只在别的机/别的固件状态上刷过，CP RAM 就没有 handler。这时模块发出的 `0x7E` 消息落入原生 CP 消息分发器，CP 当场硬故障 → 下一次开机 `guard.txt` 熔断。

**v0.4.12 改动：**
1. 新增 `cl_cp_uipc_verify()`：用 PCIDMA 只读检查 `0xC63EA4`（8 B 签名）与 `0x4B3B0A`（4 B 分支），成功一次即缓存；`CL_INIT` 与 `CL_PF state` 都会打印 `uipc=ok|MISSING`。
2. `cl_cp_patch()` 内前置该检查：**handler 签名不匹配时绝不调用 `cp->patch()`**（不会发任何 0x7E 消息），直接返回失败；预检提前报 `CL_UIPC_MISSING handler=… branch=…` + `CL_CONFLICT CP UIPC v4 handler not present`，安装中止且状态提示「CP UIPC v4 missing (re-flash CP)」。相机不再因模块写入而崩溃。
3. 宿主测试夹具加入 handler 签名，新增用例「缺失 handler 时零 CP 写入且 `CONFLICT`，恢复签名后正常安装」。

**处置**：若 `trace.log`/`module.log` 出现 `CL_UIPC_MISSING`（或 `CL_INIT … uipc=0`），说明相机的 CP 固件 UIPC v4 补丁已不在，需要用 Pilot 工具对 A7C II 重新执行 CP 刷写（`flash cp-check` → `flash cp-install`，`--map targets/a7c2/patch.json`，状态目录沿用 `build/device-state`，`--transport-root ./patch`），成功后彻底断电（拔电池 ≥ 10 秒）再开机。刷写会备份原始 `cpapp-b.bin` 并可 `cp-restore` 还原。

---

## v0.4.11 精确同步追踪 + 首次代码洞分块写入 + 线程栈固定（崩溃定位版）

v0.4.10 实机复测仍在 `CL_GUARD attempt=1 recorded before write` 后立即停机。设备主日志开头显示 `log_buf=on`，说明本机核心已含 Log v2（`PILOT_FEATURE_LOG_V2`），`mlog->set_buffered(0)` 生效，因此 `module.log` 确实是在 `CL_GUARD` 之后、下一条日志之前（即首次 `cl_cp_patch_confirm` helper/checker 写入）中断。为一次性拿到精确语句并同时排除栈/ABI 隐患，v0.4.11：

1. **独立同步追踪 `trace.log`**：`cl_log()` 在原有主日志 + `module.log` 之外，再通过 `api->file->append_bytes` 把每行写入模块目录 `trace.log`（每次写入 `flush_file`），完全摆脱 `mlog` 语义影响；`CL_INIT` 新增 `logv2=` / `sb=` 报告核心 Log v2 位与 `pm_mlog_set_buffered` 返回码（改用带 `PILOT_FEATURE_LOG_V2` 检查的 `pm_mlog_set_buffered`，避免旧核心结构越界）。
2. **逐调用 `CL_P ...` 步骤标记**：首次安装每个 CP/AP 写入点前打标签——`helper/checker probe/wr off=/verify/done`、`grid slot=`、`hdr_publish`、`gamma_enter/selector_pair/flags`、`hook idx=`、`refresh_stub/call`、`mc_code/mc_hook`、`ap_conv/ap_label`，并记录 `CL_PF state code=zero|partial|ours hdr= ours|zero win_ours=`，可区分「全新原厂 CP」与「上次残留」。
3. **helper/checker 首次写入按 32B 分块**分多条 UIPC 发（代码洞尚未被执行，分块安全），既缩小单条 UIPC v4 消息长度（268B → 46B），也让 trace 精确到第几块。
4. **worker 线程显式 384 KiB 栈**：`cl_do_sync` 帧 6.5 KB + 核心 `pilot_cp_mem_patch_impl`/`cp_code_patch_locked` 各 8 KB 栈数组约 24 KB，不再依赖未知的默认线程栈（失败时回退默认属性）。
5. 预检代码洞接受「本模块自身代码的前缀部分写入」（`cl_bytes_subset_of_block`），避免分块写入中途崩后留下半写块被误判为外来占用。

> 定位方法：复现后查看 `A:/pilot/modules/pilot_creative_look/trace.log`，最后一行即精确到具体调用。

---

## v0.4.10 修复首次安装时 gamma 指针撕裂导致的相机崩溃（实机日志定位）

**现象**：用户在 Boot 2（`stage=2 mc_stage=2`、`mask=0` 软关闭后）于 Slot 1 选择 `NC.a7look` 触发首次安装，主/模块日志都停在 `CL_GUARD attempt=1 recorded before write` 后相机卡死无响应（之后无新开机日志，`guard.txt=1`）。历史 `work_v048c.log` 中同样出现过多处同位置崩溃（包括一次 `mask=0x3E` 多槽安装），说明是间歇性竞态而非单槽/某滤镜文件的数据问题。

**根因**：`cl_install_gamma_override()` 把原生 gamma 表指针从 `0x01209480` 改到自定义表 `0x00D01E80`，需要改写 13 个**正在被 CP 持续执行**的原生指令窗口（5 组 `movw/movt` + 3 个 `cmp r0,#0x32 → #0x3e` 边界）。旧实现按「先下发 5 个 `movw`、再下发 5 个 `movt`」分多次 UIPC 调用，两次之间指针保持撕裂值 **`0x01201E80`**（旧高 16 位 + 新低 16 位）横跨多次 UIPC 往返（毫秒级）；CP 只要在这段时间执行一次 gamma 查表就会解引用非法表中的垃圾指针并崩溃。开机自动安装时 CP 往往还没开始查表所以多数成功，用户手动在实时取景/菜单中安装时暴露概率大幅升高。

**v0.4.10 修复：**
1. 新增 `cl_patch_gt_ptr_pair()`：把每组 `movw`/`movt`（跨度 8–14 字节，中间原样字节保留）放进**同一次 `cp_mem->patch` 调用**里整段写入，把撕裂窗口从多次 UIPC 往返压缩到同一条 UIPC 消息内部；逐对处理完后再写 3 个 `cmp` 边界窗口，最后才发布 `CL_GFLAGS` 与挂接调用点。
2. `pilot_module_init()` 中调用 `mlog->set_buffered(mlog, 0)` 关闭 `module.log` 的 2048 字节缓冲（此前最多丢 1 秒日志，无法看到崩溃前精确步骤）；今后若仍有异常，`module.log` 会精确停在崩溃前最后一步。
3. 宿主故障注入测试新增断言：每组 `movw/movt` 必须由同一次 CP patch 调用覆盖两处窗口，不允许出现单独的 `movt` patch 调用；安装后 13 个 gamma 窗口字节逐一校验。当前故障注入用例 **654 个**（384 clean reject + 78 模糊写后报错 + 192 CP 持续断线）全部通过。

---

## Pilot SDK 迁移 + 驻留 Hook / 软关闭直通 + 相机端 Stage 调节（v0.4.9 起，离线验证完成，实机待验收）

在保留已实机验证的**固定 CP 洞地址、Hook 窗口布局与 tail `edit_native` 解析**不变的前提下（v0.4.10 为最新，含上述 gamma 指针撕裂修复），完成 Pilot SDK 迁移，并针对「安全模式触发后相机端改不回来」与「运行中拆 Hook / 卸载容易卡死」的反馈做了两项行为调整（版本号 `0.4.9`，替代旧版运行中卸载逻辑；上方历史版本章节中的“完整卸载/字节恢复”描述仅对应旧版实现）：

### 1. 不再在运行中 uninstall：软关闭直通（CP Hook 驻留 RAM）
- 本模块全部是 RAM 注入，不刷写 flash：彻底恢复 CP 代码与洞字节的时机是**相机重启（CP RAM 从 flash 重新加载）**；拔卡只是让下次启动不再加载模块。因此运行中反复把多核 CP 正在取指的 Hook 窗口拆回、把代码洞清零，本身反而增加竞态与失败残留风险。
- v0.4.9 用 `cl_soft_disable_runtime()` 取代旧的 `cl_uninstall_runtime()` 拆洞流程：
  - **绝不改写或清零任何 CP 代码 Hook 窗口和代码洞**。一旦安装，4 个主 CP 窗口（`0x23D4B8`、`0x42B172`、`0x42B298`、`0x23D8C8`）以及 gamma selector、MC wrapper、refresh stub 代码洞在本次开机内保持驻留；再次启用时确认代码块完整就 **0 次代码窗口重写**。
  - 关闭只写三处很小的数据标志：`CL_DATA_VA` 的 32B header 中前 4B 魔数清 0（helper 调 checker 因 magic 不符直接返回原生网格路径）、`CL_GFLAGS_VA` 生效标志字节 0..5 清 0（保留 `'GCUR'` 标记；selector 将自定义 selector 映射回 ST 行 0、原生 selector 经 `0x240832` 回原模式表）、`CL_MC_FLAGS_VA` 标志字节 0..5 清 0（保留 `'MCUR'`；wrapper 直通）。
  - AP 侧（converter / title / map / 6 个 label RID）位于 Linux `appFw.so` 进程内存，用 `mprotect + memcpy` 恢复为 `g_ap_orig` 中的原厂字节并清 RID 字符串覆盖；AP 恢复原字节后相机不会再发出 `0xF9..0xFE` 自定义 selector，配合 header magic=0 使 helper 与 bridge（`checker+0x60`）都走原生分支。
  - 任何安装/热更新中途失败都只做上述软关闭直通，不再尝试拆 hook 或清洞；下一次同步通过 `cl_cp_patch_confirm()` 幂等补齐/校验代码块、子层窗口和表格数据（已匹配的字节一律跳过），无需重启相机即可自愈。
- **唯一的内存复位例外**：CP 热重启（看门狗确认主 Hook 与 helper 代码消失，或 `cl_do_sync` 检测到已驻留标记但 Hook 不在且非本次中断部分写入）时，CP RAM 已经由相机从 flash 恢复为初始状态；模块此时只恢复 AP 字节并清空软件所有权标记，不做多余清零写，随后重新安装。

### 2. 相机端直接调 `stage` / `mc_stage`，安全锁后可自救
- **MenuUI**：新增 2 个枚举项（总数从 7 项变为 9 项：`Custom 1..6` + `重新扫描` + `Stage` + `MC Stage`），中英双语标签与选项；SigmaUI 快捷菜单会自动包含这两个枚举项。
- **SigmaUI Live UI 页面**：主页在 6 个槽位行下方新增可聚焦的 **Stage 阶段** 与 **MC 阶段（mc_stage）** 两行（上下/拨轮导航，左右键/拨轮值调值，`OK` 或点击循环切换；点槽位行仍弹出文件选择器）。页面顶部状态栏显示当前 `stage`/`mc_stage`/`mask` 及直通/已挂载状态，锁定时底部琥珀色提示如何解锁。
- **清锁与持久化**：无论从 MenuUI 还是 SigmaUI 改 `stage`/`mc_stage`（或改任意槽位），都会立即清除 `g_guard_lockout`、把 `guard.txt` 写回 `attempts=0`、把新 `stage/mc_stage/table_grid` 写回 `config.txt`（带说明注释）、同步 MenuUI 选项值并触发 450ms 防抖应用。
- **不再因锁清除你的选择**：触发安全锁或切到 `stage=0` 不再把 `g_sel` 清零（启动加载、手动 Rescan 也保留槽位选择）；解除锁定并把 `stage` 调回 `2` 后，原先选择的 6 个滤镜直接恢复。

### 3. SDK 与错误处理基础
- `pilot_sdk_bind_cp` + `sdk/cp_targets/a7c2_fw201.json`（生成头 `cp_target_a7c2_fw201.h`）绑定；init 校验 `PilotApi` ABI 与 target model。`PM_CP_HAS`/`PM_FILE_HAS` 检查 `struct_size` 与函数指针；所有 `cl_cp_read_chunk()` 调用检查返回值。配置使用 `g_sdk->config` schema 与 `pm_config_write`；仅 `PILOT_STATUS_NOT_FOUND` 写默认配置；损坏/读失败的 `guard.txt` 进入安全锁（fail-safe），读 `config.txt` 出错不覆盖原文件。

### 4. 离线验证（实机尚未刷写）
- `tests/run_host.sh`：核心解析测试（含 v0.4.8 尾读）+ Linux 下自动执行 `tests/run_runtime_host.sh`。
- `tests/test_creative_look_runtime_host.c`（直接编译真实 `pilot_creative_look.c`）：
  - 验证软关闭前后除 `header magic(4B) / gamma flags(16B) / MC flags(16B)` 外整片 CP RAM **0 字节变化**（代码洞与 Hook 窗口完全不动），重启用 **0 次 Hook 重写**；永久禁止写 Hook 窗口也不影响软关闭成功。
  - **654 个注入故障点**（384 单点 clean reject + 78 模糊“写后报错”patch + 192 CP 持续断线点）：注入后始终满足「任一 Hook 指向的代码洞字节完整」，故障清除后一次 `cl_soft_disable_runtime` 即进入完整直通，再跑一次 `cl_do_sync` **无需重启自愈为可用安装**。测试过程中抓出并修复了三处自愈边界（部分代码洞续写、被误判为 Flash 重载、MC 部分代码洞 fresh 预检误判）。此外为保护非 FL23 的纯原厂 CP：安装 gamma selector 前会验证 `0x240832` 确为 FL23 的 `NOP…bx lr` 跳板，否则拒绝挂载 `gsel`（`0x42B172` 不会指向它），此时安全软关闭也不会触发跳入非跳板地址。
  - MenuUI 回调与 SigmaUI 真实 `on_event`（方向键、OK、拨轮、触控）改 `stage`/`mc_stage` 清安全锁并写回 `config.txt`/`guard.txt`；`on_render` 验证两个新控件均在 640×480 屏幕坐标内绘制；CP RAM Flash 重载后通过 sync 与看门狗双路径恢复。
- `tests/verify_tables.py`（capstone，Python 3.10 下通过）；`tests/verify_roundtrip.py` 在真实原厂/设备 CP 镜像与 ELF `PT_LOAD` 映射的 `appFw.a7c2.so` 上验证 preflight pre-image 与「软关闭只改 3 处标志区、AP 字节精确回原厂」。
- `build.sh` AArch64 交叉编译、ELF/TEXTREL/导出符号/`GLIBC_2.17` 与 release meta 检查通过。

## 7. 许可与署名

## 7. 许可与署名

本模块目录未附带单独的 `LICENSE` 文件，按 `modules/AGENTS.md` 适用 Pilot 仓库根目录 [LICENSE](../../LICENSE)（**GPL-3.0-only**；独立可加载模块仅通过公开 Pilot ABI 交互时适用第 7 条 Module ABI Exception）。本模块基于 **Pilot**（Himpq 与 Pilot contributors，<https://github.com/Himpq/Pilot>）框架与公开 SDK 开发，固件研究记录参考 **FireHydrant**（<https://github.com/Himpq/FireHydrant>）；原始模块作者 Ez-0.7Ev，上游研究与项目致谢见根目录 `NOTICE.md`。

运行时转换模板、CP helper/checker 布局与 5×9×9 int7 格式参考并移植自 **JackZhou16 / a7c2-tools**（[PolyForm Noncommercial 1.0.0](https://polyformproject.org/licenses/noncommercial/1.0.0)），署名见 Pilot 根目录 `NOTICE.md`。`.a7look` 滤镜文件版权归各自作者所有，请遵守对应资源库的分发条款。
