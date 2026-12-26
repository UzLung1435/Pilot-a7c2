# Branch status: `feat/a7c2-fw439-broom`

> **UNVERIFIED / EXPERIMENTAL BRANCH — DO NOT FLASH**
>
> 这个分支用于把 Pilot 从 ILCE-7CM2 2.01 适配到 **ILCE-A7C2-v4.39-broom**（a7c2-precapture
> 改造版）固件。**所有产物只经过离线字节级验证，没有在任何机身上安装、加载或启动过。**
> 不要把这个分支的 patch spec、patched 镜像或 CP blob 刷进相机；签名链、AP writer、
> USB 传输与实机启动路径都未验证。

## 已完成（离线）

- 解包 4.39 `BODYDATA.DAT` → FDAT 明文 → `firmware.tar` → `appFw.so` / `cpapp-b.bin`。
- CP：按 4.39 活段头把 `EXEC_END` 从 `0x010C6B84` 校正为 `0x010C7000`，重编译
  `patch/cp/a7c2_uipc_v4_fw439/patch.bin`（892 B，2.01 版为 884 B），重算
  `patch.a7c2-fw439.cp.json` 的 handler 窗口与 `patched_sha256`。
- AP：broom 自带 DT_INIT 链（`0x98E0098` → `sub_51A6DE0` → 原 `.init` +
  `dlopen .../binding.so`）；Pilot island 从被占用的 `0x51A6D00` 迁到 `0x51AC558`，
  `PT_LOAD[0]` 大小字段改到文件 `0x5F70020`/`0x5F70028`。产物见
  `patch.a7c2-fw439.json` 与 `patch.a7c2-fw439.image.json`。
- 两份 spec 通过 `tools/ap/verify_fw439_specs.py` 的 `validate_spec` + apply/restore 往返；
  AP 还做了 capstone 反汇编、外部分支/字符串槽/窗口差异检查；CP blob 做了
  `movw/movt` 常量与状态页边界检查。

## 未验证 / 已知风险

- 无任何实机验证：未刷写、未加载、未启动、未做多轮/长时间写测试。
- broom 的运行时复制/重定位代码（`sub_98D072C`）是否容忍 `PT_LOAD[0]` 扩展未实测。
- CP 形态 0 的 `0xD→0xF` XN 改动、状态页 `0xC64220` 与 892 B handler 恰好相接
  （`SELF_START+892 = STATUS_VA`），边界临界，需真机 `PTCH` ACK 与旧槽完整性复核。
- `models.json` 仍复用 a7c2 机型身份；此分支是同机型的新基线，不是新机型。
- `modules/a7c2_open_gate` 的 `AOG_CP_CODE_END` 仍是 2.01 值（独立模块，未随本分支改动）。

上游：`Himpq-Pilot` / `upstream`；本仓库 `origin` 为 fork。该分支为独立实验线，
不合并到 `main`，也不作为发布候选。
