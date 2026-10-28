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
