# Pilot SigmaUI (`pilot_sigma_ui.so`)

面向 Sony ILCE-6700（FW 2.00）与 ILCE-7CM2（FW 2.01）的自绘快捷菜单与 Live UI 大菜单模块。
[Deutsche Dokumentation](README.de.md) — German localization for SigmaUI-owned menus, settings, SD benchmark and playback controls.

## 回放工具（A6700 FW 2.00）

加载顺序为 `pilot_menu_ui.so`、`pilot_canvas.so`、`pilot_sigma_ui.so`，再加载 `pilot_share.so`。SigmaUI 需启用菜单模式。回放工具只在有插件注册时接管长按。替换启动模块后需重启一次，随后可用 SDB 单独热更新 Share。

- 回放时长按录制键旁的 C2 约 350 ms 打开工具列表。短按 C2 交给原厂处理。
- 上下键或拨轮选中，右键、中心键或点按进入工具。左键、MENU 或点按标题栏返回上一级，在顶层退出。点按面板外直接退出。
- Pilot Share 自动搜索附近设备。点按设备只选中，按中心键发送。发送成功后再按中心键，直接关闭菜单回到照片。列表为空时按中心键重新搜索。
- Fn、C1、C2、AEL、AF-ON 等功能键首次按下只关闭工具。快门和回放键关闭工具并执行原厂操作。
- 已确认发送的任务在后台继续。重新进入 Share 可以查看当前进度。

### 注册工具

接入接口见 [pilot_sigma_playback.h](../../sdk/pilot_sigma_playback.h)，完整示例见 [Share 页面](../pilot_share/share_ui.h)。

```c
static const SigmaPbTool tool = {
    sizeof(SigmaPbTool), "photo_info", "Photo Info",
    info_enter, info_leave, info_snapshot, info_activate
};

// 初始化时保存 host，检查注册结果。
const SigmaPbHost *host = sigma_pb_host();
if (!host || host->add(&tool) != 0) return -1;

// 模块卸载前调用。
host->remove(&tool);
```

工具表及字符串在注册期间保持有效。进入页面时收到当前照片 UID。回调只复制状态或提交后台任务，耗时操作放在模块工作线程中。卸载前先注销，再等待工作线程结束。

`snapshot` 收到强制更新或数据变更时填写完整的 `SigmaPbView` 并返回 1，其余时间返回 0。列表最多 16 行，每屏 5 行。进度页每 150 ms 检查一次更新，仅重绘阶段、进度和字节数。选择列表项时 `activate` 收到从 0 开始的序号，空列表确认时收到 -1。

## 核心功能

1. **双层自绘菜单**
   - **快捷菜单层（Quick Pilot Menu）**：呼出时自动隐藏原厂 LiveView HUD 与对焦框；左侧动态枚举全部已加载的 Pilot 模块（并记忆上次打开位置），右侧直调模块选项与子菜单，标题下方显示实时模块 `desc` 状态条（优先读取运行期 `pilot_ui_get_module_desc_v1()`，为空时回退 `config.json` 描述）。
   - **SDB 实时状态条目**：即使 `pilot_sdb.so` 未注册选项，也会在左侧列表底部（`SigmaUI 设置` 上方）自动显示 `SDB` 条目，实时展示 Wi-Fi / IP / 端口状态。
   - **Live UI 全屏层**：支持插件注册实时交互页面（内置 **SD Benchmark** 实时测速仪表盘与曲线图、系统概览页）。
2. **输入路由与触屏拦截**
   - 链式拦截 `appFw.so` `osal_rcv_msg_tmo` GOT 与 `WidgetSystem::postMouse*` 触屏事件；
   - 支持 **长按 Fn**（默认）、**长按 MENU**、**单按 C1**、**长按 C3（删除键）**、**单按 Fn**、**长按 AF-ON** 六种触发方式（长按 `>= 350ms` 呼出，短按原样回放给原厂固件，长按未松手时自动吞掉连发防止秒退）；
   - 半按快门（S1）立即退出 SigmaUI 并无延迟透传对焦。
3. **机型抽象**
   - 固件偏移、GOT 槽、队列 ID 与按键码均已抽离至 `targets/a6700_fw200.h` 与 `targets/a7c2_fw201.h`。

## 依赖与加载顺序

依赖新版 `pilot_menu_ui.so`（已内嵌 `ui_registry`，需导出 `pilot_ui_list_modules_v1`、`pilot_ui_get_module_desc_v1`、`pilot_ui_resolve_option_text_v1`、`pilot_ui_registry_ops_v1`）与新版 `pilot_canvas.so`（需导出 `pilot_shared_canvas_v1`、`pilot_canvas_overlay_*_rgba4444_v1`、`pilot_canvas_set_text_suppressed_v1`、`pilot_canvas_run_on_ui_v1`）。

在 SD 卡 `/pilot/modules.json` 中确保加载顺序：

```json
{
  "modules": {
    "pilot_menu_ui.so": true,
    "pilot_canvas.so": true,
    "pilot_sigma_ui.so": true
  }
}
```

## 构建

```sh
# Sony ILCE-6700 (FW 2.00)
PILOT_MODEL=a6700 bash Pilot/modules/sigma_ui/build.sh Pilot/build/pilot_sigma_ui.so

# Sony ILCE-7CM2 (FW 2.01)
PILOT_MODEL=a7c2 bash Pilot/modules/sigma_ui/build.sh Pilot/build/pilot_sigma_ui_a7c2.so
```

## 已知限制

- 当前纹理通道为 16-bit `RGBA4444`，暗部渐变会有轻微色阶；
- 独立 `pilot_sdb.so` 需配套导出 `pilot_ui_get_module_desc_v1` 的新版 `pilot_menu_ui.so` 才能在 SigmaUI 中显示实时连接状态。
