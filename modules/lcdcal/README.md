# 后屏校色（pilot_lcdcal.so）

[Deutsch](README.de.md)

实验模块，适用于 Sony α6700 固件 2.00、Pilot ABI 2。调整只作用于机身后屏，不会修改照片、视频或创意外观。参考色卡用于目视比对，无法代替仪器测量。

## 使用

将 `pilot_menu_ui.so` 和 `pilot_lcdcal.so` 放入存储卡的 `/pilot/`，在现有 `modules.json` 中按此顺序启用。可参考 [加载示例](modules.example.json)，保留已有的其他模块。

- 打开「设置 → 操作自定义 → Pilot → lcdcal」，选择「取景 / 回放照片」或「参考色卡」。
- 要用自己的照片作参考，先进入单张照片回放，选好照片后按 C2。进入编辑后松开 C2，再按住即可对比原色。
- 左右选择参数，上下或拨轮调整。删除键重置全部参数，MENU 取消，中心键保存。如果提示预览未确认，按中心键重试。
- 保存值会在下次进入编辑器时载入。开机时不会自动套用。

## 构建

在 Pilot 仓库根目录执行 `bash modules/lcdcal/build.sh`，产物为 `build/pilot_lcdcal.so`。设置 `PILOT_A6700_SYSROOT` 指向相机系统库目录的上一级。需要 AArch64 GCC、Thumb GCC（或支持 ARM 的 Clang）、readelf 和带 pyelftools 的 Python。可用 `AARCH64_CC`、`PILOT_THUMB_PREFIX` 和 `PILOT_PYTHON` 指定工具链。

构建时复用 video_modes 的 CP 缓存同步代码，无需在相机上安装 video_modes。运行 `bash modules/lcdcal/tests/run.sh` 可执行主机测试。另有固件回放测试，需要 Unicorn、固件和面板采样数据。
