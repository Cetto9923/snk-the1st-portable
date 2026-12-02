# 当前项目状态（生成文件）

状态事件时间：2026-12-02T21:15:38+08:00
阶段：T99 审查修复与每日稳定基线
总控：Codex
更新方式：按事件更新，没有后台自动刷新。

| 任务 | 角色 | 状态 | 实际负责人 | 启动依赖 | 验收门禁 | 分支 |
|---|---|---|---|---|---|---|
| T00 | RE | partial | MiniMax Code | 无 | 无额外门禁 | work/snk-the1st-honor-gtpro |
| T01 | CORE | partial | Antigravity | T00 | 无额外门禁 | work/snk-the1st-honor-gtpro |
| T02 | CORE | partial | Antigravity | T01 | 无额外门禁 | work/snk-the1st-honor-gtpro |
| T03 | GRAPHICS | partial | Antigravity | T01 | 无额外门禁 | work/snk-the1st-honor-gtpro |
| T04 | ANDROID | partial | Antigravity | T01 | 无额外门禁 | work/snk-the1st-honor-gtpro |
| T05 | ANDROID | partial | Antigravity | T03 | 无额外门禁 | work/snk-the1st-honor-gtpro |
| T06 | QA | partial | Antigravity | T04 | 无额外门禁 | work/snk-the1st-honor-gtpro |
| T07 | RESOURCE | partial | Antigravity | T00 | 无额外门禁 | work/snk-the1st-honor-gtpro |
| T58 | RELEASE_ANDROID | passed | Codex | 无 | 无额外门禁 | task/T58-community-release |
| T59 | GRAPHICS | in_progress | Codex | T58 | 无额外门禁 | task/T59-rg477m-frame-time |
| T60 | GRAPHICS | in_progress | Codex | T58 | 无额外门禁 | task/T60-docked-profiles |
| T61 | GRAPHICS | in_progress | Codex | T58 | 无额外门禁 | task/T61-town-indirect-gpu |
| T62 | GRAPHICS | in_progress | Codex | T58 | 无额外门禁 | task/T62-rg477m-30fps |
| T63 | GRAPHICS | in_progress | Codex | T58 | 无额外门禁 | task/T63-storage-cache |
| T64 | GRAPHICS | in_progress | Codex | T58 | 无额外门禁 | task/T64-cull-writeback-bounds |
| T65 | GRAPHICS | in_progress | Codex | T58 | 无额外门禁 | task/T65-texture-check-cost |
| T66 | GRAPHICS | in_progress | Codex | T58 | 无额外门禁 | task/T66-object-lookup-chains |
| T67 | GRAPHICS | in_progress | Codex | T58 | 无额外门禁 | task/T67-android-frame-pacing |
| T68 | GRAPHICS | passed | Codex | T58 | 无额外门禁 | task/T68-descriptor-memo-inputs |
| T69 | GRAPHICS | in_progress | Codex | T58, T68 | 无额外门禁 | task/T69-native-display-timing |
| T70 | GRAPHICS | in_progress | Codex | T58, T68 | 无额外门禁 | task/T70-indirect-dispatch-sync |
| T71 | GRAPHICS | passed | Codex | T58, T68 | 无额外门禁 | task/T71-submit-stall-counters |
| T72 | GRAPHICS | passed | Codex | T71 | 无额外门禁 | task/T72-bc-parallel-fast |
| T73 | RELEASE_ANDROID | passed | Codex | T72 | 无额外门禁 | task/T73-community-preview-102 |
| T74 | GRAPHICS_RUNTIME | passed | Codex | T72, T73 | 无额外门禁 | task/T74-scheduling-trace |
| T75 | RUNTIME | passed | Codex | T74 | 无额外门禁 | task/T75-allocator-symbol-cache |
| T76 | GRAPHICS_RUNTIME | passed | Codex | T75 | 无额外门禁 | task/T76-texture-descriptor-index |
| T77 | ANDROID_RUNTIME | passed | Codex | T76 | 无额外门禁 | task/T77-android-performance-hint |
| T78 | GRAPHICS_RUNTIME | in_progress | Codex | T76, T77 | 无额外门禁 | task/T78-writeback-cache-range |
| T79 | CORE | in_progress | Codex | T76 | 无额外门禁 | task/T79-audio-output-latency |
| T80 | CORE | passed | Codex | T76 | 无额外门禁 | task/T80-long-frame-profile |
| T81 | CORE | in_progress | Codex | T80 | 无额外门禁 | task/T81-descriptor-memo-cleanup |
| T82 | RELEASE | passed | Codex | T80 | 无额外门禁 | task/T82-community-103-release |
| T83 | DATA | passed | Codex | T82 | 无额外门禁 | task/T83-data-delta |
| T84 | RUNTIME | in_progress | Codex | T83 | 无额外门禁 | task/T84-oneplus-crash |
| T85 | ANDROID | in_progress | Codex | T83 | 无额外门禁 | task/T84-oneplus-crash |
| T86 | RELEASE | blocked | Codex | T85 | 无额外门禁 | task/T86-release-106 |
| T87 | GRAPHICS | in_progress | Codex | T83 | 无额外门禁 | task/T87-landscape-transform |
| T88 | GRAPHICS | paused | Codex | T83 | 无额外门禁 | task/T87-landscape-transform |
| T89 | RUNTIME | in_progress | Codex | 无 | 无额外门禁 | task/T87-landscape-transform |
| T90 | RELEASE | passed | Codex | 无 | 无额外门禁 | task/T87-landscape-transform |
| T91 | COORDINATION | passed | Codex | 无 | 无额外门禁 | task/T87-landscape-transform |
| T92 | RUNTIME | passed | Codex | 无 | 无额外门禁 | task/T87-landscape-transform |
| T93 | GPU_COMPAT_CACHE | ready_for_review | Codex /root/battle_performance_fix | 无 | 无额外门禁 | task/T87-landscape-transform |
| T95 | ANDROID/GRAPHICS | in_progress | Codex | 无 | 无额外门禁 | task/T94-unified-v2 |
| T96 | ANDROID/QA | passed | Codex | 无 | 无额外门禁 | task/T96-resident-storage |
| T97 | GRAPHICS/QA | in_progress | Codex | T96 | 无额外门禁 | task/T97-docked-60fps |
| T99 | QA/RELEASE | partial | Codex | T96 | 无额外门禁 | task/T99-review-fixes |

## 独占写入

- T99 Codex 独占 .local/worktrees/T98-docked-60hz 审查修复、回归与 APK 交付

## 阻塞

- {"id": "BLOCKER-RG477M-OFFLINE-20261130", "reason": "仓库规则指定的 RG477M01445122 未连接；本轮按用户指令在荣耀平板上完成同源核对与真实场景验收，天玑设备仍未验收", "resume": "RG477M 连回后执行 scripts/android/install_verify_apk.py --serial RG477M01445122"}

## 已验证

- 2026-11-30 验证轮：源码去包名硬编码（src/tests 零命中）；产物与装机 SHA-256 一致 f1e434cd…；install_verify_apk 三条负控全部拒绝；wtrack marker 真机双向（enabled 0↔1，日志 host hooks bound 5 次、旧路径 through host hooks 0 次）；静音标记真机生效（0→1 次）；graphics 110 passed vs pristine HEAD 109 passed，同样 7 项既有失败，无回归；户外道路实测 29.37 FPS（P50 33.29 ms）。
- 2026-11-30 荣耀真机验收（docs/analysis/honor-device-acceptance-20261130.md）：装机 base.apk SHA-256 f1e434cd45be805ea420993c11aa3003a1aaaa6adbc2253ea2f9d23d6b862f01 与产物逐字节一致，lastUpdateTime 11:01:10→22:28:13；真实场景（布莱特家室内，读档进入）三轮各 20 秒，引擎窗口 22.04 FPS、逐帧 21.97 FPS，标题画面 58.6 FPS；画质无黑块/缺面/错位，录屏重影与红色棋盘纹经 screencap 同刻对照判为 screenrecord 伪影；存档两文件大小与 mtime 全程未变。新计数器真机生效：snap_range 42.33 次/帧全为 none，wb_audit nocov 19.97 MB、superseded=0。
- 已核对独立 SNK GitHub 仓库与 RG477M MT6897 / Android 14 设备身份。
- 社区预览候选 b5837d53 在 RG477M 覆盖安装成功，原签名 SHA256 0203b980… 一致。
- RG477M 触屏菜单、编辑面板与显示切换已截图验证。6611 个着色器设备 SHA256 一致。
- 混音器默认关闭导致新装无声，已修复默认开关。用户已确认“有声音了”。
- 58 项图形测试通过 57 项，缺少本地私有 UINT 输入而跳过 1 项。6 项运行时测试通过。
- RG477M 完整 RomFS 72360 项与 shader6611 项逐文件哈希一致。
- Mali人物输入整数类型修正已接正常draw与warm路径。用户确认人物已显示。
- Mali vendor门禁真实分支组件用例通过，Adreno保留原shader模块。
- RG477M 硬件断点捕获重叠分配；原始allocator null tests诊断通过一次新建至自由移动，未作稳定30验收
- 用户确认关闭事件延迟后的当前版本天空无闪烁。关闭wtrack单独仍有条纹，未宣称完整根因解决。
- 原游戏540档位真实viewport960x540已抓取验证。无闪烁配置已固化为Mali默认，MT68/MT69默认使用原始allocator null tests。
- 缺省/marker/env/vendor编译门禁通过。graphics64项63通过1私有fixture跳过，runtime8通过，设备profile脚本通过。
- 1.0.1-preview已在独立空轨仓发布，APK SHA ea32adb3d3e0fe8061dc33c5fb5ade73ca8ace9ce4cdfd2638787164fa864dc1，公开包回下载全SHA256SUMS验证通过。
- 缺调试marker入口正常。原游戏新建save002艾里兹街道9:08，重启覆盖安装后Continue读回同位置和两个人物，缩略图正确。
- T59轮询缓存候选通过graphics65项64通过1私有输入跳过。载入户外与城门人物正常。先后采样含移动/剧情状态变化，不作为严格同点FPS提升证据。
- T59图形66项65通过1私有fixture跳过，运行时9项通过。有限阶段采集到期后恢复GPU快路径的修正已构建装机。
- T59实际poll_retire回归覆盖2/4/16槽全部回绕点通过，旧物理顺序循环负控被断言拒绝。完整图形67项66通过1私有fixture跳过。
- T59槽位代际写跟踪回归通过。批末事件模式2城门600帧真实移动窗口25.588FPS，p95 48.658ms，601个不同工作帧，失败0和重复0，尚未稳定30。
- 大块几何写跟踪没有实际命中。同提交前缀复用、缓存上传及批量刷新均无可确认性能收益，试验改动已撤回，原始patch和日志只保留.local/publication。
- 新simpleperf城门采样8413个且无丢失，memcpy15.93%、descriptors_build4.03%、nvn_program_info_if_changed2.90%。程序查找桶冲突仍回退全表扫描，正在构建索引链修正。
- 程序桶链APK a66bd9ed正常读回城门。simpleperf中program_info退出至少1%热点，真实移动601个不同工作帧25.405FPS、p95 48.765ms、最大86.724ms，未优于前一移动窗口。
- 宿主几何缓存候选每帧命中约22.3MB，顶点与索引实际复制约0.04MB，城门站立27.4-27.6FPS。同边界退休描述符复用后，临时池注册累计79209次时仅369槽、13活跃池，未按注册次数持续增长。
- T60源码将底座模式与内部渲染分辨率分开。RG新包ab12ac3e真实日志operation_mode1、native render540 selector2、target_fps30，保存save004洛连特市22:44并重启读回。
- T60图形69项68通过1私有fixture跳过，运行时9通过，设备环境与底座/限帧重点5项通过，Java分档合约通过。
- 洛连特市底座模式600帧真实移动601次queue回调且601个不同工作帧，11.670685FPS，p95 104.982ms，最大132.375ms，超过100ms70个。每帧why5 GPU读回一次，已定位未有模板证明的342eaea42136f6fc生产1280字节索引间接参数。
- T61精确342e原模块模板证明装机3fcc2a9c，同save005站立300帧从12.606提高29.561FPS，601帧移动26.580FPS、p95 52.187ms、max82.156ms，失败0和重复0。graphics72项71通过1跳过，runtime9通过，去掉参数边界负控SIGABRT被拒绝。
- T61有序捕获978a上传索引/flags后，原每两帧padding读回等待消除。shadow APK461fa7aa，600帧真实移动27.641FPS、p95 43.842ms、max79.347ms、601不同工作帧、无失败重复。graphics75项74通过1私有fixture跳过、runtime9通过。
- T62用户新地点save006正常新建，缩略图正常并完整备份。540p同点站立async1为23.887FPS，async0为30.004FPS，独立SF短呈现历史30.007FPS。540p600帧移动26.726FPS，尚未稳定30。
- T62原生450入口运行日志selector1/operation_mode1，PID26798单帧capture END3156，3D viewport800x450、UI1920x1080，画面人物/餐桌正常。graphics75项74通过1私有fixture跳过、runtime9通过，正在测600帧移动。
- T63 C1 mask候选4934fafa图形77项76通过1私有fixture跳过、运行时9通过。save007房屋花盆旁正常新建45:23并备份。600帧真实移动601不同工作帧27.451678FPS、p95 45.430ms、max67.202ms，失败0/重复0，超过100ms0。末尾同步等待0，仍未稳定30。
- T64精确1618实例输出范围命中12800000→552960B，正常移动末尾写回约29.6MB/2.75ms，旧36.5MB/3.45ms。onepass APK4e313a76与cache1，600帧移动601不同工作帧26.642139FPS、p95 46.851ms、max62.501ms，失败0/重复0/>100ms0。图形78项77通过1私有fixture跳过、运行时9通过、动态计数负控-6被拒绝。
- T65正常ec3e71c源码包5576b32b、slot4/cache1/texdirty1/540/async0，Continue7真实移动601不同工作帧28.617652FPS、p95 43.559ms、max88.746ms，失败0/重复0/>100ms0。RSS从6336436kB降4394512kB，纹理哈希退出采样热点，仍未稳定30。
- T66状态和纹理查找桶链及局部性回归，79图形78通过1私有fixture跳过、运行时9通过，旧全表遍历/破坏链与取消局部性负控均SIGABRT -6被拒绝。APK9c412fe4真实540触屏移动29.131FPS，450触屏29.328FPS，450 Android摇杆路由29.992FPS，三窗口各601不同工作帧，无失败重复/>100ms。输入/路径条件不同，不作严格单变量归因。
- T67本应用present-mode路径修复，图形80项79通过1私有fixture跳过，运行时9通过。477M底座540p/4槽/cache1/texdirty1/async0，同save008摇杆各601不同工作帧，FIFO30.000FPS、MAILBOX29.883FPS。连续SF历史覆盖完整窗口，物理29.994/29.896FPS、p95均49.6ms，仍有16/50ms节奏。原始gate-fifo-native540-motion和gate-mailbox-native540-motion文件保留，未达到稳定物理30。
- T67官方Swappy2.1.3实验入口默认关闭，完整JNI引用、扩展/队列/交换链生命周期、固定30目标、无SDK/失败回退测试。81图形80通过1私有fixture跳过，运行时9通过，2个生命周期负控预期断言失败。450p同存档601工作帧，SDK开物理30.144FPS/p95 33.147ms，关物理30.020FPS/p95 49.614ms。继续2400间隔SDK开物理29.748FPS/p95 33.301ms/p99 49.697ms/max99.192ms，仍偶发长帧，未验收稳定30。
- T67最终撤回Swappy产品接线和依赖，实验源码完整哈希核验备份failed-swappy-experiment-source.tar与patch。真实APK7b7fac89已覆盖装，ELF符号和APK内容均确认无SDK。保留本应用present-mode路径、Vulkan统一清理与后台清按键保留手柄连接修复。图形81项80通过1私有fixture跳过，运行时9通过，输入生命周期1通过及2负控。477M从实际游戏场景连续3轮HOME3秒再回前台10秒，均同PID10246恢复实际draw与present，最后截图人物和场景可见。
- T68临时9类诊断009091ef显示静止城门每帧约181次image_revision，storage约22，driver0、uniform_buffer不足1。2bdf1bd2细分后texture serial仅约8.6，memory0，其他约154.5。原始日志与两份诊断patch和provenance保留。不能把这些失败视为UBO句柄问题。
- T68最终6c94ef1c同save008各2400间隔，CPU提交均值15.956→15.491ms，工作29.822→29.876FPS，SF p95仍49.6ms。图形82项81通过1私有fixture跳过、运行时9通过、3负控及同PID2797三轮HOME通过。
- T69原生VK_GOOGLE_display_timing默认关闭，APKedb78e86在477M marker1/FIFO真实移动，save008物理29.749FPS/p95 33.249ms，save007物理29.798FPS/p95 33.323ms，均2400间隔和完整SF覆盖。同PID24721三轮HOME恢复真实draw/present，图形85项84通过1私有fixture跳过、运行时9通过，4个实际断言负控通过。仍有100ms以上长停顿，稳定30未达成。
- T72 RG477M专属底座450/30及缓存/4槽/FIFO/显示时间戳/BC2已打包，0dfca4a6实际13调参文件备份重命名后启动配置一致。90图形89通过1私有跳过、运行时9通过、profile4与Java合约及10实际负控通过，HOME3同PID26945。
- T73 v1.0.2-preview已在独立空轨仓公开，标签2867bcf，APKba052997。6附件回下载逐字节一致，社区包解开后17项SHA通过，原游戏数据由用户提供。
- v1.0.3 source45f963e/APKf5e705c9 formal GitHub latest;6public assets/15ZIPmembers verified;18checksums;93graphics pass1skip/runtime10/JNI4/Java exit0.
- T95 荣耀独立包实测 1920×1080 Vulkan swapchain 与面板 60 Hz，右上菜单点选后引擎实收 40→60 FPS。
- T95 144 帧 GPU 抓取覆盖口琴过场，定位草地 shader 3c2b8a10818baf41 的 118 组慢调度；阳台真实 180° 往返旋转及同 PID 后台恢复通过。
- T95 荣耀实机底座模式已确认；118 组草地 GPU 调度合并候选 P95 156.58→187.20 ms，候选已撤回；计算子组 32 不可强制。
- T95 定向采样保留正常 GPU 间接路径，118 组草地调度有 48/144 次超过 100 ms，对应 9,283–9,490 个实例。
- T95 草地 SPIR-V 指令优化开关在 21 组同实例数对照省约 15 ms，口琴过场仍约 8–9 FPS。
- T95 关闭回读验证动态实际视口最低 800×450；原生固定 1600×900 真机生效，同档移动 29.03→22.73 FPS，保留默认动态。
- T95 站立动态变化在固定 720p 降低、切回动态复现，真机菜单 720p 重开进入原生选择器 3。
- T95 上传缓冲组合每 60 帧的新分配 533→0，户外动态视口最高 1600×900，稳定实际 60 FPS 待验。
- T95 荣耀已纠正深度采样复用的 auto 设备默认值，原包显式 0 对照与修复包 auto 均真机解析为关。站立三轮实际帧率为 29.58、29.53、30.18 FPS，视口仍有动态变化。
- T95 荣耀隔离包同档对照确认异步等待提升实际户外帧率，关闭录屏复测移动 39.69 FPS，视口 1600×900，测试前后隔离存档三个文件哈希一致。
- T95 真实口琴镜头同 38 组实例量，普通草地指令优化将调度 142.01→128.10 ms；新增循环外提同包约 127.89 ms，补丁撤回，保留普通选项。
- T95 荣耀口琴 440 次调度与实际绑定输入对齐，118 组重调度 73 次第二个内层限制均为 1；户外固定 720p 实帧 44.43，CPU 提交仍高于 16.67 ms。
- T95 荣耀同站位 1080p 输出 / 60 Hz 下 510 次游戏层呈现为 40.86 FPS，八次主场景视口均为 1600×900，口琴单次循环候选未改善并已撤回。
- T95 同路线缓存组合将移动 CPU 提交中位降到 14.80 ms，GPU 仍约 19.2 ms。户外全通道样本定位主几何与光照，稳定实际 60 FPS 待验。
- T95 荣耀固定机位证实照明 SSA 无实帧收益。颜色附件免加载户外触发为零，实际全屏顶点常量 Z 路径未通过既有证明。
- T95 固定机位同进程真实确认颜色免加载可执行，但无帧率收益；主几何 60/60 次继续加载，原隔离包已恢复。
- 2026-12-01 T95 荣耀底座长帧复盘及真机时间线：原包站立 40.43 FPS / P95 33.62 ms。诊断包 2b9c69b1… 识别 324 个匹配站立帧，最慢 10% 的 GPU 提交间隔 P50 15.99 ms；已回装并复核 7b7e7287…，实际稳定 60 FPS 待验。
- 2026-12-01 T95 提交分批真机核验：实际主渲染由有序 Flush 提交，最慢站立帧的等待区间主要是 CPU 翻译。精简包移动及转镜长帧下降，14 项定向回归，APK、隔离存档、设置和原包核对通过，原始记录在 host-submit-timeline.gljF3R。
- 2026-12-01 T95 荣耀口琴负载分布：46 份探针计数与输出一致，34 份重调度中组 11 / 线程 0 恒执行 781 次分配。13 项定向回归及回装恢复通过，证据在 grass-clock.HyVhRi。
- 2026-12-01 T95 荣耀口琴三路复测：24 条工作组地址链证明与 5 负控通过，仅迁移也改变草地输出，候选撤回；13 项定向回归和回装校验通过，证据在 grass-scratch.tGCMnI。
- 2026-12-01 T95 口琴草地同帧重放：13 个资源完成同帧采集与 SHA-256 核对，荣耀原模块四次重放与原游戏四行实例数相同，证明全量迁移、前半迁移和循环槽迁移改变输出。13 项已有定向回归和回装复核通过，证据在 grass-replay.Te1PTg。
- 2026-12-01 T95 同帧跨实现复核：相同快照的荣耀原调度与 Mac、CPU 结果明显分离；三种工作组布局及合流化简通过 Vulkan 验证和 Mac 四类实例字节比较。Android 重放已构建，未执行。证据在 grass-host.zdlFjE。
- 2026-12-01 T95 口琴逐线程追踪：Mac/CPU 前两层循环逐线程一致。历史荣耀匹配帧的净分配差约 98% 集中于五个线程。归纳变量候选 20 次主机记录校验通过；荣耀未执行。证据在 grass-loop-trace.e6KaeQ。
- 2026-12-01 T95 户外写回范围：82,514 次原版/候选主机语义对照、负控和 18 项既有回归，以及 Android 构建和签名校验通过。真机未运行，证据在 pending-view-ranges.QO0w36。
- 2026-12-01 T95 命令槽入口屏障：32 项主机决策检查、18 项回归和实际 Mac Vulkan 数据与查询对照通过；荣耀未执行。证据在 slot-entry-barrier.iBCYaS。
- 2026-12-01 T95 计算回读屏障：32 项主机路径、重新开通道回退、负控、19 项已有回归及实际 Mac Vulkan 数据对照通过。荣耀未执行。证据在 dispatch-host-visibility.vidVOP。
- 2026-12-01 T95 口琴工作组独立重放：Mac 128 次逐字核对、5 个非法范围、Android ARM64 编译通过，荣耀未执行。原件 grass-group-replay.4v8dm5。
- 2026-12-01 T95 同帧草地位置：荣耀原始缓冲校验 1180 条越出同一平面，Mac 同源重放为 0。私有位置探针主机验证通过，证据 grass-instance-delta.2651S0。
- 2026-12-01 T95 草地与三角形比对和两个内层候选：Mac 32 次实例对照、16 次线程对照及负控通过，荣耀未执行。证据 grass-source-triangles.nJSLk2。
- 2026-12-01 T95 草地实例来源追踪：主机 24 次输出逐字对照、4 个单组验证、错配负控、Android ARM64 构建通过，荣耀未执行。原件 grass-instance-owners.4A8akV。
- 2026-12-01 T95 完整颜色清除布局：主机三种格式、3,072 项选择、22 项回归与负控通过。荣耀未执行，证据 clear-in-general.ncfORH。
- 2026-12-01 T95 户外主几何诊断：384 个分段时间戳、附件一致性、20 项回归通过，荣耀未执行。证据 main-geometry-slices.YmbSNC。
- 2026-12-01 T95 荣耀草地：同帧重放 2,997 条离开来源地形的异常坐标，线程私有化后 6,421 条均有效。隔离包 1c091b06… 装机回读一致，真实阳台 118 组调度 P95 0.512 ms，户外站立 43.05 FPS，三份存档前后哈希相同。证据 honor-resumed.bekQjo。
- 2026-12-01 T95 跨设备保护：13 种模块策略分别通过有无 SPIRV-Tools 的主机测试，21 项定向回归通过，图形全量与清洁基线同样 8 项失败。USB 真机采到约书亚对话五附件 1600×900 主几何与 1920×1080 末端合成。
- 2026-12-01 T95 USB 复测：真实户外主几何同序列约 5.22 ms，阳台回写池无命中，3,798 个 CPU 周期样本确认复制路径。常规隔离包 5bb1bad9… 同源，户外 43.16 FPS，14 项设置和三份存档哈希通过。
- 2026-12-01 T95 草地复制：阳台实际 8 帧共 4,884 条零丢失，同区间每帧复制约 162.76 MiB。留存第 11156 帧回写 1,188,224 字节即可还原完整 GPU 输出。诊断原件 current-copy-audit.path，运行源码无变更。
- 2026-12-01 T95 荣耀大块复用：96 MiB 两块精确池，默认入口候选 75de5034… 已装机回读并保留在原存档户外。同对白默认 24.03 FPS，户外 42.61 FPS。6 项定向用例通过，119 项图形全量与清洁基线同 8 项失败。原件 current-sparse-writeback.path。
- T96 · 荣耀 0.3 隔离包户外有限流程见 coordination/reports/T96-20261201-daily.md。

## 未验证

- 主城区街道帧率 NOT_RUN：镜头在城门外山坡陷入地形，未能到达；测试期间游戏自动写档（save015 2 097 583→2 097 591 B、新建 save000 2 126 237 B），scoped storage 导致测试前无字节备份，原档无法回滚——违反 AGENTS.md 存档保护要求。
- 帧率目标 30/40/60 未达成（室内约 22 FPS，相对基线 +5%~+11%）；仅覆盖布莱特家室内一段流程，未做战斗/切图/长流程；存档因 scoped storage 无法逐字节哈希，仅用大小+mtime+读档成功核对；RG477M01445122 仍未连接，天玑设备验收未做。
- v1.0.3 Honor installation and actual Qualcomm game test pending USB reconnect explicitly deferred by user. Full stable30 and physical AV/lip sync remain incomplete. Automatic optimization will pause per user after publication.
- T76 installed78a1dfc1: save008 SF29.604 max132.319ms;save007 SF28.510 max99.274ms. Overall stable30 remains pending.
- T75 latest installed9b410c8b: gate SF29.580 then29.035;flower28.233 with132.294ms physical max. Stable30 remains pending.
- T74 latest long motion: save008 SF28.375FPS,max115.735ms;save007 SF27.086FPS,max115.500ms. Overall stable30 remains pending.
- RG477M稳定30尚未完全达到。0dfca4a6无调参文件，城门与花盆各2400移动间隔的物理帧率29.939/29.847，p95约33.2ms，仍有约99ms长间隔。
- 高端机先使用原生底座渲染配置，荣耀已验证 1080p 输出和 60 Hz 屏幕刷新。场景原生分辨率与实帧 60 FPS 仍待验证。其他主流高通/天玑只有分档与通用代码覆盖，逐机实测未完成。
- RG477M缓存/defer2/450/4槽/FIFO/timing/BC2已固化并发布1.0.2-preview，草叶/天空更多场景、过图和长流程仍待回归，物理约99ms长间隔继续定位。
- Swappy2.1.3实验SIGABRT/signal11根因仍未确认，产品已完整移除。当前原生呈现候选T69已通过三轮HOME，但GPU间接调度参数CPU回读触发全批同步的长停顿仍待优化。两帧呈现余量约66ms是当前实验选择，实际端到端输入延迟尚未测量，默认未固化到其他设备。
- T95 阳台及户外实际 60 FPS、实体屏幕闪动复现、清晰度实质改善、主城区与战斗尚未通过。
- T96 · 完整剧情、战斗、游戏命名输入、音画同步、长时稳定性及稳定 60 FPS 待验证。
- T99 · 0.11 APK 的真机覆盖安装、菜单安全区实际触摸、标题读档、户外站立移动转镜、音频播放与实体屏幕闪动复验均因无线 ADB No route to host 记作 NOT_RUN。
- T99 · 当前历史荣耀户外游戏实帧约 29–43 FPS，未达到稳定 60 FPS；1920×1080 输出和约 60 Hz 刷新率不能替代实帧验收。

具体恢复命令与未完成修改见 HANDOFF.md。
