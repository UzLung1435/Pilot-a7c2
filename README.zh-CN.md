<img src="docs/assets/pilot-banner.jpg" alt="Pilot" width="100%" />

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
[![Platform: BIONZ XR](https://img.shields.io/badge/Platform-BIONZ%20XR-blue)](docs/USAGE.zh-CN.md)
[![Sony α6700](https://img.shields.io/badge/Sony-%CE%B16700-EA5B0C)](docs/USAGE.zh-CN.md)
[![Firmware 2.00](https://img.shields.io/badge/Firmware-2.00-555555)](docs/USAGE.zh-CN.md)
[![Downloads](https://img.shields.io/github/downloads/Himpq/Pilot/total)](https://github.com/Himpq/Pilot/releases) &nbsp; · &nbsp; 中文 · [English](README.md)

Pilot 是索尼相机的模块化扩展框架，支持运行时访问 AP / CP 内存、写入代码区，并从 SD 卡加载功能模块。

> **A7 C II fork 说明**：本分支额外支持 Sony ILCE-7CM2（A7 C II，固件 2.01）。`/modules` 目录沿用本 fork 的内容，因此上面部分上游模块链接可能指向本分支不包含的模块。A7 C II 的机型适配文档单独存放在 [docs/a7c2/](docs/a7c2/README.md)。

**[使用指南](docs/USAGE.zh-CN.md) · [开发文档](docs/DEVELOPMENT.md) · [研究来源与致谢](NOTICE.md)**

<table>
  <tr>
    <td width="50%"><img width="100%" alt="Pilot Manager 模块市场" src="gui/assets/market.png" /></td>
    <td width="50%"><img width="100%" alt="Pilot Manager 滤镜市场" src="gui/assets/filters.png" /></td>
  </tr>
</table>

## 功能

- **视频录制** — [2K / 4K / 5.76K OpenGate、6K 录制、1080p 超采](modules/video_modes) · [快门角度控制](modules/shutter_angle)
- **拍摄辅助** — [变形镜头反挤压](modules/desqueeze) · [实时波形图](modules/pilot_canvas) · [手持稳定性指示](modules/handheld_assist)
- **照片拍摄** — [在照片模式下使用 PPLUT1–4](modules/pplut_still)
- **Pilot Utils** — [FL2 / FL3 创意外观、绕过 SD 卡速度检查、关机时关闭快门帘](modules/utils) · [浏览和分享滤镜](filters)
- **系统扩展** — [在相机菜单中管理模块](modules/menu_ui) · [无线调试](modules/sdb)

[全部模块](modules/README.md) · [社区模块](community.json) · [下载](https://github.com/Himpq/Pilot/releases)

## Discussion
欢迎开 Issue 反馈问题、交流想法或分享实机成果。Fork 提 PR 或申请将插件收录至 [community.json](community.json) 请见 [docs/CONTRIBUTING.md](docs/CONTRIBUTING.md)。

## Develop

- **模块加载**：通过 SD 卡清单（`/pilot/modules.json`）组合模块并自动处理依赖顺序。
- **内存操作**：`PilotApi` 统一读写 AP/CP 内存，支持异步 UIPC v4 批量写入与 CP 内存分配。
- **Hook SDK**：提供 `sdk/pilot_general_hook.h` 与 `sdk/pilot_mod_util.h`，开箱即用完成补丁与 Hook。
- **日志系统**：SD 卡文件 I/O，框架（`log`）与各模块（`mlog`）日志独立隔离。
- **卡载与防变砖**：机身 AP 只挂极简引导钩子，所有功能模块与 `/pilot/modules.json` 均放在 SD 卡上；模块异常时拔卡或在配置中禁用即可恢复，不伤及机身固件。
- **纯内存热补丁（RAM-only）**：各功能由模块在运行时向 AP / CP 内存打补丁，不改写固化固件里的业务二进制，开关与卸载干净可逆。
- **SDB 无线调试**：通过 `pilot_sdb` 在 Wi-Fi 下直接执行命令、推拉 SD 卡文件、查看日志与访问 CP 内存，无需反复插拔卡和冷启动。

- [新机型 / 固件移植指南](docs/PORTING.md)
- [通用补丁工具](tools/README.md)

## 赞助与致谢

感谢每一位支持本项目的朋友，详见 [SPONSORS.md](SPONSORS.md)。
