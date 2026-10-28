# ROI对照VG能力开发进度

更新2026-10-28。执行者0eba2c33-96f5-4824-bcb0-2aeab76eefbc；协调者d11b948f-e975-4574-b518-b085cf0d4385。唯一维护者为本执行者。

## 范围与基线

唯一可写工作树E:/ROI/temp/roi-dev，分支experiment/roi-vg-parity-20261028-01，devStartCommit=a9dbad24741eb6089374000a6dcef40706b24bd9。当前HEAD=6ff5dd10a2240da75d4d22b12f297c8093565728（批1：增强ROI灰度生长并保留旧参数行为），仅提交在本分支。F树、原资料/ZIP、research/task-loop只读；不改master/deps/vcpkg/SDK交付，不push/tag/PR/删除。复制的16份规范只读。

用户授权顺序：1灰度生长；2形态学/圆角矩形/cone；3自适应/裂纹；4精修/平滑；5独立体渲染设置/边界显示。位深排除。公开头只加可选字段/枚举，旧默认行为保留；原型显示路径继续使用a9已有RoiSparse*与overlay。

## 批1已实现与文件归属

所有写入本人完成。新增RoiGrowParams可选组，未启用时旧SeedGrow绝对range与旧指纹不变。启用后：
- Static/当前区域均值Dynamic/已生长局部立方邻域Adaptive，tolerancePercent默认25，有效数据集灰度最大最小差的百分比。
- maximumRadiusMm可选物理球，slice可选源索引轴/索引（非世界轴），domain与excludedRois固定ROI修订。多种子独立生长后并集。
- Dynamic/Adaptive保留尚未接纳的连通边界，参考统计变化后重试至稳定；不回溯删除历史已接纳成员。各循环及结果合并可取消，沿用请求deadline。
- 整数先作精确差值再转浮点，避免高位uint64相邻值先舍入成同一double。
- 参数指纹、输出依赖、提交核验、worker输入读者和ApplyCandidate派生输入已同步。
- Qt保留旧Grow默认；勾选“启用参考灰度生长”后出现新参数。可显式Stay/排除ROI或冻结当前visibleRois；排除的是实际编辑目标之外的可见ROI，不跟随后台可见性变化。

逐文件：
| 文件 | 变化 |
|---|---|
| MVVCVTK/include/Data/RoiTypes.h | 新枚举/参数组，RoiThresholdParams末尾新增optional grow |
| MVVCVTK/src/Data/RoiOperations.cpp | 新模式计算、整数差值、参数指纹、依赖与提交校验 |
| MVVCVTK/features/RoiEditing/src/RoiEditingHostFeature.cpp | 新允许/排除ROI读者与派生依赖；显示实现未修改 |
| test/DataGraph/RoiOperationsTests.cpp | 新VgGrowth独立合成真值、精度/域/取消/篡改测试 |
| test/DataGraph/CMakeLists.txt | 现有target新增DataGraph.RoiVgGrowth注册，未新增target |
| test/RoiEditing/RoiEditingTests.cpp | 实际Host worker/预览/单切片/输入ROI/cancel恢复用例 |
| test/QtHost/Manual/Modules/RoiTest.cpp | 新参数解析、冻结可见ROI、实际编辑目标跟踪 |
| test/QtHost/Manual/Modules/ModulePanel.cpp | 新ROI引用选择器接入 |
| test/QtHost/Manual/Support/ParameterEditor.cpp | 新参数适用性/旧range隐藏逻辑 |
| test/QtHost/Manual/Support/UiText.cpp | 中文参数名与模式选择 |
| 本TASK_LOOP.md | 唯一进度记录 |

## 批1有效验证

环境：VS18/v145，MSVC19.51.36246，CMake4.3.3，MVVCVTK_DEPS_ROOT=F:/code/vs/MVVCVTK-worktrees/experiment-feature-integration-20260905-01/deps/official；MVVCVTK_DEFX_ROOT=F:/code/vs/MVVCVTK/deps/third_party/defx。TEMP/TMP始终本树out/tmp。out/run-command.py记录PID/保护期限、退出码和日志；输出不在源码目录。

- 首次全vs2026-x64 configure/generate成功，out/configure-roi-parity.log。
- Debug完整preset：数据操作、基础ROI、编辑、header probe已构建；Qt手工目标全Feature组合编译成功。最终相关构建out/batch1-debug-candidate-build.log；Qt编译out/batch1-debug-final-build.log。
- 定向out/build/roi-parity继承vs2026-x64，仅关闭不相关Crop/Gap/Part/Surface/Artifact/Rotation/Metrology；ROI/Qt保留。配置日志out/roi-lean-configure.log。Release五目标数据操作、基础ROI、编辑、header probe、qt_feature_manual编译成功，out/batch1-release-final-build.log。没有修改开关定义/依赖。
- 最终Debug：ctest --test-dir out/build/vs2026-x64 -C Debug -R '^(DataGraph\.Roi|RoiEditing\.)' --output-on-failure，22/22通过，59.90s；out/batch1-debug-final-tests.log。
- 最终Release：同正则，test-dir=out/build/roi-parity，-C Release，22/22通过，41.24s；out/batch1-release-tests.log。发现数22与运行数22一致。
- 新模式一维手工真值Static/Dynamic/Adaptive分别3/5/8体素；分支均值重试5体素；旋转、非零extent和各向异性下单切片9、2mm球5；高位uint64、旧range、显式ROI排除/依赖、签名篡改、非法参数和取消均通过。
- 既有稀疏projection/cap/reader/生命周期回归在All中执行，沿用同一RoiOverlay、QueueDisplay/StartDisplay/PollDisplay、RoiSparseProjection::Layer/GeometryBuilder。没有生成或假称存在PrivateRoiDisplayPhase。
- git diff --check无错误；无新compiler warning。CMake仅测试注册变更，按ENGINEERING 11.1既有例外验证configure/发现/构建/执行，无新增target或依赖传播。
- 未运行真实CT、VG对照、安装态SDK或性能比较；不能将上述合成/实际Host测试称作真实工件验收。

曾出现并保留的异常：早期Debug在并行构建期间运行Host10项，All的TestCapFeedbackFrameRetirement报“actual Updating feedback draw lost reader before its frame completed”（out/batch1-debug-host-tests.log）。没有修改显示断言/实现。空载隔离通过32.94s，再连续3次通过31.36/31.51/32.32s；最终当前代码Debug/Release的All也通过。首次失败原因未归因，不称历史失败或已修复；已报协调者。

## 后续状态、边界与恢复

批2实现及本地验证已完成，批3–5尚未实现；R3独立复核仍待协调者。下一步按顺序实施自适应/裂纹，保持旧API默认和原型显示路径。

批5前置事实：本树无PrivateRoiDisplayPhase符号，实际a9是RoiOverlay+RoiSparseProjection。现有FeatureViewService/RenderEffectBinding能绑定当前Volume mapper/shader，但AppRuntime.cpp:615与BaseVisualStrategy.cpp:127每视图单effect，Crop会占槽。已向协调者确认是否允许在现有RenderEffect接口扩展ROI着色并在占槽时拒绝；不自行改多effect或另造体渲染架构。边界显示仍可在原overlay内扩展。材料生长需要已确定表面的明确来源；若现有专用接口不足只报缺口，不扩表面模块。

公开参数属已批准R2扩展；涉及渲染资源/线程/发布的R3批次仍需未参与实现的执行者独立复核，已请求协调者安排。当前批1没有改显示/线程调度/发布机制。

## 探测与只读派发

初始ROI命名42文件；RoiOperations746行67598bytes，编辑Feature1711行151192bytes；操作测试426行50772bytes，编辑测试1362行181421bytes。任务2累计3/7个子代理：b73d1c22测试入口、32f079f9参数/形状传播、e15727f2原型显示。Paseo实际核实均codex/gpt-6-luna、effectiveThinkingOptionId=low、runtime/currentMode=full-access、parent=本执行者。全部只读E树、无写入；可复用同代理继续取证。

子代理参数单元没有覆盖Feature目录时说未找到Sparse文件，已按真实存在文件纠正，不作为项目缺失。本人审方案、原文、diff和最终验证，子代理不承担写入或最终验收。

## 批2实现与本地验证完成（独立复核待协调者）

新增可选RoiMorphologyKernel，None保持Sphere/物理球的旧行为；Box按YZ行计算X闭区间，不展开立方核。新增RoundedRectangle/Cone枚举；圆角使用可选RoiRoundedRectangleParams{halfSize,radius}，支持非正方形真实圆弧角和通用仿射；旧RoiPrimitive字段含义不变。查询、保守Bounds、校验、变换、参数/几何签名、归档和手工参数已同步。Cone底面在origin沿轴-height/2处，尖顶+height/2，radius是底半径。

显示沿用RoiOverlay::SetPrimitive与RoiSparse::Surface/ClipEdges/SelectEdges。圆角轮廓和Cone封闭面进入原边缓存；源域完整包含时不伪报wasClipped。切片仍走原surface/cutter，复杂结果仍走原Queue/Start/PollDisplay和RoiSparseProjection；没有第二显示架构。

批2逐文件：
| 文件 | 变化 |
|---|---|
| include/Data/RoiTypes.h | 末尾追加形状枚举、可选圆角参数组、可选结构元 |
| src/Geometry/RoiEvaluator.cpp | 新形状Contains/Bounds/校验、解析读取尺度 |
| src/Data/RoiOperations.cpp | Box行区间核、变换/签名、取消点 |
| features/RoiEditing/src/RoiSparseGeometry.h | 参数化圆角轮廓、Cone轴框架 |
| features/RoiEditing/src/RoiSparseClipping.h | 新封闭面、原裁剪/稀疏边接口适配 |
| features/RoiEditing/src/RoiEditingHostFeature.cpp | 新形状原overlay显示/缓存失效/切片；无新资源架构 |
| test/DataGraph/RoiOperationsTests.cpp | 独立不等式、圆角111/真圆角123/Cone21、反射/归档/非法值 |
| test/DataGraph/CMakeLists.txt | 原target追加DataGraph.RoiVgShapes注册 |
| test/RoiEditing/RoiSparseGeometryTests.h | 封闭面/稀疏边/裁剪几何真值 |
| test/RoiEditing/RoiEditingTests.cpp | 实际帧投影边界、四象限和不支持像素检查；独立CLI vg-shapes |
| test/QtHost/Manual/Modules/RoiTest.cpp | 新形状/结构元表单解析和几何回显 |
| test/QtHost/Manual/Support/ParameterEditor.cpp | 新形状参数适用性 |
| test/QtHost/Manual/Support/UiText.cpp | 新形状/结构元中文选项 |
| 本TASK_LOOP.md | 进度、证据和恢复信息 |

源码路径前三组相对MVVCVTK，测试路径相对工作树。

最终Debug五目标在out/build/roi-parity构建成功，out/batch2-debug-final-candidate-build.log；Release完整preset相关四目标在out/build/vs2026-x64构建成功，out/batch2-release-final-candidate-build.log。均无新warning；Qt面板Debug已编译，HeaderProbe双配置通过。命令均显式/p:LinkIncremental=false、/nr:false，保护900s。

最终同正则'^(DataGraph\.Roi|RoiEditing\.)'：Debug23/23通过42.57s（out/batch2-debug-final-tests.log），Release23/23通过24.22s（out/batch2-release-final-tests.log）。独立实际帧运行out/batch2-final-render.log：Cone434像素，Round539像素，四象限位掩码15，不支持位置像素0。参数组有6×12矩形/1.5局部圆角半径123体素独立真值，非单位方形单纯拉伸的111体素与Cone21体素另有完整逐体素对照。

故障证据保留：
- 旧Debug增量链接EXE稳定0xC0000005，out/failed-incremental/roi-operations.exe/.pdb。该快照同源码新ASAN隔离构建通过，且不改源码不重编obj，只完整重链接后原Debug测试恢复；失败/重链EXE哈希分别5DFB6EE54700BA62CFDB583934395CC0F5B9C831839965CA65944EB0E4AC3174、7CEF1D9B5EDD5A79E07B2C8BCC50F2628D119F2115388244CB6E8D3B38885605。结论限增量产物异常，不武断认定编译器根因。后续显式完整链接。ASAN用现有VS工具链，全部out隔离，无新增依赖；不称最终参数组做过全量ASAN。
- 初始新帧changed=0来自测试残留同心已提交球/圆柱遮挡Cone。隔离其他ROI后断言未放宽，位置检查通过，符合原型默认深度测试语义。
- 初始Box int64转long double警告已显式转换纠正；最终正常双配置构建没有新warning。

没有真实CT、VG像素等价、安装态SDK或性能验收。公开头为已授权可选扩展；私有显示适配应由协调者安排R3独立执行者复核，当前只宣告实现与本地测试完成。所有构建/测试进程已退出（再次结束前核对）。
