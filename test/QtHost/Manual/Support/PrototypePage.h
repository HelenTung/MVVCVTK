// 测试用途：按原型字段描述渲染参数页；字段编辑经既有 ModulePanel 动作分派，不另建协议。
#pragma once
#include <QPointer>
#include "Modules/ModulePanel.h"
#include <array>
#include <memory>
#include <optional>
#include <QPointer>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QHash>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>
#include <functional>
#include <vector>
class QAbstractButton;
class QCheckBox;
class QComboBox;
class QGridLayout;
class QKeyEvent;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QToolButton;
class QTimer;
class QHideEvent;
class QVBoxLayout;
class QButtonGroup;
class QHBoxLayout;
struct HostRenderViewState;
class VtkAppHostSession;
namespace Manual {
class ModulePanel;
// 字段类型沿用原型 layout-schema：text/combo/modes/vector/matrix/reference/label/button/check。
struct ProtoField {
    QString id;
    QString label;
    QString type;
    QString text;
    QStringList values;
    QList<QPair<QString, QString>> options;
    // 保留展示但当前不可用的选项（按 option 值匹配），如宿主尚未支持的大端。
    QStringList disabledOptions;
    // 仅供既有测试/内部流程点击的隐藏选项；页面不显示，但控件仍可编程触发。
    QStringList hiddenOptions;
    QString disabledOptionReason;
    int columns = 0;
    QJsonObject when;
    bool primary = false;
    // 后端接线；action 为空表示当前构建无对应能力，按原型呈现为只读/禁用。
    QString bindAction;
    QString bindPath;
    QString bindKind;
    QJsonValue bindConstant;
    // 文本控件显示中文状态、但协议仍需固定哨兵值时使用（如零件目标 selected）。
    QString protocolValue;
    bool applyOnChange = false;
    bool disabled = false;
    // 内部状态字段（任务/编辑目标/元信息）不参与页面排版，只保留控件与提交链。
    bool hidden = false;
    // Stage-15.3：迁入弹窗的规范控件保持隐藏，但仍必须参与 Collect 提交。
    bool alwaysSubmit = false;
    QString disabledReason;
    QString placeholder;
    QString kinds;
    QString bindingKind;
    // range 类型的滑杆范围与步长；text 仍保存当前数值。
    double minimum = 0;
    double maximum = 1;
    double step = 0.001;
    // matrix 字段的真实元素个数（3×3=9、4×4=16），由字段声明给出，不从默认文本推断。
    int matrixCount = 0;
    // 可取消的互斥勾选：同组最多一个；再次点击已选项取消，取消值取 emptyValue。
    bool cancellable = false;
    QString emptyValue;
    // 勾选框外观：modes 字段用 QCheckBox 呈现，仍复用同一互斥/可取消/提交逻辑。
    bool checkStyle = false;
    // 二级子操作按钮（并集/膨胀/…）使用更紧凑的 sub-button 外观。
    bool subMode = false;
    // 对象引用只读：只显示名称/状态，不提供手输，也不弹“从场景选取”。
    bool readOnly = false;
    // 图册结构：同一非空 row 的字段横向并排；axisLabels 覆盖 vector 的 X/Y/Z 标签。
    QString row;
    QStringList axisLabels;
    // 标签前的标记符号（原型用红色菱形标出会联动直方图的关键字段）。
    QString leadingMark;
    // 控件右侧的紧凑按钮；action 复用 openFile/localIdentity/dataRangeCenter/report/pickReference。
    QString trailingButton;
    QString trailingAction;
    QString trailingConstant;
    // 组合字段内的辅助输入（层号）与前后缀；只显示，不参与动作参数。
    QString auxLabel;
    QString auxText;
    QString auxSuffix;
    bool auxReadOnly = false;
    // 切片位置行对应的数据轴（0..2）：层数、间距、原点、方向余弦取自当前输入数据。
    int axisIndex = -1;
    // range：输入在上、滑杆在下（切片灰度）；行内按钮左对齐（适配三维视图）。
    bool sliderBelow = false;
    // 滑杆取值域随输入数据的灰度范围变化：value=完整灰度范围，width=窗宽，center=窗位。
    // 为空时使用 minimum/maximum 固定取值域。
    QString rangeMode;
    // 滑杆右侧/下方的补充说明（ISO 的“范围外”）。
    QString sliderCaption;
    bool alignLeft = false;
    // 从属于上一项的子字段（如切片子项、参与测厚的标签）整体缩进显示。
    bool indent = false;
    // 分组内的整行主按钮（报告页“导出报告”），紧随上一字段并铺满可用宽度。
    bool block = false;
    // 控件最大宽度（像素），0 表示铺满。
    int widthHint = 0;
    // 统一联动：字段已应用值来源。为空表示不参与 Host 回填。
    // 支持 view:<viewId|current>:<path>、input:<dims|spacing|origin|scalarRange>.<n>、observed:<dot.path>。
    QString syncSource;
    // 整数类数值框保留整数显示；其余数值统一固定 5 位小数。
    bool isIntegerValue = false;
    // 矩阵折叠：摘要 + 可展开的逐格编辑面板；隐藏的 QPlainTextEdit 仍保存完整文本。
    bool matrixFold = false;
    // 4×4 仿射校验：有限值、末行 0 0 0 1、按列归一化后的行列式非奇异。
    bool matrixAffine = false;
    // 只读引用字段：标签与值同排显示（原型 .field 行）。
    bool inlineLabel = false;
    // 投影控件编辑的规范字段 id（crop-grid 的 位置/尺寸/角度 三列）。
    QStringList linkedFields;
    // seedrows 的单点形态：X/Y/Z 一行，隐藏 QLineEdit 仍保存 "x,y,z" 规范文本。
    bool singleRow = false;
    // modes 使用固定列网格（原型 3 列模式表、ROI 运算 5 项同一行），而不是流式换行。
    bool fixedColumns = false;
};
struct ProtoGroup {
    QString title;
    bool collapsed = false;
    // 整组不占版面：控件仍按真实构建路径存在并可编程写入（如表面结果状态标签）。
    bool hidden = false;
    QJsonObject when;
    QVector<ProtoField> fields;
    // 图册中从属于上一项的子块（切片子项、标签参与、检测阈值…）整体缩进，且不画分组分隔线。
    bool indent = false;
    // 组标题右侧的紧凑按钮（ROI 中心“使用数据范围”）。
    QString trailingButton;
    QString trailingAction;
    QString trailingConstant;
};
struct ProtoFooter {
    QString id;
    QString label;
    QString type;
    bool primary = false;
    QString action;
    bool business = true;
    QJsonObject extra;
    QString disabledReason;
    // 同一组的按钮横向并排；为空时纵向堆叠。
    QString row;
    // 原型中只在编辑态出现的按钮，初始不占位。
    bool hidden = false;
    // 空态提示（type=label）：requires 中任一字段为空时显示 errorText。
    QStringList requires;
    QString errorText;
    // 悬停说明：不常驻显示，替代页脚上方的前置条件小字。
    QString tooltip;
    // 条件：模式/选项不匹配时隐藏提示，且 requires 不参与按钮可用性。
    QJsonObject when;
};
struct ProtoPageSpec {
    QString id;
    QString title;
    QVector<ProtoGroup> groups;
    QVector<ProtoFooter> footer;
    bool hasFooter = true;
    // 需要先进入编辑态才能改参数的页（姿态）初始禁用参数区，footer 仍可点“编辑”。
    bool bodyEnabled = true;
};

class PrototypePage final : public QWidget {
public:
    PrototypePage(ModulePanel* panel, ProtoPageSpec spec, QWidget* parent = nullptr);
    ModulePanel* GetPanel() const { return m_panel; }
    QString GetPageId() const { return m_spec.id; }
    QString GetTitle() const { return m_spec.title; }
    void Refresh();
    // 统一映射表：本页参与 Host 回填的字段（fieldId, source）。
    QVector<QPair<QString, QString>> GetHostBindings() const;
    // 有 Host 映射的页面登记表；QPointer 自动淘汰已销毁页面，刷新口不再遍历全部子控件。
    static const QVector<QPointer<PrototypePage>>& GetSyncPages();
    // 清理登记表中已销毁的页面，避免静态表只增不减。
    static void PruneSyncPages();
    // 刷新前同步本页几何/量程等 UI 配置（不写 Host 值）；页面尚未构建完成时返回 false。
    // session 由统一刷新口传入，避免跨页刷新时经由页面旧面板指针取会话。
    bool PrepareHostSync(const std::shared_ptr<VtkAppHostSession>& session = {});
    // 已应用显示值（iso / window.0 / window.1）：刷新口与 3eda83fb 的默认值共用此唯一读取。
    // 带视图实参的重载供一次刷新内复用同一视图快照，避免重复查询。
    std::optional<double> GetAppliedDisplayValue(const QString& key) const;
    std::optional<double> GetAppliedDisplayValue(const QString& key,
        const std::optional<HostRenderViewState>& isoView,
        const std::optional<HostRenderViewState>& windowView) const;
    // 把 Host 原始值写入一个字段：控件只做显示投影，m_values 保存原始值。
    void ApplyHostModelValue(const QString& fieldId, const QJsonValue& value);
    // I-16 阶段 A：历史表面参数只读投影；不标记 userEdited/dirty、不写面板动作。
    bool ApplyReadOnlyModelValue(const QString& fieldId, const QJsonValue& value);
    // 场景树或外部步骤写入草稿后，把草稿值带回可见控件。
    void ReloadFromPanel(bool preserveDraft = false);
    void RestoreImportParameters(const QJsonObject& params);
    void ApplyRoiPickedSeed(const QJsonObject& state);
    void ApplyRoiDraftGeometry(const QJsonObject& geometry, const QString& correctedField = QString());
    void ApplyRoiBrushRadius(const QJsonValue& radius);
    void LeaveRoiSession();
    // 场景树选中投影：顶部“当前选中”与编辑目标行只读显示，不写对象身份。
    void SetRoiSelection(const QString& name, const QString& ref, int count);
    void OpenRoiTargetForEdit(QString ref);
    // 裁切页同源投影入口：72 从统一 SelectionContext/树胶水调用，参数栏不内嵌场景树。
    void SetCropSelection(const QString& name, const QString& ref, int count);
    // 零件分割页：优先用 HostRenderViewState.autoIsoThreshold 填 part-threshold；
    // 只填空字段或上次自动文本，且用户未编辑/未 dirty；78 从 QueueObserve 周期触发。
    void ApplyPartAutoIsoThreshold();
    // 壁厚页默认材料阈值：优先当前同源正式测量表面阈值，否则当前输入灰度中值；
    // 只填空字段或上次自动文本，且用户未编辑/未 dirty、控件无焦点。
    void ApplyWallDefaultThreshold();
    // 树端原子选择上下文：refs 为展开后的实际 ROI，primaryRef 为显式主 ROI（差集 base）。
    // 旧两参调用按“无 primary”处理，不默认取 refs.first。
    void SetRoiInputs(const QStringList& names, const QStringList& refs,
        const QString& primaryRef = QString());
    QStringList GetRoiInputRefs() const { return m_roiInputRefs; }
    // 树端“生成 ROI…”预填表面入口：只写页面引用/内部 family，不切档位、不读取网格内容。
    bool SetRoiSurfaceMesh(const QString& meshRef);
    bool SetRoiSurfaceEntry(const QString& family);
    // 测试专用：从正式表面直接启动 Layer ROI 运算（surface 入口，不读网格内容）。
    bool StartSurfaceRoiLayer(const QString& meshRef, QString* error);
    // 有草稿/运算/编辑在途时拒绝树端预填，避免静默提交或丢弃。
    bool CanSetRoiSurfaceEntry(QString* reason) const;
    // ROI 草稿由场景树“草稿”节点保存/丢弃；页面不再保留页脚按钮。
    bool HasRoiDraft() const;
    void SaveRoiDraft();
    // 仅当后端 Cancel 成功后才清页面草稿状态；失败保留编辑以便重试。
    void DiscardRoiDraft(bool showFeedback = false);
    // 取消/清草稿后收口页面草稿状态：页面不能继续用 m_userEdited 冒充草稿。
    void ClearRoiPageDraftState();
    // ④ ROI 自动命名：取创建模式按钮的实际文案（如 Box/球/矩形），
    // 进程内按 source+模式单调分配序号；草稿/取消不占号，编辑不重命名。
    QString CurrentRoiCreationModeLabel() const;
    QString RoiCreationModeLabel(const QString& encoded) const;
    // 预览包围盒等外部入口在创建时固定源键，成功结算按该键入账，跨源不串号。
    QString RoiAutoNameSourceKey() const;
    QString PeekRoiCreationName(const QString& sourceKey, const QString& modeLabel, int& ordinal) const;
    void CommitRoiCreationName(const QString& sourceKey, const QString& modeLabel, int ordinal);
    // 成功结算前核对实际保存的 ROI 名称/源与创建上下文；描述符不可读时返回 true 并记录未核。
    bool RoiSavedMatchesCreation(const QString& roiRef, const QString& sourceKey,
        const QString& expectedName) const;
    // 外部预览等入口在 Begin 前登记草稿意图；后续 SetDraft/Commit 前核验仍持有该意图。
    quint64 BeginRoiDraftIntent();
    bool IsRoiDraftIntentCurrent(quint64 serial) const;
    // 测试与树端共用页面动作入口：页脚按钮已移除，动作仍走原提交链。
    bool InvokePageAction(const QString& id);
    bool IsPageActionEnabled(const QString& id) const;
    // Stage-15.3 冻结扩展点：Lane B/C/D 只通过这些入口接线，不再修改本类。
    using PageBuiltHook = std::function<void(PrototypePage&)>;
    using CustomFieldFactory = std::function<QWidget*(const ProtoField& field, QWidget* parent)>;
    static void RegisterCustomFieldFactory(const QString& type, CustomFieldFactory factory);
    static void RegisterPageBuiltHook(const QString& pageId, PageBuiltHook hook);
    // 外部动作：InvokePageAction 先询问；返回 true 表示已处理。
    std::function<bool(const QString& actionId)> onExternalAction;
    // 隐藏规范控件揭示：Lane D 打开工具弹窗/切到对应页签并注册可见镜像。
    std::function<QWidget*(const QString& fieldId, const QString& value)> onRevealField;
    bool RevealField(const QString& fieldId, const QString& value = {});
    void RegisterVisibleMirror(const QString& fieldId, QWidget* mirror,
        const QString& value = {});
    QWidget* FindVisibleMirror(const QString& fieldId, const QString& value = {}) const;
    // 由控件反查规范字段 id 与选项值（供点击兼容垫片使用）。
    QString ResolveFieldIdForWidget(const QWidget* widget, QString* value = nullptr) const;
    // 受控测试：整行向量写入（逐轴 text + editingFinished），返回是否命中字段。
    bool SetFieldVectorForTest(const QString& fieldId, const QJsonArray& values);
    // 受控测试/弹窗初值：读取当前模型值（不触发提交）。
    QJsonValue GetFieldValueForTest(const QString& fieldId) const;
    bool HasLiveCropRetryCallbacksForTest() const;
    // 姿态页：仅编辑态允许改参数，确认/取消后回到禁用态。
    void SetBodyEnabled(bool enabled);
    void SetGroupVisible(const QString& title, bool visible);
    // 选中的引用可能已被后续编辑推进；按实体解析目录里的当前修订。
    QString CatalogRefFor(const QString& ref) const;
    // 报告页摘要等只读文本由宿主更新。
    void SetLabelText(const QString& fieldId, const QString& text);
    // 模块完成/失败回执同步到页脚状态行（调用方负责已做中文摘要）。
    void SetPanelFeedback(const QString& text, bool error);
    // 截图钩子：把参数区滚动到指定字段，或展开折叠分组。
    void ScrollToField(const QString& fieldId);
    // 受控测试：按当前控件状态收集参数，并回报本地校验是否拦截。
    // visibleOnly=false 供隐藏表单模型（导入弹窗）读取全部规范字段。
    QJsonObject CollectForTest(const QString& action, bool* isValid = nullptr) const;
    QJsonObject CollectForTest(const QString& action, bool* isValid, bool visibleOnly) const;
    // 受控测试：读取参考字段声明（kinds/trailingButton/trailingAction/trailingConstant），
    // 用于断言 DEF-3H-01 的 ROI 拾取配置，不改变页面状态。
    QJsonObject GetFieldConfigForTest(const QString& fieldId) const;
    // 受控测试：替换孔隙峰估工作，确定性验证异步状态机；空函数恢复真实估算。
    void SetGapPeakWorkForTest(std::function<QJsonObject(const ReadTaskContext&)> work);
    // 受控测试：最近一次 ScrollToField 的字段序列与当前峰估状态。
    QStringList GetScrollHistoryForTest() const { return m_scrollHistory; }
    QJsonObject GetGapPeakStateForTest() const;
    void SetGroupExpanded(const QString& title, bool expanded);
    // 截图钩子：按用户输入路径写入字段并走同一提交/分派逻辑。
    bool SetFieldText(const QString& fieldId, const QString& text);
    void SyncCropPreviewState(const QJsonObject& state);
    void RefreshCropProjection();
    bool SetFieldChecked(const QString& fieldId, bool checked);
    // 宿主恢复视图/图层显隐后只回显对应复选框，阻断信号避免再次下发。
    bool SetCheckSilently(const QString& fieldId, bool checked);
    bool SetViewVisibleCheckSilently(const QString& viewId, bool checked);
    // I-16 历史/当前切换：保存/恢复 modes 当前选中值（不写 Host）。
    QString GetModesCheckedValue(const QString& fieldId) const;
    bool SetSliceIndexValue(int axis, int index);
    // 中央视图显隐只改界面，不影响工作输入、选择或业务状态。
    std::function<void(const QString&, bool)> onViewVisible;
    std::function<void(bool)> onSliceViewsVisible;
    // 2D 灰度 / 3D 体与等值面 / 表面网格 / 表面切片截线的独立显隐。
    std::function<void(bool)> onGrayImageVisible;
    std::function<void(bool)> onContentVisible;
    std::function<void(bool)> onSurface3DVisible;
    std::function<void(bool)> onSurfaceSliceVisible;
    std::function<void()> onOpenReport;
    std::function<void(const QJsonObject&, ModulePanel::Completion)> onImport;
    // 偏差报告导出由宿主 TestWindow 复用报告记录导出；页面只判断可导出性并发出意图。
    std::function<void()> onExportDeviationReport;
    // 单一真值：导入阻断原因（忙/会话状态与宿主数据集上限），不含“尚未选择文件”的页脚必填判断。
    // 顶栏“打开”不得消费本方法；只有页脚 import-action 与 import-limit-hint 使用。
    QString GetImportBlockedReason() const;
    // 宿主（TestWindow）补充的数据集上限/占用原因；面板原因为空时才采用。
    std::function<QString()> getImportHostBlockedReason;
    void UpdateFooterState();
    // 宿主控制页脚按钮可见性；UpdateFooterState 不得覆盖。
    void SetFooterButtonVisible(const QString& id, bool visible);
    void InsertHeaderWidget(QWidget* widget);
    // 测试钩子：走与真实报错相同的页脚状态布局，供 --background 探针实拍“无上下切字”。
    void ShowStatusForProbe(const QString& text, bool error) const { SetStatus(text, error); }
protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    // 面板宽度变化后按新的可用宽度重排 ROI 的流式按钮行。
    void resizeEvent(QResizeEvent* event) override;

private:
    QPointer<ModulePanel> m_panel = nullptr;
    ProtoPageSpec m_spec;
    QVBoxLayout* m_outer = nullptr;
    QScrollArea* m_scroll = nullptr;
    QWidget* m_body = nullptr;
    QVBoxLayout* m_bodyLayout = nullptr;
    QWidget* m_footer = nullptr;
    QVBoxLayout* m_footerLayout = nullptr;
    QLabel* m_status = nullptr;
    // 错误行只在用户触发校验/后端失败时短暂显示；成功与进度不写页脚。
    int m_statusGeneration = 0;
    QVBoxLayout* m_headerSlot = nullptr;
    // 折叠矩阵的共享状态：控件与编辑值需要在 BuildField 返回后继续同步，
    // 用共享对象而不是引用捕获局部 FieldWidgets，避免悬空。
    struct MatrixState {
        QVector<double> values;
        QVector<QLineEdit*> cells;
        QPlainTextEdit* text = nullptr;
        QLabel* summary = nullptr;
        QLabel* error = nullptr;
        QToolButton* toggle = nullptr;
        QWidget* panel = nullptr;
        // 最近一次逐格校验的结果；提交时据此拦截空白/非有限格，避免静默使用上一有效值。
        bool lastValid = true;
        QString lastMessage;
    };
    struct FieldWidgets {
        QWidget* row = nullptr;
        QWidget* control = nullptr;
        QList<QWidget*> inputs;
        QComboBox* combo = nullptr;
        QButtonGroup* modes = nullptr;
        QCheckBox* check = nullptr;
        QLineEdit* text = nullptr;
        QLineEdit* aux = nullptr;
        QLabel* suffix = nullptr;
        QLabel* partChoiceHint = nullptr;
        QPlainTextEdit* matrix = nullptr;
        // 折叠矩阵的可见控件与共享编辑值；非折叠矩阵保持 matrix 的原行为。
        std::shared_ptr<MatrixState> matrixState;
        QVector<QLineEdit*> vector;
        QLabel* label = nullptr;
        // 只读引用字段右侧的状态文字（可选/已选/当前选中）。
        QLabel* referenceState = nullptr;
        QPushButton* button = nullptr;
        // 多选零件列表与可增删种子行的容器（multiparts / seedrows）。
        QWidget* listBody = nullptr;
        QWidget* seedBody = nullptr;
        QWidget* groupBody = nullptr;
        QToolButton* groupToggle = nullptr;
        QJsonObject when;
        QString fieldId;
        QString bindKind;
        bool hidden = false;
    };
    QVector<FieldWidgets> m_fields;
    QVector<FieldWidgets> m_groups;
    struct VisibleMirror {
        QString fieldId;
        QString value;
        QPointer<QWidget> widget;
    };
    QVector<VisibleMirror> m_visibleMirrors;
    QHash<QString, QWidget*> m_groupByTitle;
    QHash<QString, QJsonValue> m_values;
    // ROI 页只读投影：场景树选中、输入源列表与编辑目标行。
    QLabel* m_selectionSummary = nullptr;
    // ROI 运算组内的只读状态：当前运算输入与显式主 ROI（树端绑定）。
    QLabel* m_roiOpInputSummary = nullptr;
    QWidget* m_roiInputSection = nullptr;
    QLabel* m_roiInputBadge = nullptr;
    QWidget* m_roiChipsHost = nullptr;
    QHBoxLayout* m_roiChipsLayout = nullptr;
    QLabel* m_roiTargetBadge = nullptr;
    QPushButton* m_roiTargetEdit = nullptr;
    QPushButton* m_roiTargetDerive = nullptr;
    QLineEdit* m_roiTargetEditField = nullptr;
    QStringList m_roiInputNames;
    QStringList m_roiInputRefs;
    // 显式主 ROI（差集 base）；空表示未指定，旧两参 SetRoiInputs 不会自动填首项。
    QString m_roiInputPrimaryRef;
    QString m_selectedRoiName;
    QString m_selectedRoiRef;
    int m_selectedRoiCount = 0;
    // 裁切页当前选中来自唯一场景树上下文；未提供时页面才退回 observed 节点。
    QString m_selectedCropName;
    QString m_selectedCropRef;
    int m_selectedCropCount = 0;
    bool m_cropSelectionFromContext = false;
    void RefreshRoiChips();
    void RefreshRoiOpInputSummary();
    void SyncRoiTargetRow();
    // batch-11 创建模式表：一张流式按钮表映射到 shape/tool/grow-mode/family 四个内部字段。
    QHash<QString, QAbstractButton*> m_roiModeButtons;
    QStringList m_roiModeOrder;
    // 原型模式表固定 3 列；隐藏项不能留空网格，档位切换时按可见项重排。
    QGridLayout* m_roiModeGrid = nullptr;
    QWidget* m_roiModeGridHolder = nullptr;
    int m_roiModeGridColumns = 3;
    bool m_roiGridTierSyncing = false;
    // 自动归一化选中（档位过滤）不是用户选择：不启动新草稿，但仍允许安全取消旧草稿。
    bool m_roiModeAutoSelecting = false;
    bool m_roiTierSwitchPending = false;
    QString m_pendingRoiTier;
    bool NeedsRoiDraftCancel() const;
    void RequestRoiTierSwitch(const QString& targetTier);
    void ApplyRoiTierSelection(const QString& targetTier);
    void RelayoutRoiModeGrid();
    void SelectRoiModeGrid(const QString& encoded);
    void RefreshRoiModeGrid();
    void SyncRoiModeFieldButton(const QString& fieldId, const QString& value);
    bool RoiGridOptionActive(const QString& encoded) const;
    bool RoiGridOptionVisible(const QString& encoded, int rank) const;
    // 当前可见运算族；旧 roi-family 测试入口仍按运算值兼容。
    QString OperationFamily() const;
    QHash<QString, QPushButton*> m_footerButtons;
    QSet<QString> m_footerHostHidden;
    QHash<QString, QLabel*> m_footerLabels;
    QHash<QString, QVector<QPair<QString, QString>>> m_referenceChoices;
    bool m_building = false;
    // 姿态预览：确认时把位移/旋转合成的 4×4 目标姿态经 SetMatrix 提交，撤销沿同一历史回退。
    std::array<double, 16> m_poseCommitted{};
    std::array<double, 16> m_poseUndoBefore{};
    bool m_poseHasUndo = false;
    bool m_poseEditing = false;
    bool m_poseSubmitting = false;
    std::array<double, 16> m_poseTarget{};
    void SyncPoseCommitted();
    // 切片位置行的几何来源：当前已发布数据的维度/间距/原点/方向余弦。
    struct SliceAxisState {
        int count = 0;
        double spacing = 0.0;
        double origin = 0.0;
        double cosine = 0.0;
        bool valid = false;
        // 初值用哨兵，确保首次刷新（含无数据态）也会执行一次清空/禁用。
        QString signature = QStringLiteral("<uninitialized>");
    };
    std::array<SliceAxisState, 3> m_sliceAxes{};
    std::array<bool, 3> m_sliceIndexEdited{};
    QString m_sliceFieldIds[3];
    // 导入页几何与显示页灰度默认值只在数据变化时重写，避免覆盖用户的本次编辑。
    QString m_importSignature;
    // TIFF 序列扫描摘要；只写可见文本，不参与业务结果判定。
    QString m_importTiffSummary;
    QString m_scalarSignature;
    // 显示页 ISO/窗宽窗位与后端已应用值同步；后端默认值晚到时也要刷新字段。
    QString m_appliedDisplaySignature;
    // 数据派生初值随几何更新；用户编辑的字段保留其值。
    QString m_dataDefaultsSignature;
    // 上一次非空输入的数据修订：区分真实换源与 artifact-axis 等同源签名变化，
    // 只有换源才清除旧源残留的错误横幅。
    QString m_dataDefaultsRevision;
    // part-threshold 上次自动 ISO 写入的显示文本；数据签名变化时重置，用户编辑后不再写。
    QString m_partAutoIsoText;
    // wall-threshold 上次自动默认值（同源测量表面阈值/灰度中值）的显示文本。
    QString m_wallAutoThresholdText;
    // gap 峰估/范围回退写入的 6 位显示文本；仅当控件文本仍等于它时采信 fullNumericValue。
    QString m_gapAutoBackgroundText;
    QString m_gapAutoMaterialText;
    // 双峰中点默认阈值/范围回退写入的比例与绝对值显示文本；同样只为保留完整 double。
    QString m_gapAutoRatioText;
    QString m_gapAutoAbsoluteText;
    QSet<QString> m_userEdited;
    // 本轮编辑（自上次提交以来）的字段：只有用户真正改过才回发，失焦/回车/联动刷新不重发。
    QSet<QString> m_dirtyFields;
    // 统一写路径：用户改动 → 模型值（原始 double）→ Host；exact 为空时从控件解析。
    void CommitField(const ProtoField& field, const FieldWidgets& widgets, std::optional<double> exact);
    // 导入页主按钮：本地先判可读与几何参数，再按四类文案弹窗；行内状态仍保留。
    void SendImportAction();
    void ShowImportFailure(const QString& category, const QString& detail = {});
    // 切换 ROI 形状/工具前结束当前工具并发 Cancel，避免旧草稿留到新选择。
    void CancelRoiDraftForModeSwitch();
    bool LeaveRoiEditForModeSwitch();
    void ClearRoiOperationSelection();
    void ResetImplicitRoiOutputMode();
    // 统一联动：Host 修订签名与回填防回环标记。
    bool m_syncingHost = false;
    void RefreshDataDefaults();
    // 把 ROI 创建几何/朝向字段写回当前数据源的洁净默认值（不标记用户编辑）。
    void ResetRoiCreationDefaults();
    void RefreshCropRegion();
    // ROI 编辑/运算：目标选择、后端编辑会话与新建结果的业务顺序编号。
    QString m_roiEditTarget;
    QString m_roiEditPanelSeen;
    std::optional<quint64> m_roiEditCommitSerial;
    bool m_roiEditActive = false;
    bool m_roiEditRequested = false;
    bool m_roiEditSettled = false;
    bool m_roiEditFailed = false;
    bool m_roiSyncQueued = false;
    bool m_roiOperationPending = false;
    // 当前选中的视图编辑工具（模块动作名）；空表示未进入绘制/控制点编辑。
    QString m_roiTool;
    std::optional<double> m_roiObservedBrushRadius;
    bool m_roiSessionDeparted = false;
    // 工具在新建页签建立、尚未提交的草稿；保存时直接 Commit，不再重复 Begin。
    bool m_roiToolDraft = false;
    bool m_roiToolPending = false;
    bool m_roiShapePending = false;
    QString m_roiPickedSeedRevision;
    QJsonObject m_roiDraftGeometry;
    QSet<QString> m_roiRejectedFields;
    // 页面自己维护草稿是否打开：观察状态可能滞后，工具入口不能依赖它。
    bool m_roiDraftOpen = false;
    // 用户主动取消勾选的形状/工具：归一化不得把它自动勾回。
    QSet<QString> m_roiModeCleared;
    // 运算页输出方式：只有用户显式选过才沿用；否则运算默认新建，避免把输入对象当更新目标。
    bool m_roiOutputExplicit = false;
    void SetRoiTool(const QString& tool);
    void StartRoiShapeDraft();
    void ApplyRoiDraftField(const ProtoField& field);
    bool FlushRoiDraftFields();
    void EndRoiTool();
    void SyncRoiToolField();
    void ApplyRoiBrushParameters();
    QString m_roiExpressionAuto;
    QString RoiFieldRef(const QString& id) const;
    QString ReferenceDisplayName(const QString& fieldId, const QString& ref) const;
    // 差集 primary 必须是显式传入的实际 ROI、在 refs 中且与所有输入同源。
    bool RoiInputPrimaryValid(QString* reason = nullptr) const;
    void RefreshSetOperationAvailability();
    void ResetRoiSession();
    void QueueRoiSync();
    void SyncRoiEditTarget();
    void SendRoiEdit(const QString& ref);
    void SaveRoiEdit();
    // startDraft 为 false 时直接发送运算动作，由适配层按源域隐式建立草稿。
    void StartRoiOperation(const QString& action, const QJsonObject& params,
        const QString& nameBase, const QString& editRef, bool startDraft = true);
    // outputMode/editRef 取运算启动时固定值：异步执行期间 UI 切换不得改变提交语义。
    void CommitRoiOperation(const QString& nameBase, quint64 operationSerial, quint64 formSerial,
        const QString& outputMode, const QString& editRef);
    // 仅当 operationSerial 仍是当前运算代际时清 pending；返回 false 表示已有新运算接管。
    bool EndRoiOperation(quint64 operationSerial);
    bool RunRoiOperation(bool previewOnly = false);
    // 区域显示：把“显示”页签的体渲染/边界设置下发到 SetPresentation。
    void SendRoiPresentation();
    void SyncRoiExpression();
    QString NextRoiResultName(const QString& base);
    QHash<QString,int> m_roiResultOrdinals;
    // 自动命名的页面侧状态：候选只在创建成功后计入序号；失败/取消保留原默认名。
    QString RoiDraftNameText() const;
    void SetRoiDraftNameText(const QString& name);
    void ClearInheritedRoiEditName();
    QString RoiSourceDatasetId() const;
    // 本次创建上下文：source 键/表单代际在分配候选时固定，异步成功结算按该上下文入账。
    struct RoiCreationAttempt final {
        QString sourceKey;
        QString modeLabel;
        int ordinal = 0;
        QString name;
    };
    bool IsAutoRoiName(const QString& name) const;
    // 把任意源修订解析为与 RoiSourceDatasetId 同口径的源键（datasetId 优先、否则修订文本）。
    // resolvedDatasetId 用于区分“已核 datasetId”与“仅按修订文本回退”。
    QString RoiSourceKeyForRevision(const DataRevisionRef& revision,
        bool* resolvedDatasetId = nullptr) const;
    void AssignRoiCreationName(const QString& modeLabel);
    // 按请求上下文结算；返回 false 表示本次提交已被新表单代际取代，不再改页面状态。
    bool SettleRoiCreationName(const std::shared_ptr<RoiCreationAttempt>& attempt, quint64 formSerial,
        bool succeeded, const QString& savedRoi = QString());
    // 只复位表单候选/代际，不撤销已提交请求稍后的成功结算（请求回调持有自己的 attempt）。
    // 仅当确有草稿/会话被结束（resetCreationGeometry=true）时才把创建几何恢复默认值；
    // 没有草稿时表单值属于用户为下一次创建预填的输入，不得清掉。
    void ResetRoiCreationForm(bool resetCreationGeometry = true);
    std::shared_ptr<RoiCreationAttempt> m_roiCreationAttempt; // 表单候选（尚未提交）
    QString m_roiInheritedEditName;
    QString m_roiAutoNameText;                                 // 最近一次自动候选名
    quint64 m_roiFormSerial = 0;                               // 表单/请求代际
    quint64 m_roiOperationSerial = 0;                          // 运算代际
    // 对齐页“打开参考文件…”选中的参考文档路径；开始对齐时先导入该文档。
    QString m_referenceDocumentPath;
    // 孔隙检测阈值的三种表示（比例/绝对值/滑杆）共享同一取值；记录最后编辑源。
    QString m_gapThresholdMode = "DataRangeRatio";
    void SyncGapThreshold(const QString& sourceField, bool readback = false);
    void SyncGapThresholdFromSlider(int position);
    // 孔隙默认阈值：后台双峰估算；手改保护、在途开始等待与切源取消。
    void RequestGapPeakEstimate();
    void FinishGapPeakEstimate(quint64 serial, bool succeeded, const QJsonObject& result);
    void ApplyGapPeakDefaults(const QJsonObject& result);
    // 双峰中点或范围中点作为默认检出阈值：仅在用户未改过比例/绝对值时联动，
    // 同步比例/绝对值/滑杆/Start 草稿与直方图标记，并保留完整 double。
    void ApplyGapThresholdDefault(double peakIso, double backgroundMean, double materialMean);
    void ApplyGapFallbackThresholdDefault();
    // 默认均值的完整值读取：手改/聚焦/脏字段优先当前文本，其次 m_values，最后回退。
    double ReadGapMeanValue(const QString& fieldId, double fallback) const;
    // 直方图拖动回调：标记对应字段手改并回填完整值，阻止迟到的后台峰估覆盖。
    void ApplyGapHistogramMarkerEdit(const QString& key, double value);
    // 默认阈值的完整值读取（自动文本未被用户修改时优先 fullNumericValue）。
    std::optional<double> ReadGapThresholdValue(const QString& fieldId) const;
    // 清理指定 gap 均值字段的自动完整值属性与自动文本（用户/宿主写入时）。
    void ClearGapAutoMeanTracking(const QString& fieldId);
    // 换源/无输入：清掉仍为自动值的显示与全部自动记录，等待新源重新估算。
    void ResetGapAutoMeanTracking();
    void ResetGapAutoThresholdTracking();
    void ResetGapPeakEstimate(bool cancelPendingStart);
    bool GapThresholdUserEdited() const;
    bool DeferGapStartUntilPeakEstimate();
    void ResumeGapStartAfterPeakEstimate();
    void SetGapEstimateFeedback(const QString& text);
    DataRevisionRef m_gapPeakSource;
    quint64 m_gapPeakSerial = 0;
    bool m_gapPeakRunning = false;
    bool m_gapPeakCompleted = false;
    bool m_gapPeakAvailable = false;
    QString m_gapPeakMessage;
    bool m_gapStartPendingEstimate = false;
    std::function<QJsonObject(const ReadTaskContext&)> m_gapPeakWorkOverride;
    QStringList m_scrollHistory;
    // 孔隙结果目录：正式结果集引用、当前分页偏移与目录总对象数。
    QString m_gapResultRef;
    int m_gapPageOffset = 0;
    qulonglong m_gapPageTotal = 0;
    QString m_gapPageSignature;
    QString m_gapCatalogSignature;
    void RefreshGapCatalog();
    void RefreshGapDefects(int offset);
    void UpdateGapPager();
    // 零件目录派生控件：目标零件选择器、多选零件列表。
    std::array<QString, 6> m_partCatalogSignature;
    bool m_partCatalogDirty = true;
    void RefreshPartCatalog();
    void SyncPartListValues();
    // 种子行序列化/反序列化（seedrows）。
    void AddSeedRow(const QString& fieldId, QWidget* body, QLineEdit* hidden, bool split,
        const QStringList& values = {});
    void SyncSeedRows(const QString& fieldId);
    // seedrows 的单点投影：把规范文本同步到 X/Y/Z 三个可见输入。
    void SyncSingleSeedRow(const QString& fieldId);
    bool SetSeedRows(const QString& fieldId, const QString& text);
    // 裁切页的精确几何阶段：预览节点确认后才能发布，发布后才能保存 ROI。
    bool m_cropPreviewReady = false;
    bool m_cropConfirmed = false;
    // 预览的 Start/AppendExact 在视图收口期间同样会被拒绝；自动重试并阻止重复点击。
    bool m_cropPreviewing = false;
    bool m_cropWarmed = false;
    bool m_cropResumeOnShow = false;
    // 勾选即进入：用户勾选形状/保留方式后自动预览；取消勾选退出并清理本次未确认预览。
    bool m_cropEntered = false;
    struct CropDraft {
        QString document;
        QString node;
        int generation = 0;
    };
    std::optional<CropDraft> m_cropDraft;
    bool m_cropAppendPending = false;
    bool m_cropDiscarding = false;
    QString m_cropInputSourceOutput;
    // 对象树/选择器显式选中的裁切基底节点；变化时结束页内草稿跟踪，
    // 让下一次几何追加以该节点为父形成干净分支。
    QString m_cropBaseSeen;
    // 后端 DetachPageDraft 计数回读；变化时才结束页内草稿跟踪（输入源切换不变化）。
    QString m_cropDetachedDraftSeen;
    QJsonObject m_cropGeometryReadback;
    // 取消发生在追加请求在途时：回调即使因代次失效也必须清理刚生成的预览节点。
    // batch-09 73：输入体数据 chip、预览/结果批次卡与属性区只读投影。
    // 裁切输入源升级为可交互选择器：只读 chip 保留给既有探针/样式，
    // 下拉在原始体数据、各预览节点与各已裁切结果之间切换节点基准。
    QLabel* m_cropInputChip = nullptr;
    QComboBox* m_cropInputSelector = nullptr;
    QStringList m_cropInputValues;
    bool m_cropInputSyncing = false;
    void OnCropInputSourceActivated(int index);
    QLabel* m_cropPreviewCount = nullptr;
    QVBoxLayout* m_cropPreviewRows = nullptr;
    QLabel* m_cropResultCount = nullptr;
    QVBoxLayout* m_cropResultRows = nullptr;
    QLabel* m_cropOutputValue = nullptr;
    QLabel* m_cropResultSizeValue = nullptr;
    QLabel* m_cropVoxelCountValue = nullptr;
    std::vector<QString> m_cropProjectionSignature;
    QTimer* m_cropAutoTimer = nullptr;
    void ScheduleCropPreview();
    void WarmCropPreview(int attempt);
    void FinishCropWarmup();
    void OnCropAutoPreview();
    void CancelCropPreview();
    bool DiscardCropPreview(bool rebuild);
    void OnCropToolsExited();
    void InvalidateCropIntent(bool stopWarmup);
    void ResetCropTracking(bool stopWarmup = false);
    bool CropInputsReady() const;
    // 预热完成前到来的预览点击只排队一次，预热成功或放弃后立即放行。
    bool m_cropPreviewWarmPending = false;
    bool m_cropWaitingForDisplay = false;
    // 最近一次由显示条件产生的页脚报错；条件恢复或离开页面时据此精确撤除。
    QString m_cropDisplayProblem;
    // 上次刷新看到的数据版本；换源时清空旧页脚报错。
    QString m_statusInputSource;
    // 预热建立裁切文档前预览按钮保持禁用，避免用户（或基准）在应用尚未就绪时
    // 触发一次必然要等文档创建的预览。预热放弃时置位，退回原有重试路径。
    bool m_cropWarmDone = false;
    int m_cropPreviewGeneration = 0;
    // 确认请求在视图收口期间会被拒绝；保持置灰并在空闲后自动重试，避免重复点击。
    bool m_cropConfirming = false;
    std::array<std::weak_ptr<std::function<void()>>, 4> m_cropRetryCallbacks;
    // 参数收集发现契约不符（如方向矩阵维度或数值非法）时阻止本次提交，不能静默丢弃字段后继续发送。
    mutable bool m_collectInvalid = false;
    // ROI 保存的短时重复触发去重（定位重复 Begin）。
    // 零件编辑：只有候选就绪后才允许应用修改。
    bool m_partPreviewReady = false;
    void InvalidateCropStage();
    void UpdateCropStage();
    bool SendCropPreview();
    void SendCropConfirm();
    void SendCropSaveRoi();
    bool m_grayRowsBound = false;
    void UpdateSliceGeometry(const std::shared_ptr<VtkAppHostSession>& sessionOverride = {});
    void UpdateImportGeometry(const std::shared_ptr<VtkAppHostSession>& sessionOverride = {});
    // TIFF 序列模式：切换占位/摘要并按 DataManager 同源自然排序扫描文件夹。
    void UpdateImportModeUi();
    void ApplyTiffSeriesSelection(const QString& folder);
    bool HasExportableDeviation() const;
    void SetSliceIndex(int axis, int index);
    void SetSliceWorld(int axis, const QString& text);
    void DispatchSlice(int axis);
    void BuildField(QVBoxLayout* layout, const ProtoField& field, const QJsonObject& groupWhen, FieldWidgets& out);
    void BuildFieldRow(QVBoxLayout* layout, const QVector<const ProtoField*>& fields, const QJsonObject& groupWhen);
    void BuildTrailingButton(QWidget* parent, QHBoxLayout* layout, const QString& label, const QString& action,
        const QString& constant);
    void SetVectorValue(const QString& fieldId, const QJsonArray& values);
    bool FieldEmpty(const QString& fieldId) const;
    QWidget* BuildGroup(QVBoxLayout* layout, const ProtoGroup& group);
    void ConnectField(const ProtoField& field, FieldWidgets& widgets);
    QJsonValue FieldValue(const ProtoField& field, const FieldWidgets& widgets) const;
    void SetFieldValue(const ProtoField& field, FieldWidgets& widgets, const QJsonValue& value);
    // I-16 只读投影/Reload：历史参数组已禁用时，仍按 dataRevision 显示 modes 选中项。
    void SetModesValueIgnoringEnabled(const ProtoField& field, FieldWidgets& widgets, const QJsonValue& value);
    void UpdateConditions();
    // ROI 创建模式分档：档位只过滤创建模式；编辑工具与通用操作按当前对象适用性显示。
    void ApplyRoiTier();
    // 显式切换其它任务/模式时退出树端 surface 入口；保留已填 mesh/厚度/hint。
    void ClearRoiSurfaceEntry();
    // 当前模式在新档位/新对象下不可见时，切到第一个可用模式，避免隐藏值继续驱动参数栏。
    bool NormalizeRoiModeSelections();
    bool RoiModeVisible(const QString& fieldId, const QString& value,
        const QString& objectShape, int rank, bool hasObject) const;
    // 当前任务/运算类型下实际对象的形状（新建取表单，编辑取目标，运算取当前输入）。
    QString CurrentRoiObjectShape() const;
    QString ResolveRoiRefShape(const QString& text) const;
    bool MatchesWhen(const QJsonObject& when) const;
    void UpdateDynamicRanges();
    void RefreshReferences();
    struct MatrixValidation {
        bool valid = true;
        QSet<int> badCells;
        QString message;
    };
    // 与 Support/JsonInput.cpp:101-115 的 4×4 仿射合同一致：末行精确 0,0,0,1；
    // 列长度归一化后 |det| > 1e-12，避免把合法的小尺度矩阵误判为奇异。
    MatrixValidation CheckAffineMatrix(const QVector<double>& values) const;
    void ApplyMatrixValidation(const ProtoField& field, const std::shared_ptr<MatrixState>& state,
        bool focusFirstInvalid) const;
    void UpdateMatrixSummary(const std::shared_ptr<MatrixState>& state) const;
    void SyncMatrixFromValues(const ProtoField& field, FieldWidgets& widgets);
    void SetReferenceState(const QString& fieldId, const QString& text) const;
    FieldWidgets* FindFieldWidgets(const QString& fieldId);
    // 裁切 3×3 输入表与预览/结果批次、属性投影都只读现有 observed/catalog 数据。
    void RefreshCropGrid();
    void RefreshRoundedGrid();
    // 合法输入后只清除对应字段的 guard 错误文案，不吞并其它错误状态。
    void ClearGuardStatus(const QString& guardText);
    // ROI 半径：Sphere/Cylinder/Cone/Brush 的 radius 必须为空以外的有限正数；
    // 空值不得回退到面板 SetDraft 里残留的旧半径。
    bool ValidateRoiRadius() const;
    void ClearRoiRadiusStatus();
    void ApplyField(const ProtoField& field, bool dispatch);
    // 单个显示字段直接下发目标视图，避免把互斥的 Set 字段一起提交。
    void SendViewSet(const QJsonObject& params);
    void SendSliceAxes(bool visible);
    void UpdatePoseScalarRange();
    bool UpdatePosePreview();
    void ResetPoseDraft();
    void FillPoseCenter();
    void SendFooter(const ProtoFooter& button);
    void SendAction(const QString& action, bool business, const QJsonObject& extra = {});
    QJsonObject Collect(const QString& action, bool visibleOnly, const QString& onlyField = {}) const;
    // 把手动灰度/阈值同步到面板草稿；预览等旁路请求从面板取参，不能只留在页内。
    void SyncSurfaceParametersToPanel();
    bool IsFieldActive(const ProtoField& field) const;
    void SetStatus(const QString& text, bool error = false) const;
    // 原型确认/取消后的短时反馈（“已生成 ROIxx / 已取消”），与错误行复用同一状态位。
    void ShowFeedback(const QString& text) const;
    QString ResolveReferenceOptions(const ProtoField& field, QList<QPair<QString, QString>>& options);
};
}
