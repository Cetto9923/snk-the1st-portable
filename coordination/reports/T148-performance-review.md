# 近期多轮复盘与公开经验

- T145 跨槽 fence 状态为完成时跳过暂存写入的试验，在荣耀 A/B/A 的实际呈现分别为 40.99/41.16/40.85 FPS，收益处于波动内；额外的跨设备生命周期等价未证明，已回退。T146 确认同场景的写回以槽退休为主，不是同步 resolve；T147 列出最大写回生产者。三轮均未形成可发布的稳定提速。
- `1618` 的 12,800,000 字节范围此前已做 GPU 完整副本、CPU 上传逐字节对照；真实写回前缀会变。旧只读复用虽减少约 4–5 MiB/帧上传，但 A/B/A 帧率 B 落在两次 A 之间，不能把旧短窗相同视为全部帧和设备安全。此前 11 MiB 路径仅带来局部小幅收益，4 MiB 粒子试验不能确认收益。FFRS 经验同样警示 GPU fence 必须等待实际目标，不能以旧帧替代。
- [Khronos pipeline cache 样例](https://docs.vulkan.org/samples/latest/samples/performance/pipeline_cache/README.html)说明预先构建已知管线并利用设备本地缓存可降低运行时编译尖峰；[yuzu 公开说明](https://yuzu-mirror.github.io/entry/yuzu-hades/)提到异步着色器会暂时跳过绘制，可能造成画面缺失，因此不能直接采用跳帧来掩盖卡顿。本项目 T136/T137 的三条配方已经对同机反序回切减少 100ms 以上尖峰，但多设备、长时及音画尚待验证。
- [Khronos 移动端屏障样例](https://docs.vulkan.org/samples/latest/samples/performance/pipeline_barriers/README.html)指出同步范围过宽可能阻塞流水，过窄可能产生画面错误；[Arm 同步经验](https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/vulkan-synchronization-how-pipeline-barriers-map-to-mali-gpu-hardware)强调 GPU 写入给 CPU 读取时依赖真实完成和缓存可见性。它们不能替代本项目实际生产者、消费者与双机验证。T97 的两项已验证去重试验整帧无确认收益，不重复。
- [Android 游戏性能指南](https://developer.android.com/games/optimize/gameperformance)建议针对真实高负载场景分别分析 CPU 与 GPU。固定刷新率不能替代应用真实呈现或游戏速度。T134 的 3/6/3 ms 约 21 秒回切存在 FPS 线索但长帧未消除，T137 预热可减少该路线的长帧。下一轮在相同候选 APK 和种子下做约 42 秒 6/3/6 ms 对照，实测呈现、工作帧、视口、温控和端点；先评估两个因素叠加后的可重复性，成功仍需其他场景、长时、音画与 RG477M 验证，不能直接推成 60 FPS 或发布。
