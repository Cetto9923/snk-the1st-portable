# T191：0.12.2 候选包

- 基于干净提交 `617fc111e10e3ca38a5dc9cabe3ae5c24c9c9952`，构建 `org.snk.the1st`、版本 `0.12.2`、版本码 19，候选路径 `.local/t191/apk/snk-the1st-0.12.2-arm64.apk`，SHA-256 `91ba2fd700a10e470791236ea127dee6c2a40910d4724d5bb59bba5ca2963ef1`；构建标识 `.local/t191/apk/snk-the1st-0.12.2-arm64.identity.json`。
- 签名证书 SHA-256 `0203b98094ec6fd5811162a236b376241e8425653996744c418e0cc00696969d`，与已发布 0.12.1 相同；包内 `libffrs_game_window.so`、360 条预热种子分别为 `726c8470b8d92cf3c57fcd8ee8d7d496cfe41a68c98d7a37b13168dde5d630cc` 和 `995fad27c2b64b688ec431c0b4dfada879af588ca91699165cb4107c53f80e21`，与 T180 隔离测试包一致。源码中 0.12.1 的虚拟按键布局保留。
- 荣耀 USB 安装退出码 0，装机回读 APK 哈希与候选相同，确认版本码 19 / 版本 0.12.2。安装前 `pm path org.snk.the1st` 未返回包，且 `/sdcard/Android/data/org.snk.the1st` 不存在；本次未启动该包，未执行正式包游戏流程和声音验收，未动隔离档。该候选尚未放入发布目录。
- 已请求用户在荣耀的 40 FPS 设置下实走和转镜，反馈实际卡顿与闪烁；目前只有 T190 所述短操作窗证据，尚不足以声称完整稳定、原速及多设备兼容。RG477M 按用户要求暂不测试。
