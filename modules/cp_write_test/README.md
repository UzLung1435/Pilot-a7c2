# cp_write_test —— CP 写通道一次性验收

配合修复版形态 0（`STATUS_VA 0xC64220` / `SELF_END 0xC64240`）使用。
它在 cave 尾部（`0x00C64260` 起，8,320 B 零区内、无任何代码引用）依次写
4 / 64 / 256 / 1024 / 2048 B 的 pattern，每次读回校验并恢复成 0；最后核对
状态页与旧状态槽。

**只跑一次，测完从 `modules.json` 移除。**

## 它验证什么

| 步骤 | 期望 | 证明 |
|---|---|---|
| canary `patch(0xC64260, DEADBEEF)` | 返回 0、读回 `deadbeef` | 写通道走通（含首次 v4 probe） |
| 4 / 64 / 256 / 1024 / 2048 B pattern | 每档 patch → 读回 → 恢复全 OK | 多字节 entry、单帧上限 2048 B |
| 读 `0xC64220` | `50544348`（`PTCH`） | `cp_patch_apply` 跑了并 ACK 到新状态槽 |
| 读 `0xC64180` | `42 88 41 68` | **状态页不再覆盖 handler 代码** |
| 恢复 `0xC64260 = 0` | 返回 0、读回全零 | 可重复写、不残留 |

2048 B 是 `PILOT_CP_UIPC_V4_INLINE_MAX`，也就是单帧能带的最大数据量；
更大的写会被 host 拆成多帧。如果相机在某档 panic，日志会停在那一行、
没有 `cp_write_test done`。

## 前提

1. CP 侧已刷修复版形态 0（`cp_probe` 显示 `flag-patch: 0xF`、`page cave xn=0`、
   `cave tail=0`、`next-status free`）；
2. AP 侧 `/usr/lib/pilot.so` 已更新（`update-pilot`），否则主机还在等旧状态槽
   `0xC64180`，`patch` 会超时返回 -5。

## 构建

```sh
cd Pilot
PILOT_MODEL=a7c2 \
PILOT_SYSROOT=/path/to/a7c2-sysroot \
PILOT_CC=aarch64-linux-gnu-gcc \
bash modules/cp_write_test/build.sh
# 产物 build/cp_write_test.so（约 68 KB，SD 卡部署不受 64 KiB 上传限制）
```

## 部署与运行

1. `cp_write_test.so` 放到 SD 卡 `/pilot/`；
2. `/pilot/modules.json` 的 `modules` 数组里加入 `"cp_write_test.so"`；
3. 开机，模块 init 自动执行一次；
4. 看 `/pilot/modules/cp_write_test/module.log`。

## 测完就删

从 `modules.json` 去掉 `"cp_write_test.so"`，再删掉 SD 卡上的文件。
`0xC64260` 会被恢复成 0，不会在 cave 里留下垃圾。

## 真机日志（2026-11-30，b14 + 形态 0）

```
cp_write_test start
test-site 00c64260 before=00000000
canary DEADBEEF -> 0
canary readback deadbeef OK
canary restore -> 0
size    4: patch/readback/restore OK
size   64: patch/readback/restore OK
size  256: patch/readback/restore OK
size 1024: patch/readback/restore OK
size 2048: patch/readback/restore OK
status 00c64220 = 50544348 PTCH (ACK ok)
old-status 00c64180 = 42884168 handler-code-intact
cp_write_test done
```

`old-status ... handler-code-intact` 是这套补丁最关键的验收行：
它证明写状态页不会再碰 `0xC64180` 那 16 字节的 handler 代码。
