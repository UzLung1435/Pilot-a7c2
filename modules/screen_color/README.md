# Pilot 屏幕色彩（Screen Colour，A7C II）

把 [JackZhou16/a7c2-tools](https://github.com/JackZhou16/a7c2-tools) `feat/lcd-screen-color-calibration`
分支的**后背 LCD 白平衡相关色彩调节**移植为 Pilot 运行时模块：不改变官方固件，不改机身校准 BKID，
通过 `cp_mem` 在运行时安装同一套 CP 补丁。

**与 jackZhou 最大的区别：不做原生菜单注入。** jackZhou 复用「设置 → 无障碍 → 屏幕朗读」的
Speed(0x7d2) / Volume(0x7d3) 两行，需要 AP helper（`0x17B071C`）、`0x0164` IPC 标签值、
CP `0x1c45ca` / `0xbe28a0` 钩子与 A7_FIXED live 引擎。这里全部改为 **MenuUI 注册表选项 +
SigmaUI Live UI 页面**，AP 侧模块直接把选出的 28B 配置写入 CP RAM 并触发原厂刷新。

## 功能

| 控制 | 取值 | 来源 |
| --- | --- | --- |
| 启用屏幕色彩 | 开 / 关 | 新增 |
| 色温 (A-B) | 7 档：暖 +4 (A4) … 标准 (0) … 冷 -2 (B2) | `TEMP_STEPS`（硬件 R,G,B 顺序） |
| 色彩模式 | **11 档安全预设**：原厂直通、偏绿 G+1/G+2、偏品 M+1/M+2、固件预设、对比度 -1/+1、提亮/压暗中间调、明显偏红测试 | `COLOR_PROFILES` 中 `(flags & 3) == 1`（through）且矩阵为单位阵的子集 |
| 色调 (G-M) | 5 档：偏绿 G+2 / G+1 / 标准 / 偏品 M+1 / M+2 | RGB Q7 gain |
| 对比度 | 3 档：-1 / 标准 / +1 | Gamma49 tone poly |
| 中间调 | 3 档：压暗 / 标准 / 提亮 | Gamma49 tone poly |
| 应用 / 刷新 | ACTION，按乒乓槽重新下发 | 新增 |

默认微调全中性时严格位等价于所选预设；「原厂直通」与「明显偏红测试」（`absolute`）忽略微调，作为干净复位锚点。

## 实测排障定案与 v0.4.0 架构（重要）

1. **饱和度/矩阵爆红根因（实测 + 反汇编闭环）**：
   - 实机反馈：偏绿/偏品/色温/提亮压暗正常，唯独**饱和度 -2/-1/+1/+2 全爆红**；日志同时显示「提亮/压暗中间调」增益全是 `(128,128,128)` 却能生效（证明 `mat2_gam49` 改 147 项 gamma 表经 `0xBE770A` 提交上屏是通的）。
   - 对比 16 个预设的 28B 块发现：所有正常工作的预设矩阵全是**单位阵**且 `flags` bit0=1（`0xB1/0xB5/0xB9`）；而**饱和度 4 档 + 肤色偏红（p=12）恰好是仅有的 5 个 `flags=0xB2`（bit0=0，退出 Matrix2 through 模式）非单位阵项**。硬件 11 个 setter 中前 9 个 10-bit 字段跨 5 个寄存器（`0xF42A7340`..`0x7350`）的非规则布局与 jackZhou 假设的 `MAT2_HW_ORDER` 不符，非单位矩阵一提交通道即交叉错乱。
   - v0.4.0 定案：**彻底不用 Matrix2 非 through 路径**。上述 5 个 `0xB2` 预设与独立「饱和度」微调全部移除；生成器对每个输出配置硬断言 `(flags & 3) == 1` 且矩阵为单位阵，**从数据源头保证不会爆红**。未来饱和度若需恢复，须先逆向结构体 `+0x6082` 系数格式并用小步长探测寄存器字段，不能直接套单位阵置换。
2. **微调不生效根因（刷新通路）**：切色彩模式生效，是因为标签值变化触发 CP `ipc_handler` 在 **CP CPU 侧**写 `state` 和 `dirty=1`。v0.3.x 改微调时标签值不变（unchanged 分支返回），后改用 AP PCIDMA 写 `dirty` 和 `0x0229BD10` —— 实测日志 60ms 后读回 `req60=1 dirty60=0x01`（从未见到 `dirty=2` 的 tick 处理），证明 **PCIDMA 写没被 CP CPU 消费**，`0x24D3044` 序列队列在列表未打开时也是空操作。
3. **v0.4.0 乒乓槽下发（复刻切色彩模式通路）**：16 个 `prof_tbl` 槽作为乒乓池。每次应用先把新 28B 配置用 UIPC `cp_mem->patch`（CP CPU 侧写 + cache 维护）写进**下一个槽 `s`**，再发标签 `0xB0 | (s ^ 15)` 与当前 temp `0xA0 | temp`：因为 CP `display_vol = nibble ^ 15`，标签 nibble 直接选中槽 `s` 且**每次必然与上次不同** → CP 自己写 state 并置 `dirty=1` → tick 刷新 → `compute_active()` 读新槽（再乘当前色温表）应用。不再做任何 AP DMA 状态页/请求字写入，也不再调序列队列。关闭开关前会先写一次中性配置触发刷新再还原代码（卸载前重读 live/ext 字节避免快照过期 CONFLICT）。

## 面向红蜘蛛（Spyder）ICC 校色的预留接口（v0.4.0 已埋好）

- 硬件具备 **3 组独立的 49 点 10-bit TRC LUT**（`0xBE770A` 每次把偏移 `0x00`、`0x62`、`0xC4` 的三组各 49 点提交给三个硬件函数），正是 ICC `rTRC/gTRC/bTRC` 的落点；且提亮/压暗已验证这张表能上屏。
- 引擎尾部已预埋远端覆盖桩：单条 `b.w` 接在 `live_code` 的 `subw r4, r0, #0x128` 位置（原指令在桩里补偿执行），桩代码在 `0xC2F920`（位于 `0xC2F914` 引擎末尾之后的零洞穴内，全部在 CP UIPC code range 内）。
  - `SC_EXT_ENABLE_VA`（初值 **0**）：为 0 时跳回原 `gam_loop` 多项式逻辑（现有功能行为不变）；非 0 时把 `SC_EXT_LUT_VA` 的 147 个 u16（三组 49 点）直接拷贝进 gamma 表缓冲，然后跳回 Matrix2 拷贝处。
  - 未来红蜘蛛 ICC 兼容路径：**白点 → RGB Q7 增益（byte0..2 R,G,B）**，**TRC/gamma/vcgt → 三组 49 点 TRC 表（UIPC 写入 `SC_EXT_LUT_VA` 后置 enable=1）**，再经乒乓槽标签触发一次刷新即可，**全程不需要 Matrix2**。
  - 注意：红蜘蛛 ICC 描述的是屏幕色域与灰阶特性，白点+TRC 校色改善灰平衡与 gamma 精度；3D LUT 色域重映射不在当前固定功能管线内（详见会话中的 ICC 可行性分析）。

## 移植映射

| jackZhou（离线固件） | Pilot 模块（运行时） |
| --- | --- |
| `screencolor.assemble_cave()` 176B 洞穴 @ CP `0xC2F3E0` | `k_sc_cave`，`cp_mem->patch` 写入同一 VA |
| 5 处 BL 改向（`0x5594CA`、`0xBE1900`、`0xBE19AE`、`0xBE2006`、`0x559390`） | `k_sc_hooks`，读写成对、可幂等安装/还原 |
| `screencolor.CONTEXT` 11 段 8B 定点 | `k_sc_context`，写入前逐段核对，不符立即停 |
| `compute_active_config()` + `LIVE_STATE_VA` + `0x0164` 标签值 | AP 直接 `cp_mem->patch(0xC2F474, …, 28B)` |
| CP `0x1c45ca` IPC 钩子 + `0xbe28a0` tick 钩子 | `k_sc_live_hooks` 的 7 处 BL 全部安装；`ipc_handler` 认领标签值、`tick_tail` 处理刷新竞态，刷新请求由 CP 侧写 `0x0229BD10` |

**为什么必须搬 CP live 引擎**：jackZhou 的静态洞穴是刷进固件的，CP 启动时 Sony 的显示初始化会走钩子；Pilot 运行时安装后不会再自动走一遍显示模式设置。实测（v0.1.0/0.1.1）表明：即使补丁、28B 配置和 `0x0164` 刷新序列都成功，静态洞穴的钩子仍不会被再次调用。v0.2.0 起改为安装 jackZhou 的 **CP live 引擎**：

- 引擎代码 1044 B 从固件的 A7_FIXED `0x02702000` **重定位**到 2.01 CP 代码区已验证的零洞穴 `0xC2F500`（`0xC2F490..0xC30058`），仍属 Sony 的 RX 映射、且在 Pilot CP UIPC 补丁器的 `0x00128000..0x010C6B84` 允许范围内；4 个 8B veneer 放在 `0xC2F3E0` 的 176B 洞穴里。
- 共 7 处 BL 钩子：5 个 VPH 色彩调用者 + `0x1C45CA`（`0x0164` 转发）+ `0xBE28A0`（VPH tick）。引擎的 `ipc_handler` 认领标签值，`mat2_gam49_handler` 直接调用 `VPH_SET_MAT2`/`VPH_SET_RGBGAIN`，`tick_tail` 处理刷新竞态 —— 这才是 jackZhou 机内菜单能实时改档的关键。
- AP 侧调用 Sony 自己的 BB IPC helper `appFw.so + 0x34E552C`（IDA 复核序言），发送 `0xA0|temp` 与 `0xB0|profile_raw` 两个标签值（`dev=1` LCD）；CP 引擎从 CP 侧写状态页并置刷新请求，避免了 AP DMA 写的 cache 一致性问题。`0x24D3044` 的 EVF 温度序列队列只作为发送失败时的回退。
- 仍然**没有原生菜单注入**：不装 AP helper 洞穴、不改屏幕朗读行/UXC 标签、不复用 A7_FIXED 固件区。CP UIPC 补丁器本身带 `ICIALLUIS`/`DCCMVAC` 缓存维护。
| Screen Reader 行 + UXC 标签替换 + A7_FIXED live 引擎 | **不使用**；改由 `pilot_ui_register_menu()` 与 `sigma_ui_register_page()` |

- **MenuUI**：`PilotUiMenuSpec`（BOOL / 7 档 ENUM / 16 档 ENUM / ACTION），双语 `PilotUiLangTexts`，
  语言切换即时生效；`pilot_ui_set_module_desc_v1` 输出实时状态（SigmaUI 状态条也读它）。
  16 档正好等于 `PILOT_OPT_CHOICES_MAX`。
- **SigmaUI**：除快捷菜单自动枚举注册表选项外，额外注册 `screen_color` Live UI 页面，
  显示 CP 引擎状态、当前选值、B/G/R Q7 增益条，并提供 7 行 `SigmaUiControls`
  （启用、色温、色彩模式、色调、饱和度、对比度、中间调），按键 / 拨轮 / 触屏都走同一套
  `sc_set_field()` 路径。
  `modules/sigma_ui/sigma_menu.c` 的 `live_page_title()` 增加一条 `screen_color` 分支，
  让左侧栏与标题跟随 SigmaUI 当前语言（English / 简体中文），页面自带静态双语标题作回退。
- **机型隔离**：仅 `-DPILOT_MODEL_A7C2`，导出 `pilot_module_model_a7c2`；CP 地址绑定到
  ILCE-7CM2 2.01，其他机型构建直接报错。

## 崩溃恢复与分级开关（0.2.1）

0.2.0 在实机上出现启动循环（日志只有 `SC_INIT` / `SC_SIGMA_PAGE registered`，没有 `SC_SYNC`），
定位到两处风险：① CP live 引擎的状态页沿用了 jackZhou 固件专有 A7_FIXED 区 `0x02880F00`，
原厂 2.01 启动映射表**没有把这一段映射成可写**（其 `fixedregion.MAP_ROWS` 是固件里额外加的
optional map），CP 侧 `strb` 会 data abort；② 从模块 worker 线程直接调 Sony 的 BB send
（`0x34E552C`），jackZhou 明确警告该调用在 CP 队列未就绪时会 assert / 无限等待。

0.2.1 的处理：
- 状态页重定位到原厂已映射 RW 的加载数据区 `0x01268AE0`（`0x120A000..0x1B85F5C` 内已验证的
  64B 零窗口、无字面量引用），仍在 CP UIPC 补丁器的数据范围内。
- 新增 `stage` 配置（写在模块目录 `config.txt`），**默认 0**：
  - `stage=0`：只做只读预检（上下文、7 处 BL、洞穴、引擎区、状态页），不写 CP、不发 IPC —— 保证不崩；
  - `stage=1`：只安装/还原 CP live 引擎，不发 IPC；
  - `stage=2`：完整功能（安装 + 两条标签 IPC）。
- worker 首次同步前延后 2 秒，避开 Sony 启动/序列线程；安装与发送路径都加了逐步日志
  （`SC_SYNC_BEGIN/STEP`、`SC_PREFLIGHT`、`SC_INSTALL_BEGIN/STEP/HOOK`、`SC_RESTORE_BEGIN`、
  `SC_SEND_BEGIN`/`SC_SEND`），万一再崩可从最后一行精确判断是哪一步。

**如果相机已经在重启循环**：把 SD 卡 `modules.json` 里的 `pilot_screen_color.so` 删掉，或把
`modules/pilot_screen_color/config.txt` 改成 `enabled=0` 且 `stage=0`，再完整断电重启。
CP 补丁只写运行时 RAM，断电即恢复原厂。

## 安装

`pilot_menu_ui.so`、`pilot_canvas.so`、`pilot_sigma_ui.so` 必须先加载：

```json
{
  "modules": [
    "pilot_menu_ui.so",
    "pilot_canvas.so",
    "pilot_sigma_ui.so",
    "pilot_screen_color.so"
  ]
}
```

把 `config.json` 放到 SD 卡 `/pilot/modules/screen_color/config.json`（也可放在
`/pilot/modules/pilot_screen_color.so/config.json`），模块会在自己的目录写 `config.txt`
保存 `enabled` / `temp` / `profile` / `stage`，重启后恢复。完整断电重启后，在
「自定义设置 → Pilot → 屏幕色彩」或 SigmaUI 的「屏幕色彩 / Screen Color」页调整。
确认 `stage=0` 的只读预检日志干净后，把 `config.txt` 里的 `stage` 改为 `2`（或先用 `1`
单独验证 CP 引擎安装）再重启。

停用：把「启用屏幕色彩」关掉即可精确还原 5 处 BL 与 176B 洞穴；从 `modules.json`
移除模块并重启同样回到原厂（CP 运行时补丁不落盘）。

## 构建与离线验证

> **glibc 版本**：相机是 glibc 2.25/2.26，已发布的 a7c2 模块只依赖 `GLIBC_2.17`。
> 直接用 WSL 自带工具链（glibc 2.43）会链出 `pthread_create`/`dlsym@GLIBC_2.34`
> 和 `__isoc23_strtol@GLIBC_2.38`，实机 dlopen 报
> `version GLIBC_2.34 not found`。`build.sh` 默认使用工作区相机 sysroot
> `../work/pilot-a7c2/sysroot`（可用 `PILOT_SYSROOT` 覆盖），编译一个本地
> `__isoc23_*` 兼容对象，并在链接后拒绝任何 `GLIBC_2.27+` 需求或未解析的
> `__isoc23_*`。没有可用 sysroot 时直接报错，不再产出会加载失败的 .so。

```sh
# AArch64 交叉编译（默认 aarch64-linux-gnu-gcc；可设 PILOT_SYSROOT / AARCH64_CC）
bash modules/screen_color/build.sh build/pilot_screen_color.so

# 交付前复核：应当只有 GLIBC_2.17
readelf -V build/pilot_screen_color.so | grep 'Name: GLIBC'
objdump -T build/pilot_screen_color.so | grep __isoc23   # 不应有 *UND* 项

# 表与 jackZhou 模型 / A7C II 2.01 CP 镜像的一致性（需带 capstone/keystone 的 Python 3.10）
"C:/Users/uz/AppData/Local/Programs/Python/Python310/python.exe" modules/screen_color/tests/verify_tables.py \
    --cp build/cpapp-b.a7c2-patched.bin \
    --jackzhou-src ../jackZhou-a7c2-tools/src/looks

# 宿主集成测试（假 PilotApi + 真实 CP 字节：安装 / 换档 / 刷新 / 还原 / 冲突保护）
bash modules/screen_color/tests/run_host.sh build/cpapp-b.a7c2-patched.bin

# 从 jackZhou 模型重新生成表（同样需带 keystone 的 Python 3.10）
"C:/Users/uz/AppData/Local/Programs/Python/Python310/python.exe" modules/screen_color/gen_tables.py --check
```

已用 IDA MCP 对 A7C II 2.01 的 `appFw.so`（sha256 `2ea02f7e…539b`）与
`cpapp-b.bin` 复核：11 段定点、5 处原厂 BL 及其目标（`0xBCEC16` / `0xBE6E56`）、
`0xC2F3E0` 全零洞穴、以及未使用的一组 AP 原生菜单位点
（`0x1C11EF4`、`0x1C11FE8`、`0x17B071C`、`0x34C6140`、`0x1C11E00`）。

## 验证边界

- 离线通过：交叉编译 `-Wall -Wextra -Werror`、发布元数据检查、表复现 / CP 零洞穴与上下文核对 /
  引擎机器码逐字节比对与跳转反汇编 / 495 组配置 `through` 与单位阵断言、宿主集成测试（乒乓槽不重复、
  扩展桩装卸、精确还原、冲突保护）、GLIBC 2.17 版本护栏。
- 现场诊断（v0.4.0）：`SC_APPLY temp=... profile=... slot=S nibble=N tint=T con=C mid=G idx=... entry=0x... cfg_st=0 sent_t=1 sent_p=1 st5=0x.. st6=0x.. dirty50=0x..`。
  相邻两次 `SC_APPLY` 的 `slot`（和 `nibble`）应交替变化，证明乒乓槽触发了 CP 侧 changed 分支；
  `cfg_st=0` 表示槽 UIPC 写入成功；连续微调应立即看到变化且不再出现爆红。
- 和 jackZhou 一样：只改 slot 0（后背 LCD），EVF 与出厂校准 BKID 不变；
  记录到照片的微调元数据可能不含该偏移。
