# A7 C II (ILCE-7CM2 2.01) Still PPLUT1–4 移植进度报告

> 状态：**已完成静态重定位与源码修正（待实机渐进验证）**
> 日期：2026-11-24 ~ 2026-12-04
> 基线：A7C II 固件 2.01；供体 `Himpq-Pilot/modules/pplut_still`（A6700 FW 2.00，`appFw.a6700.so`）
> 模块：`Pilot/modules/pplut_still_a7c2/` → `Pilot/build/pilot_pplut_still_a7c2.so`

---

## 1. 一句话结论

此前报告“4 组 AP 补丁全生效但菜单仍不出现”，**根因不是“A7 C II 运行时门控完全不同”，而是早期移植对照了错误的供体固件镜像并错算了段偏移与目标地址**（把 `.bss` 链接节点、`0x1BA0B0C` 无关 getter 组、`0x352C6C4` 单点死循环跳转、遗漏第 4 字的 `is_lut_effective`、以及 CP 侧未重映射的 A6700 SHM/VFX_CTRL 地址与错误 BL 目标误当成正确移植）。

现已对照真实 A6700 供体镜像 `work/a6700-unpack/appFw.a6700.so` 与 A7 C II 镜像 `work/a7c2-unpack/appFw.a7c2.so`、`work/a7c2_cp_orig.bin` 完成全面修正并重编译通过静态校验（`RESULT: PASS`）：
- **AP 侧 5+1 组补丁全部对齐供体**：`nodeflags`（`.data.rel.ro` 真值节点）、`fn80`（真 `PRM_setting_picture_profile` getter）、`haita`（静态 `.data.rel.ro` `[4,4,5,4]`）、`lutgate`（完整 16B `is_lut_effective`）、`ap_gate`（3 点 `kIpcSites`）及可选 `displut`（2 点显示 LUT 放行）。
- **CP 侧 stub 与 hook 修复**：`REL0`/`REL1` 分别指向 `tz_rel0_hook`/`tz_rel1_hook`，并将 Stub 内的 CP 共享内存基址（`0x0165A720`）与 `CP_VFX_CTRL_VA`（`0x01A7E538`）重定位至 A7 C II 真机地址。
- 默认配置仍保持 `enable=0 cp=0`（安全侧），等待真机按 AP → CP 分步验证。

---

## 2. 用户给定的关键前提

> A7 C II 在 **movie 模式下已有 PPLUT1–4 + display LUT，只有 still PPLUT 缺失**。

这个前提大幅缩小了工作范围：AP 的 LUT 文件装载/参数节点、CP 的 MLUT 硬件调用链、显示 LUT 通路都已在 movie 模式验证过。因此本模块只处理 still 专属的门控与注入。

---

## 3. 供体模块剖析（A6700 `pplut_still`）

`modules/pplut_still/pilot_pplut_still.c`（1444 行）是 RAM-only 双层补丁：

### 3.1 AP 侧 — 5 组补丁（`apply_state()`, line 922）

| # | 组 | A6700 地址 / 内容 | 作用 |
|---|---|---|---|
| 1 | 节点 flag | PPLUT1–4 节点 @`0x4B800B8/158/1F8/298`，`+0x18/+0x28/+0x2E` 三字节 0→1 | 参数节点可用性 |
| 2 | fn80 getter | 4 处 `ldrb w20,[x0,#0x15..0x18]` → `#0x14` @`0x23214D0/508/540/578` | PPLUT 继承 PP11 属性 |
| 3 | Haita 规则计数 | 4 个 u32 `[4,4,5,4]`→0 @`0x450AD90/A0/B0/C0`（STILL_A/M/P/S 动作列表 +8） | 取消 still 模式对 PPLUT 值列表的裁剪 |
| 4 | is_lut_effective | 12 字节原子块 @`0x3216168` | LUT 生效判定 |
| 5 | IPC / display | 3 处 IPC 构造 + 2 处 display LUT 放行 | AP→CP 通道 |

### 3.2 CP 侧

- `cp_tanzaku_stub.c`（888 B）+ `cp_lv_stub.c`（2208 B），经 `gen_cp_stubs.py` 生成头文件
- 12 处 BL/B.W hook，直接调 MLUT_Pre / UpdateUser3D / EIGain / Post / VFX 传输
- 约 20 个 CP RAM 绝对地址
- git 历史标注为 **experimental**

### 3.3 关键:供体还有一组 feature manager 门

A6700 固件里存在完整的一套
`VAL_HAITA_FEATURE_MANAGER_model_diff_setting_log_shooting_setting_picture_profile_*_PPLUT1..4`
字符串（基础 4 个 + `MOVIE_MODE_TYPE_{LAX,ALCIN_UUD,SA,DZ,GS,PP,SP,ATOM,OT_UUD}` 各 4 个）。
A6700 模块的 Haita 补丁本质就是**绕过**这道门，而非删除门本身。

---

## 4. A7 C II 侧的成果

### 4.1 已确认的镜像事实（IDA 实测）

- **AP 启动链已移植**：hook `0x165CFC4`、island `0x51A6D00`、机型隔离（见 `docs/A7C2-PORT.md`）
- **CP uipc v4 写通道**：真机验证过（XN 0xD→0xF、cave `0xC63EA4`）
- **PPLUT 语义同源**：`sub_26A6F64` 里 `SUB W20,#0xC; switch 4 cases`，对应 PP=12..15
- **CP MLUT 管线存在**：`ddl_VfxSetMlutUser3D` 字符串 @`0x54E380`、函数 @`0x54E394`
- **CP still hook 三点**（唯一字节，可等长 BL 替换）：

| 用途 | A6700 | A7 C II | 目标函数 | stock 4B | 正确 BL 补丁 |
|---|---|---|---|---|---|
| XFER | `0x4758C0` | `0x481080` | `0x54D9C8` | `CC F0 A2 FC` | `E3 F3 0E F2`（→`tz_xfer_hook`） |
| REL0 | `0x475CE4` | `0x4814A4` | `0xBB2222` | `30 F3 BD F6` | `E3 F3 B6 F1`（→`tz_rel0_hook`） |
| REL1 | `0x475CEC` | `0x4814AC` | `0xBB31E0` | `31 F3 98 F6` | `E3 F3 BE F1`（→`tz_rel1_hook`） |

- CP 洞穴：form0 后只读段整体可执行，`0xC644A0..0xC65F24` 有全零洞穴；当前 TZ(`932 B`)+CC(`48 B`)+LV(`2360 B`) 等共占用 `3364/6788 B`
- CP RAM 与 MMIO（已对照 `work/a7c2_cp_orig.bin` 实测确认）：
  - `CP_SHM_BASE_VA = 0x0165A720`（`+0x68..+0x7C` 为 `l3d_lo/l3d_hi/reg_lo/reg_hi/l3d_sz/reg_sz`，`+0xC0 = 0x0165A7E0` 为 `lut_seq`，`+0xAF8/+0xAFC = 0x0165B218/21C` 为 `BasePicture` 值与标志）
  - `CP_VFX_CTRL_VA = 0x01A7E538`
  - HW/CLK MMIO（`0xF4009000..0xF4409000`、`0xF40010FC`）与 A6700 同构
  - 已修正早期 `gen_cp_stub.py` 将 `REL0`/`REL1` 全跳 `0xC644A0` 以及 `cp_tanzaku_stub_a7c2.c` 沿用 A6700 `0x015BF000`/`0x019CA038` 的错误

### 4.2 已修正移植的 AP 补丁（5+1 组全齐，待真机复测）

模块配置开关仍**默认 0**：

| 开关 | 补丁 | 修正后 A7 C II 地址 / 内容 | 修正前错误点（已清除） |
|---|---|---|---|
| `ap_gate` | `kIpcSites` 3 处（`set_base_picture_setting_i` + `set_disp_lut_i`） | `0x0352C6D8` (`A5 30 00 51`→`DA FF FF 17`), `0x0352C630` (`60 00 80 52`→`24 00 00 14`), `0x0352C5BC` (`21 30 9F 1A`→`C2 FF FF 54`) | 旧版只打 `0x352C6C4`（`B.HI 0x352C62C`），在 `w6!=0 && w7!=0 && pp>=12` 时构成死循环 |
| `displut` | `kDispLutSites` 2 处（显示 LUT 放行，可选） | `0x0352C5A0` (`C5 20 00 39`→`C0 20 00 39`), `0x034EBB00` (`00 01 00 54`→`09 01 00 54`) | 旧版未移植 |
| `lutgate` | `is_lut_effective` 完整 16B | `0x0303DE48..54`（含第 4 字 `cmp w0,#6` → `cmp w0,#4` `1F 10 00 71`） | 旧版只改前 12B，`w0=5/6` 判断差 2 |
| `nodeflags` | `PRM_setting_picture_profile` 值节点 v=12..15 `.data.rel.ro` | `0x059B2B70/2C28/2CE0/2D98`（PP11 在 `0x059B2AB8`，步距 `0xB8`），4 字节 `+0x04/+0x14/+0x26/+0x2C` `0→1` | 旧版改 `.bss` `0x07EEBFF8+0x30*i`（LUT link 结构体）并错改 `+0x28/+0x2E` |
| `fn80` | PPLUT1–4 getter 改读 `+0x20`（PP11） | `0x01BB97DC` (`+0x21`), `0x01BB97A4` (`+0x22`), `0x01BB976C` (`+0x23`), `0x01BB9734` (`+0x24`) → `14 80 40 39` | 旧版误改 `0x1BA0B0C/44/7C/B4`（非 `setting_picture_profile` 的 5 项无关组） |
| `haita` | `PRM_HAITA_setting_picture_profile_system_mode` 计数清零 | `.data.rel.ro` `0x05245DE8 (4), 0x05245DF8 (4), 0x05245E08 (5), 0x05245E18 (4)` → `0` | 旧版因看错镜像未移植，仅留失效的 `haita_scan=disabled` |

### 4.3 此前地址换算错误的根因总结

1. **供体对照错镜像**：`work/` 中早期脚本打开了 `work/a6700-unpack/a6700-appFw.so`（`.text` 整体偏移 `+0x28E180` 的另一构建），而非真实匹配 `Himpq-Pilot` 模块的 `work/a6700-unpack/appFw.a6700.so`。
2. **段偏移混淆**：`.data.rel.ro` 在 ELF 文件中的偏移是 `VA - 0x10000`（`PT_LOAD2` `p_vaddr=0x51b7718, p_offset=0x51a7718`），直接按 `VA` 去读文件错位 `0x10000` 字节，从而误判“静态镜像里全是 0 / 找不到”。
3. **单点移植遗漏上下文**：`nodeflags`、`fn80`、`ap_gate`、`is_lut_effective` 均未结合真实 `appFw.a6700.so` / `appFw.a7c2.so` 结构校验，导致早期 12 轮实机测试实际上未命中任何真正目标（且 `0x352C6C4` 存在死循环风险）。

---

## 5. 实测时间线（用户真机反馈）

| 轮次 | 配置 | 结果 |
|---|---|---|
| 1 | 初版 | `crop_patch_rc=-2` — 第二处 crop 地址算错 2 字节（`0xBB3A44`→`0xBB3A42`） |
| 2 | 修 crop | `state_area_conflict` — `0x01B80000` 运行时非空，改为运行时探测 state 区 |
| 3 | 自动探测 | `cp_install=ok applied=1`，但菜单无 PPLUT |
| 4 | 加节点诊断 | `node[0..3]` 首字段 3/4/5/6，是 LUT 连接节点不是 PP 值节点 |
| 5 | PP 值节点诊断 | `ppnode[0..3]` @`0x5ACD360/370/380/390`，v=12..15 |
| 6 | — | **crash**，无日志 |
| 7 | 安全版（默认关） | 抓到 `ppnode` 在拍照/电影两态字节一致 |
| 8 | Haita 扫描 | `haita=FAIL rc=-2` — 无精确 `[4,4,5,4]` |
| 9 | 宽松扫描 | 抓到候选但用户要求改 5 秒探测间隔 |
| 10 | 5 秒探测 | `act[0..9]`/`node`/`ppnode` 在两态**完全不变** |
| 11 | lutgate | `lutgate=ok`，菜单仍无 |
| 12 | fn80 | `fn80=ok`，菜单仍无 → **4 组全做完，结论性失败** |

多轮 crash 的教训最终在 §7 修正。

---

## 6. 此前误判“Haita 照搬不了”的勘误

### 6.1 勘误：A6700 Haita 计数区就在静态 `.data.rel.ro`，不是运行时 BSS

此前打开 `a6700-appFw.so`（或未减去 `PT_LOAD2` `VA - off = 0x10000`）误判 `0x450AD90/A0/B0/C0` 为全 0。在真实供体 `work/a6700-unpack/appFw.a6700.so` 中，文件偏移 `0x44FAD90/A0/B0/C0`（VA `0x450AD90/A0/B0/C0`）**静态即为 `[4, 4, 5, 4]`**，位于 `.data.rel.ro`。

### 6.2 勘误：A7 C II 存在完全同构的静态 `.data.rel.ro` `[4, 4, 5, 4]` 动作表

此前 §6.2 沿 `0x65A` 追到的 `0x5CDD688` 并非 `PRM_HAITA_setting_picture_profile_system_mode`。在 `work/a7c2-unpack/appFw.a7c2.so` 中，4 条动作结构体静态位于 `.data.rel.ro` `0x05245DE0/F0/E00/E10`，其 `+8` 偏移计数直接为：

- `0x05245DE8`: `4`
- `0x05245DF8`: `4`
- `0x05245E08`: `5`
- `0x05245E18`: `4`

`.data` 指针表 `0x05D830E0..F8` 按 `0x05245E00(5), DE0(4), E10(4), DF0(4)` 引用这 4 项（与 A6700 完全同构），可通过 `api->memory_patch`（`mprotect` 覆盖 `PT_LOAD2`）直接写入 `0` 解锁。

### 6.3 结论修正

在真机上尚未测试过命中正确地址的完整 5 组 AP 补丁；此前第 1–12 轮的失败**不能**作为“A7 C II 必须逆向菜单装配 / `model_index` 才能开启菜单”的证据。应先用修正后的本模块在安全配置下复测 AP 菜单与值列表（如仍有缺失，再结合 `feature_manager` / `cine-ei` 进一步排查）。

---

## 7. 崩溃真因修正（重要）

**此前判断"读运行时 BSS 会崩"是错的。**

调用顺序是 `log_nodes → log_pp_nodes → log_actions`。日志每次停在 `ppnode[0]@0x5acd360->0x7f...` 之后——真正崩溃点是 `log_pp_nodes()` 把 `entry[0..7]` 当作**运行时堆指针**解引用、再读 0x40 字节。堆指针在被释放/重分配时读取会触发 AP 异常。`0x5CDD688` 位于 filebacked 固定数据段，根本还没执行到。

已修复：删掉 heap deref，只读固定节点槽的 0x10 字节；并修复 `read_config()` `512B` 缓冲区读 1147B `config.txt` 时触发 `PILOT_STATUS_RANGE (-3)` 的问题（扩容至 `4096B` 并修复无末尾换行解析边界）。已完成 AP 5+1 组与 CP Stub（`REL0`/`REL1` 目标、SHM `0x0165A720`、`CP_VFX_CTRL_VA` `0x01A7E538`）的全面修正；当前产物 SHA-256 `0a8515fc5064cfed80dce7b53e93ab977c65a44e94276407760a3c4b85c931e1`（70,992 B，`<= GLIBC_2.17`），静态校验 `work/verify_pplut_a7c2_module.py` 全 PASS。

**经验**：这台相机上真正危险的是①大范围 `memory_read` 盲扫、②解引用运行时堆指针；固定 filebacked 数据段的定点读取与经 `mprotect`（`PT_LOAD2`）的 `.data.rel.ro` 补丁是可控的。

### 7.2 第二次实测问题定位：菜单可选但预览/拍摄 LUT 未生效

根据实测日志（`@H:\pilot\modules\pilot_pplut_still_a7c2\module.log`）与反馈，AP 5+1 组补丁与 `cp_install=ok` 均正常，`node[0..3]` 已翻转为 `f04=01 f14=01 f26=01 f2c=01`，相机 `PPLUT1–4` 菜单已可见并可选，但实时取景预览与拍摄出图均未应用 LUT，且共享内存 `state_va=0x1b80000` 读取为 `magic=0`（无 `tz` 日志）。对比 A6700 供体模块（`Himpq-Pilot/modules/pplut_still/`）与 `work/a7c2_cp_orig.bin` 后，确认缺失四项关键机制：

1. **缺少 CP 色彩路由与 Gamma 放行（`cc_route` + `Gamma` probe）**：
   - 原厂 CP 在静态拍照模式下会拦截 3DLUT 色彩路由与 Gamma 路径；A7 C II 上对应位置已精确校对为 `A7C2_CC_ENTRY_VA = 0x0023FBF8`（重定向至 `A7C2_CC_ROUTE_VA = 0x00C64854`，分支到 `0x0023FEB0` / reject `0x0023FF4C`）及 `A7C2_GAM_PROBE_VA = 0x0042B220`（`30 B1 -> 00 BF`）。
2. **缺少静态 LiveView LUT stub（`cp_lv_stub_a7c2.c`）**：
   - 原模块仅移植了拍照抓拍路径的 `cp_tanzaku_stub_a7c2.c`，未移植实时取景 VFX0+MLUT 管线（共 9 个 hook：`START 0x004D0F52`、`END 0x004D0BA4`、`GUARD0..4`、`VDF 0x001F9CC8`、`POOLSEL 0x00B1F5A6`，以及 A7 C II 专有的 `LV_RCHV_FLAG_ID = 0x3C`、`0x0110F73C`、`0x01B1DF9A`、`0x01A52B04`、`0x01A533A4`、`0x01A56514` 等地址），导致预览画面无 LUT。
3. **CP stub 状态区缺少 D-cache 清理（ARMv7-A `DCCMVAC`）**：
   - CP 将 `tz`/`lv` 运行态写入 `0x01B80000` / `0x01B80100`，但 AP 通过 `/dev/pcidma` 直接读 DRAM，未清理 CP D-cache 会导致 AP 侧长期看到 `magic=0`。已在 `cp_tanzaku_stub_a7c2.c` 与 `cp_lv_stub_a7c2.c` 中加入 `mcr p15, 0, p, c7, c10, 1`（`dcache_clean_range`）。
4. **缺少运行期状态与自动重装诊断**：
   - 已移植 `log_diag_snap()`（打印 AP `sm/lg/dl/pp/slots` 与 CP `bp/ulut/useq/vc/cc_br/gam_w0/tz_w0/lv_w0`，仅在状态变化时输出）与 `log_lv_state()`（`lv md=...`），并在 `watchdog()` 中检测 `A7C2_CC_ENTRY_VA` / `kA7C2TzHookVa[0]` / `kA7C2LvHookVa[0]` 是否被 CP 回退，回退时自动触发重装。

已完成全量修复并重新编译，当前产物：
- `Pilot/build/pilot_pplut_still_a7c2.so`：SHA-256 `47f9f296d21b1206e08c85e31d908f629ee9c625bbb5b73fc81788ab391aec01`（`71,944 bytes`，`<= GLIBC_2.17`）
- `work/verify_pplut_a7c2_module.py`：全部校验通过（`RESULT: PASS`）

### 7.3 第三、四次实测定位：VDF 拦截条件与快门后状态捕获

第 3、4 次实测（`@H:\pilot\modules\pilot_pplut_still_a7c2\module.log`）确认：
1. **快门约 2s 后灰屏排查**：`CC_TARGET_VA = 0x0023FEAC`（移除 `0x9400`）已写入新固件，但快门约 2s 后仍出现灰屏；因旧版 `log_state()` 仅在 `loads`（`w[15]`）变化时输出，错过了 `xfer=2` / `tz_post_if_match` 等后续状态，已在 `pilot_pplut_still_a7c2.c` 改为在 `xfer`/`loads`/`flags`/`rc` 任一变化时输出，并配合 `lv=0` / `crop=0` 二分定位。
2. **预览时撕裂、半按快门消失**：第 4 次日志直接抓到 `vdf=1094/0(0,0)`——`lv_vdf_update_hook`（`0x001F9CC8`）调用 1,094 次，但因 `desc[0x68/4] == 1u` 条件在 A7 C II 预览下从未成立而拦截 0 次。已在 `cp_lv_stub_a7c2.c` 移除 `desc[0x68/4] == 1u` 限制，改为按活跃缓冲 `desc[0] == st->w[36]` 与高位 `desc[1]` 直接拦截，并无条件记录实际 `desc[0]`/`desc[1]`/`desc[0x68/4]`。

### 7.4 第五次实测（`lv=0, crop=1`）定位：`TZ_HOOKS` Release 挂钩点修正

第 5 次实测以 `lv=0, crop=1` 验证通过：3 次快门拍摄均正常不灰屏（`tz` 记录 `xfer=1,2,3 loads=1,2` 与 `sm=2 -> sm=4 -> sm=2`），证明 `tz` + `cc` + `crop=1` 与拍摄主流程本身无异常，同时新日志暴露 `reg=20dd8b80,0`（`st->w[13]` flags 恒为 `0`），即 `tz_rel0_hook`/`tz_rel1_hook` 从未触发。

对照 `work/a7c2_cp_orig.bin` 反汇编确认：
- 原挂钩地址 `0x004812D0` / `0x004812F8` 仅位于 `AcquireMain`（`0x004810F4`）调用 `0x54E73C` 失败时的错误清理分支；
- 正常 Tanzaku Release 函数位于 `0x00481444`，其中 `0x004814A4`（`bl 0x00BB2222`）与 `0x004814AC`（`bl 0x00BB31E0`）才是正常 VFX 释放点。
- 因正常释放点未挂钩，`tz_post_if_match()` 从未执行（`FW_MLUT_POST` 未调用、`tz.w[3]` 残留非零），导致 `lv=1` 拍摄后恢复 LiveView 交互时（约 2s，`sm=4 -> sm=2`）触发 CP 异常灰屏。

已完成修复：
- `gen_cp_stub.py`：将 `TZ_HOOKS` 的 `REL0`/`REL1` 由 `0x004812D0`/`0x004812F8` 改挂 `0x004814A4`/`0x004814AC`；
- `cp_tanzaku_stub_a7c2.c`：在 `tz_post_if_match` 清零 `st->w[3]` 后补充 `dcache_clean_range(st, sizeof(*st))`；
- 已重新生成 `a7c2_cp_stub.h`、重编 `pilot_pplut_still_a7c2.so`，并通过 `work/verify_pplut_a7c2_module.py` 校验。

---

## 8. 当前产物与部署

### 8.1 文件

- `Pilot/build/pilot_pplut_still_a7c2.so` — AArch64、GLIBC≤2.17、无 TEXTREL，导出 `pilot_module_init` + `pilot_module_model_a7c2`
- `Pilot/modules/pplut_still_a7c2/config.txt`
- 源码/生成脚本：`pilot_pplut_still_a7c2.c`、`cp_tanzaku_stub_a7c2.c`、`cp_lv_stub_a7c2.c`、`gen_cp_stub.py`、`build.sh`、`a7c2_cp_stub.h`

### 8.2 默认配置（`enable=0 / cp=0` 安全侧）

```
enable=0
cp=0
cc=1
lv=1
haita=0
lutgate=0
nodeflags=0
fn80=0
displut=0
mode=0
crop=1
```

### 8.3 分阶段诊断配置

阶段 1（仅 AP 5+1 组验证，不动 CP）：

```
enable=1
cp=0
haita=1
lutgate=1
nodeflags=1
fn80=1
displut=1
```

预期日志：`haita=ok` → `lutgate=ok` → `nodeflags=1 app=16 sk=0 fail=0` → `fn80=ok` → `displut=ok` → `ap_gate=ok`。

阶段 2（确认 AP 稳定及菜单/值节点生效后，开启 CP 注入与完整 `cc`/`lv`）：在已有的 SD 卡配置上保持 `cp=1`（`cc=1` 与 `lv=1` 模块内默认即为 `1`，也可显式写入 `config.txt`），更新 SD 卡中的 `pilot_pplut_still_a7c2.so` 后上机测试，观察 `cp_install=ok`、`diag sm=...`、`lv md=...` 与拍摄时 `tz magic=545a4d4c loads=...`。

### 8.4 回滚

全部为 RAM 补丁，拔电池/断电重启即恢复原厂。或从 `modules.json` 移除该行。

---

## 9. 下一步验证计划

| 阶段 | 内容 | 目标 | 风险 |
|---|---|---|---|
| **1. AP 修正版真机验证**（已通过） | `enable=1 haita=1 lutgate=1 nodeflags=1 fn80=1 displut=1` | 5+1 组 AP 补丁均 `ok`，菜单出现 `PPLUT1–4` 且可选，`node[0..3]` 为 `01` | 低 |
| **2. CP CC+TZ+LV 完整版真机验证**（当前） | 替换 SD 卡上的 `pilot_pplut_still_a7c2.so`（无需改现有 `config.txt`，默认 `cc=1 lv=1`），切换至 `PPLUT1–4` 预览并拍摄 | 观察 `diag sm=... bp=... ulut=... cc_br=...`、`lv md=...` 与 `tz magic=545a4d4c` 日志，确认预览与照片 LUT 均生效 | 中（含 CP stub；可先加 `lv=0` 或 `cc=0` 二分定位） |

---

## 10. 工具脚本清单

均在 `work/`：

| 脚本 | 用途 |
|---|---|
| `scan_pplut_a7c2.py` | 跨机字节签名映射 |
| `scan_cp_calls.py` | Thumb BL/B.W 调用扫描 |
| `ida_a7c2_cp_hooks.py` / `ida_cp_hook_context.py` | CP hook 定位与反汇编 |
| `find_a7c2_fn80.py` | getter 组扫描（最终定位 fn80） |
| `find_picture_profile_gate.py` | feature manager PPLUT 门定位 |
| `trace_haita_rule.py` / `dump_a6700_haita_table.py` / `dump_a6700_tables2.py` | A6700 Haita 结构解析 |
| `check_a7c2_segments.py` | VA→段/偏移校验 |
| `verify_pplut_a7c2_module.py` | 编译产物内嵌补丁字节校验 |

IDA 实例：`ida-36192` = A7C2 appFw（VA=IDA 地址），`ida-30264` = A7C2 CP（VA = 文件偏移 + 0x108000）。

---

## 11. 相关文档

- `docs/A7C2-PORT.md` — Pilot 框架移植
- `docs/a7c2/A7C2-CP-PATCH-REVIEW.md` / `A7C2-CP-PATCH-STATUS.md` — CP 补丁
- `work/cineei/cine-ei-gate-2026-10-23.md` — 同类机型门控分析
- `Himpq-Pilot/modules/pplut_still/` — 供体模块
