# 荣耀平板 GT Pro 安装与测试说明

当前每日稳定基线候选为 `0.11`（versionCode 16），安装步骤、游戏数据目录及按键操作见[安装与使用指南](docs/release/安装与使用.md)。

荣耀平板 GT Pro（ROD2-W69 / SM8635 / Adreno 735）按原生 Switch 底座模式运行，使用 1920×1080 输出和约 60 Hz 屏幕刷新。历史真机户外场景的独立渲染帧约 29–43 FPS，尚未达到稳定 60 FPS。稳定 60 FPS 是持续优化目标，不能把 1080p 输出或 60 Hz 刷新率当作 60 FPS 游戏实帧。[T97 真机记录](coordination/reports/T97-docked-60fps.md)

本版修复了审查发现的分配跟踪满表、realloc 数据保持、音频 WaveBuffer 越界、媒体 seek 失败传播、RomFS 路径逃逸、菜单与系统分屏按键重叠、软键盘请求生命周期、存档整体替换和 AAudio 流生命周期问题。`tests/runtime`、`tests/graphics`、`tests/installer`、`tests/extract` 与设备宿主契约均已通过。Android ARM64 音频契约已编译，真机执行以设备连接状态为准。

公开附件提供应用、自有界面资源、第三方许可证和校验文件。游戏数据由使用者自行准备，请阅读[版权与免责声明](docs/release/版权与免责说明.md)。
