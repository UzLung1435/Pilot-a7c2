# A7 C II (ILCE-7CM2 2.01) 的 CP 补丁

这个目录给 A7 C II 的 CP 固件加一条 **uipc v4 写入通道**，结构与
`patch/cp/uipc_v4/`（A6700）一致，只把地址换成 A7 C II 2.01 的值。

## 它解决什么

`PilotCpMemApi` 的读路径走 `/dev/pcidma`（`ioctl 0x40185001`），不依赖 CP 补丁。
**写** CP 的 RAM 需要 CP 侧有一个能接收帧并落地的处理函数，原厂固件没有，
所以要在 CP 里插一个：

```
主机 pilot_cp_mem.c           CP 固件
  osal uipc route 0x90030001 → cmd 0x7E → cp_receiver_hook
                                             ├ 非 0x7E：原样放行
                                             ├ 0x00    ：原样放行
                                             └ 0x7E    ：cp_patch_apply(msg)
```

## 两个补丁窗口

| 名称 | 文件偏移 | VA | 改动 |
| --- | --- | --- | --- |
| `receiver-hook` | `0x003ABB0A` | `0x004B3B0A` | `30 78 18 b1` → `b0 f3 cb b1`（`b.w 0x00C63EA4`） |
| `uipc-v4-handler` | `0x00B5BEA4` | `0x00C63EA4` | 884 字节零 → 补丁代码 |

`0x003ABB0A` 处原本是 `ldrb r0,[r6]; cbz r0,0x4B3B16`，与 A6700 的
`0x0039FE52` 是同一个函数形状（`cmp r0,#5` / `cmp r0,#2` 两条分支、末尾
`movs r0,#38; blx free`）。镜像里 `30 78 18 b1` 只有这一处。

`0x00C63EA4` 之后 884 字节在镜像里全零，且落在 A6700 用过的 CODE 窗口
（`0x00128000..0x011D8000`）之内；A6700 用的是 `0x00C12D68`，那一段在
A7 C II 上不是零区。

## 与 A6700 版本的差异

**cave 与 self 窗口全部换址**（见上表）。`pilot_cp_mem.c` 里
`#ifdef PILOT_MODEL_A7C2` 会切到新值。

`osal_msg_size` 已定位：它在 **CP 镜像**（不是 appFw，后者只是 `UND` 引用），
A7 C II 上位于 VA `0x00BEC28E`（文件 `0x00AE428E`），与 A6700 的
`0x00BCFE2E` 逐字节相同（`ldr r0,[r0,#-8]`；空指针返回 `0xFFFFFC00`）。
hook 已恢复调用它，把真实帧长传给 `cp_patch_apply`。这样 20 字节的
`size=0` 探测帧会走到 `classify_range(dst,0)` 并回 `BAD_WIDTH(7)`，
主机才能判定 v4 固件、code RAM 写通道才可用。`patch_handler.c` 里的
`length==0` 分支只作防御性保留（直接调用时兜底），正常路径不再使用。

注意 hook 里用 `movw/movt r3,#0x00BEC28F` + `blx r3` 调用：link.ld 的
绝对符号会被 GNU ld 误判为 ARM 目标、生成 `blx 0xBEC28C`（切 ARM 状态）
导致 CP 崩溃。带 Thumb 位的寄存器 `blx` 才能正确落在 `0x00BEC28E`。

## 构建

```sh
bash patch/cp/a7c2_uipc_v4/build.sh
```

用 `arm-linux-gnueabi-gcc`（Thumb，cortex-a9，freestanding），产物：

- `patch.bin` 884 B —— 写到 `0x00B5BEA4`
- `branch.bin` 4 B = `b0 f3 cb b1` —— 写到 `0x003ABB0A`

`branch.bin` 由 `hook_branch.S` + `branch.ld` 生成。注意 `.align 2` 会在
`b.w` 前塞 2 字节填充、把目标地址算错，必须用 `.align 1`。

生成 `patch.a7c2.json` 的 `cp` 段：

```sh
python patch/cp/a7c2_uipc_v4/gen_patch.py \
    --cpapp <原厂 cpapp-b.bin> --out /tmp/cp.json
```

脚本会逐字节核对 hook 处的原值、cave 是否全零、`branch.bin` 是否等于
`b0 f3 cb b1`，然后写出 `cp.patch`（`kind=file`、`component=cpapp-b.bin`、
`sha256=60a9de1a…`→`patched_sha256=348bbbc1…`）。把结果整体放进
`patch.a7c2.json` 的 `cp.patch` 即可。

## 刷写与回滚

```sh
python patch/on_camera.py --cp-check    # 只读，判断 original/installed
python patch/on_camera.py --cp-install  # 写入并整镜像回读校验
python patch/on_camera.py --cp-restore  # 还原
```

写入走 `cpdelta.so`（与 A6700 同一份，`A6700D01` 是 delta 格式标识，不是机型）。
完成后必须**断电重启**相机，CP 才会从新镜像启动。刷写前脚本会先把整个
`cpapp-b.bin` 备份到 `work/cp-backups/`。

## 还没验证的部分

- `cp_patch_apply` 的 `DATA` 窗口沿用 A6700 的 `0x011DA000..0x01ACF674`，
  `CODE` 窗口沿用 `0x00128000..0x011D8000`。A7 C II 的 CP 镜像只有
  18,090,880 B（VA 上界 `0x1248B80`），这两条边界是照 A6700 搬的，没有实测
  过 A7 C II 自己映射到了哪里 —— 如果以后要写这个范围之外的目标，先量出来
  再放宽。
- 补丁代码**已在真机跑通**（2026-11-30）：形态 0 刷入后 cave 页
  `0x00C6363E`（XN=0）、写通道 patch → 读回 → `PTCH` ACK → 恢复全部成功，
  旧槽 `0xC64180` 的 handler 代码未被覆盖。细节见
  `docs/a7c2/A7C2-CP-PATCH-STATUS.md` §7。
- `STATUS_VA 0x00C64220` 是补丁自己写的状态页（`'PTCH'` 魔数），
  `cp_uipc_probe_v4_locked()` 用 `SELF_END` 发 size=0 探测帧来区分 v4 固件。
  它必须位于 884 B handler blob 之后（`SELF_START + 884 = 0x00C64218`）；
  原来的 `0x00C64180` 落在 `cp_patch_apply` 的 v4 分支入口上，会被状态写入
  覆盖，已废弃。

## 让 cave 可执行：改标志位（形态 0，当前 spec）

CP 头表把 `0xC30000..0x10C6B84` 标成 `readonly_data`，引导区在原厂建表调用
`file 0x4EC`（VA `0x1084EC`）处用 `mov r3,#0xD` 映射，L2 small-page 描述符
`0x63F`（bit0 XN=1）。cave `0xC63EA4` 落在这段里，XN=1 时第一次 `B.W` 就取指异常。

当前 spec 把这一处改成 `mov r3,#0xF`：

| id | 文件偏移 | 改动 |
| --- | --- | --- |
| `readonly-exec-flag` | `0x000004EC` | `0d 30 a0 e3` → `0f 30 a0 e3`（仅 XN 1→0，L2 `0x63F`→`0x63E`） |

**形态 1 已废弃**：曾在 `0x4F4` 挂 stub、开机额外调一次原建表函数只重映射 cave 两页。
真机实测该重映射未生效，调用 UIPC 补 RAM 时 CP panic。形态 1 依赖额外的建表调用、
L2 表池分配和 PA-base 选择值，任一环节失真都不生效；形态 0 直接改原厂建表调用的
标志位，无额外调用、无运行时状态，`0xD→0xF` 只翻转 XN、AP/缓存位不变。

代价：`readonly_data` 整段（约 4.5 MB）变为可执行。相机上没有需要防守的安全边界，可接受。

### 窗口表（按 A7 C II 段表校正）

`patch_handler.c` 的 `classify_range` 原来的 `CODE/DATA` 边界是从 A6700 搬的；
现按 `0x20000` 处的活段头改成：

| 窗口 | 范围 | 对应段 |
|---|---|---|
| `EXEC` | `0x00128000..0x010C6B84` | code/header + readonly-data |
| `DATA` | `0x010C7000..0x01B85F5C` | initialized-data + runtime-memory |

host 侧 `pilot_cp_mem.c` 的 `CODE_END` 同步为 `0x10C6B84`。`EXEC` 不再把
initialized-data 的前 1.1 MB 当代码放行；`DATA` 补上了原来短掉的 runtime 尾
约 730 KB。`classify_range` 里去掉了 `ex_end + 0x2000` 的推导，直接用
`DATA_START`。

完整 spec：三份变体对应的 SHA-256 补丁后值：

- stock `60a9de1a…` → `58e7157524f910f292bed377d3d1666979b8c3102da6cab88e068f3c7e982ed6`
- b24 `f5a47758…` → `42ea9bd331528283888637a42dcdc90aaa2ea9bf49f04de3bb846dda6bc0a408`
- b14 `30a59552…` → `9b5290cda76e146c68e349ddf228123d386c4e4224a785c682f2ffd12345df31`

构建脚本：`work/build_a7c2_cp_patch_adapt.py`；handler 由
`build.sh` 生成（884 B）。仍未实机验证。

## AP 侧 DSO 文件名

A7 C II 现在也使用通用文件名 `/usr/lib/pilot.so`，不再使用
`pilot_a7c2.so`；机型的身份隔离由导出符号 `pilot_a7c2_v1_marker` /
`pilot_module_model_a7c2` 完成，与文件名无关。AP island slot `0x400`
写入的是 `/usr/lib/pilot.so`。

因此 AP 刷写必须用 A7 C II 专用 writer：

```sh
PILOT_CC=aarch64-linux-gnu-gcc bash patch/build_pilot_ap_flash_a7c2.sh
```

产物 `patch/pilot_ap_flash_a7c2.so` 内部写 `/usr/lib/pilot.so`，结果头是
`A7C2PILOTFLASH\n`。通用 `patch/pilot_ap_flash.so` 写 `/usr/lib/pilot.so`
但回 `A6700PILOTFLASH\n`，用于 A6700，不能用于 A7 C II map。

`prepare-ap` / `flash install` 都要显式传这个 writer：

```sh
python tools/pilot.py flash prepare-ap --map .\patch.a7c2-b14.json \
  --pilot .\build\pilot_a7c2.so \
  --writer .\patch\pilot_ap_flash_a7c2.so \
  --output-dir .\ap-plan-pilotso

python tools/pilot.py flash install --map .\patch.a7c2-b14.json \
  --pilot .\ap-plan-pilotso\pilot.so \
  --writer .\ap-plan-pilotso\pilot_ap_flash.so --yes
```

改文件名后 AP 目标 SHA 变为 `2ae5a9f017a08bc39f3fbabf42943ed31f72f443025846023375868a6d4a578b`
（stock 基线）；FL23 profile 的目标 SHA 为
`2ec08f52e85cae8bcf008e0a848b5f0408c9959173b3b50c88bf674a0f01a041`。
以 `preflight-report.json` 实际输出为准。CP 补丁不受影响。
