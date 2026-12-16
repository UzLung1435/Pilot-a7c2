# A7 C II（ILCE-7CM2，固件 2.01）适配文档

本目录只存放 A7 C II 机型的全局适配状态 / CP 补丁状态与复核报告。
各模块内部的、按机型存放的适配记录见各模块的 `a7c2/` 目录。

## 通用适配状态

- [A7 C II 适配进度](A7C2_PROGRESS.md)
- [CP 补丁状态（真机验证记录）](A7C2-CP-PATCH-STATUS.md)
- [CP 补丁复核](A7C2-CP-PATCH-REVIEW.md)
- [PPLUT still 报告](A7C2_STILL_PPLUT_REPORT.md)

## 模块内适配记录

### menu_ui

- [Live View 菜单使用与实现](../../modules/menu_ui/a7c2/LIVE_MENU_A7C2.md)
- [A7 C II menu_ui 端口状态](../../modules/menu_ui/a7c2/A7C2_PORT_STATUS.md)
- [端口状态历史日志](../../modules/menu_ui/a7c2/A7C2_PORT_STATUS.history.md)
- [menu_ui 重移植复核报告](../../modules/menu_ui/a7c2/MENU_UI_A7C2_REPORT.md)
- [菜单逆向笔记](../../modules/menu_ui/a7c2/a7c2_reverse_notes.md)

### pilot_canvas

- [A7 C II pilot_canvas 可行性/端口记录](../../modules/pilot_canvas/a7c2/A7C2_FEASIBILITY.md)
- [A7 C II CP 笔记](../../modules/pilot_canvas/a7c2/A7C2_CP_NOTES.md)

### a7c2_open_gate

- [A7 C II Open Gate 模块说明](../../modules/a7c2_open_gate/README.md)

## 约定

- 机型的全局状态、CP 补丁状态与复核：`docs/<model>/`（本目录是 A7 C II）。
- 模块内部、按机型存放的适配记录：`modules/<module>/<model>/`。
- 模块通用说明与用法仍放在 `modules/<module>/README.md`。
