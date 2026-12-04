# T184 性能提示对照未完成

- 基线：`7d7938d`；荣耀 ROD2-W69，隔离包 `org.snk.the1st.t118memo`，T180 APK SHA-256 `ab18b3e6b7ca4ae7861f1dcb84859878ed0550dc65f4c9c8d5a7528609e4fc62`，360 条预热配方。
- 方案：相同主街存档和操作，按开启 / 关闭 / 开启 Android 性能提示进行三轮对照。前两轮完成，第三轮最初的场景匹配成功，但等待 20 秒后的截图为黑屏，场景一致性断言失败，脚本退出码 1。原因未确认，不能据此判断闪退，也不能得出性能对比结论。
- 原始证据：`.local/t184/outer.log`、`a1-*`、`b-*`、`a2-ready.png`、`a2-before.png`。`b-engine.log` 是累积日志，末尾可见 `NVN ADPF enabled=0`；不能把之前的报告行误认为关闭轮报告。
- 清理：退出前恢复隔离包日志和资源；种子 SHA-256 `571eded1e7a43a9dd79363151148912580a8520572c94436523587ae876a42fa`、列表 `89337ba7e6eb05d1f860fb08cf0ae27c05347df3d46fdff23f416cfb16128b41`、缓存 `f9dc06374fa384c8e0ab742e3ad9251a6efdd84093f4e756bd0c9250d2ec702f`；回装原隔离 APK 并回读 `98ed56fb5187d6116e73c50100efc5b1b3c1255c010574eefa6a82c438b946e0`。随后 ADB 无荣耀设备，RG477M 显示 offline。
- 下一步：设备重连后保留并检查第三轮 `guest_boot.log.t184-result`、`engine.log.t184-result` 及系统事件，排查黑屏；确认设备状态后重新做完整对照，不修改默认性能提示设置。
