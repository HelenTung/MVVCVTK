#include <iostream>
#include <cstdio>
#include <string>
#include <array>
#include <utility>
#include "PrototypePage.h"
#include "AlignedMenuStyle.h"
#include "PrototypeLayout.h"
#include "BusinessStatistics.h"
#include "Modules/ModulePanel.h"
#include "JsonInput.h"
#include "ActionPolicy.h"
#include "CropFailureText.h"
#include "RoiSelection.h"
#include "ReferenceDataSource.h"
#include "Host/VtkAppHostSession.h"
#include "Data/DataGraphTypes.h"
#include "Data/RoiTypes.h"
#include <QButtonGroup>
#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QSlider>
#include <QLabel>
#include <QCursor>
#include <QDateTime>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QSettings>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QSet>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QStyle>
#include <QTimer>
#include <QHideEvent>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <functional>
#include <map>
#include <memory>
#include <vector>
namespace Manual {
namespace {
// Qt5 的非独占 QButtonGroup::checkedButton() 不保证返回已勾选项；统一按按钮状态扫描。
QAbstractButton* GetCheckedModeButton(const QButtonGroup* group)
{
    if (!group) return nullptr;
    for (auto* button : group->buttons()) if (button->isChecked()) return button;
    return nullptr;
}
const QStringList& RoiTiers()
{
    static const QStringList tiers{"basic", "intermediate", "expert"};
    return tiers;
}
// 峰估等待中的统一提示；只清理由本页写入的同一条文案。
QString GapEstimateFeedbackText()
{
    return QStringLiteral("正在估算背景/材料灰度峰值，完成后自动开始检测…");
}

QSettings& RoiTierSettings()
{
    // Each layout owns its ROI tier. Keep the settings object alive so UI
    // clicks can use Qt's deferred INI writes.
    static std::map<QString, std::unique_ptr<QSettings>> profiles;
    const auto path = GetWorkbenchLayoutPath();
    auto& settings = profiles[path];
    if (!settings) settings = std::make_unique<QSettings>(path, QSettings::IniFormat);
    return *settings;
}
QString DisabledText(const ProtoField& field)
{
    return field.disabledReason.isEmpty() ? QString("此字段暂不可用。") : field.disabledReason;
}
bool ToNumber(const QString& raw, double& value)
{
    bool ok = false;
    value = QLocale::c().toDouble(raw.trimmed(), &ok);
    return ok && std::isfinite(value);
}
// 供给真实动作分派用的完整 schema 继承：Gap.Evaluate 的阈值键在 Evaluate 表单里
// 被判为不适用，SetParameters/GetValue 会洗回默认值。分派前用 Start 当前生效值覆盖，
// 但两个阈值表示都保留（动作处理器对 dataRangeRatio 使用严格 GetNumber）。
void InheritGapEvaluateThresholds(ModulePanel* panel, const QString& pageId, const QString& action,
    QJsonObject& params)
{
    if (!panel || pageId != QLatin1String("gap") || action != QLatin1String("Evaluate")) return;
    QJsonObject start;
    try { start = panel->GetActionParameters("Start"); }
    catch (const std::exception&) { return; }
    if (start.isEmpty()) return;
    const auto mode = start.value("isoMode").toString();
    if (!mode.isEmpty()) params["isoMode"] = mode;
    const auto copyNumber = [&](const char* key) {
        const auto value = start.value(key);
        if (value.isDouble() || value.isString()) params[key] = value;
    };
    copyNumber("backgroundMean");
    copyNumber("materialMean");
    copyNumber("dataRangeRatio");
    copyNumber("absoluteIsoValue");
}
// 表面测定 ROI 的跨轨提交字段（Track 3 锁定的 method/roiUsage/backgroundSampleRoi/
// materialSampleRoi/searchDistanceMM）：样本阈值与手动/自动来源互斥，切换来源时必须
// 显式清掉另一侧残留，不能让面板旧草稿随 Collect 继续下发。
QJsonObject SurfaceRoiSubmission(const QString& source, const QString& roiUsage,
    const QString& backgroundSampleRoi, const QString& materialSampleRoi,
    const QJsonValue& searchDistance)
{
    QJsonObject patch;
    const QJsonValue nullValue{QJsonValue::Null};
    const bool bySamples = source == QLatin1String("roiSamples");
    patch.insert(QStringLiteral("method"),
        bySamples ? QStringLiteral("RoiMeanIso50") : QStringLiteral("GlobalAutomatic"));
    patch.insert(QStringLiteral("backgroundSampleRoi"), bySamples ? backgroundSampleRoi : QString());
    patch.insert(QStringLiteral("materialSampleRoi"), bySamples ? materialSampleRoi : QString());
    // 样本阈值不使用手动 ISO/灰度；自动估计也不能沿用隐藏控件里的旧手动值。
    if (bySamples || source != QLatin1String("manual")) {
        patch.insert(QStringLiteral("initialIsoValue"), nullValue);
        patch.insert(QStringLiteral("materialRange"), nullValue);
    }
    const bool localSurface = roiUsage == QLatin1String("LocalSurface");
    patch.insert(QStringLiteral("roiUsage"),
        localSurface ? QStringLiteral("LocalSurface") : QStringLiteral("SelectionOnly"));
    if (localSurface) {
        double distance = 0.0;
        bool valid = false;
        if (searchDistance.isDouble()) {
            distance = searchDistance.toDouble();
            valid = std::isfinite(distance) && distance >= 0.0;
        } else {
            valid = ToNumber(searchDistance.toString(), distance) && distance >= 0.0;
        }
        // 0 合法（紧贴 ROI 边界）且必须保留为 0；未填或非法时显式 null，后端按默认 4 体素处理。
        patch.insert(QStringLiteral("searchDistanceMM"), valid ? QJsonValue(distance) : nullValue);
    } else {
        patch.insert(QStringLiteral("searchDistanceMM"), nullValue);
    }
    return patch;
}
// 跨轨五键在 Track 3 合入前不在 Host 参数表。SetParameters 对未知键整条拒绝，
// 因此只为 Host 已声明支持的键下发；Track 3 合入后五键全部存在，行为与锁死契约一致。
void KeepSupportedSurfaceRoiKeys(QJsonObject& params, const QJsonObject& supported)
{
    for (const auto* key : {"method", "roiUsage", "backgroundSampleRoi",
             "materialSampleRoi", "searchDistanceMM"}) {
        const auto name = QString::fromLatin1(key);
        if (supported.contains(name)) continue;
        if (params.contains(name)) {
            std::cout<<"SURFACE_ROI_KEY_SKIPPED key="<<key<<'\n';
            params.remove(name);
        }
    }
}
// 导入失败按用户可处理的四类归并；后端原文只作第二行补充，不作为唯一提示。
QString ImportFailureCategory(const QString& message)
{
    // 尺寸类原文会附带“RAW 数据类型”提示，必须先判尺寸，否则被数据类型分支抢走。
    if (message.contains("尺寸") || message.contains("间距") || message.contains("立方体")
        || message.contains("体素数量"))
        return QStringLiteral("size");
    if (message.contains("数据类型") || message.contains("字节序") || message.contains("RAW 数据类型")
        || message.contains("文件长度不符合") || message.contains("valueType", Qt::CaseInsensitive))
        return QStringLiteral("datatype");
    if (message.contains("参数") || message.contains("原点") || message.contains("方向")
        || message.contains("矩阵") || message.contains("有限") || message.contains("正数")
        || message.contains("溢出"))
        return QStringLiteral("params");
    return QStringLiteral("read");
}
QString ImportFailureText(const QString& category)
{
    if (category == "datatype")
        return QStringLiteral("数据类型不匹配：所选数据类型或字节序与文件内容不符，请核对后重试。");
    if (category == "size")
        return QStringLiteral("尺寸/间距无效：X、Y、Z 尺寸或体素间距与文件长度不一致，请核对后重试。");
    if (category == "params")
        return QStringLiteral("参数无效：原点、方向矩阵或数值参数无效，请修正后重试。");
    return QStringLiteral("读取失败：无法读取所选文件，请检查路径、权限与文件完整性。");
}
// 页面数值框统一格式：普通数值固定 5 位小数；整数类控件保留整数。
QString FormatFieldNumber(double value, bool integer)
{
    if (integer) return QString::number(qRound64(value));
    if (!std::isfinite(value)) return QString();
    const double rounded = std::round(value * 100000.0) / 100000.0;
    return QString::number(qFuzzyIsNull(rounded) ? 0.0 : rounded, 'f', 5);
}
// 矩阵规范文本保存 17 位有效数字：编辑格只替换被改的那一项，未改项不因 5 位显示而截断。
QString FormatExactNumber(double value)
{
    return std::isfinite(value) ? QString::number(value, 'g', 17) : QString();
}
QString MatrixTextFromValues(const QVector<double>& values, int perRow)
{
    if (values.isEmpty() || perRow <= 0) return {};
    QStringList rows;
    QStringList current;
    for (int index = 0; index < values.size(); ++index) {
        current.append(FormatExactNumber(values.at(index)));
        if ((index + 1) % perRow == 0 || index + 1 == values.size()) {
            rows.append(current.join(' '));
            current.clear();
        }
    }
    return rows.join('\n');
}
// 自动换行的流式布局：窄面板下按钮组按可用宽度换行，不再被水平截断。
class FlowLayout final : public QLayout {
public:
    explicit FlowLayout(QWidget* parent = nullptr, int margin = 0, int hSpacing = 4, int vSpacing = 4)
        : QLayout(parent), m_hSpace(hSpacing), m_vSpace(vSpacing)
    {
        setContentsMargins(margin, margin, margin, margin);
    }
    ~FlowLayout() override
    {
        while (QLayoutItem* item = takeAt(0)) delete item;
    }
    void addItem(QLayoutItem* item) override { m_items.append(item); }
    int count() const override { return m_items.size(); }
    QLayoutItem* itemAt(int index) const override { return m_items.value(index); }
    QLayoutItem* takeAt(int index) override
    {
        return index >= 0 && index < m_items.size() ? m_items.takeAt(index) : nullptr;
    }
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    QSize minimumSize() const override
    {
        QSize size;
        for (const auto* item : m_items) {
            if (item->isEmpty()) continue;
            size = size.expandedTo(item->minimumSize());
        }
        return size;
    }
    QSize sizeHint() const override { return minimumSize(); }
    int heightForWidth(int width) const override
    {
        return doLayout(QRect(0, 0, width, 0), true);
    }
    void setGeometry(const QRect& rect) override
    {
        QLayout::setGeometry(rect);
        doLayout(rect, false);
    }
private:
    int doLayout(const QRect& rect, bool testOnly) const
    {
        int left = 0, top = 0, right = 0, bottom = 0;
        getContentsMargins(&left, &top, &right, &bottom);
        const QRect effective = rect.adjusted(left, top, -right, -bottom);
        int x = effective.x(), y = effective.y(), lineHeight = 0;
        for (auto* item : m_items) {
            // 隐藏的按钮不占位：档位过滤后必须重排，否则行高与换行位置仍是旧档位的。
            if (item->isEmpty()) continue;
            const QSize hint = item->sizeHint();
            const int nextX = x + hint.width() + m_hSpace;
            if (nextX - m_hSpace > effective.right() + 1 && lineHeight > 0) {
                x = effective.x();
                y += lineHeight + m_vSpace;
                lineHeight = 0;
            }
            if (!testOnly) item->setGeometry(QRect(QPoint(x, y), hint));
            x += hint.width() + m_hSpace;
            lineHeight = std::max(lineHeight, hint.height());
        }
        return y + lineHeight - rect.y() + bottom;
    }
    QList<QLayoutItem*> m_items;
    int m_hSpace = 4;
    int m_vSpace = 4;
};

// 裁切段重试：只做指数退避（100 ms→2 s），不判失败、不中止；
// 长时间等待只在状态栏提示已等待时长。
struct CropRetryGate final {
    explicit CropRetryGate(std::function<bool()> current) : isCurrent(std::move(current)) {}
    const std::function<bool()> isCurrent;
    int tries = 0;
    qint64 startedMs = QDateTime::currentMSecsSinceEpoch();
};
void ScheduleCropRetry(QObject* owner, ModulePanel* panel, const std::shared_ptr<CropRetryGate>& gate,
    const std::shared_ptr<std::function<void()>>& retry, const std::function<void(qint64)>& notifyWaiting)
{
    if (!owner || !gate || !retry || !gate->isCurrent()) return;
    const int delay = std::min(2000, 100 << std::min(gate->tries, 4));
    ++gate->tries;
    QTimer::singleShot(delay, owner, [panel=QPointer<ModulePanel>(panel), gate, retry, notifyWaiting] {
        if (!panel || !gate->isCurrent()) return;
        panel->Observe();
        if (!gate->isCurrent()) return;
        if (notifyWaiting) notifyWaiting(QDateTime::currentMSecsSinceEpoch() - gate->startedMs);
        (*retry)();
    });
}
// ROI 全数据盒：中心 = origin + direction × (spacing × (dims-1)/2)，全尺寸 = dims × spacing。
QJsonArray RoiDataCenter(const ImageDescriptor& input)
{
    QJsonArray center;
    for (int row = 0; row < 3; ++row) {
        double value = input.origin[row];
        for (int axis = 0; axis < 3; ++axis)
            value += input.direction[row * 3 + axis] * input.spacing[axis]
                * (static_cast<double>(input.dims[axis]) - 1.0) * 0.5;
        center.append(value);
    }
    return center;
}
QJsonArray RoiDataSize(const ImageDescriptor& input)
{
    QJsonArray size;
    for (int axis = 0; axis < 3; ++axis)
        size.append(static_cast<double>(input.dims[axis]) * input.spacing[axis]);
    return size;
}
// ROI 表达式只用 A、B 两个操作数与并/交/差符号；复杂运算块不在本页建模。
bool ParseRoiExpression(const QString& text, QString& operation, bool& firstIsA)
{
    static const QRegularExpression pattern(
        QStringLiteral("^\\s*([ABab])\\s*(∪|∩|−|–|—|-|并|交|差)\\s*([ABab])\\s*$"));
    const auto match = pattern.match(text.trimmed());
    if (!match.hasMatch()) return false;
    const auto sign = match.captured(2);
    operation = sign == QStringLiteral("∪") || sign == QStringLiteral("并") ? QStringLiteral("union")
        : sign == QStringLiteral("∩") || sign == QStringLiteral("交") ? QStringLiteral("intersection")
        : QStringLiteral("difference");
    firstIsA = match.captured(1).compare(QStringLiteral("A"), Qt::CaseInsensitive) == 0;
    return true;
}
QString RoiErrorText(int code)
{
    switch (static_cast<RoiError>(code)) {
    case RoiError::Unavailable: return QStringLiteral("区域编辑会话不可用");
    case RoiError::WrongThread: return QStringLiteral("区域操作未能在当前窗口执行，请重试。");
    case RoiError::InvalidRequest: return QStringLiteral("运算参数不被接受");
    case RoiError::InvalidGeometry: return QStringLiteral("运算结果几何无效");
    case RoiError::UnsupportedRoi: return QStringLiteral("当前运算不支持该 ROI");
    case RoiError::MissingInput: return QStringLiteral("缺少运算输入");
    case RoiError::SourceMismatch: return QStringLiteral("操作数与当前数据源不一致");
    case RoiError::SourceUnresolved: return QStringLiteral("数据源无法解析");
    case RoiError::RevisionConflict: return QStringLiteral("区域已被修改，请刷新后重试");
    case RoiError::TooLarge: return QStringLiteral("区域超出表示范围");
    case RoiError::Cancelled: return QStringLiteral("运算已取消");
    case RoiError::CommitFailed: return QStringLiteral("运算结果提交失败");
    case RoiError::DeadlineExceeded: return QStringLiteral("运算超时");
    default: return QStringLiteral("ROI 运算失败");
    }
}
// 零件目录的统一显示名：有名称用名称，无名称显示“零件 N”；标签编号只作内部绑定。
QString PartDisplayName(const QJsonObject& part)
{
    const auto labelId = part["labelId"].toString();
    const auto name = part["name"].toString();
    return name.isEmpty() ? QString("零件 %1").arg(labelId) : name;
}
// 种子行序列化：每行 x,y,z（拆分再加子对象序号），行间用分号，供既有 seedList/splitSeeds 解析。
QString SeedRowValue(const QWidget* row, bool split)
{
    QStringList values;
    for (const auto* name : {"x", "y", "z"}) {
        const auto* edit = row->findChild<QLineEdit*>(name);
        values << (edit ? edit->text().trimmed() : QString());
    }
    if (split) {
        const auto* target = row->findChild<QLineEdit*>("target");
        values << (target ? target->text().trimmed() : QString());
    }
    return values.join(',');
}
QJsonValue PutValue(const QJsonValue& current, const QStringList& parts, const QJsonValue& value)
{
    if (parts.isEmpty()) return value;
    const auto head = parts.front();
    bool indexOk = false;
    const int index = head.toInt(&indexOk);
    if (indexOk) {
        QJsonArray array = current.toArray();
        while (array.size() <= index) array.append(QJsonValue());
        array.replace(index, PutValue(array.at(index), parts.mid(1), value));
        return array;
    }
    QJsonObject object = current.toObject();
    object[head] = PutValue(object.value(head), parts.mid(1), value);
    return object;
}
void PutPath(QJsonObject& object, const QString& path, const QJsonValue& value)
{
    const auto parts = path.split('.', Qt::SkipEmptyParts);
    if (parts.isEmpty()) return;
    const auto updated = PutValue(QJsonValue(object), parts, value);
    object = updated.toObject();
}
QJsonValue GetPath(const QJsonObject& object, const QString& path)
{
    QJsonValue current(object);
    for (const auto& part : path.split('.', Qt::SkipEmptyParts)) {
        bool indexOk = false;
        const int index = part.toInt(&indexOk);
        if (indexOk) {
            const auto array = current.toArray();
            if (index < 0 || index >= array.size()) return {};
            current = array.at(index);
        } else {
            if (!current.isObject()) return {};
            const auto fields = current.toObject();
            if (!fields.contains(part)) return {};
            current = fields.value(part);
        }
    }
    return current;
}
QStringList SplitNumbers(const QString& raw)
{
    return raw.split(QRegularExpression("[\\s,;]+"), Qt::SkipEmptyParts);
}
QVector<double> ParseMatrixValues(const QString& text)
{
    QVector<double> values;
    for (const auto& line : text.split('\n', Qt::SkipEmptyParts))
        for (const auto& token : SplitNumbers(line)) {
            double value = 0.0;
            if (!ToNumber(token, value)) return {};
            values.append(value);
        }
    return values;
}
QString ValueText(const QJsonValue& value)
{
    if (value.isArray()) return QString();
    return value.toVariant().toString();
}
// 姿态预览矩阵：与参考实现一致，Mnext = Δ × Mstart，行主序 4×4。
using Matrix4 = std::array<double, 16>;
Matrix4 Identity4()
{
    return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}
Matrix4 Multiply4(const Matrix4& a, const Matrix4& b)
{
    Matrix4 out{};
    for (int row = 0; row < 4; ++row)
        for (int column = 0; column < 4; ++column)
            for (int k = 0; k < 4; ++k) out[row * 4 + column] += a[row * 4 + k] * b[k * 4 + column];
    return out;
}
Matrix4 RotationAbout(int axis, double degrees, const std::array<double, 3>& center)
{
    const double angle = std::remainder(degrees, 360.0) * 3.14159265358979323846 / 180.0;
    const double c = std::cos(angle), s = std::sin(angle);
    Matrix4 rotation = Identity4();
    const int a = (axis + 1) % 3, b = (axis + 2) % 3;
    rotation[a * 4 + a] = c;
    rotation[a * 4 + b] = -s;
    rotation[b * 4 + a] = s;
    rotation[b * 4 + b] = c;
    Matrix4 toCenter = Identity4(), back = Identity4();
    for (int i = 0; i < 3; ++i) {
        toCenter[i * 4 + 3] = center[i];
        back[i * 4 + 3] = -center[i];
    }
    return Multiply4(Multiply4(toCenter, rotation), back);
}
}
namespace {
QVector<QPointer<PrototypePage>>& SyncPageRegistry()
{
    static QVector<QPointer<PrototypePage>> registry;
    return registry;
}
QHash<QString, PrototypePage::CustomFieldFactory>& CustomFieldFactories()
{
    static QHash<QString, PrototypePage::CustomFieldFactory> factories;
    return factories;
}
QHash<QString, QVector<PrototypePage::PageBuiltHook>>& PageBuiltHooks()
{
    static QHash<QString, QVector<PrototypePage::PageBuiltHook>> hooks;
    return hooks;
}
}
PrototypePage::PrototypePage(ModulePanel* panel, ProtoPageSpec spec, QWidget* parent)
    : QWidget(parent), m_panel(panel), m_spec(std::move(spec))
{
    m_poseCommitted = Identity4();
    m_poseTarget = Identity4();
    setObjectName("prototypePage_" + m_spec.id);
    if (m_spec.id == "crop" && m_panel) {
        m_panel->onCropDocumentStopping = [page=QPointer<PrototypePage>(this)] {
            if (page) page->InvalidateCropIntent(true);
        };
        m_panel->onCropDocumentStopped = [page=QPointer<PrototypePage>(this)](const QString& document) {
            if (page && page->m_cropDraft && page->m_cropDraft->document == document)
                page->m_cropDraft.reset();
        };
        m_panel->onCropToolsExited = [page=QPointer<PrototypePage>(this)] {
            if (page) page->OnCropToolsExited();
        };
    }
    if (m_spec.id == "gap" && m_panel) {
        // 直方图拖动回调：仅 onMarker 交互走这里，把拖动结果落成页面对应用户手改。
        m_panel->onGapHistogramMarkerEdit = [page=QPointer<PrototypePage>(this)](const QString& key, double value) {
            if (page) page->ApplyGapHistogramMarkerEdit(key, value);
        };
    }
    m_outer = new QVBoxLayout(this);
    // 原型 .page padding: 8px 10px；右参数栏逻辑宽 384。
    m_outer->setContentsMargins(10, 8, 10, 8);
    m_outer->setSpacing(8);
    m_headerSlot = new QVBoxLayout;
    m_headerSlot->setContentsMargins(0, 0, 0, 0);
    m_headerSlot->setSpacing(4);
    m_outer->addLayout(m_headerSlot);
    m_scroll = new QScrollArea(this);
    m_scroll->setObjectName("prototypeScroll_" + m_spec.id);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // 固定保留竖向滚动条占位，切换页面/内容多少时参数区右边界不跳变。
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    m_body = new QWidget;
    m_body->setObjectName("prototypePageBody");
    m_bodyLayout = new QVBoxLayout(m_body);
    m_bodyLayout->setContentsMargins(0, 0, 4, 0);
    m_bodyLayout->setSpacing(8);
    m_scroll->setWidget(m_body);
    m_outer->addWidget(m_scroll, 1);
    // 与执行者72约定：右参数栏最小逻辑宽 384（原型 property-dock 宽 384）。
    setMinimumWidth(384);
    m_body->setMinimumWidth(0);
    m_footer = new QWidget;
    m_footer->setObjectName("prototypePageFooter");
    m_footer->setAttribute(Qt::WA_StyledBackground, true);
    m_footerLayout = new QVBoxLayout(m_footer);
    // 原型 draft-bar：高 38、按钮高 30、上下 padding 4。
    m_footerLayout->setContentsMargins(0, 4, 0, 4);
    m_footerLayout->setSpacing(6);
    // 页脚只保留主按钮；错误/校验提示作为临时错误行短暂出现，成功/进度不再常驻显示。
    m_status = new QLabel(m_footer);
    m_status->setObjectName("prototypeStatus");
    m_status->setWordWrap(true);
    m_status->hide();
    m_footerLayout->addWidget(m_status);
    m_outer->addWidget(m_footer, 0);
    m_building = true;
    for (const auto& group : m_spec.groups) BuildGroup(m_bodyLayout, group);
    QHash<QString, QHBoxLayout*> footerRows;
    for (const auto& button : m_spec.footer) {
        // 页脚 label 是常驻提示（当前唯一用途为导入限流原因）；按钮仍走原提交链。
        // 其余 label 继续按 requires 空态提示，由 UpdateFooterState 统一显隐。
        if (button.type == "label") {
            auto* label = new QLabel(button.label.isEmpty() ? button.errorText : button.label, m_footer);
            label->setObjectName(button.id);
            label->setWordWrap(true);
            label->hide();
            m_footerLabels.insert(button.id, label);
            if (button.row.isEmpty()) {
                m_footerLayout->addWidget(label);
            } else {
                auto* row = footerRows.value(button.row);
                if (!row) {
                    row = new QHBoxLayout;
                    row->setContentsMargins(0, 0, 0, 0);
                    row->setSpacing(6);
                    row->addStretch(1);
                    footerRows.insert(button.row, row);
                    m_footerLayout->addLayout(row);
                }
                row->addWidget(label, 0);
            }
            continue;
        }
        auto* push = new QPushButton(button.label, m_footer);
        push->setObjectName(button.id);
        push->setProperty("uiPrimary", button.primary);
        // 原型 draft-button：高 30、padding 2px 14px，紧凑宽度不随行拉满。
        push->setFixedHeight(30);
        push->setMinimumWidth(54);
        push->setEnabled(button.disabledReason.isEmpty());
        if (!button.disabledReason.isEmpty()) push->setToolTip(button.disabledReason);
        else if (!button.tooltip.isEmpty()) push->setToolTip(button.tooltip);
        connect(push, &QPushButton::clicked, this, [this, button] { SendFooter(button); });
        if (button.hidden) push->hide();
        m_footerButtons.insert(button.id, push);
        if (button.row.isEmpty()) {
            m_footerLayout->addWidget(push);
        } else {
            auto* row = footerRows.value(button.row);
            if (!row) {
                row = new QHBoxLayout;
                row->setContentsMargins(0, 0, 0, 0);
                row->setSpacing(6);
                // 原型：左侧由状态文案占满，确认/取消紧凑右对齐。
                row->addStretch(1);
                footerRows.insert(button.row, row);
                m_footerLayout->addLayout(row);
            }
            row->addWidget(push, 0);
        }
    }
    m_bodyLayout->addStretch(1);
    m_building = false;
    // 图册中显示页没有 footer；仅在需要反馈时临时显示状态行。
    if (m_spec.footer.isEmpty()) m_footer->hide();
    if (m_spec.id == "import") UpdateImportModeUi();
    if (m_spec.id == "crop") {
        RefreshCropGrid();
        RefreshCropProjection();
    }
    if (m_spec.id == "roi") {
        // 初始没有树选中/输入源：编辑目标按钮隐藏，输入列表显示“—”。
        SyncRoiTargetRow();
        RefreshRoiChips();
        RefreshRoiModeGrid();
        // 初始无右键绑定的 input primary：差集按钮置灰，并/交仍可用。
        RefreshSetOperationAvailability();
    }
    m_body->setEnabled(m_spec.bodyEnabled);
    // ROI 模式沿用上次选择；必须在首次条件计算前回填，避免先以基础档出现。
    if (m_spec.id == "roi") {
        const auto saved = RoiTierSettings().value("roi/tier", "basic").toString();
        for (auto& widgets : m_fields) {
            if (widgets.fieldId != "roi-tier" || !widgets.modes) continue;
            for (auto* button : widgets.modes->buttons())
                if (button->property("fieldValue").toString() == saved) {
                    const QSignalBlocker blocker(widgets.modes);
                    button->setChecked(true);
                    m_values.insert("roi-tier", saved);
                    break;
                }
            break;
        }
    }
    // 初始条件必须在控件建好后立即算一次：否则带 when 的分组会先以可见态出现。
    UpdateConditions();
    UpdateFooterState();
    // Stage-15.3：页面构建完成钩子供各 Lane 追加独占控件（不修改本类）。
    for (const auto& hook : PageBuiltHooks().value(m_spec.id)) hook(*this);
    // 只有带 Host 映射的页面进入刷新登记表；QPointer 自动淘汰已销毁页面。
    for (const auto& group : m_spec.groups) {
        bool hasBinding = false;
        for (const auto& field : group.fields)
            if (!field.syncSource.isEmpty()) { hasBinding = true; break; }
        if (hasBinding) {
            PruneSyncPages();
            SyncPageRegistry().append(QPointer<PrototypePage>(this));
            break;
        }
    }
    QTimer::singleShot(0, this, [this] { Refresh(); });
}
const QVector<QPointer<PrototypePage>>& PrototypePage::GetSyncPages()
{
    return SyncPageRegistry();
}
void PrototypePage::PruneSyncPages()
{
    auto& registry = SyncPageRegistry();
    for (int index = registry.size() - 1; index >= 0; --index)
        if (registry[index].isNull()) registry.removeAt(index);
}
void PrototypePage::InsertHeaderWidget(QWidget* widget)
{
    if (!widget) return;
    if (widget->parentWidget() != this) widget->setParent(this);
    if (m_headerSlot->indexOf(widget) < 0) m_headerSlot->addWidget(widget);
}
QWidget* PrototypePage::BuildGroup(QVBoxLayout* layout, const ProtoGroup& group)
{
    auto* container = new QWidget(m_body);
    container->setObjectName("prototypeGroup");
    // 图册在分组之间画一条分隔线；无标题的扁平组、缩进子块与首个分组不画。
    if (!group.indent && !group.title.isEmpty() && layout->count() > 0) {
        container->setAttribute(Qt::WA_StyledBackground, true);
        container->setProperty("prototypeGroupDivider", true);
    }
    auto* column = new QVBoxLayout(container);
    column->setContentsMargins(group.indent ? 20 : 0, 0, 0, 0);
    column->setSpacing(6);
    auto* body = new QWidget(container);
    auto* bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(8);
    if (!group.title.isEmpty()) {
        if (group.collapsed) {
            auto* toggle = new QToolButton(container);
            toggle->setObjectName("prototypeGroupToggle");
            toggle->setProperty("prototypeGroupHeader", true);
            toggle->setCheckable(true);
            toggle->setChecked(false);
            toggle->setText("▸ " + group.title);
            toggle->setToolButtonStyle(Qt::ToolButtonTextOnly);
            // 图册的折叠标题靠左；按钮只占文本宽度，右侧留空。
            toggle->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
            column->addWidget(toggle, 0, Qt::AlignLeft);
            body->hide();
            connect(toggle, &QToolButton::toggled, this, [this, toggle, body](bool open) {
                body->setVisible(open);
                const auto title = toggle->text().mid(2);
                toggle->setText((open ? QString("▾ ") : QString("▸ ")) + title);
                // 折叠期间 UpdateConditions 会隐藏组内字段；展开后必须重新求值，
                // 否则字段行仍是 hidden，只有空 body 显示。
                UpdateConditions();
            });
        } else if (group.trailingButton.isEmpty()) {
            auto* title = new QLabel(group.title, container);
            title->setObjectName("prototypeGroupTitle");
            column->addWidget(title);
        } else {
            // 图册里“中心 / mm”“输入”等标题右侧带紧凑按钮，按钮与标题同一行。
            auto* header = new QWidget(container);
            auto* headerLine = new QHBoxLayout(header);
            headerLine->setContentsMargins(0, 0, 0, 0);
            headerLine->setSpacing(6);
            auto* title = new QLabel(group.title, header);
            title->setObjectName("prototypeGroupTitle");
            headerLine->addWidget(title, 1);
            BuildTrailingButton(header, headerLine, group.trailingButton, group.trailingAction,
                group.trailingConstant);
            column->addWidget(header);
        }
    }
    column->addWidget(body);
    FieldWidgets groupWidgets;
    groupWidgets.row = container;
    groupWidgets.groupBody = body;
    groupWidgets.when = group.when;
    groupWidgets.hidden = group.hidden;
    if (!group.title.isEmpty())
        groupWidgets.groupToggle = container->findChild<QToolButton*>("prototypeGroupToggle");
    m_groups.append(groupWidgets);
    if (!group.title.isEmpty()) m_groupByTitle.insert(group.title, container);
    for (int index = 0; index < group.fields.size();) {
        const auto& field = group.fields[index];
        if (!field.row.isEmpty()) {
            QVector<const ProtoField*> rowFields;
            const auto rowKey = field.row;
            while (index < group.fields.size() && group.fields[index].row == rowKey) {
                rowFields.append(&group.fields[index]);
                ++index;
            }
            BuildFieldRow(bodyLayout, rowFields, group.when);
            continue;
        }
        FieldWidgets widgets;
        BuildField(bodyLayout, field, group.when, widgets);
        m_fields.append(widgets);
        ++index;
    }
    layout->addWidget(container);
    // 整组隐藏时容器不占布局；组内控件仍存在，SetLabelText/findChild 契约不变。
    if (group.hidden) container->hide();
    return container;
}
void PrototypePage::BuildFieldRow(QVBoxLayout* layout, const QVector<const ProtoField*>& fields,
    const QJsonObject& groupWhen)
{
    auto* holder = new QWidget(m_body);
    holder->setObjectName("prototypeFieldRow");
    // 原型横排：ROI 编辑目标、裁切圆柱半径/高度/旋转角、裁切双批次卡。
    // 其余同类字段组仍按窄面板纵向堆叠。
    const auto rowKey = fields.isEmpty() ? QString() : fields.first()->row;
    const bool horizontal = rowKey == "roi-target-row" || rowKey == "crop-cylinder-shape-row"
        || rowKey == "crop-batch-row";
    const bool stacked = !horizontal;
    QBoxLayout* line = stacked ? static_cast<QBoxLayout*>(new QVBoxLayout(holder))
        : static_cast<QBoxLayout*>(new QHBoxLayout(holder));
    const bool indented = std::any_of(fields.begin(), fields.end(),
        [](const ProtoField* field) { return field->indent; });
    line->setContentsMargins(indented ? 20 : 0, 0, 0, 0);
    line->setSpacing(stacked ? 4 : 8);
    for (const auto* field : fields) {
        auto* cell = new QWidget(holder);
        auto* cellLayout = new QVBoxLayout(cell);
        cellLayout->setContentsMargins(0, 0, 0, 0);
        cellLayout->setSpacing(3);
        FieldWidgets widgets;
        // 行内字段的缩进由整行统一处理，避免每个单元格重复缩进。
        ProtoField local = *field;
        local.indent = false;
        BuildField(cellLayout, local, groupWhen, widgets);
        m_fields.append(widgets);
        line->addWidget(cell, stacked ? 0 : (field->type == "button" ? 0 : 1));
    }
    layout->addWidget(holder);
}
void PrototypePage::BuildTrailingButton(QWidget* parent, QHBoxLayout* layout, const QString& label,
    const QString& action, const QString& constant)
{
    auto* button = new QPushButton(label, parent);
    button->setObjectName("prototypeTrailingButton");
    button->setProperty("uiCompact", true);
    // 拾取目标常量便于 UI 测试按字段精确定位按钮；运行时行为仍由闭包参数决定。
    button->setProperty("trailingAction", action);
    button->setProperty("trailingConstant", constant);
    // 按钮同时写中心和全尺寸；说明只放 tooltip，不新增界面小字。
    if (action == "dataRangeCenter")
        button->setToolTip("按当前体数据的体素范围和间距设置中心与全尺寸。");
    layout->addWidget(button, 0, Qt::AlignRight | Qt::AlignVCenter);
    connect(button, &QPushButton::clicked, this, [this, action, constant] {
        if (action == "pickReference") {
            // 从场景选取：候选在页面显示时缓存；ROI/表面结果可能在页面停留期间新增，
            // 点击时重新读取，避免弹出基于旧状态的空列表。
            RefreshReferences();
            const auto choices = m_referenceChoices.value(constant);
            if (choices.isEmpty()) { SetStatus("当前会话没有可选对象。", true); return; }
            QMenu menu(this);
            AlignedMenuStyle::ApplyMenuStyle(&menu);
            for (const auto& choice : choices) {
                auto* entry = menu.addAction(choice.second);
                entry->setData(choice.first);
            }
            auto* picked = menu.exec(QCursor::pos());
            if (!picked) return;
            for (auto& widgets : m_fields) {
                if (widgets.fieldId != constant || !widgets.text) continue;
                widgets.text->setText(picked->text());
                widgets.text->setProperty("refId", picked->data().toString());
                SetReferenceState(constant, picked->data().toString().isEmpty()
                    ? QStringLiteral("未选择") : QStringLiteral("已选"));
                m_values.insert(constant, picked->data().toString());
                // 重新选择目标后允许重开编辑会话，并走引用字段既有的提交链。
                if (constant == "roi-edit-target") {
                    // 重选同一目标不重建会话；换目标才清空，失败/保存后仍可重试。
                    if (picked->data().toString() != m_roiEditTarget) m_roiEditTarget.clear();
                    m_roiEditSettled = false;
                    m_roiEditFailed = false;
                }
                // 菜单选择也是用户改动：标记脏字段，让随后的 editingFinished 走统一提交链，
                // 不依赖下一次页面刷新才生效（CommitField 的脏字段判断本身不放宽）。
                m_dirtyFields.insert(constant);
                QMetaObject::invokeMethod(widgets.text, "editingFinished");
                break;
            }
            return;
        }
        if (action == "dataRangeCenter") {
            const auto session = m_panel ? m_panel->GetSession() : decltype(m_panel->GetSession()){};
            if (!session) { SetStatus("当前会话没有可用的数据范围。", true); return; }
            const auto descriptor = session->GetImageDescriptor();
            if (!descriptor) { SetStatus("当前会话没有可用的数据范围。", true); return; }
            // 按钮按当前数据同时设置中心与全尺寸；公式与自动绑定一致。
            SetVectorValue(constant, RoiDataCenter(*descriptor));
            SetVectorValue("roi-size", RoiDataSize(*descriptor));
            m_userEdited.insert(constant);
            m_userEdited.insert("roi-size");
            return;
        }
        if (action == "openFile") {
            // 标题行右侧的“打开参考文件…”：写入对应输入框，不额外新增字段。
            const bool isAlignmentReference = m_spec.id == "alignment" && constant == "align-target";
            const auto path = QFileDialog::getOpenFileName(this, "选择文件", QString(), isAlignmentReference
                ? QStringLiteral("参考文件 (*.stl *.json);;STL 网格 (*.stl);;参考文档 (*.json);;所有文件 (*)")
                : QStringLiteral("数据文件 (*.raw *.bin *.tif *.tiff *.dcm);;所有文件 (*)"));
            if (path.isEmpty()) return;
            if (isAlignmentReference) {
                m_referenceDocumentPath = path;
                for (auto& widgets : m_fields) {
                    if (widgets.fieldId != "align-target" || !widgets.text) continue;
                    const QSignalBlocker blocker(widgets.text);
                    widgets.text->setText(QFileInfo(path).fileName());
                    widgets.text->setProperty("refId", QString());
                    widgets.text->setToolTip(path);
                }
                UpdateFooterState();
                return;
            }
            for (auto& widgets : m_fields) {
                if (widgets.fieldId != constant || !widgets.text) continue;
                widgets.text->setText(path);
                widgets.text->setProperty("refId", QString());
                m_values.insert(constant, path);
            }
            return;
        }
        if (action == "report") { if (onOpenReport) onOpenReport(); return; }
    });
}
PrototypePage::MatrixValidation PrototypePage::CheckAffineMatrix(const QVector<double>& values) const
{
    MatrixValidation result;
    if (values.size() != 16) {
        result.valid = false;
        result.message = QStringLiteral("矩阵需要 16 个有限数值。");
        return result;
    }
    bool allFinite = true;
    for (int index = 0; index < values.size(); ++index)
        if (!std::isfinite(values.at(index))) {
            allFinite = false;
            result.badCells.insert(index);
        }
    if (!allFinite) {
        result.valid = false;
        result.message = QStringLiteral("矩阵包含非有限数值（NaN/Inf）。");
        return result;
    }
    // 合同与 Support/JsonInput.cpp:GetAffineMatrix 一致：末行精确 0,0,0,1。
    if (values[12] != 0.0 || values[13] != 0.0 || values[14] != 0.0 || values[15] != 1.0) {
        result.valid = false;
        for (int index = 12; index < 16; ++index) result.badCells.insert(index);
        result.message = QStringLiteral("矩阵最后一行必须为 0、0、0、1。");
        return result;
    }
    // 列长度归一化后的行列式：与 JsonInput::CheckLinearMatrix 相同，避免误拒绝合法小尺度。
    std::array<double, 3> norms{};
    for (int column = 0; column < 3; ++column) {
        const double norm = std::hypot(values[column], values[4 + column], values[8 + column]);
        if (!std::isfinite(norm) || norm == 0.0) {
            result.valid = false;
            for (int row = 0; row < 3; ++row) result.badCells.insert(row * 4 + column);
            result.message = QStringLiteral("矩阵第 %1 列长度为 0，无法构成可逆变换。").arg(column + 1);
            return result;
        }
        norms[column] = norm;
    }
    std::array<double, 9> linear{};
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 3; ++column)
            linear[row * 3 + column] = values[row * 4 + column] / norms[column];
    const double determinant = linear[0] * (linear[4] * linear[8] - linear[5] * linear[7])
        - linear[1] * (linear[3] * linear[8] - linear[5] * linear[6])
        + linear[2] * (linear[3] * linear[7] - linear[4] * linear[6]);
    if (!std::isfinite(determinant) || std::abs(determinant) <= 1e-12) {
        result.valid = false;
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 3; ++column)
                result.badCells.insert(row * 4 + column);
        result.message = QStringLiteral("矩阵不可逆（三个轴接近共面）；小尺度但可逆的矩阵仍然允许。");
    }
    return result;
}
void PrototypePage::ApplyMatrixValidation(const ProtoField& field, const std::shared_ptr<MatrixState>& state,
    bool focusFirstInvalid) const
{
    Q_UNUSED(field);
    if (!state) return;
    // 空白/非有限格必须逐格标红；它们可能仍保留上一有效值，不能只看 state->values。
    QSet<int> invalidTextCells;
    for (int index = 0; index < state->cells.size(); ++index) {
        double value = 0.0;
        if (!state->cells.at(index) || !ToNumber(state->cells.at(index)->text(), value))
            invalidTextCells.insert(index);
    }
    auto validation = CheckAffineMatrix(state->values);
    if (!invalidTextCells.isEmpty()) {
        validation.valid = false;
        validation.badCells.unite(invalidTextCells);
        int first = -1;
        for (int index : invalidTextCells)
            if (first < 0 || index < first) first = index;
        validation.message = invalidTextCells.size() == 1
            ? QStringLiteral("矩阵第 %1 行第 %2 列不是有限数值。")
                .arg(first / 4 + 1).arg(first % 4 + 1)
            : QStringLiteral("矩阵存在空白或非有限数值格。");
    }
    state->lastValid = validation.valid;
    state->lastMessage = validation.message;
    for (int index = 0; index < state->cells.size(); ++index) {
        auto* cell = state->cells.at(index);
        if (!cell) continue;
        const bool bad = !validation.valid && validation.badCells.contains(index);
        if (cell->property("uiInvalid").toBool() == bad) continue;
        cell->setProperty("uiInvalid", bad);
        cell->style()->unpolish(cell);
        cell->style()->polish(cell);
    }
    if (state->error) {
        state->error->setText(validation.valid ? QString() : validation.message);
        state->error->setVisible(!validation.valid);
    }
    if (!validation.valid && focusFirstInvalid && !validation.badCells.isEmpty()) {
        int first = -1;
        for (int index : validation.badCells)
            if (first < 0 || index < first) first = index;
        if (first >= 0 && first < state->cells.size()) {
            state->cells[first]->setFocus(Qt::OtherFocusReason);
            state->cells[first]->selectAll();
        }
    }
}
void PrototypePage::UpdateMatrixSummary(const std::shared_ptr<MatrixState>& state) const
{
    if (!state || !state->summary) return;
    if (state->values.size() != 16) {
        state->summary->setText(QStringLiteral("—"));
        state->summary->setToolTip(QString());
        return;
    }
    const auto number = [](double value) { return QString::number(value, 'g', 6); };
    const auto& v = state->values;
    const auto text = QStringLiteral("原点 %1 / %2 / %3 · 法向 %4 / %5 / %6")
        .arg(number(v[3]), number(v[7]), number(v[11]),
            number(v[2]), number(v[6]), number(v[10]));
    // 换行/省略后 tooltip 保留完整数值。
    state->summary->setToolTip(text);
    state->summary->setText(text);
}
void PrototypePage::SyncMatrixFromValues(const ProtoField& field, FieldWidgets& widgets)
{
    Q_UNUSED(field);
    auto state = widgets.matrixState;
    if (!state) return;
    for (int index = 0; index < state->cells.size(); ++index) {
        if (!state->cells.at(index)) continue;
        const QSignalBlocker blocker(state->cells.at(index));
        state->cells.at(index)->setText(index < state->values.size()
            ? FormatFieldNumber(state->values.at(index), false) : QString());
    }
    if (state->text) {
        const QSignalBlocker blocker(state->text);
        state->text->setPlainText(MatrixTextFromValues(state->values, 4));
    }
    UpdateMatrixSummary(state);
    ApplyMatrixValidation(ProtoField{}, state, false);
}
void PrototypePage::SetReferenceState(const QString& fieldId, const QString& text) const
{
    for (const auto& widgets : m_fields)
        if (widgets.fieldId == fieldId && widgets.referenceState) {
            widgets.referenceState->setText(text);
            return;
        }
}
PrototypePage::FieldWidgets* PrototypePage::FindFieldWidgets(const QString& fieldId)
{
    for (auto& widgets : m_fields)
        if (widgets.fieldId == fieldId) return &widgets;
    return nullptr;
}
void PrototypePage::SetVectorValue(const QString& fieldId, const QJsonArray& values)
{
    const auto isIntegerField = [this](const QString& id) {
        for (const auto& group : m_spec.groups)
            for (const auto& field : group.fields)
                if (field.id == id) return field.isIntegerValue;
        return false;
    };
    m_building = true;
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != fieldId) continue;
        const bool integer = isIntegerField(fieldId);
        for (int index = 0; index < widgets.vector.size(); ++index)
            widgets.vector[index]->setText(FormatFieldNumber(values.at(index).toDouble(), integer));
        m_values.insert(fieldId, values);
    }
    m_building = false;
    UpdateFooterState();
}
void PrototypePage::BuildField(QVBoxLayout* layout, const ProtoField& field, const QJsonObject& groupWhen, FieldWidgets& out)
{
    out.fieldId = field.id;
    out.bindKind = field.bindKind;
    out.hidden = field.hidden;
    // 字段自身的 when 优先于所在分组；两者都不满足时由 UpdateConditions 隐藏。
    out.when = field.when.isEmpty() ? groupWhen : field.when;
    auto* row = new QWidget(m_body);
    row->setObjectName("prototypeField_" + field.id);
    auto* column = new QVBoxLayout(row);
    column->setContentsMargins(field.indent ? 20 : 0, 0, 0, 0);
    column->setSpacing(3);
    out.row = row;
    // Stage-15.3：自定义字段工厂优先；返回空则继续标准构建。
    if (const auto factory = CustomFieldFactories().value(field.type)) {
        if (auto* widget = factory(field, row)) {
            widget->setObjectName(field.id);
            column->addWidget(widget);
            out.control = widget;
            m_values.insert(field.id, FieldValue(field, out));
            ConnectField(field, out);
            layout->addWidget(row);
            if (field.hidden) row->hide();
            return;
        }
    }
    if (field.type == "heading") {
        // 图册的分节标题：粗体标题行，可带右侧紧凑按钮（如“输入 / 打开参考文件…”）。
        auto* header = new QWidget(row);
        auto* line = new QHBoxLayout(header);
        line->setContentsMargins(0, 0, 0, 0);
        line->setSpacing(6);
        auto* label = new QLabel(field.label, header);
        label->setObjectName(field.id);
        label->setProperty("prototypeGroupTitle", true);
        line->addWidget(label, 1);
        if (!field.trailingButton.isEmpty())
            BuildTrailingButton(header, line, field.trailingButton, field.trailingAction, field.trailingConstant);
        column->addWidget(header);
        out.label = label;
        out.control = header;
    } else if (field.type == "label") {
        auto* label = new QLabel(row);
        label->setObjectName(field.id);
        label->setWordWrap(true);
        if (field.leadingMark.isEmpty()) {
            label->setTextFormat(Qt::PlainText);
            label->setText(field.text.isEmpty() ? field.label : field.text);
        } else {
            // 原型用红色菱形标出会联动直方图的关键字段。
            label->setTextFormat(Qt::RichText);
            label->setText(QString("<span style=\"color:#e06767\">%1</span> %2")
                .arg(field.leadingMark, (field.text.isEmpty() ? field.label : field.text).toHtmlEscaped()));
        }
        column->addWidget(label);
        if (field.id == "roi-target-current") m_roiTargetBadge = label;
        if (field.id == "roi-op-input-summary") m_roiOpInputSummary = label;
        out.label = label;
        out.control = label;
    } else if (field.type == "file") {
        if (!field.label.isEmpty()) {
            auto* label = new QLabel(field.label, row);
            label->setObjectName("prototypeFieldLabel");
            column->addWidget(label);
        }
        // 参考实现把“选择…”放在文件输入下方并铺满宽度，不再与输入框同排。
        auto* edit = new QLineEdit(row);
        edit->setObjectName(field.id);
        edit->setText(field.text);
        edit->setPlaceholderText(field.placeholder);
        column->addWidget(edit);
        auto* button = new QPushButton(field.trailingButton.isEmpty() ? QString("选择…") : field.trailingButton,
            row);
        button->setObjectName(field.id + "-choose");
        button->setProperty("uiCompact", true);
        column->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, edit] {
            // RAW 仍走原单文件对话框；TIFF 模式改为选择序列文件夹，两类选择都保留手工输入入口。
            const bool tiffMode = m_spec.id == "import"
                && m_values.value("import-mode").toString() == "TiffFolder";
            const auto path = tiffMode
                ? QFileDialog::getExistingDirectory(this, "选择 TIFF 序列文件夹", QString())
                : QFileDialog::getOpenFileName(this, "选择数据文件", QString(),
                    "原始数据 (*.raw *.bin *.tif *.tiff);;所有文件 (*)");
            if (path.isEmpty()) return;
            edit->setText(path);
            m_values.insert(edit->objectName(), path);
            if (tiffMode) ApplyTiffSeriesSelection(path);
            // 浏览是用户选择，但程序化 setText 不产生 textEdited，不会进入
            // CommitField 的 dirty 提交链；必须在回填处显式重算页脚，
            // 否则“导入并使用”保持浏览前的禁用态。
            UpdateFooterState();
        });
        out.text = edit;
        out.control = edit;
    } else if (field.type == "check") {
        auto* check = new QCheckBox(field.label, row);
        check->setObjectName(field.id);
        check->setChecked(field.text == "true" || field.text == "1");
        column->addWidget(check);
        out.check = check;
        out.control = check;
    } else if (field.type == "roi-modes") {
        // batch-11 创建模式表：原型 v2.css 为 6 列 × 每项 span 2（等效 3 等分列）；
        // “连通生长 Static/Dynamic”是 long-mode，各 span 3（半行宽、完整文字）。
        // 档位过滤后由 RelayoutRoiModeGrid 按可见项重排，不留下空网格。
        auto* holder = new QWidget(row);
        holder->setMinimumWidth(0);
        const int logicalColumns = std::max(1, field.columns);
        const int gridColumns = logicalColumns * 2;
        auto* grid = new QGridLayout(holder);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(5);
        grid->setVerticalSpacing(5);
        for (int columnIndex = 0; columnIndex < gridColumns; ++columnIndex)
            grid->setColumnStretch(columnIndex, 1);
        m_roiModeGrid = grid;
        m_roiModeGridHolder = holder;
        m_roiModeGridColumns = gridColumns;
        auto* group = new QButtonGroup(holder);
        group->setExclusive(true);
        int position = 0;
        int modeRow = 0;
        for (const auto& option : field.options) {
            auto* tool = new QToolButton(holder);
            auto objectName = option.first;
            objectName.replace(':', '-');
            tool->setObjectName(QStringLiteral("roi-mode-") + objectName);
            // 面板 384：普通按钮 3 列等分；long-mode 占半行，允许收缩但不省略完整文字。
            tool->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            tool->setMinimumSize(0, 0);
            tool->setCheckable(true);
            tool->setProperty("fixedGrid", true);
            // 原型 long-mode：仅“连通生长 Static/Dynamic”占半行；其余按 3 列。
            const bool longMode = option.first == QLatin1String("grow:Static")
                || option.first == QLatin1String("grow:Dynamic");
            const int span = longMode ? 3 : 2;
            tool->setProperty("gridSpan", span);
            // 按 batch-10 .mode 的 2px 4px 内边距计算文本预算；long-mode 用半行宽，
            // 保证完整文字不省略；其它按钮放不下时才省略，tooltip 始终完整。
            const int columnWidth = std::max(1, 354 * span / gridColumns);
            const int textBudget = std::max(24, columnWidth - 20);
            const auto fullWidth = tool->fontMetrics().horizontalAdvance(option.second);
            const auto display = longMode || fullWidth <= textBudget ? option.second
                : tool->fontMetrics().elidedText(option.second, Qt::ElideRight, textBudget);
            tool->setText(display);
            tool->setToolTip(option.second);
            tool->setProperty("uiMode", true);
            tool->setProperty("fieldValue", option.first);
            tool->setProperty("plainLabel", option.second);
            tool->setProperty("displayLabel", display);
            group->addButton(tool);
            if (position + span > gridColumns) { ++modeRow; position = 0; }
            grid->addWidget(tool, modeRow, position, 1, span);
            position += span;
            if (position >= gridColumns) { position = 0; ++modeRow; }
            m_roiModeButtons.insert(option.first, tool);
            m_roiModeOrder.append(option.first);
            connect(tool, &QAbstractButton::clicked, this, [this, encoded = option.first] {
                SelectRoiModeGrid(encoded);
            });
        }
        column->addWidget(holder);
        out.modes = group;
        out.control = holder;
    } else if (field.type == "selection-summary") {
        // 参数栏顶部只保留一行“当前选中：ROIxx”，不显示模块/模式小标题。
        auto* label = new QLabel(row);
        label->setObjectName(field.id);
        label->setProperty("roiSelectionSummary", true);
        label->setText(field.text.isEmpty() ? QStringLiteral("当前选中：—") : field.text);
        column->addWidget(label);
        m_selectionSummary = label;
        out.label = label;
        out.control = label;
    } else if (field.type == "roi-inputs") {
        // 只读输入列表：树端“设为 ROI 区域输入源”填充；不在参数栏提供选择入口。
        auto* section = new QWidget(row);
        section->setObjectName("roiInputSection");
        section->setProperty("readonlyRef", true);
        auto* box = new QVBoxLayout(section);
        box->setContentsMargins(8, 6, 8, 6);
        box->setSpacing(4);
        auto* head = new QWidget(section);
        auto* headLine = new QHBoxLayout(head);
        headLine->setContentsMargins(0, 0, 0, 0);
        headLine->setSpacing(6);
        auto* caption = new QLabel(QStringLiteral("输入 ROI"), head);
        caption->setProperty("prototypeFieldLabel", true);
        m_roiInputBadge = new QLabel(QStringLiteral("已选 0"), head);
        m_roiInputBadge->setProperty("readonlyBadge", true);
        m_roiInputBadge->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        headLine->addWidget(caption, 1);
        headLine->addWidget(m_roiInputBadge, 0);
        m_roiChipsHost = new QWidget(section);
        m_roiChipsLayout = new QHBoxLayout(m_roiChipsHost);
        m_roiChipsLayout->setContentsMargins(0, 0, 0, 0);
        m_roiChipsLayout->setSpacing(4);
        m_roiChipsLayout->addStretch(1);
        box->addWidget(head);
        box->addWidget(m_roiChipsHost);
        column->addWidget(section);
        m_roiInputSection = section;
        out.control = section;
    } else if (field.type == "crop-input-volume") {
        // batch-09 73：输入体数据只读 chip（“当前”徽标），不提供手输入口。
        auto* section = new QWidget(row);
        section->setObjectName("cropInputSection");
        section->setProperty("vgmaxCard", true);
        auto* box = new QVBoxLayout(section);
        box->setContentsMargins(8, 6, 8, 6);
        box->setSpacing(4);
        auto* head = new QWidget(section);
        auto* headLine = new QHBoxLayout(head);
        headLine->setContentsMargins(0, 0, 0, 0);
        headLine->setSpacing(6);
        auto* caption = new QLabel(QStringLiteral("裁切输入源"), head);
        caption->setProperty("prototypeFieldLabel", true);
        // Stage-15.2 截图微调：移除右上角冗余“当前”灰徽标；输入源状态由下方 chip/下拉表达。
        headLine->addWidget(caption, 1);
        m_cropInputChip = new QLabel(QStringLiteral("—"), section);
        m_cropInputChip->setObjectName("cropInputChip");
        m_cropInputChip->setProperty("roiChip", true);
        m_cropInputChip->setTextInteractionFlags(Qt::TextSelectableByMouse);
        // 输入源由下拉与页脚状态表达；chip 保留对象名供探针回读，不再常驻占位。
        m_cropInputChip->hide();
        // 可交互选择器：原始体数据 / 各裁切预览节点 / 各已裁切结果。
        // 只读 chip 仍是当前输入源的样式与探针回读，不因新增下拉而移除。
        m_cropInputSelector = new QComboBox(section);
        m_cropInputSelector->setObjectName("cropInputSelector");
        m_cropInputSelector->setProperty("uiCompact", true);
        m_cropInputSelector->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        m_cropInputSelector->setMinimumContentsLength(12);
        m_cropInputSelector->setToolTip(QStringLiteral("选择原始体数据、裁切预览节点或已裁切结果作为当前裁切输入源。"));
        connect(m_cropInputSelector, QOverload<int>::of(&QComboBox::activated), this,
            [this](int index) { OnCropInputSourceActivated(index); });
        box->addWidget(head);
        box->addWidget(m_cropInputChip, 0, Qt::AlignLeft);
        box->addWidget(m_cropInputSelector, 0);
        column->addWidget(section);
        out.control = section;
    } else if (field.type == "crop-batch-card") {
        // 预览/结果批次卡：只投影 Crop observed state；动作仅接既有 SendCropPreview /
        // CancelCropPreview / SelectOutput / ViewOutput，不新增 Host 契约。
        const bool preview = field.text == "preview";
        auto* card = new QWidget(row);
        card->setObjectName(preview ? "cropPreviewCard" : "cropResultCard");
        card->setProperty("cropCard", true);
        auto* box = new QVBoxLayout(card);
        box->setContentsMargins(8, 6, 8, 6);
        box->setSpacing(4);
        auto* head = new QWidget(card);
        auto* headLine = new QHBoxLayout(head);
        headLine->setContentsMargins(0, 0, 0, 0);
        headLine->setSpacing(6);
        auto* title = new QLabel(preview ? QStringLiteral("预览批次") : QStringLiteral("结果批次"), head);
        title->setProperty("cropCardTitle", true);
        auto* count = new QLabel(QStringLiteral("0"), head);
        count->setProperty("readonlyBadge", true);
        count->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        headLine->addWidget(title, 1);
        headLine->addWidget(count, 0);
        auto* rowsHost = new QWidget(card);
        auto* rowsLayout = new QVBoxLayout(rowsHost);
        rowsLayout->setContentsMargins(0, 0, 0, 0);
        rowsLayout->setSpacing(2);
        auto* actions = new QWidget(card);
        auto* actionLine = new QHBoxLayout(actions);
        actionLine->setContentsMargins(0, 2, 0, 0);
        actionLine->setSpacing(4);
        if (preview) {
            auto* generate = new QPushButton(QStringLiteral("生成预览"), actions);
            generate->setObjectName("crop-preview-generate");
            generate->setProperty("uiCompact", true);
            connect(generate, &QPushButton::clicked, this, [this] { SendCropPreview(); });
            auto* clear = new QPushButton(QStringLiteral("清除"), actions);
            clear->setObjectName("crop-preview-clear");
            clear->setProperty("uiCompact", true);
            connect(clear, &QPushButton::clicked, this, [this] { CancelCropPreview(); });
            actionLine->addWidget(generate, 0);
            actionLine->addWidget(clear, 0);
            m_cropPreviewCount = count;
            m_cropPreviewRows = rowsLayout;
        } else {
            auto* apply = new QPushButton(QStringLiteral("应用"), actions);
            apply->setObjectName("crop-result-apply");
            apply->setProperty("uiCompact", true);
            connect(apply, &QPushButton::clicked, this, [this] {
                if (!m_panel) return;
                const auto observed = m_panel->GetObservedState();
                auto output = observed.value("viewedOutput").toString();
                if (output.isEmpty()) output = observed.value("output").toString();
                if (output.isEmpty()) { SetStatus(QStringLiteral("当前没有可用的裁切结果。"), true); return; }
                try { m_panel->SendAction("SelectOutput", QJsonObject{{"revision", output}}); }
                catch (const std::exception& error) { SetStatus(QString::fromUtf8(error.what()), true); }
            });
            auto* view = new QPushButton(QStringLiteral("查看"), actions);
            view->setObjectName("crop-result-view");
            view->setProperty("uiCompact", true);
            connect(view, &QPushButton::clicked, this, [this] {
                if (!m_panel) return;
                const auto observed = m_panel->GetObservedState();
                auto output = observed.value("viewedOutput").toString();
                if (output.isEmpty()) output = observed.value("output").toString();
                if (output.isEmpty()) { SetStatus(QStringLiteral("当前没有可用的裁切结果。"), true); return; }
                try { m_panel->SendAction("ViewOutput", QJsonObject{{"revision", output}}); }
                catch (const std::exception& error) { SetStatus(QString::fromUtf8(error.what()), true); }
            });
            actionLine->addWidget(apply, 0);
            actionLine->addWidget(view, 0);
            m_cropResultCount = count;
            m_cropResultRows = rowsLayout;
        }
        actionLine->addStretch(1);
        box->addWidget(head);
        box->addWidget(rowsHost);
        box->addWidget(actions);
        column->addWidget(card);
        out.control = card;
    } else if (field.type == "crop-props") {
        auto* card = new QWidget(row);
        card->setObjectName("cropPropsCard");
        card->setProperty("cropCard", true);
        auto* box = new QVBoxLayout(card);
        box->setContentsMargins(8, 6, 8, 6);
        box->setSpacing(4);
        auto* title = new QLabel(QStringLiteral("属性"), card);
        title->setProperty("cropCardTitle", true);
        box->addWidget(title);
        const auto addRow = [&](const QString& label, QLabel*& value) {
            auto* line = new QWidget(card);
            auto* rowLayout = new QHBoxLayout(line);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            rowLayout->setSpacing(8);
            auto* name = new QLabel(label, line);
            name->setProperty("prototypeFieldLabel", true);
            name->setMinimumWidth(104);
            value = new QLabel(QStringLiteral("—"), line);
            value->setTextInteractionFlags(Qt::TextSelectableByMouse);
            rowLayout->addWidget(name, 0);
            rowLayout->addWidget(value, 1);
            box->addWidget(line);
        };
        addRow(QStringLiteral("当前输出"), m_cropOutputValue);
        addRow(QStringLiteral("结果尺寸 / mm"), m_cropResultSizeValue);
        addRow(QStringLiteral("结果体素数"), m_cropVoxelCountValue);
        column->addWidget(card);
        out.control = card;
    } else if (field.type == "crop-grid") {
        // 73 的 3×3 表：行 X/Y/Z，列 位置/尺寸/角度。编辑的是三个隐藏规范字段，
        // 不新增独立自由度，也不改 AppendExact 字段名。
        auto* holder = new QWidget(row);
        auto* grid = new QGridLayout(holder);
        grid->setContentsMargins(0, 0, 0, 0);
        // 原型 .crop-matrix border-spacing: 3px 8px（横向 3、纵向 8）。
        grid->setHorizontalSpacing(3);
        grid->setVerticalSpacing(8);
        for (int column = 1; column <= 3; ++column) grid->setColumnStretch(column, 1);
        const QStringList columnKeys{"center", "size", "angles"};
        const QStringList columnTitles{"位置 / mm", "尺寸 / mm", "角度 / °"};
        const QStringList axisNames{"X", "Y", "Z"};
        for (int column = 0; column < 3; ++column) {
            auto* header = new QLabel(columnTitles.at(column), holder);
            header->setProperty("gridHeader", true);
            header->setAlignment(Qt::AlignCenter);
            grid->addWidget(header, 0, column + 1);
        }
        for (int axis = 0; axis < 3; ++axis) {
            auto* axisLabel = new QLabel(axisNames.at(axis), holder);
            axisLabel->setProperty("gridHeader", true);
            axisLabel->setProperty("axisLabel", axisNames.at(axis));
            axisLabel->setObjectName(QStringLiteral("crop-grid-axis-%1").arg(axis));
            grid->addWidget(axisLabel, axis + 1, 0);
            for (int column = 0; column < 3; ++column) {
                const auto linkedId = QStringLiteral("crop-%1").arg(columnKeys.at(column));
                auto* cell = new QLineEdit(holder);
                cell->setObjectName(QStringLiteral("crop-grid-%1-%2").arg(columnKeys.at(column)).arg(axis));
                cell->setProperty("matrixCell", true);
                cell->setAlignment(Qt::AlignCenter);
                cell->setFixedHeight(24);
                cell->setMinimumWidth(0);
                QString initial;
                for (const auto& group : m_spec.groups)
                    for (const auto& specField : group.fields)
                        if (specField.id == linkedId) initial = specField.values.value(axis);
                cell->setText(initial);
                cell->setProperty("cropSyncedText", initial);
                grid->addWidget(cell, axis + 1, column + 1);
                connect(cell, &QLineEdit::editingFinished, this, [this, linkedId, axis, cell] {
                    if (cell->text() == cell->property("cropSyncedText").toString()) return;
                    auto* widgets = FindFieldWidgets(linkedId);
                    if (!widgets || axis < 0 || axis >= widgets->vector.size()) return;
                    double value = 0.0;
                    if (!ToNumber(cell->text(), value)) {
                        SetStatus(QStringLiteral("裁切参数必须是有限数值。"), true);
                        return;
                    }
                    {
                        const QSignalBlocker blocker(widgets->vector[axis]);
                        widgets->vector[axis]->setText(cell->text());
                    }
                    cell->setProperty("cropSyncedText", cell->text());
                    m_userEdited.insert(linkedId);
                    m_dirtyFields.insert(linkedId);
                    QMetaObject::invokeMethod(widgets->vector[axis], "editingFinished");
                });
            }
        }
        column->addWidget(holder);
        out.control = holder;
    } else if (field.type == "static") {
        // 只读占位格：用于原型中存在但不构成独立自由度的值（如圆柱“旋转角”）。
        auto* holder = new QWidget(row);
        auto* box = new QVBoxLayout(holder);
        box->setContentsMargins(0, 0, 0, 0);
        box->setSpacing(1);
        if (!field.label.isEmpty()) {
            auto* label = new QLabel(field.label, holder);
            label->setObjectName("prototypeFieldLabel");
            box->addWidget(label);
        }
        auto* value = new QLabel(field.text.isEmpty() ? QStringLiteral("—") : field.text, holder);
        value->setObjectName(field.id);
        value->setProperty("staticValue", true);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        box->addWidget(value);
        column->addWidget(holder);
        out.label = value;
        out.control = holder;
    } else {
        if (!field.label.isEmpty() && field.type != "button" && field.type != "slider"
            && field.type != "static" && !field.inlineLabel && !field.matrixFold) {
            auto* label = new QLabel(field.label, row);
            label->setObjectName("prototypeFieldLabel");
            column->addWidget(label);
        }
        if (field.type == "combo") {
            auto* combo = new QComboBox(row);
            combo->setObjectName(field.id);
            for (const auto& option : field.options) combo->addItem(option.second, option.first);
            if (combo->count() == 0) combo->addItem("（无可用选项）", QString());
            const auto index = combo->findData(field.text);
            if (index >= 0) combo->setCurrentIndex(index);
            combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            combo->setMinimumContentsLength(8);
            column->addWidget(combo);
            out.combo = combo;
            out.control = combo;
        } else if (field.type == "reference") {
            // 引用字段：可编辑页保持文本框；只读页按原型显示“标签 + 值 + 状态”一行，
            // “从场景选取/清除”仍保留在下一行，对象身份不靠手输文本。
            auto* holder = new QWidget(row);
            auto* edit = new QLineEdit(holder);
            edit->setObjectName(field.id);
            edit->setText(field.text);
            edit->setPlaceholderText(field.placeholder);
            edit->setProperty("refId", field.text);
            edit->setMinimumWidth(0);
            if (field.readOnly) {
                edit->setReadOnly(true);
                edit->setProperty("readonlyRefValue", true);
            }
            if (field.id == "roi-edit-target") m_roiTargetEditField = edit;
            if (field.widthHint > 0) edit->setMaximumWidth(field.widthHint);
            {
                auto* box = new QVBoxLayout(holder);
                box->setContentsMargins(0, 0, 0, 0);
                box->setSpacing(4);
                auto* valueRow = new QWidget(holder);
                auto* valueLine = new QHBoxLayout(valueRow);
                valueLine->setContentsMargins(0, 0, 0, 0);
                valueLine->setSpacing(6);
                if (field.inlineLabel && !field.label.isEmpty()) {
                    auto* label = new QLabel(field.label, valueRow);
                    label->setObjectName("prototypeFieldLabel");
                    // 原型 .field-label 占 126px；编辑目标行按内容收紧，保证 384 宽内横排。
                    if (field.id != "roi-edit-target") label->setMinimumWidth(126);
                    valueLine->addWidget(label, 0);
                }
                valueLine->addWidget(edit, 1);
                QLabel* state = nullptr;
                // ROI 编辑目标行不再挂“当前选中/未选择”灰字小徽标；裁切页等只读引用保留。
                if (field.readOnly && field.id != "roi-edit-target") {
                    state = new QLabel(valueRow);
                    state->setObjectName(field.id + "-state");
                    state->setProperty("readonlyState", true);
                    const auto refText = edit->property("refId").toString();
                    state->setText(!refText.isEmpty() || !edit->text().trimmed().isEmpty()
                        ? QStringLiteral("已选") : QStringLiteral("未选择"));
                    valueLine->addWidget(state, 0);
                    // Stage-15.2 截图微调：裁切范围 ROI 的输入框 placeholder 已显示“未选择”，
                    // 右侧状态灰字视觉重复；标签保留（findChild 探针读取文本），仅不占版面。
                    if (field.id == QLatin1String("crop-region")) state->hide();
                    out.referenceState = state;
                }
                box->addWidget(valueRow);
                // 已有树右键替代的引用才移除 picker：裁切范围 ROI ← “用作裁切范围”。
                // 其它 ref 暂未逐项补齐右键菜单，保留 picker，避免静默断入口；
                // 文件浏览/矩阵拟合是不同动作，继续通过各自 trailingAction 保留。
                const bool scenePicker = field.trailingAction == QLatin1String("pickReference");
                const bool pickerHasTreeReplacement = field.id == QLatin1String("crop-region");
                const bool hasTrailing = (!scenePicker || !pickerHasTreeReplacement)
                    && (!field.trailingButton.isEmpty() || !field.trailingAction.isEmpty());
                const bool hasClear = field.readOnly && field.id != "roi-edit-target";
                if (hasTrailing || hasClear) {
                    auto* buttonRow = new QWidget(holder);
                    auto* line = new QHBoxLayout(buttonRow);
                    line->setContentsMargins(0, 0, 0, 0);
                    line->setSpacing(4);
                    line->addStretch(1);
                    if (hasTrailing) {
                        BuildTrailingButton(buttonRow, line,
                            field.trailingButton.isEmpty() ? QString("从场景选取") : field.trailingButton,
                            field.trailingAction.isEmpty() ? QString("pickReference") : field.trailingAction,
                            field.trailingConstant.isEmpty() ? field.id : field.trailingConstant);
                    }
                    if (hasClear) {
                        auto* clear = new QPushButton(QStringLiteral("清除"), buttonRow);
                        clear->setObjectName(field.id + "-clear");
                        clear->setProperty("uiCompact", true);
                        line->addWidget(clear, 0, Qt::AlignRight | Qt::AlignVCenter);
                        connect(clear, &QPushButton::clicked, this, [this, field, edit] {
                            edit->setText(QString());
                            edit->setProperty("refId", QString());
                            m_values.insert(field.id, QString());
                            m_userEdited.insert(field.id);
                            m_dirtyFields.insert(field.id);
                            SetReferenceState(field.id, QStringLiteral("未选择"));
                            QMetaObject::invokeMethod(edit, "editingFinished");
                        });
                    }
                    box->addWidget(buttonRow);
                }
                if (field.readOnly) {
                    connect(edit, &QLineEdit::textChanged, this, [this, id = field.id, edit](const QString&) {
                        const bool present = !edit->property("refId").toString().isEmpty()
                            || !edit->text().trimmed().isEmpty();
                        SetReferenceState(id, present
                            ? QStringLiteral("已选") : QStringLiteral("未选择"));
                    });
                }
            }
            column->addWidget(holder);
            out.text = edit;
            out.control = holder;
        } else if (field.type == "modes") {
            auto* holder = new QWidget(row);
            holder->setMinimumWidth(0);
            // 原型固定列（3 列模式表、ROI 运算 5 项同一行）用网格；其余页保持流式换行。
            const bool fixedColumns = field.fixedColumns && field.columns > 0;
            QGridLayout* grid = fixedColumns ? new QGridLayout(holder) : nullptr;
            auto* flowing = fixedColumns ? nullptr : new FlowLayout(holder, 0, 4, 4);
            const int columns = field.columns > 0 ? field.columns : std::max(1, field.options.size());
            if (grid) {
                grid->setContentsMargins(0, 0, 0, 0);
                grid->setHorizontalSpacing(5);
                grid->setVerticalSpacing(5);
                for (int column = 0; column < columns; ++column) grid->setColumnStretch(column, 1);
            } else {
                auto policy = holder->sizePolicy();
                policy.setHeightForWidth(true);
                holder->setSizePolicy(policy);
            }
            auto* group = new QButtonGroup(holder);
            // 可取消字段由组内逻辑保证最多一个选中，点击已选项再次取消。
            group->setExclusive(!field.cancellable);
            int visibleIndex = 0;
            for (int index = 0; index < field.options.size(); ++index) {
                const auto label = field.options[index].second;
                QAbstractButton* button = nullptr;
                if (field.checkStyle) {
                    // 勾选框外观：只换控件，互斥/可取消/提交仍复用 modes 的同一套逻辑。
                    button = new QCheckBox(label, holder);
                    button->setProperty("uiCheck", true);
                } else {
                    auto* tool = new QToolButton(holder);
                    tool->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
                    tool->setCheckable(true);
                    if (label.contains('\n')) {
                        // QToolButton 不自动换行；图册把长标签折成两行，这里用内部标签呈现。
                        auto* inner = new QLabel(label, tool);
                        inner->setAlignment(Qt::AlignCenter);
                        inner->setAttribute(Qt::WA_TransparentForMouseEvents);
                        auto* innerLayout = new QVBoxLayout(tool);
                        innerLayout->setContentsMargins(6, 4, 6, 4);
                        innerLayout->addWidget(inner);
                        // 样式表的字号在 polish 之后才生效，初始 sizeHint 偏小；等样式就位再定高。
                        QTimer::singleShot(0, tool, [tool, inner]() {
                            tool->setFixedHeight(inner->sizeHint().height() + 10);
                        });
                    } else {
                        tool->setText(label);
                    }
                    tool->setProperty("uiMode", true);
                    if (field.subMode) tool->setProperty("uiSubMode", true);
                    button = tool;
                }
                button->setObjectName(field.id + "-" + field.options[index].first);
                if (field.hiddenOptions.contains(field.options[index].first)) {
                    button->setProperty("forceHidden", true);
                    button->hide();
                }
                button->setCheckable(true);
                if (fixedColumns) {
                    // 固定 384 面板：网格项必须可收缩，禁止文本最小宽把内容撑出视口。
                    // 按 batch-10 .mode 的 2px 4px 内边距计算预算；能放下就保留完整标签，
                    // 只有“形态学/变换”等确实放不下时才省略，完整标签始终在 tooltip。
                    button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
                    button->setMinimumSize(0, 0);
                    button->setProperty("fixedGrid", true);
                    button->setToolTip(label);
                    if (!label.contains('\n')) {
                        if (auto* tool = qobject_cast<QToolButton*>(button)) {
                            const int columnWidth = std::max(1, 354 / std::max(1, columns));
                            const int textBudget = std::max(24, columnWidth - 10);
                            const auto fullWidth = tool->fontMetrics().horizontalAdvance(label);
                            const auto display = fullWidth <= textBudget ? label
                                : tool->fontMetrics().elidedText(
                                    label, Qt::ElideRight, textBudget);
                            tool->setText(display);
                            tool->setProperty("displayLabel", display);
                        }
                    }
                } else {
                    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
                }
                button->setProperty("fieldValue", field.options[index].first);
                if (field.disabledOptions.contains(field.options[index].first)) {
                    // 保留可见入口但不可选；原因放 tooltip，避免静默按小端读取。
                    button->setEnabled(false);
                    if (!field.disabledOptionReason.isEmpty()) button->setToolTip(field.disabledOptionReason);
                } else if (field.options[index].first == field.text) button->setChecked(true);
                group->addButton(button, index);
                if (grid) {
                    // 隐藏选项（如合并固定新建）不占网格槽位，避免固定列出现空洞。
                    if (!button->property("forceHidden").toBool()) {
                        grid->addWidget(button, visibleIndex / columns, visibleIndex % columns);
                        ++visibleIndex;
                    }
                } else {
                    flowing->addWidget(button);
                }
                out.inputs.append(button);
            }
            column->addWidget(holder);
            out.modes = group;
            out.control = holder;
        } else if (field.type == "partselect") {
            // 目标零件选择器：选项由当前零件目录在 RefreshPartCatalog 中填充，
            // 每项数据保存零件绑定对象（不是目录选择哨兵）。
            auto* combo = new QComboBox(row);
            combo->setObjectName(field.id);
            combo->addItem("未选择", QVariant());
            combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            combo->setMinimumContentsLength(10);
            auto* hint = new QLabel(row);
            hint->setObjectName(field.id + "-limit");
            hint->setWordWrap(true);
            hint->hide();
            column->addWidget(hint);
            column->addWidget(combo);
            out.partChoiceHint = hint;
            out.combo = combo;
            out.control = combo;
        } else if (field.type == "multiparts") {
            // 多选零件列表：每行一个复选框，选中项按目录顺序序列化为零件绑定数组。
            auto* holder = new QWidget(row);
            holder->setObjectName(field.id);
            auto* list = new QVBoxLayout(holder);
            list->setContentsMargins(0, 0, 0, 0);
            list->setSpacing(2);
            column->addWidget(holder);
            out.listBody = holder;
            out.control = holder;
        } else if (field.type == "seedrows") {
            auto* holder = new QWidget(row);
            auto* hidden = new QLineEdit(row);
            hidden->setObjectName(field.id);
            hidden->hide();
            if (field.singleRow) {
                // 101 原型：单个 XYZ 种子，不再显示“添加种子/移除”列表。
                auto* columnLayout = new QVBoxLayout(holder);
                columnLayout->setContentsMargins(0, 0, 0, 0);
                columnLayout->setSpacing(4);
                auto* grid = new QGridLayout;
                grid->setContentsMargins(0, 0, 0, 0);
                grid->setSpacing(4);
                const QStringList names{"X", "Y", "Z"};
                QVector<QLineEdit*> cells;
                for (int axis = 0; axis < 3; ++axis) {
                    auto* label = new QLabel(names.at(axis), holder);
                    label->setObjectName("prototypeUnit");
                    auto* edit = new QLineEdit(holder);
                    edit->setObjectName(QStringLiteral("%1-%2").arg(field.id).arg(axis));
                    edit->setText(field.values.value(axis));
                    edit->setMinimumWidth(0);
                    grid->addWidget(label, 0, axis);
                    grid->addWidget(edit, 1, axis);
                    cells.append(edit);
                }
                for (auto* edit : cells) {
                    connect(edit, &QLineEdit::editingFinished, this, [this, field, hidden, cells] {
                        QStringList parts;
                        for (auto* cell : cells) {
                            double value = 0.0;
                            if (!ToNumber(cell->text(), value)) {
                                SetStatus(QStringLiteral("种子需要 3 个有限数值。"), true);
                                return;
                            }
                            parts << FormatExactNumber(value);
                        }
                        hidden->setText(parts.join(','));
                        m_userEdited.insert(field.id);
                        m_dirtyFields.insert(field.id);
                        m_values.insert(field.id, hidden->text());
                    });
                }
                hidden->setText(field.values.join(','));
                connect(hidden, &QLineEdit::textChanged, this, [this, id = field.id] {
                    SyncSingleSeedRow(id);
                });
                columnLayout->addLayout(grid);
                column->addWidget(holder);
                column->addWidget(hidden);
                out.text = hidden;
                out.control = holder;
                for (auto* cell : cells) out.inputs.append(cell);
                SyncSingleSeedRow(field.id);
            } else {
                // 种子行：X/Y/Z（拆分另加子对象序号）+ 移除，可添加；隐藏文本框保存序列化值。
                auto* columnLayout = new QVBoxLayout(holder);
                columnLayout->setContentsMargins(0, 0, 0, 0);
                columnLayout->setSpacing(4);
                auto* body = new QWidget(holder);
                auto* rows = new QVBoxLayout(body);
                rows->setContentsMargins(0, 0, 0, 0);
                rows->setSpacing(6);
                columnLayout->addWidget(body);
                auto* add = new QPushButton("添加种子", holder);
                add->setObjectName(field.id + "-add");
                add->setProperty("uiCompact", true);
                add->setMaximumWidth(96);
                columnLayout->addWidget(add, 0, Qt::AlignLeft);
                column->addWidget(holder);
                column->addWidget(hidden);
                out.seedBody = body;
                out.text = hidden;
                out.control = holder;
                const bool split = field.text == "split";
                connect(add, &QPushButton::clicked, this, [this, fieldId = field.id, body, hidden, split] {
                    m_userEdited.insert(fieldId);
                    AddSeedRow(fieldId, body, hidden, split);
                });
            }
            if(field.id=="roi-grow-seeds" || field.id=="roi-crack-seeds"){
                auto* pick=new QPushButton(QStringLiteral("在视窗点选种子"),holder);
                pick->setObjectName(field.id+QStringLiteral("-pick"));
                holder->layout()->addWidget(pick);
                connect(pick,&QPushButton::clicked,this,[this]{SetRoiTool("PickSeed");});
            }
        } else if (field.type == "vector") {
            auto* holder = new QWidget(row);
            holder->setMinimumWidth(0);
            auto* grid = new QGridLayout(holder);
            grid->setContentsMargins(0, 0, 0, 0);
            grid->setSpacing(4);
            const QStringList names{"X", "Y", "Z", "W"};
            const int count = std::max<int>(1, field.values.isEmpty() ? 3 : field.values.size());
            for (int index = 0; index < count; ++index) {
                auto* axis = new QLabel(field.axisLabels.value(index, names.value(index, QString::number(index + 1))),
                    holder);
                axis->setObjectName("prototypeUnit");
                auto* edit = new QLineEdit(holder);
                edit->setObjectName(field.id + "-" + QString::number(index));
                edit->setText(field.values.value(index));
                edit->setPlaceholderText(field.placeholder);
                // 固定 384 面板：三个分量等分列宽，输入框允许收缩到 0；
                // 完整值放 tooltip，避免长数值把 X/Y/Z 行撑出视口。
                edit->setMinimumWidth(0);
                edit->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
                edit->setToolTip(edit->text());
                grid->setColumnStretch(index, 1);
                connect(edit, &QLineEdit::textChanged, this, [edit](const QString& text) {
                    edit->setToolTip(text);
                });
                grid->addWidget(axis, 0, index);
                grid->addWidget(edit, 1, index);
                out.vector.append(edit);
                out.inputs.append(edit);
            }
            column->addWidget(holder);
            out.control = holder;
        } else if (field.type == "rounded-size") {
            // 90 原型：尺寸 X/Y 与圆角半径同一紧凑横向块，半径在右。
            // 可见控件只做布局投影；规范值仍写 roi-rounded-size / roi-corner-radius。
            auto* holder = new QWidget(row);
            holder->setMinimumWidth(0);
            auto* box = new QVBoxLayout(holder);
            box->setContentsMargins(0, 0, 0, 0);
            box->setSpacing(4);
            auto* top = new QWidget(holder);
            auto* topLine = new QHBoxLayout(top);
            topLine->setContentsMargins(0, 0, 0, 0);
            topLine->setSpacing(6);
            auto* sizeLabel = new QLabel(QStringLiteral("尺寸 / mm"), top);
            sizeLabel->setObjectName("prototypeFieldLabel");
            topLine->addWidget(sizeLabel, 0);
            topLine->addStretch(1);
            auto* radiusLabel = new QLabel(QStringLiteral("圆角半径 / mm"), top);
            radiusLabel->setObjectName("prototypeFieldLabel");
            topLine->addWidget(radiusLabel, 0);
            auto* radiusEdit = new QLineEdit(top);
            radiusEdit->setObjectName("roi-rounded-grid-radius");
            radiusEdit->setText(field.text);
            radiusEdit->setMinimumWidth(80);
            radiusEdit->setMaximumWidth(96);
            topLine->addWidget(radiusEdit, 0);
            box->addWidget(top);
            auto* axes = new QWidget(holder);
            auto* axisLine = new QHBoxLayout(axes);
            axisLine->setContentsMargins(0, 0, 0, 0);
            axisLine->setSpacing(7);
            const QStringList axisNames{"X", "Y"};
            for (int index = 0; index < 2; ++index) {
                auto* axis = new QLabel(axisNames.value(index), axes);
                axis->setObjectName("prototypeUnit");
                axis->setFixedWidth(11);
                auto* edit = new QLineEdit(axes);
                edit->setObjectName(QStringLiteral("roi-rounded-grid-%1").arg(index));
                edit->setText(field.values.value(index));
                edit->setMinimumWidth(0);
                edit->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
                edit->setToolTip(edit->text());
                axisLine->addWidget(axis, 0);
                axisLine->addWidget(edit, 1);
                connect(edit, &QLineEdit::textChanged, this, [this, edit](const QString& text) {
                    edit->setToolTip(text);
                    double parsed = 0.0;
                    if (ToNumber(text, parsed))
                        ClearGuardStatus(QStringLiteral("尺寸分量必须为有限数值。"));
                });
                connect(edit, &QLineEdit::editingFinished, this, [this, index, edit] {
                    // 隐藏规范字段不再走可见性校验；复合控件必须保持“有限数值”合同。
                    double parsed = 0.0;
                    if (!ToNumber(edit->text(), parsed)) {
                        SetStatus(QStringLiteral("尺寸分量必须为有限数值。"), true);
                        return;
                    }
                    ClearGuardStatus(QStringLiteral("尺寸分量必须为有限数值。"));
                    for (auto& widgets : m_fields) {
                        if (widgets.fieldId != "roi-rounded-size"
                            || index >= widgets.vector.size()) continue;
                        { const QSignalBlocker blocker(widgets.vector[index]);
                          widgets.vector[index]->setText(edit->text()); }
                        m_userEdited.insert(QStringLiteral("roi-rounded-size"));
                        m_dirtyFields.insert(QStringLiteral("roi-rounded-size"));
                        QMetaObject::invokeMethod(widgets.vector[index], "editingFinished");
                        break;
                    }
                });
            }
            box->addWidget(axes);
            connect(radiusEdit, &QLineEdit::textChanged, this, [this, radiusEdit](const QString& text) {
                radiusEdit->setToolTip(text);
                const auto trimmed = text.trimmed();
                double parsed = 0.0;
                if (trimmed.isEmpty() || ToNumber(trimmed, parsed))
                    ClearGuardStatus(QStringLiteral("圆角半径必须为有限数值。"));
            });
            connect(radiusEdit, &QLineEdit::editingFinished, this, [this, radiusEdit] {
                // 与可见 number 字段一致：留空允许，非空必须是有限数值，不能静默丢弃参数。
                const auto raw = radiusEdit->text().trimmed();
                double parsed = 0.0;
                if (!raw.isEmpty() && !ToNumber(raw, parsed)) {
                    SetStatus(QStringLiteral("圆角半径必须为有限数值。"), true);
                    return;
                }
                ClearGuardStatus(QStringLiteral("圆角半径必须为有限数值。"));
                for (auto& widgets : m_fields) {
                    if (widgets.fieldId != "roi-corner-radius" || !widgets.text) continue;
                    { const QSignalBlocker blocker(widgets.text);
                      widgets.text->setText(radiusEdit->text()); }
                    m_userEdited.insert(QStringLiteral("roi-corner-radius"));
                    m_dirtyFields.insert(QStringLiteral("roi-corner-radius"));
                    QMetaObject::invokeMethod(widgets.text, "editingFinished");
                    break;
                }
            });
            column->addWidget(holder);
            out.control = holder;
            // 隐藏规范字段的任何程序化变化都回投影到可见复合控件；自身写入有信号阻断，不成环。
            if (auto* sizeWidgets = FindFieldWidgets(QStringLiteral("roi-rounded-size"))) {
                for (auto* source : sizeWidgets->vector)
                    if (source)
                        connect(source, &QLineEdit::textChanged,
                            this, &PrototypePage::RefreshRoundedGrid);
            }
            if (auto* radiusWidgets = FindFieldWidgets(QStringLiteral("roi-corner-radius"));
                radiusWidgets && radiusWidgets->text) {
                connect(radiusWidgets->text, &QLineEdit::textChanged,
                    this, &PrototypePage::RefreshRoundedGrid);
            }
            RefreshRoundedGrid();
        } else if (field.type == "matrix") {
            auto* edit = new QPlainTextEdit(row);
            edit->setObjectName(field.id);
            edit->setPlainText(field.text);
            edit->setLineWrapMode(QPlainTextEdit::NoWrap);
            edit->setProperty("uiRole", "mono");
            edit->setMinimumWidth(0);
            if (field.matrixFold) {
                // batch-10 90：摘要 + “矩阵”展开 + 16 格。QPlainTextEdit 仍是规范文本存储，
                // 保留原 objectName 供 SetFieldText/既有证据钩子使用，但不占版面。
                edit->hide();
                auto state = std::make_shared<MatrixState>();
                state->text = edit;
                state->values = ParseMatrixValues(field.text);
                // 用户最新裁决：去掉矩阵折叠的“原点/法向”摘要小字及其占位。
                // 字段标题、矩阵真实值与“矩阵/从拾取/拟合更新”入口保持；无摘要时不建空行。
                if (!field.label.isEmpty()) {
                    auto* labelRow = new QWidget(row);
                    auto* labelLine = new QHBoxLayout(labelRow);
                    labelLine->setContentsMargins(0, 0, 0, 0);
                    labelLine->setSpacing(6);
                    auto* label = new QLabel(field.label, labelRow);
                    label->setObjectName("prototypeFieldLabel");
                    labelLine->addWidget(label, 0);
                    labelLine->addStretch(1);
                    column->addWidget(labelRow);
                }
                auto* actionRow = new QWidget(row);
                auto* actionLine = new QHBoxLayout(actionRow);
                actionLine->setContentsMargins(0, 0, 0, 0);
                actionLine->setSpacing(6);
                state->toggle = new QToolButton(actionRow);
                state->toggle->setObjectName(field.id + "-toggle");
                state->toggle->setProperty("uiCompact", true);
                state->toggle->setText(QStringLiteral("矩阵"));
                state->toggle->setCheckable(true);
                actionLine->addWidget(state->toggle, 0);
                // Host 没有平面拾取/拟合更新动作：按原型保留禁用入口并写明原因，不伪造能力。
                auto* update = new QToolButton(actionRow);
                update->setObjectName(field.id + "-update");
                update->setProperty("uiCompact", true);
                update->setText(QStringLiteral("从拾取/拟合更新"));
                update->setEnabled(false);
                update->setToolTip(QStringLiteral("Host 未提供平面拾取/拟合更新动作。"));
                actionLine->addWidget(update, 0);
                actionLine->addStretch(1);
                column->addWidget(actionRow);
                state->panel = new QWidget(row);
                state->panel->setProperty("matrixPanel", true);
                auto* grid = new QGridLayout(state->panel);
                grid->setContentsMargins(4, 4, 4, 4);
                grid->setHorizontalSpacing(3);
                grid->setVerticalSpacing(3);
                for (int columnIndex = 0; columnIndex < 4; ++columnIndex)
                    grid->setColumnStretch(columnIndex, 1);
                for (int index = 0; index < 16; ++index) {
                    auto* cell = new QLineEdit(state->panel);
                    cell->setObjectName(QStringLiteral("%1-c%2").arg(field.id).arg(index));
                    cell->setProperty("matrixCell", true);
                    cell->setAlignment(Qt::AlignCenter);
                    cell->setMinimumWidth(0);
                    cell->setFixedHeight(24);
                    cell->setText(index < state->values.size()
                        ? FormatFieldNumber(state->values.at(index), false) : QString());
                    grid->addWidget(cell, index / 4, index % 4);
                    state->cells.append(cell);
                    // 输入时只更新该项的完整精度；非法值保留上一有效值，红框由校验函数标记。
                    connect(cell, &QLineEdit::textEdited, this, [this, field, state, index](const QString& text) {
                        double value = 0.0;
                        m_userEdited.insert(field.id);
                        if (ToNumber(text, value) && index < state->values.size())
                            state->values[index] = value;
                        UpdateMatrixSummary(state);
                        ApplyMatrixValidation(field, state, false);
                    });
                    // 失焦/回车时把 16 格合成规范文本；非法时不提交。
                    connect(cell, &QLineEdit::editingFinished, this, [this, field, state] {
                        if (!state || !state->text) return;
                        const auto validation = CheckAffineMatrix(state->values);
                        if (!validation.valid) {
                            ApplyMatrixValidation(field, state, false);
                            return;
                        }
                        {
                            const QSignalBlocker blocker(state->text);
                            state->text->setPlainText(MatrixTextFromValues(state->values, 4));
                        }
                        for (auto& widgets : m_fields) {
                            if (widgets.fieldId != field.id) continue;
                            m_values.insert(field.id, FieldValue(field, widgets));
                            m_dirtyFields.insert(field.id);
                            CommitField(field, widgets, std::nullopt);
                            break;
                        }
                    });
                    connect(cell, &QLineEdit::returnPressed, this, [this, field, state] {
                        ApplyMatrixValidation(field, state, true);
                    });
                }
                state->error = new QLabel(state->panel);
                state->error->setObjectName(field.id + "-error");
                state->error->setProperty("matrixError", true);
                state->error->setWordWrap(true);
                state->error->hide();
                grid->addWidget(state->error, 4, 0, 1, 4);
                connect(state->toggle, &QToolButton::toggled, this, [state](bool open) {
                    if (state->panel) state->panel->setVisible(open);
                });
                state->panel->hide();
                column->addWidget(state->panel);
                // 外部写入规范文本（SetFieldText/默认值/回填）时同步 16 格；摘要已按用户要求移除。
                connect(edit, &QPlainTextEdit::textChanged, this, [this, field, state] {
                    const auto values = ParseMatrixValues(state->text->toPlainText());
                    if (values.size() != 16) return;
                    state->values = values;
                    for (int index = 0; index < state->cells.size(); ++index)
                        if (!state->cells[index]->hasFocus()) {
                            const QSignalBlocker blocker(state->cells[index]);
                            state->cells[index]->setText(FormatFieldNumber(values.at(index), false));
                        }
                    UpdateMatrixSummary(state);
                    ApplyMatrixValidation(field, state, false);
                });
                out.matrix = edit;
                out.matrixState = state;
                out.control = actionRow;
                UpdateMatrixSummary(state);
                ApplyMatrixValidation(field, state, false);
            } else {
                edit->setMinimumHeight(96);
                edit->setMaximumHeight(168);
                column->addWidget(edit);
                out.matrix = edit;
                out.control = edit;
            }
        } else if (field.type == "range") {
            auto* holder = new QWidget(row);
            auto* line = new QHBoxLayout(holder);
            line->setContentsMargins(0, 0, 0, 0);
            line->setSpacing(6);
            auto* slider = new QSlider(Qt::Horizontal, holder);
            slider->setObjectName(field.id + "-slider");
            slider->setRange(0, 10000);
            // 取值域保存在控件属性上：输入数据范围变化后由 UpdateDynamicRanges 改写。
            slider->setProperty("rangeMin", field.minimum);
            slider->setProperty("rangeMax", field.maximum);
            auto* edit = new QLineEdit(holder);
            edit->setObjectName(field.id);
            edit->setText(field.text);
            // 数值框宽度由内容与最小宽度决定，不再写死上限截断 5 位小数。
            double initial = 0.0;
            if (ToNumber(field.text, initial) && field.maximum > field.minimum) {
                // 初值只定位滑块，不回写文本，避免精度量化改写参考实现的精确默认值。
                const QSignalBlocker blocker(slider);
                slider->setValue(qBound(0, qRound((initial - field.minimum)
                    / (field.maximum - field.minimum) * 10000.0), 10000));
            }
            if (field.sliderBelow) {
                // 切片灰度：数值输入在上、滑杆在下，两列并排。
                column->addWidget(edit);
                column->addWidget(slider);
            } else {
                line->addWidget(slider, 1);
                // ISO 域外时滑杆隐藏、显示“范围外”提示。
                if (!field.sliderCaption.isEmpty()) {
                    auto* caption = new QLabel(field.sliderCaption, holder);
                    caption->setObjectName(field.id + "-outside");
                    caption->setVisible(false);
                    line->addWidget(caption, 1);
                    // 参考实现：ISO 超出灰度范围时隐藏滑杆、改显“范围外”，数值本身保留。
                    connect(edit, &QLineEdit::textChanged, this, [slider, caption](const QString& raw) {
                        double value = 0.0;
                        const double minimum = slider->property("rangeMin").toDouble();
                        const double maximum = slider->property("rangeMax").toDouble();
                        const bool known = ToNumber(raw, value);
                        const bool inside = !known || (value >= minimum && value <= maximum);
                        slider->setVisible(inside);
                        caption->setVisible(!inside);
                    });
                }
                line->addWidget(edit);
                column->addWidget(holder);
            }
            const bool integerText = field.isIntegerValue;
            connect(slider, &QSlider::valueChanged, this, [edit, slider, integerText](int position) {
                const double minimum = slider->property("rangeMin").toDouble();
                const double maximum = slider->property("rangeMax").toDouble();
                if (maximum <= minimum) return;
                const auto text = FormatFieldNumber(minimum + position / 10000.0 * (maximum - minimum), integerText);
                if (edit->text() == text) return;
                edit->setText(text);
            });
            out.inputs.append(slider);
            out.inputs.append(edit);
            out.text = edit;
            out.control = edit;
        } else if (field.type == "slice") {
            // 切片位置：标签已由通用分支添加，这里只放滑杆 + 位置值 + 层号。
            // 层数/间距/原点/方向余弦来自当前输入数据，由 UpdateSliceGeometry 填入。
            auto* holder = new QWidget(row);
            auto* line = new QHBoxLayout(holder);
            line->setContentsMargins(0, 0, 0, 0);
            line->setSpacing(6);
            auto* slider = new QSlider(Qt::Horizontal, holder);
            slider->setObjectName(field.id + "-slider");
            // 滑杆位置就是层号（1..N），与参考实现一致。
            slider->setRange(0, 1);
            auto* edit = new QLineEdit(holder);
            edit->setObjectName(field.id);
            edit->setText(field.text);
            edit->setPlaceholderText("未载入");
            auto* aux = new QLineEdit(holder);
            aux->setObjectName(field.id + "-aux");
            aux->setText(field.auxText);
            aux->setMaximumWidth(80);
            aux->setReadOnly(field.auxReadOnly);
            auto* suffix = new QLabel(holder);
            suffix->setObjectName(field.id + "-total");
            suffix->setText(field.auxSuffix);
            const int axis = field.axisIndex;
            if (axis >= 0 && axis < 3) m_sliceFieldIds[axis] = field.id;
            if (axis >= 0 && axis < 3) {
                connect(aux, &QLineEdit::textEdited, this, [this, axis] { m_sliceIndexEdited[axis] = true; });
                connect(edit, &QLineEdit::textEdited, this, [this, axis] { m_sliceIndexEdited[axis] = false; });
            }
            if (!field.auxReadOnly) {
                // 层号 1 基，世界位置 = 原点 + (层号-1)×间距×方向余弦。
                connect(aux, &QLineEdit::editingFinished, this, [this, axis, aux] {
                    if (m_building) return;
                    // 未真正改过层号（失焦/回车/联动回填）不重算，避免把显示值回写 Host。
                    if (!m_dirtyFields.contains(m_sliceFieldIds[qBound(0, axis, 2)])) return;
                    bool ok = false;
                    const int index = aux->text().trimmed().toInt(&ok);
                    if (ok) { SetSliceIndex(axis, index); return; }
                    const auto& state = m_sliceAxes[qBound(0, axis, 2)];
                    if (state.valid) aux->setText(QString::number(qBound(1, index, state.count)));
                });
                connect(edit, &QLineEdit::editingFinished, this, [this, axis, edit] {
                    if (m_building) return;
                    if (!m_dirtyFields.contains(m_sliceFieldIds[qBound(0, axis, 2)])) return;
                    SetSliceWorld(axis, edit->text());
                });
            }
            connect(slider, &QSlider::valueChanged, this, [this, axis](int index) {
                if (!m_building) {
                    m_userEdited.insert(m_sliceFieldIds[qBound(0, axis, 2)]);
                    m_sliceIndexEdited[qBound(0, axis, 2)] = true;
                    SetSliceIndex(axis, index);
                }
            });
            // 拖动结束后下发一次 Cursor；拖动过程中只做三处控件的互相投影。
            connect(slider, &QSlider::sliderReleased, this, [this, axis] {
                if (!m_building) DispatchSlice(axis);
            });
            line->addWidget(slider, 1);
            line->addWidget(edit);
            if (!field.auxLabel.isEmpty()) {
                auto* prefix = new QLabel(field.auxLabel, holder);
                prefix->setObjectName("prototypeUnit");
                line->addWidget(prefix);
            }
            line->addWidget(aux);
            line->addWidget(suffix);
            column->addWidget(holder);
            out.inputs.append(slider);
            out.inputs.append(edit);
            out.text = edit;
            out.aux = aux;
            out.suffix = suffix;
            out.control = holder;
        } else if (field.type == "slider") {
            // 仅滑杆（图册“检测阈值”行）：数值由同行输入框承担。
            if (!field.label.isEmpty()) {
                auto* label = new QLabel(field.label, row);
                label->setObjectName("prototypeFieldLabel");
                column->addWidget(label);
            }
            auto* slider = new QSlider(Qt::Horizontal, row);
            slider->setObjectName(field.id + "-slider");
            slider->setRange(0, 10000);
            double initial = 0.0;
            if (ToNumber(field.text, initial) && field.maximum > field.minimum) {
                const QSignalBlocker blocker(slider);
                slider->setValue(qBound(0, qRound((initial - field.minimum)
                    / (field.maximum - field.minimum) * 10000.0), 10000));
            }
            column->addWidget(slider);
            out.inputs.append(slider);
            out.control = slider;
        } else if (field.type == "button") {
            // 原型里的行内按钮是紧凑型，不额外占一条标签。
            auto* push = new QPushButton(field.label, row);
            push->setObjectName(field.id);
            push->setProperty("uiPrimary", field.primary);
            if (field.row == "roi-target-row") {
                // 目标行横排时按钮不能被 QHBoxLayout 压到只剩一个字（“派”）。
                push->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
                push->setMinimumWidth(push->fontMetrics().horizontalAdvance(field.label) + 20);
            }
            if (field.block) {
                // 图册的报告“导出报告”紧跟文件名并铺满分组宽度，下面留空。
                column->addWidget(push);
            } else {
                push->setMaximumWidth(180);
                column->addWidget(push, 0, field.alignLeft ? Qt::AlignLeft : Qt::AlignRight);
            }
            if (field.id == "roi-target-edit") m_roiTargetEdit = push;
            if (field.id == "roi-target-derive") m_roiTargetDerive = push;
            out.button = push;
            out.control = push;
        } else {
            auto* edit = new QLineEdit(row);
            edit->setObjectName(field.id);
            edit->setText(field.text);
            edit->setPlaceholderText(field.placeholder);
            // 显示值与协议值分离：零件目标显示中文状态，协议仍提交固定哨兵。
            if (!field.protocolValue.isEmpty()) edit->setProperty("protocolValue", field.protocolValue);
            if (field.widthHint > 0) {
                edit->setMaximumWidth(field.widthHint);
                column->addWidget(edit, 0, Qt::AlignLeft);
            } else {
                column->addWidget(edit);
            }
            out.text = edit;
            out.control = edit;
            if (field.sliderBelow) {
                // 参考实现的窗宽/窗位：数值框下再给一条同源滑杆，两侧互相投影。
                auto* slider = new QSlider(Qt::Horizontal, row);
                slider->setObjectName(field.id + "-slider");
                slider->setRange(0, 10000);
                slider->setProperty("rangeMin", field.minimum);
                slider->setProperty("rangeMax", field.maximum);
                double initial = 0.0;
                if (ToNumber(field.text, initial) && field.maximum > field.minimum) {
                    const QSignalBlocker blocker(slider);
                    slider->setValue(qBound(0, qRound((initial - field.minimum)
                        / (field.maximum - field.minimum) * 10000.0), 10000));
                }
                column->addWidget(slider);
                out.inputs.append(slider);
                const bool integerText = field.isIntegerValue;
                connect(slider, &QSlider::valueChanged, this, [edit, slider, integerText](int position) {
                    const double minimum = slider->property("rangeMin").toDouble();
                    const double maximum = slider->property("rangeMax").toDouble();
                    if (maximum <= minimum) return;
                    const auto text = FormatFieldNumber(minimum + position / 10000.0 * (maximum - minimum), integerText);
                    if (edit->text() == text) return;
                    edit->setText(text);
                });
            }
        }
    }
    if (field.disabled) {
        if (out.control) out.control->setEnabled(false);
        row->setToolTip(DisabledText(field));
    }
    m_values.insert(field.id, FieldValue(field, out));
    ConnectField(field, out);
    layout->addWidget(row);
    // 内部状态字段保留控件与提交链，但不占页面版面。
    if (field.hidden) row->hide();
}
void PrototypePage::AddSeedRow(const QString& fieldId, QWidget* body, QLineEdit* hidden, bool split,
    const QStringList& values)
{
    if (!body) return;
    auto* row = new QWidget(body);
    row->setObjectName("seedRow");
    auto* column = new QVBoxLayout(row);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(2);
    auto* head = new QWidget(row);
    auto* line = new QHBoxLayout(head);
    line->setContentsMargins(0, 0, 0, 0);
    auto* title = new QLabel(head);
    title->setObjectName("seedTitle");
    line->addWidget(title, 1);
    auto* remove = new QToolButton(head);
    remove->setText("移除");
    remove->setProperty("uiCompact", true);
    line->addWidget(remove);
    auto* axes = new QWidget(row);
    auto* grid = new QGridLayout(axes);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(4);
    const QStringList names{"X", "Y", "Z"};
    for (int index = 0; index < names.size(); ++index) {
        auto* axis = new QLabel(names[index], axes);
        axis->setObjectName("prototypeUnit");
        auto* edit = new QLineEdit(axes);
        edit->setObjectName(QString(index == 0 ? "x" : index == 1 ? "y" : "z"));
        edit->setText(values.value(index));
        connect(edit, &QLineEdit::textEdited, this, [this, fieldId] { m_userEdited.insert(fieldId); });
        grid->addWidget(axis, 0, index);
        grid->addWidget(edit, 1, index);
        connect(edit, &QLineEdit::textChanged, this, [this, fieldId] { SyncSeedRows(fieldId); });
    }
    column->addWidget(head);
    column->addWidget(axes);
    if (split) {
        auto* targetRow = new QWidget(row);
        auto* targetLayout = new QVBoxLayout(targetRow);
        targetLayout->setContentsMargins(0, 0, 0, 0);
        targetLayout->setSpacing(2);
        auto* targetLabel = new QLabel("子对象序号", targetRow);
        auto* target = new QLineEdit(targetRow);
        target->setObjectName("target");
        target->setText(values.value(3));
        connect(target, &QLineEdit::textEdited, this, [this, fieldId] { m_userEdited.insert(fieldId); });
        targetLayout->addWidget(targetLabel);
        targetLayout->addWidget(target);
        column->addWidget(targetRow);
        connect(target, &QLineEdit::textChanged, this, [this, fieldId] { SyncSeedRows(fieldId); });
    }
    auto* layout = qobject_cast<QVBoxLayout*>(body->layout());
    if (layout) layout->addWidget(row);
    connect(remove, &QToolButton::clicked, this, [this, fieldId, row] {
        m_userEdited.insert(fieldId);
        row->setParent(nullptr);
        row->deleteLater();
        SyncSeedRows(fieldId);
    });
    SyncSeedRows(fieldId);
}
void PrototypePage::SyncSingleSeedRow(const QString& fieldId)
{
    auto* widgets = FindFieldWidgets(fieldId);
    if (!widgets || !widgets->text) return;
    const auto tokens = widgets->text->text().split(QRegularExpression("[,;\\s]+"), Qt::SkipEmptyParts);
    for (int axis = 0; axis < 3; ++axis) {
        auto* cell = findChild<QLineEdit*>(QStringLiteral("%1-%2").arg(fieldId).arg(axis));
        if (!cell || cell->hasFocus()) continue;
        const QSignalBlocker blocker(cell);
        cell->setText(tokens.value(axis));
    }
}
void PrototypePage::SyncSeedRows(const QString& fieldId)
{
    FieldWidgets* widgets = nullptr;
    bool split = false;
    for (auto& candidate : m_fields)
        if (candidate.fieldId == fieldId) { widgets = &candidate; break; }
    if (!widgets || !widgets->seedBody || !widgets->text) return;
    for (const auto& group : m_spec.groups)
        for (const auto& field : group.fields)
            if (field.id == fieldId) split = field.text == "split";
    QStringList rows;
    int index = 0;
    for (auto* row : widgets->seedBody->findChildren<QWidget*>("seedRow")) {
        if (auto* title = row->findChild<QLabel*>("seedTitle"))
            title->setText(QString("种子 %1").arg(++index));
        const auto value = SeedRowValue(row, split);
        if (value.contains(",,,") || value.endsWith(',') || value.startsWith(',')) continue;
        bool complete = true;
        for (const auto& part : value.split(',')) if (part.trimmed().isEmpty()) complete = false;
        if (complete && !value.isEmpty()) rows.append(value);
    }
    widgets->text->setText(rows.join(';'));
    m_values.insert(fieldId, rows.join(';'));
}
bool PrototypePage::SetSeedRows(const QString& fieldId, const QString& text)
{
    FieldWidgets* widgets = nullptr;
    bool split = false;
    bool singleRow = false;
    for (auto& candidate : m_fields)
        if (candidate.fieldId == fieldId) { widgets = &candidate; break; }
    if (!widgets) return false;
    for (const auto& group : m_spec.groups)
        for (const auto& field : group.fields)
            if (field.id == fieldId) {
                split = field.text == "split";
                singleRow = field.singleRow;
            }
    if (singleRow) {
        // 单点种子：只保留第一组 X/Y/Z，隐藏文本仍是 Collect(points3) 的规范来源。
        const auto tokens = text.split(QRegularExpression("[,\\s;]+"), Qt::SkipEmptyParts);
        const auto normalized = tokens.mid(0, 3).join(',');
        if (!widgets->text) return false;
        {
            const QSignalBlocker blocker(widgets->text);
            widgets->text->setText(normalized);
        }
        SyncSingleSeedRow(fieldId);
        m_values.insert(fieldId, normalized);
        return true;
    }
    if (!widgets->seedBody) return false;
    // 清空现有行并重建；证据钩子与手工“添加种子”共用同一行结构。
    const auto rows = widgets->seedBody->findChildren<QWidget*>("seedRow");
    for (auto* row : rows) { row->setParent(nullptr); row->deleteLater(); }
    const auto segments = text.split(';', Qt::SkipEmptyParts);
    for (const auto& segment : segments) {
        const auto tokens = segment.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts);
        AddSeedRow(fieldId, widgets->seedBody, widgets->text, split, tokens);
    }
    if (segments.isEmpty()) AddSeedRow(fieldId, widgets->seedBody, widgets->text, split);
    SyncSeedRows(fieldId);
    return true;
}
QJsonValue PrototypePage::FieldValue(const ProtoField& field, const FieldWidgets& widgets) const
{
    if (field.type == "check") return widgets.check ? widgets.check->isChecked() : QJsonValue(field.text == "true");
    if (field.type == "partselect") {
        if (!widgets.combo) return QJsonValue();
        const auto binding = widgets.combo->currentData().toJsonObject();
        return binding.isEmpty() ? QJsonValue() : QJsonValue(binding);
    }
    if (field.type == "multiparts") {
        QJsonArray refs;
        if (widgets.listBody)
            for (auto* check : widgets.listBody->findChildren<QCheckBox*>())
                if (check->isChecked()) {
                    const auto binding = check->property("partBinding").toJsonObject();
                    if (!binding.isEmpty()) refs.append(binding);
                }
        return refs;
    }
    if (field.type == "combo")
        return widgets.combo ? QJsonValue(widgets.combo->currentData().toString()) : QJsonValue();
    if (field.type == "reference" || field.type == "file") {
        if (!widgets.text) return QJsonValue(field.text);
        const auto ref = widgets.text->property("refId").toString();
        return ref.isEmpty() ? QJsonValue(widgets.text->text().trimmed()) : QJsonValue(ref);
    }    if (field.type == "modes") {
        if (!widgets.modes) return QJsonValue(field.text);
        // 可取消字段：全部未选时返回空值/中性值，不再回退默认项。
        if (field.cancellable) {
            if (auto* button = GetCheckedModeButton(widgets.modes))
                if (button->isEnabled()) return button->property("fieldValue").toString();
            return QJsonValue(field.emptyValue);
        }
        // 禁用选项不可作为实际值下发；若被程序置为选中，退回声明默认值（导入页即小端）。
        if (auto* button = GetCheckedModeButton(widgets.modes))
            if (button->isEnabled()) return button->property("fieldValue").toString();
        return QJsonValue(field.text);
    }
    if (field.type == "vector") {
        QJsonArray array;
        for (auto* edit : widgets.vector) {
            double value = 0.0;
            if (!ToNumber(edit->text(), value)) return QJsonValue();
            array.append(value);
        }
        return array;
    }
    if (field.type == "matrix") {
        if (!widgets.matrix) return QJsonValue(field.text);
        QJsonArray array;
        for (const auto& line : widgets.matrix->toPlainText().split('\n', Qt::SkipEmptyParts))
            for (const auto& token : SplitNumbers(line)) {
                double value = 0.0;
                if (!ToNumber(token, value)) return QJsonValue();
                array.append(value);
            }
        return array;
    }
    if (field.type == "heading") return QJsonValue();
    if (field.type == "label") return widgets.label ? QJsonValue(widgets.label->text()) : QJsonValue(field.text);
    if (field.type == "button") return QJsonValue();
    if (widgets.text) {
        // 中文显示状态（如“未选择/零件名”）对应固定协议哨兵；用户改写字面后按输入提交。
        const auto protocol = widgets.text->property("protocolValue").toString();
        if (!protocol.isEmpty()) return protocol;
        // 自动写入的显示值可能只有 5/6 位有效数字；Part ISO 与 Gap 峰估均值/默认阈值共用
        // fullNumericValue：仅当文本仍是本 helper 写入的自动文本且用户未编辑时采信。
        static const QHash<QString, QString PrototypePage::*> autoTextFields{
            {QStringLiteral("part-threshold"), &PrototypePage::m_partAutoIsoText},
            {QStringLiteral("wall-threshold"), &PrototypePage::m_wallAutoThresholdText},
            {QStringLiteral("gap-background"), &PrototypePage::m_gapAutoBackgroundText},
            {QStringLiteral("gap-material"), &PrototypePage::m_gapAutoMaterialText},
            {QStringLiteral("gap-ratio"), &PrototypePage::m_gapAutoRatioText},
            {QStringLiteral("gap-absolute"), &PrototypePage::m_gapAutoAbsoluteText}};
        const auto autoField = autoTextFields.constFind(field.id);
        if (autoField != autoTextFields.cend() && widgets.text->text() == this->*(autoField.value())
            && !m_userEdited.contains(field.id) && !m_dirtyFields.contains(field.id)) {
            const auto full = widgets.text->property("fullNumericValue");
            bool ok = false;
            const double value = full.toDouble(&ok);
            if (ok && std::isfinite(value)) return QJsonValue(value);
        }
        return widgets.text->text().trimmed();
    }
    return QJsonValue(field.text);
}
void PrototypePage::SetFieldValue(const ProtoField& field, FieldWidgets& widgets, const QJsonValue& value)
{
    if (field.type == "check") { if (widgets.check) widgets.check->setChecked(value.toBool()); return; }
    if (field.type == "combo") {
        if (!widgets.combo) return;
        const auto index = widgets.combo->findData(value.toString());
        widgets.combo->setCurrentIndex(index >= 0 ? index : 0);
        return;
    }
    if (field.type == "reference") {
        if (!widgets.text) return;
        const auto ref = value.isString() ? value.toString() : value.toVariant().toString();
        widgets.text->setText(ReferenceDisplayName(field.id, ref));
        widgets.text->setProperty("refId", ref);
        SetReferenceState(field.id, ref.isEmpty() ? QStringLiteral("未选择") : QStringLiteral("已选"));
        return;
    }
    if (field.type == "modes") {
        if (!widgets.modes) return;
        if (field.cancellable) {
            const auto target = value.isNull() || value.isUndefined() ? field.emptyValue : value.toString();
            if (target.isEmpty()) {
                const QSignalBlocker blocker(widgets.modes);
                for (auto* button : widgets.modes->buttons()) button->setChecked(false);
                return;
            }
            for (auto* button : widgets.modes->buttons()) {
                if (button->property("fieldValue").toString() != target) continue;
                if (!button->isEnabled()) return;
                const QSignalBlocker blocker(widgets.modes);
                for (auto* other : widgets.modes->buttons())
                    if (other != button && other->isChecked()) other->setChecked(false);
                button->setChecked(true);
                return;
            }
            return;
        }
        // 联动/回填不能把禁用选项置为选中；匹配到禁用值时不改变当前选择。
        for (auto* button : widgets.modes->buttons()) {
            const auto option = button->property("fieldValue").toString();
            if (option != value.toString()) continue;
            if (button->isEnabled()) button->setChecked(true);
            return;
        }
        return;
    }
    if (field.type == "vector") {
        const auto values = value.toArray();
        const bool exactSliceCenter=field.id=="roi-center" && m_roiDraftGeometry.value("isSliceEllipse").toBool();
        for (int index = 0; index < widgets.vector.size(); ++index) {
            const auto component=values.at(index);
            const auto textValue=component.isDouble()
                ? (exactSliceCenter?FormatExactNumber(component.toDouble()):FormatFieldNumber(component.toDouble(),field.isIntegerValue))
                : component.toString();
            widgets.vector[index]->setText(textValue);
            // 固定 384 面板：向量输入不按文本最小宽撑开；完整值放 tooltip。
            const auto text = widgets.vector[index]->text();
            widgets.vector[index]->setMinimumWidth(0);
            widgets.vector[index]->setToolTip(text);
        }
        return;
    }
    if (field.type == "matrix") {
        if (!widgets.matrix) return;
        if (widgets.matrixState) {
            // 折叠矩阵：数组是完整精度来源，摘要/16 格/规范文本一起重投影。
            widgets.matrixState->values.clear();
            for (const auto& element : value.toArray())
                if (element.isDouble()) widgets.matrixState->values.append(element.toDouble());
            SyncMatrixFromValues(field, widgets);
            return;
        }
        QStringList rows, current;
        const auto values = value.toArray();
        // 4×4 姿态矩阵每行 4 项，3×3 方向矩阵每行 3 项；轮廓点对每行 2 项。
        const int perRow = field.bindKind == QLatin1String("contour") ? 2 : (values.size() == 16 ? 4 : 3);
        for (int index = 0; index < values.size(); ++index) {
            current.append(FormatFieldNumber(values[index].toDouble(), field.isIntegerValue));
            if ((index + 1) % perRow == 0 || index + 1 == values.size()) {
                rows.append(current.join(' '));
                current.clear();
            }
        }
        // 程序化回填不得触发 textChanged 提交，避免把显示精度写回 Host。
        const QSignalBlocker blocker(widgets.matrix);
        widgets.matrix->setPlainText(rows.join('\n'));
        return;
    }
    if (widgets.text) {
        // 统一按字段格式回填：普通数值固定 5 位小数，整数类控件保留整数。
        if (value.isDouble()) widgets.text->setText(FormatFieldNumber(value.toDouble(), field.isIntegerValue));
        else widgets.text->setText(value.isString() ? value.toString() : value.toVariant().toString());
        // Part ISO / Gap 均值走 Host/草稿回填时清除自动值的完整属性与自动记录，
        // 避免旧精度/旧自动文本被复用；自动值只由各自的 helper 直接 setText 写入。
        if (field.id == QLatin1String("part-threshold")) {
            widgets.text->setProperty("fullNumericValue", QVariant());
            m_partAutoIsoText.clear();
        } else if (field.id == QLatin1String("wall-threshold")) {
            // 面板草稿/回填与上次自动写入的完整值一致时保留自动记录，避免一次
            // Start 后的回填把默认值固化成“宿主值”而不再跟随测厚表面切换。
            bool ok = false;
            const double autoValue = widgets.text->property("fullNumericValue").toDouble(&ok);
            const bool keepAuto = ok && std::isfinite(autoValue)
                && !m_wallAutoThresholdText.isEmpty() && value.isDouble()
                && value.toDouble() == autoValue;
            if (!keepAuto) {
                widgets.text->setProperty("fullNumericValue", QVariant());
                m_wallAutoThresholdText.clear();
            }
        } else if (field.id == QLatin1String("gap-background")
            || field.id == QLatin1String("gap-material")) {
            ClearGapAutoMeanTracking(field.id);
        } else if (field.id == QLatin1String("gap-ratio")) {
            widgets.text->setProperty("fullNumericValue", QVariant());
            m_gapAutoRatioText.clear();
        } else if (field.id == QLatin1String("gap-absolute")) {
            widgets.text->setProperty("fullNumericValue", QVariant());
            m_gapAutoAbsoluteText.clear();
        }
        widgets.text->setMinimumWidth(qMin(180, widgets.text->fontMetrics().horizontalAdvance(widgets.text->text()) + 20));
        widgets.text->setToolTip(widgets.text->text());
    }
}
void PrototypePage::SetModesValueIgnoringEnabled(const ProtoField& field, FieldWidgets& widgets, const QJsonValue& value)
{
    // 仅 surface-source/surface-components 使用；历史 Seeded 仅只读显示 checked，
    // 不调用 setEnabled，用户 L3-3 未裁决前不能手工选择 Seeded。
    if (!widgets.modes) return;
    const auto target = (value.isNull() || value.isUndefined()) ? field.emptyValue : value.toString();
    if (!target.isEmpty()) {
        bool found = false;
        for (auto* button : widgets.modes->buttons())
            if (button->property("fieldValue").toString() == target) { found = true; break; }
        if (!found) return;
    }
    const QSignalBlocker groupBlocker(widgets.modes);
    for (auto* button : widgets.modes->buttons()) {
        const QSignalBlocker buttonBlocker(button);
        button->setChecked(!target.isEmpty() && button->property("fieldValue").toString() == target);
    }
}
void PrototypePage::CommitField(const ProtoField& field, const FieldWidgets& widgets,
    std::optional<double> exactValue)
{
    if (m_building) return;
    // 失焦/回车/联动刷新等“文本没变”的提交不得把 5 位小数显示解析后回发；
    // 只有用户真正编辑或滑杆/层号动作才提交。
    const bool choiceField = field.type == "combo" || field.type == "modes"
        || field.type == "partselect" || field.type == "check" || field.type == "matrix";
    const bool dirty = m_dirtyFields.contains(field.id);
    if (!choiceField && !dirty && !exactValue) return;
    // 切片模型值恒由层号与几何换算，不采信显示文本。
    if (field.type == "slice" && field.axisIndex >= 0 && field.axisIndex < 3 && widgets.aux) {
        const auto& state = m_sliceAxes[field.axisIndex];
        if (state.valid) {
            const int index = qBound(1, widgets.aux->text().toInt(), state.count);
            exactValue = state.origin + (index - 1) * state.spacing * state.cosine;
        }
    }
    const bool exact = exactValue.has_value();
    QJsonValue value;
    if (exact) value = QJsonValue(*exactValue);
    else value = FieldValue(field, widgets);
    // 数值字段：把用户输入文本解析成完整精度 double 存入 m_values，不是 5 位显示值。
    if (!exact && value.isString() && (field.type == "range" || field.type == "text")) {
        double parsed = 0.0;
        if (ToNumber(value.toString(), parsed)) value = QJsonValue(parsed);
    }
    m_dirtyFields.remove(field.id);
    // 档位切换是用户显式意图：有草稿时先安全撤销，Cancel 成功后才落新档；
    // Cancel 失败保留旧档与草稿，绝不因为“档位按钮已点”而静默丢输入。
    if (m_spec.id == QLatin1String("roi") && field.id == QLatin1String("roi-tier")) {
        const auto previousTier = m_values.value(field.id).toString(QStringLiteral("basic"));
        const auto targetTier = value.toString();
        if (targetTier == previousTier) return;
        if (m_roiTierSwitchPending) {
            SyncRoiModeFieldButton(field.id, previousTier);
            return;
        }
        if (NeedsRoiDraftCancel()) {
            RequestRoiTierSwitch(targetTier);
            return;
        }
        // 无草稿切档直接落档，不能走后续 m_userEdited.insert("roi-tier")——
        // 那会把档位按钮记成“用户编辑”，让 HasRoiDraft() 误判幽灵草稿。
        ApplyRoiTierSelection(targetTier);
        SetStatus(QString(), false);
        return;
    }
    // 同一滑杆值的去抖/释放重复提交不重复发 Host。
    const auto current = m_values.value(field.id);
    if (!choiceField && !dirty && exact && current.isDouble() && value == current) return;
    // roi-task 是任务导航键，不是用户编辑的参数；不能让它触发 HasRoiDraft() 幽灵草稿。
    const bool roiNavField = m_spec.id == QLatin1String("roi")
        && field.id == QLatin1String("roi-task");
    if (!roiNavField && value != m_values.value(field.id)) m_userEdited.insert(field.id);
    const bool roiModeField = m_spec.id == "roi" && (field.id == "roi-shape" || field.id == "roi-tool");
    // 编辑既有 ROI 不允许把形状置空：取消勾选恢复目标形状并提示，保存修改仍可用。
    if (roiModeField && field.id == "roi-shape" && m_values.value("roi-task").toString("create") == "edit"
        && value.toString().isEmpty()) {
        const auto original = CurrentRoiObjectShape();
        for (auto& widgets : m_fields) {
            if (widgets.fieldId != "roi-shape" || !widgets.modes) continue;
            const QSignalBlocker blocker(widgets.modes);
            for (auto* button : widgets.modes->buttons())
                button->setChecked(button->property("fieldValue").toString() == original);
            break;
        }
        m_roiModeCleared.remove("roi-shape");
        m_values.insert("roi-shape", original);
        SetStatus("编辑既有 ROI 时形状不能为空，已恢复原形状。", true);
        UpdateConditions();
        UpdateFooterState();
        return;
    }
    // 切换形状或工具前结束当前工具并取消草稿，避免旧草稿留到新选择。
    if (roiModeField && value != m_values.value(field.id)) CancelRoiDraftForModeSwitch();
    if (m_spec.id == "roi" && field.id == "roi-op-family" && !value.toString().isEmpty()) {
        if (!LeaveRoiEditForModeSwitch()) {
            const bool hasHostDraft = m_panel && m_panel->GetObservedState().value("hasDraft").toBool();
            if (m_roiDraftOpen || m_roiShapePending || m_roiToolDraft || !m_roiTool.isEmpty()
                || m_roiOperationPending || hasHostDraft)
                CancelRoiDraftForModeSwitch();
            ClearRoiPageDraftState();
        }
        ClearRoiOperationSelection();
        for (const auto* modeField : {"roi-shape", "roi-tool"}) {
            m_values.insert(modeField, QString());
            SyncRoiModeFieldButton(modeField, QString());
        }
        SyncRoiModeFieldButton(field.id, value.toString());
    }
    m_values.insert(field.id, value);
    if (m_spec.id == "artifact" && field.id == "artifact-axis") RefreshDataDefaults();
    // 壁厚数据源/测厚表面变化后，阈值默认值跟随新选择（用户手改/脏输入保留）。
    // 与 SetFieldText 相同：先把新选择写入 Start 草稿，避免阈值自动写入触发的
    // Reload 用旧 source/mesh 回洗本次选择。
    if (m_spec.id == "wall" && (field.id == "wall-source" || field.id == "wall-mesh")) {
        if (m_panel) {
            try {
                m_panel->SetParameterPatch(QStringLiteral("Start"), {{field.bindPath, value}});
            } catch (const std::exception&) {
            }
        }
        ApplyWallDefaultThreshold();
    }
    if (m_spec.id == "import") {
        // 切换导入方式只改可见文案与可选路径；RAW 的参数、校验与下发链保持不变。
        if (field.id == "import-mode") UpdateImportModeUi();
        // 手工输入 TIFF 文件夹路径后同样按首张/序列自动填尺寸。
        if (field.id == "import-file" && m_values.value("import-mode").toString() == "TiffFolder"
            && !value.toString().trimmed().isEmpty())
            ApplyTiffSeriesSelection(value.toString().trimmed());
    }
    UpdateConditions();
    UpdateFooterState();
    if (m_spec.id == "pose") { UpdatePoseScalarRange(); UpdatePosePreview(); }
    // 切到孔隙结果页时补一次目录读取（Refresh 内按签名去重）。
    if (m_spec.id == "gap" && field.id == "gap-tabs")
        QTimer::singleShot(0, this, [this] { if (m_panel) m_panel->Observe(); Refresh(); });
    // 零件页切换页签后重新观察并读取目录/目标，避免使用切页前的旧状态。
    if (m_spec.id == "part" && field.id == "part-tabs")
        QTimer::singleShot(0, this, [this] { if (m_panel) m_panel->Observe(); Refresh(); });
    if (m_spec.id == "crop") {
        // 几何参数变化都影响预览；crop-region 只影响正式 BuildResult，不重建预览。
        static const QStringList previewFields{"crop-shape", "crop-keep", "crop-center", "crop-size",
            "crop-radius", "crop-height", "crop-angles", "crop-normal", "crop-axis"};
        if (previewFields.contains(field.id)) {
            const bool modeField = field.id == "crop-shape" || field.id == "crop-keep";
            if (!CropInputsReady()) {
                // 取消勾选 = 中性态：结束工具并清理本次未确认预览，已确认结果保留。
                if (m_cropEntered || m_cropDraft || m_cropPreviewing) CancelCropPreview();
                else InvalidateCropStage();
            } else {
                // 只有真实字段提交重新建立编辑意图。形状切换只下线旧工具。
                m_cropEntered = true;
                InvalidateCropStage();
                if (modeField && m_panel) {
                    try { m_panel->SendAction("Exit", {{"keepPageIntent",true}}); } catch (const std::exception&) {}
                }
                ScheduleCropPreview();
                UpdateFooterState();
            }
        }
        // 盒形 3×3 表与非盒形向量共用同一组规范字段；切换形状后重新投影一次。
        if (field.id == "crop-shape") {
            RefreshCropGrid();
            RefreshCropProjection();
        } else if (field.id == "crop-center" || field.id == "crop-size"
            || field.id == "crop-angles") {
            RefreshCropGrid();
        }
    }
    // 零件编辑参数变化后候选失效，应用修改重新置灰。
    if (m_spec.id == "part" && m_partPreviewReady) {
        m_partPreviewReady = false;
        UpdateFooterState();
    }
    // 图册要求控件可切换但后端尚未提供对应能力时，明确说明而不是静默吞掉。
    if (field.bindKind == "unsupported" && !field.disabledReason.isEmpty()) SetStatus(field.disabledReason, true);
    if (m_spec.id == "surface") SyncSurfaceParametersToPanel();
    // 更新目标未选时不得把 outputMode=UpdateTarget 写进已打开的 CreateNew 草稿：
    // Host 会以 MissingInput 拒绝整条 SetDraft，并把后续合法提交锁在拒绝名单里。
    const bool roiOutputTargetMissing = m_spec.id == "roi" && field.id == "roi-output-mode"
        && value.toString() == QLatin1String("UpdateTarget")
        && RoiFieldRef("roi-edit-target").isEmpty() && m_selectedRoiRef.isEmpty();
    if (m_spec.id == "roi" && field.bindAction == "SetDraft" && m_roiDraftOpen
        && !roiOutputTargetMissing)
        ApplyRoiDraftField(field);
    else if (field.applyOnChange) ApplyField(field, true);
    // ROI 编辑/运算：切页签清理草稿，选目标后建立后端编辑会话，参数变化同步表达式。
    if (m_spec.id == "roi") {
        if (field.id == "roi-tier") {
            // Qt 合并本工作台配置的延迟写入。
            RoiTierSettings().setValue("roi/tier", m_values.value(field.id).toString());
        }
        if (field.id == "roi-output-mode") {
            m_roiOutputExplicit = true;
            if (value.toString() == QLatin1String("UpdateTarget")) {
                QString target = RoiFieldRef("roi-edit-target");
                if (target.isEmpty()) target = m_selectedRoiRef;
                if (target.isEmpty()) {
                    // 保留用户的“更新已有”选择并按需展开目标行；确认由页脚禁用，
                    // 不再静默回退 CreateNew，避免吞掉用户意图。
                    SetStatus(QStringLiteral("请选择目标 ROI 后再确认更新。"), true);
                    UpdateFooterState();
                } else if (!m_roiEditActive) {
                    // 旧 CreateNew 草稿 Begin 时没有目标，Host 不会为它建立 m_updateTarget；
                    // 直接改草稿输出方式会以 MissingInput 拒绝全部 SetDraft。先结束旧草稿，
                    // 等 Host Cancel 完成回调后再按当前形状与目标重建：既不撞 hasDraft，
                    // 也不会因 m_roiDraftOpen/m_roiShapePending 未复位而让重建早退。
                    m_roiRejectedFields.clear();
                    SetStatus(QString(), false);
                    const bool hadDraft = m_roiDraftOpen || m_roiShapePending || m_roiToolPending
                        || m_panel->GetObservedState().value("hasDraft").toBool();
                    if (hadDraft) {
                        const bool hadTool = m_roiToolPending || m_roiToolDraft || !m_roiTool.isEmpty();
                        // 先推进表单代际：在途 Begin/Shape 回调不得再改本轮状态。
                        BeginRoiDraftIntent();
                        m_roiDraftOpen = false;
                        m_roiToolDraft = false;
                        m_roiShapePending = false;
                        m_roiDraftGeometry = {};
                        if (hadTool) {
                            m_roiTool.clear();
                            SyncRoiToolField();
                        }
                        const quint64 serial = m_roiFormSerial;
                        QPointer<PrototypePage> self(this);
                        try {
                            m_panel->SendAction(QStringLiteral("Cancel"), QJsonObject{},
                                [self, serial](const QString& status, const QJsonObject&) {
                                    if (!self || !self->IsRoiDraftIntentCurrent(serial)) return;
                                    if (status != QLatin1String("Succeeded")
                                        && status != QLatin1String("SucceededWithDisplayFailure")) return;
                                    self->StartRoiShapeDraft();
                                    self->UpdateFooterState();
                                });
                        } catch (const std::exception&) {
                            StartRoiShapeDraft();
                        }
                    } else {
                        StartRoiShapeDraft();
                    }
                    UpdateFooterState();
                }
            // 从“更新目标”切回“新建区域”：结束可能残留的编辑会话/目标，并复位被目标名
            // 污染的名称草稿（Begin 会把目标名写回 SetDraft），否则确认会落进旧编辑态，
            // 或按目标名（如 ROI_TMP）再建一个同名副本。用户显式输入的新名称不受影响。
            } else if (value.toString() == QLatin1String("CreateNew")) {
                LeaveRoiEditForModeSwitch();
                m_roiEditTarget.clear();
                ClearInheritedRoiEditName();
                // 切回新建同时清掉更新目标留下的拒绝字段与常驻错误横幅。
                m_roiRejectedFields.clear();
                SetStatus(QString(), false);
                // 新建表单不得沿用更新目标/上次保存留下的名称：未由用户显式输入的名称
                // 一律回到默认值，再由自动命名按当前创建模式接管（显式输入的名保留）。
                if (!m_userEdited.contains(QStringLiteral("roi-name"))
                    && !m_dirtyFields.contains(QStringLiteral("roi-name")))
                    SetRoiDraftNameText(QStringLiteral("区域"));
                AssignRoiCreationName(CurrentRoiCreationModeLabel());
                // 已有草稿时提交走 __draftOnly，元信息取面板 SetDraft 表单；
                // 同步干净名称与输出方式，避免把更新目标名/更新意图写进随后的新建提交。
                if (m_roiDraftOpen && m_panel)
                    m_panel->SetParameterPatch(QStringLiteral("SetDraft"),
                        QJsonObject{{QStringLiteral("name"), RoiDraftNameText()},
                            {QStringLiteral("outputMode"), QStringLiteral("CreateNew")}});
            }
        }
        if (field.id == "roi-shape" || field.id == "roi-tool") {
            // 记录用户取消状态：归一化期间不得自动勾回。
            const bool cleared = value.toString().isEmpty() || value.toString() == field.emptyValue;
            if (cleared) m_roiModeCleared.insert(field.id);
            else m_roiModeCleared.remove(field.id);
        }
        if (field.id == "roi-task") {
            ClearRoiSurfaceEntry();
            const auto task = m_values.value(field.id).toString();
            ResetImplicitRoiOutputMode();
            if (task == "create" || task == "edit") ClearRoiOperationSelection();
            ResetRoiSession();
            if (task == "edit") QueueRoiSync();
            // 入口清掉后 surface 字段依赖 when 条件重算；CommitField 的统一 UpdateConditions 发生在该分支之前。
            UpdateConditions();
        } else if (field.id == "roi-edit-target") {
            QueueRoiSync();
        } else if (field.id == "roi-family" || field.id == "roi-op-family"
            || field.id == "roi-set-operation"
            || field.id == "roi-operand-a" || field.id == "roi-operand-b"
            || field.id == "roi-expression") {
            SyncRoiExpression();
        } else if (field.id == "roi-shape") {
            StartRoiShapeDraft();
        } else if (field.id == "roi-tool") {
            SetRoiTool(m_values.value(field.id).toString());
        } else if (field.id == "roi-brush-radius" || field.id == "roi-brush-erase") {
            if (m_roiTool == "DrawBrush2D" || m_roiTool == "DrawBrush3D")
                ApplyRoiBrushParameters();
        }
    }
}
void PrototypePage::ConnectField(const ProtoField& field, FieldWidgets& widgets)
{
    // textEdited 只由用户输入产生，未失焦的手动输入也应跨数据切换保留。
    const auto edited = [this, id = field.id] {
        if (m_building) return;
        // 用户改写有效参数后，上一条校验/条件报错已不代表当前输入，立即收起，避免占屏。
        if (m_status && m_status->isVisible()
            && m_status->property("feedbackTone").toString() == QStringLiteral("error"))
            SetStatus(QString(), false);
        m_cropDisplayProblem.clear();
        if (m_spec.id=="crop" && (id=="crop-center" || id=="crop-size" || id=="crop-radius"
            || id=="crop-height" || id=="crop-angles" || id=="crop-normal" || id=="crop-axis"))
            InvalidateCropStage();
        // Gap 均值被用户改写后，旧的自动完整值/自动文本不得再参与提交。
        if (id == QLatin1String("gap-background") || id == QLatin1String("gap-material"))
            ClearGapAutoMeanTracking(id);
        m_userEdited.insert(id);
        // 只有用户真正改写过的字段才允许提交；联动回填不进入此集合。
        m_dirtyFields.insert(id);
    };
    if (widgets.text) connect(widgets.text, &QLineEdit::textEdited, this, edited);
    // ROI 半径：合法输入后立即清除本地“有限正数”错误，避免文案串到下一次合法状态。
    if (field.id == QLatin1String("roi-radius") && widgets.text) {
        const auto clearRadiusStatus = [this, edit = widgets.text] {
            double value = 0.0;
            if (ToNumber(edit->text(), value) && value > 0.0)
                ClearRoiRadiusStatus();
        };
        connect(widgets.text, &QLineEdit::textEdited, this,
            [clearRadiusStatus](const QString&) { clearRadiusStatus(); });
        connect(widgets.text, &QLineEdit::editingFinished, this, clearRadiusStatus);
    }
    // 数值/文本完整显示：普通字段宽度随内容增长并封顶；只读引用/横排字段不按文本
    // 撑最小宽（固定 384 内必须可收缩），完整值只放 tooltip。
    if (widgets.text) connect(widgets.text, &QLineEdit::textChanged, this,
        [edit = widgets.text, noMinWidth = field.readOnly || field.inlineLabel](const QString& text) {
            edit->setMinimumWidth(noMinWidth ? 0
                : qMin(240, edit->fontMetrics().horizontalAdvance(text) + 20));
            edit->setToolTip(text);
        });
    if (widgets.text && (field.id == "volume-min" || field.id == "volume-max" || field.id == "volume-labels"))
        connect(widgets.text, &QLineEdit::textChanged, this, [this] { if (!m_building) UpdateFooterState(); });
    if (widgets.aux) connect(widgets.aux, &QLineEdit::textEdited, this, edited);
    for (auto* edit : widgets.vector) connect(edit, &QLineEdit::textEdited, this, edited);
    // 统一写路径：文本/滑杆/层号都汇到 CommitField，这里只做信号适配。
    const auto commit = [this, field, widgets] { CommitField(field, widgets, std::nullopt); };
    if (field.type == "check" && widgets.check) {
        connect(widgets.check, &QCheckBox::toggled, this, [this, field, commit](bool checked) {
            if (m_building) return;
            m_userEdited.insert(field.id);
            m_values.insert(field.id, checked);
            if (field.bindKind == "viewVisible" && onViewVisible) onViewVisible(field.bindConstant.toString(), checked);
            else if (field.bindKind == "sliceVisible" && onSliceViewsVisible) onSliceViewsVisible(checked);
            else if (field.bindKind == "grayImageVisible") {
                // 2D“显示切片”与“切片灰度图像”共用同一 Host 灰度状态：
                // 先镜像同 bindKind 的复选框（阻断信号，避免二次下发），再只发一次请求。
                for (auto& other : m_fields) {
                    if (other.fieldId == field.id || other.bindKind != "grayImageVisible"
                        || !other.check) continue;
                    const QSignalBlocker blocker(other.check);
                    other.check->setChecked(checked);
                    m_values.insert(other.fieldId, checked);
                    m_userEdited.insert(other.fieldId);
                }
                if (onGrayImageVisible) onGrayImageVisible(checked);
            }
            else if (field.bindKind == "contentVisible" && onContentVisible) onContentVisible(checked);
            else if (field.bindKind == "surface3DVisible" && onSurface3DVisible) onSurface3DVisible(checked);
            else if (field.bindKind == "surfaceSliceVisible" && onSurfaceSliceVisible) onSurfaceSliceVisible(checked);
            else if (field.bindKind == "viewAxes") SendViewSet({{"viewId", "primary-3d"}, {"axes", checked}});
            else if (field.bindKind == "sliceAxes") SendSliceAxes(checked);
            else if (field.bindKind == "boolAction" && !field.bindAction.isEmpty())
                SendAction(field.bindAction, false, field.bindConstant.toString().isEmpty()
                    ? QJsonObject{} : QJsonObject{{"viewScope", field.bindConstant.toString()}});
            else if (m_spec.id == "roi" && field.bindAction == "SetDraft" && m_roiDraftOpen)
                ApplyRoiDraftField(field);
            else if (field.applyOnChange) ApplyField(field, true);
            if (m_spec.id == "roi" && field.id == "roi-brush-erase"
                && (m_roiTool == "DrawBrush2D" || m_roiTool == "DrawBrush3D"))
                ApplyRoiBrushParameters();
            UpdateConditions();
            // 孔隙动态显隐：勾选后把新出现的字段带入可视区，避免用户误以为没有响应。
            if (m_spec.id == "gap" && checked) {
                if (field.id == "gap-use-detection-region") ScrollToField("gap-detection-roi");
                else if (field.id == "gap-filter") ScrollToField("gap-minimum");
            }
            Q_UNUSED(commit);
        });
    } else if (field.type == "combo" && widgets.combo) {
        connect(widgets.combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, field, commit](int) {
            commit();
            if (field.id == "gap-result-dir" && !m_building) {
                m_gapResultRef = m_values.value(field.id).toString();
                m_gapPageOffset = 0;
                RefreshGapDefects(0);
            }
        });
    } else if (field.type == "partselect" && widgets.combo) {
        connect(widgets.combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [commit](int) { commit(); });
    } else if (field.type == "reference" && widgets.text) {
        connect(widgets.text, &QLineEdit::editingFinished, this, commit);
        // 手工改写文本后不再指向原来选中的对象。
        connect(widgets.text, &QLineEdit::textEdited, this, [widgets](const QString&) {
            widgets.text->setProperty("refId", QString());
        });
    } else if (field.type == "modes" && widgets.modes) {
        if (field.cancellable) {
            connect(widgets.modes, QOverload<QAbstractButton*>::of(&QButtonGroup::buttonClicked), this,
                [widgets, commit](QAbstractButton* clicked) {
                    if (!clicked) return;
                    // 勾选一项时手动取消同组其他项；再次点击已选项由 Qt 取消勾选。
                    if (clicked->isChecked()) {
                        const QSignalBlocker blocker(widgets.modes);
                        for (auto* other : widgets.modes->buttons())
                            if (other != clicked && other->isChecked()) other->setChecked(false);
                    }
                    commit();
                });
        } else {
            connect(widgets.modes, QOverload<int>::of(&QButtonGroup::buttonClicked), this, [this, field, widgets, commit](int id) {
                // 同值重复点击不改任务；roi-task 会无条件 ResetRoiSession，Cancel 草稿并重开编辑会话。
                if (field.id == "roi-task") {
                    auto* button = widgets.modes->button(id);
                    if (button && button->property("fieldValue").toString() == m_values.value(field.id).toString()) return;
                }
                commit();
                // 孔隙切页/切换统计范围后，把新展开的范围控件带入可视区。
                if (m_spec.id == "gap") {
                    const auto value = m_values.value(field.id).toString();
                    if (field.id == "gap-tabs" && value == "results") ScrollToField("gap-scope");
                    else if (field.id == "gap-scope" && value == "roi") ScrollToField("gap-evaluation-roi");
                }
            });
        }
        // 内部模式字段仍可被既有测试钩子点击；点击后把统一模式表刷新到同一状态。
        if (m_spec.id == "roi" && (field.id == "roi-shape" || field.id == "roi-tool"
            || field.id == "roi-family" || field.id == "roi-grow-mode")) {
            connect(widgets.modes, QOverload<int>::of(&QButtonGroup::buttonClicked), this,
                [this](int) { RefreshRoiModeGrid(); });
        }
        // batch-11 创建模式表：形状/绘制工具/连通生长子模式/生成方式视觉上是一张表，
        // 任意时刻只允许一个选中；连通生长子模式同时把 family 置为 grow。
        if (m_spec.id == "roi" && (field.id == "roi-shape" || field.id == "roi-tool"
            || field.id == "roi-family" || field.id == "roi-grow-mode")) {
            connect(widgets.modes, QOverload<QAbstractButton*>::of(&QButtonGroup::buttonClicked), this,
                [this, field](QAbstractButton* clicked) {
                    if (!clicked || !clicked->isChecked() || m_building) return;
                    m_roiModeCleared.remove(field.id);
                    for (auto& other : m_fields) {
                        if (other.fieldId == field.id || !other.modes) continue;
                        if (other.fieldId != "roi-shape" && other.fieldId != "roi-tool"
                            && other.fieldId != "roi-family"
                            && other.fieldId != "roi-grow-mode") continue;
                        const QSignalBlocker blocker(other.modes);
                        for (auto* button : other.modes->buttons())
                            if (button->isChecked()) button->setChecked(false);
                        // 保留原值供既有提交链使用；归一化不得再把隐藏行自动勾回。
                        m_roiModeCleared.insert(other.fieldId);
                    }
                    if (field.id == "roi-grow-mode") {
                        m_values.insert("roi-family", QStringLiteral("grow"));
                        m_roiModeCleared.insert("roi-family");
                    } else {
                        if (field.id != "roi-family") m_values.insert("roi-family", QString());
                        m_values.insert("roi-grow-mode", QString());
                        m_roiModeCleared.insert("roi-grow-mode");
                    }
                    UpdateConditions();
                });
        }
    } else if ((field.type == "text" || field.type == "range" || field.type == "slice" || field.type == "file")
        && widgets.text) {
        // 手工改写显示文本后不再沿用中文状态对应的固定协议值。
        connect(widgets.text, &QLineEdit::textEdited, this, [widgets](const QString&) {
            widgets.text->setProperty("protocolValue", QString());
        });
        // 孔隙阈值：比例与绝对值互相换算，滑杆随比例同步；三者共享一个阈值。
        if (m_spec.id == "gap" && (field.id == "gap-ratio" || field.id == "gap-absolute")) {
            const auto id = field.id;
            connect(widgets.text, &QLineEdit::textEdited, this, [this, id](const QString&) { SyncGapThreshold(id); });
        }
        connect(widgets.text, &QLineEdit::editingFinished, this, commit);
        // 层号输入同样走统一提交；世界位置由 CommitField 按几何换算。
        if (field.type == "slice" && widgets.aux && !widgets.aux->isReadOnly())
            connect(widgets.aux, &QLineEdit::editingFinished, this, [this, field, widgets] {
                if (m_building || m_syncingHost) return;
                if (!m_dirtyFields.contains(field.id)) return;
                CommitField(field, widgets, std::nullopt);
            });
        if (field.type == "range" || field.sliderBelow) {
            for (auto* slider : widgets.inputs) {
                if (auto* handle = qobject_cast<QSlider*>(slider))
                    connect(widgets.text, &QLineEdit::textChanged, this, [handle](const QString& raw) {
                        double value = 0.0;
                        const double minimum = handle->property("rangeMin").toDouble();
                        const double maximum = handle->property("rangeMax").toDouble();
                        if (!ToNumber(raw, value) || maximum <= minimum) return;
                        const QSignalBlocker blocker(handle);
                        handle->setValue(qBound(0, qRound((value - minimum)
                            / (maximum - minimum) * 10000.0), 10000));
                    });
            }
            // 滑杆与文本框走同一提交：释放即提交；随动字段拖动中 150ms 去抖提交。
            for (auto* input : widgets.inputs) {
                auto* handle = qobject_cast<QSlider*>(input);
                if (!handle) continue;
                // 提交时按当前位置换算完整精度 double，不解析 5 位小数显示文本。
                const auto exactNow = [handle]() -> std::optional<double> {
                    const double minimum = handle->property("rangeMin").toDouble();
                    const double maximum = handle->property("rangeMax").toDouble();
                    if (maximum <= minimum) return std::nullopt;
                    return minimum + handle->value() / 10000.0 * (maximum - minimum);
                };
                connect(handle, &QSlider::sliderReleased, this, [this, field, widgets, exactNow] {
                    if (m_building || m_syncingHost) return;
                    CommitField(field, widgets, exactNow());
                });
                connect(handle, &QSlider::valueChanged, this, [this, id = field.id](int) {
                    if (m_building || m_syncingHost) return;
                    m_dirtyFields.insert(id);
                });
                if (!field.applyOnChange) continue;
                auto* debounce = new QTimer(this);
                debounce->setSingleShot(true);
                debounce->setInterval(150);
                connect(handle, &QSlider::valueChanged, this, [this, debounce](int) {
                    if (!m_building && !m_syncingHost) debounce->start();
                });
                connect(debounce, &QTimer::timeout, this, [this, field, widgets, exactNow] {
                    if (m_building || m_syncingHost) return;
                    CommitField(field, widgets, exactNow());
                });
            }
        }
        // 姿态滑杆拖动时实时刷新本地矩阵预览；未确认前不向后端提交。
        if (m_spec.id == "pose" && field.id == "pose-scalar")
            connect(widgets.text, &QLineEdit::textChanged, this, [this](const QString&) { UpdatePosePreview(); });
    } else if (field.type == "matrix" && widgets.matrix) {
        connect(widgets.matrix, &QPlainTextEdit::textChanged, this, commit);
    } else if (field.type == "vector") {
        for (auto* edit : widgets.vector) {
            connect(edit, &QLineEdit::editingFinished, this, commit);
            // 姿态位移分量改动时实时刷新目标/本次变换矩阵。
            if (m_spec.id == "pose" && field.id == "pose-translation")
                connect(edit, &QLineEdit::textChanged, this, [this](const QString&) { UpdatePosePreview(); });
        }
    } else if (field.type == "slider" && !widgets.inputs.isEmpty()) {
        if (m_spec.id == "gap" && field.id == "gap-threshold-slider") {
            if (auto* slider = qobject_cast<QSlider*>(widgets.inputs.first()))
                connect(slider, &QSlider::valueChanged, this, [this](int position) { SyncGapThresholdFromSlider(position); });
        }
    }
    if (field.type == "button" && widgets.button) {
        connect(widgets.button, &QPushButton::clicked, this, [this, field, button = widgets.button] {
            // 报告导出由宿主 TestWindow 接线；原型页不伪造默认动作。
            if (field.bindKind == "hostReport") return;
            // Stage-15.3：外部动作按钮（颜色与外观…、ROI 运算…）统一转发到页面动作入口。
            if (field.bindKind == "externalAction") {
                InvokePageAction(field.bindConstant.toString().isEmpty()
                    ? field.id : field.bindConstant.toString());
                return;
            }
            // 编辑目标行：编辑打开树上当前选中对象；派生切到共用运算入口。
            if (field.bindKind == "roiTargetEdit") {
                OpenRoiTargetForEdit(m_selectedRoiRef);
                return;
            }
            if (field.bindKind == "roiTargetDerive") {
                if (m_selectedRoiRef.isEmpty()) { SetStatus("请先在对象树选择一个 ROI。", true); return; }
                LeaveRoiEditForModeSwitch();
                ClearRoiSurfaceEntry();
                m_values.insert("roi-task", QStringLiteral("operation"));
                SyncRoiModeFieldButton("roi-task", QStringLiteral("operation"));
                UpdateConditions();
                UpdateFooterState();
                ShowFeedback(QStringLiteral("已进入 ROI 运算，请选择运算方式。"));
                return;
            }
            if (field.bindKind == "gapPagePrev") {
                RefreshGapDefects(std::max(0, m_gapPageOffset - 128));
                return;
            }
            if (field.bindKind == "gapPageNext") {
                RefreshGapDefects(m_gapPageOffset + 128);
                return;
            }
            if (field.bindKind == "report") {
                if (onOpenReport) onOpenReport();
                return;
            }
            if (field.bindKind == "resetCursor") {
                if (!m_panel) return;
                // 重置回到数据中心离散层：world = origin + D × (spacing × floor(dims/2))，
                // 不能用 direction 对角元近似（旋转/轴交换数据会落到错误位置）。
                const auto session = m_panel->GetSession();
                const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
                if (!descriptor) { SetStatus("重置切片位置需要已载入的数据。", true); return; }
                QJsonArray world;
                for (int row = 0; row < 3; ++row) {
                    double value = descriptor->origin[row];
                    for (int axis = 0; axis < 3; ++axis)
                        value += descriptor->direction[row * 3 + axis] * descriptor->spacing[axis]
                            * static_cast<double>(descriptor->dims[axis] / 2);
                    world.append(value);
                }
                try {
                    m_panel->SendAction("Cursor", QJsonObject{{"world", world}, {"axis", -1}});
                } catch (const std::exception& error) {
                    SetStatus(QString::fromUtf8(error.what()), true);
                }
                return;
            }
            if (field.bindKind == "cropRestoreVolume") {
                // 只恢复三维体内容显隐并重建当前裁切预览，不删除正式裁切结果或文档。
                if (onContentVisible) onContentVisible(true);
                // “三维显示”折叠过的 3D 视口也要一并恢复，否则预览/确认永远不可用。
                if (onViewVisible) onViewVisible(QStringLiteral("primary-3d"), true);
                if (CropInputsReady()) m_cropEntered = true;
                ScheduleCropPreview();
                UpdateFooterState();
                SetStatus(QStringLiteral("已请求恢复三维体显示。"), false);
                return;
            }
            if (field.bindKind == "localIdentity") {
                for (auto& other : m_fields) {
                    if (other.fieldId != field.bindConstant.toString() || !other.matrix) continue;
                    other.matrix->setPlainText("1 0 0\n0 1 0\n0 0 1");
                    m_values.insert(other.fieldId, QJsonArray{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0});
                }
                return;
            }
            if (field.bindKind == "colorEditor") {
                if (m_panel) m_panel->ShowColorEditor(button->mapToGlobal(QPoint(0, button->height())), "primary-3d");
                return;
            }
            if (field.bindKind == "autoWindow") {
                // 只发 Host 的自动窗宽窗位请求：后端按背景/材料双峰（或既有范围回退）计算，
                // 前端不再自算全范围/中点；随后由统一映射 applied:window.0/1 读回刷新 WW/WC 与滑杆。
                if (!m_panel) return;
                try {
                    for (const auto* viewId : {"slice-top-down", "slice-front-back", "slice-left-right"})
                        m_panel->SendAction("Set",
                            QJsonObject{{"viewId", viewId}, {"windowLevelAuto", true},
                                {"windowLevel", QJsonValue::Null}});
                } catch (const std::exception& error) {
                    SetStatus(QString::fromUtf8(error.what()), true);
                }
                return;
            }
            if (field.bindKind == "autoIso") {
                if (!m_panel) return;
                // 只用公开 Host 请求：isoAuto=true 由后端恢复按当前数据推导的默认 ISO。
                try {
                    m_panel->SendAction("Set",
                        QJsonObject{{"viewId", "primary-3d"}, {"isoAuto", true},
                            {"iso", QJsonValue::Null}});
                } catch (const std::exception& error) {
                    SetStatus(QString::fromUtf8(error.what()), true);
                }
                return;
            }
            if (field.bindKind == "openFile") {
                const auto path = QFileDialog::getOpenFileName(this, "选择数据文件", QString(),
                    "原始数据 (*.raw *.bin *.tif *.tiff);;所有文件 (*)");
                if (path.isEmpty()) return;
                // 对齐页：参考文档路径不在表单里作为协议值，开始对齐时用于 ImportReference。
                if (m_spec.id == "alignment" && field.trailingConstant == "align-target") {
                    m_referenceDocumentPath = path;
                    for (auto& other : m_fields) {
                        if (other.fieldId != "align-target" || !other.text) continue;
                        const QSignalBlocker blocker(other.text);
                        other.text->setText(QFileInfo(path).fileName());
                        other.text->setProperty("refId", QString());
                        other.text->setToolTip(path);
                    }
                    return;
                }
                for (auto& other : m_fields) {
                    if (other.fieldId == field.bindConstant.toString() && other.text) {
                        other.text->setText(path);
                        m_values.insert(other.fieldId, path);
                    }
                }
                return;
            }
            if (field.bindAction.isEmpty()) {
                SetStatus(field.disabledReason.isEmpty() ? "此操作暂不可用。" : field.disabledReason, true);
                return;
            }
            SendAction(field.bindAction, field.bindKind == "business");
        });
    }
}
void PrototypePage::UpdateSliceGeometry(const std::shared_ptr<VtkAppHostSession>& sessionOverride)
{
    // 切片行的分母、层号范围与世界位置全部来自当前已发布数据；无数据时清空并禁用。
    const auto session = sessionOverride ? sessionOverride
        : (m_panel ? m_panel->GetSession() : std::shared_ptr<VtkAppHostSession>{});
    const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    for (int axis = 0; axis < 3; ++axis) {
        auto& state = m_sliceAxes[axis];
        SliceAxisState next;
        if (descriptor) {            next.count = descriptor->dims[axis];
            next.spacing = descriptor->spacing[axis];
            next.origin = descriptor->origin[axis];
            next.cosine = descriptor->direction[axis * 3 + axis];
            next.valid = next.count > 0 && std::isfinite(next.spacing) && next.spacing > 0
                && std::isfinite(next.origin) && std::isfinite(next.cosine)
                && std::abs(next.cosine) > 1e-9;
            next.signature = QString("%1|%2|%3|%4").arg(next.count)
                .arg(next.spacing, 0, 'g', 17).arg(next.origin, 0, 'g', 17)
                .arg(next.cosine, 0, 'g', 17);
        } else {
            // 与“尚未初始化”的哨兵区分，确保无数据态也会执行一次清空/禁用。
            next.signature = QStringLiteral("<none>");
        }
        const bool changed = next.signature != state.signature;
        state = next;
        if (!changed) continue;
        if (state.valid) {
            // 参考实现：初值取中心层，层号 1 基。
            if (!m_userEdited.contains(m_sliceFieldIds[axis])) {
                SetSliceIndex(axis, state.count / 2 + 1);
            } else {
                for (auto& widgets : m_fields) {
                    if (widgets.fieldId != m_sliceFieldIds[axis]) continue;
                    // 保留用户实际编辑的表示，另一表示按新的几何重新投影。
                    const QSignalBlocker worldBlock(widgets.text), indexBlock(widgets.aux);
                    if (widgets.text && widgets.aux) {
                        double world = 0.0;
                        if (m_sliceIndexEdited[axis]) {
                            const int layer = widgets.aux->text().toInt();
                            world = state.origin + (layer - 1) * state.spacing * state.cosine;
                            widgets.text->setText(FormatFieldNumber(world, false));
                        } else {
                            const double index = (widgets.text->text().toDouble() - state.origin) / (state.spacing * state.cosine);
                            widgets.aux->setText(QString::number(std::floor(index + 0.5) + 1, 'f', 0));
                            // 优先沿用已保存的 double，避免从 5 位显示文本重新解析造成截断。
                            const auto existing = m_values.value(widgets.fieldId);
                            world = existing.isDouble() ? existing.toDouble() : widgets.text->text().toDouble();
                        }
                        // m_values 存世界坐标原始 double，不存显示文本。
                        m_values.insert(widgets.fieldId, world);
                    }
                    if (widgets.row) widgets.row->setEnabled(true);
                    if (widgets.suffix) widgets.suffix->setText("/" + QString::number(state.count));
                    for (auto* control : widgets.inputs) if (auto* slider = qobject_cast<QSlider*>(control)) {
                        const QSignalBlocker blocker(slider);
                        slider->setRange(1, state.count);
                        if (widgets.aux) slider->setValue(qBound(1, widgets.aux->text().toInt(), state.count));
                    }
                }
            }
            continue;
        }
        for (auto& widgets : m_fields) {
            if (widgets.fieldId != m_sliceFieldIds[axis]) continue;
            if (m_userEdited.contains(widgets.fieldId)) {
                if (widgets.row) widgets.row->setEnabled(false);
                continue;
            }
            const QSignalBlocker b1(widgets.text), b2(widgets.aux);
            if (widgets.row) widgets.row->setEnabled(false);
            if (widgets.text) widgets.text->clear();
            if (widgets.aux) widgets.aux->clear();
            if (widgets.suffix) widgets.suffix->clear();
            for (auto* control : widgets.inputs) {
                if (auto* slider = qobject_cast<QSlider*>(control)) {
                    const QSignalBlocker blocker(slider);
                    slider->setRange(0, 1);
                    slider->setValue(0);
                }
            }
            m_values.remove(widgets.fieldId);
        }
    }
}
void PrototypePage::SetSliceIndex(int axis, int index)
{
    if (axis < 0 || axis > 2) return;
    const auto& state = m_sliceAxes[axis];
    if (!state.valid) return;
    index = qBound(1, index, state.count);
    const double world = state.origin + (index - 1) * state.spacing * state.cosine;
    // 显示文本固定 5 位小数；m_values 保存完整精度的世界坐标。
    const auto worldText = FormatFieldNumber(world, false);
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != m_sliceFieldIds[axis]) continue;
        const QSignalBlocker b1(widgets.text), b2(widgets.aux);
        if (widgets.row) widgets.row->setEnabled(true);
        for (auto* control : widgets.inputs) {
            if (auto* slider = qobject_cast<QSlider*>(control)) {
                const QSignalBlocker blocker(slider);
                slider->setRange(1, state.count);
                slider->setValue(index);
            }
        }
        if (widgets.text) widgets.text->setText(worldText);
        if (widgets.aux) widgets.aux->setText(QString::number(index));
        if (widgets.suffix) widgets.suffix->setText("/" + QString::number(state.count));
        m_values.insert(widgets.fieldId, world);
    }
}
void PrototypePage::SetSliceWorld(int axis, const QString& text)
{
    if (axis < 0 || axis > 2) return;
    const auto& state = m_sliceAxes[axis];
    if (!state.valid) return;
    const double first = state.origin;
    const double last = state.origin + (state.count - 1) * state.spacing * state.cosine;
    const double low = std::min(first, last);
    const double high = std::max(first, last);
    double world = 0.0;
    if (!ToNumber(text, world) || world < low - 1e-9 || world > high + 1e-9) {
        SetStatus(QString("切片位置需为 %1 至 %2 mm 的有限数值。")
            .arg(QString::number(low, 'g', 9), QString::number(high, 'g', 9)), true);
        // 拒绝域外/非法输入并回到当前层号对应的世界位置。
        int index = 1;
        for (const auto& widgets : m_fields)
            if (widgets.fieldId == m_sliceFieldIds[axis] && widgets.aux)
                index = widgets.aux->text().toInt();
        SetSliceIndex(axis, index);
        return;
    }
    // 参考实现：世界位置按半层取整换算层号。
    const int index = qBound(1, static_cast<int>(std::floor((world - state.origin)
        / (state.spacing * state.cosine) + 0.5)) + 1, state.count);
    SetSliceIndex(axis, index);
}
void PrototypePage::DispatchSlice(int axis)
{
    if (axis < 0 || axis > 2 || !m_sliceAxes[axis].valid) return;
    SendAction("Cursor", false, QJsonObject{{"axis", axis}});
}
void PrototypePage::UpdateImportGeometry(const std::shared_ptr<VtkAppHostSession>& sessionOverride)
{
    // 导入页的体素数量/间距/原点/方向反映当前已发布数据；仅在数据几何变化时重写。
    const auto session = sessionOverride ? sessionOverride
        : (m_panel ? m_panel->GetSession() : std::shared_ptr<VtkAppHostSession>{});
    const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    QString signature;
    if (descriptor) {
        for (int axis = 0; axis < 3; ++axis)
            signature += QString("%1,%2,%3|").arg(descriptor->dims[axis])
                .arg(descriptor->spacing[axis], 0, 'g', 17)
                .arg(descriptor->origin[axis], 0, 'g', 17);
        for (const double value : descriptor->direction)
            signature += QString::number(value, 'g', 17) + ",";
    }
    if (signature == m_importSignature) return;
    m_importSignature = signature;
    if (!descriptor) return;
    const auto setValue = [this](const QString& id, const QJsonValue& value) {
        for (const auto& group : m_spec.groups) {
            for (const auto& field : group.fields) {
                if (field.id != id) continue;
                for (auto& widgets : m_fields) {
                    if (widgets.fieldId != id) continue;
                    SetFieldValue(field, widgets, value);
                    m_values.insert(id, value);
                }
                return;
            }
        }
    };
    QJsonArray dimensions, spacing, origin, direction;
    for (int axis = 0; axis < 3; ++axis) {
        dimensions.append(descriptor->dims[axis]);
        spacing.append(descriptor->spacing[axis]);
        origin.append(descriptor->origin[axis]);
    }
    for (const double value : descriptor->direction) direction.append(value);
    setValue("import-dimension", dimensions);
    setValue("import-spacing", spacing);
    setValue("import-origin", origin);
    setValue("import-direction", direction);
}
QString PrototypePage::GetImportBlockedReason() const
{
    if (m_spec.id != "import") return {};
    // checkRequirements=false：只取忙/关闭/会话原因，不用“尚未选择文件”占位，
    // 避免把页脚必填条件混成限流提示。
    auto reason = m_panel ? m_panel->GetUiActionDisabledReason("Load", false) : QString();
    // 宿主层的数据集上限/占用不是模块动作状态，面板原因为空时补充。
    if (reason.isEmpty() && getImportHostBlockedReason) reason = getImportHostBlockedReason();
    return reason;
}
void PrototypePage::UpdateImportModeUi()
{
    if (m_spec.id != "import") return;
    const bool tiff = m_values.value("import-mode").toString() == "TiffFolder";
    for (auto& widgets : m_fields) {
        if (widgets.fieldId == "import-file" && widgets.text)
            widgets.text->setPlaceholderText(tiff ? QStringLiteral("选择或输入 TIFF 序列文件夹")
                                                  : QStringLiteral("选择或输入 RAW 数据文件"));
        if (widgets.fieldId == "import-value-type" && widgets.row) {
            // TIFF 的存储类型由文件头决定；下拉只作提示，RAW 模式仍保留原类型声明语义。
            widgets.row->setToolTip(tiff
                ? QStringLiteral("TIFF 标量类型以文件头为准；此处仅同步显示可识别的类型。")
                : QString());
        }
    }
    if (auto* choose = findChild<QAbstractButton*>(QStringLiteral("import-file-choose")))
        choose->setText(tiff ? QStringLiteral("选择文件夹…") : QStringLiteral("选择…"));
    if (auto* label = findChild<QLabel*>(QStringLiteral("import-tiff-summary"))) {
        label->setText(m_importTiffSummary.isEmpty()
            ? QStringLiteral("尚未选择 TIFF 序列文件夹。") : m_importTiffSummary);
        label->setVisible(tiff);
    }
}
void PrototypePage::ApplyTiffSeriesSelection(const QString& folder)
{
    if (m_spec.id != "import") return;
    try {
        const auto scan = ScanTiffSeriesFolder(folder);
        const auto setValue = [this](const QString& id, const QJsonValue& value) {
            for (const auto& group : m_spec.groups) {
                for (const auto& field : group.fields) {
                    if (field.id != id) continue;
                    for (auto& widgets : m_fields) {
                        if (widgets.fieldId != id) continue;
                        SetFieldValue(field, widgets, value);
                        m_values.insert(id, value);
                    }
                    return;
                }
            }
        };
        setValue(QStringLiteral("import-dimension"),
            QJsonArray{scan.width, scan.height, scan.files});
        if (scan.valueTypeText == QStringLiteral("Float32")
            || scan.valueTypeText == QStringLiteral("UInt16")
            || scan.valueTypeText == QStringLiteral("Float16"))
            setValue(QStringLiteral("import-value-type"), scan.valueTypeText);
        m_importTiffSummary = QStringLiteral("TIFF 序列：%1 张，首张 %2 × %3，%4；Z = %5")
            .arg(scan.files).arg(scan.width).arg(scan.height)
            .arg(scan.sourceTypeText).arg(scan.files);
        SetLabelText(QStringLiteral("import-tiff-summary"), m_importTiffSummary);
    } catch (const std::exception& error) {
        m_importTiffSummary.clear();
        SetLabelText(QStringLiteral("import-tiff-summary"), QStringLiteral("TIFF 序列扫描失败。"));
        SetStatus(QStringLiteral("TIFF 序列文件夹无效：") + QString::fromUtf8(error.what()), true);
    }
    UpdateFooterState();
}
bool PrototypePage::HasExportableDeviation() const
{
    if (!m_panel) return false;
    const auto records = m_panel->GetContext().records.GetRecords()["records"].toArray();
    for (int index = records.size() - 1; index >= 0; --index) {
        const auto record = records[index].toObject();
        if (record["module"] != "Alignment" || record["action"] != "EvaluateSurface"
            || !record["isTerminal"].toBool() || record["status"] != "FullyDetermined")
            continue;
        const auto deviation = record["result"].toObject()["surfaceDeviation"].toObject();
        if (deviation.isEmpty()) continue;
        if (!deviation.contains("hasValues") || deviation["hasValues"].toBool()) return true;
    }
    return false;
}
void PrototypePage::UpdateDynamicRanges()
{
    // 切片行与导入页几何取自当前数据；显示页灰度控件的值域/初值同样由数据推导。
    UpdateSliceGeometry();
    UpdateImportGeometry();
    if (m_spec.id == "pose") { UpdatePoseScalarRange(); UpdatePosePreview(); }
    if (!m_panel) return;
    const auto session = m_panel->GetSession();
    const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    const bool hasData = descriptor && descriptor->scalarRange[1] > descriptor->scalarRange[0];
    // 无数据时灰度控件清空并禁用，不展示参考实现的演示数值。
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != "display-iso" && widgets.fieldId != "display-iso-label"
            && widgets.fieldId != "display-ww"
            && widgets.fieldId != "display-wc" && widgets.fieldId != "display-auto-window") continue;
        if (widgets.row) widgets.row->setEnabled(hasData);
        if (!hasData && widgets.text && !widgets.text->text().isEmpty()) {
            const QSignalBlocker blocker(widgets.text);
            widgets.text->clear();
        }
    }
    if (!hasData) { m_scalarSignature.clear(); m_appliedDisplaySignature.clear(); return; }
    const double low = descriptor->scalarRange[0], high = descriptor->scalarRange[1];
    const auto signature = QString("%1|%2").arg(low, 0, 'g', 17).arg(high, 0, 'g', 17);
    // 默认 ISO/窗宽窗位以后端已应用值为准；本次只取一次视图快照。
    const auto isoView = session->GetRenderViewState({"primary-3d"});
    const auto windowView = session->GetRenderViewState({"slice-top-down"});
    const auto appliedIso = GetAppliedDisplayValue("iso", isoView, windowView);
    const auto appliedWidth = GetAppliedDisplayValue("window.0", isoView, windowView);
    const auto appliedCenter = GetAppliedDisplayValue("window.1", isoView, windowView);
    const bool hasAppliedWindow = appliedWidth && appliedCenter;
    const double isoValue = appliedIso ? *appliedIso : (low + high) * 0.5;
    const double windowWidth = hasAppliedWindow ? *appliedWidth : high - low;
    const double windowCenter = hasAppliedWindow ? *appliedCenter : (low + high) * 0.5;
    const auto appliedSignature = QString("%1|%2|%3")
        .arg(isoValue, 0, 'g', 17).arg(windowWidth, 0, 'g', 17)
        .arg(windowCenter, 0, 'g', 17);
    if (signature != m_scalarSignature
        || appliedSignature != m_appliedDisplaySignature) {
        m_scalarSignature = signature;
        m_appliedDisplaySignature = appliedSignature;
        const auto setText = [this](const QString& id, double value) {
            for (auto& widgets : m_fields) {
                if (widgets.fieldId != id || !widgets.text) continue;
                const QSignalBlocker blocker(widgets.text);
                widgets.text->setText(FormatFieldNumber(value, false));
                // 显示截断只作用于文本；m_values 保留由灰度范围推导的完整精度值。
                m_values.insert(id, value);
            }
        };
        // 已应用值优先；只有后端尚未给出该字段时才用灰度范围推导。
        if (!m_userEdited.contains("display-iso")) setText("display-iso", isoValue);
        if (!m_userEdited.contains("display-ww")) setText("display-ww", windowWidth);
        if (!m_userEdited.contains("display-wc")) setText("display-wc", windowCenter);
    }
    for (const auto& group : m_spec.groups) {
        for (const auto& field : group.fields) {
            if (field.rangeMode.isEmpty()) continue;
            double minimum = low, maximum = high;
            if (field.rangeMode == "width") {
                // 窗宽滑杆与参考实现一致：从 0 附近的极小值到完整跨度。
                minimum = 1e-6;
                maximum = high - low;
            }
            for (auto& widgets : m_fields) {
                if (widgets.fieldId != field.id) continue;
                for (auto* control : widgets.inputs) {
                    auto* slider = qobject_cast<QSlider*>(control);
                    if (!slider) continue;
                    slider->setProperty("rangeMin", minimum);
                    slider->setProperty("rangeMax", maximum);
                    double value = 0.0;
                    if (!widgets.text || !ToNumber(widgets.text->text(), value)) continue;
                    const QSignalBlocker blocker(slider);
                    slider->setValue(qBound(0, qRound((value - minimum) / (maximum - minimum) * 10000.0), 10000));
                }
            }
        }
    }
}
bool PrototypePage::MatchesWhen(const QJsonObject& when) const
{
    for (auto it = when.begin(); it != when.end(); ++it) {
        const auto current = ValueText(m_values.value(it.key()));
        if (it.value().isArray()) {
            bool found = false;
            for (const auto& allowed : it.value().toArray())
                if (ValueText(allowed) == current) found = true;
            if (!found) return false;
        } else if (ValueText(it.value()) != current) {
            return false;
        }
    }
    return true;
}
void PrototypePage::UpdateConditions()
{
    if (m_spec.id == "roi") NormalizeRoiModeSelections();
    const auto matches = [this](const QJsonObject& when) {
        for (auto it = when.begin(); it != when.end(); ++it) {
            const auto current = ValueText(m_values.value(it.key()));
            if (it.value().isArray()) {
                bool found = false;
                for (const auto& allowed : it.value().toArray())
                    if (ValueText(allowed) == current) found = true;
                if (!found) return false;
            } else if (ValueText(it.value()) != current) {
                return false;
            }
        }
        return true;
    };
    for (const auto& group : m_groups) {
        if (!group.row) continue;
        if (group.hidden) { group.row->setVisible(false); continue; }
        if (group.when.isEmpty()) continue;
        // 带 when 的分组连标题一起收起；折叠展开只影响组内字段。
        group.row->setVisible(matches(group.when));
    }
    for (const auto& field : m_fields) {
        if (!field.row) continue;
        bool visible = !field.hidden && matches(field.when);
        for (const auto& group : m_groups) {
            if (group.row && group.groupBody && group.row->isAncestorOf(field.row)
                && group.groupToggle && !group.groupToggle->isChecked())
                visible = false;
        }
        field.row->setVisible(visible);
        // 横排字段的隐藏项会留下等宽空格（如圆柱行里的球半径）；同步隐藏外层单元格，
        // 让剩余可见项重新等分整行。
        if (auto* cell = field.row->parentWidget())
            if (auto* holder = cell->parentWidget())
                if (holder->objectName() == QLatin1String("prototypeFieldRow"))
                    cell->setVisible(visible);
    }
    // 更新目标只在“更新已有”或树端编辑态按需展开；新建态不占位。
    if (m_spec.id == QLatin1String("roi")) {
        const bool showTarget = m_values.value(QStringLiteral("roi-output-mode")).toString()
                == QLatin1String("UpdateTarget")
            || m_values.value(QStringLiteral("roi-task")).toString() == QLatin1String("edit");
        for (auto& widgets : m_fields) {
            if (widgets.fieldId != QLatin1String("roi-edit-target") || !widgets.row) continue;
            widgets.row->setVisible(showTarget);
            if (auto* cell = widgets.row->parentWidget())
                if (auto* holder = cell->parentWidget())
                    if (holder->objectName() == QLatin1String("prototypeFieldRow"))
                        cell->setVisible(showTarget);
            break;
        }
    }
    ApplyRoiTier();
}
namespace {
// 档位只约束“创建模式”：形状、绘制工具、生成方式（灰度选区/生长/自适应/裂纹）。
// 返回 -1 表示不参与档位过滤（编辑工具与通用操作按对象适用性单独处理）。
int RoiTierRequirement(const QString& fieldId, const QString& value)
{
    if (fieldId == "roi-shape") {
        if (value == "ProjectedContour") return 2;
        if (value == "RoundedRectangle" || value == "Cone" || value == "HalfSpace"
            || value == "Contour" || value == "Brush" || value == "MaskReference") return 1;
        return 0;
    }
    if (fieldId == "roi-tool") {
        if (value == "DrawContour3D") return 2;
        if (value == "DrawContour2D" || value == "DrawBrush2D" || value == "DrawBrush3D") return 1;
        if (value == "DrawRectangle2D" || value == "DrawCircle2D" || value == "DrawEllipse2D") return 0;
        return -1;
    }
    if (fieldId == "roi-family") {
        if (value == "threshold") return 0;
        if (value == "grow") return 1;
        if (value == "adaptive" || value == "crack") return 2;
        return -1;
    }
    if (fieldId == "roi-grow-mode") return value == "Adaptive" ? 2 : 1;
    return -1;
}
}
namespace {
bool SameRoiEntity(const QString& first, const QString& second)
{
    try { return GetRef(first).entityId==GetRef(second).entityId; }
    catch (const std::exception&) { return false; }
}
QString RoiShapeName(RoiShape shape)
{
    switch (shape) {
    case RoiShape::RoundedRectangle: return QStringLiteral("RoundedRectangle");
    case RoiShape::Cone: return QStringLiteral("Cone");
    case RoiShape::Sphere: return QStringLiteral("Sphere");
    case RoiShape::Cylinder: return QStringLiteral("Cylinder");
    case RoiShape::Ellipsoid: return QStringLiteral("Ellipsoid");
    case RoiShape::EllipticCylinder: return QStringLiteral("EllipticCylinder");
    case RoiShape::HalfSpace: return QStringLiteral("HalfSpace");
    case RoiShape::Contour: return QStringLiteral("Contour");
    case RoiShape::ProjectedContour: return QStringLiteral("ProjectedContour");
    case RoiShape::Brush: return QStringLiteral("Brush");
    case RoiShape::MaskReference: return QStringLiteral("MaskReference");
    default: return QStringLiteral("Box");
    }
}
}
QString PrototypePage::ResolveRoiRefShape(const QString& text) const
{
    if (text.isEmpty() || !m_panel) return {};
    const auto session = m_panel->GetSession();
    if (!session) return {};
    DataRevisionRef parsed;
    try { parsed = GetRef(text); } catch (const std::exception&) { return {}; }
    for (const auto& roi : session->GetRoiDescriptors(true))
        if (roi.revision.entityId == parsed.entityId) {
            const auto& nodes = roi.definition.nodes;
            if (nodes.size() == 1 && nodes.front().kind == RoiNodeKind::Primitive)
                return RoiShapeName(nodes.front().primitive.shape);
            return {};
        }
    return {};
}
QString PrototypePage::CurrentRoiObjectShape() const
{
    if (!m_panel) return {};
    const auto task = m_values.value("roi-task").toString("create");
    // 编辑优先：以实际编辑目标为准，不能沿用创建表单里残留的形状。
    if (task == "edit")
        return ResolveRoiRefShape(RoiFieldRef("roi-edit-target"));
    // 运算与创建生成方式都按当前族自己的输入引用解析；非引用族（灰度选区/生长/
    // 裂纹/表面）没有输入对象，其他族的残留引用即使未清空也不能参与判断。
    // 创建模式格选中“自适应选区”时同样走这里，不能被切档写入的残留 roi-shape
    // （如高级档自动选中的 ProjectedContour）误判成实际输入对象形状。
    auto family = OperationFamily();
    if (task == "operation" || !family.isEmpty()) {
        if (task == "operation" && family.isEmpty()) family = QStringLiteral("set");
        QStringList inputs;
        if (family == "set") inputs = QStringList{"roi-operand-a", "roi-operand-b"};
        else if (family == "morphology") inputs = QStringList{"roi-morph-input"};
        else if (family == "components") inputs = QStringList{"roi-component-input"};
        else if (family == "invert") inputs = QStringList{"roi-invert-input"};
        else if (family == "transform") inputs = QStringList{"roi-transform-input"};
        else if (family == "adaptive") inputs = QStringList{"roi-adaptive-input"};
        for (const auto& id : inputs) {
            const auto shape = ResolveRoiRefShape(RoiFieldRef(id));
            if (!shape.isEmpty()) return shape;
        }
        return {};
    }
    if (task == "create")
        // 新建：表单形状就是将要创建的对象形状。
        return m_values.value("roi-shape").toString("Box");
    return {};
}
bool PrototypePage::RoiModeVisible(const QString& fieldId, const QString& value,
    const QString& objectShape, int rank, bool hasObject) const
{
    const int required = RoiTierRequirement(fieldId, value);
    if (required >= 0) {
        // 点哪个档位只显示该档创建模式；生长需要同时出现在进阶（Static/Dynamic）
        // 与高级（Adaptive），因此按“至少该档”处理。
        const bool tierOk = fieldId == "roi-family" && value == "grow" ? rank >= 1 : required == rank;
        if (!tierOk) return false;
    }
    if (fieldId == "roi-tool") {
        if (value == "EditControlPoint")
            // 控制点编辑按实际对象判断；掩膜引用没有控制点，未选目标也不显示。
            return hasObject && !objectShape.isEmpty()
                && objectShape != "MaskReference";
        if (value == "PickSeed") {
            const auto family = m_values.value("roi-family").toString();
            return family == "threshold" || family == "grow"
                || family == "adaptive" || family == "crack";
        }
        return true;
    }
    if (fieldId == "roi-family") {
        // 通用操作不进档位：只按当前对象是否适用显示。
        if (value == "morphology" || value == "components" || value == "invert")
            return hasObject && objectShape != "HalfSpace";
        if (value == "transform") return hasObject;
        if (value == "adaptive")
            // 尚未选输入对象时保留入口；选定对象后只保留可用形状。
            return objectShape.isEmpty() || objectShape == "Box"
                || objectShape == "Contour" || objectShape == "Brush";
        return true;
    }
    if (fieldId == "roi-adaptive-mode") {
        // 自适应类型的三个候选不按绑定输入形状收窄：先绑输入再选类型、先选类型
        // 再绑输入都必须能看到并互切全部三项；不匹配的组合在运算时由后端明确拒绝。
        return true;
    }
    return true;
}
bool PrototypePage::NormalizeRoiModeSelections()
{
    if (m_spec.id != "roi") return false;
    const auto tier = m_values.value("roi-tier").toString("basic");
    const int rank = RoiTiers().indexOf(tier);
    const bool hasDraft = m_panel && m_panel->GetObservedState().value("hasDraft").toBool();
    bool hasObject = hasDraft;
    if (!hasObject && m_panel)
        if (const auto session = m_panel->GetSession())
            hasObject = !session->GetRoiDescriptors(true).empty();
    // 档位只筛新建模式；编辑目标/运算输入的形状不能按创建档位归一化，否则会改写实际对象形状。
    const bool creating = m_values.value("roi-task").toString("create") == "create";
    // 形状先归一化，后续模式按新形状判断适用性。
    const QStringList order{"roi-shape", "roi-tool", "roi-family", "roi-grow-mode", "roi-adaptive-mode"};
    bool changed = false;
    for (const auto& fieldId : order) {
        // 统一模式表存在时，四个内部字段只承接值；档位可见性由模式表统一处理。
        if (!m_roiModeButtons.isEmpty()
            && (fieldId == "roi-shape" || fieldId == "roi-tool"
                || fieldId == "roi-family" || fieldId == "roi-grow-mode"))
            continue;
        // 用户主动取消的形状/工具保持未选；归一化只处理档位导致的不可见项。
        if (m_roiModeCleared.contains(fieldId)) continue;
        if (fieldId == "roi-shape" && !creating) continue;
        // 生成方式是可选创建模式，空值保持未选，避免默认把灰度选区参数铺满页面。
        if (fieldId == "roi-family" && m_values.value(fieldId).toString().isEmpty()) continue;
        // 自适应类型只属于自适应族：普通形状/绘制工具/灰度选区/生长期间不得改写
        // m_values（历史上 Brush 创建时会被暗改成 AdaptiveLine）。自适应族内空值或
        // 历史非法值由下面的首个可见候选回落为 AdaptiveRectangle。
        if (fieldId == "roi-adaptive-mode" && OperationFamily() != "adaptive") continue;
        for (auto& widgets : m_fields) {
            if (widgets.fieldId != fieldId || !widgets.modes) continue;
            const auto objectShape = CurrentRoiObjectShape();
            auto* current = GetCheckedModeButton(widgets.modes);
            if (current && RoiModeVisible(fieldId, current->property("fieldValue").toString(),
                objectShape, rank, hasObject))
                break;
            QAbstractButton* replacement = nullptr;
            for (auto* button : widgets.modes->buttons())
                if (RoiModeVisible(fieldId, button->property("fieldValue").toString(),
                    objectShape, rank, hasObject)) {
                    replacement = button;
                    break;
                }
            if (!replacement) break;
            const auto value = replacement->property("fieldValue").toString();
            {
                const QSignalBlocker blocker(widgets.modes);
                if (fieldId == "roi-shape" || fieldId == "roi-tool")
                    for (auto* button : widgets.modes->buttons())
                        if (button != replacement && button->isChecked()) button->setChecked(false);
                replacement->setChecked(true);
            }
            m_values.insert(fieldId, value);
            if (fieldId == "roi-tool" && !m_roiTool.isEmpty() && m_roiTool != value) {
                m_roiTool.clear();
                m_roiToolDraft = false;
            }
            changed = true;
            break;
        }
    }
    return changed;
}
void PrototypePage::ApplyRoiTier()
{
    if (m_spec.id != "roi") return;
    const auto tier = m_values.value("roi-tier").toString("basic");
    const int rank = RoiTiers().indexOf(tier);
    const auto objectShape = CurrentRoiObjectShape();
    const bool hasDraft = m_panel && m_panel->GetObservedState().value("hasDraft").toBool();
    bool hasObject = hasDraft;
    if (!hasObject && m_panel)
        if (const auto session = m_panel->GetSession())
            hasObject = !session->GetRoiDescriptors(true).empty();
    // 三档始终约束创建模式；编辑目标只影响控制点，不再让形状行回退成全量列表。
    for (auto& widgets : m_fields) {
        if (!widgets.modes) continue;
        const auto fieldId = widgets.fieldId;
        // 统一模式表：按编码选项过滤，并在当前选中项被档位隐藏时切到第一个可见模式。
        if (fieldId == "roi-mode-grid") {
            QAbstractButton* firstVisible = nullptr;
            QAbstractButton* activeVisible = nullptr;
            for (const auto& encoded : m_roiModeOrder) {
                auto* button = m_roiModeButtons.value(encoded);
                if (!button) continue;
                const bool visible = RoiGridOptionVisible(encoded, rank);
                // tierVisible 与控件显隐分开记录：父页面隐藏时 isVisible 不可靠。
                button->setProperty("tierVisible", visible);
                button->setVisible(visible);
                if (!visible) continue;
                if (!firstVisible) firstVisible = button;
                if (RoiGridOptionActive(encoded)) activeVisible = button;
            }
            // 树端 surface 入口没有页面按钮；不能让“首个可见模式”自动切换把内部 family=surface 清掉。
            const bool surfaceEntry = m_values.value("roi-family").toString() == "surface";
            // 显式运算期间保留空的创建模式格，档位刷新不能替用户重新选择创建项。
            const bool operationSelected = !m_values.value("roi-op-family").toString().isEmpty();
            if (!activeVisible && firstVisible && !surfaceEntry && !operationSelected) {
                for (const auto& encoded : m_roiModeOrder)
                    if (m_roiModeButtons.value(encoded) == firstVisible) {
                        m_roiGridTierSyncing = true;
                        m_roiModeAutoSelecting = true;
                        SelectRoiModeGrid(encoded);
                        m_roiModeAutoSelecting = false;
                        m_roiGridTierSyncing = false;
                        break;
                    }
            } else {
                RefreshRoiModeGrid();
            }
            RelayoutRoiModeGrid();
            if (m_roiModeGridHolder && m_roiModeGrid) {
                // 原型固定 3 列；把网格撑宽上限锁到滚动视口，防止内容把页面顶出 384。
                const int available = m_scroll && m_scroll->viewport()
                    ? m_scroll->viewport()->width() : 0;
                if (available > 0)
                    m_roiModeGridHolder->setMaximumWidth(std::max(80, available - 10));
                m_roiModeGrid->activate();
                m_roiModeGridHolder->updateGeometry();
            }
            // 隐藏横向滚动条仍可能保留偏移（ensureWidgetVisible 会改 value），强制归零。
            if (m_scroll && m_scroll->horizontalScrollBar())
                m_scroll->horizontalScrollBar()->setValue(0);
            continue;
        }
        if (!m_roiModeButtons.isEmpty()
            && (fieldId == "roi-shape" || fieldId == "roi-tool"
                || fieldId == "roi-family" || fieldId == "roi-grow-mode"))
            continue;
        if (fieldId != "roi-shape" && fieldId != "roi-tool" && fieldId != "roi-family"
            && fieldId != "roi-grow-mode" && fieldId != "roi-adaptive-mode") continue;
        for (auto* button : widgets.modes->buttons()) {
            if (button->property("forceHidden").toBool()) { button->setVisible(false); continue; }
            button->setVisible(RoiModeVisible(fieldId, button->property("fieldValue").toString(),
                    objectShape, rank, hasObject));
        }
        // FlowLayout 缓存了行高；切换档位/模式后必须失效并重新计算，否则按钮行会塌成 0 高或溢出。
        QWidget* container = nullptr;
        for (auto* button : widgets.modes->buttons())
            if (button->parentWidget()) { container = button->parentWidget(); break; }
        if (container) {
            // 以滚动视口宽度作为换行上限：页面内容可能因其他行更宽，按钮行不能跟着溢出。
            const int available = m_scroll && m_scroll->viewport() ? m_scroll->viewport()->width() : 0;
            if (available > 0) container->setMaximumWidth(std::max(80, available - 10));
            if (auto* layout = container->layout()) { layout->invalidate(); layout->activate(); }
            // 用视口宽度直接算行高：容器的 width() 在布局完成前仍是旧值。
            const int layoutWidth = available > 0 ? std::max(80, available - 10) : container->width();
            if (layoutWidth > 0) container->setMinimumHeight(container->heightForWidth(layoutWidth));
            container->updateGeometry();
        }
    }
}
void PrototypePage::SetBodyEnabled(bool enabled)
{
    if (m_body) m_body->setEnabled(enabled);
}
void PrototypePage::SetGroupVisible(const QString& title, bool visible)
{
    if (auto* group = m_groupByTitle.value(title)) group->setVisible(visible);
}
QString PrototypePage::CatalogRefFor(const QString& ref) const
{
    if (!m_panel || ref.isEmpty()) return ref;
    DataRevisionRef parsed;
    try { parsed = GetRef(ref); } catch (const std::exception&) { return ref; }
    if (const auto session = m_panel->GetSession())
        for (const auto& roi : session->GetRoiDescriptors(true))
            if (roi.revision.entityId == parsed.entityId) return GetRefText(roi.revision);
    return ref;
}
bool PrototypePage::FieldEmpty(const QString& fieldId) const
{
    for (const auto& widgets : m_fields) {
        if (widgets.fieldId != fieldId) continue;
        // 导入页是隐藏表单模型：行不可见不代表字段为空。
        if (!widgets.row || (!widgets.row->isVisible()
                && m_spec.id != QStringLiteral("import"))) return true;
        if (widgets.text) return widgets.text->text().trimmed().isEmpty();
        if (widgets.combo) return widgets.combo->currentData().toString().isEmpty();
        if (widgets.matrix) return widgets.matrix->toPlainText().trimmed().isEmpty();
        if (!widgets.vector.isEmpty()) {
            for (auto* edit : widgets.vector)
                if (edit->text().trimmed().isEmpty()) return true;
        }
        return false;
    }
    return true;
}
void PrototypePage::SetFooterButtonVisible(const QString& id, bool visible)
{
    if (visible) m_footerHostHidden.remove(id);
    else m_footerHostHidden.insert(id);
    if (auto* button = m_footerButtons.value(id)) button->setVisible(visible);
}
void PrototypePage::UpdateFooterState()
{
    // 空态：主按钮禁用并显示红字前置条件提示；填好后提示消失、按钮恢复。
    // with when 的提示/必填只在对应模式（如环校正/组合）下生效。
    const auto ready = [this](const QStringList& requires) {
        for (const auto& id : requires) if (FieldEmpty(id)) return false;
        return true;
    };
    for (auto it = m_footerLabels.begin(); it != m_footerLabels.end(); ++it) {
        bool satisfied = true, applies = true;
        for (const auto& button : m_spec.footer)
            if (button.id == it.key()) {
                applies = button.when.isEmpty() || MatchesWhen(button.when);
                satisfied = ready(button.requires);
                break;
            }
        it.value()->setVisible(applies && !satisfied && !it.value()->text().isEmpty());
    }
    for (auto it = m_footerButtons.begin(); it != m_footerButtons.end(); ++it) {
        for (const auto& button : m_spec.footer) {
            if (button.id != it.key()) continue;
            if (m_footerHostHidden.contains(it.key())) { it.value()->setVisible(false); break; }
            const bool applies = button.when.isEmpty() || MatchesWhen(button.when);
            // hidden 表示仅编辑态出现（姿态页确认/取消）；默认态不占位。
            it.value()->setVisible(applies && (!button.hidden || (m_spec.id == "pose" && m_poseEditing)));
            QString reason = button.disabledReason;
            QString action = button.action;
            if (button.extra.contains("__fromField")) {
                const auto mode = m_values.value(button.extra.value("__fromField").toString()).toString();
                action = button.extra.value("__map").toObject().value(mode).toString(mode);
            }
            if (reason.isEmpty() && button.id == "import-action") {
                // 导入页唯一真值：忙/会话阻断只约束页脚动作；顶栏“打开”仍可浏览选择。
                reason = GetImportBlockedReason();
            } else if (reason.isEmpty() && m_panel && !action.isEmpty() && action != "report"
                && m_spec.id != "alignment" && m_spec.id != "artifact") {
                reason = m_panel->GetUiActionDisabledReason(action);
            }
            if (reason.isEmpty() && applies && !ready(button.requires))
                reason = QStringLiteral("请先填写所需参数。");
            it.value()->setEnabled(reason.isEmpty());
            it.value()->setToolTip(reason.isEmpty() ? button.tooltip : reason);
            break;
        }
    }
    if (m_spec.id == "import") {
        // 限流提示常驻在页脚，不写入临时状态行；原因消失即隐藏，不保留旧文案。
        const auto blocked = GetImportBlockedReason();
        if (auto* hint = m_footerLabels.value("import-limit-hint")) {
            hint->setText(blocked.isEmpty() ? QString() : QStringLiteral("导入暂不可用：%1").arg(blocked));
            hint->setVisible(!blocked.isEmpty());
            if (!blocked.isEmpty() && m_footer) m_footer->setVisible(true);
        }
    }
    if (m_spec.id == "pose") {
        if (auto* begin = m_footerButtons.value("pose-begin")) begin->setVisible(!m_poseEditing);
        for (const auto* id : {"pose-confirm", "pose-cancel"})
            if (auto* item = m_footerButtons.value(id)) item->setEnabled(!m_poseSubmitting);
        if (auto* undo = m_footerButtons.value("pose-undo")) {
            undo->setEnabled(m_poseHasUndo && !m_poseSubmitting);
            undo->setToolTip(m_poseHasUndo ? QString() : QStringLiteral("当前没有可撤销的姿态调整。"));
        }
    }
    if (m_panel && (m_spec.id == "alignment" || m_spec.id == "artifact")) {
        const auto state = m_panel->GetObservedState();
        const auto enable = [&](const char* id, const QString& action, const QString& localReason = {}) {
            if (auto* item = m_footerButtons.value(id)) {
                auto reason = m_panel->GetUiActionDisabledReason(action);
                if (reason.isEmpty()) reason = localReason;
                if (reason.isEmpty() && m_panel->GetHasPending()) reason = QStringLiteral("当前任务未完成，请等待或取消。");
                item->setEnabled(reason.isEmpty());
                item->setToolTip(reason);
            }
        };
        if (m_spec.id == "alignment") {
            enable("alignment-run", "ImportReference", m_referenceDocumentPath.isEmpty()
                ? QStringLiteral("请先通过“打开参考文件…”选择参考文档。") : QString());
            const auto resultRequired = state["hasMeasurementAlignment"].toBool() ? QString()
                : QStringLiteral("请选择可用的对齐结果。");
            auto inspectRequired = resultRequired;
            if (inspectRequired.isEmpty() && FieldEmpty("inspect-roi"))
                inspectRequired = QStringLiteral("请选择测量选区。");
            enable("alignment-inspect", "InspectGeometry", inspectRequired);
            const auto deviationRequired = state["hasDeviationAlignment"].toBool() ? QString()
                : QStringLiteral("需要包含名义网格的有效对齐结果。");
            enable("alignment-deviation", "EvaluateSurface", deviationRequired);
            if (m_values.value("alignment-tabs") == "volume") {
                auto parameters = Collect("EvaluateVoxelVolume", true);
                const auto reason = m_panel->validateAction
                    ? m_panel->validateAction("EvaluateVoxelVolume", parameters) : QString();
                enable("alignment-volume", "EvaluateVoxelVolume", reason);
            }
            // 偏差导出只依赖最近一次成功测量记录，不新增业务请求或结果来源。
            if (auto* exportDeviation = m_footerButtons.value("alignment-export-deviation")) {
                const bool exportable = HasExportableDeviation();
                const bool idle = !m_panel->GetHasPending();
                exportDeviation->setEnabled(exportable && idle);
                exportDeviation->setToolTip(exportable ? QString()
                    : QStringLiteral("请先计算表面偏差。"));
            }
        } else {
            const auto method = m_values.value("artifact-methods").toString();
            const auto action = method == "diffusion" ? "Diffusion" : method == "smooth" ? "Combined" : "Ring";
            enable("artifact-generate", action);
        }
    }
    if (m_spec.id == "artifact" && m_panel) {
        const auto state=m_panel->GetObservedState();
        const bool hasCandidate=state["hasCandidate"].toBool();
        SetLabelText("artifact-candidates", !hasCandidate ? QStringLiteral("无候选")
            : state["isCandidateCurrent"].toBool() ? QStringLiteral("校正候选已就绪")
                                                   : QStringLiteral("校正候选已过期"));
        const bool canResolve=hasCandidate && !m_panel->GetHasPending();
        if (auto* publish=m_footerButtons.value("artifact-publish")) {
            publish->setVisible(hasCandidate);
            const auto reason = m_panel->GetUiActionDisabledReason("Commit");
            publish->setEnabled(canResolve && reason.isEmpty());
            publish->setToolTip(reason);
        }
        if (auto* discard=m_footerButtons.value("artifact-discard")) {
            discard->setVisible(hasCandidate);
            const auto reason = m_panel->GetUiActionDisabledReason("Discard");
            discard->setEnabled(canResolve && reason.isEmpty());
            discard->setToolTip(reason);
        }
    }
    // 裁切：确认按钮只在预览节点生成后可用，保存 ROI 只在结果发布后可用。
    if (m_spec.id == "crop") {
        // 形状或保留方式为中性时不生成预览；勾选变化会自动触发预览，按钮仅作手动重试。
        const bool hasShape = CropInputsReady();
        if (auto* item = m_footerButtons.value("crop-preview")) {
            item->setEnabled(hasShape && !m_cropPreviewing);
            item->setToolTip(!hasShape ? QStringLiteral("请勾选形状和保留方式。")
                : m_cropPreviewing ? QString("正在创建裁切预览…") : QString());
        }
        if (auto* item = m_footerButtons.value("crop-build")) {
            item->setEnabled(hasShape && m_cropPreviewReady && !m_cropPreviewing && !m_cropConfirming);
            item->setToolTip(!hasShape ? QStringLiteral("请勾选形状和保留方式。")
                : m_cropConfirming ? QString("正在等待视图收口并确认裁切预览…")
                : (m_cropPreviewing ? QStringLiteral("正在生成预览，稍后自动启用。") : QString()));
        }
        if (auto* item = m_footerButtons.value("crop-save-roi")) {
            item->setEnabled(m_cropConfirmed);
            item->setToolTip(m_cropConfirmed ? QString() : QString("先确认裁切结果后启用。"));
        }
        if (auto* item = m_footerButtons.value("crop-confirm")) {
            item->setEnabled(hasShape && m_cropPreviewReady && !m_cropPreviewing && !m_cropConfirming);
            item->setToolTip(m_cropConfirming ? QStringLiteral("正在确认裁切预览…")
                : (m_cropPreviewing ? QStringLiteral("正在生成预览，稍后自动启用。") : QString()));
        }
        if (auto* item = m_footerButtons.value("crop-cancel"))
            item->setEnabled(true);
    }
    if (m_spec.id == "part" && m_panel)
        if (auto* start = m_footerButtons.value("part-start"))
            start->setText(m_panel->GetObservedState()["hasCurrentParts"].toBool()
                ? QStringLiteral("重新分割") : QStringLiteral("开始分割"));
    // 零件编辑：预览候选就绪后才允许应用；切工具/改参数会重新置为未就绪。
    if (m_spec.id == "part") {
        if (auto* item = m_footerButtons.value("part-commit")) {
            if (!m_partPreviewReady && item->isEnabled()) {
                item->setEnabled(false);
                item->setToolTip(QStringLiteral("先预览修改并产生候选后再应用。"));
            }
        }
    }
    // ROI：编辑保存必须有目标且后端编辑会话已建立；运算执行只受进行中状态限制。
    if (m_spec.id == "roi") {
        // 固定“确认 / 取消”：确认按当前任务保存草稿或执行运算；取消始终可用。
        if (auto* item = m_footerButtons.value("roi-confirm")) {
            const bool editing = m_roiEditActive || m_values.value("roi-task").toString() == "edit";
            const bool enabled = IsPageActionEnabled("roi-confirm");
            item->setEnabled(enabled);
            item->setToolTip(enabled ? QString()
                : editing ? QStringLiteral("请等待编辑会话就绪。")
                : !OperationFamily().isEmpty() ? QStringLiteral("运算进行中，请等待结果。")
                : m_values.value("roi-task").toString() == "operation" ? QStringLiteral("请选择 ROI 运算。")
                : QStringLiteral("请选择创建模式。"));
        }
        if (auto* item = m_footerButtons.value("roi-cancel"))
            item->setEnabled(!m_roiOperationPending);
        if (auto* item = m_footerButtons.value("roi-save")) {
            // 只有创建模式允许无形状；编辑态取消勾选会恢复目标形状，保存修改不受影响。
            const bool creating = m_values.value("roi-task").toString("create") == "create";
            const bool hasShape = !m_values.value("roi-shape").toString().isEmpty();
            const bool enabled = !m_roiShapePending && !m_roiToolPending && (!creating || hasShape || m_roiToolDraft);
            item->setEnabled(enabled);
            item->setToolTip(enabled ? QString() : QStringLiteral("请选择形状。"));
        }
        if (auto* item = m_footerButtons.value("roi-save-edit")) {
            const bool hasTarget = !RoiFieldRef("roi-edit-target").isEmpty();
            const bool ready = IsPageActionEnabled("roi-save-edit");
            item->setEnabled(ready);
            item->setToolTip(ready ? QString()
                : !hasTarget ? QString("先选择要编辑的 ROI。")
                : m_roiEditRequested ? QString("正在打开所选 ROI 的编辑会话…")
                : QString("所选 ROI 的编辑会话不可用，请重新选择。"));
        }
        if (auto* item = m_footerButtons.value("roi-run")) {
            item->setEnabled(!m_roiOperationPending);
            item->setToolTip(m_roiOperationPending ? QString("运算进行中，请等待结果。") : QString());
        }
    }
}
void PrototypePage::RefreshReferences()
{
    if (!m_panel) return;
    const auto session = m_panel->GetSession();
    const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    const auto graph = m_panel->GetContext().workflow.getPublishedGraph
        ? m_panel->GetContext().workflow.getPublishedGraph() : QJsonObject{};
    ParameterChoices sources, labels, meshes, results, masks;
    QHash<QString, QJsonObject> nodes;
    for (const auto& value : graph["nodes"].toArray()) {
        const auto node = value.toObject();
        const auto ref = node["ref"].toString();
        if (ref.isEmpty()) continue;
        nodes.insert(ref, node);
        const auto type = node["type"].toString();
        // 内部辅助表面（含孔隙 void-surface）与表面选区网格不是用户可选表面，
        // 不能进入引用下拉或结果候选。
        if (type == "org.mvvcvtk.surface-mesh"
            && (node["isSurfaceSelectionMesh"].toBool() || node["isInternalAuxiliary"].toBool()))
            continue;
        // 引用下拉只显示可读名称；不拼接内部序号与修订哈希。
        const auto producer = node["producer"].toString();
        const auto surfaceOrdinal = node["surfaceOrdinal"].toInt();
        const auto label = node["isVolume"].toBool()
            ? (producer.contains("crop", Qt::CaseInsensitive) ? QStringLiteral("裁切体")
                : producer.contains("artifact", Qt::CaseInsensitive) ? QStringLiteral("校正体") : QStringLiteral("原始体"))
            : type == "org.mvvcvtk.surface-mesh"
                ? (surfaceOrdinal > 0 ? QStringLiteral("表面%1").arg(surfaceOrdinal)
                                      : QStringLiteral("表面"))
            : type.contains("label", Qt::CaseInsensitive) ? QStringLiteral("标签") : QStringLiteral("结果");
        // 掩膜引用的真实输入是标签图或二值掩膜；区域几何只是范围，不是掩膜。
        if (type == "org.mvvcvtk.label-map-3d" || type == "org.mvvcvtk.binary-mask-3d")
            masks.append({ref, type == "org.mvvcvtk.label-map-3d" ? QStringLiteral("标签图") : QStringLiteral("掩膜")});
        if (node["isVolume"].toBool()) sources.append({ref, label});
        else if (type.contains("label", Qt::CaseInsensitive)) labels.append({ref, label});
        else if (type == "org.mvvcvtk.surface-mesh") meshes.append({ref, label});
        else results.append({ref, label});
    }
    // 表面的来源体数据：真实图边是 generation -> mesh / generation -> volume
    // （generation 的 inputs 同时含网格与源体），不能从 mesh.parents 反推。
    QHash<QString, QString> meshSources;
    for (auto it = nodes.cbegin(); it != nodes.cend(); ++it) {
        if (it.value()["type"].toString()
            != QStringLiteral("org.mvvcvtk.surface-determination.generation")) continue;
        QString meshRef, sourceRef;
        for (const auto& parent : it.value()["parents"].toArray()) {
            const auto parentRef = parent.toString();
            const auto parentNode = nodes.value(parentRef);
            if (parentNode["isVolume"].toBool() && sourceRef.isEmpty()) sourceRef = parentRef;
            else if (parentNode["type"].toString() == QStringLiteral("org.mvvcvtk.surface-mesh")
                && meshRef.isEmpty()) meshRef = parentRef;
        }
        if (!meshRef.isEmpty() && !sourceRef.isEmpty()) meshSources.insert(meshRef, sourceRef);
    }
    ParameterChoices regions;
    if (session) {
        const auto source = descriptor ? descriptor->dataRevision : DataRevisionRef{};
        regions = GetRoiChoices(*session, source, m_panel->GetName() == "Roi");
    }
    for (const auto& group : m_spec.groups) {
        for (const auto& spec : group.fields) {
            if (spec.kinds.isEmpty()) continue;
            if (spec.type != "reference") continue;
            FieldWidgets* widgets = nullptr;
            for (auto& candidate : m_fields) if (candidate.fieldId == spec.id) { widgets = &candidate; break; }
            ParameterChoices options;
            QString kind;
            for (const auto& token : spec.kinds.split(' ', Qt::SkipEmptyParts)) {
                if (QStringList{"roi", "data", "mesh", "labels", "mask", "analysis", "result"}.contains(token)) {
                    kind = token;
                    break;
                }
            }
            if (kind == "roi") options = regions;
            else if (kind == "data") { options = sources; options.prepend({"current", "当前输入"}); }
            else if (kind == "mesh") { options = meshes; options.prepend({"surface", "当前有效测量表面"}); }
            else if (kind == "labels") { options = labels; options.prepend({"parts", "当前零件标签"}); }
            else if (kind == "mask") options = masks;
            else if (kind == "analysis" || kind == "result") { options = results; options.prepend({"current", "当前业务结果"}); }
            else continue;
            // 测厚表面只列当前 wall-source 对应体数据的同源表面：D1 产出的
            // 表面3 不得泄露进 D0 的下拉；alignment-source/target 与 ROI 表面
            // 仍保持全量网格（跨体对齐/选区能力不变）。
            if (m_spec.id == "wall" && spec.id == "wall-mesh" && !meshSources.isEmpty()) {
                DataRevisionRef sourceRef = descriptor ? descriptor->dataRevision : DataRevisionRef{};
                const auto sourceChoice = m_values.value("wall-source").toString();
                if (!sourceChoice.isEmpty() && sourceChoice != QStringLiteral("current")) {
                    try { sourceRef = GetRef(sourceChoice); }
                    catch (const std::exception&) { sourceRef = DataRevisionRef{}; }
                }
                if (GetDataRevisionRefValid(sourceRef)) {
                    const auto sourceText = GetRefText(sourceRef);
                    ParameterChoices filtered;
                    for (const auto& option : options)
                        if (option.first == QStringLiteral("surface")
                            || meshSources.value(option.first) == sourceText)
                            filtered.append(option);
                    options = filtered;
                    // 原选中项已被同源过滤淘汰时回落到默认的当前有效测量表面。
                    if (widgets && widgets->text) {
                        const auto selected = widgets->text->property("refId").toString();
                        if (!selected.isEmpty() && selected != QStringLiteral("surface")
                            && std::none_of(options.cbegin(), options.cend(),
                                [&](const auto& option) { return option.first == selected; }))
                            widgets->text->setProperty("refId", QStringLiteral("surface"));
                    }
                }
            }
            // 引用字段不再铺候选下拉，只保存候选供“从场景选取”使用并翻译显示名。
            QVector<QPair<QString, QString>> cached;
            cached.reserve(options.size());
            for (const auto& option : options) cached.append({option.first, option.second});
            m_referenceChoices.insert(spec.id, cached);
            if (!widgets || !widgets->text) continue;
            // 校正页的“灰度数据”默认指向当前输入；显示数据集名但提交 current。
            if (spec.id == "artifact-source" && widgets->text->property("refId").toString().isEmpty()) {
                widgets->text->setProperty("refId", "current");
                const auto name = descriptor
                    ? QString::fromStdString(descriptor->metadata.identity.datasetId) : QStringLiteral("当前输入");
                const QSignalBlocker blocker(widgets->text);
                widgets->text->setText(name);
                continue;
            }
            const auto ref = widgets->text->property("refId").toString();
            if (ref.isEmpty()) {
                SetReferenceState(spec.id, QStringLiteral("未选择"));
                continue;
            }
            SetReferenceState(spec.id, QStringLiteral("已选"));
            const auto display = ReferenceDisplayName(spec.id, ref);
            if (display == widgets->text->text()) continue;
            const QSignalBlocker blocker(widgets->text);
            widgets->text->setText(display);
        }
    }
}
void PrototypePage::ApplyField(const ProtoField& field, bool dispatch)
{
    if (!dispatch) return;
    // 姿态页的输入只更新本地预览；确认按钮才向前端提交一次。
    if (m_spec.id == "pose") { UpdatePosePreview(); return; }
    // 校正页参数只在“生成校正候选”时成组提交，键入时不发 Prepare。
    if (m_spec.id == "artifact") return;
    if (field.bindKind == "sliceCursor") {
        DispatchSlice(field.axisIndex);
        return;
    }
    const auto number = [this](const QString& id, double& value) {
        for (const auto& widgets : m_fields)
            if (widgets.fieldId == id && widgets.text) return ToNumber(widgets.text->text(), value);
        return false;
    };
    if (field.bindKind == "viewMode") {
        SendViewSet({{"viewId", "primary-3d"}, {"mode", m_values.value(field.id).toString()}});
        return;
    }
    if (field.bindKind == "viewQuality") {
        SendViewSet({{"viewId", "primary-3d"}, {field.bindPath, m_values.value(field.id).toString()}});
        return;
    }
    if (field.bindKind == "viewOpacity") {
        // 优先用完整精度值（滑杆/读回），显示文本仅作兜底。
        if (m_values.value(field.id).isDouble())
            SendViewSet({{"viewId", "primary-3d"}, {"opacity", m_values.value(field.id).toDouble()}});
        else {
            double value = 0.0;
            if (number(field.id, value)) SendViewSet({{"viewId", "primary-3d"}, {"opacity", value}});
        }
        return;
    }
    if (field.bindKind == "viewIso") {
        if (m_values.value(field.id).isDouble())
            SendViewSet({{"viewId", "primary-3d"}, {"iso", m_values.value(field.id).toDouble()}});
        else {
            double value = 0.0;
            if (number(field.id, value)) SendViewSet({{"viewId", "primary-3d"}, {"iso", value}});
        }
        return;
    }
    if (field.bindKind == "viewWindow") {
        const auto rawWindow = [this](const QString& id) -> std::optional<double> {
            const auto value = m_values.value(id);
            if (value.isDouble()) return value.toDouble();
            return std::nullopt;
        };
        const auto width = rawWindow("display-ww");
        const auto center = rawWindow("display-wc");
        if (!width || !center) {
            double widthFallback = 0.0, centerFallback = 0.0;
            if (!number("display-ww", widthFallback) || !number("display-wc", centerFallback)) {
                SetStatus("窗宽与窗位需为有限数值。", true);
                return;
            }
            for (const auto* viewId : {"slice-top-down", "slice-front-back", "slice-left-right"})
                SendViewSet({{"viewId", viewId}, {"windowLevel", QJsonArray{widthFallback, centerFallback}}});
            return;
        }
        // 窗宽窗位是切片灰度映射：后端只接受切片视图，三维等值面视图不适用。
        for (const auto* viewId : {"slice-top-down", "slice-front-back", "slice-left-right"})
            SendViewSet({{"viewId", viewId}, {"windowLevel", QJsonArray{*width, *center}}});
        return;
    }
    if (field.bindKind == "viewAxes") {
        SendViewSet({{"viewId", "primary-3d"}, {"axes", m_values.value(field.id).toBool()}});
        return;
    }
    // 多模式绑定（"Ring|Combined"）只把首个动作作为即时提交目标；
    // 其余动作在 footer 主按钮按当前模式收集。
    SendAction(field.bindAction.section('|', 0, 0), false);
}
void PrototypePage::SendViewSet(const QJsonObject& params)
{
    if (!m_panel) { SetStatus("当前页面暂不可用。", true); return; }
    try {
        // Set 的字段按视图模式互斥（ISO 与窗宽窗位），一次只提交改动项。
        m_panel->SendAction("Set", params);
    } catch (const std::exception& error) {
        SetStatus(QString::fromUtf8(error.what()), true);
    }
}
void PrototypePage::SendSliceAxes(bool visible)
{
    for (const auto* viewId : {"slice-top-down", "slice-front-back", "slice-left-right"})
        SendViewSet({{"viewId", viewId}, {"axes", visible}});
}
void PrototypePage::UpdatePoseScalarRange()
{
    if (m_spec.id != "pose") return;
    // 参考实现：滑杆固定 -10000..10000，平移 0.01/格、旋转 0.1°/格。
    const bool rotating = m_values.value("pose-mode").toString() == "rotate";
    const double limit = rotating ? 1000.0 : 100.0;
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != "pose-scalar") continue;
        double value = 0.0;
        const bool known = widgets.text && ToNumber(widgets.text->text(), value);
        for (auto* control : widgets.inputs) {
            auto* slider = qobject_cast<QSlider*>(control);
            if (!slider) continue;
            slider->setProperty("rangeMin", -limit);
            slider->setProperty("rangeMax", limit);
            if (!known) continue;
            const QSignalBlocker blocker(slider);
            slider->setValue(qBound(0, qRound((value + limit) / (2 * limit) * 10000.0), 10000));
        }
    }
}
bool PrototypePage::UpdatePosePreview()
{
    if (m_spec.id != "pose") return false;
    const auto fieldValue = [this](const QString& id, double& value) {
        for (const auto& widgets : m_fields)
            if (widgets.fieldId == id && widgets.text) return ToNumber(widgets.text->text(), value);
        return false;
    };
    // 位移按世界坐标 X/Y/Z 三个分量读取；切换模式后旧值仍参与合成。
    std::array<double, 3> translation{0.0, 0.0, 0.0};
    for (const auto& widgets : m_fields) {
        if (widgets.fieldId != "pose-translation") continue;
        if (widgets.vector.size() != 3) return false;
        for (int index = 0; index < 3; ++index)
            if (!ToNumber(widgets.vector[index]->text(), translation[index])) return false;
        break;
    }
    double scalar = 0.0;
    if (!fieldValue("pose-scalar", scalar)) return false;
    bool ok = false;
    const int axis = m_values.value("pose-axis").toString().toInt(&ok);
    if (!ok || axis < 0 || axis > 2) return false;
    std::array<double, 3> center{0.0, 0.0, 0.0};
    for (int index = 0; index < 3; ++index) {
        bool found = false;
        for (const auto& widgets : m_fields) {
            if (widgets.fieldId != "pose-center" || index >= widgets.vector.size()) continue;
            found = ToNumber(widgets.vector[index]->text(), center[index]);
            break;
        }
        if (!found) return false;
    }
    // 合成顺序：先绕世界中心旋转，再按世界坐标平移；T·R 的平移列即位移分量。
    Matrix4 delta = Identity4();
    for (int index = 0; index < 3; ++index) delta[index * 4 + 3] = translation[index];
    if (scalar != 0.0) delta = Multiply4(delta, RotationAbout(axis, scalar, center));
    const auto target = Multiply4(delta, m_poseCommitted);
    if (!std::all_of(target.begin(), target.end(), [](double value) { return std::isfinite(value); }))
        return false;
    m_poseTarget = target;
    const auto writeMatrix = [this](const QString& id, const Matrix4& matrix) {
        for (auto& widgets : m_fields) {
            if (widgets.fieldId != id || !widgets.matrix) continue;
            QStringList rows;
            for (int row = 0; row < 4; ++row) {
                QStringList values;
                for (int column = 0; column < 4; ++column)
                    values.append(QString::number(matrix[row * 4 + column], 'g', 12));
                rows.append(values.join(' '));
            }
            const QSignalBlocker blocker(widgets.matrix);
            widgets.matrix->setPlainText(rows.join('\n'));
            return;
        }
    };
    writeMatrix("pose-delta-matrix", delta);
    writeMatrix("pose-target-matrix", m_poseTarget);
    return true;
}
void PrototypePage::ResetPoseDraft()
{
    for (auto& widgets : m_fields) {
        if (widgets.fieldId == "pose-scalar" && widgets.text) {
            const QSignalBlocker blocker(widgets.text);
            widgets.text->setText("0");
            m_values.insert("pose-scalar", 0.0);
        }
        if (widgets.fieldId == "pose-translation") {
            for (auto* edit : widgets.vector) {
                const QSignalBlocker blocker(edit);
                edit->setText("0");
            }
            m_values.insert("pose-translation", QJsonArray{0.0, 0.0, 0.0});
        }
    }
    UpdatePoseScalarRange();
    UpdatePosePreview();
}
void PrototypePage::SyncPoseCommitted()
{
    // 编辑开始时从后端投影读取当前 modelToWorld，避免本地身份矩阵与真实姿态脱节。
    if (!m_panel) return;
    const auto views = m_panel->GetObservedState().value("projection").toObject().value("views").toArray();
    for (const auto& value : views) {
        const auto object = value.toObject();
        const auto view = object.value("view").toString();
        if (!view.isEmpty() && view != "primary-3d") continue;
        const auto matrix = object.value("modelToWorld").toArray();
        if (matrix.size() != 16) continue;
        Matrix4 next{};
        bool valid = true;
        for (int index = 0; index < 16 && valid; ++index) {
            if (!matrix[index].isDouble() || !std::isfinite(matrix[index].toDouble())) valid = false;
            else next[index] = matrix[index].toDouble();
        }
        if (!valid) continue;
        m_poseCommitted = next;
        m_poseTarget = next;
        return;
    }
}
void PrototypePage::FillPoseCenter()
{
    if (m_userEdited.contains("pose-center")) return;
    // 参考实现进入编辑时把旋转中心放到当前模型中心；这里由输入数据几何计算。
    const auto session = m_panel ? m_panel->GetSession() : std::shared_ptr<VtkAppHostSession>{};
    const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    if (!descriptor) return;
    const auto center = RoiDataCenter(*descriptor);
    SetVectorValue("pose-center", center);
    m_values.insert("pose-center", center);
}
std::optional<double> PrototypePage::ReadGapThresholdValue(const QString& fieldId) const
{
    for (const auto& widgets : m_fields) {
        if (widgets.fieldId != fieldId || !widgets.text) continue;
        // 自动写入且用户未改：显示文本可能只有 6 位有效数字，提交必须取完整 double。
        const auto& autoText = fieldId == QLatin1String("gap-ratio")
            ? m_gapAutoRatioText : m_gapAutoAbsoluteText;
        const bool autoActive = !autoText.isEmpty() && widgets.text->text() == autoText
            && !m_userEdited.contains(fieldId) && !m_dirtyFields.contains(fieldId);
        if (autoActive) {
            bool ok = false;
            const double full = widgets.text->property("fullNumericValue").toDouble(&ok);
            if (ok && std::isfinite(full)) return full;
        }
        double parsed = 0.0;
        if (!ToNumber(widgets.text->text(), parsed)) return std::nullopt;
        return parsed;
    }
    return std::nullopt;
}
void PrototypePage::SyncGapThreshold(const QString& sourceField, bool readback)
{
    if (m_spec.id != "gap" || !m_panel) return;
    const auto session = m_panel->GetSession();
    const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    const auto range = descriptor ? m_panel->GetGapScalarRange(*descriptor) : std::nullopt;
    if (!range) return;
    const auto [low, high] = *range;
    const auto find = [this](const QString& id) -> FieldWidgets* {
        for (auto& widgets : m_fields) if (widgets.fieldId == id) return &widgets;
        return nullptr;
    };
    auto* ratio = find("gap-ratio");
    auto* absolute = find("gap-absolute");
    auto* sliderField = find("gap-threshold-slider");
    if (!ratio || !ratio->text || !absolute || !absolute->text) return;
    const auto autoActive = [this](const QString& id, const QLineEdit* edit) {
        const auto& autoText = id == QLatin1String("gap-ratio")
            ? m_gapAutoRatioText : m_gapAutoAbsoluteText;
        return edit && !autoText.isEmpty() && edit->text() == autoText
            && !m_userEdited.contains(id) && !m_dirtyFields.contains(id);
    };
    QSlider* slider = nullptr;
    if (sliderField && !sliderField->inputs.isEmpty())
        slider = qobject_cast<QSlider*>(sliderField->inputs.first());
    // 自动默认阈值由同一完整值同时写入比例与绝对值；回读时无需再从显示文本推导，
    // 否则 6 位显示会把默认值截断/量化。滑杆仍按完整比例同步，避免停在旧位置。
    if (readback && autoActive("gap-ratio", ratio->text) && autoActive("gap-absolute", absolute->text)) {
        if (slider) {
            double valueRatio = 0.0;
            if (const auto value = ReadGapThresholdValue("gap-ratio"); value && *value >= 0.0 && *value <= 1.0)
                valueRatio = *value;
            const QSignalBlocker blocker(slider);
            slider->setValue(qBound(0, qRound(valueRatio * 10000.0), 10000));
        }
        return;
    }
    // Readback only overwrites the derived field, and leaves an in-progress edit there alone.
    // 空文本不是进行中的编辑：旧的 modified 标记不能阻止按完整值回填默认阈值。
    const auto* derived = sourceField == "gap-ratio" ? absolute->text : ratio->text;
    if (readback && (derived->hasFocus()
        || (!derived->text().trimmed().isEmpty() && derived->isModified()))) return;
    double valueRatio = 0.0;
    double iso = 0.0;
    if (sourceField == "gap-ratio") {
        const auto value = ReadGapThresholdValue("gap-ratio");
        if (!value || *value < 0.0 || *value > 1.0) return;
        valueRatio = *value;
        iso = low + valueRatio * (high - low);
        const auto text = QString::number(iso, 'g', 16);
        {
            const QSignalBlocker blocker(absolute->text);
            absolute->text->setText(text);
        }
        absolute->text->setProperty("fullNumericValue", iso);
        m_gapAutoAbsoluteText = text;
        m_gapThresholdMode = "DataRangeRatio";
        if (slider) { const QSignalBlocker blocker(slider); slider->setValue(qBound(0, qRound(valueRatio * 10000.0), 10000)); }
    } else if (sourceField == "gap-absolute") {
        const auto value = ReadGapThresholdValue("gap-absolute");
        if (!value) return;
        iso = *value;
        valueRatio = high > low ? (iso - low) / (high - low) : 0.0;
        const auto text = QString::number(valueRatio, 'g', 16);
        {
            const QSignalBlocker blocker(ratio->text);
            ratio->text->setText(text);
        }
        ratio->text->setProperty("fullNumericValue", valueRatio);
        m_gapAutoRatioText = text;
        m_gapThresholdMode = "AbsoluteValue";
        if (slider) { const QSignalBlocker blocker(slider); slider->setValue(qBound(0, qRound(qBound(0.0, valueRatio, 1.0) * 10000.0), 10000)); }
    } else return;
    // 模型值保存完整 double；显示文本只作投影。
    m_values.insert("gap-ratio", valueRatio);
    m_values.insert("gap-absolute", iso);
    if (!readback) {
        m_panel->SetParameterPatch("Start", {{"isoMode", m_gapThresholdMode},
            {"dataRangeRatio", valueRatio}, {"absoluteIsoValue", iso}});
        m_panel->GetGrayStatisticsWidget()->UpdateMarkerValue("iso", iso);
    }
}
void PrototypePage::SyncGapThresholdFromSlider(int position)
{
    if (m_spec.id != "gap") return;
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != "gap-ratio" || !widgets.text) continue;
        {
            const QSignalBlocker blocker(widgets.text);
            widgets.text->setText(FormatFieldNumber(qBound(0, position, 10000) / 10000.0, false));
        }
        break;
    }
    SyncGapThreshold("gap-ratio");
}
void PrototypePage::SetGapEstimateFeedback(const QString& text)
{
    if (!m_panel) return;
    if (!text.isEmpty()) {
        m_panel->SetFeedback(text);
        return;
    }
    // 只清理本页写入的等待文案，不覆盖业务步骤/其它模块的反馈。
    if (m_panel->GetFeedback() == GapEstimateFeedbackText()) m_panel->SetFeedback(QString());
}
void PrototypePage::ResetGapPeakEstimate(bool cancelPendingStart)
{
    if (cancelPendingStart && m_gapStartPendingEstimate) {
        m_gapStartPendingEstimate = false;
        SetGapEstimateFeedback(QString());
    }
    if (m_gapPeakRunning && m_panel) {
        try { m_panel->CancelBackgroundReadTask(); }
        catch (const std::exception&) {}
    }
    // 代次失效：即使工作函数不响应取消，稍后到达的结果也不会再匹配当前页。
    ++m_gapPeakSerial;
    m_gapPeakRunning = false;
    m_gapPeakCompleted = false;
    m_gapPeakAvailable = false;
    m_gapPeakMessage.clear();
    m_gapPeakSource = DataRevisionRef{};
    // 换源/无输入：旧源的默认阈值不得跨源复用，等新范围重新写入 0.5 中点。
    ResetGapAutoThresholdTracking();
}
void PrototypePage::RequestGapPeakEstimate()
{
    if (m_spec.id != "gap" || !m_panel) return;
    if (m_gapPeakRunning || m_gapPeakCompleted) return;
    const auto session = m_panel->GetSession();
    const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    if (!input) return;
    std::function<QJsonObject(const ReadTaskContext&)> work;
    if (m_gapPeakWorkOverride) {
        work = m_gapPeakWorkOverride;
    } else {
        const auto reference = std::dynamic_pointer_cast<ReferenceDataSource>(
            m_panel->GetContext().runtime.GetTestFeature("manual.reference-input"));
        if (!reference) {
            // 没有可信读取入口时保持既有范围默认值，开始检测不等待不存在的任务。
            m_gapPeakCompleted = true;
            return;
        }
        try { work = reference->CreateGapPeakEstimateTask(input->dataRevision); }
        catch (const std::exception& error) {
            m_gapPeakCompleted = true;
            m_gapPeakMessage = QString::fromUtf8(error.what());
            return;
        }
    }
    const auto serial = ++m_gapPeakSerial;
    m_gapPeakRunning = true;
    m_gapPeakCompleted = false;
    m_gapPeakAvailable = false;
    m_gapPeakMessage.clear();
    const QPointer<PrototypePage> page(this);
    try {
        ReadTaskConfig config;
        // 峰估只影响默认值；超时/失败都回退到既有范围默认，不阻塞开始检测。
        config.timeout = std::chrono::minutes(5);
        m_panel->StartBackgroundReadTask(std::move(work),
            [page, serial](bool succeeded, const QJsonObject& result) {
                if (page) page->FinishGapPeakEstimate(serial, succeeded, result);
            }, config);
    } catch (const std::exception& error) {
        m_gapPeakRunning = false;
        m_gapPeakCompleted = true;
        m_gapPeakMessage = QString::fromUtf8(error.what());
    }
}
void PrototypePage::ClearGapAutoMeanTracking(const QString& fieldId)
{
    if (fieldId == QLatin1String("gap-background")) m_gapAutoBackgroundText.clear();
    else if (fieldId == QLatin1String("gap-material")) m_gapAutoMaterialText.clear();
    else return;
    if (auto* widgets = FindFieldWidgets(fieldId); widgets && widgets->text)
        widgets->text->setProperty("fullNumericValue", QVariant());
}
void PrototypePage::ResetGapAutoMeanTracking()
{
    const std::array<std::pair<const char*, QString*>, 2> fields{{
        {"gap-background", &m_gapAutoBackgroundText},
        {"gap-material", &m_gapAutoMaterialText}}};
    for (const auto& [id, autoText] : fields) {
        const auto fieldId = QString::fromLatin1(id);
        if (auto* widgets = FindFieldWidgets(fieldId); widgets && widgets->text) {
            widgets->text->setProperty("fullNumericValue", QVariant());
            if (!m_userEdited.contains(fieldId) && !m_dirtyFields.contains(fieldId)
                && autoText && !autoText->isEmpty() && widgets->text->text() == *autoText) {
                const QSignalBlocker blocker(widgets->text);
                widgets->text->clear();
                // 清理不是用户编辑：旧的 modified 标记不得再阻止默认值回填/回读。
                widgets->text->setModified(false);
                m_values.remove(fieldId);
                // 旧源的自动均值不得留在 Start 草稿里；新值由峰估/回退静默回填。
                if (m_panel) {
                    const auto key = fieldId == QLatin1String("gap-background")
                        ? QStringLiteral("backgroundMean") : QStringLiteral("materialMean");
                    m_panel->UpdateActionDraftSilently(QStringLiteral("Start"),
                        {{key, QJsonValue()}});
                }
            }
        }
        if (autoText) autoText->clear();
    }
}
void PrototypePage::ResetGapAutoThresholdTracking()
{
    const std::array<std::pair<const char*, QString*>, 2> fields{{
        {"gap-ratio", &m_gapAutoRatioText},
        {"gap-absolute", &m_gapAutoAbsoluteText}}};
    for (const auto& [id, autoText] : fields) {
        const auto fieldId = QString::fromLatin1(id);
        if (auto* widgets = FindFieldWidgets(fieldId); widgets && widgets->text) {
            widgets->text->setProperty("fullNumericValue", QVariant());
            if (!m_userEdited.contains(fieldId) && !m_dirtyFields.contains(fieldId)
                && autoText && !autoText->isEmpty() && widgets->text->text() == *autoText) {
                const QSignalBlocker blocker(widgets->text);
                widgets->text->clear();
                // 清理不是用户编辑：旧的 modified 标记不得再阻止默认值回填/回读。
                widgets->text->setModified(false);
                m_values.remove(fieldId);
            }
        }
        if (autoText) autoText->clear();
    }
}
double PrototypePage::ReadGapMeanValue(const QString& fieldId, double fallback) const
{
    for (const auto& widgets : m_fields) {
        if (widgets.fieldId != fieldId || !widgets.text) continue;
        // 手改/聚焦/脏字段以当前控件文本为准；解析失败才退回已提交的完整值。
        const bool edited = m_userEdited.contains(fieldId) || m_dirtyFields.contains(fieldId)
            || widgets.text->hasFocus();
        if (edited) {
            double parsed = 0.0;
            if (ToNumber(widgets.text->text(), parsed) && std::isfinite(parsed)) return parsed;
        }
        break;
    }
    const auto stored = m_values.value(fieldId);
    if (stored.isDouble() && std::isfinite(stored.toDouble())) return stored.toDouble();
    return fallback;
}
void PrototypePage::ApplyGapThresholdDefault(double peakIso, double backgroundMean, double materialMean)
{
    if (m_spec.id != "gap" || !m_panel || !std::isfinite(peakIso)) return;
    // 均值与阈值一起写入 Start 草稿：切页/刷新后的直方图标线不再退回 scalarRange 端点，
    // 且用户正在浏览其它动作时不会被强行切回 Start 或抢走焦点。
    QJsonObject draft{{"backgroundMean", backgroundMean}, {"materialMean", materialMean}};
    // 用户已手改比例/绝对值（或正在编辑）时，后台默认阈值绝不覆盖用户输入。
    // 非空的非自动文本（含直方图拖动回填）同样视为用户输入。
    bool thresholdEditable = true;
    for (const auto* id : {"gap-ratio", "gap-absolute"}) {
        const QString field = QString::fromLatin1(id);
        if (m_userEdited.contains(field) || m_dirtyFields.contains(field)) { thresholdEditable = false; break; }
        auto* widgets = FindFieldWidgets(field);
        if (!widgets || !widgets->text) continue;
        if (widgets->text->hasFocus()
            || (!widgets->text->text().trimmed().isEmpty() && widgets->text->isModified())) {
            thresholdEditable = false;
            break;
        }
        const auto& autoText = id == QLatin1String("gap-ratio")
            ? m_gapAutoRatioText : m_gapAutoAbsoluteText;
        const bool ours = autoText.isEmpty()
            ? widgets->text->text().trimmed().isEmpty()
            : widgets->text->text() == autoText;
        if (!widgets->text->text().trimmed().isEmpty() && !ours) { thresholdEditable = false; break; }
    }
    auto* ratio = FindFieldWidgets("gap-ratio");
    auto* absolute = FindFieldWidgets("gap-absolute");
    if (!ratio || !ratio->text || !absolute || !absolute->text) return;
    const auto session = m_panel->GetSession();
    const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    if (!descriptor) return;
    if (!thresholdEditable) {
        // 阈值保持用户输入；只把生效均值静默补进草稿（不切换动作、不抢焦点）。
        m_panel->UpdateActionDraftSilently(QStringLiteral("Start"), draft);
        return;
    }
    // 比例的有效域与直方图横轴/提交校验同源；适配器缺省时退回标量范围。
    double low = descriptor->scalarRange[0];
    double high = descriptor->scalarRange[1];
    if (const auto range = m_panel->GetGapScalarRange(*descriptor)) {
        low = (*range)[0];
        high = (*range)[1];
    }
    double valueRatio = 0.5;
    bool useAbsolute = false;
    if (std::isfinite(low) && std::isfinite(high) && high > low) {
        valueRatio = (peakIso - low) / (high - low);
        // 双峰均值本应在有效域内；越界时绝对值模式保真，不把比例夹到端点后失真。
        useAbsolute = !std::isfinite(valueRatio) || valueRatio < 0.0 || valueRatio > 1.0;
    } else {
        useAbsolute = true;
    }
    // 比例显示只作投影：越界/绝对值模式下夹到 [0,1]，提交仍取完整 double。
    const double ratioForField = useAbsolute ? qBound(0.0, valueRatio, 1.0) : valueRatio;
    const auto ratioText = QString::number(ratioForField, 'g', 16);
    const auto absoluteText = QString::number(peakIso, 'g', 16);
    {
        const QSignalBlocker blocker(ratio->text);
        ratio->text->setText(ratioText);
    }
    ratio->text->setProperty("fullNumericValue", ratioForField);
    m_gapAutoRatioText = ratioText;
    {
        const QSignalBlocker blocker(absolute->text);
        absolute->text->setText(absoluteText);
    }
    absolute->text->setProperty("fullNumericValue", peakIso);
    m_gapAutoAbsoluteText = absoluteText;
    m_values.insert("gap-ratio", ratioForField);
    m_values.insert("gap-absolute", peakIso);
    m_gapThresholdMode = useAbsolute ? "AbsoluteValue" : "DataRangeRatio";
    if (auto* sliderField = FindFieldWidgets("gap-threshold-slider");
        sliderField && !sliderField->inputs.isEmpty()) {
        if (auto* slider = qobject_cast<QSlider*>(sliderField->inputs.first())) {
            const QSignalBlocker blocker(slider);
            slider->setValue(qBound(0, qRound(ratioForField * 10000.0), 10000));
        }
    }
    // 默认发起的 Start 必须真实使用该阈值：完整 double 同时落到比例与绝对值口径。
    draft["isoMode"] = m_gapThresholdMode;
    draft["dataRangeRatio"] = ratioForField;
    draft["absoluteIsoValue"] = peakIso;
    m_panel->UpdateActionDraftSilently(QStringLiteral("Start"), draft);
    if (auto* statistics = m_panel->GetGrayStatisticsWidget())
        statistics->UpdateMarkerValue("iso", peakIso);
}
void PrototypePage::ApplyGapFallbackThresholdDefault()
{
    if (m_spec.id != "gap" || !m_panel) return;
    const auto session = m_panel->GetSession();
    const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    if (!descriptor) return;
    // 单峰/无可靠双峰：干净回退到当前有效标量范围中点（比例 0.5）。
    double low = descriptor->scalarRange[0];
    double high = descriptor->scalarRange[1];
    if (const auto range = m_panel->GetGapScalarRange(*descriptor)) {
        low = (*range)[0];
        high = (*range)[1];
    }
    if (!std::isfinite(low) || !std::isfinite(high) || !(high > low)) return;
    // 生效均值以字段当前值为准（手改优先）；未改时与预填/已应用估算一致。
    const double background = ReadGapMeanValue(QStringLiteral("gap-background"),
        descriptor->scalarRange[0]);
    const double material = ReadGapMeanValue(QStringLiteral("gap-material"),
        descriptor->scalarRange[1]);
    ApplyGapThresholdDefault(low + 0.5 * (high - low), background, material);
}
void PrototypePage::ApplyGapHistogramMarkerEdit(const QString& key, double value)
{
    if (m_spec.id != "gap" || !std::isfinite(value)) return;
    const auto setField = [this](const QString& id, double number) {
        for (auto& widgets : m_fields) {
            if (widgets.fieldId != id || !widgets.text) continue;
            // 拖动等效手改：17 位文本可往返完整 double，并同步 fullNumericValue。
            const QSignalBlocker blocker(widgets.text);
            widgets.text->setText(QString::number(number, 'g', 17));
            widgets.text->setProperty("fullNumericValue", number);
            widgets.text->setModified(false);
            m_values.insert(id, number);
            return;
        }
    };
    const auto markEdited = [this](const QString& id) {
        m_userEdited.insert(id);
        m_dirtyFields.remove(id);
    };
    if (key == QLatin1String("backgroundMean") || key == QLatin1String("materialMean")) {
        const auto fieldId = key == QLatin1String("backgroundMean")
            ? QStringLiteral("gap-background") : QStringLiteral("gap-material");
        ClearGapAutoMeanTracking(fieldId);
        markEdited(fieldId);
        setField(fieldId, value);
        return;
    }
    if (key != QLatin1String("iso")) return;
    const auto session = m_panel ? m_panel->GetSession() : std::shared_ptr<VtkAppHostSession>{};
    const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    double low = descriptor ? descriptor->scalarRange[0] : 0.0;
    double high = descriptor ? descriptor->scalarRange[1] : 0.0;
    if (descriptor)
        if (const auto range = m_panel->GetGapScalarRange(*descriptor)) {
            low = (*range)[0];
            high = (*range)[1];
        }
    const double ratio = std::isfinite(low) && std::isfinite(high) && high > low
        ? (value - low) / (high - low) : 0.5;
    m_gapAutoRatioText.clear();
    m_gapAutoAbsoluteText.clear();
    markEdited(QStringLiteral("gap-ratio"));
    markEdited(QStringLiteral("gap-absolute"));
    setField(QStringLiteral("gap-ratio"), qBound(0.0, ratio, 1.0));
    setField(QStringLiteral("gap-absolute"), value);
    if (auto* sliderField = FindFieldWidgets("gap-threshold-slider");
        sliderField && !sliderField->inputs.isEmpty()) {
        if (auto* slider = qobject_cast<QSlider*>(sliderField->inputs.first())) {
            const QSignalBlocker blocker(slider);
            slider->setValue(qBound(0, qRound(qBound(0.0, ratio, 1.0) * 10000.0), 10000));
        }
    }
}
void PrototypePage::ApplyGapPeakDefaults(const QJsonObject& result)
{
    const double background = result.value("backgroundMean").toDouble(
        std::numeric_limits<double>::quiet_NaN());
    const double material = result.value("materialMean").toDouble(
        std::numeric_limits<double>::quiet_NaN());
    if (!std::isfinite(background) || !std::isfinite(material) || !(material > background)) return;
    const auto apply = [this](const QString& id, double value, QString& autoText) {
        // 手改优先：用户已经改过的字段永不被后台结果覆盖。
        if (m_userEdited.contains(id) || m_dirtyFields.contains(id)) return;
        for (auto& widgets : m_fields) {
            if (widgets.fieldId != id || !widgets.text || widgets.text->hasFocus()) continue;
            // 非空的非自动文本（直方图拖动/宿主回填）同样是用户输入，不得覆盖。
            const bool ours = autoText.isEmpty() ? widgets.text->text().trimmed().isEmpty()
                                                 : widgets.text->text() == autoText;
            if (!widgets.text->text().trimmed().isEmpty() && !ours) return;
            const QSignalBlocker blocker(widgets.text);
            const auto text = QString::number(value, 'g', 6);
            widgets.text->setText(text);
            // 显示 6 位，提交取 fullNumericValue 的完整 double；m_values 同步存完整值。
            widgets.text->setProperty("fullNumericValue", value);
            m_values.insert(id, value);
            autoText = text;
            return;
        }
    };
    apply(QStringLiteral("gap-background"), background, m_gapAutoBackgroundText);
    apply(QStringLiteral("gap-material"), material, m_gapAutoMaterialText);
    // 双峰中点作为默认检出阈值；用户手改的均值以当前控件文本为准，表单与提交保持一致。
    const double effectiveBackground = ReadGapMeanValue(QStringLiteral("gap-background"), background);
    const double effectiveMaterial = ReadGapMeanValue(QStringLiteral("gap-material"), material);
    if (std::isfinite(effectiveBackground) && std::isfinite(effectiveMaterial)
        && effectiveMaterial > effectiveBackground) {
        // 直方图标线：均值用生效值（手改优先），阈值线与 Start 草稿在下方默认阈值写入中同步。
        if (auto* statistics = m_panel->GetGrayStatisticsWidget()) {
            statistics->UpdateMarkerValue("backgroundMean", effectiveBackground);
            statistics->UpdateMarkerValue("materialMean", effectiveMaterial);
        }
        ApplyGapThresholdDefault(0.5 * (effectiveBackground + effectiveMaterial),
            effectiveBackground, effectiveMaterial);
    }
}
void PrototypePage::FinishGapPeakEstimate(quint64 serial, bool succeeded, const QJsonObject& result)
{
    if (serial != m_gapPeakSerial || !m_gapPeakRunning) return;
    m_gapPeakRunning = false;
    m_gapPeakCompleted = true;
    // 结果源必须仍是当前输入；切源后旧回调已由代次抑制，这里再核一次修订。
    const auto session = m_panel ? m_panel->GetSession() : std::shared_ptr<VtkAppHostSession>{};
    const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    const auto resultSource = result.value("source").toString();
    if (!input || (!resultSource.isEmpty() && resultSource != GetRefText(input->dataRevision))) {
        m_gapPeakAvailable = false;
        return;
    }
    m_gapPeakAvailable = succeeded && result.value("isAvailable").toBool();
    m_gapPeakMessage = result.value("message").toString();
    if (m_gapPeakAvailable) {
        ApplyGapPeakDefaults(result);
    } else if (succeeded) {
        // 单峰/无可靠双峰：默认阈值干净回退到有效范围中点（0.5），直方图线同步。
        ApplyGapFallbackThresholdDefault();
        SetStatus(QStringLiteral("未能可靠区分背景/材料灰度，已沿用默认值；请手动调整。"), true);
    }
    if (m_gapStartPendingEstimate) ResumeGapStartAfterPeakEstimate();
}
bool PrototypePage::GapThresholdUserEdited() const
{
    for (const auto* id : {"gap-ratio", "gap-absolute", "gap-background", "gap-material"}) {
        const QString field = QString::fromLatin1(id);
        if (m_userEdited.contains(field) || m_dirtyFields.contains(field)) return true;
    }
    return false;
}
bool PrototypePage::DeferGapStartUntilPeakEstimate()
{
    // 用户已经手改阈值：立即按用户输入发送，不等待后台默认值。
    if (GapThresholdUserEdited()) return false;
    if (m_gapPeakCompleted) return false;
    if (m_gapStartPendingEstimate) {
        // 重复点击不重复排队；提示保持可见。
        SetGapEstimateFeedback(GapEstimateFeedbackText());
        return true;
    }
    if (!m_gapPeakRunning) RequestGapPeakEstimate();
    if (!m_gapPeakRunning) return false;
    m_gapStartPendingEstimate = true;
    SetGapEstimateFeedback(GapEstimateFeedbackText());
    return true;
}
void PrototypePage::ResumeGapStartAfterPeakEstimate()
{
    if (!m_gapStartPendingEstimate || m_gapPeakRunning) return;
    m_gapStartPendingEstimate = false;
    SetGapEstimateFeedback(QString());
    if (!m_panel || m_panel->GetContext().workflow.GetIsClosing()) return;
    // 默认值投影先落屏，再走与页脚按钮相同的提交链。
    QTimer::singleShot(0, this, [this] {
        if (!m_panel || m_gapStartPendingEstimate) return;
        if (!isVisible()) return;
        SendAction("Start", true);
    });
}
QJsonObject PrototypePage::CollectForTest(const QString& action, bool* isValid) const
{
    // 隐藏的导入表单模型没有可见行；按全部规范字段收集，保持弹窗/测试同一提交语义。
    auto params = Collect(action, m_spec.id != QStringLiteral("import"));
    if (isValid) *isValid = !m_collectInvalid;
    return params;
}
QJsonObject PrototypePage::CollectForTest(const QString& action, bool* isValid, bool visibleOnly) const
{
    auto params = Collect(action, visibleOnly);
    if (isValid) *isValid = !m_collectInvalid;
    return params;
}
QJsonObject PrototypePage::GetFieldConfigForTest(const QString& fieldId) const
{
    for (const auto& group : m_spec.groups)
        for (const auto& field : group.fields)
            if (field.id == fieldId)
                return {{"kinds", field.kinds}, {"trailingButton", field.trailingButton},
                    {"trailingAction", field.trailingAction},
                    {"trailingConstant", field.trailingConstant}};
    return {};
}
void PrototypePage::SetGapPeakWorkForTest(std::function<QJsonObject(const ReadTaskContext&)> work)
{
    m_gapPeakWorkOverride = std::move(work);
}
QJsonObject PrototypePage::GetGapPeakStateForTest() const
{
    return {{"source", GetRefText(m_gapPeakSource)},
        {"isRunning", m_gapPeakRunning}, {"isCompleted", m_gapPeakCompleted},
        {"isAvailable", m_gapPeakAvailable}, {"isAwaitingStart", m_gapStartPendingEstimate},
        {"message", m_gapPeakMessage}};
}
bool PrototypePage::HasLiveCropRetryCallbacksForTest() const
{
    return std::any_of(m_cropRetryCallbacks.begin(), m_cropRetryCallbacks.end(),
        [](const auto& callback) { return !callback.expired(); });
}

void PrototypePage::InvalidateCropStage()
{
    ++m_cropPreviewGeneration;
    m_cropConfirming = false;
    m_cropPreviewing = false;
    m_cropPreviewReady = false;
    m_cropConfirmed = false;
    UpdateFooterState();
}
bool PrototypePage::CropInputsReady() const
{
    const auto session = m_panel ? m_panel->GetSession() : nullptr;
    return session && session->GetImageDescriptor()
        && !m_values.value("crop-shape").toString().isEmpty()
        && !m_values.value("crop-keep").toString().isEmpty();
}
void PrototypePage::InvalidateCropIntent(bool stopWarmup)
{
    if (m_cropAutoTimer) m_cropAutoTimer->stop();
    m_cropResumeOnShow = false;
    if (stopWarmup) {
        // Closing a document ends this page's background Start chain. A later
        // explicit preview can still Start a new document on the same input.
        m_cropWarmed = true;
        m_cropWarmDone = true;
    }
    ++m_cropPreviewGeneration;
    m_cropEntered = false;
    m_cropPreviewWarmPending = false;
    m_cropWaitingForDisplay = false;
    m_cropPreviewing = false;
    m_cropPreviewReady = false;
    m_cropConfirming = false;
    m_cropConfirmed = false;
    UpdateFooterState();
}
void PrototypePage::ResetCropTracking(bool stopWarmup)
{
    InvalidateCropIntent(stopWarmup);
    m_cropInputSourceOutput.clear();
    m_cropGeometryReadback = {};
    m_cropDraft.reset();
}
void PrototypePage::ScheduleCropPreview()
{
    if (m_spec.id != "crop" || !m_panel) return;
    // 页面参数连续变化时只保留最后一次：250 ms 防抖，避免每敲一位就追加历史。
    if (!m_cropAutoTimer) {
        m_cropAutoTimer = new QTimer(this);
        m_cropAutoTimer->setObjectName("crop-auto-preview-timer");
        m_cropAutoTimer->setSingleShot(true);
        m_cropAutoTimer->setInterval(250);
        connect(m_cropAutoTimer, &QTimer::timeout, this, [this] { OnCropAutoPreview(); });
    }
    m_cropAutoTimer->start();
}
void PrototypePage::OnCropAutoPreview()
{
    if (m_spec.id != "crop" || !m_panel || !m_cropEntered || !CropInputsReady()
        || m_panel->GetContext().workflow.GetIsClosing()) return;
    // 预览链进行中：等它结束再按最新参数重建，不并发追加历史。
    if (m_cropPreviewing || m_cropConfirming || m_cropAppendPending || m_cropDiscarding) {
        ScheduleCropPreview();
        return;
    }
    SendCropPreview();
}
bool PrototypePage::DiscardCropPreview(bool rebuild)
{
    if (!m_panel || !m_cropDraft || m_cropDiscarding) return false;
    const auto draft = *m_cropDraft;
    const auto generation = m_cropPreviewGeneration;
    m_cropDiscarding = true;
    m_cropPreviewReady = false;
    UpdateFooterState();
    try {
        m_panel->SendAction("DiscardPreview", {{"documentId",draft.document},{"nodeId",draft.node}},
            [page=QPointer<PrototypePage>(this),draft,generation,rebuild](const QString& status, const QJsonObject& result) {
                if (!page) return;
                page->m_cropDiscarding = false;
                const auto& tracked = page->m_cropDraft;
                if (!tracked || tracked->document != draft.document || tracked->node != draft.node
                    || tracked->generation != draft.generation) {
                    page->UpdateFooterState();
                    return;
                }
                if (status != "Succeeded") {
                    if (page->m_cropAutoTimer) page->m_cropAutoTimer->stop();
                    page->m_cropConfirming = false;
                    const auto message = result.value("message").toString();
                    page->SetStatus(message.isEmpty() ? QStringLiteral("清理上一次裁切预览失败，请重试。") : message, true);
                    page->UpdateFooterState();
                    return;
                }
                page->m_cropDraft.reset();
                page->UpdateFooterState();
                if (rebuild && generation == page->m_cropPreviewGeneration && page->m_cropEntered
                    && page->isVisible() && page->CropInputsReady()) {
                    if (page->m_cropAutoTimer) page->m_cropAutoTimer->stop();
                    page->SendCropPreview();
                }
            });
        return true;
    } catch (const std::exception& error) {
        m_cropDiscarding = false;
        m_cropConfirming = false;
        if (m_cropAutoTimer) m_cropAutoTimer->stop();
        SetStatus(QString::fromUtf8(error.what()), true);
        UpdateFooterState();
        return false;
    }
}
void PrototypePage::OnCropToolsExited()
{
    InvalidateCropIntent(true);
    DiscardCropPreview(false);
}
void PrototypePage::CancelCropPreview()
{
    InvalidateCropIntent(true);
    if (!m_panel) return;
    try {
        m_panel->SendAction("Exit", {{"keepPageIntent",true},{"cancelOpening",true}});
        DiscardCropPreview(false);
    } catch (const std::exception& error) {
        SetStatus(QString::fromUtf8(error.what()), true);
    }
}
bool PrototypePage::SendCropPreview()
{
    if (!m_panel || !CropInputsReady() || m_cropPreviewing || m_cropAppendPending || m_cropDiscarding
        || m_panel->GetContext().workflow.GetIsClosing()) return false;
    m_panel->Observe();
    const auto observed = m_panel->GetObservedState();
    const auto displayProblem = observed["previewDisplayProblem"].toString();
    if (!displayProblem.isEmpty()) {
        m_cropDisplayProblem = displayProblem;
        if (!m_cropWaitingForDisplay) SetStatus(displayProblem, true);
        m_cropWaitingForDisplay = true;
        return false;
    }
    m_cropWaitingForDisplay = false;
    if (m_cropDraft && m_cropDraft->document != observed["documentId"].toString()) m_cropDraft.reset();
    if (m_cropDraft) return DiscardCropPreview(true);
    // Warmup and the first explicit preview share the document preparation.
    if (GetPageId() == "crop" && !m_cropWarmDone) {
        m_cropPreviewWarmPending = true;
        return true;
    }
    const auto valueOf = [this](const QString& id) -> QJsonValue {
        for (const auto& group : m_spec.groups)
            for (const auto& field : group.fields) {
                if (field.id != id) continue;
                for (const auto& widgets : m_fields)
                    if (widgets.fieldId == id) return FieldValue(field, widgets);
            }
        return QJsonValue();
    };
    const auto shape = valueOf("crop-shape").toString("Box");
    const auto removal = valueOf("crop-keep").toString("KeepInside");
    const auto center = valueOf("crop-center").toArray();
    const auto size = valueOf("crop-size").toArray();
    const auto angles = valueOf("crop-angles").toArray();
    const auto normalRaw = valueOf("crop-normal").toArray();
    const auto cylinderAxisRaw = valueOf("crop-axis").toArray();
    double radius = 0.0, height = 0.0;
    const auto rawRadius = valueOf("crop-radius");
    const auto rawHeight = valueOf("crop-height");
    if (rawRadius.isDouble()) radius = rawRadius.toDouble();
    else ToNumber(rawRadius.toString(), radius);
    if (rawHeight.isDouble()) height = rawHeight.toDouble();
    else ToNumber(rawHeight.toString(), height);
    const auto finiteTriple = [](const QJsonArray& values) {
        if (values.size() != 3) return false;
        for (const auto& value : values) if (!value.isDouble() || !std::isfinite(value.toDouble())) return false;
        return true;
    };
    if (!finiteTriple(center)) { SetStatus("参数无效：位置需要 3 个有限数字。", true); return false; }
    if (shape == "Box" && (!finiteTriple(size)
        || size[0].toDouble() <= 0 || size[1].toDouble() <= 0 || size[2].toDouble() <= 0)) {
        SetStatus("参数无效：盒形尺寸需要 3 个有限正数。", true);
        return false;
    }
    // 角度只在盒形作为独立自由度；平面用轴向、圆柱用轴向定义方向。
    if (shape == "Box" && !finiteTriple(angles)) {
        SetStatus("参数无效：旋转角度需要 3 个有限数字。", true);
        return false;
    }
    if ((shape == "Sphere" || shape == "Cylinder") && !(radius > 0.0 && std::isfinite(radius))) {
        SetStatus("参数无效：半径必须为有限正数。", true);
        return false;
    }
    if (shape == "Cylinder" && !(height > 0.0 && std::isfinite(height))) {
        SetStatus("参数无效：高度必须为有限正数。", true);
        return false;
    }
    std::array<double, 3> direction{0.0, 0.0, 1.0};
    if (shape == "Plane" || shape == "Cylinder") {
        const auto& raw = shape == "Plane" ? normalRaw : cylinderAxisRaw;
        if (!finiteTriple(raw)) {
            SetStatus(shape == "Plane" ? QStringLiteral("参数无效：法向需要 3 个有限数字。")
                : QStringLiteral("参数无效：轴向需要 3 个有限数字。"), true);
            return false;
        }
        direction = {raw[0].toDouble(), raw[1].toDouble(), raw[2].toDouble()};
        const double length = std::sqrt(direction[0] * direction[0]
            + direction[1] * direction[1] + direction[2] * direction[2]);
        if (!std::isfinite(length) || length <= 1e-12) {
            SetStatus(shape == "Plane" ? QStringLiteral("参数无效：法向长度不能为 0。")
                : QStringLiteral("参数无效：轴向长度不能为 0。"), true);
            return false;
        }
    }
    // 盒形：unit box [-1,1] 经 R·S（半尺寸）+ 平移映射到模型。
    // 平面/圆柱：第三列直接取归一化法向/轴向，其余两列补正交基；无需 Euler 转换。
    std::array<double, 9> rotation{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
    if (shape == "Box") {
        const double degreesToRadians = std::acos(-1.0) / 180.0;
        const double radX = angles[0].toDouble() * degreesToRadians;
        const double radY = angles[1].toDouble() * degreesToRadians;
        const double radZ = angles[2].toDouble() * degreesToRadians;
        const double cx = std::cos(radX), sx = std::sin(radX);
        const double cy = std::cos(radY), sy = std::sin(radY);
        const double cz = std::cos(radZ), sz = std::sin(radZ);
        // R = Rz · Ry · Rx，与用户按 X→Y→Z 依次旋转的直观顺序一致。
        rotation = {
            cy * cz, cz * sx * sy - cx * sz, cx * cz * sy + sx * sz,
            cy * sz, cx * cz + sx * sy * sz, -cz * sx + cx * sy * sz,
            -sy, cy * sx, cx * cy};
    } else if (shape == "Plane" || shape == "Cylinder") {
        std::array<double, 3> n = direction;
        const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        for (auto& value : n) value /= length;
        std::array<double, 3> reference{1.0, 0.0, 0.0};
        if (std::abs(n[0]) > 0.9) reference = {0.0, 1.0, 0.0};
        std::array<double, 3> u{n[1] * reference[2] - n[2] * reference[1],
            n[2] * reference[0] - n[0] * reference[2],
            n[0] * reference[1] - n[1] * reference[0]};
        double uLength = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (uLength <= 1e-12) {
            reference = {0.0, 0.0, 1.0};
            u = {n[1] * reference[2] - n[2] * reference[1],
                n[2] * reference[0] - n[0] * reference[2],
                n[0] * reference[1] - n[1] * reference[0]};
            uLength = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        }
        for (auto& value : u) value /= uLength;
        const std::array<double, 3> v{n[1] * u[2] - n[2] * u[1],
            n[2] * u[0] - n[0] * u[2],
            n[0] * u[1] - n[1] * u[0]};
        rotation = {u[0], v[0], n[0], u[1], v[1], n[1], u[2], v[2], n[2]};
    }
    const std::array<double, 3> half{
        shape == "Box" ? size[0].toDouble() * 0.5 : 1.0,
        shape == "Box" ? size[1].toDouble() * 0.5 : 1.0,
        shape == "Box" ? size[2].toDouble() * 0.5 : 1.0};
    // 后端按标准行主序读取 4×4：线性 3×3 在 0..2、4..6、8..10，平移在 3、7、11，
    // 最后一行固定 0,0,0,1（Support/JsonInput.cpp:101-110、CropGeometry.cpp:38-76、
    // CropShaderController.cpp:216）。平移必须写在每行第四列，不能整体追加在 3×3 之后。
    QJsonArray matrix;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column)
            matrix.append(rotation[row * 3 + column] * half[column]);
        matrix.append(center[row].toDouble());
    }
    matrix.append(0.0);
    matrix.append(0.0);
    matrix.append(0.0);
    matrix.append(1.0);
    QJsonArray axis{rotation[2], rotation[5], rotation[8]};
    // 页面参数和 3D 控件共用文档选定的输入，每次在该输入上重算。
    // 目录/选择器选中过预览节点时，显式以它为父追加，形成干净分支；
    // 否则沿用既有输入源契约（已发布结果绑定或 Root）。
    const auto baseNode = observed.value("cropBaseNode").toString();
    const auto rootNode = observed.value("rootNodeId").toString();
    const bool explicitBase = !baseNode.isEmpty() && baseNode != QLatin1String("0") && baseNode != rootNode;
    QJsonObject exact{{"parentNodeId", explicitBase ? baseNode : QStringLiteral("Input")}, {"pageDraft", true}, {"shape", shape}, {"removalMode", removal},
        {"matrix", matrix}, {"center", center}, {"axis", axis},
        {"radius", shape == "Sphere" || shape == "Cylinder" ? radius : 1.0},
        {"height", shape == "Cylinder" ? height : 1.0}};
    // 精确几何的 4×4 入参只进日志，便于核对 center/size/angle 的组合结果。
    QStringList matrixText;
    for (const auto& value : matrix) matrixText << QString::number(value.toDouble(), 'g', 8);
    std::cout<<"CROP exact shape="<<shape.toStdString()<<" removal="<<removal.toStdString()
             <<" matrix="<<matrixText.join(',').toStdString()<<'\n';
    // 预览：先确保裁剪文档存在（Start 内部按源修订重建），再追加精确操作生成历史节点。
    // Start/AppendExact 在视图收口期间会被拒绝（“请等待当前操作与视图完成”）；保持按钮
    // 置灰并自动重试，避免把一次“未就绪”当成终态。
    m_cropPreviewing = true;
    // 预览链总耗时（点击→文档→追加→提交完成）按阶段输出，定位首次预览的冷启动开销。
    auto previewClock = std::make_shared<QElapsedTimer>();
    previewClock->start();
    const int generation = m_cropPreviewGeneration;
    UpdateFooterState();
    const auto busy = [](const QString& message) {
        return message.contains("请等待") || message.contains("收口") || message.contains("尚未");
    };
    const auto stopPreview = [this]() {
        m_cropPreviewing = false;
        UpdateFooterState();
    };
    auto startGate = std::make_shared<CropRetryGate>([page=QPointer<PrototypePage>(this),generation] {
        return page && page->m_panel && page->m_cropPreviewGeneration == generation && page->m_cropPreviewing
            && !page->m_panel->GetContext().workflow.GetIsClosing();
    });
    auto tryStart = std::make_shared<std::function<void()>>();
    m_cropRetryCallbacks[0] = tryStart;
    *tryStart = [this, shape, removal, exact, generation, startGate, weakRetry=std::weak_ptr{tryStart}, busy, stopPreview, previewClock] {
        if (!startGate->isCurrent()) return;
        const auto tryStart = weakRetry.lock();
        if (!tryStart) return;
        try {
            m_panel->SendAction("Start", QJsonObject{{"shape", shape}, {"removalMode", removal}},
                [this, exact, generation, startGate, tryStart, busy, stopPreview, previewClock](const QString& status, const QJsonObject& result) {
                if (!startGate->isCurrent()) return;
                std::cout<<"CROP_START status="<<status.toStdString()
                         <<" message="<<result.value("message").toString().toStdString()
                         <<" failureReason="<<result.value("failureReason").toInt()
                         <<" ms="<<previewClock->elapsed()<<'\n';
                if (status != "Succeeded") {
                    const auto message = result.value("message").toString();
                    if (busy(message)) {
                        ScheduleCropRetry(this, m_panel, startGate, tryStart, [this](qint64 waitedMs) {
                            SetStatus(QString("仍在等待裁切文档…（已等 %1 分钟）").arg(waitedMs / 60000), false);
                        });
                        return;
                    }
                    stopPreview();
                    // 动作记录缺 message 时按 failureReason 给出可操作中文，不再退回笼统“裁切预览失败”。
                    SetStatus(message.isEmpty()
                        ? GetCropFailureText(static_cast<CropFailure>(
                            result.value("failureReason").toInt(static_cast<int>(CropFailure::PreviewNotReady))))
                        : message, true);
                    return;
                }
                if (!m_panel) return;
                auto appendGate = std::make_shared<CropRetryGate>(startGate->isCurrent);
                auto tryAppend = std::make_shared<std::function<void()>>();
                m_cropRetryCallbacks[1] = tryAppend;
                *tryAppend = [this, exact, generation, appendGate, weakRetry=std::weak_ptr{tryAppend}, busy, stopPreview, previewClock] {
                    if (!appendGate->isCurrent()) return;
                    const auto tryAppend = weakRetry.lock();
                    if (!tryAppend) return;
                    try {
                        const QPointer<PrototypePage> page(this);
                        m_panel->Observe();
                        const auto document = m_panel->GetObservedState()["documentId"].toString();
                        m_cropAppendPending = true;
                        m_panel->SendAction("AppendExact", exact,
                            [this, page, document, generation, appendGate, tryAppend, busy, stopPreview, previewClock](const QString& appendStatus, const QJsonObject& appendResult) {
                            if (!page) return;
                            m_cropAppendPending = false;
                            const auto appendedNode = appendResult.value("nodeId").toString();
                            // 追加终态可能晚于退出。只清理原文档中这次追加的节点。
                            if (generation != m_cropPreviewGeneration) {
                                if (appendStatus == "Succeeded" && !appendedNode.isEmpty() && m_panel) {
                                    m_panel->Observe();
                                    if (document == m_panel->GetObservedState()["documentId"].toString()) {
                                        m_cropDraft = CropDraft{document, appendedNode, generation};
                                        DiscardCropPreview(false);
                                    }
                                }
                                UpdateFooterState();
                                return;
                            }
                            if (!appendGate->isCurrent()) return;
                            std::cout<<"CROP_APPEND_DONE status="<<appendStatus.toStdString()
                                     <<" ms="<<previewClock->elapsed()<<'\n';
                            if (appendStatus != "Succeeded") {
                                const auto message = appendResult.value("message").toString();
                                std::cout<<"CROP_APPEND status="<<appendStatus.toStdString()
                                         <<" message="<<message.toStdString()
                                         <<" failureReason="<<appendResult.value("failureReason").toInt()
                                         <<" nodeId="<<appendResult.value("nodeId").toString().toStdString()<<'\n';
                                if (busy(message)) {
                                    ScheduleCropRetry(this, m_panel, appendGate, tryAppend, [this](qint64 waitedMs) {
                                        SetStatus(QString("仍在等待裁切预览…（已等 %1 分钟）").arg(waitedMs / 60000), false);
                                    });
                                    return;
                                }
                                stopPreview();
                                SetStatus(message.isEmpty()
                                    ? GetCropFailureText(static_cast<CropFailure>(appendResult.value("failureReason")
                                        .toInt(static_cast<int>(CropFailure::PreviewNotReady))))
                                    : message, true);
                                return;
                            }
                            m_cropDraft = CropDraft{document, appendedNode, generation};
                            m_cropPreviewing = false;
                            m_cropPreviewReady = true;
                            m_cropConfirmed = false;
                            UpdateFooterState();
                        });
                    } catch (const std::exception& error) {
                        m_cropAppendPending = false;
                        stopPreview();
                        SetStatus(QString::fromUtf8(error.what()), true);
                    }
                };
                (*tryAppend)();
            });
        } catch (const std::exception& error) {
            stopPreview();
            SetStatus(QString::fromUtf8(error.what()), true);
        }
    };
    (*tryStart)();
    return true;
}
void PrototypePage::SendCropConfirm()
{
    if (!m_panel || !m_cropPreviewReady || m_cropPreviewing || m_cropConfirming
        || !m_cropDraft || m_cropDraft->generation != m_cropPreviewGeneration) return;
    const auto requested = *m_cropDraft;
    const auto observed = m_panel->GetObservedState();
    if (observed["documentId"].toString() != requested.document
        || observed["appliedPageDraftAnchor"].toString() != requested.node) return;
    RefreshCropRegion();
    // FinishEditing 会把面板 BuildResult 的 inputRoi 记入“已确认范围”；先把页面里的
    // crop-region 落到面板，再确认，否则 BuildResult 会因 ROI 与确认时不符被拒绝。
    {
        const auto prepared = Collect("BuildResult", false);
        if (!m_collectInvalid) {
            try { m_panel->SetParameters("BuildResult", prepared); } catch (const std::exception&) {}
        }
    }
    // 确认：结束交互编辑并绑定当前预览节点（FinishEditing），再发布裁剪结果（BuildResult）。
    // FinishEditing 在视图收口期间会被拒绝（“请等待当前操作与视图完成”）；保持按钮置灰并
    // 自动重试，避免把一次“未就绪”当成终态。
    m_cropConfirming = true;
    UpdateFooterState();
    auto finishGate = std::make_shared<CropRetryGate>([page=QPointer<PrototypePage>(this),requested] {
        return page && page->m_panel && page->m_cropConfirming
            && page->m_cropPreviewGeneration == requested.generation
            && !page->m_panel->GetContext().workflow.GetIsClosing();
    });
    auto tryFinish = std::make_shared<std::function<void()>>();
    m_cropRetryCallbacks[2] = tryFinish;
    *tryFinish = [this, finishGate, weakRetry=std::weak_ptr{tryFinish}] {
        if (!finishGate->isCurrent()) return;
        const auto tryFinish = weakRetry.lock();
        if (!tryFinish) return;
        m_panel->SendAction("FinishEditing", {}, [this, finishGate, tryFinish](const QString& status, const QJsonObject& result) {
            if (!finishGate->isCurrent()) return;
            std::cout<<"CROP confirm finish status="<<status.toStdString()
                     <<" message="<<result.value("message").toString().toStdString()<<'\n';
            if (status != "PreviewConfirmed") {
                const auto message = result.value("message").toString();
                if (message.contains("请等待") || message.contains("收口") || message.contains("尚未")) {
                    ScheduleCropRetry(this, m_panel, finishGate, tryFinish, [this](qint64 waitedMs) {
                        SetStatus(QString("仍在等待确认响应…（已等 %1 分钟）").arg(waitedMs / 60000), false);
                    });
                    return;
                }
                m_cropConfirming = false;
                UpdateFooterState();
                SetStatus(message.isEmpty() ? QStringLiteral("确认裁切预览失败") : message, true);
                return;
            }
            if (!m_panel) return;
            // FinishEditing 之后视图/交互仍在收口；BuildResult 会以“请等待当前操作与视图完成”拒绝，
            // 按指数退避重试，直到工作流空闲或发布成功；无进展超过阈值才判超时。
            auto buildGate = std::make_shared<CropRetryGate>(finishGate->isCurrent);
            auto tryBuild = std::make_shared<std::function<void()>>();
            m_cropRetryCallbacks[3] = tryBuild;
            *tryBuild = [this, buildGate, weakRetry=std::weak_ptr{tryBuild}] {
                if (!buildGate->isCurrent()) return;
                const auto tryBuild = weakRetry.lock();
                if (!tryBuild) return;
                try {
                    // 使用页面收集的参数：crop-region 等只绑定在 BuildResult 的字段必须经
                    // Collect 叠加到面板默认值（nodeId）上，不能直接读面板参数。
                    const auto buildParams = Collect("BuildResult", false);
                    if (m_collectInvalid) {
                        m_cropConfirming = false;
                        UpdateFooterState();
                        SetStatus("裁切参数无效，未提交。", true);
                        return;
                    }
                    m_panel->SendAction("BuildResult", buildParams,
                        [this, buildGate, tryBuild](const QString& buildStatus, const QJsonObject& buildResult) {
                        if (!buildGate->isCurrent()) return;
                        std::cout<<"CROP build status="<<buildStatus.toStdString()
                                 <<" message="<<buildResult.value("message").toString().toStdString()<<'\n';
                        if (buildStatus == "Published") {
                            m_cropConfirmed = true;
                            m_cropConfirming = false;
                            // 发布结果不改变文档选定的裁切输入。
                            m_cropDraft.reset();
                            UpdateFooterState();
                            return;
                        }
                        if (buildResult.value("message").toString().contains("请等待")) {
                            ScheduleCropRetry(this, m_panel, buildGate, tryBuild, [this](qint64 waitedMs) {
                                SetStatus(QString("仍在等待生成结果…（已等 %1 分钟）").arg(waitedMs / 60000), false);
                            });
                            return;
                        }
                        const auto message = buildResult.value("message").toString();
                        m_cropConfirming = false;
                        UpdateFooterState();
                        SetStatus(message.isEmpty() ? QStringLiteral("生成裁切结果失败") : message, true);
                    });
                } catch (const std::exception& error) {
                    m_cropConfirming = false;
                    UpdateFooterState();
                    SetStatus(QString::fromUtf8(error.what()), true);
                }
            };
            (*tryBuild)();
        });
    };
    (*tryFinish)();
}
void PrototypePage::SendCropSaveRoi()
{
    if (!m_panel || !m_cropConfirmed) return;
    try {
        m_panel->SendAction("SaveRoi", QJsonObject{},
            [this](const QString& status, const QJsonObject& result) {
                std::cout<<"CROP save-roi status="<<status.toStdString()
                         <<" message="<<result.value("message").toString().toStdString()<<'\n';
                if (status != "Succeeded") {
                    const auto message = result.value("message").toString();
                    SetStatus(message.isEmpty() ? QStringLiteral("保存 ROI 失败") : message, true);
                    return;
                }
                // 成功必须给可见回执；对象目录由本次在途请求清空后的统一观察
                // （onPendingDrained→QueueObserve→RefreshObjects）及时刷新。
                ShowFeedback(QStringLiteral("已保存为 ROI"));
                Refresh();
            });
    } catch (const std::exception& error) {
        SetStatus(QString::fromUtf8(error.what()), true);
    }
}
void PrototypePage::SendFooter(const ProtoFooter& button)
{
    if (button.id=="artifact-publish" || button.id=="artifact-discard") {
        if (!m_panel) return;
        m_panel->Observe();
        const auto state=m_panel->GetObservedState();
        if (!state["hasCandidate"].toBool() || m_panel->GetHasPending()) return;
        auto params=m_panel->GetActionParameters(button.action);
        if (button.action=="Commit") {
            if (!state["isCandidateCurrent"].toBool()) return;
            params["requestId"]=state["requestId"];
        }
        m_panel->SendAction(button.action,params,[page=QPointer<PrototypePage>(this)](const QString& status,const QJsonObject& result){
            if (!page) return;
            // 发布/丢弃也是业务终态：失败必须在真实页面可见且常驻，成功才清错并刷新。
            if (QStringList{"Failed","Rejected","InvalidInput","SourceChanged"}.contains(status))
                page->SetStatus(ModulePanel::GetExecutionFailureText("Artifact", status, result), true);
            else
                page->SetStatus(QString(), false);
            page->Refresh();
        });
        return;
    }
    // 撤销：按钮初始禁用，确认过一次姿态后才可用；阻止逻辑放在前置原因检查之前。
    if (button.id == "pose-undo") {
        if (!m_poseHasUndo) { SetStatus("当前没有可撤销的姿态调整。", true); return; }
        m_poseCommitted = m_poseUndoBefore;
        m_poseHasUndo = false;
        UpdatePosePreview();
        if (auto* undo = m_footerButtons.value("pose-undo")) {
            undo->setEnabled(false);
            undo->setToolTip("当前没有可撤销的姿态调整。");
        }
        SendAction("Undo", false);
        return;
    }
    // ROI 页脚固定“确认 / 取消”：确认按当前任务保存草稿或执行运算，取消恢复原值。
    if (button.id == "roi-confirm") {
        if (m_roiEditActive || m_values.value("roi-task").toString() == "edit") SaveRoiEdit();
        else if (!OperationFamily().isEmpty()) RunRoiOperation();
        else if (m_values.value("roi-task").toString() == "operation")
            SetStatus(QStringLiteral("请选择 ROI 运算。"), true);
        else if (m_values.value("roi-output-mode").toString() == QLatin1String("UpdateTarget")
            && RoiFieldRef("roi-edit-target").isEmpty() && m_selectedRoiRef.isEmpty())
            SetStatus(QStringLiteral("请先在场景树选择要更新的 ROI。"), true);
        else SaveRoiDraft();
        return;
    }
    if (button.id == "roi-cancel") {
        // 成功反馈由 Cancel 完成回调统一显示，失败时保留编辑并报错。
        DiscardRoiDraft(true);
        return;
    }
    // 裁切页固定确认/取消：确认发布当前预览，取消清理未确认预览。
    if (button.id == "crop-confirm") {
        SendCropConfirm();
        return;
    }
    if (button.id == "crop-cancel") {
        CancelCropPreview();
        ShowFeedback(QStringLiteral("已取消"));
        return;
    }
    if (!button.disabledReason.isEmpty()) { SetStatus(button.disabledReason, true); return; }
    // 姿态页：编辑后才出现确认/取消，退出编辑恢复编辑/撤销；只有确认提交一次旋转。
    if (button.id == "pose-begin") {
        m_poseEditing = true;
        // 图册编辑态同时显示“确认 / 取消 / 撤销”，只隐藏“编辑”。
        if (auto* item = m_footerButtons.value("pose-begin")) item->setVisible(false);
        for (const auto& id : {"pose-confirm", "pose-cancel"})
            if (auto* item = m_footerButtons.value(id)) item->setVisible(true);
        SetBodyEnabled(true);
        // 编辑即进入后端姿态交互态；不发送 SetEnabled 时后端从未接管输入，确认的矩阵不会被接纳。
        SendAction("SetEnabled", false, QJsonObject{{"isEnabled", true}});
        SyncPoseCommitted();
        FillPoseCenter();
        ResetPoseDraft();
        return;
    }
    if (button.id == "pose-confirm") {
        if (!m_panel || !m_poseEditing || m_poseSubmitting) return;
        if (!UpdatePosePreview()) {
            SetStatus(QStringLiteral("姿态参数必须填写有限数值。"), true);
            return;
        }
        const auto target = m_poseTarget;
        QJsonArray matrix;
        QStringList matrixText;
        for (const auto value : target) {
            matrix.append(value);
            matrixText << QString::number(value, 'g', 12);
        }
        std::cout << "POSEMATRIX submit=" << matrixText.join(',').toStdString() << '\n';
        m_poseSubmitting = true;
        SetBodyEnabled(false);
        UpdateFooterState();
        const auto complete = [self = QPointer<PrototypePage>(this), target](const QString& status, const QJsonObject& result) {
            if (!self) return;
            self->m_poseSubmitting = false;
            if (status == "Succeeded") {
                self->m_poseUndoBefore = self->m_poseCommitted;
                self->m_poseHasUndo = true;
                self->m_poseCommitted = target;
                self->m_poseEditing = false;
                self->ResetPoseDraft();
            } else {
                const auto message = result.value("message").toString();
                self->SetStatus(message.isEmpty() ? QStringLiteral("姿态矩阵提交失败") : message, true);
            }
            self->SetBodyEnabled(self->m_poseEditing);
            self->UpdateFooterState();
        };
        try {
            m_panel->SendAction("SetMatrix", QJsonObject{{"modelToWorld", matrix}}, complete);
        } catch (const std::exception& error) {
            complete("Failed", {{"message", QString::fromUtf8(error.what())}});
        }
        return;
    }
    if (button.id == "pose-cancel") {
        m_poseEditing = false;
        if (auto* item = m_footerButtons.value("pose-begin")) item->setVisible(true);
        for (const auto& id : {"pose-confirm", "pose-cancel"})
            if (auto* item = m_footerButtons.value(id)) item->setVisible(false);
        SetBodyEnabled(false);
        if (m_panel) {
            try { m_panel->SendAction("SetEnabled", QJsonObject{{"isEnabled", false}}); }
            catch (const std::exception&) {}
        }
        ResetPoseDraft();
        return;
    }
    if (button.id == "crop-preview") { m_cropEntered = true; SendCropPreview(); return; }
    if (button.id == "crop-build") { SendCropConfirm(); return; }
    if (button.id == "crop-save-roi") { SendCropSaveRoi(); return; }
    if (button.id == "roi-save-edit") { SaveRoiEdit(); return; }
    if (button.id == "roi-end-tool") { EndRoiTool(); return; }
    if (button.id == "roi-run") { RunRoiOperation(); return; }
    if (button.id == "roi-clear") {
        if (!m_panel) return;
        // 清空作用于当前草稿；没有草稿时自动选用编辑目标/显示区域，入口不弹提示。
        if (m_roiDraftOpen) {
            try { m_panel->SendAction("Clear", QJsonObject{}); } catch (const std::exception&) {}
            return;
        }
        QString target = RoiFieldRef("roi-edit-target");
        if (target.isEmpty()) target = RoiFieldRef("roi-display-roi");
        if (target.isEmpty()) {
            if (const auto session = m_panel->GetSession())
                for (const auto& roi : session->GetRoiDescriptors(true)) { target = GetRefText(roi.revision); break; }
        }
        if (target.isEmpty()) return;
        target = CatalogRefFor(target);
        try {
            m_panel->SetParameters("Clear", QJsonObject{{"roi", ""}, {"outputMode", "UpdateTarget"}});
            StartRoiOperation("Clear", m_panel->GetActionParameters("Clear"), QStringLiteral("ROI清空"), target, true);
        } catch (const std::exception&) {}
        return;
    }
    if (button.id == "roi-copy") {
        const auto ref = CatalogRefFor(RoiFieldRef("roi-edit-target"));
        if (ref.isEmpty()) { SetStatus("先选择要复制的 ROI。", true); return; }
        QString name = QStringLiteral("区域副本");
        for (auto& widgets : m_fields)
            if (widgets.fieldId == "roi-name" && widgets.text && !widgets.text->text().trimmed().isEmpty())
                name = widgets.text->text().trimmed() + QStringLiteral(" 副本");
        if (m_panel) try {
            m_panel->SendAction("Copy", QJsonObject{{"roi", ref}, {"name", name}},
                [this](const QString& status, const QJsonObject& result) {
                    if (status == "Succeeded") return;
                    const auto message = result.value("message").toString();
                    SetStatus(message.isEmpty() ? QStringLiteral("复制失败") : message, true);
                });
        } catch (const std::exception&) {}
        return;
    }
    if (button.id == "roi-delete") {
        const auto ref = CatalogRefFor(RoiFieldRef("roi-edit-target"));
        if (ref.isEmpty()) { SetStatus("先选择要删除的 ROI。", true); return; }
        if (m_panel) try { m_panel->SendAction("Remove", QJsonObject{{"roi", ref}}); } catch (const std::exception&) {}
        return;
    }
    if (button.id == "roi-domain-apply") {
        const auto ref = CatalogRefFor(RoiFieldRef("roi-edit-target"));
        if (ref.isEmpty()) { SetStatus("先选择 ROI。", true); return; }
        QString extent;
        QJsonArray sourceToIndex;
        for (auto& widgets : m_fields) {
            if (widgets.fieldId == "roi-domain-extent" && widgets.text) extent = widgets.text->text().trimmed();
            if (widgets.fieldId == "roi-domain-source-to-index" && widgets.matrix) {
                const auto rows = widgets.matrix->toPlainText().split('\n', Qt::SkipEmptyParts);
                for (const auto& row : rows)
                    for (const auto& token : row.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts)) {
                        bool ok = false;
                        const auto value = token.toDouble(&ok);
                        if (!ok) { sourceToIndex = QJsonArray{}; break; }
                        sourceToIndex.append(value);
                    }
            }
        }
        if (sourceToIndex.size() != 16) { SetStatus("源到索引矩阵需要 16 个数值。", true); return; }
        if (m_panel) try {
            m_panel->SendAction("SetDomain", QJsonObject{{"roi", ref}, {"extent", extent},
                {"sourceToIndex", sourceToIndex}});
        } catch (const std::exception&) {}
        return;
    }
    if (button.id == "roi-present") { SendRoiPresentation(); return; }
    // 零件编辑预览：先做本地形状校验，避免种子/多选不完整时把默认值当成用户输入提交。
    if (button.id == "part-preview") {
        const auto tool = m_values.value("part-tools").toString();
        const auto fieldValue = [this](const QString& id) -> QJsonValue {
            for (const auto& group : m_spec.groups)
                for (const auto& field : group.fields) {
                    if (field.id != id) continue;
                    for (const auto& widgets : m_fields)
                        if (widgets.fieldId == id) return FieldValue(field, widgets);
                }
            return QJsonValue();
        };
        if (tool != "merge") {
            const auto target = fieldValue("part-target");
            if (!target.isObject() || target.toObject().isEmpty()) {
                SetStatus("请先选择目标零件。", true);
                return;
            }
        }
        if (tool == "grow" || tool == "split") {
            const auto text = fieldValue(tool == "grow" ? "part-grow-seeds" : "part-split-seeds").toString();
            if (text.trimmed().isEmpty()) { SetStatus("请至少填写一个种子。", true); return; }
            const int required = tool == "split" ? 4 : 3;
            for (const auto& segment : text.split(';', Qt::SkipEmptyParts)) {
                const auto tokens = segment.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts);
                bool valid = tokens.size() >= required;
                for (int index = 0; valid && index < required; ++index) {
                    double number = 0.0;
                    if (!ToNumber(tokens[index], number)) valid = false;
                    else if (index < 3) {
                        // 种子是体素索引，必须是整数。
                        if (std::trunc(number) != number) valid = false;
                    } else if (std::trunc(number) != number || number < 1) valid = false;
                }
                if (!valid) {
                    SetStatus(tool == "split"
                        ? "拆分种子需要整数 X、Y、Z 与子对象序号（≥1）。"
                        : "生长种子需要整数 X、Y、Z。", true);
                    return;
                }
            }
        }
        if (tool == "merge" && fieldValue("part-merge-parts").toArray().size() < 2) {
            SetStatus("合并至少需要选择 2 个零件。", true);
            return;
        }
        // 预览请求需要完成回调才能把“应用修改”从禁用切到可用。
        QString action = button.action;
        if (button.extra.contains("__fromField"))
            action = button.extra.value("__map").toObject().value(tool).toString(action);
        auto params = Collect(action, true);
        try {
            m_panel->SetParameters(action, params);
            params = m_panel->GetActionParameters(action);
        } catch (const std::exception&) {
        }
        try {
            m_panel->SendAction(action, params, [this](const QString& status, const QJsonObject& result) {
                if (status == "PreviewReady") {
                    m_partPreviewReady = true;
                    UpdateFooterState();
                } else if (status == "Unchanged" || status == "Failed" || status == "InvalidInput"
                    || status == "Rejected") {
                    m_partPreviewReady = false;
                    UpdateFooterState();
                    const auto message = result.value("message").toString();
                    if (!message.isEmpty()) SetStatus(message, true);
                }
            });
        } catch (const std::exception& error) {
            SetStatus(QString::fromUtf8(error.what()), true);
        }
        return;
    }
    if (button.id == "part-commit" || button.id == "part-discard") {
        m_partPreviewReady = false;
        UpdateFooterState();
        if (button.id == "part-commit" && m_panel) {
            try {
                m_panel->SendAction("Commit", Collect("Commit", true),
                    [this](const QString& status, const QJsonObject& result) {
                        if (status != "Succeeded" && status != "SucceededWithDisplayFailure") {
                            const auto message = result.value("message").toString();
                            if (!message.isEmpty()) SetStatus(message, true);
                        }
                    });
            } catch (const std::exception& error) {
                SetStatus(QString::fromUtf8(error.what()), true);
            }
            return;
        }
    }
    if (button.id == "alignment-export-deviation") {
        if (!HasExportableDeviation()) { SetStatus(QStringLiteral("请先计算表面偏差。"), true); return; }
        if (onExportDeviationReport) onExportDeviationReport();
        else SetStatus(QStringLiteral("暂时无法导出偏差报告。"), true);
        return;
    }
    if (button.action.isEmpty()) { SetStatus("此操作暂不可用。", true); return; }
    // 对齐：一个“开始对齐”串接既有公共动作——导入参考文档 → 保存配方 → 按初始姿态求解。
    if (button.id == "alignment-run" && m_panel) {
        if (m_referenceDocumentPath.isEmpty()) {
            SetStatus("请先通过“打开参考文件…”选择参考文档。", true);
            return;
        }
        const auto panel = m_panel;
        QPointer<PrototypePage> self(this);
        const auto startParams = Collect("Start", false);
        if (m_collectInvalid) return;
        auto params = Collect("ImportReference", true);
        params["filePath"] = m_referenceDocumentPath;
        if (params.value("mesh").toString().isEmpty()) params["mesh"] = "surface";
        try {
            panel->SetParameterPatch("ImportReference", params);
            panel->SendAction("ImportReference", params, [panel, self, startParams](const QString& status, const QJsonObject& result) {
                if (!self || !panel) return;
                if (status != "ReferencePublished" && status != "FullyDetermined" && status != "Succeeded") {
                    const auto message = result.value("message").toString();
                    self->SetStatus(message.isEmpty() ? QStringLiteral("导入参考文档失败") : message, true);
                    return;
                }
                auto poses = startParams;
                const auto initialPose = result.value("initialPose").toArray();
                const auto suppliedPoses = poses.value("initialPoses").toArray();
                const QJsonArray identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
                if (!initialPose.isEmpty() && (suppliedPoses.isEmpty()
                    || (suppliedPoses.size() == 1 && suppliedPoses.first().toArray() == identity)))
                    poses["initialPoses"] = QJsonArray{QJsonValue(initialPose)};
                // 该页使用本次导入的方案，清掉诊断表单中可能保存的自定义方案。
                panel->SetParameterPatch("SaveRecipe", {{"recipe", QJsonValue()}, {"inputRoi", ""}});
                panel->SendAction("SaveRecipe", QJsonObject{}, [panel, self, poses](const QString& recipeStatus, const QJsonObject& recipeResult) {
                    if (!self || !panel) return;
                    if (recipeStatus != "FullyDetermined" && recipeStatus != "Succeeded") {
                        const auto message = recipeResult.value("message").toString();
                        self->SetStatus(message.isEmpty() ? QStringLiteral("保存对齐配方失败") : message, true);
                        return;
                    }
                    panel->SetParameterPatch("Start", poses);
                    panel->SendAction("Start", poses, [self](const QString& startStatus, const QJsonObject& startResult) {
                        if (!self) return;
                        if (startStatus != "FullyDetermined") {
                            const auto message = startResult.value("message").toString();
                            self->SetStatus(message.isEmpty() ? QStringLiteral("对齐未完成") : message, true);
                        }
                    });
                });
            });
        } catch (const std::exception& error) { SetStatus(QString::fromUtf8(error.what()), true); }
        return;
    }
    // 报告页的“打开报告”只打开既有报告窗口，不新增业务请求。
    if (button.action == "report") { if (onOpenReport) onOpenReport(); return; }
    if (button.id == "alignment-inspect") {
        const auto kind = m_values.value("inspect-kind").toString();
        SendAction(button.action, false, {{"measurementMetric",
            kind == "Cylinder" || kind == "Sphere" ? "Diameter" : "FitRms"}});
        return;
    }
    // 原型主按钮的动作随页内模式变化（校正方法、检测/评价、对齐方法）。
    QString action = button.action;
    if (button.extra.contains("__fromField")) {
        const auto value = m_values.value(button.extra.value("__fromField").toString()).toString();
        const auto mapped = button.extra.value("__map").toObject();
        action = mapped.contains(value) ? mapped.value(value).toString() : value;
        if (action.isEmpty()) { SetStatus("请先选择当前模式。", true); return; }
    }
    QJsonObject extra;
    for (auto it = button.extra.begin(); it != button.extra.end(); ++it)
        if (!it.key().startsWith("__")) extra[it.key()] = it.value();
    if (action == "Diffusion" || (m_spec.id == "artifact" && action == "Combined")) {
        const auto inRange = [this](const QString& id, double minimum, double maximum, bool integer) {
            const auto* widgets = FindFieldWidgets(id);
            double value = 0.0;
            return widgets && widgets->text && ToNumber(widgets->text->text(), value)
                && value >= minimum && value <= maximum && (!integer || std::trunc(value) == value);
        };
        QString reason;
        if (!inRange("artifact-iterations", 1, 16, true))
            reason = QStringLiteral("迭代次数必须为 1 到 16 的整数。");
        else if (!inRange("artifact-factor", 0, 1, false))
            reason = QStringLiteral("扩散系数必须在 0 到 1 之间。");
        else if (!inRange("artifact-slab", 1, 1024, true))
            reason = QStringLiteral("分块深度必须为 1 到 1024 的整数。");
        else if (!inRange("artifact-diffusion-threshold", std::numeric_limits<double>::denorm_min(), 1e30, false))
            reason = QStringLiteral("扩散阈值必须大于 0 且不超过 1e30。");
        if (!reason.isEmpty()) { SetStatus(reason, true); return; }
    }
    // 壁厚页的测厚参数可能被参数编辑器回填成空；提交前补原型默认，避免后端因缺字段拒绝。
    if (m_spec.id == "wall" && action == "Start") {
        const QList<QPair<QString, QString>> defaults{{"wall-distance", "1"}, {"wall-spacing", "0.1"}};
        for (const auto& entry : defaults)
            for (auto& widgets : m_fields)
                if (widgets.fieldId == entry.first && widgets.text) {
                    if (widgets.text->text().trimmed().isEmpty()) {
                        widgets.text->setText(entry.second);
                        m_values.insert(entry.first, entry.second);
                    }
                    break;
                }
    }
    // 数字字段的本地校验：非空但不是有限数字时直接拦住，避免把非法值送进后端。
    for (const auto& group : m_spec.groups) {
        for (const auto& spec : group.fields) {
            const auto kind = spec.bindKind;
            if (kind != "number" && kind != "integer" && kind != "u64string" && kind != "ratio"
                && kind != "positive" && kind != "nonnegative" && kind != "presenceNumber"
                && kind != "rangeLow" && kind != "rangeHigh") continue;
            // 孔隙阈值最后编辑的是绝对值时，比例只是换算显示，不参与 0..1 资格校验。
            if (m_spec.id == "gap" && spec.id == "gap-ratio" && m_gapThresholdMode == "AbsoluteValue") continue;
            const FieldWidgets* widgets = nullptr;
            for (const auto& candidate : m_fields) if (candidate.fieldId == spec.id) { widgets = &candidate; break; }
            if (!widgets || !widgets->row || !widgets->row->isVisible() || !widgets->text) continue;
            const auto raw = widgets->text->text().trimmed();
            if (raw.isEmpty()) {
                if (kind == "ratio" || kind == "positive" || kind == "nonnegative") {
                    SetStatus(QString("参数无效：%1 不能为空").arg(spec.label), true);
                    return;
                }
                continue;
            }
            double number = 0.0;
            if (!ToNumber(raw, number)) {
                SetStatus(QString("参数无效：%1 必须为有限数字").arg(spec.label), true);
                return;
            }
            if (kind == "ratio" && (number < 0.0 || number > 1.0)) {
                SetStatus(QString("参数无效：%1 必须在 0 到 1 之间").arg(spec.label), true);
                return;
            }
            if (kind == "positive" && !(number > 0.0)) {
                SetStatus(QString("参数无效：%1 必须大于 0").arg(spec.label), true);
                return;
            }
            if (kind == "nonnegative" && number < 0.0) {
                SetStatus(QString("参数无效：%1 不能为负数").arg(spec.label), true);
                return;
            }
            if ((kind == "integer" || kind == "u64string") && std::trunc(number) != number) {
                SetStatus(QString("参数无效：%1 必须为整数").arg(spec.label), true);
                return;
            }
        }
    }
    if (button.id == "roi-save" && m_panel) { SaveRoiDraft(); return; }
    // 表面测定：选区 ROI 的结果是完整表面上的选片（selectedAreaMM2/selectionMesh），
    // 选中 ROI 后单独显示选区摘要；网格点数仍是完整表面点数。
    if (button.id == "surface-run" && m_panel) {
        // 新一次提交开始：清掉上一次失败/校验提示；随后两条路径各自显示终态。
        SetStatus(QString(), false);
        const auto observed = m_panel->GetObservedState();
        const auto selectedParameters = observed.value("selectedParameters").toObject();
        // 无 active 的历史重算：以所选正式代的规范参数构造完整请求快照，不继承面板旧草稿。
        const bool historyOnly = !observed.value("selectedGeneration").toString().isEmpty()
            && !observed.value("selectedIsActive").toBool()
            && observed.value("activeGeneration").toString().isEmpty()
            && !selectedParameters.isEmpty();
        QJsonObject params;
        QString roiUsage;
        if (historyOnly) {
            const auto valueOrNull = [&selectedParameters](const char* key) {
                const QLatin1String name(key);
                return selectedParameters.contains(name)
                    ? selectedParameters.value(name) : QJsonValue();
            };
            params = QJsonObject{
                {QStringLiteral("componentSelection"), valueOrNull("componentSelection")},
                {QStringLiteral("initialIsoValue"), valueOrNull("initialIsoValue")},
                {QStringLiteral("materialRange"), valueOrNull("materialRange")},
                {QStringLiteral("seedModelPoint"), valueOrNull("seedModelPoint")},
                {QStringLiteral("minimumObjectVoxels"), valueOrNull("minimumObjectVoxels")},
                {QStringLiteral("analysisRoi"), valueOrNull("analysisRoi")},
                {QStringLiteral("parentGeneration"), valueOrNull("parentGeneration")},
                // Track 3 新增的规范快照键：历史重算必须沿用它当时的阈值来源与 ROI 语义。
                {QStringLiteral("method"), valueOrNull("method")},
                {QStringLiteral("roiUsage"), valueOrNull("roiUsage")},
                {QStringLiteral("backgroundSampleRoi"), valueOrNull("backgroundSampleRoi")},
                {QStringLiteral("materialSampleRoi"), valueOrNull("materialSampleRoi")},
                {QStringLiteral("searchDistanceMM"), valueOrNull("searchDistanceMM")}};
        } else {
            // 阈值来源与 ROI 作用方式必须显式下发：切回自动/手动时清掉样本 ROI 与
            // RoiMeanIso50 残留，切到裁片模式时清掉局部搜索距离。
            const auto sourceKind = m_values.value(QStringLiteral("surface-source")).toString();
            const auto backgroundSampleRoi = RoiFieldRef(QStringLiteral("surface-bg-roi"));
            const auto materialSampleRoi = RoiFieldRef(QStringLiteral("surface-mat-roi"));
            if (sourceKind == QLatin1String("roiSamples")
                && (backgroundSampleRoi.isEmpty() || materialSampleRoi.isEmpty())) {
                SetStatus(QStringLiteral("请选择背景样本 ROI 与材料样本 ROI。"), true);
                return;
            }
            // LocalSurface 的搜索距离原文先行校验：0 合法（紧贴 ROI 边界），
            // 负数/非数字不能静默吞成 null，必须让用户看见可处理的错误。
            roiUsage = m_values.value(QStringLiteral("surface-roi-mode")).toString();
            if (roiUsage != QLatin1String("LocalSurface")) roiUsage = QStringLiteral("SelectionOnly");
            QString searchDistanceText;
            for (const auto& widgets : m_fields)
                if (widgets.fieldId == QLatin1String("surface-search-distance") && widgets.text) {
                    searchDistanceText = widgets.text->text().trimmed();
                    break;
                }
            if (roiUsage == QLatin1String("LocalSurface") && !searchDistanceText.isEmpty()) {
                double distance = 0.0;
                if (!ToNumber(searchDistanceText, distance) || distance < 0.0) {
                    SetStatus(QStringLiteral("局部搜索距离须为非负有限数值（或留空默认）。"), true);
                    return;
                }
            }
            params = Collect("GlobalAutomatic", true);
            if (m_collectInvalid) return;
            const auto patch = SurfaceRoiSubmission(sourceKind, roiUsage,
                backgroundSampleRoi, materialSampleRoi, QJsonValue(searchDistanceText));
            for (auto it = patch.constBegin(); it != patch.constEnd(); ++it)
                params.insert(it.key(), it.value());
        }
        // Host 未声明的新键不能随 SetParameters 下发，否则整条请求被拒。
        KeepSupportedSurfaceRoiKeys(params, m_panel->GetActionParameters(QStringLiteral("GlobalAutomatic")));
        const auto roi = params.value("analysisRoi").toString();
        if (historyOnly) {
            // 历史重算必须落到规范快照；落参数失败时不得回退到旧面板值继续发送。
            try {
                m_panel->SetParameters("GlobalAutomatic", params);
                params = m_panel->GetActionParameters("GlobalAutomatic");
            } catch (const std::exception& error) {
                SetStatus(QString::fromUtf8(error.what()), true);
                return;
            }
            roiUsage = params.value(QStringLiteral("roiUsage")).toString(QStringLiteral("SelectionOnly"));
        } else {
            try {
                m_panel->SetParameters("GlobalAutomatic", params);
                params = m_panel->GetActionParameters("GlobalAutomatic");
            } catch (const std::exception& error) {
                SetStatus(QString::fromUtf8(error.what()), true);
                return;
            }
        }
        if (roi.isEmpty()) { SendAction("GlobalAutomatic", true); return; }
        QPointer<PrototypePage> self(this);
        try {
            m_panel->SendAction("GlobalAutomatic", params, [self, roi, roiUsage](const QString& status, const QJsonObject& result) {
                if (!self) return;
                if (status != "Succeeded") {
                    self->SetPanelFeedback(ModulePanel::GetExecutionFailureText("Surface", status, result), true);
                    return;
                }
                self->SetStatus(QString(), false);
                const auto mesh = result.value("selectionMesh").toString();
                const auto surface = result.value("mesh").toString();
                const auto area = result.value("selectedAreaMM2").toVariant().toDouble();
                const bool localSurface = roiUsage == QLatin1String("LocalSurface");
                QString text;
                if (localSurface) {
                    // LocalSurface 产出主表面 mesh，hasSelection=false：selectionMesh 恒空、
                    // 选区面积为 0，不能据此判失败。
                    auto points = result.value("points").toVariant().toString();
                    if (points.isEmpty()) points = result.value("acceptedPoints").toVariant().toString();
                    text = surface.isEmpty()
                        ? QStringLiteral("局部表面未生成")
                        : (points.isEmpty()
                            ? QStringLiteral("局部表面测定：已生成局部表面（网格仅覆盖 ROI 邻域）")
                            : QStringLiteral("局部表面测定：已生成局部表面（%1 个点，网格仅覆盖 ROI 邻域）").arg(points));
                } else {
                    // 裁片模式不缩小网格：用户必须看到“完整表面 + 橙色选区”的明确说明，
                    // 不能把一整瓶毫无区分的白表面当成 ROI 局部结果。
                    text = mesh.isEmpty()
                        ? QStringLiteral("选区未生成（面积 %1 mm²）").arg(area)
                        : QStringLiteral("选区裁片：完整表面已生成，橙色高亮为选区（选区面积 %1 mm²）；如需网格仅保留 ROI，请切换到“局部表面（起轮廓）”。").arg(area);
                }
                self->SetLabelText("surface-selection-summary", text);
                std::cout<<"SURFACE_SELECTION roi="<<roi.toStdString()
                         <<" usage="<<roiUsage.toStdString()
                         <<" surface="<<surface.toStdString()
                         <<" mesh="<<mesh.toStdString()
                         <<" areaMM2="<<QString::number(area, 'g', 8).toStdString()<<'\n';
            });
        } catch (const std::exception& error) {
            SetStatus(QString::fromUtf8(error.what()), true);
        }
        return;
    }
    // 原型单个主按钮对应既有接口的多步流程（如 ROI 开草稿、写参数、提交）。
    if (button.extra.contains("__sequence") && m_panel) {
        const auto source = button.extra.value("__source").toString(action);
        auto params = Collect(source, true);
        for (auto it = extra.begin(); it != extra.end(); ++it) params[it.key()] = it.value();
        for (const auto& value : button.extra.value("__sequence").toArray()) {
            const auto step = value.toString();
            const auto allowed = m_panel->GetActionParameters(step);
            auto stepParams = params;
            if (!allowed.isEmpty())
                for (auto it = stepParams.begin(); it != stepParams.end();)
                    it = allowed.contains(it.key()) ? std::next(it) : stepParams.erase(it);
            try {
                if (!stepParams.isEmpty()) m_panel->SetParameters(step, stepParams);
                m_panel->SendAction(step, stepParams);
            } catch (const std::exception& error) {
                SetStatus(QString::fromUtf8(error.what()), true);
                return;
            }
        }
        return;
    }
    // 导入页主按钮：失败必须把可处理的原因呈现给用户，而不是只留在行内状态。
    if (m_spec.id == "import" && button.id == "import-action") { SendImportAction(); return; }
    // 孔隙开始检测：默认阈值仍在后台估算时先停在等待态，完成后自动发射；
    // 用户已手改阈值则直接按输入发送。
    if (m_spec.id == "gap" && action == "Start" && DeferGapStartUntilPeakEstimate()) return;
    SendAction(action, button.business, extra);

}
void PrototypePage::SyncSurfaceParametersToPanel()
{
    if (!m_panel || m_spec.id != "surface") return;
    try {
        auto params = Collect(QStringLiteral("GlobalAutomatic"), true);
        // 阈值来源/ROI 作用方式切换时必须显式清掉另一侧残留（样本 ROI、RoiMeanIso50、
        // 手动 ISO/灰度、局部搜索距离），否则 Collect 以面板旧草稿为底会继续下发。
        const auto patch = SurfaceRoiSubmission(
            m_values.value(QStringLiteral("surface-source")).toString(),
            m_values.value(QStringLiteral("surface-roi-mode")).toString(),
            RoiFieldRef(QStringLiteral("surface-bg-roi")),
            RoiFieldRef(QStringLiteral("surface-mat-roi")),
            m_values.value(QStringLiteral("surface-search-distance")));
        for (auto it = patch.constBegin(); it != patch.constEnd(); ++it)
            params.insert(it.key(), it.value());
        // Host 未声明的新键不能随 SetParameters 下发，否则整条同步被拒。
        KeepSupportedSurfaceRoiKeys(params, m_panel->GetActionParameters(QStringLiteral("GlobalAutomatic")));
        m_panel->SetParameters(QStringLiteral("GlobalAutomatic"), params);
    } catch (const std::exception&) {
        // 参数尚未合法时不阻塞输入，页脚提交仍会做完整校验。
    }
}
QJsonObject PrototypePage::Collect(const QString& action, bool visibleOnly, const QString& onlyField) const
{
    QJsonObject params;
    m_collectInvalid = false;
    if (m_panel) params = m_panel->GetActionParameters(action);
    QMap<QString, QPair<QJsonValue, QJsonValue>> ranges;
    for (const auto& group : m_spec.groups) {
        for (const auto& spec : group.fields) {
            // bindAction 可写 "Ring|Combined"，同一字段参与多模式提交。
            if (!spec.bindAction.split('|').contains(action)) continue;
            if (!onlyField.isEmpty() && spec.id!=onlyField) continue;
            const FieldWidgets* widgets = nullptr;
            for (const auto& candidate : m_fields) if (candidate.fieldId == spec.id) { widgets = &candidate; break; }
            if (!widgets) continue;
            // 隐藏但仍承载规范值的字段必须参与提交：四个内部模式值，以及圆角尺寸/半径的
            // 隐藏规范字段（可见 roi-rounded-grid 只是布局投影，不能替代数据来源）。
            const bool forceInclude = m_spec.id == "roi"
                && (spec.id == "roi-shape" || spec.id == "roi-tool"
                    || spec.id == "roi-family" || spec.id == "roi-grow-mode"
                    || spec.id == "roi-rounded-size" || spec.id == "roi-corner-radius");
            if (visibleOnly && !forceInclude && !spec.alwaysSubmit
                && (!widgets->row || !widgets->row->isVisible())) continue;
            auto value = FieldValue(spec, *widgets);
            if (!onlyField.isEmpty() && spec.type=="vector") {
                auto edited=value.toArray();
                const auto previous=GetPath(params,spec.bindPath).toArray();
                if(edited.size()==previous.size()){
                    for(int i=0;i<edited.size();++i)
                        if(previous[i].isDouble() && FormatFieldNumber(previous[i].toDouble(),spec.isIntegerValue)==widgets->vector[i]->text())
                            edited[i]=previous.at(i);
                    value=edited;
                }
            }
            if (spec.bindKind == "partTarget") {
                const auto binding = value.toObject();
                if (!binding.isEmpty()) PutPath(params, spec.bindPath, binding);
                continue;
            }
            if (spec.bindKind == "presence") {
                const bool empty = value.isUndefined() || value.isNull()
                    || (value.isString() && value.toString().isEmpty())
                    || (value.isArray() && value.toArray().isEmpty());
                if (empty) continue;
                PutPath(params, spec.bindPath, value);
                continue;
            }
            // 上下限成对提交为 JSON 数字数组（materialRange / histogramRange / storedValueRange），
            // 文本控件先转成有限数字；留空或非法时由本地校验拦截或跳过。
            if (spec.bindKind == "rangeLow" || spec.bindKind == "rangeHigh") {
                double number = 0.0;
                if (value.isDouble()) number = value.toDouble();
                else if (!ToNumber(value.toString(), number)) continue;
                auto& range = ranges[spec.bindPath];
                if (spec.bindKind == "rangeLow") range.first = number;
                else range.second = number;
                continue;
            }
            if (spec.bindKind == "constant") { PutPath(params, spec.bindPath, spec.bindConstant); continue; }
            if (spec.bindKind == "bool") { PutPath(params, spec.bindPath, value.toBool()); continue; }
            if (spec.bindKind == "axis") {
                bool ok = false;
                const int index = value.toString().toInt(&ok);
                if (!ok || index < 0 || index > 2) continue;
                QJsonArray axis{0.0, 0.0, 0.0};
                axis.replace(index, 1.0);
                PutPath(params, spec.bindPath, axis);
                continue;
            }
            if (spec.bindKind == "pointList") {
                const auto array = value.toArray();
                if (array.size() != 3) continue;
                // QJsonArray{array} 会选中拷贝构造而把内层数组压平；显式 append 保持
                // 契约要求的外层点列表 [[x, y, z]]。
                QJsonArray wrapped;
                wrapped.append(array);
                PutPath(params, spec.bindPath, wrapped);
                continue;
            }
            if (spec.bindKind == "seedList" || spec.bindKind == "splitSeeds") {
                if (!widgets->text) continue;
                QJsonArray seeds;
                bool valid = true;
                for (const auto& row : widgets->text->text().split(';', Qt::SkipEmptyParts)) {
                    const auto tokens = row.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts);
                    if (tokens.size() < 3) { valid = false; break; }
                    QJsonArray point;
                    for (int axis = 0; axis < 3; ++axis) {
                        double number = 0.0;
                        if (!ToNumber(tokens[axis], number)) { valid = false; break; }
                        point.append(number);
                    }
                    if (!valid) break;
                    if (spec.bindKind == "seedList") seeds.append(point);
                    else {
                        double target = 0.0;
                        // 模块契约把拆分子序号按 uint64 十进制字符串读取（GetId）；
                        // 这里必须发字符串，不能用 JSON double。子序号必须覆盖连续
                        // 1..N（PartSplitSeed::target），0/越界/非整数都在本地拦截。
                        if (tokens.size() < 4 || !ToNumber(tokens[3], target)
                            || target < 1.0 || std::trunc(target) != target
                            || target > static_cast<double>(std::numeric_limits<std::uint32_t>::max()))
                            { valid = false; break; }
                        seeds.append(QJsonObject{{"imageIndex", point},
                            {"target", QString::number(static_cast<qulonglong>(target))}});
                    }
                }
                if (valid && !seeds.isEmpty()) PutPath(params, spec.bindPath, seeds);
                else if (!valid) {
                    SetStatus(QStringLiteral("拆分种子无效：每行需要 x,y,z,子序号（1..N）；"
                                             "0、越界或非整数会被拒绝。"), true);
                    m_collectInvalid = true;
                }
                continue;
            }
            if (spec.bindKind == "points3") {
                // 种子行文本（x,y,z;x,y,z）转换为三维点数组；画笔路径与生长/裂纹种子共用。
                if (!widgets->text) continue;
                QJsonArray points;
                bool valid = true;
                for (const auto& row : widgets->text->text().split(';', Qt::SkipEmptyParts)) {
                    const auto tokens = row.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts);
                    if (tokens.size() < 3) { valid = false; break; }
                    QJsonArray point;
                    for (int axis = 0; axis < 3; ++axis) {
                        double number = 0.0;
                        if (!ToNumber(tokens[axis], number)) { valid = false; break; }
                        point.append(number);
                    }
                    if (!valid) break;
                    points.append(point);
                }
                if (valid && !points.isEmpty()) PutPath(params, spec.bindPath, points);
                continue;
            }
            if (spec.bindKind == "idList") {
                // 标签列表：逗号/空白分隔的十进制标签，保持字符串形态由后端解析。
                QJsonArray labels;
                for (const auto& token : value.toString().split(QRegularExpression("[,，\\s]+"), Qt::SkipEmptyParts))
                    labels.append(token);
                if (!labels.isEmpty()) PutPath(params, spec.bindPath, labels);
                continue;
            }
            if (spec.bindKind == "partRefs") {
                // 多选零件列表直接得到绑定对象数组；文本行仍按分隔符解析。
                if (value.isArray()) { PutPath(params, spec.bindPath, value); continue; }
                if (!widgets->text) continue;
                QJsonArray refs;
                for (const auto& token : widgets->text->text().split(QRegularExpression("[;,\\s]+"), Qt::SkipEmptyParts))
                    refs.append(token);
                PutPath(params, spec.bindPath, refs);
                continue;
            }
            if (spec.bindKind == "sliceCursor") {
                // 世界位置由层号与当前数据几何换算，不直接采信手写文本。
                const int axis = spec.axisIndex;
                if (axis < 0 || axis > 2) continue;
                const auto& state = m_sliceAxes[axis];
                if (!state.valid) continue;
                const int index = qBound(1, widgets->aux ? widgets->aux->text().toInt() : 1, state.count);
                PutPath(params, spec.bindPath,
                    QJsonValue(state.origin + (index - 1) * state.spacing * state.cosine));
                continue;
            }
            if (spec.bindKind == "number" || spec.bindKind == "poseScalar"
                || spec.bindKind == "positive" || spec.bindKind == "nonnegative"
                || spec.bindKind == "ratio" || spec.bindKind == "presenceNumber") {
                double number = 0.0;
                if (value.isDouble()) number = value.toDouble();
                else if (!ToNumber(value.toString(), number)) {
                    if(!onlyField.isEmpty())m_collectInvalid=true;
                    continue;
                }
                PutPath(params, spec.bindPath, QJsonValue(number));
                continue;
            }
            if (spec.bindKind == "integer" || spec.bindKind == "u64string") {
                double number = 0.0;
                if (value.isDouble()) number = value.toDouble();
                else if (!ToNumber(value.toString(), number)) continue;
                PutPath(params, spec.bindPath, spec.bindKind == "u64string"
                    ? QJsonValue(QString::number(static_cast<qulonglong>(number))) : QJsonValue(number));
                continue;
            }
            if (spec.bindKind == "numbers" || spec.bindKind == "matrix" || spec.bindKind.startsWith("numbers")) {
                const auto array = value.toArray();
                // 矩阵维度由字段声明给出（3×3=9、4×4=16）；未声明时不在此处拦，交由后端契约校验。
                int expected = spec.values.size();
                if (spec.bindKind == "matrix") expected = spec.matrixCount;
                if (spec.bindKind.startsWith("numbers") && spec.bindKind.size() > 7)
                    expected = spec.bindKind.mid(7).toInt();
                if (expected > 0 && array.size() != expected) {
                    std::cout<<"MATRIXVALID field="<<spec.id.toStdString()<<" expected="<<expected
                             <<" actual="<<array.size()<<'\n';
                    SetStatus(QString("%1 需要 %2 个有限数值。").arg(spec.label).arg(expected), true);
                    // 维度不符时不能只丢弃该字段继续发送，否则后端会用默认值执行。
                    m_collectInvalid = true;
                    continue;
                }
                // 文本被拆成数组不代表元素有效；非有限值（NaN/Inf）同样必须拦住整次提交。
                bool allFinite = true;
                for (const auto& element : array)
                    if (!element.isDouble() || !std::isfinite(element.toDouble())) { allFinite = false; break; }
                if (!allFinite) {
                    std::cout<<"MATRIXVALID field="<<spec.id.toStdString()<<" expected="<<expected
                             <<" actual="<<array.size()<<" nonFinite=1"<<'\n';
                    SetStatus(QString("%1 需要 %2 个有限数值。").arg(spec.label).arg(expected), true);
                    m_collectInvalid = true;
                    continue;
                }
                if (spec.matrixAffine) {
                    // 逐格/末行/归一化行列式校验与 Support/JsonInput.cpp 的仿射合同一致。
                    if (widgets->matrixState) {
                        ApplyMatrixValidation(spec, widgets->matrixState, false);
                        if (!widgets->matrixState->lastValid) {
                            SetStatus(widgets->matrixState->lastMessage, true);
                            std::cout<<"MATRIXVALID field="<<spec.id.toStdString()<<" affine=0\n";
                            // ROI 的平面矩阵只在 RoundedRectangle 实际提交；其它形状在下方
                            // 形状分支用页内推导覆盖，不能因残留矩阵拦住合法请求。
                            if (m_spec.id != "roi") m_collectInvalid = true;
                        }
                    } else {
                        QVector<double> affineValues;
                        for (const auto& element : array) affineValues.append(element.toDouble());
                        const auto validation = CheckAffineMatrix(affineValues);
                        if (!validation.valid) {
                            SetStatus(validation.message, true);
                            if (m_spec.id != "roi") m_collectInvalid = true;
                        }
                    }
                }
                PutPath(params, spec.bindPath, array);
                continue;
            }
            if (spec.bindKind == "contour") {
                // 适配层要求“环的数组”：外层是环，内层是 [x,y] 点对；不能把点对直接当环。
                const auto flat = value.toArray();
                QJsonArray ring;
                QJsonArray point;
                for (int index = 0; index < flat.size(); ++index) {
                    point.append(flat[index]);
                    if (point.size() == 2) { ring.append(point); point = QJsonArray(); }
                }
                if (point.size() == 1) ring.append(point);
                QJsonArray shaped; shaped.append(ring);
                std::cout<<"CONTOUR_FMT flat="<<flat.size()<<" ring="<<ring.size()<<" nests="<<shaped.size()<<'\n';
                PutPath(params, spec.bindPath, shaped);
                continue;
            }
            if (spec.bindKind == "normalEnable") {
                if (!value.toBool()) { PutPath(params, spec.bindPath, QJsonValue()); continue; }
                QJsonValue sibling;
                for (const auto& other : m_spec.groups)
                    for (const auto& otherSpec : other.fields)
                        if (otherSpec.id == "m-normal-cosine")
                            for (const auto& widgets : m_fields)
                                if (widgets.fieldId == otherSpec.id) {
                                    double number = 0.0;
                                    if (widgets.text && ToNumber(widgets.text->text(), number)) sibling = number;
                                }
                if (!sibling.isUndefined()) PutPath(params, spec.bindPath, sibling);
                continue;
            }
            if (spec.bindKind == "csv") {
                QJsonArray array;
                for (const auto& part : value.toString().split(QRegularExpression("[,，\\s]+"), Qt::SkipEmptyParts))
                    array.append(part);
                PutPath(params, spec.bindPath, array);
                continue;
            }
            PutPath(params, spec.bindPath, value);
        }
    }
    for (auto it = ranges.cbegin(); it != ranges.cend(); ++it)
        if (it->first.isDouble() && it->second.isDouble())
            PutPath(params, it.key(), QJsonArray{it->first, it->second});
    const auto storedRange = ranges.value("storedValueRange");
    if (!(storedRange.first.isDouble() && storedRange.second.isDouble()) && onlyField.isEmpty()
        && action == "EvaluateVoxelVolume" && params.value("method") == "Count")
        params["storedValueRange"] = QJsonValue::Null;
    // ROI 特殊形状：适配层（RoiTest.cpp GetRoiPrimitive）要求平面矩阵/深度/路径字段，
    // 由中心+轴/法向与当前体素几何推导；投影轮廓需要相机矩阵，当前宿主不提供，明确拒绝。
    if (m_spec.id == "roi"
        && onlyField.isEmpty() && (action == "SetDraft" || action == "Begin" || action == "Commit")) {
        // ROI 的几何校验由下方按形状完成；隐藏/残留的通用矩阵字段不再参与判定，
        // 否则会拦住掩膜引用等不依赖这些矩阵的形状。
        m_collectInvalid = false;
        const auto shape = params.value("shape").toString();
        const auto session = m_panel ? m_panel->GetSession() : std::shared_ptr<VtkAppHostSession>{};
        const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        const auto vectorOf = [](const QJsonValue& value, const std::array<double,3>& fallback) {
            const auto array = value.toArray();
            std::array<double,3> out = fallback;
            if (array.size() == 3)
                for (int index = 0; index < 3; ++index)
                    if (array[index].isDouble() && std::isfinite(array[index].toDouble()))
                        out[index] = array[index].toDouble();
            return out;
        };
        const auto center = vectorOf(params.value("centerMM"), {0.0, 0.0, 0.0});
        const auto axis = vectorOf(params.value("axis"), {0.0, 0.0, 1.0});
        const auto size = params.value("sizeMM").toArray();
        std::array<double,3> normal{axis};
        double length = std::sqrt(normal[0]*normal[0] + normal[1]*normal[1] + normal[2]*normal[2]);
        if (length <= 1e-12) { normal = {0.0, 0.0, 1.0}; length = 1.0; }
        for (auto& value : normal) value /= length;
        std::array<double,3> reference{1.0, 0.0, 0.0};
        if (std::abs(normal[0]) > 0.9) reference = {0.0, 1.0, 0.0};
        std::array<double,3> u{normal[1]*reference[2] - normal[2]*reference[1],
            normal[2]*reference[0] - normal[0]*reference[2],
            normal[0]*reference[1] - normal[1]*reference[0]};
        const double uLength = std::sqrt(u[0]*u[0] + u[1]*u[1] + u[2]*u[2]);
        if (uLength > 1e-12) for (auto& value : u) value /= uLength;
        std::array<double,3> v{normal[1]*u[2] - normal[2]*u[1],
            normal[2]*u[0] - normal[0]*u[2],
            normal[0]*u[1] - normal[1]*u[0]};
        const auto planeMatrix = [&](double scaleU, double scaleV, const std::array<double,3>& origin) {
            QJsonArray matrix;
            for (int row = 0; row < 3; ++row) {
                matrix.append(u[row] * scaleU);
                matrix.append(v[row] * scaleV);
                matrix.append(normal[row]);
                matrix.append(origin[row]);
            }
            matrix.append(0.0); matrix.append(0.0); matrix.append(0.0); matrix.append(1.0);
            return matrix;
        };
        // 深度默认一个体素沿法向的投影厚度（正负各半）。
        double voxel = 1.0;
        if (descriptor) {
            double projected = 0.0;
            for (int index = 0; index < 3; ++index)
                projected += normal[index] * normal[index] * descriptor->spacing[index] * descriptor->spacing[index];
            voxel = projected > 0.0 ? std::sqrt(projected) : descriptor->spacing[2];
        }
        const QJsonArray depth{-0.5 * voxel, 0.5 * voxel};
        if (shape == "EllipticCylinder") {
            const double scaleU = size.size() == 3 && size[0].isDouble() ? std::max(0.01, size[0].toDouble() * 0.5) : 1.0;
            const double scaleV = size.size() == 3 && size[1].isDouble() ? std::max(0.01, size[1].toDouble() * 0.5) : 1.0;
            params["planeToSource"] = planeMatrix(scaleU, scaleV, center);
            params["depthMM"] = size.size()==3 && size[2].toDouble()>0.0
                ? QJsonArray{-size[2].toDouble()*.5,size[2].toDouble()*.5}:depth;
        } else if (shape == "Contour" || shape == "ProjectedContour") {
            if (shape == "ProjectedContour") {
                // 投影轮廓需要当前三维视图的相机矩阵：sourceToView 与 viewToClip 由工作台从
                // 实际 VTK 相机读取，和用户看到的视图一致；拿不到时才拒绝保存。
                const auto projection = m_panel && m_panel->GetContext().workflow.getViewProjection
                    ? m_panel->GetContext().workflow.getViewProjection("primary-3d") : QJsonObject{};
                const auto sourceToView = projection.value("sourceToView").toArray();
                const auto viewToClip = projection.value("viewToClip").toArray();
                if (sourceToView.size() != 16 || viewToClip.size() != 16) {
                    SetStatus("投影轮廓需要当前三维视图的相机矩阵，当前不可用。", true);
                    m_collectInvalid = true;
                } else {
                    params["sourceToView"] = sourceToView;
                    params["viewToClip"] = viewToClip;
                    // 深度取源域包围盒在视图空间 z 的范围，与 ROI 特征内部的计算一致。
                    QJsonArray projectedDepth = depth;
                    if (descriptor) {
                        double nearZ = 1e300, farZ = -1e300;
                        const auto matrixAt = [&](int row, int column) {
                            return sourceToView[row * 4 + column].toDouble();
                        };
                        for (int corner = 0; corner < 8; ++corner) {
                            // 角点必须是物理源坐标 origin + direction × (spacing × 体素索引)；
                            // 直接用 extent 会把索引当毫米，非零原点/非 1 间距/负方向全部丢失。
                            double local[3] = {
                                descriptor->origin[0],
                                descriptor->origin[1],
                                descriptor->origin[2]};
                            for (int row = 0; row < 3; ++row)
                                for (int axis = 0; axis < 3; ++axis)
                                    local[row] += descriptor->direction[row * 3 + axis] * descriptor->spacing[axis]
                                        * static_cast<double>(descriptor->extent[2 * axis + (((corner >> axis) & 1) ? 1 : 0)]);
                            double z = matrixAt(2, 3);
                            for (int axis = 0; axis < 3; ++axis) z += matrixAt(2, axis) * local[axis];
                            nearZ = std::min(nearZ, -z);
                            farZ = std::max(farZ, -z);
                        }
                        const double scale = std::hypot(matrixAt(2, 0), matrixAt(2, 1), matrixAt(2, 2));
                        if (scale > 0.0 && std::isfinite(nearZ) && std::isfinite(farZ)) {
                            const double minDepth = std::max(0.0, nearZ / scale);
                            const double maxDepth = farZ / scale;
                            if (minDepth == maxDepth && minDepth > 0.0 && std::isfinite(maxDepth)) {
                                // 与 ROI 特征一致：单薄片深度向两侧各取一个可表示值，
                                // 避免评估把前端切片取整到相邻可表示值后错过该层。
                                const double lower = std::nextafter(minDepth, 0.0);
                                const double upper = std::nextafter(maxDepth,
                                    std::numeric_limits<double>::infinity());
                                projectedDepth = QJsonArray{lower,
                                    std::isfinite(upper) ? upper : maxDepth};
                            } else {
                                projectedDepth = QJsonArray{minDepth, maxDepth};
                            }
                        }
                    }
                    params["depthMM"] = projectedDepth;
                    std::cout<<"PROJECTED_FMT view="<<projection.value("viewId").toString().toStdString()
                             <<" sourceToView="<<QString::fromUtf8(QJsonDocument(sourceToView).toJson(QJsonDocument::Compact)).toStdString()<<'\n';
                }
            } else {
                // Contour 实际消费平面矩阵与深度：用户编辑的矩阵逐值校验后保留；
                // 未编辑时一律按当前数据物理中心重建，避免上一形状/上一草稿/切数据残留。
                // 基准基向量与 StartRoiShapeDraft 的 Contour 默认保持一致（同一 u/v 基）。
                const bool planeEdited = m_userEdited.contains(QStringLiteral("roi-plane-to-source"));
                if (planeEdited) {
                    QVector<double> planeValues;
                    bool hasEditor = false;
                    QString matrixMessage;
                    for (const auto& widgets : m_fields) {
                        if (widgets.fieldId != QLatin1String("roi-plane-to-source")) continue;
                        hasEditor = true;
                        if (widgets.matrix)
                            planeValues = ParseMatrixValues(widgets.matrix->toPlainText());
                        if (widgets.matrixState && !widgets.matrixState->lastValid)
                            matrixMessage = widgets.matrixState->lastMessage;
                        break;
                    }
                    if (!hasEditor)
                        for (const auto& element : params.value("planeToSource").toArray())
                            if (element.isDouble()) planeValues.append(element.toDouble());
                    const auto validation = CheckAffineMatrix(planeValues);
                    if (!validation.valid || !matrixMessage.isEmpty()) {
                        const auto message = matrixMessage.isEmpty() ? validation.message : matrixMessage;
                        SetStatus(message.isEmpty() ? QStringLiteral("平面到源矩阵无效。") : message, true);
                        m_collectInvalid = true;
                    } else {
                        QJsonArray planeArray;
                        for (const double value : planeValues) planeArray.append(value);
                        params["planeToSource"] = planeArray;
                    }
                } else {
                    std::array<double,3> centerValue{0.0, 0.0, 0.0};
                    if (descriptor) {
                        const auto center = RoiDataCenter(*descriptor);
                        for (int axis = 0; axis < 3; ++axis)
                            centerValue[axis] = center.at(axis).toDouble();
                    }
                    params["planeToSource"] = planeMatrix(1.0, 1.0, centerValue);
                }
                // 有效的非默认深度区间原样保留；仅缺失、非有限或 low>=high 时回退。
                const auto depthArray = params.value("depthMM").toArray();
                bool depthValid = depthArray.size() == 2;
                double depthLow = 0.0, depthHigh = 0.0;
                for (int index = 0; depthValid && index < 2; ++index) {
                    const auto element = depthArray.at(index);
                    if (!element.isDouble() || !std::isfinite(element.toDouble())) {
                        depthValid = false;
                        break;
                    }
                    (index == 0 ? depthLow : depthHigh) = element.toDouble();
                }
                depthValid = depthValid && depthLow < depthHigh;
                params["depthMM"] = depthValid ? depthArray : depth;
            }
        } else if (shape == "Brush") {
            params["planeToSource"] = planeMatrix(1.0, 1.0, center);
            params["depthMM"] = depth;
            QJsonArray pathArray;
            QJsonArray pathPoint{center[0], center[1], center[2]};
            pathArray.append(pathPoint);
            std::cout<<"BRUSH_FMT path="<<QString::fromUtf8(QJsonDocument(pathArray).toJson(QJsonDocument::Compact)).toStdString()<<'\n';
            params["pathMM"] = pathArray;
            params["isSliceBrush"] = false;
        } else if (shape == "MaskReference") {
            // C++ 字符串里的 "\d" 会被当作未知转义（得到字符 d），这里用 [0-9]。
            static const QRegularExpression referencePattern("^[0-9a-fA-F]{32}:[0-9]+$");
            auto mask = params.value("mask").toString();
            // 手工改写文本时 textEdited 会清掉 refId；程序化写入或残留 refId 同样以当前文本为准，
            // 否则旧选择会绕过下面的格式与对象类型校验。
            for (const auto& widgets : m_fields) {
                if (widgets.fieldId != "roi-mask-reference" || !widgets.text) continue;
                const auto selected = widgets.text->property("refId").toString();
                if (selected.isEmpty()) { mask = widgets.text->text().trimmed(); break; }
                auto display = selected;
                for (const auto& choice : m_referenceChoices.value(widgets.fieldId))
                    if (choice.first == selected) display = choice.second;
                if (widgets.text->text().trimmed() != display) mask = widgets.text->text().trimmed();
                break;
            }
            params["mask"] = mask;
            std::cout<<"MASK_FMT value="<<mask.toStdString()<<" len="<<mask.size()<<'\n';
            // 掩膜引用必须是已发布的标签图或二值掩膜，且与当前输入同一源体；
            // 只校验格式会把源体或区域几何当成掩膜送给后端，导致必然失败的请求。
            const auto graph = m_panel && m_panel->GetContext().workflow.getPublishedGraph
                ? m_panel->GetContext().workflow.getPublishedGraph() : QJsonObject{};
            QJsonObject maskNode;
            for (const auto& value : graph["nodes"].toArray())
                if (value.toObject().value("ref").toString() == mask) { maskNode = value.toObject(); break; }
            const auto maskType = maskNode.value("type").toString();
            if (mask.isEmpty()) {
                SetStatus("请从场景选取可用的标签或掩膜；空引用不能提交。", true);
                m_collectInvalid = true;
            } else if (!referencePattern.match(mask).hasMatch()) {
                SetStatus("掩膜引用格式无效，请从场景重新选择。", true);
                m_collectInvalid = true;
            } else if (maskNode.isEmpty()) {
                SetStatus("掩膜引用不存在或尚未发布；请先生成标签或掩膜，再从场景重新选取。", true);
                m_collectInvalid = true;
            } else if (maskType != "org.mvvcvtk.label-map-3d" && maskType != "org.mvvcvtk.binary-mask-3d") {
                SetStatus("掩膜引用只能指向标签图或二值掩膜；当前选择的是区域几何或其他结果。", true);
                m_collectInvalid = true;
            } else if (descriptor && !maskNode.value("parents").toArray().contains(QJsonValue(GetRefText(descriptor->dataRevision)))) {
                SetStatus("掩膜引用的源体与当前输入不一致；请切换回对应输入后重试。", true);
                m_collectInvalid = true;
            }
        }
        // 圆角矩形与轮廓实际消费 planeToSource；两者都纳入仿射/可逆矩阵校验。
        // EllipticCylinder/Brush 仍由下面的页内推导覆盖矩阵，不能用残留矩阵拦住请求。
        if (shape == "RoundedRectangle") {
            bool valid = true;
            QString message;
            for (const auto& widgets : m_fields) {
                if (widgets.fieldId != "roi-plane-to-source" || !widgets.matrixState) continue;
                ApplyMatrixValidation(ProtoField{}, widgets.matrixState,
                    !widgets.matrixState->lastValid);
                valid = widgets.matrixState->lastValid;
                message = widgets.matrixState->lastMessage;
                break;
            }
            if (valid) {
                QVector<double> values;
                for (const auto& element : params.value("planeToSource").toArray())
                    if (element.isDouble()) values.append(element.toDouble());
                const auto validation = CheckAffineMatrix(values);
                if (!validation.valid) {
                    valid = false;
                    message = validation.message;
                }
            }
            if (!valid) {
                SetStatus(message.isEmpty() ? QStringLiteral("平面到源矩阵无效。") : message, true);
                m_collectInvalid = true;
            }
        }
    }
    // 孔隙阈值三种表示共享 isoMode：按最后一次编辑提交比例或绝对值。
    if (m_spec.id == "gap" && (action == "Start" || action == "Evaluate")) {
        params["isoMode"] = m_gapThresholdMode;
        if (m_gapThresholdMode == "AbsoluteValue") params.remove("dataRangeRatio");
        else params.remove("absoluteIsoValue");
    }
    // 结果页签隐藏 detect 阈值控件，Collect(visibleOnly) 会漏掉已生效的阈值。
    // Evaluate 必须继承 Start 表单当前生效的 isoMode/背景/材料/比例或绝对阈值，
    // 否则会以默认 0.5/null 触发后端“参数与当前结果不一致”的 InvalidRequest。
    // 用户改了 Start 阈值但未重跑时继承的也是新草稿，后端仍会拒绝过时统计。
    if (m_spec.id == "gap" && action == "Evaluate" && m_panel) {
        QJsonObject startParameters;
        try { startParameters = m_panel->GetActionParameters("Start"); }
        catch (const std::exception&) { startParameters = {}; }
        if (!startParameters.isEmpty()) {
            const auto mode = startParameters.value("isoMode").toString();
            if (!mode.isEmpty()) params["isoMode"] = mode;
            const auto copyNumber = [&](const char* key) {
                const auto value = startParameters.value(key);
                if (value.isDouble() || value.isString()) params[key] = value;
            };
            copyNumber("backgroundMean");
            copyNumber("materialMean");
            if (params.value("isoMode").toString(m_gapThresholdMode) == QLatin1String("AbsoluteValue")) {
                copyNumber("absoluteIsoValue");
                params.remove("dataRangeRatio");
            } else {
                copyNumber("dataRangeRatio");
                params.remove("absoluteIsoValue");
            }
        }
    }
    // 孔隙 ROI 范围必须与勾选状态一致：未勾选显式清零，勾选却为空则拦截，
    // 绝不静默退化为全卷检测/全部统计范围。只做整单收集，避免拦住单字段提交。
    if (m_spec.id == "gap" && onlyField.isEmpty()) {
        const auto isChecked = [this](const QString& id) {
            for (const auto& widgets : m_fields)
                if (widgets.fieldId == id && widgets.check) return widgets.check->isChecked();
            return m_values.value(id).toBool();
        };
        const auto modesValue = [this](const QString& id) {
            for (const auto& widgets : m_fields) {
                if (widgets.fieldId != id || !widgets.modes) continue;
                for (auto* button : widgets.modes->buttons())
                    if (button && button->isChecked()) return button->property("fieldValue").toString();
                return QString();
            }
            return m_values.value(id).toString();
        };
        if (action == "Start") {
            if (isChecked("gap-use-detection-region")) {
                if (params.value("detectionRoi").toString().trimmed().isEmpty()) {
                    SetStatus("已启用 ROI 筛选，请选择孔隙筛选 ROI。", true);
                    m_collectInvalid = true;
                }
            } else {
                // 历史选中或跳转补丁可能仍留在面板草稿里，必须显式清除。
                params["detectionRoi"] = QString();
            }
        }
        if (action == "Evaluate") {
            if (modesValue("gap-scope") == "roi") {
                if (params.value("evaluationRoi").toString().trimmed().isEmpty()) {
                    SetStatus("统计范围选择“指定 ROI”时必须选择统计范围 ROI。", true);
                    m_collectInvalid = true;
                }
            } else {
                params["evaluationRoi"] = QString();
            }
        }
    }
    return params;
}
void PrototypePage::SendAction(const QString& action, bool business, const QJsonObject& extra)
{
    if (!m_panel) { SetStatus("当前页面暂不可用。", true); return; }
    // 新一次提交开始：上一次错误/校验提示到这里结束，不等超时也不跨提交残留。
    SetStatus(QString(), false);
    auto params = Collect(action, true);
    // 参数收集已判非法时整次请求不发送（例如方向矩阵维度或数值不符）。
    if (m_collectInvalid) return;
    for (auto it = extra.begin(); it != extra.end(); ++it) params[it.key()] = it.value();
    // 与页脚提交/面板同步路径一致：表面页 Host 未声明的新键不能随 SetParameters
    // 下发，否则整条请求会被拒绝并显示技术错误而不是可操作的中文引导。
    if (m_spec.id == "surface")
        KeepSupportedSurfaceRoiKeys(params, m_panel->GetActionParameters(action));
    std::cout<<"SEND "<<m_spec.id.toStdString()<<" "<<action.toStdString()
             <<" params="<<QString::fromUtf8(QJsonDocument(params).toJson(QJsonDocument::Compact)).toStdString()<<'\n';
    // 草稿校验通过后才允许发出业务请求。
    try {
        m_panel->SetParameters(action, params);
        params = m_panel->GetActionParameters(action);
        // SetParameters 会把 Evaluate 的阈值键洗回默认；真实分派必须再继承 Start。
        InheritGapEvaluateThresholds(m_panel, m_spec.id, action, params);
    } catch (const std::exception& error) {
        SetStatus(QString::fromUtf8(error.what()), true);
        return;
    }
    try {
        if (business) {
            // 业务动作的失败原先只落在隐藏的 ModulePanel 底栏；页面必须得到同一终态回执，
            // 用与后端一致的判定显示可见、常驻、可操作的中文引导。
            QPointer<PrototypePage> self(this);
            const auto module = m_panel->GetName();
            m_panel->SendBusinessAction(action, true,
                [self, module](const QString& status, const QJsonObject& result) {
                    if (!self) return;
                    if (QStringList{"Failed","Rejected","InvalidInput","SourceChanged"}.contains(status))
                        self->SetStatus(ModulePanel::GetExecutionFailureText(module, status, result), true);
                    else if (QStringList{"Succeeded","SucceededWithDisplayFailure","Published","FullyDetermined"}.contains(status))
                        self->SetStatus(QString(), false);
                });
        }
        else {
            // 非业务动作同样有失败终态（参数拒绝/输入失效等）；页面统一显示同一份中文引导。
            QPointer<PrototypePage> self(this);
            const auto module = m_panel->GetName();
            m_panel->SendAction(action, params,
                [self, module, action](const QString& status, const QJsonObject& result) {
                    if (!self) return;
                    if (QStringList{"Failed","Rejected","InvalidInput","SourceChanged"}.contains(status))
                        self->SetStatus(ModulePanel::GetExecutionFailureText(module, status, result), true);
                    else if (status != "Observed" && status != "ParametersCopied")
                        self->SetStatus(QString(), false);
                    // 清除孔隙结果成功后立即复位本页（页码/计数/编号/显隐/动作按钮），
                    // 不能等用户切页才刷新。
                    if (module == QLatin1String("Gap") && action == QLatin1String("Clear")
                        && status == QLatin1String("Succeeded")) {
                        try { self->Refresh(); } catch (...) {}
                    }
                });
        }
        for (const auto& group : m_spec.groups)
            for (const auto& field : group.fields)
                if (field.bindAction.split('|').contains(action))
                    if (auto* widgets = FindFieldWidgets(field.id); widgets && widgets->text)
                        widgets->text->setModified(false);
    } catch (const std::exception& error) {
        SetStatus(QString::fromUtf8(error.what()), true);
        return;
    }
}
void PrototypePage::ShowImportFailure(const QString& category, const QString& detail)
{
    const auto text = category == "session" ? detail : ImportFailureText(category);
    SetStatus(text, true);
    QMessageBox::warning(this, QStringLiteral("导入失败"),
        category == "session" || detail.isEmpty() ? text : text + QStringLiteral("\n") + detail);
}
void PrototypePage::SendImportAction()
{
    if (!m_panel) { SetStatus("当前页面暂不可用。", true); return; }
    // 导入页是隐藏表单模型：按全部规范字段收集，不能因页/行不可见漏掉输入。
    auto params = Collect("Load", m_spec.id != QStringLiteral("import"));
    if (m_collectInvalid) return;
    const auto path = params.value("filePath").toString().trimmed();
    const bool tiffMode = params.value("importMode").toString() == "TiffFolder";
    const QFileInfo file(path);
    // 读取失败先于几何判定：路径不可读时后端的尺寸/类型错误没有意义。
    // RAW 沿用单文件契约；TIFF 序列要求文件夹可读，尺寸由扫描自动填充。
    const bool pathValid = tiffMode
        ? (file.exists() && file.isDir() && file.isReadable())
        : (file.exists() && file.isFile() && file.isReadable());
    if (path.isEmpty() || !pathValid) {
        ShowImportFailure(QStringLiteral("read"));
        return;
    }
    if (tiffMode) {
        try {
            const auto scan = ScanTiffSeriesFolder(path);
            // 序列尺寸由 TIFF 本身决定；手工 mm 间距仍由下面既有校验与参数链路保留。
            params["dimensions"] = QJsonArray{scan.width, scan.height, scan.files};
            for (const auto& group : m_spec.groups) {
                for (const auto& field : group.fields) {
                    if (field.id != "import-dimension") continue;
                    for (auto& widgets : m_fields) {
                        if (widgets.fieldId != "import-dimension") continue;
                        SetFieldValue(field, widgets, params["dimensions"]);
                        m_values.insert(field.id, params["dimensions"]);
                    }
                }
            }
        } catch (const std::exception& error) {
            SetStatus(QStringLiteral("TIFF 序列文件夹无效：") + QString::fromUtf8(error.what()), true);
            return;
        }
    }
    const auto finiteTriple = [](const QJsonValue& value, bool positive) {
        const auto array = value.toArray();
        if (array.size() != 3) return false;
        for (const auto item : array) {
            const double number = item.toDouble();
            if (!std::isfinite(number) || (positive && !(number > 0.0))) return false;
        }
        return true;
    };
    const auto dimensions = params.value("dimensions").toArray();
    bool dimensionsValid = dimensions.size() == 3;
    for (const auto item : dimensions) {
        const double number = item.toDouble();
        if (!std::isfinite(number) || number <= 0.0 || std::trunc(number) != number) dimensionsValid = false;
    }
    if (!dimensionsValid) { ShowImportFailure(QStringLiteral("size")); return; }
    if (!finiteTriple(params.value("spacingLPS"), true)) { ShowImportFailure(QStringLiteral("size")); return; }
    if (!finiteTriple(params.value("originLPS"), false)) { ShowImportFailure(QStringLiteral("params")); return; }
    const auto direction = params.value("directionLPS").toArray();
    bool directionValid = direction.size() == 9;
    for (const auto item : direction)
        if (!std::isfinite(item.toDouble())) directionValid = false;
    if (!directionValid) { ShowImportFailure(QStringLiteral("params")); return; }
    const QPointer<PrototypePage> self(this);
    const auto complete = [self](const QString& status, const QJsonObject& result) {
        if (!self) return;
        if (status == "Succeeded" || status == "SucceededWithDisplayFailure") {
            self->SetStatus(QStringLiteral("数据已载入。"), false);
            return;
        }
        const auto message = result.value("message").toString();
        const auto category = result.value("importFailureCategory").toString(ImportFailureCategory(message));
        self->ShowImportFailure(category, message);
    };
    try {
        if (onImport) {
            onImport(params, complete);
            return;
        }
        m_panel->SendAction("Load", params, complete);
    } catch (const std::exception& error) {
        complete("InvalidInput", {{"message", QString::fromUtf8(error.what())}});
    }
}
bool PrototypePage::IsFieldActive(const ProtoField& field) const
{
    // 导入页是隐藏表单模型：页/行不可见不代表字段未设置，页脚就绪判断按规范值处理。
    if (m_spec.id == QStringLiteral("import")) return true;
    for (const auto& item : m_fields) if (item.fieldId == field.id) return item.row && item.row->isVisible();
    return false;
}
QString PrototypePage::ReferenceDisplayName(const QString& fieldId, const QString& ref) const
{
    for (const auto& choice : m_referenceChoices.value(fieldId))
        if (choice.first == ref) return choice.second;
    if (fieldId == "roi-mask-reference" && !ref.isEmpty()) return QStringLiteral("掩膜");
    if (fieldId == "roi-edit-target" && !ref.isEmpty() && ref == m_selectedRoiRef && !m_selectedRoiName.isEmpty())
        return m_selectedRoiName;
    // 缓存未命中时再查 ROI 目录；仍解析不到也不能把 32 位修订哈希直接显示给用户。
    static const QRegularExpression revisionPattern(QStringLiteral("^[0-9a-fA-F]{32}:[0-9]+$"));
    if (!ref.isEmpty() && revisionPattern.match(ref).hasMatch()) {
        try {
            if (m_panel)
                if (const auto session = m_panel->GetSession())
                    if (const auto roi = session->GetRoiDescriptor(GetRef(ref))) {
                        const auto name = QString::fromStdString(roi->metadata.name);
                        return name.isEmpty() ? QStringLiteral("区域（已选）") : name;
                    }
        } catch (...) {}
        return QStringLiteral("已选对象");
    }
    return ref;
}
QString PrototypePage::RoiFieldRef(const QString& id) const
{
    for (const auto& widgets : m_fields) {
        if (widgets.fieldId != id || !widgets.text) continue;
        const auto ref = widgets.text->property("refId").toString();
        return ref.isEmpty() ? widgets.text->text().trimmed() : ref;
    }
    return {};
}
void PrototypePage::ResetRoiSession()
{
    if (!m_panel || m_spec.id != "roi") return;
    m_roiEditTarget.clear();
    m_roiEditActive = false;
    m_roiEditRequested = false;
    m_roiEditSettled = false;
    m_roiEditFailed = false;
    m_roiOperationPending = false;
    ++m_roiOperationSerial; // 旧运算回调失效，不得结束新会话的 pending。
    const bool toolStarting = m_roiToolPending;
    ResetRoiCreationForm();
    // 切页签后旧草稿不能留给新目标；Cancel 在适配层同步完成。
    if (toolStarting || m_panel->GetObservedState().value("hasDraft").toBool()) {
        try { m_panel->SendAction("Cancel", QJsonObject{}); } catch (const std::exception&) {}
    }
    m_roiDraftOpen = false;
    m_roiTool.clear();
    m_roiToolDraft = false;
    m_roiModeCleared.clear();
    SyncRoiToolField();
    UpdateFooterState();
}
void PrototypePage::ApplyRoiPickedSeed(const QJsonObject& state)
{
    if(m_roiTool!="PickSeed" || m_roiOperationPending)return;
    const auto seed=state.value("pickedSeed").toArray();
    const auto revision=state.value("pickedSeedRevision").toString();
    if(seed.size()!=3 || revision==m_roiPickedSeedRevision)return;
    const auto family=OperationFamily();
    if(family!="grow" && family!="crack")return;
    auto* widgets=FindFieldWidgets(family=="grow"?"roi-grow-seeds":"roi-crack-seeds");
    if(!widgets || !widgets->text)return;
    m_roiPickedSeedRevision=revision;
    QStringList coordinates;
    for(const auto& coordinate:seed)coordinates.append(FormatExactNumber(coordinate.toDouble()));
    auto seeds=widgets->text->text().split(';',Qt::SkipEmptyParts);
    if(seeds.isEmpty())seeds.append(coordinates.join(','));
    else seeds[0]=coordinates.join(',');
    if(SetSeedRows(widgets->fieldId,seeds.join(';')))(void)RunRoiOperation(true);
}

void PrototypePage::ApplyRoiDraftGeometry(const QJsonObject& geometry,const QString& correctedField)
{
    if(m_spec.id!="roi" || !m_roiDraftOpen || geometry.isEmpty()
        || (correctedField.isEmpty() && geometry==m_roiDraftGeometry))return;
    const auto previous=m_roiDraftGeometry;
    m_roiDraftGeometry=geometry;
    const auto shape=geometry.value("shape").toString();
    m_building=true;
    for(const auto& group:m_spec.groups)for(const auto& field:group.fields){
        if(field.bindAction!="SetDraft" || field.bindPath.isEmpty())continue;
        auto value=GetPath(geometry,field.bindPath);
        if(value.isNull() || value.isUndefined())continue;
        if(field.id!=correctedField && (value==GetPath(previous,field.bindPath)
            || m_dirtyFields.contains(field.id) || m_roiRejectedFields.contains(field.id)))continue;
        auto* widgets=FindFieldWidgets(field.id);
        if(!widgets)continue;
        // 聚焦中的多行矩阵正在被用户键入：实时回填不得改写文本与光标。
        if (field.id != correctedField && !previous.isEmpty()
            && widgets->matrix && !widgets->matrixState
            && !widgets->matrix->isReadOnly() && widgets->matrix->hasFocus())
            continue;
        if(field.id=="roi-shape"){
            SetModesValueIgnoringEnabled(field,*widgets,value);
            m_roiModeCleared.remove(field.id);
        }else if(field.bindKind=="contour"){
            // The page edits the first ring. Other rings stay in the Host draft.
            const auto rings=value.toArray();
            QJsonArray flat;
            if(!rings.isEmpty())for(const auto& point:rings.at(0).toArray())
                for(const auto& coordinate:point.toArray())flat.append(coordinate);
            value=flat;
            SetFieldValue(field,*widgets,value);
        }else if(field.bindKind=="points3" || field.bindKind=="idList"){
            QStringList rows;
            for(const auto& element:value.toArray()){
                if(field.bindKind=="idList")rows.append(element.toString());
                else{
                    QStringList coordinates;
                    for(const auto& number:element.toArray())coordinates.append(QString::number(number.toDouble(),'g',17));
                    rows.append(coordinates.join(','));
                }
            }
            SetFieldValue(field,*widgets,rows.join(field.bindKind=="idList"?",":";"));
        }else SetFieldValue(field,*widgets,value);
        m_values.insert(field.id,value);
    }
    m_building=false;
    if(shape!=previous.value("shape").toString()){
        UpdateConditions();
        UpdateFooterState();
    }
    if(shape=="RoundedRectangle")RefreshRoundedGrid();
}

void PrototypePage::ApplyRoiDraftField(const ProtoField& field)
{
    if(!m_panel || !m_roiDraftOpen || m_roiSessionDeparted || field.bindAction!="SetDraft"
        || field.id=="roi-shape" || !OperationFamily().isEmpty())return;
    if(field.id=="roi-selection-mode"){
        if(m_roiTool=="DrawBrush2D" || m_roiTool=="DrawBrush3D")ApplyRoiBrushParameters();
        else m_panel->SendAction("SetDrawingSelection",{{"selectionMode",m_values.value(field.id).toString("Replace")}});
        m_dirtyFields.remove(field.id);
        return;
    }
    m_dirtyFields.insert(field.id);
    try{
        if(m_panel->getRoiDraftGeometry){
            const auto state=m_panel->getRoiDraftGeometry();
            if(state.value("isDragging").toBool())return;
            ApplyRoiDraftGeometry(state.value("geometry").toObject());
        }
        const auto current=m_panel->GetActionParameters("SetDraft");
        auto params=Collect("SetDraft",false,field.id);
        const auto reject=[&]{
            m_roiRejectedFields.insert(field.id);
            SetStatus(QStringLiteral("参数无效：%1").arg(field.label),true);
        };
        if(field.bindKind=="positive" && !ValidateRoiRadius()){m_roiRejectedFields.insert(field.id);return;}
        if(m_collectInvalid){reject();return;}
        const auto path=field.bindPath;
        if(m_roiDraftGeometry.value("isSliceEllipse").toBool()){
            params["isSliceEllipse"]=true;
            params["circleRadius"]=m_roiDraftGeometry.value("circleRadius");
        }
        if(path=="name" || path=="description" || path=="isArchived" || path=="outputMode"){
            m_panel->SetParameterPatch("SetDraft",QJsonObject{{path,params.value(path)}});
            m_roiRejectedFields.remove(field.id);
            m_dirtyFields.remove(field.id);
            if(m_roiRejectedFields.isEmpty())SetStatus(QString(),false);
            return;
        }
        if(!m_panel->applyRoiDraftParameters || m_roiDraftGeometry.isEmpty())return;
        if(path=="contours"){
            auto rings=current.value(path).toArray();
            const auto changed=params.value(path).toArray();
            if(!rings.isEmpty() && !changed.isEmpty()){
                rings[0]=changed[0];
                params[path]=rings;
            }
        }
        const bool elliptic=m_roiDraftGeometry.value("shape").toString()=="EllipticCylinder";
        const bool sliceEllipse=elliptic && m_roiDraftGeometry.value("isSliceEllipse").toBool();
        if(sliceEllipse && (path=="axis" || path=="planeToSource")){reject();return;}
        if(elliptic
            && (path=="centerMM" || path=="sizeMM" || path=="axis")){
            // The panel's optional-value controls can omit decomposition fields.
            // Merge the one edited field into the accepted complete affine draft.
            const auto values=[&](const QString& key){
                return (key==path?params.value(key):m_roiDraftGeometry.value(key)).toArray();
            };
            auto matrix=m_roiDraftGeometry.value("planeToSource").toArray();
            auto depth=m_roiDraftGeometry.value("depthMM").toArray();
            if(matrix.size()!=16 || depth.size()!=2){reject();return;}
            const auto center=values("centerMM");
            const auto size=values("sizeMM");
            const auto normal=values("axis");
            if(center.size()!=3 || size.size()!=3 || normal.size()!=3){reject();return;}
            const double middle=(depth[0].toDouble()+depth[1].toDouble())*.5;
            const auto norm=[](const std::array<double,3>& p){return std::hypot(p[0],p[1],p[2]);};
            const auto column=[&](int a){return std::array<double,3>{matrix[a].toDouble(),matrix[4+a].toDouble(),matrix[8+a].toDouble()};};
            if(path=="sizeMM"){
                for(int a=0;a<3;++a)if(!(size[a].toDouble()>0.) || !(norm(column(a))>0.)){reject();return;}
                const bool circle=sliceEllipse && params.value("circleRadius").toDouble()>0.;
                const auto oldX=2.*norm(column(0)),oldY=2.*norm(column(1));
                const auto diameter=std::abs(size[0].toDouble()-oldX)>=std::abs(size[1].toDouble()-oldY)
                    ? size[0].toDouble():size[1].toDouble();
                if(circle)params["circleRadius"]=diameter*.5;
                for(int a=0;a<2;++a){
                    const auto factor=(circle?diameter:size[a].toDouble())/(2.*norm(column(a)));
                    for(int r=0;r<3;++r)matrix[r*4+a]=matrix[r*4+a].toDouble()*factor;
                }
                const auto half=size[2].toDouble()/(2.*norm(column(2)));
                depth=QJsonArray{middle-half,middle+half};
            }else if(path=="axis"){
                // Align the ellipse axis while preserving the two half-axis lengths
                // and the old in-plane direction whenever it stays defined.
                std::array<double,3> z{normal[0].toDouble(),normal[1].toDouble(),normal[2].toDouble()};
                const auto length=norm(z);
                if(!(length>0.)){reject();return;}
                for(auto& v:z)v/=length;
                auto u=column(0);
                const auto dot=[&](const std::array<double,3>& a){return a[0]*z[0]+a[1]*z[1]+a[2]*z[2];};
                const auto project=[&](std::array<double,3>& a){
                    const auto along=dot(a);for(int r=0;r<3;++r)a[r]-=along*z[r];
                };
                project(u);
                if(norm(u)<1e-9){u=std::abs(z[0])<.9?std::array<double,3>{1.,0.,0.}:std::array<double,3>{0.,1.,0.};project(u);}
                const auto uLength=norm(u);
                for(auto& v:u)v/=uLength;
                const std::array<double,3> v{z[1]*u[2]-z[2]*u[1],z[2]*u[0]-z[0]*u[2],z[0]*u[1]-z[1]*u[0]};
                const std::array<double,3> lengths{norm(column(0)),norm(column(1)),norm(column(2))};
                for(int r=0;r<3;++r){matrix[r*4]=u[r]*lengths[0];matrix[r*4+1]=v[r]*lengths[1];matrix[r*4+2]=z[r]*lengths[2];}
            }
            std::array<double,3> translation{};
            for(int r=0;r<3;++r)translation[r]=center[r].toDouble()-middle*matrix[r*4+2].toDouble()-matrix[r*4+3].toDouble();
            if(sliceEllipse){
                const auto x=column(0),y=column(1);
                std::array<double,3> n{x[1]*y[2]-x[2]*y[1],x[2]*y[0]-x[0]*y[2],x[0]*y[1]-x[1]*y[0]};
                const auto length=norm(n);
                if(!(length>0.) || !std::isfinite(length)){reject();return;}
                for(auto& v:n)v/=length;
                const auto along=translation[0]*n[0]+translation[1]*n[1]+translation[2]*n[2];
                for(int r=0;r<3;++r)translation[r]-=along*n[r];
            }
            for(int r=0;r<3;++r)matrix[r*4+3]=matrix[r*4+3].toDouble()+translation[r];
            params["planeToSource"]=matrix;
            params["depthMM"]=depth;
        }
        // Preserve the drawn path and frozen view matrices from the accepted
        // draft. Collect only merges the field the user changed.
        if(path=="centerMM" && params.value("shape").toString()=="Brush"){
            auto points=current.value("pathMM").toArray();
            if(points.isEmpty()){reject();return;}
            const auto oldCenter=points.at(0).toArray(),newCenter=params.value(path).toArray();
            if(oldCenter.size()!=3 || newCenter.size()!=3){reject();return;}
            for(int i=0;i<points.size();++i){
                auto point=points.at(i).toArray();
                for(int a=0;a<3;++a)point[a]=point[a].toDouble()+newCenter[a].toDouble()-oldCenter[a].toDouble();
                points[i]=point;
            }
            auto plane=params.value("planeToSource").toArray();
            if(plane.size()!=16){reject();return;}
            for(int a=0;a<3;++a)plane[a*4+3]=plane[a*4+3].toDouble()+newCenter[a].toDouble()-oldCenter[a].toDouble();
            params["planeToSource"]=plane;params["pathMM"]=points;
        }
        if(params!=current){
            params["__editActivePrimitive"]=true;
            const auto error=m_panel->applyRoiDraftParameters(params);
            if(error!=RoiError::None){
                m_roiRejectedFields.insert(field.id);
                SetStatus(RoiErrorText(static_cast<int>(error)),true);
                return;
            }
        }
        m_roiRejectedFields.remove(field.id);
        // 只有真正成功（含无差异的幂等提交）才离开脏集合；被拒绝的字段必须保留，
        // 否则 FlushRoiDraftFields 既不会重试、又因拒绝名单非空而永久锁死“确认”。
        m_dirtyFields.remove(field.id);
        if(m_roiRejectedFields.isEmpty())SetStatus(QString(),false);
        if(m_panel->getRoiDraftGeometry){
            const auto geometry=m_panel->getRoiDraftGeometry().value("geometry").toObject();
            // The plane may project the requested translation to zero.
            ApplyRoiDraftGeometry(geometry,sliceEllipse && path=="centerMM"?field.id:QString{});
        }
    }catch(const std::exception& error){
        m_roiRejectedFields.insert(field.id);
        SetStatus(QString::fromUtf8(error.what()),true);
    }
}

bool PrototypePage::FlushRoiDraftFields()
{
    if(!ValidateRoiRadius())return false;
    if(m_panel->getRoiDraftGeometry){
        const auto state=m_panel->getRoiDraftGeometry();
        if(state.value("isDragging").toBool())return false;
        ApplyRoiDraftGeometry(state.value("geometry").toObject());
    }
    for(const auto& group:m_spec.groups)for(const auto& field:group.fields)
        if(m_dirtyFields.contains(field.id) && field.bindAction=="SetDraft")ApplyRoiDraftField(field);
    return m_roiRejectedFields.isEmpty();
}

void PrototypePage::StartRoiShapeDraft()
{
    if (!m_panel || m_roiSessionDeparted || m_roiDraftOpen || m_roiShapePending
        || m_values.value("roi-task").toString("create")!="create" || !OperationFamily().isEmpty()) return;
    const auto shape=m_values.value("roi-shape").toString();
    if(shape.isEmpty() || shape=="MaskReference" || !m_panel->GetSession())return;
    const auto input=m_panel->GetSession()->GetImageDescriptor();
    if(!input)return;
    RefreshDataDefaults();
    if(!ValidateRoiRadius())return;
    ClearInheritedRoiEditName();
    auto params=Collect("SetDraft",true);
    if(m_collectInvalid)return;
    if(shape=="Contour" || shape=="ProjectedContour"){
        const auto rings=params.value("contours").toArray();
        if(rings.isEmpty() || rings.at(0).toArray().size()<3){
            const double halfWidth=shape=="Contour"
                ? .1*std::min(input->spacing[0]*input->dims[0],input->spacing[1]*input->dims[1]) : .35;
            QJsonArray ring;
            for(const auto& p:{QJsonArray{-halfWidth,-halfWidth},QJsonArray{halfWidth,-halfWidth},
                              QJsonArray{halfWidth,halfWidth},QJsonArray{-halfWidth,halfWidth}})ring.append(p);
            params["contours"]=QJsonArray{QJsonValue(ring)};
            if(shape=="Contour" && !m_userEdited.contains(QStringLiteral("roi-plane-to-source"))){
                // 未编辑的默认平面由 Collect 平移到数据中心；用户明确编辑的有效矩阵
                // 不得在这一步被中心平移覆盖。
                auto plane=params.value("planeToSource").toArray();
                if(plane.size()==16){
                    const auto center=RoiDataCenter(*input);
                    for(int r=0;r<3;++r)plane[4*r+3]=center.at(r);
                    params["planeToSource"]=plane;
                }
            }
        }
    }
    // 输出方式跟随用户当前选择；UpdateTarget 必须带目标修订，Host 才能在提交时就地更新。
    const auto outputMode=m_values.value("roi-output-mode").toString("CreateNew");
    if(outputMode=="UpdateTarget"){
        QString target=RoiFieldRef("roi-edit-target");
        if(target.isEmpty())target=m_selectedRoiRef;
        if(target.isEmpty()){
            SetStatus(QStringLiteral("请先在场景树选择要更新的 ROI。"),true);
            return;
        }
        params["roi"]=target;
    }
    // 圆角矩形直接消费平面矩阵；用户未编辑时一律按当前体数据方向与物理中心重建单位正交
    // 平面，不能只在矩阵恰为单位阵时才重建——上一形状/草稿可能残留带缩放的矩阵，
    // 会把圆角矩形的物理尺寸整体放大。
    if(shape=="RoundedRectangle" && !m_userEdited.contains(QStringLiteral("roi-plane-to-source"))){
        const auto center=RoiDataCenter(*input);
        QJsonArray defaultPlane;
        for(int row=0;row<3;++row){
            for(int axis=0;axis<3;++axis)defaultPlane.append(input->direction[row*3+axis]);
            defaultPlane.append(center.at(row));
        }
        defaultPlane.append(0);defaultPlane.append(0);defaultPlane.append(0);defaultPlane.append(1);
        params["planeToSource"]=defaultPlane;
    }
    params["outputMode"]=outputMode;
    const auto serial=BeginRoiDraftIntent();
    m_roiShapePending=true;
    QPointer<PrototypePage> self(this);
    try{
        m_panel->SendAction("Begin",params,[self,serial](const QString& status,const QJsonObject& result){
            if(!self || !self->IsRoiDraftIntentCurrent(serial))return;
            self->m_roiShapePending=false;
            if(status!="Succeeded" && status!="SucceededWithDisplayFailure"){
                const auto message=result.value("message").toString();
                self->SetStatus(message.isEmpty()?RoiErrorText(result.value("error").toInt()):message,true);
                self->UpdateFooterState();
                return;
            }
            self->m_roiDraftOpen=true;
            self->m_roiToolDraft=true;
            if(self->m_panel->getRoiDraftGeometry)
                self->ApplyRoiDraftGeometry(self->m_panel->getRoiDraftGeometry().value("geometry").toObject());
            self->m_panel->SendAction("EditControlPoint",{});
            if (self->m_roiSessionDeparted && self->m_panel->setRoiPageActive)
                self->m_panel->setRoiPageActive(false);
            self->UpdateFooterState();
        });
    }catch(const std::exception& error){
        m_roiShapePending=false;
        SetStatus(QString::fromUtf8(error.what()),true);
    }
}
void PrototypePage::SetRoiTool(const QString& tool)
{
    if (!m_panel || m_spec.id != "roi" || m_roiSessionDeparted) return;
    const auto selected = (tool.isEmpty() || tool == "None") ? QString() : tool;
    if (selected.isEmpty()) { EndRoiTool(); return; }
    const auto serial = BeginRoiDraftIntent();
    m_roiShapePending = false;
    // SendAction observes the Host before dispatch and delivers the completion later.
    m_roiToolPending = true;
    m_roiTool = selected;
    m_roiObservedBrushRadius.reset();
    const auto selectedMode=m_values.value("roi-selection-mode").toString("Replace");
    SyncRoiToolField();
    UpdateFooterState();
    const auto start = [self=QPointer<PrototypePage>(this), selected, selectedMode, serial] {
        if (!self || !self->m_panel || self->m_roiTool!=selected || self->m_roiSessionDeparted
            || !self->IsRoiDraftIntentCurrent(serial)) return;
        if(selected=="DrawBrush2D" || selected=="DrawBrush3D"){self->ApplyRoiBrushParameters();return;}
        QJsonObject options{{"selectionMode",selectedMode}};
        try {
            self->m_panel->SendAction(selected, options,
                [self, selected, serial](const QString& status, const QJsonObject& result) {
                    if(!self || self->m_roiTool!=selected || !self->IsRoiDraftIntentCurrent(serial))return;
                    self->m_roiToolPending = false;
                    // 显示失败不阻止交互：整卷下 ROI 体渲染可能返回 SucceededWithDisplayFailure。
                    if (status == "PreviewReady" || status == "Succeeded"
                        || status == "SucceededWithDisplayFailure") {
                        self->m_roiToolDraft = true;
                        self->UpdateFooterState();
                        if(selected=="DrawContour2D" || selected=="DrawContour3D")
                            self->SetStatus(selected=="DrawContour3D"
                                ? QStringLiteral("左键或 Ctrl+左键逐点画轮廓，拖动绘制套索。双击、回车或点击首点闭合，Esc 或右键取消。")
                                : QStringLiteral("左键逐点画轮廓，拖动绘制套索。双击、回车或点击首点闭合，Esc 或右键取消。"));
                        if(selected=="PickSeed")self->SetStatus(QStringLiteral("单击切片或三维视窗中的体数据以选取种子。"));
                        return;
                    }
                    std::cout << "ROI_TOOL_FAIL action=" << selected.toStdString()
                              << " status=" << status.toStdString()
                              << " error=" << result.value("error").toInt()
                              << " message=" << result.value("message").toString().toStdString() << '\n';
                    self->m_roiTool.clear();
                    self->SyncRoiToolField();
                    self->UpdateFooterState();
                });
        } catch (const std::exception&) {
            self->m_roiToolPending = false;
            self->m_roiTool.clear();
            self->SyncRoiToolField();
            self->UpdateFooterState();
        }
    };
    const auto begin = [this, start, selected, serial] {
        if (!m_panel) return;
        const bool hasDraft = m_panel->getRoiDraftGeometry
            ? m_panel->getRoiDraftGeometry().value("hasDraft").toBool()
            : m_panel->GetObservedState().value("hasDraft").toBool();
        m_roiDraftOpen = hasDraft;
        if (hasDraft) { start(); return; }
        // 保存可能已经关闭 Host 草稿，页面观察快照仍保留旧编辑状态。
        // 新工具从空草稿起步，不继承已保存对象的编辑任务或几何字段。
        m_roiDraftGeometry = {};
        m_roiToolDraft = false;
        if (m_values.value("roi-task").toString() == "edit" || !m_roiEditTarget.isEmpty())
            SetRoiDraftNameText(QStringLiteral("区域"));
        m_roiEditActive = false;
        m_roiEditRequested = false;
        m_roiEditSettled = false;
        m_values.insert("roi-task", QStringLiteral("create"));
        SyncRoiModeFieldButton("roi-task", QStringLiteral("create"));
        UpdateConditions();
        auto params=m_panel->GetActionParameters("Begin");
        params["name"] = RoiDraftNameText();
        params["__emptyDrawing"]=true;
        // 工具草稿同样尊重“更新目标”：Begin 时带上目标修订，提交才能就地更新。
        const auto outputMode=m_values.value("roi-output-mode").toString("CreateNew");
        if(outputMode=="UpdateTarget"){
            QString target=RoiFieldRef("roi-edit-target");
            if(target.isEmpty())target=m_selectedRoiRef;
            if(target.isEmpty()){
                SetStatus(QStringLiteral("请先在场景树选择要更新的 ROI。"),true);
                m_roiToolPending=false;m_roiTool.clear();SyncRoiToolField();UpdateFooterState();
                return;
            }
            params["roi"]=target;
        }
        params["outputMode"]=outputMode;
        try {
            QPointer<PrototypePage> self(this);
            m_panel->SendAction("Begin", params,
                [self, start, selected, serial](const QString& status, const QJsonObject& result) {
                    if (!self || self->m_roiTool != selected || !self->IsRoiDraftIntentCurrent(serial)) return;
                    if (status != "Succeeded" && status != "SucceededWithDisplayFailure") {
                        std::cout << "ROI_BEGIN_FAIL status=" << status.toStdString()
                                  << " error=" << result.value("error").toInt()
                                  << " message=" << result.value("message").toString().toStdString() << '\n';
                        const auto message = result.value("message").toString();
                        self->SetStatus(message.isEmpty() ? QStringLiteral("ROI 创建失败") : message, true);
                        self->m_roiToolPending = false;
                        self->m_roiTool.clear();
                        self->m_roiToolDraft = false;
                        self->SyncRoiToolField();
                        self->UpdateFooterState();
                        return;
                    }
                    self->m_roiToolDraft = true;
                    self->m_roiDraftOpen = true;
                    start();
                });
        } catch (const std::exception& error) {
            SetStatus(QString::fromUtf8(error.what()), true);
            m_roiToolPending = false;
            m_roiTool.clear();
            SyncRoiToolField();
            UpdateFooterState();
        }
    };
    begin();
}
void PrototypePage::EndRoiTool()
{
    if (m_roiToolPending) BeginRoiDraftIntent();
    m_roiTool.clear();
    m_roiObservedBrushRadius.reset();
    SyncRoiToolField();
    UpdateFooterState();
    if (!m_panel) return;
    try { m_panel->SendAction("EndDrawing", QJsonObject{}); } catch (const std::exception&) {}
}
bool PrototypePage::NeedsRoiDraftCancel() const
{
    if (m_spec.id != QLatin1String("roi")) return false;
    if (m_roiDraftOpen || m_roiShapePending || m_roiToolPending || m_roiToolDraft
        || m_roiOperationPending || m_roiEditActive || !m_roiTool.isEmpty())
        return true;
    return m_panel && m_panel->GetObservedState().value(QStringLiteral("hasDraft")).toBool();
}

void PrototypePage::ApplyRoiTierSelection(const QString& targetTier)
{
    if (m_spec.id != QLatin1String("roi") || targetTier.isEmpty()) return;
    m_values.insert(QStringLiteral("roi-tier"), targetTier);
    SyncRoiModeFieldButton(QStringLiteral("roi-tier"), targetTier);
    RoiTierSettings().setValue(QStringLiteral("roi/tier"), targetTier);
    UpdateConditions();
    UpdateFooterState();
}

void PrototypePage::RequestRoiTierSwitch(const QString& targetTier)
{
    if (!m_panel || m_spec.id != QLatin1String("roi") || m_roiTierSwitchPending) return;
    const auto previousTier = m_values.value(QStringLiteral("roi-tier")).toString(QStringLiteral("basic"));
    if (targetTier == previousTier) return;
    m_roiTierSwitchPending = true;
    m_pendingRoiTier = targetTier;
    // 先回显旧档，等 Cancel 成功后再生效新档，避免“看起来已切换”的假状态。
    SyncRoiModeFieldButton(QStringLiteral("roi-tier"), previousTier);
    if (m_body) m_body->setEnabled(false);
    if (!m_roiTool.isEmpty()) EndRoiTool();
    const quint64 serial = ++m_roiFormSerial;
    const QPointer<PrototypePage> self(this);
    const auto finish = [self, serial](bool success, const QString& message) {
        if (!self || !self->IsRoiDraftIntentCurrent(serial)) return;
        self->m_roiTierSwitchPending = false;
        if (self->m_body) self->m_body->setEnabled(self->m_spec.bodyEnabled);
        if (!success) {
            self->SyncRoiModeFieldButton(QStringLiteral("roi-tier"),
                self->m_values.value(QStringLiteral("roi-tier")).toString(QStringLiteral("basic")));
            self->SetStatus(message.isEmpty() ? QStringLiteral("取消 ROI 草稿失败，未切换档位。")
                                             : message, true);
            self->UpdateFooterState();
            return;
        }
        const auto target = self->m_pendingRoiTier;
        self->m_pendingRoiTier.clear();
        self->m_roiDraftOpen = false;
        self->m_roiShapePending = false;
        self->m_roiToolDraft = false;
        self->m_roiToolPending = false;
        ++self->m_roiOperationSerial;
        self->m_roiOperationPending = false;
        self->ClearRoiPageDraftState();
        self->ApplyRoiTierSelection(target);
        self->SetStatus(QString(), false);
    };
    try {
        m_panel->SendAction(QStringLiteral("Cancel"), QJsonObject{},
            [finish](const QString& status, const QJsonObject& result) {
                const bool ok = status == QLatin1String("Succeeded")
                    || status == QLatin1String("SucceededWithDisplayFailure");
                const auto message = result.value(QStringLiteral("message")).toString();
                finish(ok, message);
            });
    } catch (const std::exception& error) {
        finish(false, QString::fromUtf8(error.what()));
    }
    // Cancel 是短命令；若回调丢失，恢复可操作态而不是永久锁死页面。
    QTimer::singleShot(5000, this, [self, serial] {
        if (!self || !self->IsRoiDraftIntentCurrent(serial) || !self->m_roiTierSwitchPending) return;
        // 超时即推进表单代际：迟到的 Cancel 回调不得再把档位切换落下去。
        ++self->m_roiFormSerial;
        self->m_pendingRoiTier.clear();
        self->m_roiTierSwitchPending = false;
        if (self->m_body) self->m_body->setEnabled(self->m_spec.bodyEnabled);
        self->SyncRoiModeFieldButton(QStringLiteral("roi-tier"),
            self->m_values.value(QStringLiteral("roi-tier")).toString(QStringLiteral("basic")));
        self->SetStatus(QStringLiteral("取消 ROI 草稿超时，未切换档位。"), true);
        self->UpdateFooterState();
    });
}

void PrototypePage::CancelRoiDraftForModeSwitch()
{
    if (!m_panel || m_spec.id != "roi") return;
    const bool hadDraft = m_roiDraftOpen || m_roiShapePending || m_roiToolPending
        || m_panel->GetObservedState().value("hasDraft").toBool();
    if (!m_roiTool.isEmpty()) EndRoiTool();
    if (hadDraft) {
        try { m_panel->SendAction("Cancel", QJsonObject{}); } catch (const std::exception&) {}
    }
    m_roiDraftOpen = false;
    m_roiToolDraft = false;
    // 切模式使旧运算 Begin/PreviewReady 全部失效，并释放其 pending；旧回调不得再改新状态。
    ++m_roiOperationSerial;
    m_roiOperationPending = false;
    UpdateFooterState();
    // 只有本次切换确实结束了草稿才复位创建几何；无草稿时保留用户为下一次创建预填的参数。
    ResetRoiCreationForm(hadDraft);
    std::cout << "ROI_MODE_SWITCH cancel-draft" << '\n';
}
bool PrototypePage::LeaveRoiEditForModeSwitch()
{
    if (!m_roiEditActive && !m_roiEditRequested && m_values.value("roi-task").toString() != "edit")
        return false;
    CancelRoiDraftForModeSwitch();
    ClearRoiPageDraftState();
    ClearInheritedRoiEditName();
    m_values.insert("roi-task", QStringLiteral("create"));
    SyncRoiModeFieldButton("roi-task", QStringLiteral("create"));
    return true;
}
void PrototypePage::SyncRoiToolField()
{
    const auto value = m_roiTool.isEmpty() ? QString("None") : m_roiTool;
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != "roi-tool" || !widgets.modes) continue;
        for (auto* button : widgets.modes->buttons()) {
            if (button->property("fieldValue").toString() != value) continue;
            const QSignalBlocker blocker(widgets.modes);
            for (auto* other : widgets.modes->buttons())
                if (other != button && other->isChecked()) other->setChecked(false);
            button->setChecked(true);
            break;
        }
        m_values.insert("roi-tool", value);
        break;
    }
    RefreshRoiModeGrid();
}
void PrototypePage::ApplyRoiBrushRadius(const QJsonValue& radius)
{
    if(m_roiSessionDeparted || (m_roiTool!="DrawBrush2D" && m_roiTool!="DrawBrush3D") || !radius.isDouble())return;
    const auto value=radius.toDouble();
    if(!std::isfinite(value) || value<=0. || m_roiObservedBrushRadius==value)return;
    auto* widgets=FindFieldWidgets("roi-brush-radius");
    if(!widgets || !widgets->text)return;
    m_roiObservedBrushRadius=value;
    const auto text=FormatExactNumber(value);
    const QSignalBlocker blocker(widgets->text);
    widgets->text->setText(text);
    widgets->text->setToolTip(text);
    m_values.insert("roi-brush-radius",text);
}
void PrototypePage::ApplyRoiBrushParameters()
{
    if(!m_panel || !m_roiDraftOpen || m_roiSessionDeparted
        || (m_roiTool!="DrawBrush2D" && m_roiTool!="DrawBrush3D"))return;
    if(m_panel->getRoiDraftGeometry){
        const auto current=m_panel->getRoiDraftGeometry();
        if(!m_roiToolPending && current.value("isDragging").toBool())return;
    }
    auto params=m_panel->GetActionParameters("SetDraft");
    double radius = 1.0;
    for (const auto& widgets : m_fields)
        if (widgets.fieldId == "roi-brush-radius" && widgets.text)
            ToNumber(widgets.text->text(), radius);
    if (!(radius > 0.0)) radius = 1.0;
    bool erase = false;
    for (const auto& widgets : m_fields)
        if (widgets.fieldId == "roi-brush-erase" && widgets.check)
            erase = widgets.check->isChecked();
    QJsonObject options{{"brushRadius",radius},{"eraseBrush",erase},
        {"selectionMode",m_values.value("roi-selection-mode").toString("Replace")}};
    const auto depth=params.value("depthMM").toArray();
    if(m_roiTool=="DrawBrush2D" && depth.size()==2)options["sliceDepth"]=depth;
    QPointer<PrototypePage> self(this);
    try {
        const auto tool = m_roiTool;
        m_panel->SendAction(tool, options, [self, tool, serial=m_roiFormSerial](const QString& status, const QJsonObject& result) {
            if (!self || self->m_roiTool != tool || !self->IsRoiDraftIntentCurrent(serial)) return;
            self->m_roiToolPending = false;
            if (status == "PreviewReady" || status == "Succeeded" || status == "SucceededWithDisplayFailure") {
                self->m_roiToolDraft = true;
                self->SetStatus(QStringLiteral("左键绘制笔刷，Shift+左键临时擦除，Shift+滚轮调节半径。"));
            } else {
                self->SetStatus(result.value("message").toString(QStringLiteral("无法启用笔刷。")), true);
                self->m_roiTool.clear();
                self->SyncRoiToolField();
            }
            self->UpdateFooterState();
        });
    } catch (const std::exception& error) {
        m_roiToolPending = false;
        m_roiTool.clear();
        SyncRoiToolField();
        SetStatus(QString::fromUtf8(error.what()), true);
        UpdateFooterState();
    }
}
void PrototypePage::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (m_spec.id != "roi") return;
    // 宽度变化后布局尚未完成，延后一拍再按最终宽度重排流式按钮行。
    QTimer::singleShot(0, this, [this] { ApplyRoiTier(); });
}
void PrototypePage::keyPressEvent(QKeyEvent* event)
{
    if (event && event->key() == Qt::Key_Escape && m_spec.id == "roi" && !m_roiTool.isEmpty()) {
        EndRoiTool();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}
void PrototypePage::QueueRoiSync()
{
    if (m_spec.id != "roi" || m_roiSyncQueued) return;
    m_roiSyncQueued = true;
    QTimer::singleShot(0, this, [this] { m_roiSyncQueued = false; SyncRoiEditTarget(); });
}
void PrototypePage::OpenRoiTargetForEdit(QString ref)
{
    if (!m_panel || ref.isEmpty()) { SetStatus("先在场景树选择要编辑的 ROI。", true); return; }
    if (m_roiEditActive && m_roiEditTarget == ref) return;
    BeginRoiDraftIntent();
    m_roiEditPanelSeen.clear();
    m_roiEditTarget.clear();
    try {
        m_panel->SetParameterPatch("Edit", QJsonObject{{"roi", ref}});
        ClearRoiOperationSelection();
        SyncRoiEditTarget();
    } catch (const std::exception& error) {
        SetStatus(QString::fromUtf8(error.what()), true);
    }
}
void PrototypePage::SyncRoiEditTarget()
{
    if (!m_panel || m_spec.id != "roi" || m_roiSessionDeparted || m_roiEditCommitSerial==m_roiFormSerial) return;
    // 场景树的“编辑”动作只写面板参数；发现新目标后切到编辑页签并把目标带回字段。
    const auto panelRef = m_panel->GetActionParameters("Edit").value("roi").toString().trimmed();
    if (!panelRef.isEmpty() && panelRef != m_roiEditPanelSeen && panelRef != m_roiEditTarget) {
        m_roiEditPanelSeen = panelRef;
        for (auto& widgets : m_fields) {
            if (widgets.fieldId != "roi-edit-target" || !widgets.text) continue;
            const QSignalBlocker blocker(widgets.text);
            widgets.text->setProperty("refId", panelRef);
            widgets.text->setText(ReferenceDisplayName(widgets.fieldId, panelRef));
            m_values.insert(widgets.fieldId, panelRef);
            break;
        }
        m_values.insert("roi-task", QStringLiteral("edit"));
        SyncRoiModeFieldButton("roi-task", QStringLiteral("edit"));
        m_roiEditSettled = false;
        m_roiEditFailed = false;
    }
    if (m_values.value("roi-task").toString() != "edit") return;
    const auto ref = RoiFieldRef("roi-edit-target");
    if (ref.isEmpty()) {
        m_roiEditTarget.clear();
        m_roiEditActive = false;
        m_roiEditRequested = false;
        m_roiEditSettled = false;
        m_roiEditFailed = false;
        UpdateFooterState();
        return;
    }
    if (ref != m_roiEditTarget) {
        if (!m_roiEditTarget.isEmpty() && !SameRoiEntity(ref,m_roiEditTarget)) BeginRoiDraftIntent();
        m_roiEditTarget = ref;
        m_roiEditActive = false;
        m_roiEditRequested = false;
        m_roiEditSettled = false;
        m_roiEditFailed = false;
        // 切换编辑目标后形状回到该 ROI 的已保存值，不保留空选中态。
        m_roiModeCleared.remove("roi-shape");
    }
    if (m_roiEditActive || m_roiEditRequested || m_roiEditSettled || m_roiEditFailed) return;
    if (m_roiOperationPending) CancelRoiDraftForModeSwitch();
    ClearRoiOperationSelection();
    m_roiEditRequested = true;
    UpdateConditions();
    std::cout << "ROI_EDIT_SELECT ref=" << ref.toStdString() << '\n';
    UpdateFooterState();
    if (m_panel->GetObservedState().value("hasDraft").toBool()) {
        try { m_panel->SendAction("Cancel", QJsonObject{}); } catch (const std::exception&) {}
    }
    m_roiDraftOpen=false;
    m_roiToolDraft=false;
    m_roiDraftGeometry={};
    SendRoiEdit(ref);
}
void PrototypePage::SendRoiEdit(const QString& ref)
{
    if (!m_panel) return;
    try {
        // 面板的 Edit 参数也指向当前目标；ReloadFromPanel 不会把目标字段清空。
        try { m_panel->SetParameterPatch("Edit", QJsonObject{{"roi", ref}}); } catch (const std::exception&) {}
        m_roiEditPanelSeen = ref;
        m_panel->SendAction("Edit", QJsonObject{{"roi", ref}}, [this, ref, serial=m_roiFormSerial](const QString& status, const QJsonObject& result) {
            if(!IsRoiDraftIntentCurrent(serial) || ref!=m_roiEditTarget)return;
            m_roiEditRequested = false;
            if (status == "Succeeded" || status == "SucceededWithDisplayFailure") {
                m_roiEditActive = true;
                m_roiEditFailed = false;
                m_roiDraftOpen = true;
                m_roiDraftGeometry={};
                m_roiRejectedFields.clear();
                m_dirtyFields.clear();
                ReloadFromPanel();
                m_roiInheritedEditName = RoiDraftNameText();
                m_userEdited.remove(QStringLiteral("roi-name"));
                m_roiTool.clear();
                m_roiObservedBrushRadius.reset();
                SyncRoiToolField();
                if (m_panel->getRoiDraftGeometry) {
                    const auto geometry = m_panel->getRoiDraftGeometry().value("geometry").toObject();
                    const auto shape = geometry.value("shape").toString();
                    const auto tier = geometry.value("isSliceEllipse").toBool() ? QStringLiteral("basic")
                        : shape == "Contour" ? QStringLiteral("intermediate")
                        : shape == "ProjectedContour" ? QStringLiteral("expert") : QString();
                    if (!tier.isEmpty()) {
                        m_values.insert("roi-tier", tier);
                        SyncRoiModeFieldButton("roi-tier", tier);
                    }
                    ApplyRoiDraftGeometry(geometry);
                }
                RefreshRoiModeGrid();
                const auto shape = m_roiDraftGeometry.value("shape").toString();
                if (!shape.isEmpty() && shape != "MaskReference") {
                    try { m_panel->SendAction("EditControlPoint", QJsonObject{}); } catch (const std::exception&) {}
                }
                // 离页取消清掉了旧 suspension 的 restore 标记；新编辑草稿必须显式恢复可见/输入。
                if (m_panel->setRoiPageActive) m_panel->setRoiPageActive(true);
                std::cout << "ROI_EDIT_OPEN ref=" << ref.toStdString() << " status=" << status.toStdString()
                          << " shape=" << shape.toStdString() << '\n';
            } else {
                m_roiEditActive = false;
                m_roiEditFailed = true;
                const auto message = result.value("message").toString();
                SetStatus(message.isEmpty() ? RoiErrorText(result.value("error").toInt()) : message, true);
                std::cout << "ROI_EDIT_OPEN_FAILED ref=" << ref.toStdString() << " status=" << status.toStdString()
                          << " error=" << result.value("error").toInt() << '\n';
            }
            UpdateFooterState();
        });
    } catch (const std::exception& error) {
        m_roiEditRequested = false;
        m_roiEditActive = false;
        m_roiEditFailed = true;
        SetStatus(QString::fromUtf8(error.what()), true);
        UpdateFooterState();
    }
}
void PrototypePage::SaveRoiEdit()
{
    if (!m_panel || m_roiEditCommitSerial==m_roiFormSerial) return;
    const auto selected=RoiFieldRef("roi-edit-target");
    if (selected.isEmpty() || selected!=m_roiEditTarget) {
        SetStatus(QStringLiteral("请确认显示的 ROI 与当前编辑目标一致。"), true);
        return;
    }
    if (!m_roiEditActive) {
        SetStatus(m_roiEditRequested ? QStringLiteral("正在打开所选 ROI 的编辑会话，请稍候。")
            : QStringLiteral("所选 ROI 的编辑会话不可用，请重新选择。"), true);
        return;
    }
    const auto commitDraft = [this] {
        // 工具草稿只提交草稿本身，不再按表单重建图元（表单的数组长度可能与当前形状不匹配）。
        const auto serial=BeginRoiDraftIntent();
        const auto target=m_roiEditTarget;
        m_roiEditCommitSerial=serial;
        UpdateFooterState();
        m_panel->SendAction("Commit", QJsonObject{{"__draftOnly", true}}, [this,serial,target](const QString& commitStatus, const QJsonObject& commitResult) {
            if(m_roiEditCommitSerial==serial)m_roiEditCommitSerial.reset();
            if(!IsRoiDraftIntentCurrent(serial))return;
            if(!m_roiEditTarget.isEmpty() && !SameRoiEntity(target,m_roiEditTarget))return;
            if (commitStatus != "Succeeded" && commitStatus != "SucceededWithDisplayFailure") {
                const auto message = commitResult.value("message").toString();
                SetStatus(message.isEmpty() ? RoiErrorText(commitResult.value("error").toInt()) : message, true);
                std::cout << "ROI_EDIT_COMMIT_FAILED status=" << commitStatus.toStdString()
                          << " error=" << commitResult.value("error").toInt() << '\n';
                UpdateFooterState();
                return;
            }
            const auto roi = commitResult.value("roi").toString();
            if (roi.isEmpty() || !SameRoiEntity(target,roi)) return;
            std::cout << "ROI_EDIT_COMMIT roi=" << roi.toStdString() << '\n';
            ClearRoiPageDraftState();
            if (!roi.isEmpty()) {
                m_roiEditTarget = roi;
                m_roiEditPanelSeen = roi;
                try { m_panel->SetParameterPatch("Edit", QJsonObject{{"roi", roi}}); } catch (const std::exception&) {}
                for (auto& widgets : m_fields) {
                    if (widgets.fieldId != "roi-edit-target" || !widgets.text) continue;
                    const QSignalBlocker blocker(widgets.text);
                    widgets.text->setProperty("refId", roi);
                    widgets.text->setText(ReferenceDisplayName(widgets.fieldId, roi));
                    m_values.insert(widgets.fieldId, roi);
                    break;
                }
            }
            m_roiEditSettled = true;
            Refresh();
            UpdateFooterState();
        });
    };
    if(!FlushRoiDraftFields())return;
    try { commitDraft(); }
    catch (const std::exception& error) {
        m_roiEditCommitSerial.reset();
        SetStatus(QString::fromUtf8(error.what()), true);
    }
}
void PrototypePage::SetRoiSelection(const QString& name, const QString& ref, int count)
{
    m_selectedRoiName = name;
    m_selectedRoiRef = ref;
    m_selectedRoiCount = count;
    if (m_selectionSummary) {
        if (count <= 0) m_selectionSummary->setText(QStringLiteral("当前选中：—"));
        else if (count == 1 && !name.isEmpty())
            m_selectionSummary->setText(QStringLiteral("当前选中：%1").arg(name));
        else m_selectionSummary->setText(QStringLiteral("当前选中：%1 项").arg(count));
    }
    if (m_roiTargetEditField) {
        const QSignalBlocker blocker(m_roiTargetEditField);
        const bool single = count == 1 && !ref.isEmpty();
        m_roiTargetEditField->setProperty("refId", single ? ref : QString());
        m_roiTargetEditField->setText(single ? name : QString());
    }
    SyncRoiTargetRow();
}
void PrototypePage::SetCropSelection(const QString& name, const QString& ref, int count)
{
    m_selectedCropName = name;
    m_selectedCropRef = ref;
    m_selectedCropCount = count;
    m_cropSelectionFromContext = true;
    // 顶部 summary 已移除；状态先保存，不因控件不存在而 early-return。
    if (m_selectionSummary) {
        if (count <= 0) m_selectionSummary->setText(QStringLiteral("当前选中：—"));
        else if (count == 1 && !name.isEmpty())
            m_selectionSummary->setText(QStringLiteral("当前选中：%1").arg(name));
        else m_selectionSummary->setText(QStringLiteral("当前选中：%1 项").arg(count));
    }
}
void PrototypePage::SyncRoiTargetRow()
{
    const bool single = m_selectedRoiCount == 1 && !m_selectedRoiRef.isEmpty();
    // 编辑目标行不再显示“当前选中/未选择”灰字；独立 badge 保持隐藏。
    if (m_roiTargetBadge) m_roiTargetBadge->setVisible(false);
    const auto setButton = [](QPushButton* button, bool visible) {
        if (!button) return;
        button->setVisible(visible);
        // BuildField 的 row → 单元格 → prototypeFieldRow；同步隐藏单元格，避免留下空槽。
        auto* fieldRow = button->parentWidget();
        auto* cell = fieldRow ? fieldRow->parentWidget() : nullptr;
        auto* holder = cell ? cell->parentWidget() : nullptr;
        if (holder && holder->objectName() == QLatin1String("prototypeFieldRow"))
            cell->setVisible(visible);
    };
    setButton(m_roiTargetEdit, single);
    setButton(m_roiTargetDerive, single);
    if (!single && m_roiEditCommitSerial!=m_roiFormSerial) {
        // 多选/空选不得保留上一轮的单目标编辑会话，避免误更新 primary。
        m_roiEditTarget.clear();
        m_roiEditActive = false;
        m_roiEditRequested = false;
        m_roiEditSettled = false;
        m_roiEditFailed = false;
    }
    // 多选时“更新目标”不成立：保留入口但显式禁用并给原因，强制新建区域；
    // 不新增多选控件，集合运算仍走 SetRoiInputs 的真实 operand 列表。
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != "roi-output-mode" || !widgets.modes) continue;
        for (auto* button : widgets.modes->buttons()) {
            if (button->property("fieldValue").toString() != "UpdateTarget") continue;
            button->setEnabled(single);
            button->setToolTip(single ? QString()
                : QStringLiteral("多选时不能更新单一目标，只能新建区域。"));
            if (!single && button->isChecked()) {
                for (auto* other : widgets.modes->buttons()) {
                    if (other->property("fieldValue").toString() != "CreateNew") continue;
                    const QSignalBlocker blocker(widgets.modes);
                    other->setChecked(true);
                    m_values.insert("roi-output-mode", QStringLiteral("CreateNew"));
                    m_roiOutputExplicit = false;
                    break;
                }
            }
        }
        break;
    }
}
void PrototypePage::RefreshRoiOpInputSummary()
{
    if (!m_roiOpInputSummary) return;
    QString text;
    if (!m_roiInputRefs.isEmpty()) {
        QStringList parts;
        for (int index = 0; index < m_roiInputRefs.size(); ++index) {
            const auto name = m_roiInputNames.value(index, m_roiInputRefs.at(index));
            const bool isPrimary = !m_roiInputPrimaryRef.isEmpty()
                && m_roiInputRefs.at(index) == m_roiInputPrimaryRef;
            parts << (isPrimary ? name + QStringLiteral("（主）") : name);
        }
        text = QStringLiteral("输入：") + parts.join(QStringLiteral("、"));
        if (m_roiInputPrimaryRef.isEmpty() && m_roiInputRefs.size() == 1)
            text += QStringLiteral("（未指定主 ROI）");
    }
    m_roiOpInputSummary->setText(text);
    m_roiOpInputSummary->setToolTip(text);
    m_roiOpInputSummary->setVisible(!text.isEmpty());
}
void PrototypePage::RefreshRoiChips()
{
    RefreshRoiOpInputSummary();
    // 可见“输入 ROI”块已移除时 chips 容器为空；refs 仍保存在 m_roiInputRefs，
    // 这里直接返回，不构造空容器/不占高度，也不清除已选输入。
    if (!m_roiChipsLayout) return;
    while (auto* item = m_roiChipsLayout->takeAt(0)) {
        if (auto* widget = item->widget()) widget->deleteLater();
        delete item;
    }
    for (int index = 0; index < m_roiInputRefs.size(); ++index) {
        auto* chip = new QLabel(m_roiInputNames.value(index, m_roiInputRefs.at(index)), m_roiChipsHost);
        chip->setObjectName(QStringLiteral("roiInputChip%1").arg(index + 1));
        chip->setProperty("roiChip", true);
        chip->setTextInteractionFlags(Qt::TextSelectableByMouse);
        m_roiChipsLayout->addWidget(chip);
    }
    if (m_roiInputRefs.isEmpty()) {
        auto* empty = new QLabel(QStringLiteral("—"), m_roiChipsHost);
        empty->setObjectName("roiInputEmpty");
        empty->setProperty("mutedText", true);
        m_roiChipsLayout->addWidget(empty);
    }
    m_roiChipsLayout->addStretch(1);
    if (m_roiInputBadge)
        m_roiInputBadge->setText(QStringLiteral("已选 %1").arg(m_roiInputRefs.size()));
}
bool PrototypePage::SetRoiSurfaceMesh(const QString& meshRef)
{
    if (m_spec.id != "roi" || meshRef.isEmpty()) return false;
    for (auto& group : m_spec.groups) {
        for (auto& field : group.fields) {
            if (field.id != "roi-surface-mesh") continue;
            for (auto& widgets : m_fields) {
                if (widgets.fieldId != field.id) continue;
                SetFieldValue(field, widgets, meshRef);
                m_values.insert(field.id, meshRef);
                UpdateConditions();
                UpdateFooterState();
                return true;
            }
        }
    }
    return false;
}
bool PrototypePage::SetRoiSurfaceEntry(const QString& family)
{
    if (m_spec.id != "roi" || family.isEmpty()) return false;
    const auto setMode = [&](const QString& id, const QString& value) {
        for (auto& group : m_spec.groups)
            for (auto& field : group.fields) {
                if (field.id != id) continue;
                for (auto& widgets : m_fields) {
                    if (widgets.fieldId != id) continue;
                    SetFieldValue(field, widgets, QJsonValue(value));
                    m_values.insert(id, value);
                    return true;
                }
            }
        return false;
    };
    // 树端入口只写内部 family=surface，不切高级档、不暴露页面模式按钮。
    // 清掉旧的“ROI 运算”页签值，否则 OperationFamily 会优先返回上一次运算族而非 surface。
    (void)setMode("roi-op-family", QString());
    if (!setMode("roi-family", family)) return false;
    RefreshRoiModeGrid();
    ApplyRoiTier();
    RefreshRoiModeGrid();
    UpdateConditions();
    UpdateFooterState();
    return true;
}
bool PrototypePage::StartSurfaceRoiLayer(const QString& meshRef, QString* error)
{
    const auto fail=[error](const QString& text){ if(error)*error=text; return false; };
    if(m_spec.id!="roi") return fail(QStringLiteral("不是 ROI 页。"));
    if(!m_panel) return fail(QStringLiteral("ROI 面板不可用。"));
    if(meshRef.isEmpty()) return fail(QStringLiteral("表面引用为空。"));
    if(!SetRoiSurfaceMesh(meshRef)) return fail(QStringLiteral("表面引用不可用。"));
    if(!SetRoiSurfaceEntry(QStringLiteral("surface"))) return fail(QStringLiteral("surface 入口不可用。"));
    // 测试专用入口固定 Layer；不改页面档位/不暴露模式按钮。
    m_values.insert(QStringLiteral("roi-surface-mode"),QStringLiteral("Layer"));
    UpdateConditions();
    if(!RunRoiOperation()) return fail(QStringLiteral("ROI 运算启动失败。"));
    if(error)error->clear();
    return true;
}
void PrototypePage::ClearRoiSurfaceEntry()
{
    if (m_spec.id != "roi") return;
    if (m_values.value("roi-family").toString() != "surface") return;
    // 只退入口状态；保留已填 mesh/厚度/hint，用户切回后可重试或再次从树端进入。
    m_values.insert("roi-family", QString());
}
bool PrototypePage::CanSetRoiSurfaceEntry(QString* reason) const
{
    const auto reject=[reason](const QString& text) {
        if(reason)*reason=text;
        return false;
    };
    if(!m_panel) return reject(QStringLiteral("ROI 页不可用。"));
    if(m_roiOperationPending) return reject(QStringLiteral("当前 ROI 运算未完成，请先保存或取消后再生成。"));
    if(m_roiEditActive) return reject(QStringLiteral("当前 ROI 编辑未完成，请先保存或取消后再生成。"));
    if(m_roiToolDraft) return reject(QStringLiteral("当前 ROI 尚未完成，请先保存或取消后再生成。"));
    const auto state=m_panel->GetObservedState();
    if(state.value("isComputing").toBool() || state.value("isSaving").toBool())
        return reject(QStringLiteral("ROI 正在计算或保存，请稍后再生成。"));
    if(HasRoiDraft())
        return reject(QStringLiteral("当前 ROI 尚未完成，请先保存或取消后再生成。"));
    if(reason)reason->clear();
    return true;
}
void PrototypePage::SetRoiInputs(const QStringList& names, const QStringList& refs,
    const QString& primaryRef)
{
    // 原子保存唯一场景树右键绑定的完整 refs 与显式 primary；旧两参调用 primary 为空。
    // 不因 chips/summary 容器未构造而 early-return，集合运算继续可用。
    m_roiInputNames = names;
    m_roiInputRefs = refs;
    m_roiInputPrimaryRef = primaryRef;
    // 输入列表是共用运算输入：同步到所有运算族的只读输入字段显示名。
    for (const auto& id : {"roi-operand-a", "roi-operand-b", "roi-morph-input",
             "roi-component-input", "roi-invert-input",
             "roi-transform-input", "roi-adaptive-input"}) {
        for (auto& widgets : m_fields) {
            if (widgets.fieldId != id || !widgets.text) continue;
            const QSignalBlocker blocker(widgets.text);
            const int index = widgets.fieldId == "roi-operand-b" ? 1 : 0;
            const bool present = index < refs.size();
            widgets.text->setProperty("refId", present ? refs.at(index) : QString());
            widgets.text->setText(present ? names.value(index, refs.at(index)) : QString());
            break;
        }
    }
    RefreshRoiChips();
    RefreshSetOperationAvailability();
    if (m_spec.id == "roi") {
        // 树端“设置为 ROI 输入”改变了实际输入对象形状：立即刷新模式/条件可见性与
        // 页脚按钮状态，不能等到下一次字段编辑或树刷新。
        UpdateConditions();
        UpdateFooterState();
    }
}
bool PrototypePage::RoiInputPrimaryValid(QString* reason) const
{
    const auto setReason = [reason](const QString& text) {
        if (reason) *reason = text;
    };
    if (m_roiInputPrimaryRef.isEmpty()) {
        setReason(QStringLiteral("差集需要明确主 ROI（base）；请通过场景树右键设置 ROI 输入并指定主 ROI。"));
        return false;
    }
    if (!m_roiInputRefs.contains(m_roiInputPrimaryRef)) {
        setReason(QStringLiteral("主 ROI 不在当前 ROI 输入集合中。"));
        return false;
    }
    // 同源校验由 72/适配层/Host Combine 兜底；前端只校验 primary 在真实成员集合内。
    if (reason) reason->clear();
    return true;
}
void PrototypePage::RefreshSetOperationAvailability()
{
    QString reason;
    const bool valid = RoiInputPrimaryValid(&reason);
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != "roi-set-operation" || !widgets.modes) continue;
        QAbstractButton* difference = nullptr;
        QAbstractButton* unionButton = nullptr;
        for (auto* button : widgets.modes->buttons()) {
            const auto value = button->property("fieldValue").toString();
            if (value == QLatin1String("difference")) difference = button;
            if (value == QLatin1String("union")) unionButton = button;
        }
        if (difference) {
            difference->setEnabled(valid);
            difference->setToolTip(valid ? QString() : reason);
        }
        if (!valid && difference && difference->isChecked() && unionButton) {
            // 无 primary 时差集不可选；已选中则退回并集，避免保留一个不可执行的选择。
            const QSignalBlocker blocker(widgets.modes);
            unionButton->setChecked(true);
            m_values.insert("roi-set-operation", QStringLiteral("union"));
        }
        break;
    }
}
bool PrototypePage::RoiGridOptionVisible(const QString& encoded, int rank) const
{
    const auto parts = encoded.split(':');
    if (parts.size() != 2) return false;
    int required = -1;
    if (parts[0] == "shape") required = RoiTierRequirement("roi-shape", parts[1]);
    else if (parts[0] == "tool") required = RoiTierRequirement("roi-tool", parts[1]);
    else if (parts[0] == "grow") required = RoiTierRequirement("roi-grow-mode", parts[1]);
    else if (parts[0] == "family")
        required = parts[1] == "threshold" ? 0 : (parts[1] == "adaptive" || parts[1] == "crack" ? 2 : -1);
    return required >= 0 && required == rank;
}
bool PrototypePage::RoiGridOptionActive(const QString& encoded) const
{
    if (!m_values.value("roi-op-family").toString().isEmpty()) return false;
    const auto parts = encoded.split(':');
    if (parts.size() != 2) return false;
    const auto kind = parts[0];
    const auto value = parts[1];
    if (m_roiEditActive && m_roiTool.isEmpty() && m_roiDraftGeometry.value("isSliceEllipse").toBool()) {
        const auto sliceTool = m_roiDraftGeometry.value("circleRadius").toDouble() > 0.0
            ? QStringLiteral("DrawCircle2D") : QStringLiteral("DrawEllipse2D");
        return kind == "tool" && value == sliceTool;
    }
    if (m_roiEditActive && m_roiTool.isEmpty()) {
        const auto shape = m_roiDraftGeometry.value("shape").toString();
        if (shape == "Contour" || shape == "ProjectedContour")
            return kind == "tool" && value == (shape == "Contour" ? "DrawContour2D" : "DrawContour3D");
    }
    const auto family = m_values.value("roi-family").toString();
    const auto tool = m_values.value("roi-tool").toString();
    if (kind == "grow")
        return family == "grow" && m_values.value("roi-grow-mode").toString() == value;
    if (family == "grow") return false;
    if (kind == "family") return family == value;
    if (!family.isEmpty()) return false;
    if (kind == "tool")
        return tool == value && tool != "None";
    if (kind == "shape")
        return (tool.isEmpty() || tool == "None") && m_values.value("roi-shape").toString() == value;
    return false;
}
void PrototypePage::RefreshRoiModeGrid()
{
    auto* field = FindFieldWidgets("roi-mode-grid");
    auto* group = field ? field->modes : nullptr;
    // 同步状态时允许空选，用户点击时仍由互斥按钮组保证单选。
    const bool exclusive = group && group->exclusive();
    if (exclusive) group->setExclusive(false);
    for (auto it = m_roiModeButtons.begin(); it != m_roiModeButtons.end(); ++it) {
        auto* button = it.value();
        if (!button) continue;
        const bool active = RoiGridOptionActive(it.key());
        const auto plain = button->property("plainLabel").toString();
        const auto display = button->property("displayLabel").toString();
        const auto shown = display.isEmpty() ? plain : display;
        const QSignalBlocker blocker(button);
        button->setChecked(active);
        button->setText(shown);
        button->setToolTip(plain);
    }
    if (exclusive) group->setExclusive(true);
}
void PrototypePage::RelayoutRoiModeGrid()
{
    if (!m_roiModeGrid) return;
    // 隐藏项若留在网格里会占位，档位切换后形成空洞；统一移除后按可见项顺序重排。
    while (QLayoutItem* item = m_roiModeGrid->takeAt(0)) delete item;
    const int columns = std::max(1, m_roiModeGridColumns);
    int position = 0;
    int row = 0;
    for (const auto& encoded : m_roiModeOrder) {
        auto* button = m_roiModeButtons.value(encoded);
        if (!button || !button->property("tierVisible").toBool()) continue;
        int span = button->property("gridSpan").toInt();
        if (span <= 0) span = 2;
        if (position + span > columns) { ++row; position = 0; }
        m_roiModeGrid->addWidget(button, row, position, 1, span);
        position += span;
        if (position >= columns) { position = 0; ++row; }
    }
    m_roiModeGrid->invalidate();
}
void PrototypePage::SyncRoiModeFieldButton(const QString& fieldId, const QString& value)
{
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != fieldId || !widgets.modes) continue;
        const QSignalBlocker blocker(widgets.modes);
        const bool clearExclusive = value.isEmpty() && widgets.modes->exclusive();
        if (clearExclusive) widgets.modes->setExclusive(false);
        for (auto* button : widgets.modes->buttons())
            button->setChecked(!value.isEmpty()
                && button->property("fieldValue").toString() == value);
        if (clearExclusive) widgets.modes->setExclusive(true);
        break;
    }
}
void PrototypePage::SelectRoiModeGrid(const QString& encoded)
{
    const auto parts = encoded.split(':');
    if (parts.size() != 2) return;
    const auto kind = parts[0];
    const auto value = parts[1];
    if (!m_roiGridTierSyncing) {
        const auto& tiers = RoiTiers();
        const int rank = tiers.indexOf(m_values.value("roi-tier").toString());
        if (!RoiGridOptionVisible(encoded, rank)) {
            int matchingRank = 0;
            while (matchingRank < tiers.size() && !RoiGridOptionVisible(encoded, matchingRank))
                ++matchingRank;
            if (matchingRank == tiers.size()) return;
            const auto& tier = tiers.at(matchingRank);
            m_values.insert("roi-tier", tier);
            SyncRoiModeFieldButton("roi-tier", tier);
            RoiTierSettings().setValue("roi/tier", tier);
        }
    }
    const bool sameMode=RoiGridOptionActive(encoded);
    const bool operating = !OperationFamily().isEmpty();
    const bool keepsDraft = kind == "tool" && !operating && m_roiDraftOpen;
    const bool creation = !m_roiModeAutoSelecting
        && (kind == "shape" || kind == "grow" || kind == "family"
            || (kind == "tool" && value != "EditControlPoint"));
    const bool leftEdit = creation && !keepsDraft && LeaveRoiEditForModeSwitch();
    if (creation) {
        // 只有用户选择的创建项接管运算，档位归一化不改变当前意图。
        ClearRoiOperationSelection();
        if (!keepsDraft) {
            m_values.insert("roi-task", QStringLiteral("create"));
            SyncRoiModeFieldButton("roi-task", QStringLiteral("create"));
        }
    }
    // 模式表是唯一创建模式入口；内部四字段只承接值，不参与归一化勾选。
    m_roiModeCleared.clear();
    if (kind == "shape") {
        m_values.insert("roi-shape", value);
        m_values.insert("roi-tool", QStringLiteral("None"));
        m_values.insert("roi-family", QString());
        m_values.insert("roi-grow-mode", QString());
    } else if (kind == "tool") {
        m_values.insert("roi-tool", value);
        m_values.insert("roi-family", QString());
        m_values.insert("roi-grow-mode", QString());
    } else if (kind == "grow") {
        m_values.insert("roi-grow-mode", value);
        m_values.insert("roi-family", QStringLiteral("grow"));
        // Adaptive 依赖参考灰度生长；选它时同步勾选，避免静默按闭区间灰度退化。
        if (value == QLatin1String("Adaptive"))
            for (auto& widgets : m_fields) {
                if (widgets.fieldId != "roi-grow-use-vg" || !widgets.check) continue;
                if (!widgets.check->isChecked()) {
                    const QSignalBlocker blocker(widgets.check);
                    widgets.check->setChecked(true);
                }
                m_values.insert("roi-grow-use-vg", true);
                break;
            }
    } else if (kind == "family") {
        m_values.insert("roi-family", value);
        m_values.insert("roi-grow-mode", QString());
        m_values.insert("roi-tool", QStringLiteral("None"));
    } else {
        return;
    }
    SyncRoiModeFieldButton("roi-shape", m_values.value("roi-shape").toString());
    SyncRoiModeFieldButton("roi-tool", m_values.value("roi-tool").toString());
    SyncRoiModeFieldButton("roi-family", m_values.value("roi-family").toString());
    SyncRoiModeFieldButton("roi-grow-mode", m_values.value("roi-grow-mode").toString());
    // 取消旧草稿与档位按钮同步解耦：自动归一化也允许安全取消，避免残留旧模式草稿。
    if (!leftEdit && !keepsDraft && (!sameMode || (creation && operating)))
        CancelRoiDraftForModeSwitch();
    // 只有明确选择模式才打开交互草稿。档位自动归一化只更新按钮。
    if (!m_roiModeAutoSelecting && kind == "tool") SetRoiTool(value);
    RefreshRoiModeGrid();
    UpdateConditions();
    if (!m_roiModeAutoSelecting && kind == "shape") StartRoiShapeDraft();
    UpdateFooterState();
}
void PrototypePage::ClearRoiOperationSelection()
{
    for (const auto* field : {"roi-op-family", "roi-family", "roi-grow-mode"}) {
        m_values.insert(field, QString());
        SyncRoiModeFieldButton(field, QString());
    }
}
void PrototypePage::ResetImplicitRoiOutputMode()
{
    if (m_roiOutputExplicit) return;
    const auto mode = QStringLiteral("CreateNew");
    m_values.insert("roi-output-mode", mode);
    SyncRoiModeFieldButton("roi-output-mode", mode);
}
QString PrototypePage::OperationFamily() const
{
    auto family = m_values.value("roi-op-family").toString();
    if (!family.isEmpty()) return family;
    // roi-family 同时承载“生成方式”（灰度选区/连通生长/自适应/裂纹）与旧测试的运算值。
    // surface 仅作为树端“生成 ROI…”的内部入口值，不出现在页面模式表；两者都走 RunRoiOperation，
    // 只有形状/绘制工具才走 SetDraft。
    family = m_values.value("roi-family").toString();
    if (family == "set" || family == "morphology" || family == "components"
        || family == "invert" || family == "transform" || family == "threshold"
        || family == "grow" || family == "adaptive" || family == "crack"
        || family == "surface")
        return family;
    return {};
}
namespace {
// 进程内按 source+创建模式单调递增；重启重置、跨数据集保留（同 I-04/L3-9 边界）。
QHash<QString,int>& RoiAutoNameCounters()
{
    static QHash<QString,int> counters;
    return counters;
}
}
QString PrototypePage::CurrentRoiCreationModeLabel() const
{
    // 用模式表按钮的实际文案（plainLabel），不硬编码模式显示名。
    for (const auto& encoded : m_roiModeOrder) {
        auto* button = m_roiModeButtons.value(encoded);
        if (!button || !button->isChecked()) continue;
        const auto label = button->property("plainLabel").toString();
        if (!label.isEmpty()) return label;
    }
    return {};
}
QString PrototypePage::RoiCreationModeLabel(const QString& encoded) const
{
    auto* button = m_roiModeButtons.value(encoded);
    return button ? button->property("plainLabel").toString() : QString();
}
QString PrototypePage::RoiSourceDatasetId() const
{
    if (!m_panel || !m_panel->GetSession()) return {};
    const auto input = m_panel->GetSession()->GetImageDescriptor();
    if (!input) return {};
    const auto datasetId = QString::fromStdString(input->metadata.identity.datasetId);
    return datasetId.isEmpty() ? GetRefText(input->dataRevision) : datasetId;
}
QString PrototypePage::RoiAutoNameSourceKey() const
{
    return RoiSourceDatasetId();
}
QString PrototypePage::RoiSourceKeyForRevision(const DataRevisionRef& revision, bool* resolvedDatasetId) const
{
    if (resolvedDatasetId) *resolvedDatasetId = false;
    const auto revisionText = GetRefText(revision);
    if (revisionText.isEmpty()) return {};
    if (m_panel && m_panel->GetSession()) {
        try {
            const auto image = m_panel->GetSession()->GetImageDescriptor(revision);
            if (image) {
                const auto datasetId = QString::fromStdString(image->metadata.identity.datasetId);
                if (!datasetId.isEmpty()) {
                    if (resolvedDatasetId) *resolvedDatasetId = true;
                    return datasetId;
                }
            }
        } catch (const std::exception&) {
        }
    }
    return revisionText;
}
QString PrototypePage::PeekRoiCreationName(const QString& sourceKey, const QString& modeLabel, int& ordinal) const
{
    ordinal = 0;
    if (modeLabel.isEmpty()) return {};
    const auto key = QString(sourceKey) + QChar(ushort(0x1F)) + modeLabel;
    int maximum = RoiAutoNameCounters().value(key);
    // 产品终态先于页面 queued completion：已成功对象可能尚未入账，按同一源键的现有名称
    // 补齐最大序号，避免同一源+模式连续创建拿到重复号；跨源同名不计入。
    if (m_panel) {
        if (const auto session = m_panel->GetSession()) {
            const QRegularExpression pattern(
                QStringLiteral("^%1模式ROI ([0-9]+)$").arg(QRegularExpression::escape(modeLabel)));
            for (const auto& roi : session->GetRoiDescriptors(true)) {
                const auto match = pattern.match(QString::fromStdString(roi.metadata.name));
                if (!match.hasMatch()) continue;
                // 只计同一源键的 ROI；GetImageDescriptor 解析 datasetId，缺失时回退修订文本。
                if (RoiSourceKeyForRevision(roi.definition.source) != sourceKey) continue;
                maximum = std::max(maximum, match.captured(1).toInt());
            }
        }
    }
    ordinal = maximum + 1;
    return QStringLiteral("%1模式ROI %2").arg(modeLabel).arg(ordinal);
}
void PrototypePage::CommitRoiCreationName(const QString& sourceKey, const QString& modeLabel, int ordinal)
{
    if (modeLabel.isEmpty() || ordinal <= 0) return;
    const auto key = QString(sourceKey) + QChar(ushort(0x1F)) + modeLabel;
    auto& counters = RoiAutoNameCounters();
    counters[key] = std::max(counters.value(key), ordinal);
}
QString PrototypePage::RoiDraftNameText() const
{
    for (const auto& widgets : m_fields)
        if (widgets.fieldId == QStringLiteral("roi-name") && widgets.text)
            return widgets.text->text().trimmed();
    return {};
}
void PrototypePage::SetRoiDraftNameText(const QString& name)
{
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != QStringLiteral("roi-name")) continue;
        if (widgets.text) {
            const QSignalBlocker blocker(widgets.text);
            widgets.text->setText(name);
        }
        m_values.insert(QStringLiteral("roi-name"), name);
        m_userEdited.remove(QStringLiteral("roi-name"));
        break;
    }
}
void PrototypePage::ClearInheritedRoiEditName()
{
    const auto inherited = m_roiInheritedEditName;
    m_roiInheritedEditName.clear();
    if (!inherited.isEmpty() && RoiDraftNameText() == inherited
        && !m_userEdited.contains(QStringLiteral("roi-name")) && !m_dirtyFields.contains(QStringLiteral("roi-name")))
        SetRoiDraftNameText(QStringLiteral("区域"));
}

bool PrototypePage::IsAutoRoiName(const QString& name) const
{
    return name.isEmpty() || name == QStringLiteral("区域")
        || (!m_roiAutoNameText.isEmpty() && name == m_roiAutoNameText);
}
bool PrototypePage::RoiSavedMatchesCreation(const QString& roiRef, const QString& sourceKey,
    const QString& expectedName) const
{
    // 不可读一律记 UNVERIFIED 并按成功结算（产品已成功且无法证伪）；可读但不符才不占号。
    if (roiRef.isEmpty()) {
        std::cout << "ROI_NAME_SETTLE_UNVERIFIED reason=no-roi-ref\n";
        return true;
    }
    if (!m_panel || !m_panel->GetSession()) {
        std::cout << "ROI_NAME_SETTLE_UNVERIFIED reason=no-session ref=" << roiRef.toStdString() << '\n';
        return true;
    }
    try {
        const auto descriptor = m_panel->GetSession()->GetRoiDescriptor(GetRef(roiRef));
        if (!descriptor) {
            std::cout << "ROI_NAME_SETTLE_UNVERIFIED reason=no-descriptor ref=" << roiRef.toStdString() << '\n';
            return true;
        }
        const auto savedName = QString::fromStdString(descriptor->metadata.name);
        if (savedName != expectedName) {
            std::cout << "ROI_NAME_SETTLE_MISMATCH expected=" << expectedName.toStdString()
                      << " saved=" << savedName.toStdString() << '\n';
            return false;
        }
        bool sourceResolved = false;
        const auto savedKey = RoiSourceKeyForRevision(descriptor->definition.source, &sourceResolved);
        if (!savedKey.isEmpty() && savedKey != sourceKey) {
            std::cout << "ROI_NAME_SETTLE_SOURCE_MISMATCH expected=" << sourceKey.toStdString()
                      << " saved=" << savedKey.toStdString() << '\n';
            return false;
        }
        // 源描述符不可解析、仅按修订文本回退匹配：记录分类，不与 datasetId 已核混淆。
        if (!sourceResolved)
            std::cout << "ROI_NAME_SETTLE_SOURCE_FALLBACK ref=" << savedKey.toStdString() << '\n';
        return true;
    } catch (const std::exception& error) {
        std::cout << "ROI_NAME_SETTLE_UNVERIFIED reason=exception ref=" << roiRef.toStdString()
                  << " error=" << error.what() << '\n';
        return true;
    }
}
quint64 PrototypePage::BeginRoiDraftIntent()
{
    // 只推进表单意图代际：页面提交/模式重置/其它预览链都会推进同一代际，旧链在写草稿前失效。
    // 运算 pending 仍归 operationSerial 所有——旧运算回调在自己的 STALE 分支用自身
    // operationSerial 调 EndRoiOperation 收口，不会被外部预览抢成永久 pending。
    m_roiToolPending = false;
    return ++m_roiFormSerial;
}
bool PrototypePage::IsRoiDraftIntentCurrent(quint64 serial) const
{
    return serial == m_roiFormSerial;
}
void PrototypePage::AssignRoiCreationName(const QString& modeLabel)
{
    if (modeLabel.isEmpty() || m_roiCreationAttempt || m_spec.id != "roi" || m_roiEditActive) return;
    if (m_values.value(QStringLiteral("roi-output-mode")).toString(QStringLiteral("CreateNew"))
        == QStringLiteral("UpdateTarget")) return;
    ClearInheritedRoiEditName();
    if (!IsAutoRoiName(RoiDraftNameText())) return;
    auto attempt = std::make_shared<RoiCreationAttempt>();
    attempt->sourceKey = RoiSourceDatasetId();
    attempt->modeLabel = modeLabel;
    const auto name = PeekRoiCreationName(attempt->sourceKey, modeLabel, attempt->ordinal);
    if (name.isEmpty() || attempt->ordinal <= 0) return;
    attempt->name = name;
    m_roiAutoNameText = name;
    m_roiCreationAttempt = std::move(attempt);
    SetRoiDraftNameText(name);
    if (m_panel) m_panel->SetParameterPatch("SetDraft", QJsonObject{{"name", name}});
}
bool PrototypePage::SettleRoiCreationName(const std::shared_ptr<RoiCreationAttempt>& attempt,
    quint64 formSerial, bool succeeded, const QString& savedRoi)
{
    // 成功按创建时固定的源键恰好入账一次；先核实际保存的名称/源与本上下文一致。
    if (succeeded && attempt
        && RoiSavedMatchesCreation(savedRoi, attempt->sourceKey, attempt->name))
        CommitRoiCreationName(attempt->sourceKey, attempt->modeLabel, attempt->ordinal);
    // 表单代际已变化：本次提交的页面状态已由新请求/重置接管，不再改动。
    if (formSerial != m_roiFormSerial) return false;
    // 仍显示自动候选名时回到默认名；用户已改成显式名则不覆盖。
    const bool autoName = IsAutoRoiName(RoiDraftNameText());
    m_roiCreationAttempt.reset();
    m_roiAutoNameText.clear();
    if (autoName) SetRoiDraftNameText(QStringLiteral("区域"));
    BeginRoiDraftIntent();
    return true;
}
void PrototypePage::ResetRoiCreationForm(bool resetCreationGeometry)
{
    // 只复位页面候选与表单；已提交请求由回调持有的 attempt 稍后自行结算，不因切模式/清草稿丢号。
    m_roiShapePending=false;
    m_roiDraftGeometry={};
    m_roiRejectedFields.clear();
    const bool hadAutoName = m_roiCreationAttempt || !m_roiAutoNameText.isEmpty();
    m_roiCreationAttempt.reset();
    m_roiAutoNameText.clear();
    if (hadAutoName) SetRoiDraftNameText(QStringLiteral("区域"));
    BeginRoiDraftIntent();
    // 自适应类型只属于自适应族：结束草稿/模式切换后回到默认候选，避免上一轮
    // 选择或历史异常值被带到下一次自适应创建。
    if (resetCreationGeometry && m_spec.id == "roi") {
        m_values.insert(QStringLiteral("roi-adaptive-mode"), QStringLiteral("AdaptiveRectangle"));
        SyncRoiModeFieldButton(QStringLiteral("roi-adaptive-mode"), QStringLiteral("AdaptiveRectangle"));
    }
    // 非编辑会话：清掉旧形状/旧草稿留在创建几何字段上的用户编辑标记，
    // 再按当前数据源恢复洁净默认值，避免中心/轴向/带缩放矩阵污染下一次创建。
    // 只有确实结束了某个草稿/会话时才执行；无草稿切换模式时保留用户预填的输入。
    if (resetCreationGeometry && m_spec.id == "roi" && !m_roiEditActive && !m_roiEditRequested
        && m_values.value(QStringLiteral("roi-task")).toString(QStringLiteral("create"))
            != QLatin1String("edit")) {
        for (const auto* field : {"roi-center", "roi-size", "roi-radius", "roi-height",
                 "roi-axis", "roi-normal", "roi-rounded-size", "roi-corner-radius",
                 "roi-depth", "roi-plane-to-source", "roi-contour", "roi-brush-radius"}) {
            const QString id = QString::fromLatin1(field);
            m_userEdited.remove(id);
            m_dirtyFields.remove(id);
        }
        ResetRoiCreationDefaults();
    }
}
bool PrototypePage::HasRoiDraft() const
{
    if (m_spec.id != "roi" || !m_panel) return false;
    // 表单改动也会形成待保存草稿；用户改过任一 ROI 参数后树端即出现草稿节点。
    return m_roiShapePending || m_roiToolPending || m_roiDraftOpen || m_roiToolDraft || !m_userEdited.isEmpty()
        || m_panel->GetObservedState().value("hasDraft").toBool();
}
void PrototypePage::SaveRoiDraft()
{
    if (m_spec.id != "roi" || !m_panel) return;
    if(m_roiShapePending || m_roiToolPending)return;
    // The current Host draft includes both accepted form changes and the last gesture.
    if (m_roiToolDraft || m_roiEditActive) {
        if(!FlushRoiDraftFields())return;
        // 工具草稿保存视为创建：按当前模式按钮文案自动命名；编辑会话不重命名。
        if (!m_roiEditActive) AssignRoiCreationName(CurrentRoiCreationModeLabel());
        // 本次提交取得表单候选（提交后由请求持有）；仅当表单仍显示候选名时结算。
        const auto attempt = (!m_roiEditActive && m_roiCreationAttempt
            && RoiDraftNameText() == m_roiCreationAttempt->name)
            ? m_roiCreationAttempt : std::shared_ptr<RoiCreationAttempt>{};
        // 每次提交开启新的表单代际：旧请求的晚回调只能结算编号，不得改本代际页面状态。
        const quint64 formSerial = BeginRoiDraftIntent();
        const auto brushTool = m_roiTool=="DrawBrush2D" || m_roiTool=="DrawBrush3D" ? m_roiTool : QString();
        m_roiCreationAttempt.reset();
        QPointer<PrototypePage> self(this);
        m_panel->SendAction("Commit", QJsonObject{{"__draftOnly", true}},
            [self, attempt, formSerial, brushTool](const QString& status, const QJsonObject& result) {
                if (!self) return;
                if (status != "Succeeded" && status != "SucceededWithDisplayFailure") {
                    if (!self->SettleRoiCreationName(attempt, formSerial, false, result.value("roi").toString())) return;
                    const auto message = result.value("message").toString();
                    self->SetStatus(message.isEmpty() ? RoiErrorText(result.value("error").toInt()) : message, true);
                    return;
                }
                if (!self->SettleRoiCreationName(attempt, formSerial, true, result.value("roi").toString())) return;
                self->ClearRoiPageDraftState();
                self->m_roiEditSettled = true;
                if (!brushTool.isEmpty()) {
                    self->m_roiTool.clear();
                    self->m_values.insert("roi-tool", brushTool);
                    self->SyncRoiModeFieldButton("roi-tool", brushTool);
                }
                self->Refresh();
                self->UpdateFooterState();
            });
        return;
    }
    // 空/非有限/≤0 的半径在本地拒绝；不能先 SetParameters 再让面板残留旧 radius 顶上。
    if (!ValidateRoiRadius()) return;
    // 新建 ROI：按当前创建模式按钮文案自动命名；成功后才占用序号。
    AssignRoiCreationName(CurrentRoiCreationModeLabel());
    // 本次提交取得表单候选（提交后由请求持有）；仅当表单仍显示候选名时结算。
    const auto attempt = (m_roiCreationAttempt && RoiDraftNameText() == m_roiCreationAttempt->name)
        ? m_roiCreationAttempt : std::shared_ptr<RoiCreationAttempt>{};
    // 每次提交开启新的表单代际：旧请求的晚回调只能结算编号，不得改本代际页面状态。
    const quint64 formSerial = BeginRoiDraftIntent();
    m_roiCreationAttempt.reset();
    auto params = Collect("SetDraft", true);
    if (params["direction3D"].isNull())
        params["direction3D"] = QJsonArray{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
    if (m_collectInvalid) return;
    // 更新目标：Begin 必须携带目标修订，Commit 才能就地更新而不是新建。
    // 该参数只属于 Begin 请求，不能写进 SetDraft 的已知参数集合。
    QString beginTarget;
    const auto outputMode = m_values.value("roi-output-mode").toString("CreateNew");
    if (outputMode == QLatin1String("UpdateTarget")) {
        beginTarget = RoiFieldRef("roi-edit-target");
        if (beginTarget.isEmpty()) beginTarget = m_selectedRoiRef;
        if (beginTarget.isEmpty()) {
            SetStatus(QStringLiteral("请先在场景树选择要更新的 ROI。"), true);
            return;
        }
    }
    // 圆角矩形：用户未编辑平面时一律按当前体数据方向与物理中心重建单位正交平面
    // （同 StartRoiShapeDraft），不沿用上一形状/草稿可能残留的带缩放矩阵。
    if (params.value("shape").toString() == QLatin1String("RoundedRectangle")
        && !m_userEdited.contains(QStringLiteral("roi-plane-to-source"))) {
        if (const auto session = m_panel->GetSession())
            if (const auto input = session->GetImageDescriptor()) {
                const auto center = RoiDataCenter(*input);
                QJsonArray defaultPlane;
                for (int row = 0; row < 3; ++row) {
                    for (int axis = 0; axis < 3; ++axis) defaultPlane.append(input->direction[row * 3 + axis]);
                    defaultPlane.append(center.at(row));
                }
                defaultPlane.append(0); defaultPlane.append(0); defaultPlane.append(0); defaultPlane.append(1);
                params["planeToSource"] = defaultPlane;
            }
    }
    QString draftName;
    for (const auto& widgets : m_fields)
        if (widgets.fieldId == "roi-name" && widgets.text)
            draftName = widgets.text->text().trimmed();
    try {
        m_panel->SetParameters("SetDraft", params);
        params = m_panel->GetActionParameters("SetDraft");
        if (!beginTarget.isEmpty()) params["roi"] = beginTarget;
        QPointer<PrototypePage> self(this);
        m_panel->SendAction("Begin", params, [self, attempt, formSerial](const QString& status, const QJsonObject& result) {
            if (!self || !self->m_panel) return;
            if (status != "Succeeded" && status != "SucceededWithDisplayFailure") {
                if (!self->SettleRoiCreationName(attempt, formSerial, false)) return;
                const auto message = result.value("message").toString();
                self->SetStatus(message.isEmpty() ? QStringLiteral("ROI 创建失败") : message, true);
                return;
            }
            // 失效的 Begin 不得向当前（可能已被替换的）草稿发 Commit。
            if (formSerial != self->m_roiFormSerial) {
                std::cout << "ROI_SAVE_BEGIN_STALE serial=" << formSerial << '\n';
                return;
            }
            self->m_roiDraftOpen = true;
            try {
                self->m_panel->SendAction("Commit", {}, [self, attempt, formSerial](const QString& commitStatus, const QJsonObject& commitResult) {
                    if (!self) return;
                    if (commitStatus != "Succeeded" && commitStatus != "SucceededWithDisplayFailure") {
                        if (!self->SettleRoiCreationName(attempt, formSerial, false, commitResult.value("roi").toString())) return;
                        const auto message = commitResult.value("message").toString();
                        self->SetStatus(message.isEmpty() ? RoiErrorText(commitResult.value("error").toInt()) : message, true);
                        return;
                    }
                    if (!self->SettleRoiCreationName(attempt, formSerial, true, commitResult.value("roi").toString())) return;
                    self->ClearRoiPageDraftState();
                    self->m_roiEditSettled = true;
                    auto created = commitResult.value("name").toString();
                    if (created.isEmpty() && !self->m_roiEditActive && self->m_panel)
                        if (const auto session = self->m_panel->GetSession()) {
                            const auto rois = session->GetRoiDescriptors(true);
                            if (!rois.empty())
                                created = QString::fromStdString(rois.back().metadata.name);
                        }
                    self->ShowFeedback(created.isEmpty()
                        ? QStringLiteral("已生成 ROI") : QStringLiteral("已生成 %1").arg(created));
                    self->Refresh();
                    self->UpdateFooterState();
                });
            } catch (const std::exception& error) {
                self->SetStatus(QString::fromUtf8(error.what()), true);
            }
        });
    } catch (const std::exception& error) {
        SetStatus(QString::fromUtf8(error.what()), true);
    }
}
void PrototypePage::DiscardRoiDraft(bool showFeedback)
{
    if (m_spec.id != "roi" || !m_panel) return;
    if (m_roiToolPending) EndRoiTool();
    QPointer<PrototypePage> self(this);
    // 取消请求自己的归属：完成时只收口提交时仍属于该次取消的会话状态。
    const quint64 cancelOperationSerial = m_roiOperationSerial;
    const quint64 cancelFormSerial = m_roiFormSerial;
    try {
        m_panel->SendAction("Cancel", QJsonObject{},
            [self, showFeedback, cancelOperationSerial, cancelFormSerial](const QString& status, const QJsonObject& result) {
                if (!self || !self->m_panel) return;
                // 取消失败时保留页面编辑与草稿标记，避免后端草稿仍在而页面先丢输入。
                if (status != "Succeeded" && status != "SucceededWithDisplayFailure") {
                    if (status == "Cancelled") return;
                    // 旧取消错误不得写进已切换的新表单。
                    if (self->m_roiFormSerial != cancelFormSerial) return;
                    const auto message = result.value("message").toString();
                    self->SetStatus(message.isEmpty() ? RoiErrorText(result.value("error").toInt()) : message, true);
                    return;
                }
                // 只对仍属该次取消的会话收口；新 B 已接管时不得递增/清 B 的 operation/form 状态。
                const bool operationOwner = self->m_roiOperationSerial == cancelOperationSerial;
                const bool formOwner = self->m_roiFormSerial == cancelFormSerial;
                if (operationOwner) {
                    ++self->m_roiOperationSerial; // 使该次取消对应的旧运算 Begin/PreviewReady 失效
                    self->m_roiOperationPending = false;
                }
                if (formOwner) {
                    self->ClearRoiPageDraftState();
                    // Cancel closes the draft even if the tree still selects the target.
                    self->m_roiEditSettled=self->m_values.value("roi-task").toString()=="edit";
                }
                if (operationOwner || formOwner) {
                    self->Refresh();
                    self->UpdateFooterState();
                }
                if (formOwner && showFeedback) self->ShowFeedback(QStringLiteral("已取消"));
            });
    } catch (const std::exception& error) {
        SetStatus(QString::fromUtf8(error.what()), true);
    }
}
void PrototypePage::ClearRoiPageDraftState()
{
    // 后端 Cancel 成功后页面仍有 m_userEdited，HasRoiDraft 会把空“草稿”组继续显示；
    // 取消/清草稿是终态，页面本地草稿标志与本轮用户编辑记录必须一起收口。
    // 取消/重置不占用自动命名序号；只复位表单候选，已提交请求稍后成功仍按其上下文入账。
    // 自适应类型复位已由 ResetRoiCreationForm()（默认 resetCreationGeometry=true）完成。
    ResetRoiCreationForm();
    ResetImplicitRoiOutputMode();
    // 草稿结束即回到替换组合方式：Host Begin 每次都把选择复位为 Replace，
    // 页面按钮/页内值不得残留上一个草稿的并入/扣除/相交。
    m_values.insert("roi-selection-mode", QStringLiteral("Replace"));
    SyncRoiModeFieldButton("roi-selection-mode", QStringLiteral("Replace"));
    m_roiDraftOpen = false;
    m_roiToolDraft = false;
    m_roiEditActive = false;
    m_roiEditSettled = false;
    m_roiEditRequested = false;
    m_roiEditFailed = false;
    m_userEdited.clear();
    m_dirtyFields.clear();
}
bool PrototypePage::InvokePageAction(const QString& id)
{
    // Stage-15.3：外部动作（工具弹窗等）先于页面内建动作处理。
    if (onExternalAction && onExternalAction(id)) return true;
    if (m_spec.id != "roi" && m_spec.id != "crop") return false;
    ProtoFooter button;
    button.id = id;
    button.type = "button";
    button.primary = true;
    SendFooter(button);
    return true;
}
bool PrototypePage::IsPageActionEnabled(const QString& id) const
{
    if (id == "roi-confirm") {
        if (m_roiEditActive || m_values.value("roi-task").toString() == "edit")
            return IsPageActionEnabled("roi-save-edit");
        if (!OperationFamily().isEmpty()) return !m_roiOperationPending;
        return m_values.value("roi-task").toString() != "operation" && IsPageActionEnabled("roi-save");
    }
    if (id == "roi-cancel") return !m_roiOperationPending;
    if (id == "roi-save") {
        const bool creating = m_values.value("roi-task").toString("create") == "create";
        return !m_roiShapePending && !m_roiToolPending
            && (!creating || m_roiToolDraft || !m_values.value("roi-shape").toString().isEmpty());
    }
    if (id == "roi-save-edit") return !m_roiEditTarget.isEmpty()
        && RoiFieldRef("roi-edit-target")==m_roiEditTarget && m_roiEditActive
        && m_roiEditCommitSerial!=m_roiFormSerial;
    if (id == "roi-run") return !m_roiOperationPending;
    if (id == "crop-confirm")
        return CropInputsReady() && m_cropPreviewReady && !m_cropPreviewing && !m_cropConfirming;
    if (id == "crop-cancel") return true;
    if (id == "crop-preview") return CropInputsReady() && !m_cropPreviewing;
    if (id == "crop-build")
        return CropInputsReady() && m_cropPreviewReady && !m_cropPreviewing && !m_cropConfirming;
    if (id == "crop-save-roi") return m_cropConfirmed;
    return true;
}
bool PrototypePage::RunRoiOperation(bool previewOnly)
{
    if (!m_panel) { SetStatus("当前页面暂不可用。", true); return false; }
    if (m_roiOperationPending) { SetStatus("运算进行中，请等待结果。", true); return false; }
    const auto session = m_panel->GetSession();
    const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    if (!session || !input) { SetStatus("请先载入当前体数据。", true); return false; }
    const auto resolve = [&](const QString& id, const QString& label) -> std::optional<DataRevisionRef> {
        const auto text = RoiFieldRef(id);
        if (text.isEmpty()) { SetStatus(QString("请选择%1。").arg(label), true); return {}; }
        DataRevisionRef ref;
        try { ref = GetRef(text); }
        catch (const std::exception&) {
            SetStatus(QString("%1 不是有效的 ROI 引用，请重新选择。").arg(label), true);
            return {};
        }
        const auto roi = session->GetRoiDescriptor(ref);
        if (!roi) { SetStatus(QString("%1 已不可用，请重新选择。").arg(label), true); return {}; }
        if (roi->metadata.isArchived) { SetStatus(QString("%1 已归档，请先恢复。").arg(label), true); return {}; }
        if (roi->definition.source != input->dataRevision) {
            SetStatus(QString("%1 与当前数据不是同一份（来源不一致），请切换回对应输入或重新选择。").arg(label), true);
            return {};
        }
        return ref;
    };
    QString action, nameBase, editRef;
    QJsonObject params;
    // 源域运算由适配层隐式建立草稿，前端不再先建 1 mm 盒草稿。
    bool startDraft = true;
    auto family = OperationFamily();
    if (family.isEmpty()) family = QStringLiteral("set");
    // 运算参数直接从当前控件取值；运算字段不参与 SetDraft 绑定。
    const auto textValue = [this](const QString& id, const QString& fallback = {}) -> QString {
        for (const auto& widgets : m_fields)
            if (widgets.fieldId == id && widgets.text) return widgets.text->text().trimmed();
        return fallback;
    };
    const auto numberValue = [&textValue](const QString& id, double fallback) {
        double value = 0.0;
        return ToNumber(textValue(id), value) && std::isfinite(value) ? value : fallback;
    };
    const auto boolValue = [this](const QString& id, bool fallback) {
        for (const auto& widgets : m_fields)
            if (widgets.fieldId == id && widgets.check) return widgets.check->isChecked();
        return fallback;
    };
    const auto vectorValue = [this](const QString& id) {
        for (const auto& widgets : m_fields)
            if (widgets.fieldId == id) {
                QJsonArray array;
                double value = 0.0;
                for (auto* edit : widgets.vector) {
                    if (!ToNumber(edit->text(), value)) return QJsonArray{};
                    array.append(value);
                }
                return array;
            }
        return QJsonArray{};
    };
    const auto matrixValue = [this](const QString& id) {
        for (const auto& widgets : m_fields)
            if (widgets.fieldId == id && widgets.matrix) {
                QJsonArray array;
                for (const auto& line : widgets.matrix->toPlainText().split('\n', Qt::SkipEmptyParts))
                    for (const auto& token : SplitNumbers(line)) {
                        double value = 0.0;
                        if (!ToNumber(token, value)) return QJsonArray{};
                        array.append(value);
                    }
                return array;
            }
        return QJsonArray{};
    };
    const auto pointsValue = [&textValue](const QString& id) {
        QJsonArray points;
        for (const auto& row : textValue(id).split(';', Qt::SkipEmptyParts)) {
            const auto tokens = row.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts);
            if (tokens.size() < 3) continue;
            QJsonArray point;
            double value = 0.0;
            bool valid = true;
            for (int axis = 0; axis < 3; ++axis) {
                if (!ToNumber(tokens[axis], value)) { valid = false; break; }
                point.append(value);
            }
            if (valid) points.append(point);
        }
        return points;
    };
    const auto listValue = [&textValue](const QString& id) {
        QJsonArray values;
        for (const auto& token : textValue(id).split(QRegularExpression("[,，\\s]+"), Qt::SkipEmptyParts))
            values.append(token);
        return values;
    };
    const auto optionalRef = [this](const QString& id) {
        const auto text = RoiFieldRef(id);
        return text.isEmpty() ? QString() : text;
    };
    if (family == "morphology") {
        const auto inputRef = resolve("roi-morph-input", "形态学输入 ROI");
        if (!inputRef) return false;
        const auto morph = m_values.value("roi-morph-operation").toString("dilate");
        if (morph == "refinement" || morph == "smoothing") {
            // 精修/平滑使用物理量与平滑强度，不读取形态学半径。
            action = morph == "refinement" ? QStringLiteral("Refinement") : QStringLiteral("Smoothing");
            nameBase = morph == "refinement" ? QStringLiteral("ROI边界精修") : QStringLiteral("ROI区域平滑");
            params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"}};
            if (action == "Refinement") {
                params["searchDistanceMM"] = numberValue("roi-refine-search", 1.0);
                params["edgeThreshold"] = numberValue("roi-refine-edge", 0.0);
            } else {
                params["smoothStrength"] = numberValue("roi-smooth-strength", 1.0);
            }
        } else {
            action = morph == "erode" ? QStringLiteral("Erode") : morph == "open" ? QStringLiteral("Open")
                : morph == "close" ? QStringLiteral("Close") : QStringLiteral("Dilate");
            nameBase = morph == "erode" ? QStringLiteral("ROI腐蚀") : morph == "open" ? QStringLiteral("ROI开运算")
                : morph == "close" ? QStringLiteral("ROI闭运算") : QStringLiteral("ROI膨胀");
            double radius = 0.0;
            if (!ToNumber(textValue("roi-morph-radius"), radius) || radius < 0.0) {
                SetStatus("形态学半径必须是有限的非负数。", true);
                return false;
            }
            const auto unit = m_values.value("roi-morph-unit").toString("Millimetres");
            const auto kernel = m_values.value("roi-morph-kernel").toString("Sphere");
            params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"}, {"radius", radius},
                {"radiusUnit", unit == "Voxels" ? "Voxels" : "Millimetres"},
                {"kernelShape", kernel == "Box" ? "Box" : "Sphere"}};
        }
        editRef = GetRefText(*inputRef);
    } else if (family == "components") {
        const auto inputRef = resolve("roi-component-input", "分量处理输入 ROI");
        if (!inputRef) return false;
        const auto operation = m_values.value("roi-component-operation").toString("removeSmall");
        action = operation == "keepLargest" ? QStringLiteral("KeepLargest")
            : operation == "keepSelected" ? QStringLiteral("KeepSelected")
            : operation == "split" ? QStringLiteral("Split")
            : operation == "fillHoles" ? QStringLiteral("FillHoles") : QStringLiteral("RemoveSmall");
        nameBase = operation == "keepLargest" ? QStringLiteral("ROI最大分量")
            : operation == "keepSelected" ? QStringLiteral("ROI保留分量")
            : operation == "split" ? QStringLiteral("ROI拆分")
            : operation == "fillHoles" ? QStringLiteral("ROI填孔") : QStringLiteral("ROI去小分量");
        params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"},
            {"connectivity", m_values.value("roi-component-connectivity").toString("Faces")},
            {"minimumVolumeMM3", numberValue("roi-component-minimum", 0.0)},
            {"maximumHoleVolumeMM3", numberValue("roi-component-hole", 0.0)},
            {"componentLabels", listValue("roi-component-labels")},
            {"keepInput", boolValue("roi-component-keep-input", true)}};
        editRef = GetRefText(*inputRef);
    } else if (family == "threshold") {
        action = QStringLiteral("Threshold");
        nameBase = QStringLiteral("ROI灰度选区");
        params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"},
            {"grayRange", vectorValue("roi-threshold-range")}};
        startDraft = false;
    } else if (family == "grow") {
        action = QStringLiteral("Grow");
        nameBase = QStringLiteral("ROI生长");
        params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"},
            {"seedsMM", pointsValue("roi-grow-seeds")},
            {"connectivity", m_values.value("roi-grow-connectivity").toString("Faces")},
            {"useVgGrowth", boolValue("roi-grow-use-vg", false)},
            {"growMode", m_values.value("roi-grow-mode").toString("Static")},
            {"tolerancePercent", numberValue("roi-grow-tolerance", 25.0)},
            {"limitGrowRadius", boolValue("roi-grow-limit-radius", false)},
            {"maximumRadiusMM", numberValue("roi-grow-max-radius", 10.0)},
            {"isGrow2D", boolValue("roi-grow-2d", false)},
            {"growSlice", vectorValue("roi-grow-slice")},
            // GetId 只接受 uint64 十进制字符串，JSON 数字会被适配层拒绝。
            {"localRadiusVoxels", QString::number(qRound(numberValue("roi-grow-local-radius", 1.0)))},
            {"stayRoi", optionalRef("roi-grow-stay-roi")},
            {"excludedRois", listValue("roi-grow-excluded")},
            {"avoidVisibleRois", boolValue("roi-grow-avoid-visible", false)},
            {"grayRange", vectorValue("roi-grow-range")}};
        startDraft = false;
    } else if (family == "adaptive") {
        const auto inputRef = resolve("roi-adaptive-input", "自适应输入 ROI");
        if (!inputRef) return false;
        const auto mode = m_values.value("roi-adaptive-mode").toString("AdaptiveRectangle");
        action = mode == "AdaptivePolygon" ? QStringLiteral("AdaptivePolygon")
            : mode == "AdaptiveLine" ? QStringLiteral("AdaptiveLine") : QStringLiteral("AdaptiveRectangle");
        nameBase = action == "AdaptivePolygon" ? QStringLiteral("ROI自适应多边形")
            : action == "AdaptiveLine" ? QStringLiteral("ROI自适应线") : QStringLiteral("ROI自适应矩形");
        if (action == "AdaptiveRectangle") {
            params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"},
                {"adaptiveIso", numberValue("roi-adaptive-iso", 0.0)},
                {"adaptiveIterations", QString::number(qRound(numberValue("roi-adaptive-iterations", 16.0)))},
                {"voidSizeVoxels", numberValue("roi-adaptive-void", 0.0)}};
        } else {
            params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"},
                {"searchDistanceMM", numberValue("roi-adaptive-search", 1.0)},
                {"edgeThreshold", numberValue("roi-adaptive-edge", 0.0)},
                {"edgeSmoothing", numberValue("roi-adaptive-smoothing", 0.0)}};
            if (action == "AdaptiveLine")
                params["lineRadiusMM"] = numberValue("roi-adaptive-line-radius", 0.5);
        }
        editRef = GetRefText(*inputRef);
    } else if (family == "crack") {
        action = QStringLiteral("Crack");
        nameBase = QStringLiteral("ROI暗裂纹");
        params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"},
            {"seedsMM", pointsValue("roi-crack-seeds")},
            {"connectivity", m_values.value("roi-crack-connectivity").toString("Faces")},
            {"crackType", m_values.value("roi-crack-type").toString("Free")},
            {"crackQuality", numberValue("roi-crack-quality", 0.5)},
            {"limitCrackBox", boolValue("roi-crack-limit-box", false)},
            {"crackBounds", vectorValue("roi-crack-bounds")},
            {"seedRoi", optionalRef("roi-crack-seed-roi")}};
        startDraft = false;
    } else if (family == "surface") {
        auto meshRef = RoiFieldRef("roi-surface-mesh");
        if (meshRef.isEmpty()) {
            SetStatus("请选择测量表面。", true);
            return false;
        }
        if (meshRef == "surface") {
            const auto measurement = m_panel->GetContext().workflow.GetMeasurementSurface();
            if (!measurement) {
                SetStatus("当前没有可用的测量表面，请先生成表面。", true);
                return false;
            }
            meshRef = GetRefText(measurement->mesh);
        }
        // 只允许当前数据集的表面（含同一数据集的旧修订）；不把跨数据集网格静默套到当前体素网格。
        QString surfaceSourceRevision;
        const auto meshSourceMatches = [&]() -> bool {
            if (!input) return false;
            const auto graph = m_panel->GetContext().workflow.getPublishedGraph
                ? m_panel->GetContext().workflow.getPublishedGraph() : QJsonObject{};
            QHash<QString, QJsonObject> nodes;
            for (const auto& value : graph["nodes"].toArray()) {
                const auto node = value.toObject();
                nodes.insert(node["ref"].toString(), node);
            }
            const auto meshNode = nodes.value(meshRef);
            if (meshNode.isEmpty()) return false;
            // 真实图边是 generation -> mesh（generation 的 inputs 含 mesh），不能从 mesh.parents 找 generation。
            QString generation;
            for (auto it = nodes.cbegin(); it != nodes.cend(); ++it) {
                const auto candidate = it.value();
                if (candidate.value("type").toString()
                    != QStringLiteral("org.mvvcvtk.surface-determination.generation"))
                    continue;
                for (const auto& parent : candidate.value("parents").toArray())
                    if (parent.toString() == meshRef) {
                        generation = it.key();
                        break;
                    }
                if (!generation.isEmpty()) break;
            }
            if (generation.isEmpty()) return false;
            QString sourceRef;
            for (const auto& parent : nodes.value(generation)["parents"].toArray())
                if (nodes.value(parent.toString()).value("isVolume").toBool()) {
                    sourceRef = parent.toString();
                    break;
                }
            if (sourceRef.isEmpty()) return false;
            surfaceSourceRevision = sourceRef;
            if (sourceRef == GetRefText(input->dataRevision)) return true;
            if (input->metadata.identity.datasetId.empty()) return false;
            try {
                const auto source = m_panel->GetSession()->GetImageDescriptor(GetRef(sourceRef));
                return source && !source->metadata.identity.datasetId.empty()
                    && source->metadata.identity.datasetId == input->metadata.identity.datasetId;
            } catch (const std::exception&) { return false; }
        };
        if (!meshSourceMatches()) {
            SetStatus("该表面来自其他数据集或来源不可读，请切换输入或重新选择表面。", true);
            return false;
        }
        SetLabelText("roi-surface-hint",
            surfaceSourceRevision == GetRefText(input->dataRevision)
                ? QString()
                : QStringLiteral("来自旧数据表面"));
        action = QStringLiteral("SurfaceMesh");
        nameBase = QStringLiteral("ROI表面选区");
        const auto mode = m_values.value("roi-surface-mode").toString("Layer");
        params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"},
            {"mesh", meshRef},
            {"mode", mode == "Interior" ? "Interior" : "Layer"},
            {"inwardMM", numberValue("roi-surface-inward", 0.0)},
            {"outwardMM", numberValue("roi-surface-outward", 1.0)},
            {"hasOrientation", boolValue("roi-surface-oriented", false)}};
        // 源域运算：适配层按 SourceDomain 起始草稿，不先建 1 mm 盒。
        startDraft = false;
    } else if (family == "invert") {
        const auto inputRef = resolve("roi-invert-input", "反选输入 ROI");
        if (!inputRef) return false;
        action = QStringLiteral("Invert");
        nameBase = QStringLiteral("ROI反选");
        params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"},
            {"domainRoi", optionalRef("roi-invert-domain")}};
        editRef = GetRefText(*inputRef);
    } else if (family == "transform") {
        const auto inputRef = resolve("roi-transform-input", "变换输入 ROI");
        if (!inputRef) return false;
        action = QStringLiteral("Transform");
        nameBase = QStringLiteral("ROI变换");
        params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"},
            {"sourceToTarget", matrixValue("roi-transform-matrix")},
            {"rasterize", boolValue("roi-transform-rasterize", false)},
            {"targetSource", optionalRef("roi-transform-target")},
            {"labelPolicy", m_values.value("roi-transform-label-policy").toString("BinaryOne")},
            {"geometryPolicy", m_values.value("roi-transform-geometry-policy").toString("Legacy")},
            {"domainPolicy", m_values.value("roi-transform-domain-policy").toString("Legacy")}};
        editRef = GetRefText(*inputRef);
    } else {
        QString operation = m_values.value("roi-set-operation").toString("union");
        bool firstIsA = true;
        QString expression;
        for (const auto& widgets : m_fields)
            if (widgets.fieldId == "roi-expression" && widgets.text) expression = widgets.text->text().trimmed();
        // 手工表达式可覆盖上面的选择；与自动生成的文本相同则按控件选择执行。
        if (!expression.isEmpty() && expression != m_roiExpressionAuto) {
            QString parsed;
            bool parsedFirst = true;
            if (!ParseRoiExpression(expression, parsed, parsedFirst)) {
                SetStatus("表达式无法解析：请使用 A、B 与 ∪ / ∩ / −，例如 A ∪ B。", true);
                return false;
            }
            operation = parsed;
            firstIsA = parsedFirst;
        }
        action = operation == "intersection" ? QStringLiteral("Intersection")
            : operation == "difference" ? QStringLiteral("Difference")
            : operation == "merge" ? QStringLiteral("Merge") : QStringLiteral("Union");
        nameBase = operation == "intersection" ? QStringLiteral("ROI交集")
            : operation == "difference" ? QStringLiteral("ROI差集")
            : operation == "merge" ? QStringLiteral("ROI合并") : QStringLiteral("ROI并集");
        const bool manualExpression = !expression.isEmpty() && expression != m_roiExpressionAuto;
        if (!manualExpression && m_roiInputRefs.size() < 2) {
            // 1 个或 0 个真实输入无法构成集合运算；显式报错，不回退到可能过期的隐藏 A/B。
            SetStatus(QStringLiteral("集合运算至少需要 2 个 ROI 输入。"), true);
            return false;
        }
        if (!manualExpression && m_roiInputRefs.size() >= 2) {
            // primary 只来自右键“设置 ROI 输入”的 SetRoiInputs 第三参，不被普通选中改写。
            // 差集必须有显式 primary 且在真实成员集合内；并/交/合并无 primary 时用首成员作 base。
            QString primaryReason;
            const bool primaryValid = RoiInputPrimaryValid(&primaryReason);
            if (operation == "difference" && !primaryValid) {
                SetStatus(primaryReason, true);
                return false;
            }
            const auto base = primaryValid ? m_roiInputPrimaryRef : m_roiInputRefs.first();
            QJsonArray operands;
            QStringList operandLog;
            for (const auto& ref : m_roiInputRefs) {
                if (ref == base) continue; // base 只作 target，绝不重复进 subtract operands
                operands.append(ref);
                operandLog << ref;
            }
            editRef = base;
            params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"}, {"operands", operands}};
            std::cout << "ROI_SET_BASE family=set operation=" << operation.toStdString()
                      << " base=" << base.toStdString()
                      << " operands=" << operandLog.join(',').toStdString()
                      << " inputCount=" << m_roiInputRefs.size()
                      << " primary=" << (m_roiInputPrimaryRef.isEmpty()
                          ? std::string("-") : m_roiInputPrimaryRef.toStdString())
                      << " primarySource=" << (m_roiInputPrimaryRef.isEmpty()
                          ? "none" : "rightClickBinding")
                      << " primaryValid=" << (primaryValid ? 1 : 0) << '\n';
        } else {
            const auto a = resolve("roi-operand-a", "操作数 A");
            if (!a) return false;
            const auto b = resolve("roi-operand-b", "操作数 B");
            if (!b) return false;
            const auto aText = GetRefText(*a), bText = GetRefText(*b);
            // 手工表达式只认 A/B：基取表达式第一个操作数，operands 只放另一个。
            editRef = firstIsA ? aText : bText;
            QJsonArray operands;
            operands.append(firstIsA ? bText : aText);
            params = QJsonObject{{"roi", ""}, {"outputMode", "CreateNew"}, {"operands", operands}};
        }
    }
    // 输出方式：合并固定新建；其余按运算页选择。未显式选择时默认新建，避免把输入对象当更新目标。
    const auto selectedOutput = m_roiOutputExplicit
        ? m_values.value("roi-output-mode").toString("CreateNew") : QStringLiteral("CreateNew");
    if (!params.isEmpty() && action != "Merge") params["outputMode"] = selectedOutput;
    if (selectedOutput == "UpdateTarget" && editRef.isEmpty()) {
        for (const auto* id : {"roi-morph-input", "roi-component-input", "roi-adaptive-input",
                 "roi-invert-input", "roi-transform-input"}) {
            const auto ref = RoiFieldRef(id);
            if (!ref.isEmpty()) { editRef = ref; break; }
        }
    }
    try {
        // 运算动作的表单与本次参数保持一致，提交时不会被旧的隐藏参数覆盖。
        m_panel->SetParameters(action, params);
        const auto full = m_panel->GetActionParameters(action);
        if(previewOnly){
            const auto serial=++m_roiOperationSerial;
            const auto formSerial=m_roiFormSerial;
            m_roiOperationPending=true;
            UpdateFooterState();
            QPointer<PrototypePage> self(this);
            m_panel->SendAction(action,full,[self,serial,formSerial](const QString& status,const QJsonObject& result){
                if(!self || !self->EndRoiOperation(serial) || !self->IsRoiDraftIntentCurrent(formSerial))return;
                const bool ready=status=="PreviewReady" || status=="SucceededWithDisplayFailure";
                self->SetStatus(ready?QStringLiteral("种子预览已更新，可继续点选或确认。")
                    :RoiErrorText(result.value("error").toInt()),!ready);
            });
            return true;
        }
        m_roiOperationPending = true;
        UpdateFooterState();
        std::cout << "ROI_OP_START family=" << family.toStdString() << " action=" << action.toStdString()
                  << " nameBase=" << nameBase.toStdString()
                  << " params=" << QJsonDocument(full).toJson(QJsonDocument::Compact).toStdString() << '\n';
        StartRoiOperation(action, full, nameBase, editRef, startDraft);
    } catch (const std::exception& error) {
        // 同步异常没有可结算的回调；使本次已分配的运算代际失效。
        ++m_roiOperationSerial;
        m_roiOperationPending = false;
        UpdateFooterState();
        SetStatus(QString::fromUtf8(error.what()), true);
        return false;
    }
    return true;
}
void PrototypePage::SendRoiPresentation()
{
    if (!m_panel) { SetStatus("当前页面暂不可用。", true); return; }
    const auto ref = RoiFieldRef("roi-display-roi");
    QJsonArray colour{0.192, 0.373, 0.616};
    double opacity = 1.0;
    for (const auto& widgets : m_fields) {
        if (widgets.fieldId == "roi-colour") {
            QJsonArray values;
            double value = 0.0;
            for (auto* edit : widgets.vector)
                if (ToNumber(edit->text(), value)) values.append(value);
            if (values.size() == 3) colour = values;
        } else if (widgets.fieldId == "roi-opacity" && widgets.text) {
            if (!ToNumber(widgets.text->text(), opacity)) opacity = 1.0;
        }
    }
    const auto params = QJsonObject{{"roi", ref},
        {"volumeEnabled", m_values.value("roi-volume-enabled").toBool()},
        {"colourByObject", m_values.value("roi-colour-by-object").toBool()},
        {"colourExplicit", m_values.value("roi-colour-custom").toBool()},
        {"roiColour", colour}, {"roiOpacity", opacity},
        {"boundaryDisplay", m_values.value("roi-boundary").toString("Default")}};
    try {
        m_panel->SetParameters("SetPresentation", params);
        m_panel->SendAction("SetPresentation", m_panel->GetActionParameters("SetPresentation"),
            [self = QPointer<PrototypePage>(this)](const QString& status, const QJsonObject& result) {
                if (!self) return;
                if (status == "Succeeded") return;
                const auto message = result.value("message").toString();
                self->SetStatus(message.isEmpty() ? RoiErrorText(result.value("error").toInt()) : message, true);
            });
    } catch (const std::exception& error) {
        SetStatus(QString::fromUtf8(error.what()), true);
    }
}
void PrototypePage::StartRoiOperation(const QString& action, const QJsonObject& params,
    const QString& nameBase, const QString& editRef, bool startDraft)
{
    if (!m_panel) return;
    // 本次运算实际生效的输出方式与目标在启动时固定：异步回调里 UI 可能已被切换，
    // 提交必须沿用启动时的语义（Merge 固定新建，参数里不会出现 UpdateTarget）。
    const auto outputMode = params.value("outputMode").toString(QStringLiteral("CreateNew"));
    const auto updateRef = editRef;
    // 每次运算启动分配新代际；只有该代际的回调可结束 pending 或提交当前草稿。
    const quint64 operationSerial = ++m_roiOperationSerial;
    const quint64 formSerial = BeginRoiDraftIntent();
    m_roiOperationPending = true;
    UpdateFooterState();
    if (!startDraft) {
        // 源域运算（灰度选区/生长/裂纹/表面）由适配层自行建立源域草稿；
        // 这里直接发送运算动作，不再先建 1 mm 盒草稿。
        try {
            m_panel->SendAction(action, params, [self = QPointer<PrototypePage>(this), nameBase, operationSerial, formSerial, outputMode, updateRef](const QString& opStatus, const QJsonObject& opResult) {
                if (!self) return;
                if (opStatus != "PreviewReady") {
                    if (!self->EndRoiOperation(operationSerial)) return;
                    // 旧运算错误不得写进已切换的新表单。
                    if (formSerial != self->m_roiFormSerial) return;
                    const auto error = opResult.value("error").toInt();
                    self->SetStatus(opStatus == "Failed" ? RoiErrorText(error)
                        : QString("ROI 运算未完成（%1）。").arg(opStatus), true);
                    std::cout << "ROI_OP_RESULT status=" << opStatus.toStdString()
                              << " error=" << error
                              << " message=" << opResult.value("message").toString().toStdString() << '\n';
                    return;
                }
                if (operationSerial != self->m_roiOperationSerial || formSerial != self->m_roiFormSerial) {
                    // 旧运算用自己的 operationSerial 收口 pending；新运算已接管则返回 false 不清他人状态。
                    (void)self->EndRoiOperation(operationSerial);
                    std::cout << "ROI_OP_PREVIEW_STALE op=" << operationSerial
                              << " form=" << formSerial << '\n';
                    return;
                }
                std::cout << "ROI_OP_RESULT status=PreviewReady outputs="
                          << opResult.value("outputCount").toInt() << '\n';
                self->CommitRoiOperation(nameBase, operationSerial, formSerial, outputMode, updateRef);
            });
        } catch (const std::exception& error) {
            if (!EndRoiOperation(operationSerial)) return;
            if (formSerial != m_roiFormSerial) return;
            SetStatus(QString::fromUtf8(error.what()), true);
        }
        return;
    }
    if (m_panel->GetObservedState().value("hasDraft").toBool()) {
        try { m_panel->SendAction("Cancel", QJsonObject{}); }
        catch (const std::exception& error) {
            if (!EndRoiOperation(operationSerial)) return;
            if (formSerial != m_roiFormSerial) return;
            SetStatus(QString::fromUtf8(error.what()), true);
            return;
        }
    }
    const auto beginReady = [self = QPointer<PrototypePage>(this), action, params, nameBase, operationSerial, formSerial, outputMode, updateRef](const QString& status, const QJsonObject& result) {
        if (!self) return;
        if (status != "Succeeded") {
            if (!self->EndRoiOperation(operationSerial)) return;
            if (formSerial != self->m_roiFormSerial) return;
            const auto message = result.value("message").toString();
            self->SetStatus(message.isEmpty() ? QStringLiteral("ROI 运算无法开始，请稍后重试。") : message, true);
            std::cout << "ROI_OP_BEGIN_FAILED status=" << status.toStdString()
                      << " error=" << result.value("error").toInt()
                      << " message=" << result.value("message").toString().toStdString() << '\n';
            return;
        }
        // 失效 Begin 不得向当前（可能已被替换的）草稿发运算；仍由自己的 operationSerial 收口 pending。
        if (operationSerial != self->m_roiOperationSerial || formSerial != self->m_roiFormSerial) {
            (void)self->EndRoiOperation(operationSerial);
            std::cout << "ROI_OP_BEGIN_STALE op=" << operationSerial
                      << " form=" << formSerial << '\n';
            return;
        }
        try {
            self->m_panel->SendAction(action, params, [self, nameBase, operationSerial, formSerial, outputMode, updateRef](const QString& opStatus, const QJsonObject& opResult) {
                if (!self) return;
                if (opStatus != "PreviewReady") {
                    if (!self->EndRoiOperation(operationSerial)) return;
                    if (formSerial != self->m_roiFormSerial) return;
                    const auto error = opResult.value("error").toInt();
                    self->SetStatus(opStatus == "Failed" ? RoiErrorText(error)
                        : QString("ROI 运算未完成（%1）。").arg(opStatus), true);
                    std::cout << "ROI_OP_RESULT status=" << opStatus.toStdString()
                              << " error=" << error
                              << " message=" << opResult.value("message").toString().toStdString() << '\n';
                    return;
                }
                if (operationSerial != self->m_roiOperationSerial || formSerial != self->m_roiFormSerial) {
                    // 旧运算用自己的 operationSerial 收口 pending；新运算已接管则返回 false 不清他人状态。
                    (void)self->EndRoiOperation(operationSerial);
                    std::cout << "ROI_OP_PREVIEW_STALE op=" << operationSerial
                              << " form=" << formSerial << '\n';
                    return;
                }
                std::cout << "ROI_OP_RESULT status=PreviewReady outputs="
                          << opResult.value("outputCount").toInt() << '\n';
                self->CommitRoiOperation(nameBase, operationSerial, formSerial, outputMode, updateRef);
            });
        } catch (const std::exception& error) {
            if (!self->EndRoiOperation(operationSerial)) return;
            if (formSerial != self->m_roiFormSerial) return;
            self->SetStatus(QString::fromUtf8(error.what()), true);
        }
    };
    try {
        if (!editRef.isEmpty()) {
            // 形态学以所选 ROI 为输入；结果另行新建，不覆盖输入对象。
            m_panel->SendAction("Edit", QJsonObject{{"roi", editRef}}, beginReady);
        } else {
            const auto input = m_panel->GetSession() ? m_panel->GetSession()->GetImageDescriptor()
                : std::optional<ImageDescriptor>{};
            if (!input) {
                if (!EndRoiOperation(operationSerial)) return;
                if (formSerial != m_roiFormSerial) return;
                SetStatus("请先载入当前体数据。", true);
                return;
            }
            // 集合运算只消费操作数；临时草稿用 1 mm 盒，避免全数据盒的预览开销。
            // name/group/description 必须是字符串：适配层的元信息解析不接受缺键。
            QJsonObject beginParams{{"shape", "Box"}, {"centerMM", RoiDataCenter(*input)},
                {"sizeMM", QJsonArray{1.0, 1.0, 1.0}}, {"name", QStringLiteral("区域")},
                {"group", ""}, {"description", ""}, {"outputMode", "CreateNew"}};
            m_panel->SendAction("Begin", beginParams, beginReady);
        }
    } catch (const std::exception& error) {
        if (!EndRoiOperation(operationSerial)) return;
        if (formSerial != m_roiFormSerial) return;
        SetStatus(QString::fromUtf8(error.what()), true);
    }
}
bool PrototypePage::EndRoiOperation(quint64 operationSerial)
{
    if (operationSerial != m_roiOperationSerial) return false;
    m_roiOperationPending = false;
    UpdateFooterState();
    return true;
}
void PrototypePage::CommitRoiOperation(const QString& nameBase, quint64 operationSerial,
    quint64 formSerial, const QString& outputMode, const QString& editRef)
{
    if (!m_panel) return;
    const bool isUpdateTarget = outputMode == QLatin1String("UpdateTarget");
    std::shared_ptr<RoiCreationAttempt> attempt;
    try {
        // 创建类生成方式（灰度选区/生长/自适应/暗裂纹）按当前模式按钮文案自动命名；
        // 集合/形态学等运算仍用原有派生名，避免把运算结果冒充创建模式产物。
        const auto family = OperationFamily();
        const bool creationMode = QStringList{QStringLiteral("threshold"), QStringLiteral("grow"),
            QStringLiteral("adaptive"), QStringLiteral("crack")}.contains(family);
        const auto currentName = RoiDraftNameText();
        const auto generated=NextRoiResultName(nameBase);
        auto commitName = generated;
        if (isUpdateTarget) {
            // 原地更新不是新建：不得用派生名/自动序号覆写目标名，也不得占用新建序号。
            // 名称优先级：用户显式编辑 > 目标 ROI 现名（editRef 精确修订、再按实体兜底，
            // 兼容同一实体已推进修订）> 非自动表单名 > 派生名兜底。
            const auto targetName = [&]() -> QString {
                if (editRef.isEmpty()) return {};
                DataRevisionRef target;
                try { target = GetRef(editRef); } catch (const std::exception&) { return {}; }
                const auto session = m_panel->GetSession();
                if (!session) return {};
                for (const auto& roi : session->GetRoiDescriptors(true))
                    if (GetRefText(roi.revision) == editRef)
                        return QString::fromStdString(roi.metadata.name);
                for (const auto& roi : session->GetRoiDescriptors(true))
                    if (roi.revision.entityId == target.entityId)
                        return QString::fromStdString(roi.metadata.name);
                return {};
            }();
            if (m_userEdited.contains(QStringLiteral("roi-name")) && !currentName.isEmpty())
                commitName = currentName;
            else if (!targetName.isEmpty())
                commitName = targetName;
            else if (!currentName.isEmpty() && !IsAutoRoiName(currentName))
                commitName = currentName;
        } else if (creationMode && !m_roiEditActive) {
            const bool explicitName = !IsAutoRoiName(currentName);
            if (explicitName) {
                // 用户显式命名优先：不得被派生名或自动名覆盖。
                commitName = currentName;
            } else {
                AssignRoiCreationName(CurrentRoiCreationModeLabel());
                if (m_roiCreationAttempt) {
                    commitName = m_roiCreationAttempt->name;
                    attempt = m_roiCreationAttempt;
                    m_roiCreationAttempt.reset();
                }
            }
        }
        // 结果名称按业务顺序编号；提交前写入保存表单，Commit 的元信息与输出方式取这里。
        m_panel->SetParameterPatch("SetDraft", QJsonObject{{"name", commitName},
            {"outputMode", isUpdateTarget ? QStringLiteral("UpdateTarget") : QStringLiteral("CreateNew")}});
        m_panel->SendAction("Commit", QJsonObject{}, [self = QPointer<PrototypePage>(this), commitName, generated, nameBase, attempt, formSerial, operationSerial, isUpdateTarget](const QString& status, const QJsonObject& result) {
            if (!self) return;
            const auto roi = result.value("roi").toString();
            const auto error = result.value("error").toInt();
            if (status != "Succeeded" && status != "SucceededWithDisplayFailure") {
                const bool currentAttempt = self->SettleRoiCreationName(attempt, formSerial, false, roi);
                std::cout << "ROI_OP_COMMIT_FAILED status=" << status.toStdString()
                          << " error=" << error << '\n';
                if (!self->EndRoiOperation(operationSerial)) return;
                if (!currentAttempt) return;
                const auto message = result.value("message").toString();
                self->SetStatus(message.isEmpty() ? RoiErrorText(error) : message, true);
                return;
            }
            // 原地更新不是本序号命名的新建结果，成功也不得推进新建自动编号。
            if(commitName==generated && !isUpdateTarget){
                auto& ordinal=self->m_roiResultOrdinals[nameBase];
                ordinal=std::max(ordinal,generated.mid(nameBase.size()).toInt());
            }
            const bool currentAttempt = self->SettleRoiCreationName(attempt, formSerial, true, roi);
            std::cout << "ROI_OP_COMMIT name=" << commitName.toStdString()
                      << " roi=" << roi.toStdString() << '\n';
            if (!self->EndRoiOperation(operationSerial)) return;
            if (!currentAttempt) return;
            self->ClearRoiPageDraftState();
            self->Refresh();
        });
    } catch (const std::exception& error) {
        const bool currentAttempt = SettleRoiCreationName(attempt, formSerial, false);
        if (!EndRoiOperation(operationSerial)) return;
        if (!currentAttempt) return;
        SetStatus(QString::fromUtf8(error.what()), true);
    }
}
void PrototypePage::SyncRoiExpression()
{
    if (m_spec.id != "roi") return;
    if (OperationFamily() != "set") return;
    const auto operation = m_values.value("roi-set-operation").toString("union");
    const auto text = operation == "intersection" ? QStringLiteral("A ∩ B")
        : operation == "difference" ? QStringLiteral("A − B") : QStringLiteral("A ∪ B");
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != "roi-expression" || !widgets.text) continue;
        const auto current = widgets.text->text().trimmed();
        // 用户手工改写后不再覆盖；留空或仍是上次自动文本时更新为当前运算。
        if (current.isEmpty() || current == m_roiExpressionAuto) {
            const QSignalBlocker blocker(widgets.text);
            widgets.text->setText(text);
            m_values.insert("roi-expression", text);
            m_roiExpressionAuto = text;
        }
        break;
    }
}
QString PrototypePage::NextRoiResultName(const QString& base)
{
    auto& maximum = m_roiResultOrdinals[base];
    const auto session = m_panel ? m_panel->GetSession() : std::shared_ptr<VtkAppHostSession>{};
    if (session) {
        const QRegularExpression pattern("^" + QRegularExpression::escape(base) + "([0-9]+)$");
        for (const auto& roi : session->GetRoiDescriptors(true)) {
            const auto match = pattern.match(QString::fromStdString(roi.metadata.name));
            if (match.hasMatch()) maximum = std::max(maximum, match.captured(1).toInt());
        }
    }
    return base + QString::number(maximum + 1);
}
bool PrototypePage::ValidateRoiRadius() const
{
    const auto shape = m_values.value(QStringLiteral("roi-shape")).toString();
    if (shape != QLatin1String("Sphere") && shape != QLatin1String("Cylinder")
        && shape != QLatin1String("Cone") && shape != QLatin1String("Brush"))
        return true;
    for (const auto& widgets : m_fields) {
        if (widgets.fieldId != QLatin1String("roi-radius") || !widgets.text) continue;
        const auto raw = widgets.text->text().trimmed();
        double value = 0.0;
        if (raw.isEmpty() || !ToNumber(raw, value) || !(value > 0.0)) {
            SetStatus(QStringLiteral("参数无效：半径 / mm 必须为有限正数。"), true);
            return false;
        }
        return true;
    }
    return true;
}
void PrototypePage::ClearRoiRadiusStatus()
{
    // 覆盖 positive 校验的“不能为空/必须为有限数字/必须大于 0”和本地“有限正数”文案。
    if (m_status && m_status->text().startsWith(QStringLiteral("参数无效：半径 / mm")))
        SetStatus(QString(), false);
}
void PrototypePage::ClearGuardStatus(const QString& guardText)
{
    // 只清除当前仍显示的同一条 guard 错误；合法输入后不等待 6 秒自动隐藏，
    // 也不误清其它字段/后端的合法错误提示。
    if (m_status && m_status->text() == guardText)
        SetStatus(QString(), false);
}
void PrototypePage::SetStatus(const QString& text, bool error) const
{
    if (!m_status) return;
    // 成功/进度/已接纳等状态不再常驻；错误与校验失败必须常驻到下一次提交、
    // 成功完成、切页/清除或切换数据源，不能 6 秒后自己消失。
    if (!error || text.isEmpty()) {
        m_status->clear();
        m_status->hide();
        m_status->setMinimumHeight(0);
        m_status->updateGeometry();
        if (m_footer && m_footer->layout()) m_footer->layout()->activate();
        if (m_footer && m_spec.footer.isEmpty()) m_footer->hide();
        const_cast<PrototypePage*>(this)->m_statusGeneration++;
        return;
    }
    m_status->setWordWrap(true);
    m_status->setText(text);
    m_status->setProperty("feedbackTone", "error");
    m_status->style()->unpolish(m_status);
    m_status->style()->polish(m_status);
    // 长中文引导自动换行时按内容撑开页脚；按钮在状态行之后，不能被裁剪或重叠。
    m_status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    m_status->setMinimumHeight(0);
    m_status->setMaximumHeight(QWIDGETSIZE_MAX);
    m_status->setVisible(true);
    // 无页脚按钮的页（报告）默认隐藏 footer；错误仍需可见。
    if (m_footer) m_footer->setVisible(true);
    // 文本更新后显式请求重排：只靠 setText 的隐式 updateGeometry 在
    // 堆叠页/窄栏里可能沿用单行高度，导致多行错误上下切边。
    m_status->updateGeometry();
    if (m_footer && m_footer->layout()) m_footer->layout()->activate();
    const_cast<PrototypePage*>(this)->updateGeometry();
    // 只让早先的成功提示定时器失效，不为错误态安排自动清除。
    const_cast<PrototypePage*>(this)->m_statusGeneration++;
}
void PrototypePage::ShowFeedback(const QString& text) const
{
    if (!m_status || text.isEmpty()) return;
    m_status->setWordWrap(true);
    m_status->setText(text);
    m_status->setProperty("feedbackTone", "success");
    m_status->style()->unpolish(m_status);
    m_status->style()->polish(m_status);
    m_status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    m_status->setVisible(true);
    if (m_footer) m_footer->setVisible(true);
    m_status->updateGeometry();
    if (m_footer && m_footer->layout()) m_footer->layout()->activate();
    const_cast<PrototypePage*>(this)->updateGeometry();
    const int generation = ++const_cast<PrototypePage*>(this)->m_statusGeneration;
    QTimer::singleShot(6000, const_cast<PrototypePage*>(this), [this, generation] {
        if (m_status && generation == m_statusGeneration) { m_status->clear(); m_status->hide(); }
    });
}
void PrototypePage::RestoreImportParameters(const QJsonObject& params)
{
    if (m_spec.id != "import") return;
    const QScopedValueRollback<bool> building(m_building, true);
    for (const auto& group : m_spec.groups) {
        for (const auto& field : group.fields) {
            if (field.bindAction != "Load") continue;
            const auto value = params.value(field.bindPath);
            if (value.isNull() || value.isUndefined()) continue;
            for (auto& widgets : m_fields) {
                if (widgets.fieldId != field.id) continue;
                SetFieldValue(field, widgets, value);
                m_values.insert(field.id, value);
                break;
            }
        }
    }
    UpdateFooterState();
}

void PrototypePage::ReloadFromPanel(bool preserveDraft)
{
    if (!m_panel || m_building) return;
    QHash<QString, QJsonObject> drafts;
    if (m_spec.id == "gap") {
        const auto start = m_panel->GetActionParameters("Start");
        m_gapThresholdMode = start["isoMode"].toString("DataRangeRatio");
        drafts.insert("Start", start);
    }
    // 自动默认阈值/均值：面板草稿与页面自动写入的完整值一致时保留自动文本，
    // 避免 5 位显示格式化把默认值量化后再提交。
    const auto keepAuto = [this](const QString& id, const QJsonValue& value) {
        if (!value.isDouble() || m_userEdited.contains(id) || m_dirtyFields.contains(id)) return false;
        QString autoText;
        if (id == QLatin1String("gap-ratio")) autoText = m_gapAutoRatioText;
        else if (id == QLatin1String("gap-absolute")) autoText = m_gapAutoAbsoluteText;
        else if (id == QLatin1String("gap-background")) autoText = m_gapAutoBackgroundText;
        else if (id == QLatin1String("gap-material")) autoText = m_gapAutoMaterialText;
        else return false;
        if (autoText.isEmpty()) return false;
        auto* widgets = FindFieldWidgets(id);
        if (!widgets || !widgets->text || widgets->text->text() != autoText) return false;
        bool ok = false;
        const double full = widgets->text->property("fullNumericValue").toDouble(&ok);
        return ok && std::isfinite(full) && value.toDouble() == full;
    };
    m_building = true;
    for (const auto& group : m_spec.groups) {
        for (const auto& field : group.fields) {
            if (field.bindAction.isEmpty() || field.bindPath.isEmpty()) continue;
            const auto bindAction = field.bindAction.section('|', 0, 0);
            if (!drafts.contains(bindAction))
                drafts.insert(bindAction, m_panel->GetActionParameters(bindAction));
            const auto value = GetPath(drafts.value(bindAction), field.bindPath);
            // 面板里的空值表示尚未设置：保留原型默认值，不把输入框清空。
            if (value.isUndefined() || value.isNull()) continue;
            // Host 草稿的轮廓是“环的数组”，页面只编辑第一环；回填前摊平为点坐标。
            auto fieldValue = value;
            if (m_spec.id == "roi" && field.bindKind == QLatin1String("contour")) {
                const auto rings = value.toArray();
                QJsonArray flat;
                if (!rings.isEmpty())
                    for (const auto& point : rings.at(0).toArray())
                        for (const auto& coordinate : point.toArray()) flat.append(coordinate);
                fieldValue = flat;
            }
            for (auto& widgets : m_fields) {
                if (widgets.fieldId != field.id) continue;
                const bool keepFocusedText = widgets.text && !widgets.text->isReadOnly()
                    && (widgets.text->hasFocus() || widgets.text->isModified());
                const bool keepFocusedMatrix = widgets.matrix && !widgets.matrixState
                    && !widgets.matrix->isReadOnly() && widgets.matrix->hasFocus();
                if (preserveDraft && (keepFocusedText || keepFocusedMatrix)) continue;
                if (m_spec.id == "gap" && bindAction == QLatin1String("Start")
                    && (field.bindPath == QLatin1String("dataRangeRatio")
                        || field.bindPath == QLatin1String("absoluteIsoValue")
                        || field.bindPath == QLatin1String("backgroundMean")
                        || field.bindPath == QLatin1String("materialMean"))
                    && keepAuto(field.id, value)) {
                    m_values.insert(field.id, value);
                    break;
                }
                // 仅三个表面 modes 字段在历史切回当前时绕过 isEnabled；其他 modes 不豁免。
                if (field.type == "modes"
                    && (field.id == QLatin1String("surface-source")
                        || field.id == QLatin1String("surface-components")
                        || field.id == QLatin1String("surface-roi-mode")))
                    SetModesValueIgnoringEnabled(field, widgets, value);
                else SetFieldValue(field, widgets, fieldValue);
                m_values.insert(field.id, fieldValue);
                break;
            }
        }
    }
    m_building = false;
    if (m_spec.id == "crop") RefreshCropRegion();
    UpdateDynamicRanges();
    UpdateConditions();
    UpdateFooterState();
    if (m_spec.id == "roi") RefreshRoundedGrid();
    // 孔隙阈值两字段共享同一值：草稿回填后按最后编辑源重算另一字段。
    if (m_spec.id == "gap") SyncGapThreshold(m_gapThresholdMode == "AbsoluteValue" ? "gap-absolute" : "gap-ratio", true);
}
void PrototypePage::SetLabelText(const QString& fieldId, const QString& text)
{
    for (auto& widgets : m_fields)
        if (widgets.fieldId == fieldId && widgets.label) {
            widgets.label->setText(text);
            // 长两行回执由异步完成回调写入，此时没有用户交互驱动重排。setText
            // 只更新 sizeHint 并投递 LayoutRequest；必须立即失效并重排行内与页面
            // 主体布局，保证真实窗口也自动撑开高度，不会按旧单行高度垂直居中裁切。
            widgets.label->updateGeometry();
            if (widgets.row) {
                if (auto* rowLayout = widgets.row->layout()) {
                    rowLayout->invalidate();
                    rowLayout->activate();
                }
                widgets.row->updateGeometry();
            }
            if (m_bodyLayout) m_bodyLayout->invalidate();
            if (m_body && m_body->layout()) m_body->layout()->activate();
            return;
        }
}
void PrototypePage::SetPanelFeedback(const QString& text, bool error)
{
    // 完成/进度回执不再写页脚；只有失败与校验错误短暂显示。
    if (error) SetStatus(text, true);
}
void PrototypePage::ScrollToField(const QString& fieldId)
{
    if (!m_scroll) return;
    for (const auto& widgets : m_fields) {
        if (widgets.fieldId != fieldId || !widgets.row) continue;
        // 记录调用顺序供受控回归核对；实际滚动仍由定时器在布局更新后完成。
        m_scrollHistory.append(fieldId);
        while (m_scrollHistory.size() > 32) m_scrollHistory.removeFirst();
        const auto apply = [this, row = widgets.row] {
            if (!m_scroll || !row) return;
            // 条件显隐刚改变行高与布局；先激活布局，再保证整行连同上/下边距可见。
            if (m_body && m_body->layout()) m_body->layout()->activate();
            m_scroll->ensureWidgetVisible(row, 0, 12);
            // ensureWidgetVisible 可能在隐藏横向滚动条上留下偏移；归零保证左标签不被裁。
            if (m_scroll->horizontalScrollBar())
                m_scroll->horizontalScrollBar()->setValue(0);
        };
        QTimer::singleShot(0, this, apply);
        QTimer::singleShot(30, this, apply);
        return;
    }
}
void PrototypePage::SetGroupExpanded(const QString& title, bool expanded)
{
    const auto container = m_groupByTitle.value(title);
    auto* toggle = container ? container->findChild<QToolButton*>("prototypeGroupToggle") : nullptr;
    if (!container) return;
    if (toggle) toggle->setChecked(expanded);
    if (m_body && m_body->layout()) m_body->layout()->activate();
}
bool PrototypePage::SetFieldText(const QString& fieldId, const QString& text)
{
    if (fieldId == QLatin1String("crop-region") && !text.isEmpty()) {
        const auto session = m_panel ? m_panel->GetSession() : nullptr;
        const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        if (!input) return false;
        try { (void)GetSelectedRoi(*session, text, input->dataRevision); }
        catch (const std::invalid_argument& error) {
            SetStatus(QString::fromUtf8(error.what()), true);
            return false;
        }
    }
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != fieldId) continue;
        m_userEdited.insert(fieldId);
        for (const auto& group : m_spec.groups)
            for (const auto& field : group.fields)
                if (field.id == fieldId && field.type == "seedrows") {
                    if (!SetSeedRows(fieldId, text)) return false;
                    // The batch fixture uses the same serialized rows as the form.
                    // An open ROI draft must receive those rows before draft-only save.
                    if (m_spec.id == "roi" && m_roiDraftOpen && field.bindAction == "SetDraft")
                        ApplyRoiDraftField(field);
                    return true;
                }
        if (!widgets.text && widgets.matrix) {
            // 矩阵字段是 QPlainTextEdit；证据钩子也必须能设置其文本。
            widgets.matrix->setPlainText(text);
            for (const auto& group : m_spec.groups) {
                for (const auto& field : group.fields) {
                    if (field.id != fieldId) continue;
                    m_values.insert(fieldId, FieldValue(field, widgets));
                    if(m_spec.id=="roi" && m_roiDraftOpen && field.bindAction=="SetDraft")ApplyRoiDraftField(field);
                    UpdateConditions();
                    UpdateFooterState();
                    return true;
                }
            }
            return true;
        }
        if (!widgets.text) continue;
        // 程序化写入等同用户输入：先清掉 Gap 均值的旧自动完整值/自动文本。
        if (fieldId == QLatin1String("gap-background") || fieldId == QLatin1String("gap-material"))
            ClearGapAutoMeanTracking(fieldId);
        // 保留 textChanged：滑杆投影、ISO 域外提示等可见状态与手工输入一致。
        for (const auto& group : m_spec.groups) {
            for (const auto& field : group.fields) {
                if (field.id != fieldId) continue;
                if (field.type == "reference") SetFieldValue(field, widgets, text);
                else widgets.text->setText(text);
                m_values.insert(fieldId, FieldValue(field, widgets));
                if (m_spec.id == "surface") SyncSurfaceParametersToPanel();
                // 程序化改数据源/测厚表面与交互提交同链：先把新选择写入 Start 草稿，
                // 再由壁厚阈值跟随。否则阈值自动写入触发的 DraftChanged/Reload 会用
                // Start 里的旧 source/mesh 把刚选字段回洗。
                if (m_spec.id == "wall"
                    && (fieldId == QLatin1String("wall-source") || fieldId == QLatin1String("wall-mesh"))) {
                    if (m_panel) {
                        try {
                            m_panel->SetParameterPatch(QStringLiteral("Start"),
                                {{field.bindPath, FieldValue(field, widgets)}});
                        } catch (const std::exception&) {
                        }
                    }
                    ApplyWallDefaultThreshold();
                }
                // 证据钩子与手工输入走同一换算：改比例/绝对值时同步另一种表示。
                if (m_spec.id == "gap" && (fieldId == "gap-ratio" || fieldId == "gap-absolute"))
                    SyncGapThreshold(fieldId);
                UpdateConditions();
                UpdateFooterState();
                // 证据钩子与手工输入一致：TIFF 模式下路径写入后立即扫描并填充尺寸。
                if (m_spec.id == "import" && fieldId == "import-file"
                    && m_values.value("import-mode").toString() == "TiffFolder" && !text.trimmed().isEmpty())
                    ApplyTiffSeriesSelection(text.trimmed());
                // 证据钩子只对“改值即提交”的字段走同一提交路径；普通字段等页脚主按钮。
                if(m_spec.id=="roi" && m_roiDraftOpen && field.bindAction=="SetDraft")ApplyRoiDraftField(field);
                else if (field.applyOnChange) ApplyField(field, true);
                return true;
            }
        }
    }
    return false;
}
bool PrototypePage::SetFieldChecked(const QString& fieldId, bool checked)
{
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != fieldId || !widgets.check) continue;
        widgets.check->setChecked(checked);
        return true;
    }
    return false;
}
bool PrototypePage::SetCheckSilently(const QString& fieldId, bool checked)
{
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != fieldId || !widgets.check) continue;
        // 宿主已执行显隐动作：这里只回显状态，不再次触发 onViewVisible/onContentVisible。
        const QSignalBlocker blocker(widgets.check);
        widgets.check->setChecked(checked);
        m_values.insert(fieldId, checked);
        return true;
    }
    return false;
}
bool PrototypePage::SetViewVisibleCheckSilently(const QString& viewId, bool checked)
{
    for (const auto& group : m_spec.groups)
        for (const auto& field : group.fields)
            if (field.bindKind == QLatin1String("viewVisible")
                && field.bindConstant.toString() == viewId)
                return SetCheckSilently(field.id, checked);
    return false;
}
QString PrototypePage::GetModesCheckedValue(const QString& fieldId) const
{
    for (const auto& widgets : m_fields) {
        if (widgets.fieldId != fieldId || !widgets.modes) continue;
        if (auto* button = widgets.modes->checkedButton())
            return button->property("fieldValue").toString();
        return {};
    }
    return {};
}
bool PrototypePage::SetSliceIndexValue(int axis, int index)
{
    if (axis < 0 || axis > 2 || !m_sliceAxes[axis].valid) return false;
    SetSliceIndex(axis, index);
    DispatchSlice(axis);
    return true;
}
void PrototypePage::SyncPartListValues()
{
    for (auto& widgets : m_fields) {
        for (const auto& group : m_spec.groups)
            for (const auto& field : group.fields) {
                if (field.id != widgets.fieldId || field.type != "multiparts") continue;
                m_values.insert(field.id, FieldValue(field, widgets));
            }
    }
    // 多选零件变化后旧候选不再对应当前参数。
    if (m_partPreviewReady) m_partPreviewReady = false;
    UpdateFooterState();
}
void PrototypePage::RefreshPartCatalog()
{
    if (!m_panel) return;
    const auto state = m_panel->GetObservedState();
    const auto parts = state["parts"].toArray();
    const std::array<QString, 6> signature{state["source"].toString(), state["setHigh"].toString(), state["setLow"].toString(),
        state["resultRevision"].toString(), state["catalogRevision"].toString(), QString::number(parts.size())};
    if (signature != m_partCatalogSignature) {
        m_partCatalogSignature = signature;
        m_partCatalogDirty = true;
    }
    if (!m_partCatalogDirty || !isVisible() || GetModesCheckedValue("part-tabs") != "edit") return;
    m_partCatalogDirty = false;

    constexpr int maxUiPartChoices = 200;
    struct Choice {
        QJsonObject binding;
        QString label;
        QString name;
        double volume;
        bool selected;
    };
    std::vector<Choice> choices;
    choices.reserve(parts.size());
    int selectedCount = 0;
    QJsonObject highlighted;
    for (const auto value : parts) {
        const auto part = value.toObject();
        choices.push_back({part["binding"].toObject(), part["labelId"].toString(), PartDisplayName(part),
            part["volumeMM3"].toDouble(), part["selected"].toBool()});
        if (choices.back().selected) {
            ++selectedCount;
            highlighted = choices.back().binding;
        }
    }
    if (parts.size() > maxUiPartChoices)
        std::stable_sort(choices.begin(), choices.end(),
            [](const Choice& a, const Choice& b) { return a.volume > b.volume; });

    for (auto& widgets : m_fields) {
        for (const auto& group : m_spec.groups) {
            for (const auto& field : group.fields) {
                if (field.id != widgets.fieldId || (field.type != "partselect" && field.type != "multiparts")) continue;
                const auto previous = widgets.combo ? widgets.combo->currentData().toJsonObject() : QJsonObject{};
                const auto preferred = previous.isEmpty() && selectedCount == 1 ? highlighted : previous;
                QSet<QString> checkedLabels;
                if (widgets.listBody) {
                    for (auto* check : widgets.listBody->findChildren<QCheckBox*>())
                        if (check->isChecked()) checkedLabels.insert(check->property("labelId").toString());
                }
                const auto retained = [&](const Choice& choice) {
                    return choice.selected || choice.binding == preferred || checkedLabels.contains(choice.label);
                };
                int remaining = std::max(0, maxUiPartChoices - static_cast<int>(
                    std::count_if(choices.begin(), choices.end(), retained)));
                std::vector<const Choice*> visible;
                for (const auto& choice : choices) {
                    if (retained(choice)) visible.push_back(&choice);
                    else if (remaining > 0) {
                        visible.push_back(&choice);
                        --remaining;
                    }
                }
                const auto hint = visible.size() < choices.size()
                    ? QString("按体积和当前选择显示 %1 / 共 %2 个零件（其余可在目录搜索选中）")
                        .arg(visible.size()).arg(choices.size()) : QString();
                if (widgets.combo) {
                    widgets.partChoiceHint->setText(hint);
                    widgets.partChoiceHint->setVisible(!hint.isEmpty());
                    const QSignalBlocker blocker(widgets.combo);
                    widgets.combo->clear();
                    widgets.combo->addItem("未选择", QVariant());
                    int restore = 0;
                    for (const auto* choice : visible) {
                        widgets.combo->addItem(choice->name, QVariant::fromValue(choice->binding));
                        if (choice->binding == preferred) restore = widgets.combo->count() - 1;
                    }
                    widgets.combo->setCurrentIndex(restore);
                } else if (widgets.listBody) {
                    auto* layout = qobject_cast<QVBoxLayout*>(widgets.listBody->layout());
                    while (auto* item = layout->takeAt(0)) {
                        delete item->widget();
                        delete item;
                    }
                    if (!hint.isEmpty() || parts.isEmpty()) {
                        auto* label = new QLabel(parts.isEmpty() ? "尚无零件" : hint, widgets.listBody);
                        label->setObjectName(field.id + (parts.isEmpty() ? "-empty" : "-limit"));
                        label->setWordWrap(true);
                        layout->addWidget(label);
                    }
                    for (const auto* choice : visible) {
                        auto* check = new QCheckBox(choice->name, widgets.listBody);
                        check->setObjectName(field.id + "-" + choice->label);
                        check->setProperty("labelId", choice->label);
                        check->setProperty("partBinding", QVariant::fromValue(choice->binding));
                        check->setChecked(checkedLabels.contains(choice->label));
                        layout->addWidget(check);
                        connect(check, &QCheckBox::toggled, this, [this] { SyncPartListValues(); });
                    }
                }
                m_values.insert(field.id, FieldValue(field, widgets));
            }
        }
    }
}
void PrototypePage::RefreshGapCatalog()
{
    if (!m_panel) return;
    const auto session = m_panel->GetSession();
    if (!session) return;
    // 正式孔隙结果目录的数据类型（与 GapHostFeature.cpp:39 的 gapResultSetType 一致）。
    const DataTypeId resultSetType{"org.mvvcvtk.gap-analysis.result-set", 1};
    const auto catalog = session->GetDataCatalog();
    if (!catalog) return;
    QList<QPair<QString, QString>> entries;
    QStringList signature;
    for (const auto& descriptor : catalog->data) {
        if (!(descriptor.type == resultSetType)) continue;
        const auto ref = GetRefText(descriptor.revision);
        // Host 目录只提供修订引用，没有可读名称；下拉显示目录类型名，不拼接序号与修订号。
        const auto display = QStringLiteral("孔隙结果");
        entries.append({ref, display});
        signature << ref << display;
    }
    if (signature.join('|') == m_gapCatalogSignature) return;
    m_gapCatalogSignature = signature.join('|');
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != "gap-result-dir" || !widgets.combo) continue;
        const auto previous = widgets.combo->currentData().toString();
        const QSignalBlocker blocker(widgets.combo);
        widgets.combo->clear();
        widgets.combo->addItem("当前结果", QString());
        int restore = entries.isEmpty() ? 0 : 1;
        int position = 1;
        for (const auto& entry : entries) {
            widgets.combo->addItem(entry.second, entry.first);
            widgets.combo->setItemData(position, entry.first, Qt::ToolTipRole);
            if (!previous.isEmpty() && entry.first == previous) restore = position;
            ++position;
        }
        widgets.combo->setCurrentIndex(restore);
        m_gapResultRef = widgets.combo->currentData().toString();
        m_values.insert("gap-result-dir", m_gapResultRef);
    }
}
void PrototypePage::SyncCropPreviewState(const QJsonObject& state)
{
    const auto displayProblem = state["previewDisplayProblem"].toString();
    if (m_cropWaitingForDisplay && m_cropEntered && isVisible() && displayProblem.isEmpty()) {
        m_cropWaitingForDisplay = false;
        ScheduleCropPreview();
    }
    // 显示条件已恢复：撤掉由它导致的旧报错，避免页脚长期占两行。
    if (displayProblem.isEmpty() && !m_cropDisplayProblem.isEmpty()) {
        if (m_status && m_status->text() == m_cropDisplayProblem) SetStatus(QString(), false);
        m_cropDisplayProblem.clear();
    }
    if (!m_cropDraft || m_cropDraft->generation != m_cropPreviewGeneration
        || m_cropPreviewing || m_cropDiscarding || m_cropConfirming
        || (m_cropAutoTimer && m_cropAutoTimer->isActive()) || state["isBusy"].toBool()
        || state["appliedHead"] != state["renderedHead"]
        || state["appliedPageDraftAnchor"].toString() != m_cropDraft->node) return;
    const auto operation = state["appliedOperation"].toObject();
    if (operation.isEmpty() || operation == m_cropGeometryReadback) return;

    QHash<QString, QJsonValue> values;
    const auto shape = operation["shape"].toString();
    if (shape == "Sphere" || shape == "Cylinder") {
        values.insert("crop-center", operation["center"]);
        values.insert("crop-radius", operation["radius"]);
        if (shape == "Cylinder") {
            values.insert("crop-height", operation["height"]);
            values.insert("crop-axis", operation["axis"]);
        }
    } else if (shape == "Box") {
        const auto matrix = operation["matrix"].toArray();
        if (matrix.size() != 16) return;
        QJsonArray center, size;
        double rotation[3][3]{};
        for (int column = 0; column < 3; ++column) {
            const auto half = std::hypot(matrix[column].toDouble(), matrix[4 + column].toDouble(),
                matrix[8 + column].toDouble());
            if (!std::isfinite(half) || half <= 0.0) return;
            center.append(matrix[4 * column + 3]);
            size.append(2.0 * half);
            for (int row = 0; row < 3; ++row) rotation[row][column] = matrix[4 * row + column].toDouble() / half;
        }
        const double y = std::asin(std::clamp(-rotation[2][0], -1.0, 1.0));
        const bool singular = std::abs(std::cos(y)) < 1e-9;
        const double degrees = 180.0 / std::acos(-1.0);
        const QJsonArray angles{singular ? 0.0 : std::atan2(rotation[2][1], rotation[2][2]) * degrees,
            y * degrees, (singular ? std::atan2(-rotation[0][1], rotation[1][1])
                                  : std::atan2(rotation[1][0], rotation[0][0])) * degrees};
        values = {{"crop-center", center}, {"crop-size", size}, {"crop-angles", angles}};
    } else {
        return;
    }
    for (const auto& group : m_spec.groups) {
        for (const auto& field : group.fields) {
            const auto it = values.constFind(field.id);
            if (it == values.constEnd()) continue;
            auto* widgets = FindFieldWidgets(field.id);
            if (!widgets || m_dirtyFields.contains(field.id)) continue;
            std::vector<std::unique_ptr<QSignalBlocker>> blockers;
            if (widgets->text) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets->text));
            for (auto* editor : widgets->vector) blockers.emplace_back(std::make_unique<QSignalBlocker>(editor));
            SetFieldValue(field, *widgets, *it);
            m_values.insert(field.id, *it);
            m_userEdited.insert(field.id);
        }
    }
    m_cropGeometryReadback = operation;
    RefreshCropGrid();
}

void PrototypePage::RefreshCropGrid()
{
    if (m_spec.id != "crop") return;
    struct Link {
        const char* fieldId;
        const char* key;
    };
    const Link links[] = {{"crop-center", "center"}, {"crop-size", "size"}, {"crop-angles", "angles"}};
    for (const auto& link : links) {
        auto* widgets = FindFieldWidgets(QString::fromLatin1(link.fieldId));
        if (!widgets) continue;
        for (int axis = 0; axis < 3 && axis < widgets->vector.size(); ++axis) {
            auto* cell = findChild<QLineEdit*>(
                QStringLiteral("crop-grid-%1-%2").arg(QString::fromLatin1(link.key)).arg(axis));
            if (!cell || (cell->hasFocus() && cell->text() != cell->property("cropSyncedText").toString())) continue;
            const QSignalBlocker blocker(cell);
            cell->setText(widgets->vector.at(axis)->text());
            cell->setProperty("cropSyncedText", cell->text());
        }
    }
}
void PrototypePage::RefreshRoundedGrid()
{
    if (m_spec.id != "roi") return;
    auto* sizeWidgets = FindFieldWidgets(QStringLiteral("roi-rounded-size"));
    if (sizeWidgets) {
        for (int index = 0; index < 2 && index < sizeWidgets->vector.size(); ++index) {
            auto* source = sizeWidgets->vector.at(index);
            auto* edit = findChild<QLineEdit*>(
                QStringLiteral("roi-rounded-grid-%1").arg(index));
            if (!source || !edit || edit->hasFocus()) continue;
            const QSignalBlocker blocker(edit);
            edit->setText(source->text());
            edit->setToolTip(source->text());
        }
    }
    auto* radiusWidgets = FindFieldWidgets(QStringLiteral("roi-corner-radius"));
    auto* radiusEdit = findChild<QLineEdit*>(QStringLiteral("roi-rounded-grid-radius"));
    if (radiusWidgets && radiusWidgets->text && radiusEdit && !radiusEdit->hasFocus()) {
        const QSignalBlocker blocker(radiusEdit);
        radiusEdit->setText(radiusWidgets->text->text());
        radiusEdit->setToolTip(radiusWidgets->text->text());
    }
}
void PrototypePage::RefreshCropProjection()
{
    if (m_spec.id != "crop" || !m_panel) return;
    const auto observed = m_panel->GetObservedState();
    const auto nodes = observed.value("nodes").toArray();
    const auto results = observed.value("results").toArray();
    const auto appliedHead = observed.value("appliedHead").toString();
    const auto output = observed.value("output").toString();
    const auto viewedOutput = observed.value("viewedOutput").toString();
    const auto inputRef = observed.value("source").toString();
    const auto inputTitle = observed.value("inputSourceTitle").toString();
    const auto session = m_panel->GetSession();
    const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    const auto datasetId = input ? QString::fromStdString(input->metadata.identity.datasetId) : QString();
    std::vector<QString> signature{appliedHead, output, viewedOutput, inputRef,
        observed.value("documentId").toString(), observed.value("inputSourceOutput").toString(),
        observed.value("cropBaseNode").toString(), observed.value("cropBaseDocument").toString(),
        observed.value("rootNodeId").toString(),
        inputTitle, input ? GetRefText(input->dataRevision) : QString(), datasetId};
    for (const auto& value : nodes)
        signature.push_back("n" + value.toObject().value("nodeId").toString());
    for (const auto& value : results)
        signature.push_back("r" + value.toObject().value("output").toString());
    if (signature == m_cropProjectionSignature) return;
    m_cropProjectionSignature = std::move(signature);
    // 裁切结果不显示修订哈希或内部节点号：直接用结果账本的可读标题定位。
    const auto outputLabelFor = [&results](const QString& ref) -> QString {
        if (ref.isEmpty()) return QStringLiteral("—");
        for (const auto& value : results) {
            const auto result = value.toObject();
            if (result.value("output").toString() != ref) continue;
            const auto title = result.value("title").toString();
            return title.isEmpty() ? QStringLiteral("裁切结果") : title;
        }
        return QStringLiteral("裁切结果");
    };

    if (m_selectionSummary && !m_cropSelectionFromContext) {
        // 唯一场景树上下文未提供选中时的只读回退；提供后由 SetCropSelection 保持。
        QString text = QStringLiteral("当前选中：—");
        if (!viewedOutput.isEmpty())
            text = QStringLiteral("当前选中：%1").arg(outputLabelFor(viewedOutput));
        else if (!appliedHead.isEmpty() && appliedHead != QLatin1String("0"))
            text = QStringLiteral("当前选中：当前裁切预览");
        else if (!output.isEmpty())
            text = QStringLiteral("当前选中：%1").arg(outputLabelFor(output));
        m_selectionSummary->setText(text);
    }
    if (m_cropInputSelector) {
        // 选项顺序：原始体数据 → 各裁切预览节点 → 各已裁切结果；名称与对象树一致，
        // 不拼接内部节点号/修订哈希。节点序号只统计尚未发布的预览节点。
        QStringList values, labels;
        values << QString(); labels << QStringLiteral("原始体数据");
        QSet<QString> publishedNodes;
        for (const auto& value : results)
            publishedNodes.insert(value.toObject().value("node").toString());
        int previewOrdinal = 0;
        for (const auto& value : nodes) {
            const auto node = value.toObject();
            const auto nodeId = node.value("nodeId").toString();
            if (nodeId.isEmpty() || node.value("parentNodeId").toString() == QLatin1String("0")) continue;
            if (publishedNodes.contains(nodeId)) continue;
            values << QStringLiteral("node:") + nodeId;
            labels << QStringLiteral("裁切预览 %1").arg(++previewOrdinal);
        }
        for (const auto& value : observed.value("catalogResults").toArray()) {
            const auto result = value.toObject();
            const auto output = result.value("output").toString();
            if (output.isEmpty()) continue;
            // 只有当前文档的几何裁切结果能被 SetInputSource 接受；ROI 模式结果与
            // 其他文档的结果走对象树“设为当前输入”，放进下拉只会保证被拒绝。
            if (!result.value("canSetInputSource").toBool()) continue;
            values << QStringLiteral("result:") + output;
            labels << result.value("title").toString(output);
        }
        const auto inputSourceOutput = observed.value("inputSourceOutput").toString();
        const auto baseNode = observed.value("cropBaseNode").toString();
        const auto rootNode = observed.value("rootNodeId").toString();
        QString current;
        // 显式预览节点基底优先于已发布结果绑定：页面追加与选择器显示同一基准。
        const bool hasBaseNode = !baseNode.isEmpty() && baseNode != QLatin1String("0")
            && baseNode != rootNode;
        if (hasBaseNode) current = QStringLiteral("node:") + baseNode;
        else if (!inputSourceOutput.isEmpty()) current = QStringLiteral("result:") + inputSourceOutput;
        const auto found = values.indexOf(current);
        const int index = found >= 0 ? found : 0;
        m_cropInputValues = values;
        const QSignalBlocker blocker(m_cropInputSelector);
        if (m_cropInputSelector->count() != labels.size()) {
            m_cropInputSelector->clear();
            m_cropInputSelector->addItems(labels);
        } else {
            for (int item = 0; item < labels.size(); ++item)
                m_cropInputSelector->setItemText(item, labels.at(item));
        }
        m_cropInputSelector->setCurrentIndex(index);
        if (m_cropInputChip) {
            const bool nodeBase = current.startsWith(QLatin1String("node:"));
            // chip 文本继续按当前输入回读（既有探针依赖），但界面只显示一个控件：
            // 有输入时用下拉选择器，无输入时只显示“无输入”徽标。
            m_cropInputChip->setText(!input ? QStringLiteral("无输入")
                : nodeBase ? labels.value(index)
                : !inputTitle.isEmpty() ? inputTitle
                : datasetId.isEmpty() ? QStringLiteral("当前输入") : datasetId);
            m_cropInputChip->setVisible(false);
        }
        m_cropInputSelector->setVisible(true);
        m_cropInputSelector->setEnabled(input.has_value());
    } else if (m_cropInputChip) {
        m_cropInputChip->setText(!input ? QStringLiteral("无输入")
            : !inputTitle.isEmpty() ? inputTitle
            : datasetId.isEmpty() ? QStringLiteral("当前输入") : datasetId);
    }
    const auto clearRows = [](QVBoxLayout* layout) {
        if (!layout) return;
        while (auto* item = layout->takeAt(0)) {
            if (auto* widget = item->widget()) widget->deleteLater();
            delete item;
        }
    };
    const auto addEmpty = [](QVBoxLayout* layout, const QString& text) {
        if (!layout || !layout->parentWidget()) return;
        auto* empty = new QLabel(text, layout->parentWidget());
        empty->setProperty("mutedText", true);
        layout->addWidget(empty);
    };
    QSet<QString> published;
    for (const auto& value : results)
        published.insert(value.toObject().value("node").toString());
    if (m_cropPreviewRows) {
        clearRows(m_cropPreviewRows);
        int count = 0;
        for (const auto& value : nodes) {
            const auto node = value.toObject();
            const auto nodeId = node.value("nodeId").toString();
            if (nodeId.isEmpty() || nodeId == QLatin1String("0") || published.contains(nodeId)) continue;
            auto* row = new QWidget(m_cropPreviewRows->parentWidget());
            row->setProperty("cropCardRow", true);
            auto* line = new QHBoxLayout(row);
            line->setContentsMargins(0, 0, 0, 0);
            line->setSpacing(6);
            auto* name = new QLabel(QStringLiteral("裁切预览 %1").arg(nodeId), row);
            auto* state = new QLabel(nodeId == appliedHead ? QStringLiteral("当前")
                : QStringLiteral("未确认"), row);
            state->setProperty("readonlyState", true);
            line->addWidget(name, 1);
            line->addWidget(state, 0);
            m_cropPreviewRows->addWidget(row);
            ++count;
        }
        if (count == 0) addEmpty(m_cropPreviewRows, QStringLiteral("尚无预览"));
        if (m_cropPreviewCount) m_cropPreviewCount->setText(QString::number(count));
    }
    if (m_cropResultRows) {
        clearRows(m_cropResultRows);
        int count = 0;
        for (const auto& value : results) {
            const auto result = value.toObject();
            auto* row = new QWidget(m_cropResultRows->parentWidget());
            row->setProperty("cropCardRow", true);
            auto* line = new QHBoxLayout(row);
            line->setContentsMargins(0, 0, 0, 0);
            line->setSpacing(6);
            auto* name = new QLabel(QStringLiteral("裁切结果 · 节点 %1")
                .arg(result.value("node").toString()), row);
            const auto resultOutput = result.value("output").toString();
            auto* state = new QLabel(resultOutput == viewedOutput ? QStringLiteral("查看中")
                : QStringLiteral("已生成"), row);
            state->setProperty("readonlyState", true);
            line->addWidget(name, 1);
            line->addWidget(state, 0);
            m_cropResultRows->addWidget(row);
            ++count;
        }
        if (count == 0) addEmpty(m_cropResultRows, QStringLiteral("尚无结果"));
        if (m_cropResultCount) m_cropResultCount->setText(QString::number(count));
    }
    const auto outputRef = !viewedOutput.isEmpty() ? viewedOutput : output;
    if (m_cropOutputValue)
        m_cropOutputValue->setText(outputLabelFor(outputRef));
    bool descriptorFound = false;
    if (!outputRef.isEmpty()) {
        try {
            if (const auto session = m_panel->GetSession())
                if (const auto descriptor = session->GetImageDescriptor(GetRef(outputRef))) {
                    QStringList extents;
                    qulonglong voxels = 1;
                    for (int axis = 0; axis < 3; ++axis) {
                        const double extent = std::max(0.0,
                            (descriptor->dims[axis] - 1) * descriptor->spacing[axis]);
                        extents << FormatFieldNumber(extent, false);
                        voxels *= static_cast<qulonglong>(descriptor->dims[axis]);
                    }
                    if (m_cropResultSizeValue)
                        m_cropResultSizeValue->setText(extents.join(QStringLiteral(" × ")));
                    if (m_cropVoxelCountValue) m_cropVoxelCountValue->setText(QString::number(voxels));
                    descriptorFound = true;
                }
        } catch (const std::exception&) {
            // observed/catalog 中的引用格式异常时保持“—”，不因只读投影打断页面。
        }
    }
    if (!descriptorFound) {
        if (m_cropResultSizeValue) m_cropResultSizeValue->setText(QStringLiteral("—"));
        if (m_cropVoxelCountValue) m_cropVoxelCountValue->setText(QStringLiteral("—"));
    }
}
void PrototypePage::OnCropInputSourceActivated(int index)
{
    // 上一动作的完成回调通过队列投递；若它已终态，不阻塞新的选择，
    // 否则连续切换会被静默丢弃（队列回调稍后只会再置一次 false）。
    if (m_cropInputSyncing) {
        if (m_panel && m_panel->GetHasPending()) return;
        m_cropInputSyncing = false;
    }
    if (m_spec.id != "crop" || !m_panel) return;
    if (index < 0 || index >= m_cropInputValues.size()) return;
    const auto value = m_cropInputValues.at(index);
    m_panel->Observe();
    const auto observed = m_panel->GetObservedState();
    const auto document = observed.value("documentId").toString();
    QString action;
    QJsonObject params;
    if (value.isEmpty()) {
        // 原始体数据：回到文档原始输入，后续几何追加从 Root 继续。
        action = QStringLiteral("ResetInputSource");
        params["documentId"] = document;
    } else if (value.startsWith(QLatin1String("node:"))) {
        // 预览节点：切换当前预览节点并把它设为后续追加基底。
        action = QStringLiteral("Node");
        params["nodeId"] = value.mid(5);
    } else if (value.startsWith(QLatin1String("result:"))) {
        // 已裁切结果：绑定其输出修订作为裁切输入源。
        action = QStringLiteral("SetInputSource");
        params["documentId"] = document;
        params["revision"] = value.mid(7);
    } else {
        return;
    }
    m_cropInputSyncing = true;
    const QPointer<PrototypePage> page(this);
    try {
        m_panel->SendAction(action, params, [page](const QString& status, const QJsonObject& result) {
            if (!page) return;
            page->m_cropInputSyncing = false;
            if (page->m_panel) { page->m_panel->Observe(false); page->Refresh(); }
            if (status != "Succeeded" && status != "SucceededWithDisplayFailure") {
                const auto message = result.value("message").toString();
                page->SetStatus(message.isEmpty() ? QStringLiteral("切换裁切输入源失败") : message, true);
            }
        });
    } catch (const std::exception& error) {
        m_cropInputSyncing = false;
        SetStatus(QString::fromUtf8(error.what()), true);
    }
}
void PrototypePage::UpdateGapPager()
{
    const qulonglong pageSize = 128;
    const qulonglong pages = m_gapPageTotal == 0 ? 0 : (m_gapPageTotal + pageSize - 1) / pageSize;
    const qulonglong current = pages == 0 ? 0 : static_cast<qulonglong>(m_gapPageOffset) / pageSize + 1;
    for (auto& widgets : m_fields) {
        if (widgets.fieldId == "gap-page-label" && widgets.label)
            widgets.label->setText(QString("第 %1 / %2 页").arg(current).arg(pages));
        else if (widgets.fieldId == "gap-result-count" && widgets.label)
            widgets.label->setText(QString("%1 个对象").arg(m_gapPageTotal));
        else if (widgets.fieldId == "gap-prev-page" && widgets.button)
            widgets.button->setEnabled(m_gapPageOffset > 0);
        else if (widgets.fieldId == "gap-next-page" && widgets.button)
            widgets.button->setEnabled(pages > 0
                && static_cast<qulonglong>(m_gapPageOffset) + pageSize < m_gapPageTotal);
    }
}
void PrototypePage::RefreshGapDefects(int offset)
{
    if (!m_panel) return;
    QJsonObject params{{"pageOffset", QString::number(offset)}, {"result", m_gapResultRef}};
    m_gapPageOffset = offset;
    try {
        m_panel->SendAction("Defects", params, [this](const QString& status, const QJsonObject& result) {
            const auto page = result["page"].toObject();
            if (status != "Observed") {
                const auto message = result.value("message").toString();
                SetStatus(message.isEmpty() ? QStringLiteral("孔隙目录读取失败") : message, true);
                return;
            }
            m_gapPageTotal = page["total"].toString().toULongLong();
            m_gapPageOffset = page["offset"].toString().toInt();
            UpdateGapPager();
        });
    } catch (const std::exception& error) {
        SetStatus(QString::fromUtf8(error.what()), true);
        return;
    }
    UpdateGapPager();
}
void PrototypePage::ApplyPartAutoIsoThreshold()
{
    if (m_building || m_spec.id != "part" || !m_panel) return;
    // 用户一旦编辑（textEdited/SetFieldText）永久停写；dirty 检查覆盖未失焦输入。
    if (m_userEdited.contains(QStringLiteral("part-threshold"))
        || m_dirtyFields.contains(QStringLiteral("part-threshold")))
        return;
    auto* widgets = FindFieldWidgets(QStringLiteral("part-threshold"));
    if (!widgets || !widgets->text) return;
    const auto current = widgets->text->text().trimmed();
    // 只接管空字段或仍由本 helper 写入的文本；其它非空文本视为用户/宿主值。
    if (!current.isEmpty() && current != m_partAutoIsoText) return;
    const auto session = m_panel->GetSession();
    if (!session) return;
    const auto view = session->GetRenderViewState({"primary-3d"});
    if (!view || !view->autoIsoThreshold) return;
    const double value = *view->autoIsoThreshold;
    if (!std::isfinite(value) || !(value > 0.0)) return;
    const QSignalBlocker blocker(widgets->text);
    const auto display = FormatFieldNumber(value, false);
    widgets->text->setText(display);
    // 显示保持 5 位；提交走 FieldValue 的完整 double，不做显示值量化。
    widgets->text->setProperty("fullNumericValue", value);
    m_values.insert(QStringLiteral("part-threshold"), value);
    m_partAutoIsoText = display;
}
void PrototypePage::ApplyWallDefaultThreshold()
{
    if (m_building || m_spec.id != "wall" || !m_panel) return;
    // 用户一旦编辑/未失焦输入就永久停写；自动值只接管空字段或本 helper 上次写入的文本。
    if (m_userEdited.contains(QStringLiteral("wall-threshold"))
        || m_dirtyFields.contains(QStringLiteral("wall-threshold")))
        return;
    auto* widgets = FindFieldWidgets(QStringLiteral("wall-threshold"));
    if (!widgets || !widgets->text || widgets->text->hasFocus()) return;
    const auto current = widgets->text->text().trimmed();
    if (!current.isEmpty() && current != m_wallAutoThresholdText) return;
    auto& workflow = m_panel->GetContext().workflow;
    const auto session = m_panel->GetSession();
    if (!session) return;
    // 所选灰度数据（"current" 即当前输入）；阈值默认值始终跟随该体数据。
    const auto sourceText = m_values.value("wall-source").toString();
    auto image = session->GetImageDescriptor();
    if (!sourceText.isEmpty() && sourceText != QStringLiteral("current") && workflow.getImageInput) {
        try { image = workflow.getImageInput(GetRef(sourceText)); }
        catch (const std::exception&) { image.reset(); }
    }
    if (!image) return;
    std::optional<double> value;
    // 与 WallTest 的 Start 默认一致：只有所选测厚表面是同源测量表面时，
    // 才采用表面阈值；显式选了其它网格或跨源时回退输入灰度中值。
    QString meshRef = m_values.value(QStringLiteral("wall-mesh")).toString();
    if (auto* meshWidgets = FindFieldWidgets(QStringLiteral("wall-mesh"));
        meshWidgets && meshWidgets->text) {
        const auto widgetRef = meshWidgets->text->property("refId").toString();
        if (!widgetRef.isEmpty()) meshRef = widgetRef;
    }
    // 显式网格（含历史表面）按 (mesh, 当前体数据) 查表；"surface"/空走当前有效表面。
    const bool explicitMesh = !meshRef.isEmpty() && meshRef != QStringLiteral("surface");
    std::optional<DataRevisionRef> meshRevision;
    if (explicitMesh) {
        try { meshRevision = GetRef(meshRef); }
        catch (const std::exception&) { meshRevision.reset(); }
    }
    const auto surface = workflow.GetMeasurementSurface(meshRevision, image->dataRevision);
    if (surface && surface->threshold && std::isfinite(*surface->threshold)
        && surface->source == image->dataRevision
        && (!explicitMesh || (meshRevision && surface->mesh == *meshRevision)))
        value = *surface->threshold;
    if (!value) {
        try { value = GetScalarMidpoint(*image); }
        catch (const std::exception&) { return; }
    }
    if (!value || !std::isfinite(*value)) return;
    const QSignalBlocker blocker(widgets->text);
    const auto display = FormatFieldNumber(*value, false);
    widgets->text->setText(display);
    // 显示保持 5 位；提交走 FieldValue 的完整 double，不做显示值量化。
    widgets->text->setProperty("fullNumericValue", *value);
    m_values.insert(QStringLiteral("wall-threshold"), *value);
    m_wallAutoThresholdText = display;
    // 自动默认值同时写入面板草稿和底部直方图红线：只改值，不标记用户编辑；
    // 用户手改或拖动标线后由文本/自动记录守卫保留其值。草稿里另有无效数字时不打断页面刷新。
    try {
        if (m_panel->GetParameterEditor(QStringLiteral("Start"))) {
            const auto applied = m_panel->GetActionParameters(QStringLiteral("Start"))
                .value(QStringLiteral("materialThreshold"));
            if (!applied.isDouble() || applied.toDouble() != *value)
                m_panel->SetParameterPatch(QStringLiteral("Start"),
                    {{QStringLiteral("materialThreshold"), *value}});
        }
    } catch (const std::exception&) {
    }
    if (auto* statistics = m_panel->GetGrayStatisticsWidget())
        statistics->UpdateMarkerValue(QStringLiteral("materialThreshold"), *value);
}
void PrototypePage::ResetRoiCreationDefaults()
{
    if (!m_panel || m_spec.id != "roi") return;
    const auto session = m_panel->GetSession();
    const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    // 与 RefreshDataDefaults 相同的默认赋值机制：只写当前未被用户编辑的字段，
    // 阻断控件信号，不产生虚假的 m_userEdited/m_dirtyFields 标记。
    const auto setDefault = [this](const QString& id, const QJsonValue& value) {
        if (m_userEdited.contains(id)) return;
        for (const auto& group : m_spec.groups)
            for (const auto& field : group.fields) {
                if (field.id != id) continue;
                for (auto& widgets : m_fields) {
                    if (widgets.fieldId != id) continue;
                    std::vector<std::unique_ptr<QSignalBlocker>> blockers;
                    if (widgets.text) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets.text));
                    if (widgets.matrix) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets.matrix));
                    for (auto* edit : widgets.vector) blockers.emplace_back(std::make_unique<QSignalBlocker>(edit));
                    if (field.type == "seedrows") SetSeedRows(id, value.toString());
                    else SetFieldValue(field, widgets, value);
                    m_values.insert(id, FieldValue(field, widgets));
                    return;
                }
            }
    };
    // 方向/法向/轮廓即使没有有效数据描述也必须给出确定的中性值。
    setDefault("roi-axis", QJsonArray{0.0, 0.0, 1.0});
    setDefault("roi-normal", QJsonArray{0.0, 0.0, 1.0});
    setDefault("roi-contour", QString());
    if (input) {
        std::array<double, 3> extent{};
        for (int axis = 0; axis < 3; ++axis)
            extent[axis] = std::max(input->spacing[axis], (input->dims[axis] - 1) * input->spacing[axis]);
        const double span = *std::min_element(extent.begin(), extent.end());
        const double voxel = *std::max_element(input->spacing.begin(), input->spacing.end());
        const auto center = RoiDataCenter(*input);
        setDefault("roi-center", center);
        setDefault("roi-size", QJsonArray{extent[0] / 3, extent[1] / 3, extent[2] / 3});
        setDefault("roi-radius", span / 8);
        setDefault("roi-height", extent[2] / 4);
        setDefault("roi-brush-radius", std::min(4 * voxel, span / 2));
        setDefault("roi-rounded-size", QJsonArray{span / 3, span / 3});
        setDefault("roi-corner-radius", std::min(voxel, span / 6));
        setDefault("roi-depth", QJsonArray{-voxel / 2, voxel / 2});
        QJsonArray plane;
        for (int row = 0; row < 3; ++row) {
            for (int axis = 0; axis < 3; ++axis) plane.append(input->direction[row * 3 + axis]);
            plane.append(center[row]);
        }
        plane.append(0); plane.append(0); plane.append(0); plane.append(1);
        setDefault("roi-plane-to-source", plane);
    }
    // 可见复合控件（尺寸 X/Y + 圆角半径）跟随规范字段刷新。
    RefreshRoundedGrid();
}
void PrototypePage::RefreshDataDefaults()
{
    if (!m_panel) return;
    const auto session = m_panel->GetSession();
    const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    if (!input) {
        m_dataDefaultsSignature.clear();
        m_dataDefaultsRevision.clear();
        if (m_spec.id == "crop") ResetCropTracking();
        // 无输入时旧源的自动均值不再有效。
        if (m_spec.id == "gap") ResetGapAutoMeanTracking();
        return;
    }
    QString signature = GetRefText(input->dataRevision);
    for (int axis = 0; axis < 3; ++axis)
        signature += QString("|%1,%2,%3").arg(input->dims[axis])
            .arg(input->spacing[axis], 0, 'g', 17).arg(input->origin[axis], 0, 'g', 17);
    for (double value : input->direction) signature += "|" + QString::number(value, 'g', 17);
    // 环中心的截面随网格轴改变；已手工输入的 U/V 仍保留。
    if (m_spec.id == "artifact") signature += "|" + m_values.value("artifact-axis").toString();
    if (signature == m_dataDefaultsSignature) return;
    // 真实换源（而非 artifact-axis 等同源签名变化）后旧源的错误横幅不得残留：
    // SetStatus 契约声明错误常驻到“切换数据源”，这里补上该出口；
    // 同源刷新、成功/进度提示与其它来源的提示保持不变。
    const auto revision = GetRefText(input->dataRevision);
    if (!m_dataDefaultsRevision.isEmpty() && m_dataDefaultsRevision != revision
        && m_status && m_status->property("feedbackTone").toString() == QStringLiteral("error"))
        SetStatus(QString(), false);
    m_dataDefaultsRevision = revision;
    // 非首次换源：裁切物理几何属于源体，不得把旧源的控件位置/尺寸继承到新源。
    // 旧源手工值仍留在 m_userEdited 时，下面的 setDefault 会跳过新源中心与包围盒，
    // 使 KeepInside 平面落在新源有效体素之外；这里只清物理几何，不碰方向/角度。
    if (m_spec.id == "crop" && !m_dataDefaultsSignature.isEmpty()) {
        for (const auto* field : {"crop-center", "crop-size", "crop-radius", "crop-height"}) {
            const QString id = QString::fromLatin1(field);
            m_userEdited.remove(id);
            m_dirtyFields.remove(id);
        }
    }
    m_dataDefaultsSignature = signature;
    // 换源/换数据：裁切文档随源重建，本轮预览跟踪失效；确认结果属于旧源，不再作为增量基线。
    if (m_spec.id == "crop") ResetCropTracking();
    // 数据签名变化：part-threshold 若仍是上次自动 ISO 文本且用户未编辑，清空等待新自动值；
    // 用户手写值/未提交 dirty 保留，只重置自动记录。
    if (m_spec.id == "part") {
        if (!m_userEdited.contains(QStringLiteral("part-threshold"))
            && !m_dirtyFields.contains(QStringLiteral("part-threshold"))
            && !m_partAutoIsoText.isEmpty()) {
            auto* widgets = FindFieldWidgets(QStringLiteral("part-threshold"));
            if (widgets && widgets->text && widgets->text->text() == m_partAutoIsoText) {
                const QSignalBlocker blocker(widgets->text);
                widgets->text->clear();
                widgets->text->setProperty("fullNumericValue", QVariant());
                m_values.remove(QStringLiteral("part-threshold"));
            }
        }
        m_partAutoIsoText.clear();
    }
    // 换源：wall-threshold 若仍是自动写入文本且用户未编辑，清空等待按新源重算；
    // 用户手写值/未提交 dirty 保留，只重置自动记录。
    if (m_spec.id == "wall") {
        if (!m_userEdited.contains(QStringLiteral("wall-threshold"))
            && !m_dirtyFields.contains(QStringLiteral("wall-threshold"))
            && !m_wallAutoThresholdText.isEmpty()) {
            auto* widgets = FindFieldWidgets(QStringLiteral("wall-threshold"));
            if (widgets && widgets->text && widgets->text->text() == m_wallAutoThresholdText) {
                const QSignalBlocker blocker(widgets->text);
                widgets->text->clear();
                widgets->text->setProperty("fullNumericValue", QVariant());
                m_values.remove(QStringLiteral("wall-threshold"));
            }
        }
        m_wallAutoThresholdText.clear();
    }
    // 换源：旧 Gap 自动均值/完整值不得跨源复用；用户手写值保留。
    if (m_spec.id == "gap") ResetGapAutoMeanTracking();

    std::array<double, 3> extent{};
    for (int axis = 0; axis < 3; ++axis)
        extent[axis] = std::max(input->spacing[axis], (input->dims[axis] - 1) * input->spacing[axis]);
    const double span = *std::min_element(extent.begin(), extent.end());
    const double voxel = *std::max_element(input->spacing.begin(), input->spacing.end());
    const auto center = RoiDataCenter(*input);
    const auto setDefault = [this](const QString& id, const QJsonValue& value) {
        if (m_userEdited.contains(id)) return;
        for (const auto& group : m_spec.groups)
            for (const auto& field : group.fields) {
                if (field.id != id) continue;
                for (auto& widgets : m_fields) {
                    if (widgets.fieldId != id) continue;
                    // 只阻断本次物理默认值写入；其他页面回填仍走既有投影逻辑。
                    std::vector<std::unique_ptr<QSignalBlocker>> blockers;
                    if (widgets.text) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets.text));
                    if (widgets.matrix) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets.matrix));
                    for (auto* edit : widgets.vector) blockers.emplace_back(std::make_unique<QSignalBlocker>(edit));
                    if (field.type == "seedrows") SetSeedRows(id, value.toString());
                    else SetFieldValue(field, widgets, value);
                    m_values.insert(id, FieldValue(field, widgets));
                    return;
                }
            }
    };
    // ROI 创建几何/朝向统一由 ResetRoiCreationDefaults 赋值，创建与复位只有一份逻辑。
    ResetRoiCreationDefaults();
    setDefault("roi-refine-search", 2 * voxel);
    setDefault("roi-morph-radius", 2 * voxel);
    setDefault("roi-grow-max-radius", span / 2);
    const auto seedMM = QString("%1,%2,%3").arg(center[0].toDouble(), 0, 'g', 12)
        .arg(center[1].toDouble(), 0, 'g', 12).arg(center[2].toDouble(), 0, 'g', 12);
    setDefault("roi-grow-seeds", seedMM);
    setDefault("roi-crack-seeds", seedMM);
    // 局部半径的契约单位为体素，默认一体素；不改变单位选择器。
    setDefault("roi-grow-local-radius", 1);
    setDefault("roi-grow-slice", QJsonArray{2, (input->dims[2] - 1) / 2});
    setDefault("roi-adaptive-search", 2 * voxel);
    setDefault("roi-adaptive-line-radius", voxel / 2);
    const QJsonArray indices{0, input->dims[0] - 1, 0, input->dims[1] - 1, 0, input->dims[2] - 1};
    setDefault("roi-crack-bounds", indices);
    setDefault("roi-domain-extent", QString("0,%1,0,%2,0,%3")
        .arg(input->dims[0] - 1).arg(input->dims[1] - 1).arg(input->dims[2] - 1));
    setDefault("crop-center", center);
    setDefault("crop-size", QJsonArray{extent[0], extent[1], extent[2]});
    setDefault("crop-radius", span / 2);
    setDefault("crop-height", extent[2]);
    setDefault("crop-normal", QJsonArray{0.0, 0.0, 1.0});
    setDefault("crop-axis", QJsonArray{0.0, 0.0, 1.0});
    setDefault("crop-angles", QJsonArray{0.0, 0.0, 0.0});
    setDefault("part-brush-radius", std::min(4 * voxel, span / 2));
    setDefault("part-brush-point", center);
    // 最小零件体素数：纯物理体素尺度默认（总体素 / 250000，夹在 1..1000）。
    // 900×314×967 与 792×331×1001 等整卷 CT 自然到 1000，小体数据自然为 1；
    // 不含任何测试夹具或小体积特判。用户手改/未提交输入优先保留。
    if (m_spec.id == "part" && !m_userEdited.contains(QStringLiteral("part-minimum"))
        && !m_dirtyFields.contains(QStringLiteral("part-minimum"))) {
        const std::uint64_t totalVoxels = static_cast<std::uint64_t>(input->dims[0])
            * static_cast<std::uint64_t>(input->dims[1])
            * static_cast<std::uint64_t>(input->dims[2]);
        const std::uint64_t defaultMinVoxels = std::clamp<std::uint64_t>(
            totalVoxels / 250000ULL, 1ULL, 1000ULL);
        setDefault("part-minimum", QString::number(defaultMinVoxels));
    }
    // 壁厚材料阈值：换源/进页后按同源测量表面或当前输入灰度中值补默认。
    if (m_spec.id == "wall") ApplyWallDefaultThreshold();
    setDefault("part-fill-seed", QJsonArray{(input->dims[0] - 1) / 2,
        (input->dims[1] - 1) / 2, (input->dims[2] - 1) / 2});
    const auto seedIndex = QString("%1,%2,%3").arg((input->dims[0] - 1) / 2)
        .arg((input->dims[1] - 1) / 2).arg((input->dims[2] - 1) / 2);
    setDefault("part-grow-seeds", seedIndex);
    setDefault("part-split-seeds", seedIndex + ",1");
    setDefault("wall-distance", span / 16);
    setDefault("wall-spacing", 2 * voxel);
    setDefault("wall-upper", span / 16);
    setDefault("wall-hist-high", span / 16);
    setDefault("deviation-distance", span / 16);
    setDefault("pose-center", center);
    if (m_spec.id == "artifact") {
        const int axis = qBound(0, m_values.value("artifact-axis").toString().toInt(), 2);
        const int u = axis == 0 ? 1 : 0;
        const int v = axis == 2 ? 1 : 2;
        setDefault("artifact-index", (input->dims[u] - 1) * 0.5);
        setDefault("artifact-index-v", (input->dims[v] - 1) * 0.5);
    }
    UpdateFooterState();
}
void PrototypePage::RefreshCropRegion()
{
    const auto session = m_panel->GetSession();
    const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    const auto source = input ? input->dataRevision : DataRevisionRef{};
    const auto invalid = [&](const QString& ref) {
        if (ref.isEmpty()) return false;
        if (!session) return true;
        try {
            (void)GetSelectedRoi(*session, ref, source);
            return false;
        } catch (const std::invalid_argument&) {
            return true;
        }
    };
    const auto field = QStringLiteral("crop-region");
    if (invalid(RoiFieldRef(field))) SetFieldText(field, {});
    if (invalid(m_panel->GetActionParameters("BuildResult").value("inputRoi").toString()))
        m_panel->SetParameterPatch("BuildResult", {{"inputRoi", ""}});
}
void PrototypePage::Refresh()
{
    if (!m_panel || m_building) return;
    // 输入源切换后旧报错不再适用：与上次刷新看到的数据版本不同即清空状态行。
    {
        const auto session = m_panel->GetSession();
        const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        const auto source = input ? GetRefText(input->dataRevision) : QString();
        if (source != m_statusInputSource) {
            m_statusInputSource = source;
            if (m_status && m_status->isVisible()) SetStatus(QString(), false);
            m_cropDisplayProblem.clear();
        }
    }
    if (m_spec.id == "roi" && m_roiSessionDeparted && m_panel->setRoiPageActive)
        m_panel->setRoiPageActive(false);
    if(m_spec.id=="roi" && m_roiDraftOpen && !m_roiEditActive
        && !m_roiShapePending && !m_roiToolPending && !m_roiOperationPending
        && !m_panel->GetObservedState().value("hasDraft").toBool()){
        m_roiDraftOpen=false;
        m_roiToolDraft=false;
        m_roiDraftGeometry={};
    }
    // 草稿结束后退出绘制工具。
    if (m_spec.id == "roi" && !m_roiTool.isEmpty() && !m_roiDraftOpen && !m_roiToolPending
        && !m_panel->GetObservedState().value("hasDraft").toBool()) {
        m_roiTool.clear();
        SyncRoiToolField();
    }
    RefreshDataDefaults();
    // 零件分割阈值：优先 Host 自动 ISO；无值保持空/手动，不再用 scalarRange 中点兜底。
    if (m_spec.id == "part") {
        ApplyPartAutoIsoThreshold();
        // 目标零件为目录选择器，多选列表也随目录换代刷新；保留当前勾选/选择。
        RefreshPartCatalog();
    }
    // 阈值使用 Gap 当前有效域，背景和材料均值沿用原输入默认值。
    if (m_spec.id == "gap") {
        const auto input = m_panel->GetSession() ? m_panel->GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        // 峰估以数据修订为键：换源先取消旧任务并清空等待，再为非阻塞估算排一次请求。
        if (!input) {
            if (m_gapPeakRunning || m_gapPeakCompleted || GetDataRevisionRefValid(m_gapPeakSource))
                ResetGapPeakEstimate(true);
        } else if (!(m_gapPeakSource == input->dataRevision)) {
            ResetGapPeakEstimate(true);
            m_gapPeakSource = input->dataRevision;
            const auto source = input->dataRevision;
            QTimer::singleShot(0, this, [this, source] {
                if (m_panel && m_gapPeakSource == source) RequestGapPeakEstimate();
            });
        } else if (!m_gapPeakRunning && !m_gapPeakCompleted) {
            const auto source = input->dataRevision;
            QTimer::singleShot(0, this, [this, source] {
                if (m_panel && m_gapPeakSource == source) RequestGapPeakEstimate();
            });
        }
        if (input && input->scalarRange[1] > input->scalarRange[0]) {
            const double low = input->scalarRange[0], high = input->scalarRange[1];
            // 范围回退同样保留完整 double：显示 6 位，提交由 fullNumericValue 提供。
            // 比例/绝对值也走同一自动记录，换源才能干净清掉旧源默认值。
            const auto setIfEmptyFull = [this](const QString& id, double value, QString& autoText) {
                for (auto& widgets : m_fields) {
                    // 只有空文本才回填；旧 modified 标记（空文本）不是进行中的编辑。
                    if (widgets.fieldId != id || !widgets.text || widgets.text->hasFocus()
                        || !widgets.text->text().trimmed().isEmpty()) continue;
                    const QSignalBlocker blocker(widgets.text);
                    const auto text = QString::number(value, 'g', 6);
                    widgets.text->setText(text);
                    widgets.text->setProperty("fullNumericValue", value);
                    m_values.insert(id, value);
                    autoText = text;
                    break;
                }
            };
            setIfEmptyFull(QStringLiteral("gap-ratio"), 0.5, m_gapAutoRatioText);
            if (const auto range = m_panel->GetGapScalarRange(*input)) {
                const auto [gapLow, gapHigh] = *range;
                setIfEmptyFull(QStringLiteral("gap-absolute"),
                    gapLow + 0.5 * (gapHigh - gapLow), m_gapAutoAbsoluteText);
            }
            setIfEmptyFull(QStringLiteral("gap-background"), low, m_gapAutoBackgroundText);
            setIfEmptyFull(QStringLiteral("gap-material"), high, m_gapAutoMaterialText);
            SyncGapThreshold(m_gapThresholdMode == "AbsoluteValue" ? "gap-absolute" : "gap-ratio", true);
        }
        RefreshGapCatalog();
        // 切到“结果与统计”且有正式结果时，自动读取第一页目录（只读动作，不触发计算）。
        const auto observed = m_panel->GetObservedState();
        if (m_values.value("gap-tabs").toString() == "results" && observed["hasResult"].toBool()) {
            const auto signature = m_gapResultRef + "@" + observed["resultSet"].toString();
            if (signature != m_gapPageSignature) {
                m_gapPageSignature = signature;
                QTimer::singleShot(0, this, [this] { RefreshGapDefects(0); });
            }
        }
        // 统计口径摘要来自后端实际生效的 ROI/统计，不靠页内勾选推断；ROI 筛选与
        // 评价体素/正式孔数变化立即可见，避免“设置了 ROI 却看不出作用”。
        QString summary = QStringLiteral("尚无统计范围");
        if (observed["hasResult"].toBool()) {
            const bool hasDetectionRoi = !observed["detectionRoi"].toString().isEmpty();
            const bool hasEvaluationRoi = !observed["evaluationRoi"].toString().isEmpty();
            // 统计口径：评价 ROI 优先；仅检测 ROI 时明确“统计的是全部已检测孔隙”，
            // 不能写成“全检测范围 · 检测已按 ROI 筛选”这种自相矛盾的措辞。
            const QString scope = hasEvaluationRoi ? QStringLiteral("指定 ROI")
                : hasDetectionRoi ? QStringLiteral("检测 ROI 范围（默认统计全部已检测孔隙）")
                : QStringLiteral("全检测范围");
            summary = QStringLiteral("统计范围：%1 · 评价体素 %2 · 孔隙 %3（边界不确定 %4）")
                .arg(scope)
                .arg(QString::number(observed["evaluationVoxels"].toVariant().toULongLong()))
                .arg(QString::number(observed["voidCount"].toVariant().toULongLong()))
                .arg(QString::number(observed["boundaryUncertainCount"].toVariant().toULongLong()));
            if (observed["porosityAvailable"].toBool())
                summary += QStringLiteral(" · 孔隙率 %1%")
                    .arg(QString::number(observed["porosityRatio"].toDouble() * 100., 'g', 5));
        }
        for (auto& widgets : m_fields)
            if (widgets.fieldId == "gap-statistics-summary" && widgets.label)
                widgets.label->setText(summary);
        // 显隐勾选跟随实际叠加层状态（对象树/快捷键切换后回到本页仍一致）。
        if (auto* visibility = FindFieldWidgets(QStringLiteral("gap-result-visible"))) {
            if (visibility->check) {
                const QSignalBlocker blocker(visibility->check);
                visibility->check->setChecked(observed["isOverlayVisible"].toBool());
                visibility->check->setEnabled(observed["hasResult"].toBool()
                    && observed["isViewActive"].toBool());
            }
        }
        // 清除/结果退役后立即复位整页状态：页码、目录计数、编号输入、选择提示与动作按钮，
        // 不依赖用户切页或重新读取目录。
        const bool hasGapResult = observed["hasResult"].toBool();
        if (!hasGapResult) {
            m_gapPageSignature.clear();
            m_gapPageTotal = 0;
            m_gapPageOffset = 0;
            if (auto* defect = FindFieldWidgets(QStringLiteral("gap-defect")); defect && defect->text) {
                const QSignalBlocker blocker(defect->text);
                defect->text->setText(QString());
                m_values.insert(QStringLiteral("gap-defect"), QString());
            }
            if (auto* selection = FindFieldWidgets(QStringLiteral("gap-selection-state")); selection && selection->label)
                selection->label->setText(QStringLiteral("未选择孔隙"));
            if (auto* pick = FindFieldWidgets(QStringLiteral("gap-pick")); pick && pick->check) {
                const QSignalBlocker blocker(pick->check);
                pick->check->setChecked(false);
            }
            if (auto* dir = FindFieldWidgets(QStringLiteral("gap-result-dir")); dir && dir->combo) {
                const QSignalBlocker blocker(dir->combo);
                dir->combo->setCurrentIndex(0);
                m_gapResultRef.clear();
                m_values.insert(QStringLiteral("gap-result-dir"), QString());
            }
        }
        for (const char* id : {"gap-locate", "gap-select", "gap-isolate",
                 "gap-clear-selection", "gap-clear-result"}) {
            if (auto* widgets = FindFieldWidgets(QString::fromLatin1(id)); widgets && widgets->button)
                widgets->button->setEnabled(hasGapResult);
        }
        if (auto* pick = FindFieldWidgets(QStringLiteral("gap-pick")); pick && pick->check)
            pick->check->setEnabled(hasGapResult && observed["isViewActive"].toBool());
        UpdateGapPager();
    }
    UpdateDynamicRanges();
    if (m_spec.id == "crop") RefreshCropRegion();
    RefreshReferences();
    // 参考下拉刷新后 wall-mesh 可能被同源过滤/回落，阈值默认按最新同源表面重算。
    if (m_spec.id == "wall") ApplyWallDefaultThreshold();
    if (m_spec.id == "crop") {
        const auto observed = m_panel->GetObservedState();
        const auto documentNow = observed["documentId"].toString();
        // 结束页内草稿跟踪但不删除节点：被外部勾选退出的预览按历史分支保留。
        const auto detachDraft = [this] {
            m_cropDraft.reset();
            m_cropPreviewReady = false;
            m_cropConfirmed = false;
            if (m_cropAutoTimer) m_cropAutoTimer->stop();
            UpdateFooterState();
        };
        if (m_cropDraft && m_cropDraft->document != documentNow) m_cropDraft.reset();
        const auto inputSource = observed["inputSourceOutput"].toString();
        if (inputSource != m_cropInputSourceOutput) {
            m_cropInputSourceOutput = inputSource;
            // 输入源切换（SetInputSource/ResetInputSource、结果行勾选）不改后端
            // 页草稿的持有关系：保留 m_cropDraft，让下一次 SendCropPreview 先走
            // DiscardCropPreview(true) 序列化清理旧草稿，避免 AppendExact 撞 Busy。
            m_cropPreviewReady = false;
            m_cropConfirmed = false;
            if (m_cropEntered && isVisible() && CropInputsReady()) ScheduleCropPreview();
            UpdateFooterState();
        }
        // 后端真正执行 DetachPageDraft（预览行勾选/取消勾选、目录/选择器 Node）
        // 后，页内草稿已与新基底脱钩：结束跟踪并保留旧节点为历史分支。该计数
        // 只在后端确实 detach 时递增；输入源切换不递增。
        const auto detachedGeneration = observed.value("detachedDraftGeneration").toString();
        if (!detachedGeneration.isEmpty()) {
            if (m_cropDetachedDraftSeen.isEmpty()) {
                m_cropDetachedDraftSeen = detachedGeneration;
            } else if (detachedGeneration != m_cropDetachedDraftSeen) {
                m_cropDetachedDraftSeen = detachedGeneration;
                if (m_cropDraft && m_cropDraft->document == documentNow
                    && !m_cropDiscarding && !m_cropPreviewing && !m_cropAppendPending)
                    detachDraft();
            }
        }
        // 用户从对象树/输入源选择器显式选中预览节点即为“从此处继续”：结束页内
        // 草稿跟踪但不删除该节点，下一次几何追加直接挂在该节点之下。
        const auto externalBase = observed["cropBaseNode"].toString();
        const auto externalRoot = observed["rootNodeId"].toString();
        const bool hasExternalBase = !externalBase.isEmpty() && externalBase != QLatin1String("0")
            && externalBase != externalRoot;
        if (externalBase != m_cropBaseSeen) {
            m_cropBaseSeen = externalBase;
            if (hasExternalBase && m_cropDraft
                && m_cropDraft->document == documentNow) {
                detachDraft();
            }
        }
        SyncCropPreviewState(observed);
        RefreshCropGrid();
        RefreshCropProjection();
    }
    if (m_spec.id == "roi") RefreshRoundedGrid();
    // 裁切形状/ROI 档位等可见性依赖当前值；观察刷新后统一重新求值一次。
    // ROI 的 ApplyRoiTier 只在本页生效，其它页面无副作用。
    UpdateConditions();
    UpdateFooterState();
    // 场景树/外部步骤可能只写了后端参数；页面观察时把编辑目标同步成后端会话。
    QueueRoiSync();
    // 统一联动由 HostFieldSync::Refresh 统一执行（观察完成后按映射回填）。
}
QVector<QPair<QString, QString>> PrototypePage::GetHostBindings() const
{
    QVector<QPair<QString, QString>> bindings;
    for (const auto& group : m_spec.groups)
        for (const auto& field : group.fields)
            if (!field.syncSource.isEmpty()) bindings.append({field.id, field.syncSource});
    return bindings;
}
std::optional<double> PrototypePage::GetAppliedDisplayValue(const QString& key) const
{
    const auto session = m_panel ? m_panel->GetSession() : std::shared_ptr<VtkAppHostSession>{};
    if (!session) return std::nullopt;
    return GetAppliedDisplayValue(key,
        session->GetRenderViewState({"primary-3d"}),
        session->GetRenderViewState({"slice-top-down"}));
}
std::optional<double> PrototypePage::GetAppliedDisplayValue(const QString& key,
    const std::optional<HostRenderViewState>& isoView,
    const std::optional<HostRenderViewState>& windowView) const
{
    if (key == "iso") {
        if (isoView && std::isfinite(isoView->isoThreshold)) return isoView->isoThreshold;
        return std::nullopt;
    }
    if (key == "window.0" || key == "window.1") {
        if (!windowView) return std::nullopt;
        // 与 3eda83fb 的“已应用窗宽窗位”判定一致：宽 > 0 且中心有限才视为已应用。
        if (!std::isfinite(windowView->windowLevel.windowWidth) || windowView->windowLevel.windowWidth <= 0.0)
            return std::nullopt;
        if (!std::isfinite(windowView->windowLevel.windowCenter)) return std::nullopt;
        return key == "window.0" ? windowView->windowLevel.windowWidth : windowView->windowLevel.windowCenter;
    }
    return std::nullopt;
}
bool PrototypePage::PrepareHostSync(const std::shared_ptr<VtkAppHostSession>& session)
{
    if (m_building) return false;
    if (m_spec.id == "gap") {
        SyncGapThreshold(m_gapThresholdMode == "AbsoluteValue" ? "gap-absolute" : "gap-ratio", true);
        return true;
    }
    // 层数/间距/原点/方向余弦与导入几何是控件配置；会话由刷新口传入。
    UpdateSliceGeometry(session);
    UpdateImportGeometry(session);
    return true;
}
void PrototypePage::ApplyHostModelValue(const QString& fieldId, const QJsonValue& value)
{
    const ProtoField* field = nullptr;
    for (const auto& group : m_spec.groups)
        for (const auto& candidate : group.fields)
            if (candidate.id == fieldId) { field = &candidate; break; }
    if (!field || (!value.isDouble() && !value.isBool())) return;
    FieldWidgets* widgets = nullptr;
    for (auto& candidate : m_fields)
        if (candidate.fieldId == fieldId) { widgets = &candidate; break; }
    if (!widgets) return;
    // 用户草稿优先：本轮已编辑或有焦点的控件不被回填覆盖。
    bool focused = (widgets->text && widgets->text->hasFocus())
        || (widgets->aux && widgets->aux->hasFocus())
        || (widgets->matrix && widgets->matrix->hasFocus());
    for (auto* edit : widgets->vector) if (edit && edit->hasFocus()) focused = true;
    if (m_dirtyFields.contains(fieldId) || focused) return;
    // 切片行：mm 为 Host 读回值；层号与滑杆按当前几何同步投影。
    if (field->type == "slice" && value.isDouble() && field->axisIndex >= 0 && field->axisIndex < 3) {
        const auto& slice = m_sliceAxes[field->axisIndex];
        if (slice.valid && slice.spacing > 0 && std::abs(slice.cosine) > 1e-9) {
            const double raw = (value.toDouble() - slice.origin) / (slice.spacing * slice.cosine);
            const int index = qBound(1, static_cast<int>(std::floor(raw + 0.5)) + 1, slice.count);
            const QSignalBlocker worldBlock(widgets->text), indexBlock(widgets->aux);
            if (widgets->text) widgets->text->setText(FormatFieldNumber(value.toDouble(), false));
            if (widgets->aux) widgets->aux->setText(QString::number(index));
            if (widgets->suffix) widgets->suffix->setText("/" + QString::number(slice.count));
            for (auto* input : widgets->inputs) {
                auto* slider = qobject_cast<QSlider*>(input);
                if (!slider) continue;
                const QSignalBlocker blocker(slider);
                slider->setRange(1, slice.count);
                slider->setValue(index);
            }
            m_values.insert(fieldId, value.toDouble());
            return;
        }
    }
    std::vector<std::unique_ptr<QSignalBlocker>> blockers;
    if (widgets->text) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets->text));
    if (widgets->aux) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets->aux));
    if (widgets->matrix) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets->matrix));
    for (auto* edit : widgets->vector) blockers.emplace_back(std::make_unique<QSignalBlocker>(edit));
    if (widgets->combo) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets->combo));
    if (widgets->check) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets->check));
    // 模式类字段（显示模式/质量挡位）Host 以枚举整数读回，控件选项是字符串；
    // 直接 SetFieldValue 整数会匹配不到按钮，页面保持陈旧状态。
    if (field->type == "modes") {
        QString modeValue;
        if (field->bindKind == "viewMode" && value.isDouble()) {
            switch (static_cast<HostRenderMode>(value.toInt())) {
            case HostRenderMode::Volume:
            case HostRenderMode::CompositeVolume: modeValue = QStringLiteral("Volume"); break;
            case HostRenderMode::IsoSurface:
            case HostRenderMode::CompositeIsoSurface: modeValue = QStringLiteral("IsoSurface"); break;
            default: return; // 切片模式不属于本页选项，保持当前显示。
            }
        }
        else if (field->bindKind == "viewQuality" && value.isDouble()) {
            static const char* const qualityNames[] = {
                "Auto", "Low", "High", "XHigh", "Ultra" };
            const int quality = static_cast<int>(value.toDouble());
            if (quality < 0 || quality > 4) return;
            modeValue = QString::fromLatin1(qualityNames[quality]);
        }
        else if (value.isString()) {
            modeValue = value.toString();
        }
        else {
            return;
        }
        SetFieldValue(*field, *widgets, modeValue);
        m_values.insert(fieldId, modeValue);
        // 质量挡位已拆成等值面/体渲染两个独立控件，标签固定，不再随模式改名。
        return;
    }
    SetFieldValue(*field, *widgets, value);
    m_values.insert(fieldId, value);
    if (value.isDouble() && (field->type == "range" || field->sliderBelow)) {
        for (auto* input : widgets->inputs) {
            auto* slider = qobject_cast<QSlider*>(input);
            if (!slider) continue;
            const double minimum = slider->property("rangeMin").toDouble();
            const double maximum = slider->property("rangeMax").toDouble();
            if (maximum <= minimum) continue;
            const QSignalBlocker blocker(slider);
            slider->setValue(qBound(0, qRound((value.toDouble() - minimum)
                / (maximum - minimum) * 10000.0), 10000));
        }
    }
    if (fieldId == QLatin1String("roi-rounded-size")
        || fieldId == QLatin1String("roi-corner-radius"))
        RefreshRoundedGrid();
}
bool PrototypePage::ApplyReadOnlyModelValue(const QString& fieldId, const QJsonValue& value)
{
    const ProtoField* field = nullptr;
    for (const auto& group : m_spec.groups)
        for (const auto& candidate : group.fields)
            if (candidate.id == fieldId) { field = &candidate; break; }
    if (!field) return false;
    FieldWidgets* widgets = nullptr;
    for (auto& candidate : m_fields)
        if (candidate.fieldId == fieldId) { widgets = &candidate; break; }
    if (!widgets) return false;
    // 仅三个表面 modes 字段在历史恢复时允许 disabled modes 赋值；其余 modes 保持原语义。
    const bool surfaceModesProjection = fieldId == QLatin1String("surface-source")
        || fieldId == QLatin1String("surface-components")
        || fieldId == QLatin1String("surface-roi-mode");
    std::vector<std::unique_ptr<QSignalBlocker>> blockers;
    if (widgets->text) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets->text));
    if (widgets->aux) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets->aux));
    if (widgets->matrix) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets->matrix));
    for (auto* edit : widgets->vector) blockers.emplace_back(std::make_unique<QSignalBlocker>(edit));
    if (widgets->combo) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets->combo));
    if (widgets->check) blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets->check));
    if (widgets->modes) {
        blockers.emplace_back(std::make_unique<QSignalBlocker>(widgets->modes));
        for (auto* button : widgets->modes->buttons())
            blockers.emplace_back(std::make_unique<QSignalBlocker>(button));
    }
    if (value.isNull() || value.isUndefined()) {
        if (widgets->text) widgets->text->clear();
        if (widgets->combo) widgets->combo->setCurrentIndex(0);
        for (auto* edit : widgets->vector) edit->clear();
        if (widgets->matrix) widgets->matrix->clear();
        if (field->type == "modes" && surfaceModesProjection) SetModesValueIgnoringEnabled(*field, *widgets, value);
        else if (field->type == "modes") SetFieldValue(*field, *widgets, value);
        m_values.insert(fieldId, QJsonValue());
        UpdateConditions();
        UpdateFooterState();
        return true;
    }
    if (field->type == "modes" && surfaceModesProjection) SetModesValueIgnoringEnabled(*field, *widgets, value);
    else SetFieldValue(*field, *widgets, value);
    m_values.insert(fieldId, value);
    // 只读投影可能改变 components 条件字段（seed/pick）与 Run 可用性，立即重算，避免滞后。
    UpdateConditions();
    UpdateFooterState();
    return true;
}
void PrototypePage::LeaveRoiSession()
{
    if(m_spec.id!="roi" || !m_panel || m_panel->GetContext().workflow.GetIsClosing())return;
    m_roiSessionDeparted=true;
    // 离页时取消未决档位切换：推进表单代际，迟到 Cancel 回调不得改档或锁死正文。
    if (m_roiTierSwitchPending) {
        ++m_roiFormSerial;
        m_roiTierSwitchPending=false;
        m_pendingRoiTier.clear();
        if (m_body) m_body->setEnabled(m_spec.bodyEnabled);
    }
    ++m_roiOperationSerial;
    m_roiOperationPending=false;
    m_roiTool.clear();
    m_roiObservedBrushRadius.reset();
    SyncRoiToolField();
    ClearRoiPageDraftState();
    m_roiEditSettled=m_values.value("roi-task").toString()=="edit";
    // Invalidate the page's intents before Cancel can settle their callbacks.
    // Cancel closes the input gesture and draft without touching published ROI.
    DiscardRoiDraft(false);
}
void PrototypePage::hideEvent(QHideEvent* event)
{
    // 离开页面即清除旧报错：参数/输入条件已不再由本页控制，旧提示不能长期占屏。
    SetStatus(QString(), false);
    m_cropDisplayProblem.clear();
    // 离开孔隙页：取消“等峰估后自动开始”的排队，避免用户在别的页面时后台自动发起检测。
    // 峰估本身是只读任务，继续完成可复用其缓存；换源/销毁由 Refresh 与面板析构取消。
    if (m_spec.id == "gap" && m_gapStartPendingEstimate) {
        m_gapStartPendingEstimate = false;
        SetGapEstimateFeedback(QString());
    }
    // 离开裁切页：结束交互工具并清理本轮未确认预览；确认节点与历史结果保留。
    if (m_spec.id == "crop" && (m_cropEntered || m_cropPreviewing || m_cropConfirming || m_cropPreviewWarmPending
        || (m_cropWarmed && !m_cropWarmDone))) {
        const bool resume = m_cropEntered && CropInputsReady();
        CancelCropPreview();
        m_cropResumeOnShow = resume;
    }
    if (m_spec.id == "roi" && m_panel && !m_panel->GetContext().workflow.GetIsClosing()) {
        // 任何离页路径都不得留下未决切档：推进代际并恢复正文，迟到回调只失效不落档。
        if (m_roiTierSwitchPending) {
            ++m_roiFormSerial;
            m_roiTierSwitchPending = false;
            m_pendingRoiTier.clear();
            if (m_body) m_body->setEnabled(m_spec.bodyEnabled);
        }
        m_roiSessionDeparted = true;
        if (m_roiToolPending) EndRoiTool();
        if (m_panel->setRoiPageActive) m_panel->setRoiPageActive(false);
    }
    QWidget::hideEvent(event);
}
void PrototypePage::showEvent(QShowEvent* event)
{
    m_roiSessionDeparted=false;
    QWidget::showEvent(event);
    if (m_spec.id == "roi" && m_panel && m_panel->setRoiPageActive)
        m_panel->setRoiPageActive(true);
    if (m_panel) m_panel->Observe();
    Refresh();
    // 离页 Cancel 失败/回页时 Host 仍保留草稿：以 Host 为准恢复页面标志，
    // 让“继续编辑/取消”可见，而不是页面显示空闲而 Host 有未完成草稿。
    if (m_spec.id == QLatin1String("roi") && m_panel && !m_roiDraftOpen
        && !m_roiTierSwitchPending
        && m_panel->GetObservedState().value(QStringLiteral("hasDraft")).toBool()) {
        m_roiDraftOpen = true;
        if (m_panel->getRoiDraftGeometry)
            ApplyRoiDraftGeometry(
                m_panel->getRoiDraftGeometry().value(QStringLiteral("geometry")).toObject());
        SetStatus(QStringLiteral("检测到未完成的 ROI 草稿；可继续编辑或取消。"), false);
        UpdateFooterState();
    }
    if (m_spec.id != "crop" || !m_panel) return;
    if (!m_cropWarmed) {
        m_cropWarmed = true;
        QTimer::singleShot(0, this, [this] { WarmCropPreview(1); });
        UpdateFooterState();
    }
    if (m_cropResumeOnShow) {
        m_cropResumeOnShow = false;
        const auto session = m_panel->GetSession();
        if (CropInputsReady() && session && session->GetImageDescriptor()) {
            m_cropEntered = true;
            ScheduleCropPreview();
        }
    }
}

void PrototypePage::FinishCropWarmup()
{
    m_cropWarmDone = true;
    const bool previewPending = m_cropPreviewWarmPending;
    m_cropPreviewWarmPending = false;
    UpdateFooterState();
    if (previewPending && isVisible()) SendCropPreview();
}

void PrototypePage::WarmCropPreview(int attempt)
{
    if (m_cropWarmDone || !m_panel || !isVisible() || m_panel->GetContext().workflow.GetIsClosing()) return;
    m_panel->Observe();
    const auto problem = m_panel->GetObservedState()["previewDisplayProblem"].toString();
    if (!problem.isEmpty()) {
        m_cropDisplayProblem = problem;
        if (!m_cropPreviewWarmPending) SetStatus(problem, true);
        FinishCropWarmup();
        return;
    }
    if (attempt > 60) {
        FinishCropWarmup();
        return;
    }

    const auto retry = [this, attempt] { QTimer::singleShot(500, this, [this, attempt] { WarmCropPreview(attempt + 1); }); };
    const auto session = m_panel->GetSession();
    if (!session || !session->GetImageDescriptor()) {
        retry();
        return;
    }
    try {
        const QPointer<PrototypePage> page(this);
        m_panel->SendAction("Start", {{"shape", "Box"}, {"removalMode", "KeepInside"}, {"prepareOnly", true}},
            [page, attempt, retry](const QString& status, const QJsonObject& result) {
                if (!page || page->m_cropWarmDone || !page->m_panel
                    || page->m_panel->GetContext().workflow.GetIsClosing()) return;
                std::cout << "CROP_WARM try=" << attempt << " status=" << status.toStdString()
                          << " message=" << result.value("message").toString().toStdString() << '\n';
                if (status == "Succeeded") page->FinishCropWarmup();
                else retry();
            });
    } catch (const std::exception&) {
        FinishCropWarmup();
    }
}

void PrototypePage::RegisterCustomFieldFactory(const QString& type, CustomFieldFactory factory)
{
    if (type.isEmpty() || !factory) return;
    CustomFieldFactories().insert(type, std::move(factory));
}

void PrototypePage::RegisterPageBuiltHook(const QString& pageId, PageBuiltHook hook)
{
    if (pageId.isEmpty() || !hook) return;
    PageBuiltHooks()[pageId].append(std::move(hook));
}

bool PrototypePage::RevealField(const QString& fieldId, const QString& value)
{
    QWidget* mirror = nullptr;
    if (onRevealField) mirror = onRevealField(fieldId, value);
    if (mirror) RegisterVisibleMirror(fieldId, mirror, value);
    if (!mirror) mirror = FindVisibleMirror(fieldId, value);
    return mirror && mirror->isVisible();
}

void PrototypePage::RegisterVisibleMirror(const QString& fieldId, QWidget* mirror,
    const QString& value)
{
    if (fieldId.isEmpty() || !mirror) return;
    for (auto& entry : m_visibleMirrors) {
        if (entry.fieldId != fieldId || entry.value != value) continue;
        entry.widget = mirror;
        return;
    }
    m_visibleMirrors.append(VisibleMirror{fieldId, value, QPointer<QWidget>(mirror)});
}

QWidget* PrototypePage::FindVisibleMirror(const QString& fieldId, const QString& value) const
{
    QWidget* fallback = nullptr;
    for (const auto& entry : m_visibleMirrors) {
        if (entry.fieldId != fieldId || entry.widget.isNull()) continue;
        if (!value.isEmpty() && !entry.value.isEmpty() && entry.value != value) continue;
        if (entry.widget->isVisible()) return entry.widget.data();
        if (!fallback) fallback = entry.widget.data();
    }
    return fallback && fallback->isVisible() ? fallback : nullptr;
}

QString PrototypePage::ResolveFieldIdForWidget(const QWidget* widget, QString* value) const
{
    if (value) value->clear();
    if (!widget) return {};
    const auto name = widget->objectName();
    for (const auto& group : m_spec.groups)
        for (const auto& field : group.fields)
            if (field.id == name) {
                if (value && widget->property("fieldValue").isValid())
                    *value = widget->property("fieldValue").toString();
                return field.id;
            }
    QString best;
    QString suffix;
    for (const auto& group : m_spec.groups)
        for (const auto& field : group.fields) {
            const auto prefix = field.id + QLatin1Char('-');
            if (!name.startsWith(prefix) || field.id.size() <= best.size()) continue;
            best = field.id;
            suffix = name.mid(prefix.size());
        }
    if (best.isEmpty()) return {};
    if (value) {
        if (widget->property("fieldValue").isValid())
            *value = widget->property("fieldValue").toString();
        else if (!suffix.isEmpty() && !suffix.at(0).isDigit())
            *value = suffix;
    }
    return best;
}

bool PrototypePage::SetFieldVectorForTest(const QString& fieldId, const QJsonArray& values)
{
    for (auto& widgets : m_fields) {
        if (widgets.fieldId != fieldId || widgets.vector.isEmpty()) continue;
        for (int index = 0; index < widgets.vector.size() && index < values.size(); ++index) {
            const auto& entry = values.at(index);
            const auto text = entry.isString() ? entry.toString()
                : QString::number(entry.toDouble(), 'g', 15);
            auto* edit = widgets.vector[index];
            if (!edit) continue;
            edit->setText(text);
            m_userEdited.insert(fieldId);
            // editingFinished → CommitField 只在字段 dirty 时采信文本，逐轴提交。
            m_dirtyFields.insert(fieldId);
            QMetaObject::invokeMethod(edit, "editingFinished");
        }
        UpdateConditions();
        UpdateFooterState();
        return true;
    }
    return false;
}

QJsonValue PrototypePage::GetFieldValueForTest(const QString& fieldId) const
{
    if (m_values.contains(fieldId)) return m_values.value(fieldId);
    for (const auto& group : m_spec.groups)
        for (const auto& field : group.fields)
            if (field.id == fieldId) return QJsonValue(field.text);
    return {};
}
}
