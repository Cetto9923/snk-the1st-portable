# T163：纹理缓存失效原因分类

基于 `e443afa`，以 `.local/t163/census.patch`（SHA-256 `67b79a0e90cfe9fda9a410536ed9eab0079a07abbfd0cd6635319fdafad8c6cf`）在 T162 的默认关闭诊断基础上，将同 key 的前置失效和后备 map 失效各拆成纹理注册 revision 不匹配、revision 匹配但 image 身份不匹配。判断仍保持原顺序和短路，不取消任何检查；计数引入额外开销，因此不做帧率比较。运行代码和补丁随后逆向恢复，补丁保留在 `.local/`。

隔离 APK `org.snk.the1st.t118memo`、`0.12-t163-img-invalid` / 68，SHA-256 `fa3f30a1af694226a35ec6b7dd7d74db10d5cb5a3aad32cc9e2369094cdd9d77`，荣耀 ROD2-W69、游戏 1.07、主街档、3 ms、T137 种子；三次场景匹配 -0.252、-0.076、0.997，第三次进入场景。原有同路线往返约 21 秒。设备实测时钟差 3498.833561934 秒，输入窗工作帧 4309–5170，排除边缘取结束标记 4440–5100 的 12 个完整 60 帧统计块。复算 `python3 scripts/analysis/t163_image_invalidation.py`；原始引擎日志 SHA-256 `3cfa59a8d8007c7e5bab50ceb3802107a2a93343b03ca69a648c342bdd82c863`，帧 CSV `5aba1f2ef1ae2678b799c64f7d32b8ce92dbbd0138bb0fe27661833eca8072c0`。

每帧平均前置同 key 失效 139.01 次，其中 **revision 不同 139.01、revision 相同但 image 不同 0**；后备 map 未通过检查 291.66 次，其中 **revision 不同 291.66、revision 相同但 image 不同 0**。后备失效与前置失效可能是同一次查询的不同阶段，不得相加。由于原条件短路，revision 不同时不会再检查 image；0 只表示 revision 匹配后未发现 image 差异，不表示不存在同时变化。资源变化的字段及具体成本尚未分类，单次路线不能推广至其他场景或设备。

源码 `register_texture_record` 在 serial、内存池、尺寸格式、布局或视图等语义变化时递增 revision；`find_image` 独立检查当前 serial 的图像身份。不能根据本次零 image 不匹配删除检查、复用过期图像或弱化同步。下一步统计登记变更的实际字段与重复模式，确认是否存在可以完整保持图像/视图语义且有上限的缓存复用；同时需验证生命周期和驱动差异，再做真机同包回切。

脚本恢复隔离存档、清单、缓存、原日志、原种子 SHA-256 `571eded1e7a43a9dd79363151148912580a8520572c94436523587ae876a42fa`、原隔离 APK `98ed56fb5187d6116e73c50100efc5b1b3c1255c010574eefa6a82c438b946e0`；RG477M 正式进程 PID 7917 继续运行。本轮未证明帧率提升或稳定 60 FPS，未发布 APK。
