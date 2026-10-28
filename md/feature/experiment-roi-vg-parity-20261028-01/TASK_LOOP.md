# ROI对照VG能力开发进度

更新2026-10-28。执行者0eba2c33-96f5-4824-bcb0-2aeab76eefbc；协调者d11b948f-e975-4574-b518-b085cf0d4385。唯一维护者为本执行者。

## 范围与基线

唯一可写工作树E:/ROI/temp/roi-dev，分支experiment/roi-vg-parity-20261028-01，devStartCommit=a9dbad24741eb6089374000a6dcef40706b24bd9。当前HEAD=59c159287cf9194756b5d6b93d5e7e998542f194（批3：增加ROI自适应边界工具和三维裂纹分割），仅提交在本分支。F树、原资料/ZIP、research/task-loop只读；不改master/deps/vcpkg/SDK交付，不push/tag/PR/删除。复制的16份规范只读。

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
- 旧Debug增量链接EXE稳定0xC0000005，out/failed-incremental/roi-operations.exe/.pdb。历史报告称同源码新ASAN隔离构建及完整重链接后运行恢复，但旧运行日志/控制变量证据不完整；失败/重链EXE哈希分别5DFB6EE54700BA62CFDB583934395CC0F5B9C831839965CA65944EB0E4AC3174、7CEF1D9B5EDD5A79E07B2C8BCC50F2628D119F2115388244CB6E8D3B38885605。已观察：旧增量产物稳定崩溃、同源码完整重链接后同一用例通过；未独立复算因果。后续显式完整链接，不能据此排除源码/布局混用等原因。ASAN用现有VS工具链，全部out隔离，无新增依赖；不称最终参数组做过全量ASAN。
- 初始新帧changed=0来自测试残留同心已提交球/圆柱遮挡Cone。隔离其他ROI后断言未放宽，位置检查通过，符合原型默认深度测试语义。
- 初始Box int64转long double警告已显式转换纠正；最终正常双配置构建没有新warning。

没有真实CT、VG像素等价、安装态SDK或性能验收。公开头为已授权可选扩展；私有显示适配应由协调者安排R3独立执行者复核，当前只宣告实现与本地测试完成。所有构建/测试进程已退出（再次结束前核对）。

批2已提交8f7645077548ff735e056ad9bb32026cc4278004并回报协调者；批3开始（自适应矩形/多边形/线与裂纹），批4/5未实现，5边界仍待协调者。

## 协调者裁决与独立复核处理（批3继续）

已读out/review-batch1-2.md。固定8f复核不是当前dirty树复核；批1/2仅是开发恢复点及局部测试证据，不是R3整体准出基线。

F2：明确这是破坏性ABI变更。独立MSVC x64探针固定a9→8f：RoiPrimitive600→632、RoiThresholdParams56→176、RoiNode616→648 bytes；RoiMorphologyParams24不变但新optional占padding，不能混用。所有边界消费者（旧SDK、旧二进制、外部调用方、Host/Feature/测试/库）必须与新版头一致重编，不得混用。只加可选字段保留的是已查旧源码调用与缺省语义，不是二进制兼容。批3后布局未按这些固定数字重新测量；不改代码规避布局变化。已新增本目录交付说明.md记录强制重编要求。

F1：已确认的既有测试判据缺陷、原失败原因待证。Hide→Unbind→最后tracker析构→End→Poll fence，在GPU已完成时reader合法为0；断言没有frame完成事实却要求held。此路径可解释间歇性，但不能当当次根因；本轮不修断言，不以复跑结案，相关生命周期验收仍受阻。

链接表述：已观察旧增量产物稳定崩溃、同源码完整重链接后同一用例通过；未独立复算因果。旧ASAN/core-relinked运行日志为空，不能作为独立运行证明；完整命令与obj哈希控制变量不足，不宣称仅增量异常或源码已排除。失败EXE/PDB、原日志路径保留。后续out/run-command.py输出*.run.txt，记录完整argv/命令、cwd、Git原始输出、PID、退出码和EXE摘要。

工作树状态从本批起仅附git rev-parse HEAD及git status --porcelain原始输出，不以干净概括；当前有本人未提交批3代码、表单及记录改动。批5裁决已明确：复用现有Host RenderEffect，单effect占用时明确拒绝，不改其架构、不另造第二套体渲染；后续照此实施。

## 批3实现与本地验证完成（整体R3准出仍受F1阻塞）

已加AdaptiveRectangle/AdaptivePolygon/AdaptiveLine/Crack显式模式及可选参数组；旧Threshold/SeedGrow枚举和值/缺省路径保留。矩形网格对齐、iso迭代/窄开口保护，平面梯度峰吸附/刚度，有限深度线成员栅格化，3D暗结构种子/Planar/Linear/Free/索引限制框已实现。判据是项目实现，不宣称VG内部算法或VG默认参数等价。新seedRoi依赖、准备签名、worker读者、派生输入已接原链；Qt新增动作与适用参数，初次换源将裂纹框设为完整源extent，后续不覆盖用户编辑。

新增独立真值：343→125→27逐层矩形；97体素有开口壳与Void闭合125；uint64等值面阈值2^63；平面内梯度吸附及邻切片干扰拒绝；线5/未吸附10；Planar暗平面81/Linear拒绝1，Linear暗通道9/Planar拒绝1，限制框5；seedROI输入保留、quality单参数签名篡改拒绝、准备阶段取消被接受（没有证明进入Crack BFS）。现有HostDetachRetry加入实际Host自适应边界一层剥离、裂纹从单seedROI扩展至限制框而非困在旧草稿、取消恢复的逐体素断言。

后续runner已为全部新构建/测试生成完整*.run.txt，原始Git状态以这些文件为准。当前HEAD=8f7645077548ff735e056ad9bb32026cc4278004，有本人批3未提交改动及新增交付说明；不继承批1/2的整体R3准出。最新最终平面约束构建日志out/batch3-debug-plane-build.log/run.txt与batch3-release-plane-build.log/run.txt均成功、无新warning，Debug还编译Qt手工目标。最终平面约束快照Debug24/24通过44.22s，Release24/24通过24.39s；out/batch3-debug-plane-tests.log/.run.txt、batch3-release-plane-tests.log/.run.txt保存完整命令、原始Git状态、PID和退出码。此前快照证据不扩大覆盖。

批3逐文件：RoiTypes.h追加模式与可选adaptive/crack组；RoiOperations.cpp新增平面/结构张量算法、依赖/指纹与整数iso边界；编辑Feature追加seedRoi原worker读者/派生输入；DataGraph测试与1条注册、编辑Host实际流程、Qt RoiTest/ModulePanel/ParameterEditor/UiText；TASK_LOOP及交付说明。共12文件。没有新target/第三方依赖；CMake只有现有target测试注册。新操作结果沿用原Contour/VoxelSet、既有overlay/phase；没有位深、真实CT/VG精度/性能或安装态验收。

公开布局继续变化，所有边界消费者必须一致重编，禁止混用；本批本地通过不解除F1、ABI迁移或独立复核的整体准出阻塞。后续批4精修/平滑，批5按协调者既定single-effect裁决。

批3已提交59c159287cf9194756b5d6b93d5e7e998542f194并回报协调者；批4开始精修/平滑，5随后按single-effect裁决实施。后续报告只引用原始Git输出，不继承无提交改动的概括。

## 批4精修与平滑（提交前本地验证）

新增RoiRefinementParams可选搜索距离/灰度梯度阈值，RoiSmoothingParams可选Gaussian sigma（体素单位）；旧Morphology枚举序号和缺省球核保持。精修沿物理边界法线搜索梯度峰，平滑用有限3sigma可分卷积和0.5二值截断；强度/搜索距离0保留原定义。输出走原VoxelSet和原RoiOverlay/QueueDisplay/StartDisplay/PollDisplay，没有新显示架构、线程或数据发布协议。不是VG内部算法等价声明。

逐文件：RoiTypes.h新增末尾枚举/optional；RoiOperations.cpp算法与签名；RoiOperationsTests.cpp新增VgBoundary独立灰度边缘和七体素真值/零强度/非法值/取消/篡改；DataGraph/CMakeLists.txt仅注册现有target测试；RoiEditingTests.cpp新增实际Host精修/平滑及取消恢复；RoiTest.cpp/ParameterEditor.cpp/UiText.cpp手工动作、参数、中文；本记录。

最终候选构建：out/batch4-debug-final-build.log/.run.txt（roi-parity Debug五目标含Qt手工），out/batch4-release-final-build.log/.run.txt（vs2026-x64 Release四目标）。全部成功，无新编译warning，明确完整链接。候选测试out/batch4-debug-tests.log/.run.txt为25/25、42.50s；out/batch4-release-tests.log/.run.txt为25/25、24.29s；日志包含完整命令/cwd/PID/退出码及HEAD/status/diffstat、逐修改/新增文件sha256和运行后未变检查。候选HEAD为59c159287cf9194756b5d6b93d5e7e998542f194，文件为本人未提交批4，不将它冒充提交验证。提交后相同25项再跑，证据预定out/batch4-debug-committed-tests.*和batch4-release-committed-tests.*，以实际退出码为准。

VgBoundary独立真值：9×3×3灰度条x2..6，初始x2..4的27体素精修至45；高阈值/搜索0均27。旋转各向异性源上3³块sigma1得中心+六面中心共7体素，sigma0为27。HostDetachRetry才调用新Host业务；All无参数不调用TestHostEditing，不合并覆盖。未跑真实CT、VG/性能/安装态验收。

已读批3复核，批3a按协调者安排在批4提交后、批5前独立处理A1梯度数值/A2 Void/T1 mask长度/E1错误文本及T2签名与取消覆盖。复核发现未在产品运行复现，修复后以新真值测试为准。5³壳位于9³源域，不能写成9³壳。当前批4不夹带这些更改，不改F1断言。破坏性ABI及边界消费者一致重编要求继续有效，F1原失败原因待证，链接因果未独立复算。

## 批3a独立更正（A1/A2/E1/T1/T2）

按协调者裁决排在批4 b7f77276之后、批5之前。复核发现未在产品运行复现，修复后以新真值测试为准。本人承担产品改法和验收，子代理仅原UI/测试定位。

- A1：自适应吸附以max梯度分量缩放，比较相对局部灰度max(1,abs(gray))的幅值平方与double epsilon（用等价不平方原数的比较避免上下溢），不可靠则保持输入；正规化方向后投影，步长钳制搜索半径，最终有限性检查。不改旧Threshold/SeedGrow。VgAdaptive同9³ Float64阶跃：1e-200保持x2.5，1e200吸附x3；x2.75探针分别true/false，x3.25均true且控制点有限。
- A2：Void实现改为源索引轴上两端材料夹住的暗游程长度<=floor(Void)才同步桥接，只看原前景，不递归扩张。删除ceil(Void*0.5) Box闭合，公开注释不改。VgAdaptive的9³源域中5³厚1壳真值：5³-3³=98；删1得97，Void1封口并保留整个5³=125；删2×2得94，Void0/1/.99均94，中心非成员。真正9³壳的相应算术是9³-7³=386、删1=385、删4=382，封闭实体729；本轮未运行真正9³壳测试，不把9³源域当9³壳。
- T1：所有新Host grow/adaptive/crack/refine/smooth mask循环调用RequireHostMaskExtent，先检查完整/错误和精确extent字节数；空数组不再以空循环通过。TestHostMaskLength用expected8、got0/7注入两负例，必须抛含expected/got的可读原因；在HostDetachRetry进入业务前调用。
- E1：UiText新增RoiError全部14个非零码的具体中文原因，普通GetFlowText展示整数error；后端operation.message转发；Sphere等不适用图元、旋转Box按动作disabled原因提前约束，后端拒绝仍权威。QtFeature.RoiUiText只测文本，不创建窗口/GL：14码均进入普通反馈，0无错误，255明确未知码。
- T2：VgAdaptive逐项篡改adaptive的iso/iterations/void/search/edgeThreshold/smoothing/lineRadius/initialPrimitive共8字段及crack的type/quality/indexBounds/seedRoi共4字段，必须InvalidRequest且commitId不变。这是批3新增字段覆盖，不扩大为全部旧/新参数任意组合证明。取消仅证明被接受，无BFS阶段断言；HostDetachRetry调用TestHostEditing，All不调用，分开覆盖。

逐文件：RoiOperations.cpp为A1/A2；RoiOperationsTests.cpp为A1/A2/T2；RoiEditingTests.cpp为T1；RoiTest.cpp为E1静态动作约束/后端原因；UiText.h/.cpp为错误映射；Automation/main.cpp及CMakeLists.txt为既有target新增文本测试入口/注册；本记录与交付说明。没有公开ABI新改动、线程/发布协议改动、新依赖或SDK交付物改动；不改F1断言，不重开ABI/链接结论。

候选构建out/batch3a-debug-build.*（roi-parity Debug六目标含Qt手工/自动化）与batch3a-release-build.*（vs2026-x64 Release五目标含Qt自动化）全部完整链接成功，无新compiler warning。候选测试out/batch3a-debug-tests.*为26/26、43.56s，batch3a-release-tests.*为26/26、24.69s。原始Git状态、命令/cwd/PID/退出码、逐文件sha256及运行后未变检查在各run.txt。提交后同一26项复跑证据预定out/batch3a-debug-committed-tests.*及batch3a-release-committed-tests.*，以实际退出码为准。最终diff out/batch3a-final.diff供协调者复核。无真实CT、VG对照/性能、安装态及R3整体准出。

## 批5实现、F4诊断及交付参照（本节为最新恢复信息）

本批提交前HEAD=4deadf0252108955bf8021ac2d24f45c590038e0，改动均为本人所有；本节与代码一并提交，提交后实际被验HEAD/status/diffstat/逐文件SHA256以out/batch5-debug-committed-tests.run.txt、batch5-release-committed-tests.run.txt为准。工作树始终E:/ROI/temp/roi-dev，分支experiment/roi-vg-parity-20261028-01；b7f对照树E:/ROI/temp/roi-dev-b7f已获协调者批准，只读源码、独立out，保留不删除。后续批3a-2必须独立在批5之后，A1局部搜索窗灰度跨度及E1正式目标隐式Begin，尚未实施。

### 功能与逐文件变化

可选RoiMetadata.presentation含独立volume开关、RGB[0,1]、采样不透明度倍率[0,1]、边界Default/AllOnTop/Off；缺省None不启用volume。颜色/倍率作用在现有CT scalar composite/TF1D中，不创建第二个volume/mapper。复杂ROI在原display worker准备局部源索引bbox RGBA，重叠按显式ref/catalog稳定顺序首个ROI优先。CPU/GPU已知数组约各4×候选体素数bytes；有GPU最大3D纹理extent与浮点坐标误差拒绝，未做1536³性能/VRAM验收。非scalar/非composite/TF2D显式不支持。UI以SetPresentation操作正式ROI，显示准备/实际帧状态分开；单effect槽被占用时拒绝且目录commitId不变。

| 文件（相对本工作树） | 归属与变化 |
|---|---|
| MVVCVTK/include/Data/RoiTypes.h | 追加边界枚举/显示参数组，metadata尾部optional |
| MVVCVTK/include/Data/DataPayloads.h | 验证新可选显示字段，旧None条件不变 |
| MVVCVTK/src/Data/RoiService.cpp | 验证/保存可选显示设置，旧metadata写入未携带新组时保留已有新组 |
| MVVCVTK/src/Data/RoiArchive.cpp | 恢复前验证新元信息，非法值原子拒绝 |
| MVVCVTK/features/RoiEditing/include/Host/RoiEditingHostFeature.h | 追加SetPresentation和optional请求/状态 |
| MVVCVTK/features/RoiEditing/src/RoiEditingHostFeature.cpp | 复用RoiOverlay/Queue-Start-PollDisplay，单worker体素准备、条件发布、单槽接纳/回滚、原actor边界phase；新写入沿用发布重入guard |
| MVVCVTK/features/RoiEditing/src/RoiVolumeEffect.h/.cpp | 私有现有RenderEffect扩展，Product/Texture和采样前FrameUse；无新增volume actor/mapper |
| MVVCVTK/features/RoiEditing/CMakeLists.txt | 既有roi_editing target追加私有源 |
| test/DataGraph/RoiOperationsTests.cpp及CMakeLists.txt | metadata/归档/旧调用保留/NaN/非法归档真值及注册 |
| test/RoiEditing/RoiEditingTests.cpp及CMakeLists.txt | 实际volume/边界RGBA、单槽拒绝、frame use拒绝/默认无登记、实际Host开启/关闭及受阻体素准备Detach；新增2注册 |
| test/QtHost/Manual/Modules/RoiTest.cpp | SetPresentation面板与显示状态 |
| test/QtHost/Manual/Support/UiText.cpp | 显示参数/选项中文及业务说明 |
| 本TASK_LOOP及交付说明 | 证据、失败、ABI/生命周期限制与恢复信息 |

### 工程、构建与画面判据

私有源列表触发ENGINEERING 11.1。E树重新configure roi-parity（继承vs2026-x64，关不相关Feature）与完整vs2026-x64，out/batch5-{lean,full}-configure.*及展开trace。以实际cache/CMake条件展开的add target/FOLDER逐项核对Select-Xml //Project[@Path]：33/33和87/87，缺失/多余/组差异均0，均含4个CMake辅助项目；out/batch5-*-solution-audit.tsv、batch5-*-select-xml.txt、batch5-solution-audit.txt。子代理曾给34/79的错误估数，已撤回，不采用。configure有既有CMake4.3 CMP0200开发者warning，不修改依赖/策略来消警。

最终新采样前持有版本：Debug六目标完整链接out/batch5-presample-final-debug-build.*，Release六目标out/batch5-presample-final-release-build.*（ROI操作/基础/编辑/header probe/Qt手工/Qt自动化）；成功且无新C++ warning。out/batch5-presample-debug-tests.*定向4/4通过。后续提交后29项参照按日志实际结果报告，不能预写通过。

画面验证是合成真实OpenGL/Host路径，不是VG像素等价或真实工件：128×128全帧RGBA；changed按RGB任一字节不同，红色R>G+8且R>B+8，各须>500。实际观察changed=red=2636。Disable与原CT全帧RGBA逐字节相等（0容差）；异源candidate不套旧ROI。边界同128²全帧RGB changed口径，前景遮挡下Default与只画遮挡物逐字节相同；AllOnTop须>80，实际252；Off与基准RGBA逐字节相同。采样前登记被拒时OnRenderStart=false、Failed和原因可见、队列无入项、CT像素精确；未启用volume不登记新的VolumeFrameUse（既有projection/section FrameUse仍保留）。最终快照以Debug定向1次及提交后Debug/Release各1次为逐配置观测；早期探索不并入最终快照次数。

### F4：原始失败、对照与诊断（不改产品去迎合断言）

原始候选Debug整套29首跑28/29，总37.64s，All22.87s，out/batch5-debug-tests.log:179是TestSelectedSurfaceLayerSections中原297行Require(cancel.called&&cancel.ok&&cancel.held)。Release首跑29/29、30.35s只作参照，不能抵消Debug。原共有25预跑24/25、36.26s，与b7f CPU构建并发。原29与25的All调用顺序相同，4个新增注册不是All内的前置状态。

协调者要求的空载3次在与首跑21/21 SHA相同的代码上均24/25：36.81/36.07/36.05s，out/batch5-idle-common25-{1,2,3}.*。有.25s CPU采样/最终已观测进程CPU，32逻辑核，系统均值6.41/6.42/6.14%；无本任务编译并发，不声称背景进程绝对静止。原首跑无CPU采样，不能事后还原其实际负载。

b7f独立树首次空载25/25、47.62s；补空载3次25/25、50.92/49.32/49.22s；两版本selected-layer CLI各3次均过。b7f带载第1次24/25、40.70s，同一断言；第2次在停止要求到达前完成并25/25；第3次测试已先完成并失败（41.28s），其负载构建稍后被停止；带载实际2败1过。负载同四目标Debug/parallel4、独立roi-parity-load binaryDir，CPU/线程/起止全留baseline out/，不冒充与历史未知CPU完全一致。b7f无4个新项，记N/A，不写29/29对照。

曾按早期裁决试加3处默认no-op/dirty优化A；A构建已自行成功但未测试，随后仅撤回本人3处，out/batch5-default-compat-A-withdrawn.patch与batch5-restored-snapshot.tsv验证21/21 SHA等于原29首跑。A记“未测试已撤回”，不是修复，没有进程被终止；后来的负载控制器第3轮确实按要求终止，见baseline-loaded-controls-stopped.txt，二者不能混淆。

F4定性：called/ok只证回调与Cancel返回成功，不蕴含GPU仍在飞；held是owner字符串的读者阻塞者，缺少未完成frame前提。Layer::Unbind→最后tracker析构End→同调用Poll，GPU完成时reader==0合法。out/batch5-selected-layer-attribution.md及batch5-selected-layer-assertion-semantics.md有未改文件SHA、触点行号与语义论证。

独立Probe只在out/sequence-probe；受控Reader/Fence及原断言未动。匹配CTest cwd/PATH的out/batch5-sequence-ctest-env.log:46–48实际捕获called=1/ok=1/held=0、reader1→0、frame481 glClientWaitSync=0x911A GL_ALREADY_SIGNALED、open/pending/callback all/window全0、DROPPED=0。反向样本held1、0x911B TIMEOUT、pending1/callback4，说明有分辨力。Probe会改时序；**未证明原始3次失败各自均为合法释放，只证明该类失败存在合法实例且断言语义不成立**。不把原始失败写成通过。

前缀/分组仅线索：0/5/9及单8 held1，6/7/8/10及单6 held0，非单调；在已测诊断中最小非空集合是{TestSparseProjectionCapRetirement}，单用例接SelectedLayer即可触发。见out/batch5-sequence-diagnosis.md和每次run.txt，不据此认定该前置有产品缺陷或批5因果。

F1/F4是同一类判据设计问题的两个实例（均在没有GPU仍未完成前提时要求reader必须held），不是两处互不相关的产品bug。本轮不改两条断言，不以复跑结案。协调者已接受F4诊断并允许批5在静态安全论证后作为开发提交，整体R3仍受既有F1及后续独立复核限制。

### 静态安全与剩余边界

out/batch5-frame-reader-safety.md逐路径说明：已绘制projection/section先QueueCompletion强持FrameUse再draw；取消/解绑只清CPU/cache和弱观察，不能清帧回调捕获；TIMEOUT保留，GPU完成或强制finish后才释放。新Volume曾发现OnRenderStop事后登记的自有缺口，已独立修到OnRenderStart采样前登记Product+Texture+reader；拒绝禁用并Failed、默认不新增体FrameUse、OnStop只解绑、完成队列继续持有。该修正与F4默认路径无关，不修改Core Reader/Fence。上下文失效为显式失败/资源销毁边界，不冒充成功或已做驱动故障验收。

V05材料表面生长未冒充实现：SurfaceDeterminationHostTypes.h:79–100的GenerationSnapshot给点/三角形/有效性/可选isoEstimate，注释仅保证已检查的三角形条件；HostFeature.h:35–44提供snapshot，无通用已确定表面体素侧/闭合屏障查询契约。现有SurfaceInterior/Layer不等于材料界面种子生长。需要标定表面侧分类/闭合与部分ROI边界定义，由协调者决定后续，不自行扩Surface模块。1/2/4/8bit按用户决定未做。无真实CT/VG精度、安装态SDK或性能/1536³验收。

公开字段继续是破坏性ABI扩展，所有边界消费者一致重编，禁止混用；原8f尺寸数字不当作当前布局实测。旧链接结论仍是“已观察：旧增量产物稳定崩溃、同源码完整重链接后同一用例通过；未独立复算因果”，保留旧失败EXE/PDB与日志，不重开或弱化。

## 批3a-2（最后一批更正，A1/E1）

恢复点/归属：本批开始于4a895e70f2ee6e0cdabf16cada14d4e4e189de2b，当前为本人未提交改动。批5该提交后Debug28/29、39.96s（同F4），Release29/29、31.47s；两run.txt均HEAD=4a895e70、17 SHA及17条unchanged=1。实际最终HEAD和原始status仍以本批提交后run.txt为准，不以“分支干净”概括。

### A1：灰度量级/偏置判据

来源out/review-batch3a-20261028.md及协调者A1追加裁决。旧max(1,abs(gray))使0→1e-8和1e12→+100不吸附，属剩余P2。现仅GetAdaptiveCurve改用当前物理搜索球/平面内有效候选的灰度跨度：先用GetGrayOffsets原生作差（避免uint64先舍入），再分解spanScale/spanUnit与梯度缩放平方比较；无绝对1下限，denorm仅保护零跨度。无可靠峰仍保持输入，不发布非有限坐标。旧Threshold/SeedGrow visitor未改；GetGrayGrowth与4a逐字节一致，out/batch3a2-legacy-growth-audit.txt有SHA。

DataGraph.RoiVgAdaptiveScale新独立真值：9³源、z4、左控制线x2.5，0→100、0→1e-8、1e12→1e12+100都吸附到x3；x2.75=false/x3.25=true；独立729体素比较x3..6/y2..6/z4，共20，三组完全同集合。常值7平区x2.75=true且所有控制点有限，不吸附。原1e-200/1e200两非零幅值现均吸附，此处明确更新旧1e-200回退期望，因为旧回退正是被撤销的绝对量级门槛，非放宽几何真值。原plane81、line5/10等常数未改；Debug定向RoiVgAdaptive/RoiVgAdaptiveScale 2/2通过。

### E1：恢复隐式Begin与迭代参数前检

修复批3a引入的UI回退：onObserve草稿优先；没有draft时按AdaptiveRectangle/Polygon/Line各自的roi参数读取正式目标解析图元，并用实际源网格判定Box对齐。合法正式Box/Contour可用，不靠禁用阻断原handler隐式Begin；Sphere与旋转Box仍禁用，后端校验保留且为最终权威。

实际后台Qt测试QtFeature.RoiImplicitBegin证明无draft+正式Box动作可用，经真实按钮/记录/隐式Begin/异步后端得到独立mask；Sphere草稿优先于有效正式Box而禁用，正式旋转Box在无draft时禁用，两者后端直接请求独立返回UnsupportedRoi。

真实入口暴露旧adaptiveIterations默认JSON数值与GetId仅字符串的接线缺口，首次run为InvalidInput并保留。现只加本地GetAdaptiveIterations，兼容旧十进制字符串/JSON非负整数，均保留UINT_MAX上限；handler在隐式Begin前预检，不改全局GetId或Grow分支。实际模块各自断言：字符串1→27、字符串UINT_MAX→0（最多3层后空，提前终止）、数值0→125、数值1→27、数值UINT_MAX→0；负数、小数、超UINT_MAX数值、非数字字符串、超界旧字符串均InvalidInput且迭代原因，draft_count/live_computations/admitted_computations各0。admitted计数依据现有record.admission.isAccepted，未调用SetAdmission(true)的缺失值计未接纳；原始JSON缺失本身保留，不伪造后端内部调用计数。

### fixture缺陷与坐标更正（不得静默替换真值）

初版测试错误地把“源索引[2,6]³去一层得[3,5]³=27”套到固定世界Box[2,6]³上，并误认为HostReload raw origin0/directionI就是内部RAS0/I。HostValueTypes.h:33–41规定输入为ITK/LPS，DataManager.cpp:118–149对XY反转；9³、spacing1、输入方向I时，内部RAS XY原点=-(LPS原点+8)。原默认raw origin0实际内部RAS(-8,-8,0)/I，源X/Y[-8,0]与固定世界Box[2,6]不相交，正确独立期望是0而非27。这记为fixture缺陷，不是产品修改、不作旧27通过。

曾进一步声称raw LPS方向(-1,-1,1)可得到内部RAS0/I，此说法已撤回：方向翻转同时改变RAS direction，被前提断言拒绝，记fixture前提错误、不作通过。最终正例只使用raw方向I：LPS origin(-8,-8,0)→RAS0/I，和LPS origin0→RAS(-8,-8,0)/I；每次先断言实际descriptor的origin/direction，失败输出expected/actual完整JSON。第一例源索引Box[2,6]³剥一层27；第二例世界Box随源平移，仍27且逐729元素完全相等；第三例维持世界Box[2,6]在默认RAS源外，明确验证0。没有改数据加载或坐标转换实现。

早期组合UI测试120s超时也保留：记录显示单操作约百毫秒完成但观察/导航间出现约30s空档。该测试改用项目现有Wait的默认10ms事件观察分支，仍由CTest120s/runner180s保护，不主动驱动Host tick、不放宽业务断言；最终Debug实际UI用例11.12s通过。未把早期fixture错误/超时写成通过，也不对空档唯一因果作过强归因。

### 逐文件与验证状态

RoiOperations.cpp为A1局部窗口标尺；RoiOperationsTests.cpp及DataGraph/CMakeLists.txt为新灰度等价真值/注册（原常数保留）；RoiTest.cpp为E1按目标可用性及本地数量前检；Automation/TestCaseRunner.cpp/.h为后台实际UI三几何配置、参数和双向拒绝；Automation/main.cpp/CMakeLists.txt为专用入口/既有target注册；本记录和交付说明更新语义与最终限制。无公开SDK布局新变更、无Core Reader/Fence/线程/数据发布或依赖修改。

总测试从29新增DataGraph.RoiVgAdaptiveScale、QtFeature.RoiImplicitBegin为31，原29不删除。后续完整候选与提交后Debug/Release31项、逐文件SHA和运行后未变以out/batch3a2-*-tests.*、batch3a2-*-committed-tests.*实际结果为准；不得将F4失败稀释成全过。测试注册走既有例外，没有新target/Folder，已有33/87工程核对不因本批注册改变。

本批完成后直接最终交付说明收口，不再新增功能。F1/F4同类判据缺陷、原始失败未逐例证明合法、所有边界消费者一致重编/破坏性ABI、旧链接因果未独立复算、材料表面生长依赖及无真实CT/VG精度/性能/安装态验收限制继续有效。


批3a-2最终候选验证：Debug完整31/31、69.13s，Release31/31、43.28s，out/batch3a2-debug-tests.*与batch3a2-release-tests.*。本轮All通过仅参照，不宣布F1/F4修复，不覆盖批5原始/空载失败。out/batch3a2-test-set-audit.json确认原29全在、仅新增RoiVgAdaptiveScale/RoiImplicitBegin。双配置六目标已在各build/observer-build日志完成；最终代码稳定后Debug实际UI11.12s通过，Release完整31包含同一UI用例。CMake仅测试注册，configure/发现/构建/运行按既有例外；无新target/依赖。最终diff预定out/batch3a2-final.diff，提交后同一31项再次以batch3a2-{debug,release}-committed-tests.*记录被验HEAD与逐文件SHA/运行后未变。

迭代参数的原始回执索引out/batch3a2-ui-parameter-evidence.json：合法回执admission.isAccepted=true；参数错误未调用SetAdmission(true)，字段缺失如实记为缺失而非伪造false，已接纳计算计数按true计1、其余0；各非法输入同时实测draft_count/live_computations为0。fixture前提错误、旧27来源和0的几何推导、负方向错误撤回、早期等待超时均保留，未静默替换。


## 最终收口（代码与文档提交分离）

代码被验HEAD固定为4fd4337ec3e74eff91ac1ccff8d0d820874f62ee。提交后Debug31/31、68.42s，Release31/31、41.24s；out/batch3a2-debug-committed-tests.log/.run.txt、batch3a2-release-committed-tests.log/.run.txt均保存该HEAD、原始git status/diffstat空输出、10项逐文件SHA及10条snapshot_unchanged=1。两项新增与原29集合审计见out/batch3a2-test-set-audit.json；不是用新增项稀释旧项。本轮All通过不结案F1/F4，原始28/29、批5空载3/3失败不覆盖。

第三轮测试实际上已在15:16:08.064447Z完成并24/25失败，早于15:16:49.6698674Z停止；停止的是尚未结束的负载构建。此前“第三轮测试中断/排除”的说法已撤回，实际带载测试为2败1过。

本次后续提交仅收口TASK_LOOP与交付说明，代码未改变，不把文档HEAD冒称代码提测HEAD。文档提交用“本次纯文档收口提交”指称，精确hash在out/final-git-state.txt与最终回执；文件不能在同一Git提交内写死自身hash，否则内容改变又会改变hash。以git diff --name-only 4fd4337e HEAD逐文件核对只出现这两份md；不是重新运行了代码的声明。

最终功能开发恢复点包含批1增长、批2形状/形态核、批3自适应/裂纹、批4精修/平滑、批3a更正、批5显示与帧安全、批3a-2灰度标尺/隐式Begin。1/2/4/8bit按决定未做；V05材料表面生长依赖缺口未扩Surface模块。无真实CT/VG精度、安装态SDK或性能验收。F1/F4共同判据缺陷、原始三次失败未逐例证明合法、破坏性ABI需所有边界一致重编、旧链接因果未独立复算均保留。工作树/对照树和原始失败证据全部保留；不push/tag/PR，不改主干/F生产树/原SDK。

本执行者代码与文档任务收口；后续独立复核、统一测试判据设计、Surface屏障接口和正式SDK/主干准出由协调者组织。本轮不再新增功能、不改两条断言。


## 批4a：精修轴序偏差回修（追加，保留f59原记录）

本批在已验收文档提交f59e64f48a903dee6e60d773e88f0b8686a29353之后独立提交，不回滚批5/批3a-2，不改公开头、renderer、线程、Reader/Fence或SDK交付物。当前增量仅RoiOperations.cpp、私有RoiOperationDiagnostics.h测试入口、RoiOperationsTests.cpp、3条CTest注册及本节文档。提交后被验HEAD及SHA以out/batch4a-debug-committed-tests.run.txt、batch4a-release-committed-tests.run.txt为准；此前4fd/f59为历史代码/文档恢复点，不冒称新34项验证。

### 根因、改法与确定性

旧GetRefinedCells以严格更小distance替换约束；等距时先到的axis0/1零位移可能遮住后来的有效位移。只把<改<=会变成最后到的轴获胜，将偏差转移而非消除。现键为distance升序、|displacement|降序、原法向搜索实际命中edge sample的局部物理梯度向量模降序、signed displacement降序。末级仅为确定性、无业务含义；键绝不包含轴索引或遍历序号。完全同键的distance/位移相同，成员判定等价；同模不同向量的代表不会改变之后的模比较结果。

梯度模以平方和精确比较（sqrt单调），不是对分量字典序，也不是“最大分量不同就按最大分量比”。IEEE binary64解码成整数mantissa×2^power，单分量平方范围从2^-2148到<2^2048，三项和<2^2050；以2^-2148为整数单位最多需4198位，固定66×64=4224bits栈数组可容纳（包括次正规数平方到约1e616）。无新依赖、成功比较无动态容器/堆分配。输入NaN/Inf显式InvalidGeometry；非binary64平台编译失败；指数/进位容量guard位于数组访问前，对合法有限binary64输入不可达，仅有代码路径保证；未构造合法输入触发TooLarge，不把该分支报告为已覆盖或已验证。原峰搜索规则未改，只修等距约束的合并。

### 证伪与不变真值

先只加测试、不改f59算法，实际X45/Y33/Z29；Y/Z严格45断言失败，out/batch4a-before-axis-tests.log/.run.txt保留。回退为原“仅distance<”合并规则即会分别使Y=33、Z=29，不能把链接失败当成证伪。最终3组共享同一几何/灰度生成器但3个独立CTest/CLI入口：DataGraph.RoiRefinementAxisX/Y/Z。每例源长轴9、其余轴3，灰度沿长轴2..6，初始2..4为27，独立真值5×3×3=45，并逐81体素核对；高阈值与0距离分别保持27。

3组内嵌精确模数学核对：sqrt(3²+3²)>4、3²+4²=5²、2^±1000缩放和分量置换不改变18>16；还覆盖最大有限分量平方、次正规数平方、非有限拒绝。首个非有限负例的私有Failure未被测试入口匹配，测试进程被本任务终止，原日志保留；仅测试诊断facade映射为RoiError后新定向6/6通过，不宣称该失败是产品比较错误。

既有VgBoundary原X逐体素45、高阈值27/零距离27和smoothing7/27断言全部未改；旧plane81、line5/10未改，定向6/6通过。Host高阈值场景沿用原8³输入64及逐体素参考（不是把它误记成27），完整34项中继续回归。未观察到非置换旧结果变化；未把合成回归扩大为任意实景质量证明。

### 验证与影响

原31项保留，新增3独立注册共34；仅既有target测试注册，不新增target/Folder/依赖。双配置六目标（操作/基础ROI/编辑/header probe/Qt手工/Qt自动化）完整链接，out/batch4a-{debug,release}-final-build.*；无新C++ warning。最终精确键定向out/batch4a-exact-final-axis-tests.*为6/6。完整34项候选及提交后日志使用batch4a-{debug,release}-tests.*与batch4a-{debug,release}-committed-tests.*，以实际结果为准。run快照扩展为自devStart a9以来的任务文件全集及当前改动，满足10+逐文件SHA和运行后未变；不混用文档HEAD/被验代码HEAD。

### 随最终复核校准的交付限度（替代历史段落的过强解释）

- 批5专用VolumePresentation是“真实GL绘制＋手动完成驱动”，未验证实际Core fence集成运行；GL异常负例未跑。Host业务状态观察与该专用像素/手动完成实验分开，不合并升级证据等级。
- 登记拒绝时保证ROI shader inactive、不采样ROI纹理、失败可见；CT仍照常绘制，不能写“该帧不绘制”。VolumeStrategy.cpp:187忽略OnRenderStart返回值，拒绝依赖roiActive=0；测试中的RGBA与原CT相等正是此语义。
- 单槽不抢占；generic metadata可能先成功、随后显示Failed，业务结果与显示结果分开报，不能含糊称一致成功。显式SetPresentation预检拒绝与generic元信息写入不是同一时序。
- 默认volumeEnabled=false不生成volume组，因此不创建新effect/Prepare/volume reader/frame use；完整b7f二进制行为对拍未独立执行，不声称所有场景逐位等价。
- 批3a-2的draft/live/admitted是瞬时布尔与record标志的0/1表示，不是累计后端历史次数，不能读成“证明后端从未被调用过”。数量参数前检调用路径的静态说明与这些瞬时读数分开。
- 最终独立复核out/review-final-20261029.md对批5 reader链仅为“未证实存在新的提前归还路径”（静态、未重跑产品），不升级成证明安全。原持有链文档是限定契约下推演，不替代集成/故障注入验收。

F1/F4不结案；本批不改两条判据，不覆盖原始28/29/空载失败及合法释放实例的证据边界。破坏性ABI一致重编/不得混用、旧链接因果未独立复算、无真实CT/VG精度/安装态/性能验收、位深排除与V05接口依赖限度均继续有效。批4a还需协调者定向复审，不宣布无条件交付基线。

候选完整回归实测：Debug 34/34、68.25s（out/batch4a-debug-tests.log/.run.txt）；Release 34/34、36.15s（out/batch4a-release-tests.log/.run.txt），exit_code均0、逐文件快照运行后未变。两次候选HEAD仍为f59且工作树有上述6个本批改动，不能把它们说成提交后验证。独立批4a提交之后再跑完整34项双配置，受测提交号/原始status/diffstat/累计任务文件SHA及运行后未变以batch4a-*-committed-tests.run.txt为准；后续通过不结案F1/F4，不抹除历史失败。

### 批4a定向复审后的措辞收尾

协调者回传的定向复审将P2判定为已修好（静态＋独立复算），本次只修正位数上界和不可达分支的证据口径，不改逻辑或测试期望。实现被验HEAD仍为b57cf26c6ba1a27e546a518a05609091ef488f71：Debug34/34、61.78s；Release34/34、41.60s，对应batch4a-*-committed-tests.run.txt。此次注释/文档提交与该受验提交分开，不冒称新HEAD已运行34项。

本次34项不重跑、不重新configure或构建：逐行diff确认.cpp只有整行注释变化，剔除本次改动的整行注释后非注释内容逐字节一致，测试/CMake/头文件未变；依据core/ENGINEERING.core.md第11节D0、ENGINEERING.md第11.1节纯注释例外及TESTING.md第19.2节证据复用。检查UTF-8/LF与git diff --check；本轮是静态文档/注释检查，复用既有b57运行证据，不将其改称本次执行。F1/F4、破坏性ABI一致重编、链接因果未独立复算、无真实数据验收四项不变。
