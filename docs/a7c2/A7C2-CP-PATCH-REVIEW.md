# A7 C II CP 补丁（形态 0）复核报告

日期：2026-11-30
对象：`Pilot/patch/cp/a7c2_uipc_v4/`、三份 `patch.a7c2*.json` 的 `cp.patch`、
`Pilot/patch/pilot_cp_mem.c` 的 CP 写通道、新增的活体探测模块 `Pilot/modules/cp_probe/`
方法：静态反汇编（capstone / IDA）+ 段表逐字节解析 + 与 A6700 同源补丁对照
结论：**机制正确，但布局错误；其中状态页覆盖自身代码必然导致真机 CP panic，当前补丁不能刷。**

---

## 0. 一句话结论

`0xD→0xF` 让 cave 可执行这一步是**对的**（段表已核实 cave 落在 `0xD` 那个
readonly-data 段里）；hook/分支/`osal_msg_size` 也都对。**但补丁自己的状态页
`0xC64180` 落在 handler 代码内部**（它是 `ver==4` 分支的入口），每次调用末尾写
16 字节状态页就会把那 16 字节指令换成 `'PTCH'` 魔数。于是：探测帧成功 → 写状态页 →
第二条帧（第一条真正的写）跳到 `0xC64180` 执行 `muls r0,r1,r0; str r4,[r2,r1]…` → CP 崩。
另外 `SELF_END 0xC641A4` 比补丁实际结尾（`0xC64218`）短 116 B，白名单放行了补丁尾部的
可写区间。

| 项目 | 判定 |
|---|---|
| VA = 文件偏移 + `0x108000` | ✅ |
| `0x4EC` 是 readonly-data 建表调用，覆盖 `0xC30000..0x10C6B84` | ✅ |
| `0xD→0xF` 只翻转 XN（L2 `0x63F→0x63E`） | ✅ |
| hook 点字节 / 唯一性 / 三条分支目标 | ✅ |
| `osal_msg_size = 0xBEC28E`，`blx r3` 调用方式 | ✅ |
| v4 帧格式与 `classify_range` 逻辑 | ✅ |
| **状态页 `0xC64180` 与 handler 代码重叠** | ❌ 致命 |
| **`SELF_END 0xC641A4` < 补丁实际结束 `0xC64218`** | ❌ 白名单漏洞 |
| `length==0` 探测分支 return 时不写状态页 | ⚠️ 已知，已用 length=20 绕过 |
| 白名单仍沿用 A6700 的 CODE/DATA 边界 | ✅ 已按 A7 C II 段表校正 |
| A6700 同源补丁本身未实机验证 | ⚠️ 前提未闭合 |

前两处致命/漏洞项已在 2026-11-30 修复并真机验证，细节见 §8。

| 项目 | 判定 |
|---|---|
| **状态页 `0xC64180` 与 handler 代码重叠** | ❌→✅ 移到 `0xC64220`，真机 `PTCH` ACK，旧槽代码完整 |
| **`SELF_END 0xC641A4` < 补丁实际结束 `0xC64218`** | ❌→✅ 改为 `0xC64240` |
| 窗口表未按 A7 C II 段表 | ⚠️→✅ `EXEC 0x128000..0x10C6B84` / `DATA 0x10C7000..0x1B85F5C` |

---

## 1. XN 机制复核（这一步是对的）

### 1.1 段表在哪里

boot 代码 `0x1083BC` 调 `memcpy(0x108DA0, 0x128000, 0x17C)`——把**文件偏移
`0x20000`（VA `0x128000`）处的 0x17C 字节段头**搬到工作区 `0x108DA0`。
`0x1083C0..0x1083D8` 再把其中的代码 PA 基址 `0x128000` 放到 `[sp,#0xC]/[sp,#0x10]`。

### 1.2 映射调用序列（`0x1084B8..0x108528`）

| 调用点 | r3 | VA | size | 结束 | 段 |
|---|---|---|---|---|---|
| `0x1084B8` | 2 | `0x108000` 起 | 计算得到，未展开 | — | 引导自身 |
| `0x1084D4` | **0xF** | `0x128000` | `0xB07490` | `0xC2F490` | code/header |
| `0x1084F0` | **0xD** | `0xC30000` | `0x496B84` | **`0x10C6B84`** | readonly-data |
| `0x108508` | `0xC` | `0x10C7000` | `0x142AA0` | `0x1209AA0` | initialized-data |
| `0x108520` | `0xC` | `0x120A000` | `0x97BF5C` | `0x1B85F5C` | runtime |

与 `a7c2-re/docs/firmware/cp-loading/README.md` 的段表（`0xc30000..0x10c6b84`、
runtime 上界 `0x1B85F5C`）逐字节吻合。cave `0xC63EA4` 与状态页 `0xC64180`
都在 `0xD` 那一段里。
（注：段表里 initialized-data 的 size 是 `0x142AA0`，比文档写的文件对齐上界
`0x1208B80` 多 `0xF20`；不影响本结论，但说明文档段表与运行期段表并非同一口径。）

**四个段都是 identity 映射（PA = VA）**：每段的 PA 是 `头字段 + 代码 PA 基址`，
而 `0xB08000 + 0x128000 = 0xC30000`、`0xF9F000 + 0x128000 = 0x10C7000`、
`0x10E2000 + 0x128000 = 0x120A000`，恰好都等于各自的 VA。这条对 DMA 读通道
很重要：CP 的 VA 与本地 PA 是同一个数，`/dev/pcidma` 只需决定要不要加
`0x800000000` 远端窗口前缀，不存在"VA 到 PA 还要换算"的问题。

### 1.3 0xD→0xF 的位级效果

`0x108768` 把 r3 解码成描述符：`r5 = ubfx(r3,1,1)` 独占写 L2 描述符 bit0
（XN），`0x632` 常量给其余固定位，最后 `eor #1` 反相。模拟结果：

```
r3=0xD -> L2 0x63F (XN=1)
r3=0xF -> L2 0x63E (XN=0)
```

同时构造的 L1 模板 `r1`（`0x18C1E` vs `0x18C0E`，差 bit4）在 `size != 0` 的
L2 路径上于 `0x108834` 被 `size` 覆盖，不参与建表；L1 表项在 `0x1088E8`
由 L2 表基址 + 旧项高位 + bit0 重新拼出。所以 **0xD→0xF 对内存属性的实际影响
只有 L2 bit0（XN）**，AP/B/C 位不变。

建表函数对整个 `0x496B84` 范围逐页写同一 L2 模板，跨 4 KiB 页的
`0xC63000/0xC64000` 两页都会被改成 XN=0，原来“跨页执行”的担心在形态 0 下自然消失。

---

## 2. hook 与协议复核（这一步也是对的）

### 2.1 hook 点确实是 route `0x90030001` 的接收任务

函数入口 `0x4B3A7C`：

```
4b3a86  movs r4,#1
4b3a96  movt r4,#0x9003      ; r4 = 0x90030001  ← route
4b3a9e  mov  r0,r4           ; osal 收消息(route, &msg, timeout=-1)
```

`0x4B3B74` 处的发送封装同样用 `0x90030001`。所以主机 `osal_snd_msg(0x90030001)`
确实进这个循环，`r6 =` 消息指针（`0x4B3ABC ldr r6,[sp]`），`msg[0]` 是命令字节。

### 2.2 原始指令与分支目标

```
4b3b0a  30 78   ldrb r0,[r6]
4b3b0c  18 b1   cbz  r0, 0x4B3B16
4b3b0e  05 28   cmp  r0,#5
4b3b30  26 20   movs r0,#0x26 ; blx 0x5E1F58   (与 0x4B3B04 的 blx 0x5E23B4 配对，按形状推断为解锁)
4b3b36          ldr r1,[sp] ; bl 0x565300     (r0=route, r1=msg，按形状推断为 osal_free_msg)
```

- `30 78 18 b1` 全镜像唯一（1 处）。
- hook 内三条 `b.w` 经 GNU ld 生成的 veneer 落地：
  `0xC641E8→0x4B3B17`、`0xC641F4→0x4B3B0F`、`0xC64200→0x4B3B31`，全部正确。
- 尾部 `b.w orig_free_msg` 落到 `0x4B3B30`，与 `0x4B3B04` 的加锁配对。
- `osal_msg_size` 在 `0xBEC28E`：`cbz r0; ldr r0,[r0,#-8]; bx lr; …`，
  与 A6700 逐字节相同；`movw/movt + blx r3` 规避 ld 生成 ARM 状态 `blx` 的坑是对的。

### 2.3 v4 帧

主机 `pilot_cp_mem.c:469-484` 填 `7E 04 00 00 | seq | addr | size`，
`size==0` 时再补 `seq@16`；CP 侧 `cp_patch_apply` 解析 `length-8` 的 entry、
`classify_range(dst,0)` 返回 `BAD_WIDTH(7)`——探测/写帧链路自洽。
`run_entries` 的 validate/apply 两遍、DACR manager、DCCMVAC、ICIALLUIS 与源码一致。

---

## 3. 致命问题：状态页覆盖了 handler 自己

### 3.1 事实

| | A6700（对照） | A7 C II（当前） |
|---|---|---|
| handler 长度 | **568 B**（`0x238`） | **884 B**（`0x374`） |
| cave | `0xC12D68` | `0xC63EA4` |
| 状态页 | `0xC12FA0`（= cave+`0x238`） | `0xC64180`（= cave+`0x2DC`） |
| `SELF_END` | `0xC12FC0`（= cave+`0x258`） | `0xC641A4`（= cave+`0x300`） |
| 状态页 vs 代码 | 在 handler **之后**，不重叠 ✅ | 在 handler **中间**，重叠 ❌ |

A6700 的 568 B handler 与 `0x238` 状态页偏移严丝合缝；A7 C II 的 884 B 明显
超出了照抄来的 `0x2DC/0x300` 布局。

### 3.2 反汇编证据

`patch.bin`（884 B，起始 VA `0xC63EA4`）偏移 `0x2DC` 处就是 `0xC64180`：

```
0xc6404a  cmp   r5,#4
0xc6404c  beq.w 0xc64180        ; r5 = msg[1] = ver → v4 分支入口
...
0xc64180  ldrh  r2,[r0,#2]      ; ← STATUS_VA 正好落在这条
0xc64182  ldr   r1,[r0,#4]
0xc64184  mov   r7,r1
0xc64186  cbnz  r2,#0xc641c8
0xc64188  add.w r5,r0,#8
0xc6418c  sub.w r1,r3,#8
```

而 `record_and_wipe` 每次都把 `{magic, seq, result, target}` 16 字节写到
`0xC64180`（`patch_handler.c:239`、`0xC64078` 处 `mov.w r1,#0x4180` 可见）：

```
写入后 0xC64180: 48 43 54 50 11 11 00 00 07 00 00 00 00 00 00 00
按 Thumb 执行:  muls r0,r1,r0 / str r4,[r2,r1] / asrs r1,r2,#4 / ...
```

### 3.3 崩溃时序

1. 主机首次写 code → `cp_uipc_probe_v4_locked()` 发 20 B `size=0` 帧。
2. CP 走 `ver==4` → 执行 `0xC64180` 校验 → `BAD_WIDTH(7)` → 写状态页**覆盖** `0xC64180..0xC6418F` → ACK。
3. 主机判定 v4，发第一条真正的写帧。
4. CP 再次 `beq.w 0xC64180` → 执行 `'PTCH'` 垃圾 → 写随机地址/取指异常 → **CP panic（灰屏）**。

这解释了为什么 host 测试“单次调用”全部通过：`tmp/cp_handler_host_test.c`
每次只调一次、而且 host 上状态页是独立 mmap，不会破坏任何东西。

也解释了形态 1 真机“调用 UIPC 补 RAM 时 panic”：形态 1 未解决 XN 会先崩；
即使解决了 XN，这个布局问题也会让形态 0 以同样方式崩。

### 3.4 SELF 窗口不足（顺带的白名单漏洞）

`SELF_END 0xC641A4 = cave+0x300`，而补丁实际结束 `0xC64218 = cave+0x374`。
未覆盖的 `0xC641A4..0xC64218` 里有 seq 检查、`bl`、`ldr` 和 3 个 veneer：

```
0xc641a4  cmp r7,#0          ← SELF_END 落在这里
0xc641e8  bx pc              ← veneer 1
0xc641f4  bx pc              ← veneer 2
0xc64200  bx pc              ← veneer 3
```

`classify_range` 的 `addr >= SELF_END` 分支会放行主机对这段的写入，等于允许覆盖
补丁自己的分支 veneer（主机可信时不会主动触发，但白名单语义已破）。

---

## 4. 其他风险（不阻塞，但应记录）

1. **`length==0` 分支直接 return**（`patch_handler.c:170-171`），不写状态页 →
   该路径下主机必然超时。现方案靠 `osal_msg_size` 传真实长度规避。
2. **`osal` 长度若按 4/8 对齐**，非 4 倍数 size 的写帧会让 `length-8` 多出
   1–3 字节，`run_entries` 末尾 `end-p < 6` → `BAD_LENGTH(1)`。需要真机确认
   `osal_msg_size` 返回的就是 `valloc` 请求值。
3. **长临界区**：`cp_patch_apply` 在 route 任务的锁 38 内执行 `cpsid i` +
   逐字节写读回 + DCCMVAC/ICIALLUIS，2048 B 一次可能要数 ms；`record_and_wipe`
   还会再跑一遍 `run_entries`（又一次 DACR/ICIALLUIS）。实时性/看门狗风险。
4. **白名单边界照抄 A6700，与 A7 C II 段表错位**：
   - `EXEC` 窗口 `0x128000..0x11D8000` 实际横跨 code/header（`0x128000..0xC2F490`）、
     readonly-data（`0xC30000..0x10C6B84`）和 initialized-data 的前约 1.1 MB
     （`0x10C7000..0x11D8000`）——后两者不是"代码"，却被当作 code 放行写；
   - `DATA_START 0x11DA000` 落在 initialized-data（`0x10C7000..0x1209AA0`）内部，
     所以 init 的 `0x10C7000..0x11D8000` 只能走"code"窗口；
     `0x11D8000..0x11DA000`（8 KiB）两个窗口都不覆盖；
   - `DATA_END 0x1ACF674` 比 runtime 上界 `0x1B85F5C` 短约 730 KiB，
     runtime 尾部写不进。
   - 对"写 code 区"这个当前唯一用途没有影响，但安全边界与真实段表不对齐：
     写 initialized-data（RTOS 活对象）会被当成普通代码放行。
5. **A6700 同源补丁从未实机验证**（`A7C2_CP_NOTES.md` §5.2 自述），
   `classify_range`/DACR 语义在本机都是外推。
6. **镜像完整性/签名校验未确认**：B0 按 FAT 读 `cpapp-b.bin` 到暂存，
   `cp-loading` 文档没有提到校验步骤；但若 CP 启动自检或 B0 校验整镜像，
   任何字节改动都会导致拒绝加载。A6700 同法补丁也未验证过这一点。
7. **`0x7E` 命令字占用未审计**：hook 在 `msg[0]==0x7E` 时接管并跳过原
   `cmp r0,#5 / cmp r0,#2` 分发；若该 route 上别处也用 `0x7E` 发业务消息，
   那些消息会被吞掉（补丁回 `BAD_LENGTH` 后直接 `free`）。

---

## 5. 修复建议

### 5.1 最小改动（先让真机能跑）

以 handler 实际长度 884（`0x374`）为准，照 A6700 的“状态页紧跟代码、SELF 再包 0x20”：

```c
/* patch_handler.c */
#define PATCH_BYTES   884u                      /* patch.bin 实际长度 */
#define SELF_START    0x00C63EA4u
#define PATCH_END     0x00C64218u               /* SELF_START + 0x374 */
#define STATUS_VA     0x00C64220u               /* PATCH_END 向上 16 对齐 */
#define SELF_END      0x00C64240u               /* STATUS_VA + 0x20 */
```

```c
/* pilot_cp_mem.c */
#define PILOT_CP_SELF_END     0x00C64240ull
#define PILOT_CP_UIPC_STAT_VA 0x00C64220ull
```

`0xC64218..0xC64240` 仍在零区（零区长到 `0xC65F24`），安全；主机 probe 用
`SELF_END` 作 dst，`size=0` 时不会碰它。

### 5.2 更稳的做法（防再次漂移）

1. `link.ld` 里代码段后留出状态页并导出符号：

   ```ld
   .patch 0x00c63ea4 : {
     *(.hook) . = ALIGN(4); *(.text*)
     . = ALIGN(16);
     cp_patch_end = .;
     . = . + 0x20;           /* 状态页 */
     cp_patch_status = cp_patch_end;
     . = . + 0x20;
     cp_patch_self_end = .;
   }
   ```

2. 构建脚本从 `patch.elf` 读 `cp_patch_end`，把 `STATUS_VA/SELF_END` 写进
   spec（`meta`）和 host 侧生成的头文件；`pilot_cp_mem.c` 不再硬编码。
3. 生成 spec 时加断言，杜绝同类问题：

   ```python
   assert CAVE + len(patch_bin) <= STATUS_VA
   assert STATUS_VA + 0x20 <= SELF_END
   ```

4. 改完重算三份 `patched_sha256`（handler 内容变了），重新生成
   `patch.a7c2{,-b24,-b14}.json` 的 `cp.patch`。

### 5.3 刷写前的验证动作

- `tmp/cp_handler_host_test.c` 增加**连续两轮**用例：probe（length=20）后紧接写帧，
  中间不 `memset(STATUS_VA)`，并把 `patch.bin` 拷进一块从 `0xC63EA4` 起 mmap 的区域，
  断言 `0xC64180..0xC6418F` 未被改动——不改代码前这个断言会失败，正好复现问题。
- 修好后先用 `gen_patch.py` 的逐字节校验 + `Pilot/patch/on_camera.py --cp-check`
  确认相机仍在原厂，再按 `A7C2-CP-PATCH-STATUS.md` §6 的流程刷形态 0。

---

## 6. 活体探测：把上面的推理换成实测

静态分析能证明"地址/字节/布局"，但证明不了四件事：`0xD→0xF` 是否真让 XN 变 0、
cave 运行时是否仍空闲、相机当前跑的是哪一版、状态页写到底落在哪。这四件都能用
AP 侧已有的读通道（`/dev/pcidma`）直接量出来，不需要 CP 配合。

新模块 `Pilot/modules/cp_probe/`（只读，无写入、无 uipc）：

1. 用两个字节精确的锚点（`0x108000` boot 头、`0xC63E64` readonly 代码）校准
   `/dev/pcidma` 的地址域（裸地址 vs `0x800000000` 远端窗口）；
2. 读段头、hook 点、`osal_msg_size`、cave 全段（8,320 B）、状态页；
3. 从 CP 全局 `0x108F1C` 取 L1 表基址、从 `0x108D98` 取 L2 池，直接走
   L1→L2，打印 `0xC63EA4` / `0xC64180` / `0x4B3B0A` / `0x128000` 页的
   **真实 XN/AP/B/C/TEX/domain**；
4. 可选扫 readonly-data 全段找零区、可选连续采样判断 cave 是否被偶尔使用。

于是复核结论里"未验证"的两项可以直接闭环：

| 原未验证项 | 用 cp_probe 判定 |
|---|---|
| 形态 0 的 XN 改动是否真让 cave 可执行 | 原厂应读 `xn=1 NOEXEC`；刷形态 0 后同页应 `xn=0 EXEC` |
| cave 零区运行期是否空闲 | `cave: all zero -- still free` vs `IN USE?` |
| 状态页是否与代码重叠 | 刷修复版后 `0xC64220` 出现 `PTCH`、`0xC64180` 仍是 `42 88 41 68` |
| 相机当前是哪一版 | `hook: state=stock / form0-hook / other` |

细节与判读表见 [modules/cp_probe/README.md](../../modules/cp_probe/README.md)。
宿主侧已用原厂镜像 + 构造页表跑通逻辑自测（`test_host.c`），本机未交叉编译。

---

## 7. 复核用脚本

本次复核新增的一次性脚本（`work/`）：

| 文件 | 用途 |
|---|---|
| `work/dump_cp_header.py` | 解析 `0x128000` 处 0x17C 段头 |
| `work/dump_segtable.py` | 看 `0x108DA0` 工作区结构（运行时才填，静态全零） |
| `work/dis_boot3.py` | 反汇编 `0x108360..0x1084C0` 建表调用序列 |
| `work/dis_hook.py` | hook 点原始指令、`osal_msg_size`、锁/释放函数 |
| `work/dis_task_entry.py` | 确认 `0x4B3A7C` 任务的 route 是 `0x90030001` |
| `work/dis_patch.py` | 线性反汇编 `patch.bin`（VA 从 `0xC63EA4` 起） |
| `work/show_clobber.py` | 演示状态页写入后 `0xC64180` 变成什么指令 |
| `work/scan_route.py` | 扫全镜像 `movw/movt` 找 `0x90030001` |
| `work/vt_check.c` / `work/vt_check2.c` | 复核段表 identity（`PA = VA`）的算术 |

活体探测模块（相机侧，只读）：

| 文件 | 用途 |
|---|---|
| `modules/cp_probe/pilot_cp_probe.c` | 地址域校准 + 字节探针 + L1/L2 页表解析 |
| `modules/cp_probe/build.sh` | aarch64 交叉构建（产物 `build/cp_probe.so`） |
| `modules/cp_probe/config.example.txt` | 可选零区扫描 / 多次采样开关 |
| `modules/cp_probe/test_host.c` | 宿主侧逻辑自测（伪造 CP 内存 + 构造页表） |
| `modules/cp_probe/README.md` | 部署、日志判读、如何用实测结果定补丁参数 |
| `modules/cp_write_test/` | 一次性写通道验收（4/64/256/1024/2048 B + 状态页核对） |

---

## 8. 真机验证结果（2026-11-30）

修复后按「还原基线 → 刷形态 0（校正窗口）→ 断电重启」走完，
`cp_probe`（只读）与 `cp_write_test`（一次性写）给出的实测读数：

### 8.1 形态 0 生效

基线 b14（`30a59552…`），刷入后 patched SHA `93ad4193…`；`cp-check` 显示
`installed`，断电重启后开机与拍摄正常。

```
flag-patch: 001084ec = mov r3,#0xF (form0, readonly_data XN=0)
boot-remap: 001084f4 = stock (ldr r2,[r4,#0x13c]) -- no form1 hook
hook: 004b3b0a bytes=b0f3cbb1 state=hooked
cave: head=30787e28 nonzero=828 patch[0..884)=828 tail=0
page cave va=00c63ea4 ... l2[63]@01b8c58c=00c6363e xn=0 ... EXEC
```

cave 可执行来自 `0x4EC` 的 flag（`0x00C6363E`，XN=0），不是形态 1 的
boot 重映射；`0x4F4` 回到 stock、`0xC65E00` 的 52 B stub 清零。

### 8.2 状态页修复

```
canary DEADBEEF -> 0
canary readback deadbeef OK
size    4/64/256/1024/2048: patch/readback/restore OK
status 00c64220 = 50544348 PTCH (ACK ok)
old-status 00c64180 = 42884168 handler-code-intact
```

状态页 ACK 落在 `0xC64220`，而 `0xC64180`（原状态页位置、`cp_patch_apply`
的 v4 分支入口）保持 `42 88 41 68` 不变——§3 的致命问题已闭环。
2048 B 是单帧上限（`PILOT_CP_UIPC_V4_INLINE_MAX`），整条 DACR/cache/读回
路径都通过。

### 8.3 窗口校正

`patch.bin` 反汇编确认：`EXEC_END 0x10C6B84`、`DATA_START 0x10C7000`、
`DATA_END 0x1B85F5C`；host `pilot_cp_mem.c` 的 `CODE_END` 同步为
`0x10C6B84`。host 的 data 路径（pcidma 直写）**不做**段窗口限制——地址由
模块决定，这是有意保留的能力（写页表等需要它），因此 `classify_range` 的
`DATA` 窗口只对 host 判为 code 的帧生效。

### 8.4 仍未闭合

多轮/长时间写、`cp_uipc_wait_ack` 的超时路径、`0x7E` 命令字占用、
A6700 同源补丁的实机行为。`0xC64260` 之后的 cave 尾部仍是未引用零区，
可以作为后续大块写的测试目标。
