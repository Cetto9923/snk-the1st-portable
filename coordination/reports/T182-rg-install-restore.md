# T182：RG477M 隔离候选安装与恢复

RG477M、Android API 34。正式游戏 `org.snk.the1st.gamewindow` 原进程 7917 在前台；此前授权的游戏画面截图显示剧情画面，无法判断进度是否已保存，因此没有切换前台、发送输入或启动隔离包。

设备上已有独立包 `org.snk.the1st.t118memo`，操作前确认该包没有进程，读取单一 base APK 并备份至 `.local/t182/original.apk`，SHA-256 `0b0e5fd3f3c16bc33f4fe009ac72468cd5820e6d1ced3b29edc4e32e98370197`。原包和候选包签名证书 SHA-256 都为 `0203b98094ec6fd5811162a236b376241e8425653996744c418e0cc00696969d`。使用 `adb install --no-incremental -r -d` 覆盖安装 T180 隔离候选，退出码 0，安装后回读 SHA-256 `ab18b3e6b7ca4ae7861f1dcb84859878ed0550dc65f4c9c8d5a7528609e4fc62`，与待测文件相同。

随后覆盖恢复备份 APK，退出码 0，回读与原包 SHA-256 相同。正式游戏 PID 始终为 7917，结束时仍为 topResumedActivity。整个过程未启动隔离包，也未读取或修改其存档；这仅证明安装、签名和 APK 字节恢复，未逐文件哈希验证应用数据，也不证明游戏渲染、性能、音画或其他设备兼容。脚本与日志 `.local/t182/install_check.py`、`.local/t182/install-check.log`。RG477M 实际游戏验收、稳定 60 FPS 和正式发布条件仍未完成。
