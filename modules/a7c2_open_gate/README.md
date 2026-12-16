# A7 C II Open Gate（Pilot 模块）

把 PC 工具 `a7cii-open-gate-test`（同工作区的开放测试套件）的六步临时内存补丁做成 Pilot 模块：
**开机时在 appFw 里直接应用，不需要 USB，也不需要服务模式。** 相机内存里生效，冷启动（电池取出 10 秒）即恢复原厂。

> 五步 open gate 已在 A7 C II 2.01 真机验证；下面新接入的 **De-Squeeze Display 菜单（DSQ）** 只有
> host 模拟与静态表校验，尚未在真机跑过。原始 PC 工具的用户报告称 kit 0.8 的菜单可用。

适用机型：**Sony ILCE-7CM2（A7 C II）固件 2.01**。其他机身、其他固件都会被前置检查拒绝（不写任何字节）。

## 实机状态（2026-11-30，A7 C II 2.01）

| 项 | 结果 |
|---|---|
| 冷启动后应用 | ✅ 五步全部写入并回读通过，后屏 3:2、OG 录像正常（首次冷启动实测） |
| CP 写入通道 | ✅ 本模块走 Pilot 的 `cp_mem->patch`（UIPC v4）；`cp_write_test` 实测 4/64/256/1024/2048 B 全部通过 |
| Pilot UIPC 写 CP | ⚠️ 早期判定不可用是状态页覆盖 handler 所致；已修（状态页 `0xC64220`），旧 `dmm_alloc`/`sen_dma_transfer` 路径已从本模块移除 |
| 热启动（关机再开、不拔电池） | ❌ 无效：CP 内存保留上次的 26/105 个 sensor 块，相机按混合状态完成初始化；`reset_first` 逆写成 stock 后，相机在几毫秒内又恢复成 patch，应用读回仍是 patch |
| `reset_first` | 已实现但实测对热启动无效（保留作诊断/未来用） |
| `watch` 持续修复 | ❌ 已证伪并移除：相机热启动时每隔约 2 秒把 26 个 sensor 块重建为 stock，模块与它抢写，切 movie 时会灰屏死机 |

**结论：每次需要 OG 时必须冷启动（电池取出 10 秒再装回）后应用；应用后不要关机/换电，否则需要重新冷启动。** PC 工具同样只保证「冷启动后应用一次」。

## 功能

| 模式 | 文件 | 帧率 | 说明 |
|---|---|---|---|
| `4k`（默认） | 3840×2560 3:2 | 24p（NTSC）／25p（PAL，XAVC S 4K） | XAVC HS 4K 或 XAVC S 4K；MP4 头（tkhd/stsd/PROF）写真实尺寸 |
| `57k` | 5760×3840 3:2 | 24p／25p | XAVC HS 4K；100M 档约 300 Mbps；只能 I/P 帧；机内不回放 |

- 后屏在录像时按 3:2 显示整幅，对焦框按整幅计算（`lcdfill_c2_v2`）。
- 可选 `dsq`：把 Sony 在 A7 C II 上隐藏的 **MENU > Display Option > De-Squeeze Display** 显示出来，
  九种预览比例，静态和录像都生效，也能绑到任意自定义键（`dsqmenu_c2_v1`，上游 kit 0.8/0.9 的新增项）。
  只改预览，文件不变；需要先有后屏 3:2 步骤。
- 文件本身不做变形；C2 键预览循环（`lcdcycle_c2_v1`）**本模块不含**（见下）。
- Sony 自己的 XML（NonRealTimeMeta）仍写 3840×2160 / 16:9，这一点与 PC 工具相同。

## 与 PC 工具的步骤对照

PC 工具（`open_gate_apply_c2.py`）一步一个 level；本模块在开机时按同样顺序只跑一遍：

| 步骤 | PC level | 设计 | 写到哪里 | 本模块 |
|---|---|---|---|---|
| 1 DMM | 13 | `dmmwb4688_c2_v1` | CP RAM（`/dev/pcidma`） | `step=1 dmm` |
| 2 sensor | 5 | `ogsq_c2_v1` / `ogsq880_c2_v1`（PAL） | CP 代码/只读窗口（UIPC v4） | `step=2 sensor` |
| 2b 存储记录 | 5 | 同上，运行时定位 mode 0x8c0/0x880 的 0x170 记录 | CP RAM | `step=2`（含记录） |
| 3 输出尺寸 | 16 | `outsz2560_c2_v1` / `og57cp_c2_v3` | CP RAM | `step=3 output` |
| 4 编码器 | 19 | `ogfile2560_hs_s_c2_v2` / `ogfile57r300m1_c2_v4` | `libmpr.so`（AP 进程内）+ `av-cam.bin`（物理 0x401000000） | `step=4 encoder` |
| 5 后屏 3:2 | 16 | `lcdfill_c2_v2` | CP 代码/只读窗口 | `step=5 lcd` |
| 6 变形显示菜单 | 36/37/38 | `dsqmenu_c2_v1` | appFw.so 的表/指针/树节点 + 匿名 RX 代码块 | `dsq=true`（默认关） |
| — C2 循环 | 19 | `lcdcycle_c2_v1` | appFw `.rela.dyn` 洞穴 + 调用点 | **不含** |
| — 5.7K sensor | 5 | `og57n_c2_v1` / `og57n880_c2_v1` | 同步骤 2 | `mode=57k` |

**前置检查（precheck）**：先把全部站点、guard、DMM 记录/父记录、存储记录读一遍，任何一处不是 2.01 原厂字节
（或已经是目标字节）就停止，**一个字节都不写**。这与 PC 工具「每步先校验、不匹配就什么都不写」的做法一致，
但把范围扩大到全部步骤——NTSC/PAL 选错、固件不同、DMM 已被使用，都不会留下半套状态。

## 通道

| 目标 | 通道 | 依据 |
|---|---|---|
| `appFw.so`（DSQ 菜单） | `PilotApi.memory_read` / `memory_patch`（按 appFw PT_LOAD 段 guarded 写）；代码块匿名映射 RX + 一页 RW 数据 | 与 PC 工具 level 36/37/38 同表、同顺序、同回滚；不写固件文件 |
| `libmpr.so` | `/proc/self/maps` 找映射基址，`mprotect` 后写，代码页清指令缓存 | AP 侧，与 A6700 的同类模块一致 |
| `av-cam.bin` | `/dev/mem` 打开物理 `0x401000000`，mmap 写 + dcache clean + `pread` 回读 | `build_c2_write.sh` 注释：`memrsv=0x01000000@0x401000000:ex` |
| CP 代码/只读窗口 `0x00128000..0x010C6B84` | `PilotApi.cp_mem->patch`（UIPC v4 逐字/批量） | `patch/pilot_cp_mem.c`；启动时用 `0xC64260` 差异写+还原触发探针，**同值 patch 不会发探测包**，状态页 `0xC64220` 必须是 `PTCH` 才继续 |
| CP 数据（`>= 0x01000000`） | `PilotApi.cp_mem->patch`（`/dev/pcidma`） | 同一文件；`0x1a531c8` 的读写已在 A7C II 实机被单独验证过 |
| 存储记录 | CP 指针链：`0x018aeb8c` → 控制对象 `+0x684` → 表对象 `+4/+8/+0x10` → 模式 id 表 → `base + index*0x170` | `build_c2_write.sh` 的 `IMAGER=0x18aeb8c`、`CTRL_DRVPARAM=0x684`、`REC=0x170` |

## 安装

1. 构建 `pilot_a7c2_open_gate.so`（见下）并放到 SD 卡 `/pilot/`。
2. 在 `/pilot/modules.json` 的 `modules` 数组里加入 `pilot_a7c2_open_gate.so`，

   ```json
   {
     "modules": ["pilot_a7c2_open_gate.so"]
   }
   ```

3. 可选：在 `/pilot/modules/<模块文件名>/config.txt` 写配置（JSON），**目录随模块文件名走**——模块若存为 `OGTEST.so`，配置就是 `A:\pilot\modules\OGTEST\config.txt`。没有这个文件时默认 `4k`、`auto`、后屏步骤开启：

   ```json
   {
     "mode": "4k",
     "family": "auto",
    "lcd": true,
    "dsq": false,
    "settle_ms": 2000,
     "retries": 20,
     "retry_ms": 500
   }
   ```

   - `mode`：`4k`、`57k`、`off`（`off` 时什么都不写，可用来临时停用而不删模块）。
   - `family`：`auto`（默认）、`ntsc` 或 `pal`。`auto` 把两套设计的完整 stock 各校验一遍，只有恰好一套通过才应用；两套都通过或都不通过就停止、不写，并在日志里列出两套的失败原因。哪一套通过由相机菜单 `Area/Date > NTSC/PAL Selector` 的当前值决定。
   - `lcd`：后屏 3:2 与对焦框（PC 工具的 `--no-lcd32` 对应 `false`）。
   - `dsq`：`false`（默认，不动菜单）、`true`/`"apply"`（显示九档 De-Squeeze Display）、
     `"putback"`/`2`（只把菜单还原，跳过五步 open gate，不依赖 CP/libmpr）。`only` 里可用 `"dsq"`
     只写菜单；此时请显式写 `family`（`auto` 需要五步 stock 才能判定）。
   - `settle_ms`：模块加载后等待 appFw/CP 就绪的时间；`retries`/`retry_ms`：CP 探测重试。

4. **每次需要 OG 时都要冷启动**：电池取出 10 秒再装回，把 Still/Movie/S&Q 拨到 **STILLS**。
   日志出现 `ALL STEPS IN PLACE` 后（约 2 秒）再切 movie。关机再开（不拔电池）不会生效，日志会提示 `warm boot`。
5. 菜单里设置：文件格式 **XAVC HS 4K** 或 **XAVC S 4K**、帧率 **24p**（PAL：**25p + XAVC S 4K**）、
   全画幅（APS-C/Super 35 关）、不是 S&Q。`57k` 模式只支持 XAVC HS 4K。
6. 切到 movie，录像。后屏应显示整幅 3:2。

> 应用之后只按上面的格式和帧率录。切换别的 4K 格式/帧率、HD、S&Q 或 APS-C 都未做配置，
> 相机可能不响应，需要冷启动。5.7K 文件不在机内回放；100M 档实际约 300 Mbps，卡要够快（V60/V90）。

## 日志与状态

- `/pilot/log.txt` 里有 `A7C2_OPEN_GATE ...` 开头的行；模块自己的日志同样写入
  `/pilot/modules/pilot_a7c2_open_gate/module.log`（由框架决定）。
- 模块目录下的 `state.txt` 记录最近一次结果：`result=applied` / `failed` / `off`。

一次成功的日志形如：

```text
A7C2_OPEN_GATE config mode=4k family=auto lcd=1 dsq=0 only=0x3f settle_ms=2000 retries=20/500ms
A7C2_OPEN_GATE starting mode=4k lcd=1: waiting for CP and libmpr
A7C2_OPEN_GATE channels ready: CP answered, libmpr=mapped
A7C2_OPEN_GATE precheck 4k-ntsc: stock bytes match, no write yet
A7C2_OPEN_GATE family=auto -> ntsc (only this family holds the stock bytes)
A7C2_OPEN_GATE step=1 dmm applied=4 skipped=0
A7C2_OPEN_GATE step=2 sensor applied=14 skipped=0 (with stored record)
A7C2_OPEN_GATE step=3 output applied=1 skipped=0
A7C2_OPEN_GATE step=4 encoder applied=107 skipped=0
A7C2_OPEN_GATE step=5 lcd applied=7 skipped=0
A7C2_OPEN_GATE ALL STEPS IN PLACE (3840x2560, NTSC): record 4K 24p/25p, full frame. A cold boot restores the camera.
```

如果失败，日志会停在第一个失败步骤并给出地址/原因，例如
`precheck FAILED: site: CP read 0x... rc=...`、`dmm: record ...`、`libmpr offset 0x... holds neither stock nor patch bytes`。
**precheck 阶段失败时不会有任何写入**；应用阶段失败时，当前步骤已写的内容会尽量写回（与 PC 工具的回滚一致），之前成功的步骤保留。冷启动即可恢复。

## 故障排查

日志里出现 `precheck FAILED` 时，按最后一行给出的位置判断：

| 日志 | 含义 | 处理 |
|---|---|---|
| `record: mode 0x8c0 byte +0xbc holds 0xc8, neither stock 0xef nor patch 0xdd` | 24p 记录里的时序字节是 25p/PAL 的值（0xc8）；`family=ntsc` 选错了 | 新版本默认 `family=auto`；也可显式写 `"family": "pal"` |
| `cannot tell NTSC from PAL: ntsc=no ..., pal=no ...` | 两套都不匹配：固件不是 2.01、相机设置/驱动模式不同，或记录尚未初始化 | 确认固件与 `NTSC/PAL Selector`；把 `settle_ms` 加大（例如 8000）后冷启动重试 |
| `libmpr.so is not mapped in this process` | 开机至等待超时，`libmpr.so` 还没映射进 appFw 进程 | 把 `settle_ms`/`retries` 加大；若始终出现，说明该固件里 libmpr 在别的进程，需要换通道 |
| `dmm: record ... is 0x.., file says 0x..` | DMM 已被使用过（进过 movie）或不是冷启动 | 冷启动（电池取出 10 秒）后重试 |
| `CP read ... rc=-3` | 该地址不在 Pilot 的 CP 可访问区间，或地址属于另一套（NTSC/PAL）表 | 检查 `family` |
| `note: N sensor block(s) already held the patch from an earlier boot ...` | 热启动（没拔电池）残留；相机按自己的状态初始化，补写无效 | 冷启动：电池取出 10 秒 |

模块在 `precheck` 阶段失败时**不会写入任何字节**；在应用阶段失败时会把当前步骤写过的字节尽量写回，之前成功的步骤保留。两种情况都冷启动恢复。

## 未验证项（实话）

1. ~~UIPC v4 写 A7 C II 的 CP 代码窗口没有实机验证~~ —— 2026-11-30 已由 `cp_write_test` 实机验证（4/64/256/1024/2048 B 全部通过，状态页 `0xC64220`）；本模块现在直接走 `cp_mem->patch`。
2. **`/dev/pcidma` 读写**：A7C II 上已有 `0x1a531c8` 单点读写的实机记录，但 DMM（`0x2582xxx`）等其余数据地址没有。
3. **`libmpr.so` 是否映射在 appFw 进程里**：PC 工具在服务进程的 `/proc/self/maps` 里找到它；
   A6700 的同类模块在 appFw 里找到了。A7 C II 未确认。找不到时模块会在 precheck 停下（不改任何 CP/AV 字节），日志写 `libmpr.so is not mapped`。
4. **`av-cam.bin` 是否仍是 LIRO 内存里的那一份**：PC 工具写入前也读回一遍；本模块同样回读，但不判断 AV 是否已经装载了新映像。
5. **不检查 DMM 的 busy keys**（PC 的 level 13 会确认没有从旧记录派生出的 unit）。本模块只校验站点、记录和父记录，
   因此**必须在冷启动后、进入 movie 之前应用**；Pilot 模块正好在开机早期加载，但热加载/重启场景不保证。
6. **DSQ 菜单尚未在本模块真机验证**：表、指针、树节点和代码块与 PC 工具 `dsqmenu_c2_v1` 同源，
   host 测试覆盖 apply/幂等/putback/失败不写，但没有 A7 C II 实机记录。首次使用请单独加 `"dsq": true`，
   先用菜单确认九档预览，再决定是否长期开启。PC 工具的用户报告称 kit 0.8 的菜单可用。
7. **C2 预览循环不包含**：`lcdcycle_c2_v1` 要改写 appFw 的 `.rela.dyn` 洞穴并挂两个调用点，
   属于「盲写代码 + 精确触发」的另一块工作，v1 不做。需要 1.33×/1.6× 预览时请仍用 PC 工具。
8. **NTSC/PAL 判定靠两套 stock 校验**：`family=auto` 时两套各跑一遍 precheck，只有恰好一套通过才应用；两套都通过或都不通过会停止（不写）。若相机记录与所选设置不一致（例如 24p 记录的 `+0xbc` 是另一套的值），日志会列出两套失败原因，请确认 `Area/Date > NTSC/PAL Selector` 后显式写 `family`。

## 构建

```sh
# 在相机 sysroot 下交叉编译（与框架 DSO 相同的 glibc 2.25 约束）
PILOT_SYSROOT=../work/pilot-a7c2/sysroot bash build.sh
```

产物：`Pilot/build/pilot_a7c2_open_gate.so`（约 135 KiB）。构建脚本会检查：

- AArch64、无 TEXTREL、`pilot_module_init` 与 `pilot_module_model_a7c2` **都导出**；
- 没有 `__isoc23_*`（相机 glibc 2.25 没有这些符号）；
- 动态符号版本 ≤ `GLIBC_2.17`。

## 数据来源与再生成

`a7c2_open_gate_tables.h` 是从 PC 工具的 `expected_*.h` 头**自动生成**的，头文件里的 stock/patch 字节
就是 PC 工具写库携带的字节（在 `helper_c2/gen_c2_write.py` 里逐字节对照过 2.01 镜像）。重新生成：

```sh
python3 tools/gen_a7c2_tables.py --check   # 只校验并打印统计
python3 tools/gen_a7c2_tables.py           # 重写 a7c2_open_gate_tables.h
python3 tools/gen_dsq_tables.py --check    # DSQ 菜单表（level 37）
python3 tools/gen_dsq_tables.py            # 重写 dsq_tables.h
```

生成器会拒绝：站点重叠、CP 地址不能由 Pilot 路由、站点超过 4096 字节、stock 与 patch 相同、
缺失的设计/头文件。表头注释里记录每个来源头文件的 SHA-256。

## 测试

```sh
bash tests/run_host_test.sh
```

host 测试用普通内存模拟 CP、`av-cam.bin`、`libmpr.so` 和 appFw.so，跑完整模块逻辑（线程、precheck、
五步、存储记录指针链、幂等、PAL/NTSC 不匹配、被改动的 stock、DMM 已使用、缺少 libmpr、`mode=off`、
`lcd=false`），并覆盖 DSQ 菜单的 apply/第二次运行/putback/`only=dsq`/guard 被改后零写入。
它不能替代实机验证，但能证明数据表、顺序与「失败时不写」的行为。

## 停用

- 临时：`config.txt` 里 `"mode": "off"`，重开相机。
- 永久：从 `/pilot/modules.json` 移除 `pilot_a7c2_open_gate.so`，冷启动。
- 任何异常：取出电池 10 秒。**不要**在应用状态下切换格式/帧率/裁切模式。
