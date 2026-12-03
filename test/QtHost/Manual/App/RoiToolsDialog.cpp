// 测试用途：Stage-15.3 Lane D 实现：ROI 运算工具弹窗与 roi 页 U2–U7 装饰接线。
#include "RoiToolsDialog.h"
#include "TestWindow.h"
#include "VgmaxWorkbenchExtensions.h"
#include "Support/JsonInput.h"
#include "Support/ObjectBrowser.h"
#include "Support/PrototypePage.h"
#include "Support/ThemeTokens.h"
#include "Support/VgmaxColorPicker.h"
#include "Host/VtkAppHostSession.h"
#include <QAbstractButton>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QStyle>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <iostream>

namespace Manual {
namespace {
QString AuditHex(const QColor& color)
{
    return VgmaxDialog::AuditColor(color).name(QColor::HexRgb);
}

// 弹窗内 QToolButton[uiMode] 的统一外观。拆成两段 <=6 个占位符，
// 避免 Qt 5.14 的单次 .arg 上限与 %10 编号解析问题。
QString RoiToolsModeButtonStyleSheet()
{
    const auto& tokens = IndustrialDarkTokens();
    QString style = QStringLiteral(
        "QToolButton[uiMode=\"true\"] {"
        " background:%1; color:%2; border:1px solid %3; border-radius:2px;"
        " min-height:24px; padding:3px 8px; }"
        "QToolButton[uiMode=\"true\"]:hover { background:%4; color:%5; }")
        .arg(AuditHex(tokens.inputSurface), AuditHex(tokens.text), AuditHex(tokens.controlLine),
            AuditHex(tokens.hoverSurface), AuditHex(tokens.text));
    style += QStringLiteral(
        "QToolButton[uiMode=\"true\"]:checked {"
        " background:%1; color:#ffffff; border:1px solid %1; font-weight:600; }"
        "QToolButton[uiMode=\"true\"]:disabled {"
        " background:%2; color:%3; border-color:%4; }")
        .arg(AuditHex(tokens.primary), AuditHex(tokens.disabledSurface),
            AuditHex(tokens.disabledText), AuditHex(tokens.disabledLine));
    return style;
}

// Qt 5.14.2 的 QList<QString> 相等比较会实例化 VS2026 STL 已移除的
// stdext::make_checked_array_iterator；列表签名只做逐项比较即可。
bool SameStringList(const QStringList& lhs, const QStringList& rhs)
{
    if (lhs.size() != rhs.size()) return false;
    for (int index = 0; index < lhs.size(); ++index)
        if (lhs.at(index) != rhs.at(index)) return false;
    return true;
}

QString FamilyTitle(const QString& family)
{
    if (family == QLatin1String("set")) return QStringLiteral("集合布尔");
    if (family == QLatin1String("morphology")) return QStringLiteral("形态学");
    if (family == QLatin1String("components")) return QStringLiteral("连通分量");
    if (family == QLatin1String("invert")) return QStringLiteral("区域反选");
    if (family == QLatin1String("transform")) return QStringLiteral("坐标变换");
    return family;
}

QString OperationTitle(const QString& family, const QString& value)
{
    static const QHash<QString, QString> setOps{{"union", "并集"}, {"intersection", "交集"},
        {"difference", "差集"}};
    static const QHash<QString, QString> morphOps{{"dilate", "膨胀"}, {"erode", "腐蚀"},
        {"open", "开运算"}, {"close", "闭运算"}, {"refinement", "边界细化"},
        {"smoothing", "区域平滑"}};
    static const QHash<QString, QString> componentOps{{"removeSmall", "删除小分量"},
        {"keepLargest", "保留最大分量"}, {"keepSelected", "保留指定分量"},
        {"split", "拆分区域"}, {"fillHoles", "填孔"}};
    if (family == QLatin1String("set")) return setOps.value(value, value);
    if (family == QLatin1String("morphology")) return morphOps.value(value, value);
    if (family == QLatin1String("components")) return componentOps.value(value, value);
    if (family == QLatin1String("invert")) return QStringLiteral("反选");
    if (family == QLatin1String("transform")) return QStringLiteral("坐标变换");
    return value;
}

// 模式按钮 tooltip 补充中文说明；RefreshRoiModeGrid 会重写 tooltip，
// 因此在 ToolTip 事件到达前动态补全，避免被后续刷新覆盖。
class ModeTooltipFilter final : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::ToolTip) {
            if (auto* tool = qobject_cast<QToolButton*>(watched)) {
                const auto plain = tool->property("plainLabel").toString();
                if (!plain.isEmpty()) {
                    const auto name = tool->objectName();
                    QString prefix;
                    if (name.contains(QLatin1String("-shape-"))) prefix = QStringLiteral("形状：");
                    else if (name.contains(QLatin1String("-tool-"))) prefix = QStringLiteral("绘制工具：");
                    else if (name.contains(QLatin1String("-grow-"))) prefix = QStringLiteral("生长算法：");
                    else if (name.contains(QLatin1String("-family-"))) prefix = QStringLiteral("生成方式：");
                    QString detail;
                    if (name.contains(QLatin1String("-tool-"))) {
                        if (plain.contains(QStringLiteral("笔刷")))
                            detail = QStringLiteral("；在切片视图拖拽涂抹，可配合笔刷半径与擦除");
                        else if (plain.contains(QStringLiteral("轮廓")))
                            detail = QStringLiteral("；在切片视图点选轮廓点");
                        else
                            detail = QStringLiteral("；在切片视图拖拽绘制");
                    }
                    tool->setToolTip(prefix + plain + detail);
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }
};

void StyleTierSegments(PrototypePage& page)
{
    auto* basic = page.findChild<QAbstractButton*>(QStringLiteral("roi-tier-basic"));
    auto* intermediate = page.findChild<QAbstractButton*>(QStringLiteral("roi-tier-intermediate"));
    auto* expert = page.findChild<QAbstractButton*>(QStringLiteral("roi-tier-expert"));
    if (!basic || !basic->parentWidget()) return;
    auto* holder = basic->parentWidget();
    holder->setObjectName(QStringLiteral("roiTierSegments"));
    const auto& tokens = IndustrialDarkTokens();
    holder->setStyleSheet(QStringLiteral(
        "QCheckBox[uiCheck=\"true\"] {"
        " background:%1; color:%2; border:1px solid %3; border-radius:2px;"
        " padding:6px 10px; spacing:0px; text-align:center; }"
        "QCheckBox[uiCheck=\"true\"]:hover { background:%4; color:%5; }"
        "QCheckBox[uiCheck=\"true\"]:checked {"
        " background:%6; color:#ffffff; border:1px solid %6; font-weight:600; }"
        "QCheckBox::indicator { width:0px; height:0px; border:none;"
        " background:transparent; image:none; margin:0px; padding:0px; }")
        .arg(AuditHex(tokens.inputSurface), AuditHex(tokens.muted), AuditHex(tokens.controlLine),
            AuditHex(tokens.hoverSurface), AuditHex(tokens.text), AuditHex(tokens.primary)));
    for (auto* button : {basic, intermediate, expert}) {
        if (!button) continue;
        button->setProperty("vgmaxSegment", true);
        button->setMinimumHeight(30);
        button->setCursor(Qt::PointingHandCursor);
    }
}

void StyleAdaptiveModes(PrototypePage& page)
{
    auto* rectangle = page.findChild<QAbstractButton*>(
        QStringLiteral("roi-adaptive-mode-AdaptiveRectangle"));
    if (!rectangle || !rectangle->parentWidget()) return;
    auto* holder = rectangle->parentWidget();
    holder->setObjectName(QStringLiteral("roiAdaptiveModes"));
    holder->setMinimumWidth(0);
    const auto& tokens = IndustrialDarkTokens();
    holder->setStyleSheet(QStringLiteral(
        "QToolButton[uiMode=\"true\"] {"
        " min-height:26px; padding:3px 4px; color:%1;"
        " background:%2; border:1px solid %3; border-radius:2px; }"
        "QToolButton[uiMode=\"true\"]:checked {"
        " background:%4; color:%5; border:1px solid %6; font-weight:600; }")
        .arg(AuditHex(tokens.muted), AuditHex(tokens.inputSurface),
            AuditHex(tokens.controlLine), AuditHex(tokens.selected), AuditHex(tokens.text),
            AuditHex(tokens.primary)));
    for (auto* button : page.findChildren<QAbstractButton*>()) {
        if (!button->objectName().startsWith(QStringLiteral("roi-adaptive-mode-"))) continue;
        button->setMinimumWidth(0);
        button->setMinimumHeight(26);
        // 保持 PrototypePage 固定列网格的 Ignored 策略，让 3 列 stretch 1:1:1 精确等宽；
        // Expanding 会让 QGridLayout 按字符宽度拉宽“多边形”列，破坏等宽断言。
        button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        button->setCursor(Qt::PointingHandCursor);
    }
}

void AddModeTooltips(PrototypePage& page)
{
    auto* filter = new ModeTooltipFilter(&page);
    for (auto* tool : page.findChildren<QToolButton*>()) {
        if (!tool->objectName().startsWith(QStringLiteral("roi-mode-"))) continue;
        tool->installEventFilter(filter);
    }
}

void AddRoiModeCapsule(PrototypePage& page)
{
    auto* capsule = new QWidget;
    capsule->setObjectName(QStringLiteral("roi-mode-capsule-bar"));
    auto* line = new QHBoxLayout(capsule);
    line->setContentsMargins(0, 0, 0, 0);
    line->setSpacing(6);
    auto* label = new QLabel(capsule);
    label->setObjectName(QStringLiteral("roi-mode-capsule"));
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* back = new QPushButton(QStringLiteral("切回新建 ROI"), capsule);
    back->setObjectName(QStringLiteral("roi-mode-capsule-create"));
    back->setProperty("uiCompact", true);
    back->setCursor(Qt::PointingHandCursor);
    line->addWidget(label, 1);
    line->addWidget(back, 0);
    page.InsertHeaderWidget(capsule);

    const auto& tokens = IndustrialDarkTokens();
    const auto editStyle = QStringLiteral(
        "QLabel#roi-mode-capsule { background:%1; color:#1b1b1b; border:1px solid %2;"
        " border-radius:9px; padding:4px 10px; font-weight:600; }")
        .arg(AuditHex(tokens.warning), AuditHex(tokens.warning));

    QPointer<PrototypePage> pageGuard(&page);
    const auto refresh = [pageGuard, capsule, label, back, editStyle] {
        if (!pageGuard || !capsule || !label || !back) return;
        const auto task = pageGuard->GetFieldValueForTest(QStringLiteral("roi-task"))
            .toString(QStringLiteral("create"));
        // 新建态由顶部“新建 ROI | 更新已有”分段表达，不再重复一行“当前模式…”。
        const bool editing = task == QLatin1String("edit");
        capsule->setVisible(editing);
        if (!editing) return;
        QString targetName;
        if (auto* target = pageGuard->findChild<QLineEdit*>(QStringLiteral("roi-edit-target")))
            targetName = target->text().trimmed();
        label->setText(targetName.isEmpty()
            ? QStringLiteral("当前正在编辑：请选择目标 ROI")
            : QStringLiteral("当前正在编辑：") + targetName);
        label->setStyleSheet(editStyle);
        back->show();
    };
    auto pendingBackTimer = std::make_shared<QPointer<QTimer>>();
    QObject::connect(back, &QPushButton::clicked, capsule,
        [pageGuard, capsule, pendingBackTimer] {
        if (!pageGuard) return;
        // 连点返回：先收口上一次等待，避免叠加多个 100 ms 定时器。
        if (*pendingBackTimer) {
            (*pendingBackTimer)->stop();
            (*pendingBackTimer)->deleteLater();
            pendingBackTimer->clear();
        }
        auto* create = pageGuard->findChild<QAbstractButton*>(QStringLiteral("roi-task-create"));
        if (!create || !pageGuard->HasRoiDraft()) {
            if (create) create->click();
            return;
        }
        // 切回新建态前先安全撤销编辑草稿；Cancel 成功后页面草稿标志与用户编辑记录
        // 会一并清空，再切换任务。Cancel 失败时保留编辑态（D5 安全优先）。
        pageGuard->DiscardRoiDraft(false);
        auto* timer = new QTimer(capsule);
        timer->setInterval(100);
        *pendingBackTimer = timer;
        auto ticks = std::make_shared<int>(0);
        QObject::connect(timer, &QTimer::timeout, capsule,
            [pageGuard, create, timer, ticks, pendingBackTimer] {
                const auto finish = [timer, pendingBackTimer] {
                    timer->stop();
                    timer->deleteLater();
                    if (*pendingBackTimer == timer) pendingBackTimer->clear();
                };
                if (!pageGuard) {
                    finish();
                    return;
                }
                // Cancel 失败/后端无响应时最多等待 10 秒，不让定时器永久空转。
                if (++*ticks > 100) {
                    finish();
                    return;
                }
                if (pageGuard->HasRoiDraft()) return;
                finish();
                create->click();
            });
        timer->start();
    });
    auto* timer = new QTimer(&page);
    timer->setInterval(200);
    QObject::connect(timer, &QTimer::timeout, label, refresh);
    timer->start();
    refresh();
}

void AddRoiToolsEntry(TestWindow& window, PrototypePage& page)
{
    QPointer<TestWindow> windowGuard(&window);
    QPointer<PrototypePage> pageGuard(&page);
    page.onExternalAction = [windowGuard](const QString& actionId) -> bool {
        if (actionId != QLatin1String("roi-tools-open")) return false;
        if (!windowGuard) return false;
        ShowRoiToolsDialog(*windowGuard);
        return true;
    };
    auto* summary = page.findChild<QLabel*>(QStringLiteral("roi-op-input-summary"));
    if (!summary || !summary->parentWidget()) return;
    auto* summaryRow = summary->parentWidget();
    auto* body = summaryRow->parentWidget();
    auto* layout = body ? qobject_cast<QVBoxLayout*>(body->layout()) : nullptr;
    if (!layout || layout->indexOf(summaryRow) < 0) return;
    auto* bar = new QWidget(body);
    bar->setObjectName(QStringLiteral("roi-op-tools-bar"));
    auto* line = new QHBoxLayout(bar);
    line->setContentsMargins(0, 0, 0, 0);
    line->setSpacing(8);
    auto* status = new QLabel(bar);
    status->setObjectName(QStringLiteral("roi-op-tools-status"));
    status->setProperty("mutedText", true);
    // 单行显示并在刷新时按可用宽度省略；完整摘要放 tooltip，避免多行把入口挤高。
    status->setWordWrap(false);
    status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* open = new QPushButton(QStringLiteral("ROI 运算工具…"), bar);
    open->setObjectName(QStringLiteral("roi-op-tools-open"));
    open->setProperty("uiCompact", true);
    open->setCursor(Qt::PointingHandCursor);
    open->setMaximumWidth(132);
    open->setToolTip(QStringLiteral("打开非模态 ROI 运算工具，选择输入、运算与参数。"));
    line->addWidget(status, 1);
    line->addWidget(open, 0);
    layout->insertWidget(layout->indexOf(summaryRow) + 1, bar);
    QObject::connect(open, &QPushButton::clicked, bar, [windowGuard] {
        if (!windowGuard) return;
        ShowRoiToolsDialog(*windowGuard);
    });
    const auto refresh = [pageGuard, summary, status] {
        if (!pageGuard || !summary || !status) return;
        // 摘要为空时连行一起隐藏，静止状态不留下空占位；工具入口始终保留。
        const bool hasSummary = !summary->isHidden() && !summary->text().trimmed().isEmpty();
        if (auto* row = summary->parentWidget()) row->setVisible(hasSummary);
        const auto family = pageGuard->GetFieldValueForTest(QStringLiteral("roi-op-family")).toString();
        if (family.isEmpty()) {
            status->clear();
            status->setToolTip(QString());
            status->hide();
            return;
        }
        status->show();
        QString operation;
        if (family == QLatin1String("set"))
            operation = pageGuard->GetFieldValueForTest(QStringLiteral("roi-set-operation")).toString();
        else if (family == QLatin1String("morphology"))
            operation = pageGuard->GetFieldValueForTest(QStringLiteral("roi-morph-operation")).toString();
        else if (family == QLatin1String("components"))
            operation = pageGuard->GetFieldValueForTest(QStringLiteral("roi-component-operation")).toString();
        QString text = FamilyTitle(family);
        if (!operation.isEmpty())
            text += QStringLiteral(" · ") + OperationTitle(family, operation);
        const int inputs = pageGuard->GetRoiInputRefs().size();
        if (inputs > 0) text += QStringLiteral(" · 输入 %1 个 ROI").arg(inputs);
        status->setText(status->fontMetrics().elidedText(text, Qt::ElideRight, 216));
        status->setToolTip(text);
    };
    auto* timer = new QTimer(&page);
    timer->setInterval(300);
    QObject::connect(timer, &QTimer::timeout, status, refresh);
    timer->start();
    refresh();
}

// 裁切页 VGMAX 装饰（Stage-15.4 Lane B）：只经 Wave 1 的 PageBuiltHook 接线，
// 不改 PrototypePage/TestWindow。3×3 轴标签补 token 色条；恢复入口移入输入卡右上角。
void DecorateCropPage(PrototypePage& page)
{
    if (page.property("laneBCropDecorated").toBool()) return;
    page.setProperty("laneBCropDecorated", true);

    const auto& tokens = IndustrialDarkTokens();
    const QStringList axisNames{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    const QVector<QPair<QString, QColor>> axes{
        {QStringLiteral("crop-grid-axis-0"), tokens.axisX},
        {QStringLiteral("crop-grid-axis-1"), tokens.axisY},
        {QStringLiteral("crop-grid-axis-2"), tokens.axisZ}};
    for (int index = 0; index < axes.size(); ++index) {
        auto* label = page.findChild<QLabel*>(axes.at(index).first);
        if (!label) continue;
        // 颜色来自 ThemeTokens（不硬编码）；2px 左条 + 文字色给出 VGMAX 轴向语义。
        label->setStyleSheet(QStringLiteral(
            "QLabel { color:%1; font-weight:600; border-left:2px solid %1; padding-left:4px; }")
            .arg(AuditHex(axes.at(index).second)));
        label->setToolTip(QStringLiteral("%1 轴色标").arg(axisNames.value(index)));
    }
    // 非盒形的位置/法向/轴向向量沿用同一轴色语义；只加 axisLabel 属性，
    // 实际颜色仍由 WorkbenchStyle 的 token QSS 派生。
    for (auto* unit : page.findChildren<QLabel*>(QStringLiteral("prototypeUnit"))) {
        const auto text = unit->text();
        if (text != QLatin1String("X") && text != QLatin1String("Y")
            && text != QLatin1String("Z"))
            continue;
        if (!unit->property("axisLabel").toString().isEmpty()) continue;
        unit->setProperty("axisLabel", text);
        unit->style()->unpolish(unit);
        unit->style()->polish(unit);
    }

    auto* section = page.findChild<QWidget*>(QStringLiteral("cropInputSection"));
    auto* fieldRow = page.findChild<QWidget*>(QStringLiteral("prototypeField_crop-restore-volume"));
    auto* button = page.findChild<QPushButton*>(QStringLiteral("crop-restore-volume"));
    if (!section || !fieldRow || !button) return;
    auto* sectionLayout = qobject_cast<QVBoxLayout*>(section->layout());
    auto* head = sectionLayout && sectionLayout->count() > 0
        ? sectionLayout->itemAt(0)->widget() : nullptr;
    auto* headLine = head ? qobject_cast<QHBoxLayout*>(head->layout()) : nullptr;
    if (!headLine) return;
    if (auto* oldParent = fieldRow->parentWidget())
        if (auto* oldLayout = oldParent->layout()) oldLayout->removeWidget(fieldRow);
    // 保留 QPushButton 类型、objectName 与 clicked 接线；只压缩为卡头工具按钮。
    button->setText(QStringLiteral("恢复三维体"));
    button->setToolTip(QStringLiteral("恢复三维体显示并重建当前裁切预览。"));
    button->setProperty("uiCompact", true);
    button->setMinimumWidth(0);
    button->setMaximumWidth(108);
    if (auto* rowLayout = fieldRow->layout()) {
        rowLayout->setContentsMargins(0, 0, 0, 0);
        rowLayout->setSpacing(0);
    }
    fieldRow->setMaximumWidth(108);
    headLine->addWidget(fieldRow, 0, Qt::AlignRight | Qt::AlignVCenter);
}

void DecorateRoiPage(TestWindow& window, PrototypePage& page)
{
    if (page.property("laneDRoiDecorated").toBool()) return;
    page.setProperty("laneDRoiDecorated", true);
    StyleTierSegments(page);
    StyleAdaptiveModes(page);
    AddModeTooltips(page);
    AddRoiModeCapsule(page);
    AddRoiToolsEntry(window, page);
}

bool HandleRoiExtensionState(TestWindow& window, const QString& state)
{
    if (!state.startsWith(QStringLiteral("vgmax-roi"))) return false;
    window.ShowPage(QStringLiteral("roi"));
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    auto* page = dynamic_cast<PrototypePage*>(window.GetPageWidget(QStringLiteral("roi")));
    if (!page) return false;
    const auto click = [page](const QString& name) {
        if (auto* button = page->findChild<QAbstractButton*>(name)) {
            if (!button->isChecked()) button->click();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        }
    };
    if (state == QLatin1String("vgmax-roi-create")) {
        click(QStringLiteral("roi-tier-basic"));
        click(QStringLiteral("roi-task-create"));
        return true;
    }
    if (state == QLatin1String("vgmax-roi-grow")) {
        click(QStringLiteral("roi-tier-intermediate"));
        click(QStringLiteral("roi-mode-grow-Static"));
        return true;
    }
    if (state == QLatin1String("vgmax-roi-adaptive")) {
        click(QStringLiteral("roi-tier-expert"));
        click(QStringLiteral("roi-mode-family-adaptive"));
        return true;
    }
    if (state == QLatin1String("vgmax-roi-edit-mode")) {
        QString ref;
        if (const auto session = window.GetHostSession())
            for (const auto& roi : session->GetRoiDescriptors(true)) {
                ref = GetRefText(roi.revision);
                if (!ref.isEmpty()) break;
            }
        if (ref.isEmpty()) return false;
        page->OpenRoiTargetForEdit(ref);
        return true;
    }
    if (state == QLatin1String("vgmax-roi-op-tools")
        || state == QLatin1String("vgmax-roi-tools-dialog")) {
        return ShowRoiToolsDialog(window) != nullptr;
    }
    const auto showToolsTab = [&window](const QString& family) {
        auto* dialog = ShowRoiToolsDialog(window);
        if (!dialog) return false;
        dialog->SetTabForTest(family);
        return true;
    };
    if (state == QLatin1String("vgmax-roi-tools-morph"))
        return showToolsTab(QStringLiteral("morphology"));
    if (state == QLatin1String("vgmax-roi-tools-components"))
        return showToolsTab(QStringLiteral("components"));
    if (state == QLatin1String("vgmax-roi-tools-transform"))
        return showToolsTab(QStringLiteral("transform"));
    return false;
}
} // namespace

RoiToolsDialog::RoiToolsDialog(TestWindow& window, QWidget* parent)
    : VgmaxDialog(QStringLiteral("ROI 运算工具"), parent,
        VgmaxDialog::Options{FrameStyle::NativeDark, true, true, 600, 560}),
      m_window(&window)
{
    BuildUi();
    // 运算页签 + 参数镜像 + 输出/外观两卡 + 状态行一屏展示，右侧与底缘留足余量。
    setMinimumSize(580, 540);
    resize(600, 600);
}

RoiToolsDialog::~RoiToolsDialog() = default;

void RoiToolsDialog::BuildUi()
{
    setObjectName(QStringLiteral("vgmaxRoiToolsDialog"));
    setWindowTitle(QStringLiteral("ROI 运算工具"));
    // DialogStyleSheet 只覆盖 QPushButton[uiMode]，工具窗的 QToolButton 运算/输出按钮
    // 需要同一套底色、边框与选中蓝底；样式在按钮创建完成后统一设立（见 BuildUi 末尾）。
    const auto& tokens = IndustrialDarkTokens();
    const auto modeButtons = RoiToolsModeButtonStyleSheet();
    AddSectionTitle(QStringLiteral("运算类型"));

    m_tabs = new QTabWidget(this);
    m_tabs->setObjectName(QStringLiteral("roi-tools-tabs"));
    m_tabs->setMinimumWidth(0);
    // 页签文案与右栏运算族保持同一套短名，避免五枚长标签在 125% 下挤压折行。
    m_tabs->addTab(BuildSetTab(), QStringLiteral("集合"));
    m_tabs->addTab(BuildInputTab(QStringLiteral("morphology"),
        QStringLiteral("对所选 ROI 做形态学处理。"),
        {{"dilate", "膨胀"}, {"erode", "腐蚀"}, {"open", "开运算"}, {"close", "闭运算"},
            {"refinement", "边界细化"}, {"smoothing", "区域平滑"}}),
        QStringLiteral("形态学"));
    m_tabs->addTab(BuildInputTab(QStringLiteral("components"),
        QStringLiteral("按连通性与体积/标签筛选或拆分所选 ROI。"),
        {{"removeSmall", "删除小分量"}, {"keepLargest", "保留最大分量"},
            {"keepSelected", "保留指定分量"}, {"split", "拆分区域"}, {"fillHoles", "填孔"}}),
        QStringLiteral("分量"));
    m_tabs->addTab(BuildInputTab(QStringLiteral("invert"),
        QStringLiteral("对所选 ROI 取反。"), {}),
        QStringLiteral("反选"));
    m_tabs->addTab(BuildInputTab(QStringLiteral("transform"),
        QStringLiteral("按 4 × 4 变换把所选 ROI 映射到目标空间。"), {}),
        QStringLiteral("变换"));
    // 复用 BuildUi 顶部已声明的 tokens，避免同作用域重复定义。
    m_tabs->setStyleSheet(QStringLiteral(
        "QTabWidget::pane { border:1px solid %1; background:%2; top:-1px; }"
        "QTabBar::tab { background:%3; color:%4; border:1px solid %1; padding:4px 10px; }"
        "QTabBar::tab:selected { background:%5; color:%6; border-bottom-color:%7; font-weight:600; }")
        .arg(AuditHex(tokens.divider), AuditHex(tokens.canvas), AuditHex(tokens.inputSurface),
            AuditHex(tokens.muted), AuditHex(tokens.selected), AuditHex(tokens.text),
            AuditHex(tokens.primary)));
    Body()->addWidget(m_tabs);

    auto* card = AddCard(QStringLiteral("roi-tools-output-card"));
    card->setMinimumWidth(0);
    auto* cardLayout = qobject_cast<QVBoxLayout*>(card->layout());
    if (!cardLayout) cardLayout = new QVBoxLayout(card);
    auto* outputTitle = new QLabel(QStringLiteral("输出方式"), card);
    outputTitle->setProperty("prototypeFieldLabel", true);
    cardLayout->addWidget(outputTitle);
    auto* outputRow = new QWidget(card);
    auto* outputLine = new QHBoxLayout(outputRow);
    outputLine->setContentsMargins(0, 0, 0, 0);
    outputLine->setSpacing(6);
    auto* outputGroup = new QButtonGroup(card);
    outputGroup->setExclusive(true);
    m_outputNew = new QToolButton(outputRow);
    m_outputNew->setObjectName(QStringLiteral("roi-tools-output-CreateNew"));
    m_outputNew->setText(QStringLiteral("新建 ROI"));
    m_outputNew->setCheckable(true);
    m_outputNew->setChecked(true);
    m_outputNew->setProperty("uiMode", true);
    m_outputNew->setProperty("roiOutputValue", QStringLiteral("CreateNew"));
    m_outputUpdate = new QToolButton(outputRow);
    m_outputUpdate->setObjectName(QStringLiteral("roi-tools-output-UpdateTarget"));
    m_outputUpdate->setText(QStringLiteral("更新已有"));
    m_outputUpdate->setCheckable(true);
    m_outputUpdate->setProperty("uiMode", true);
    m_outputUpdate->setProperty("roiOutputValue", QStringLiteral("UpdateTarget"));
    for (auto* button : {m_outputNew, m_outputUpdate}) {
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        button->setMinimumHeight(26);
        button->setCursor(Qt::PointingHandCursor);
        outputGroup->addButton(button);
        outputLine->addWidget(button, 1);
    }
    outputRow->setStyleSheet(modeButtons);
    cardLayout->addWidget(outputRow);
    // 输出方式只在弹窗内选择；执行运算时再统一回写，避免在新建/编辑态提前触发页面草稿切换。

    // 外观与输出语义分离：颜色/色块单独成卡，工具窗层级与右栏 VGMAX 卡片一致。
    auto* colorCard = AddCard(QStringLiteral("roi-tools-color-card"));
    colorCard->setMinimumWidth(0);
    auto* colorLayout = qobject_cast<QVBoxLayout*>(colorCard->layout());
    if (!colorLayout) colorLayout = new QVBoxLayout(colorCard);
    auto* colorTitle = new QLabel(QStringLiteral("结果外观"), colorCard);
    colorTitle->setProperty("prototypeFieldLabel", true);
    colorLayout->addWidget(colorTitle);
    auto* colorRow = new QWidget(colorCard);
    auto* colorLine = new QHBoxLayout(colorRow);
    colorLine->setContentsMargins(0, 0, 0, 0);
    colorLine->setSpacing(6);
    m_colorButton = new QPushButton(QStringLiteral("区域外观与颜色…"), colorRow);
    m_colorButton->setObjectName(QStringLiteral("roi-tools-color"));
    m_colorButton->setProperty("uiCompact", true);
    m_colorButton->setCursor(Qt::PointingHandCursor);
    m_colorPreview = new QLabel(colorRow);
    m_colorPreview->setObjectName(QStringLiteral("roi-tools-color-preview"));
    m_colorPreview->setFixedSize(52, 20);
    colorLine->addWidget(m_colorButton, 0);
    colorLine->addWidget(m_colorPreview, 0);
    colorLine->addStretch(1);
    colorLayout->addWidget(colorRow);
    connect(m_colorButton, &QPushButton::clicked, this, [this] { OpenColorPicker(); });
    UpdateSwatch();

    auto* apply = AddFooterButton(QStringLiteral("执行运算"), true,
        QStringLiteral("roi-tools-apply"));
    auto* closeButton = AddFooterButton(QStringLiteral("关闭"), false,
        QStringLiteral("roi-tools-close"));
    connect(apply, &QPushButton::clicked, this, [this] {
        QString error;
        ApplyOperation(&error);
    });
    connect(closeButton, &QPushButton::clicked, this, [this] { this->close(); });

    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setInterval(500);
    connect(m_refreshTimer, &QTimer::timeout, this, [this] {
        if (!isVisible()) return;
        RefreshChoices();
        UpdateExpression();
    });
    m_refreshTimer->start();
    // 页签切换只切换参数镜像的显隐，不重置用户已填参数。
    connect(m_tabs, &QTabWidget::currentChanged, this,
        [this](int) { UpdateParameterVisibility(); });
    // 所有 QToolButton 已创建并设置 uiMode；此时统一套用完整样式并强制重抛光，
    // 避免样式在按钮创建前设置导致 QSS 未命中。
    setStyleSheet(VgmaxDialog::DialogStyleSheet() + QLatin1Char('\n') + modeButtons);
    for (auto* button : findChildren<QToolButton*>()) {
        button->style()->unpolish(button);
        button->style()->polish(button);
    }
    UpdateParameterVisibility();
    // 输出方式卡片与页脚分割线之间保留呼吸空间，避免内容贴底。
    Body()->addStretch(1);
}

QWidget* RoiToolsDialog::BuildSetTab()
{
    auto* page = new QWidget(this);
    page->setObjectName(QStringLiteral("roi-tools-page-set"));
    page->setProperty("roiFamily", QStringLiteral("set"));
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    const auto addOperandRow = [this, page, layout](const QString& title, const QString& which,
            QComboBox** comboOut, const QString& fillObject) {
        auto* row = new QWidget(page);
        auto* line = new QHBoxLayout(row);
        line->setContentsMargins(0, 0, 0, 0);
        line->setSpacing(6);
        auto* label = new QLabel(title, row);
        label->setProperty("prototypeFieldLabel", true);
        auto* combo = new QComboBox(row);
        combo->setObjectName(QStringLiteral("roi-tools-operand-") + which);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(8);
        combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        auto* fill = new QPushButton(QStringLiteral("从场景树当前选中填入"), row);
        fill->setObjectName(fillObject);
        fill->setProperty("uiCompact", true);
        fill->setCursor(Qt::PointingHandCursor);
        line->addWidget(label, 0);
        line->addWidget(combo, 1);
        line->addWidget(fill, 0);
        layout->addWidget(row);
        *comboOut = combo;
        connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { UpdateExpression(); });
        connect(fill, &QPushButton::clicked, this,
            [this, isB = which == QLatin1String("b")] { FillFromTree(isB); });
    };
    addOperandRow(QStringLiteral("操作数 A"), QStringLiteral("a"), &m_a,
        QStringLiteral("roi-tools-fill-a"));
    addOperandRow(QStringLiteral("操作数 B"), QStringLiteral("b"), &m_b,
        QStringLiteral("roi-tools-fill-b"));

    auto* swapRow = new QWidget(page);
    auto* swapLine = new QHBoxLayout(swapRow);
    swapLine->setContentsMargins(0, 0, 0, 0);
    swapLine->setSpacing(6);
    auto* swap = new QPushButton(QStringLiteral("A ⇄ B 互换"), swapRow);
    swap->setObjectName(QStringLiteral("roi-tools-swap"));
    swap->setProperty("uiCompact", true);
    swap->setCursor(Qt::PointingHandCursor);
    swapLine->addWidget(swap, 0);
    swapLine->addStretch(1);
    layout->addWidget(swapRow);
    connect(swap, &QPushButton::clicked, this, [this] { SwapOperands(); });

    auto* opTitle = new QLabel(QStringLiteral("集合运算"), page);
    opTitle->setProperty("prototypeFieldLabel", true);
    layout->addWidget(opTitle);
    auto* opRow = new QWidget(page);
    auto* opLine = new QHBoxLayout(opRow);
    opLine->setContentsMargins(0, 0, 0, 0);
    opLine->setSpacing(6);
    auto* group = new QButtonGroup(page);
    group->setExclusive(true);
    const QList<QPair<QString, QString>> operations{{"union", "并集"},
        {"intersection", "交集"}, {"difference", "差集"}};
    QVector<QToolButton*> setButtons;
    for (const auto& operation : operations) {
        auto* button = new QToolButton(opRow);
        button->setObjectName(QStringLiteral("roi-tools-set-") + operation.first);
        button->setText(operation.second);
        button->setCheckable(true);
        button->setProperty("uiMode", true);
        button->setProperty("roiOpValue", operation.first);
        button->setMinimumHeight(26);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        button->setCursor(Qt::PointingHandCursor);
        group->addButton(button);
        opLine->addWidget(button, 1);
        setButtons.append(button);
        connect(button, &QAbstractButton::clicked, this, [this, value = operation.first] {
            m_opValues.insert(QStringLiteral("set"), value);
            UpdateExpression();
        });
        if (operation.first == QLatin1String("union")) button->setChecked(true);
    }
    opRow->setStyleSheet(RoiToolsModeButtonStyleSheet());
    layout->addWidget(opRow);
    m_opButtons.insert(QStringLiteral("set"), setButtons);
    m_opValues.insert(QStringLiteral("set"), QStringLiteral("union"));

    m_expression = new QLabel(page);
    m_expression->setObjectName(QStringLiteral("roi-tools-expression"));
    m_expression->setProperty("roiToolsExpression", true);
    m_expression->setWordWrap(true);
    layout->addWidget(m_expression);
    layout->addStretch(1);
    return page;
}

QWidget* RoiToolsDialog::BuildInputTab(const QString& family, const QString& hint,
    const QList<QPair<QString, QString>>& operations)
{
    auto* page = new QWidget(this);
    page->setObjectName(QStringLiteral("roi-tools-page-") + family);
    page->setProperty("roiFamily", family);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);
    auto* hintLabel = new QLabel(hint, page);
    hintLabel->setProperty("mutedText", true);
    hintLabel->setWordWrap(true);
    layout->addWidget(hintLabel);

    auto* inputRow = new QWidget(page);
    auto* inputLine = new QHBoxLayout(inputRow);
    inputLine->setContentsMargins(0, 0, 0, 0);
    inputLine->setSpacing(6);
    auto* label = new QLabel(QStringLiteral("输入 ROI"), inputRow);
    label->setProperty("prototypeFieldLabel", true);
    auto* combo = new QComboBox(inputRow);
    combo->setObjectName(QStringLiteral("roi-tools-input-") + family);
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setMinimumContentsLength(8);
    combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto* fill = new QPushButton(QStringLiteral("从场景树当前选中填入"), inputRow);
    fill->setObjectName(QStringLiteral("roi-tools-fill-input-") + family);
    fill->setProperty("uiCompact", true);
    fill->setCursor(Qt::PointingHandCursor);
    inputLine->addWidget(label, 0);
    inputLine->addWidget(combo, 1);
    inputLine->addWidget(fill, 0);
    layout->addWidget(inputRow);
    m_inputs.insert(family, combo);
    connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
        [this](int) { UpdateExpression(); });
    connect(fill, &QPushButton::clicked, this, [this, family] {
        if (auto* target = m_inputs.value(family))
            if (auto* browser = m_window ? m_window->GetObjectBrowser() : nullptr) {
                const auto context = browser->GetSelectionContext();
                QStringList candidates;
                if (!context.primaryRef.isEmpty()) candidates << context.primaryRef;
                candidates << context.selectedRefs;
                for (const auto& ref : candidates) {
                    const int index = target->findData(ref);
                    if (index < 0) continue;
                    target->setCurrentIndex(index);
                    UpdateExpression();
                    SetStatus(QString(), false);
                    return;
                }
                SetStatus(QStringLiteral("场景树没有选中可用的 ROI。"), true);
            }
    });

    if (!operations.isEmpty()) {
        auto* opTitle = new QLabel(QStringLiteral("运算方式"), page);
        opTitle->setProperty("prototypeFieldLabel", true);
        layout->addWidget(opTitle);
        auto* opRow = new QWidget(page);
        QGridLayout* opGrid = nullptr;
        QHBoxLayout* opLine = nullptr;
        if (operations.size() > 3) {
            // 形态学 6 枚 = 3×2、连通分量 5 枚 = 3×2；3 列均分避免横向撑宽页签。
            opGrid = new QGridLayout(opRow);
            opGrid->setContentsMargins(0, 0, 0, 0);
            opGrid->setHorizontalSpacing(5);
            opGrid->setVerticalSpacing(5);
            for (int column = 0; column < 3; ++column) opGrid->setColumnStretch(column, 1);
        } else {
            opLine = new QHBoxLayout(opRow);
            opLine->setContentsMargins(0, 0, 0, 0);
            opLine->setSpacing(5);
        }
        auto* group = new QButtonGroup(page);
        group->setExclusive(true);
        const auto prefix = family == QLatin1String("morphology")
            ? QStringLiteral("roi-tools-morph-") : QStringLiteral("roi-tools-component-");
        QVector<QToolButton*> buttons;
        for (const auto& operation : operations) {
            auto* button = new QToolButton(opRow);
            button->setObjectName(prefix + operation.first);
            button->setText(operation.second);
            button->setCheckable(true);
            button->setProperty("uiMode", true);
            button->setProperty("roiOpValue", operation.first);
            button->setMinimumHeight(26);
            button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
            button->setCursor(Qt::PointingHandCursor);
            group->addButton(button);
            if (opGrid) {
                const int index = buttons.size();
                opGrid->addWidget(button, index / 3, index % 3);
            } else {
                opLine->addWidget(button, 1);
            }
            buttons.append(button);
            connect(button, &QAbstractButton::clicked, this,
                [this, family, value = operation.first] {
                    m_opValues.insert(family, value);
                    UpdateExpression();
                    UpdateParameterVisibility();
                });
            if (buttons.size() == 1) button->setChecked(true);
        }
        opRow->setStyleSheet(RoiToolsModeButtonStyleSheet());
        layout->addWidget(opRow);
        m_opButtons.insert(family, buttons);
        m_opValues.insert(family, operations.first().first);
    } else {
        m_opValues.insert(family, family);
    }
    auto* params = BuildParameterBlock(page, family);
    if (params) layout->addWidget(params);
    layout->addStretch(1);
    return page;
}

QWidget* RoiToolsDialog::BuildParameterBlock(QWidget* parent, const QString& family)
{
    auto* holder = new QWidget(parent);
    holder->setObjectName(QStringLiteral("roi-tools-params-") + family);
    auto* layout = new QVBoxLayout(holder);
    layout->setContentsMargins(0, 4, 0, 0);
    layout->setSpacing(4);

    const auto addRow = [this, holder, layout](const QString& fieldId, const QString& label,
            QWidget* control) {
        auto* row = new QWidget(holder);
        auto* line = new QHBoxLayout(row);
        line->setContentsMargins(0, 0, 0, 0);
        line->setSpacing(6);
        if (!label.isEmpty()) {
            auto* caption = new QLabel(label, row);
            caption->setProperty("prototypeFieldLabel", true);
            caption->setMinimumWidth(104);
            line->addWidget(caption, 0);
        }
        control->setParent(row);
        line->addWidget(control, 1);
        layout->addWidget(row);
        m_paramRows.insert(fieldId, row);
    };
    const auto addEdit = [this](QWidget* owner, const QString& fieldId, const QString& objectName) {
        auto* edit = new QLineEdit(owner);
        edit->setObjectName(objectName);
        edit->setMinimumWidth(0);
        m_paramEdits.insert(fieldId, edit);
        return edit;
    };
    const auto addCombo = [this](QWidget* owner, const QString& fieldId, const QString& objectName,
            const QList<QPair<QString, QString>>& options) {
        auto* combo = new QComboBox(owner);
        combo->setObjectName(objectName);
        combo->setMinimumWidth(0);
        for (const auto& option : options) combo->addItem(option.first, option.second);
        m_paramCombos.insert(fieldId, combo);
        return combo;
    };
    const auto addCheck = [this](QWidget* owner, const QString& fieldId, const QString& text,
            const QString& objectName) {
        auto* check = new QCheckBox(text, owner);
        check->setObjectName(objectName);
        m_paramChecks.insert(fieldId, check);
        return check;
    };

    if (family == QLatin1String("morphology")) {
        addRow(QStringLiteral("roi-morph-radius"), QStringLiteral("半径 / mm"),
            addEdit(holder, QStringLiteral("roi-morph-radius"),
                QStringLiteral("roi-tools-morph-radius")));
        addRow(QStringLiteral("roi-morph-unit"), QStringLiteral("半径单位"),
            addCombo(holder, QStringLiteral("roi-morph-unit"),
                QStringLiteral("roi-tools-morph-unit"),
                {{QStringLiteral("毫米"), QStringLiteral("Millimetres")},
                    {QStringLiteral("体素"), QStringLiteral("Voxels")}}));
        addRow(QStringLiteral("roi-morph-kernel"), QStringLiteral("结构元"),
            addCombo(holder, QStringLiteral("roi-morph-kernel"),
                QStringLiteral("roi-tools-morph-kernel"),
                {{QStringLiteral("球体核"), QStringLiteral("Sphere")},
                    {QStringLiteral("立方体核"), QStringLiteral("Box")}}));
        addRow(QStringLiteral("roi-refine-search"), QStringLiteral("细化搜索距离 / mm"),
            addEdit(holder, QStringLiteral("roi-refine-search"),
                QStringLiteral("roi-tools-refine-search")));
        addRow(QStringLiteral("roi-refine-edge"), QStringLiteral("梯度阈值"),
            addEdit(holder, QStringLiteral("roi-refine-edge"),
                QStringLiteral("roi-tools-refine-edge")));
        addRow(QStringLiteral("roi-smooth-strength"), QStringLiteral("平滑强度"),
            addEdit(holder, QStringLiteral("roi-smooth-strength"),
                QStringLiteral("roi-tools-smooth-strength")));
    } else if (family == QLatin1String("components")) {
        addRow(QStringLiteral("roi-component-connectivity"), QStringLiteral("连通方式"),
            addCombo(holder, QStringLiteral("roi-component-connectivity"),
                QStringLiteral("roi-tools-component-connectivity"),
                {{QStringLiteral("6 邻接"), QStringLiteral("Faces")},
                    {QStringLiteral("26 邻接"), QStringLiteral("Full")}}));
        addRow(QStringLiteral("roi-component-minimum"), QStringLiteral("最小分量体积 / mm³"),
            addEdit(holder, QStringLiteral("roi-component-minimum"),
                QStringLiteral("roi-tools-component-minimum")));
        addRow(QStringLiteral("roi-component-hole"), QStringLiteral("最大填孔体积 / mm³"),
            addEdit(holder, QStringLiteral("roi-component-hole"),
                QStringLiteral("roi-tools-component-hole")));
        addRow(QStringLiteral("roi-component-labels"), QStringLiteral("保留的分量标签"),
            addEdit(holder, QStringLiteral("roi-component-labels"),
                QStringLiteral("roi-tools-component-labels")));
        addRow(QStringLiteral("roi-component-keep-input"), QString(),
            addCheck(holder, QStringLiteral("roi-component-keep-input"),
                QStringLiteral("保留原区域"),
                QStringLiteral("roi-tools-component-keep-input")));
    } else if (family == QLatin1String("invert")) {
        auto* domain = addCombo(holder, QStringLiteral("roi-invert-domain"),
            QStringLiteral("roi-tools-invert-domain"), {});
        addRow(QStringLiteral("roi-invert-domain"), QStringLiteral("允许范围"), domain);
    } else if (family == QLatin1String("transform")) {
        auto* matrixRow = new QWidget(holder);
        auto* matrixBox = new QVBoxLayout(matrixRow);
        matrixBox->setContentsMargins(0, 0, 0, 0);
        matrixBox->setSpacing(3);
        auto* caption = new QLabel(QStringLiteral("数据到目标变换（4 × 4）"), matrixRow);
        caption->setProperty("prototypeFieldLabel", true);
        m_transformMatrix = new QPlainTextEdit(matrixRow);
        m_transformMatrix->setObjectName(QStringLiteral("roi-tools-transform-matrix"));
        m_transformMatrix->setFixedHeight(76);
        m_transformMatrix->setLineWrapMode(QPlainTextEdit::NoWrap);
        m_transformMatrix->setTabChangesFocus(true);
        matrixBox->addWidget(caption);
        matrixBox->addWidget(m_transformMatrix);
        layout->addWidget(matrixRow);
        m_paramRows.insert(QStringLiteral("roi-transform-matrix"), matrixRow);
        addRow(QStringLiteral("roi-transform-rasterize"), QString(),
            addCheck(holder, QStringLiteral("roi-transform-rasterize"),
                QStringLiteral("显式按目标网格重采样"),
                QStringLiteral("roi-tools-transform-rasterize")));
    }
    return holder;
}

void RoiToolsDialog::SyncParametersFromPage()
{
    auto* page = Page();
    if (!page) return;
    const auto textOf = [page](const QString& fieldId) {
        auto* edit = page->findChild<QLineEdit*>(fieldId);
        return edit ? edit->text() : QString();
    };
    for (auto it = m_paramEdits.cbegin(); it != m_paramEdits.cend(); ++it)
        it.value()->setText(textOf(it.key()));
    const auto selectMode = [this, page](const QString& fieldId) {
        auto* combo = m_paramCombos.value(fieldId);
        if (!combo) return;
        const auto value = page->GetFieldValueForTest(fieldId).toString();
        if (value.isEmpty()) return;
        const int index = combo->findData(value);
        if (index >= 0) combo->setCurrentIndex(index);
    };
    selectMode(QStringLiteral("roi-morph-unit"));
    selectMode(QStringLiteral("roi-morph-kernel"));
    selectMode(QStringLiteral("roi-component-connectivity"));
    if (auto* domain = m_paramCombos.value(QStringLiteral("roi-invert-domain"))) {
        auto* edit = page->findChild<QLineEdit*>(QStringLiteral("roi-invert-domain"));
        const auto ref = edit ? edit->property("refId").toString() : QString();
        const int index = ref.isEmpty() ? 0 : domain->findData(ref);
        domain->setCurrentIndex(index >= 0 ? index : 0);
    }
    if (m_transformMatrix) {
        auto* matrix = page->findChild<QPlainTextEdit*>(QStringLiteral("roi-transform-matrix"));
        m_transformMatrix->setPlainText(matrix ? matrix->toPlainText() : QString());
    }
    for (auto it = m_paramChecks.cbegin(); it != m_paramChecks.cend(); ++it) {
        auto* check = page->findChild<QCheckBox*>(it.key());
        if (check) it.value()->setChecked(check->isChecked());
    }
    // 参数镜像登记为可见镜像：右栏/测试对已隐藏规范字段调用 RevealField 时，
    // 弹窗打开期间能定位到这里的同名参数控件，回写仍走 SetFieldText 同一提交链。
    for (auto it = m_paramEdits.cbegin(); it != m_paramEdits.cend(); ++it)
        page->RegisterVisibleMirror(it.key(), it.value());
    for (auto it = m_paramCombos.cbegin(); it != m_paramCombos.cend(); ++it)
        page->RegisterVisibleMirror(it.key(), it.value());
    for (auto it = m_paramChecks.cbegin(); it != m_paramChecks.cend(); ++it)
        page->RegisterVisibleMirror(it.key(), it.value());
    if (m_transformMatrix)
        page->RegisterVisibleMirror(QStringLiteral("roi-transform-matrix"), m_transformMatrix);
}

void RoiToolsDialog::UpdateParameterVisibility()
{
    const auto family = CurrentFamily();
    const auto operation = CurrentOperation();
    const auto show = [this](const QString& fieldId, bool visible) {
        if (auto* row = m_paramRows.value(fieldId)) row->setVisible(visible);
    };
    if (family == QLatin1String("morphology")) {
        const bool kernel = operation == QLatin1String("dilate")
            || operation == QLatin1String("erode") || operation == QLatin1String("open")
            || operation == QLatin1String("close");
        const bool refine = operation == QLatin1String("refinement");
        const bool smooth = operation == QLatin1String("smoothing");
        show(QStringLiteral("roi-morph-radius"), kernel);
        show(QStringLiteral("roi-morph-unit"), kernel);
        show(QStringLiteral("roi-morph-kernel"), kernel);
        show(QStringLiteral("roi-refine-search"), refine);
        show(QStringLiteral("roi-refine-edge"), refine);
        show(QStringLiteral("roi-smooth-strength"), smooth);
    } else if (family == QLatin1String("components")) {
        show(QStringLiteral("roi-component-connectivity"), true);
        show(QStringLiteral("roi-component-minimum"),
            operation == QLatin1String("removeSmall"));
        show(QStringLiteral("roi-component-hole"), operation == QLatin1String("fillHoles"));
        show(QStringLiteral("roi-component-labels"), operation == QLatin1String("keepSelected"));
        show(QStringLiteral("roi-component-keep-input"), operation == QLatin1String("split"));
    } else if (family == QLatin1String("invert")) {
        show(QStringLiteral("roi-invert-domain"), true);
    } else if (family == QLatin1String("transform")) {
        show(QStringLiteral("roi-transform-matrix"), true);
        show(QStringLiteral("roi-transform-rasterize"), true);
    }
}

bool RoiToolsDialog::WriteParametersToPage(QString* error)
{
    auto* page = Page();
    if (!page) {
        if (error) *error = QStringLiteral("ROI 页尚未就绪。");
        return false;
    }
    const auto family = CurrentFamily();
    const auto fail = [error](const QString& text) {
        if (error) *error = text;
        return false;
    };
    const auto writeText = [&](const QString& fieldId) -> bool {
        auto* edit = m_paramEdits.value(fieldId);
        if (!edit) return true;
        if (!page->SetFieldText(fieldId, edit->text().trimmed()))
            return fail(QStringLiteral("无法写入参数 %1。").arg(fieldId));
        return true;
    };
    const auto writeMode = [&](const QString& fieldId) -> bool {
        auto* combo = m_paramCombos.value(fieldId);
        if (!combo) return true;
        const auto value = combo->currentData().toString();
        if (value.isEmpty()) return true;
        return ClickPageMode(fieldId + QLatin1Char('-') + value, error);
    };
    const auto writeCheck = [&](const QString& fieldId) -> bool {
        auto* check = m_paramChecks.value(fieldId);
        if (!check) return true;
        if (!page->SetFieldChecked(fieldId, check->isChecked()))
            return fail(QStringLiteral("无法写入参数 %1。").arg(fieldId));
        return true;
    };
    if (family == QLatin1String("morphology")) {
        if (!writeText(QStringLiteral("roi-morph-radius"))) return false;
        if (!writeMode(QStringLiteral("roi-morph-unit"))) return false;
        if (!writeMode(QStringLiteral("roi-morph-kernel"))) return false;
        if (!writeText(QStringLiteral("roi-refine-search"))) return false;
        if (!writeText(QStringLiteral("roi-refine-edge"))) return false;
        if (!writeText(QStringLiteral("roi-smooth-strength"))) return false;
    } else if (family == QLatin1String("components")) {
        if (!writeMode(QStringLiteral("roi-component-connectivity"))) return false;
        if (!writeText(QStringLiteral("roi-component-minimum"))) return false;
        if (!writeText(QStringLiteral("roi-component-hole"))) return false;
        if (!writeText(QStringLiteral("roi-component-labels"))) return false;
        if (!writeCheck(QStringLiteral("roi-component-keep-input"))) return false;
    } else if (family == QLatin1String("invert")) {
        auto* domain = m_paramCombos.value(QStringLiteral("roi-invert-domain"));
        if (domain && !page->SetFieldText(QStringLiteral("roi-invert-domain"),
                domain->currentData().toString()))
            return fail(QStringLiteral("无法写入允许范围。"));
    } else if (family == QLatin1String("transform")) {
        if (m_transformMatrix
            && !page->SetFieldText(QStringLiteral("roi-transform-matrix"),
                m_transformMatrix->toPlainText().trimmed()))
            return fail(QStringLiteral("无法写入变换矩阵。"));
        if (!writeCheck(QStringLiteral("roi-transform-rasterize"))) return false;
    }
    return true;
}

void RoiToolsDialog::FillDomainCombo(const QVector<Choice>& choices)
{
    auto* combo = m_paramCombos.value(QStringLiteral("roi-invert-domain"));
    if (!combo) return;
    const auto keep = combo->currentData().toString();
    const QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem(QStringLiteral("不限（整幅数据）"), QString());
    for (const auto& choice : choices)
        combo->addItem(choice.name.isEmpty() ? choice.ref : choice.name, choice.ref);
    const int index = keep.isEmpty() ? 0 : combo->findData(keep);
    combo->setCurrentIndex(index >= 0 ? index : 0);
}

void RoiToolsDialog::showEvent(QShowEvent* event)
{
    VgmaxDialog::showEvent(event);
    RefreshChoices();
    SyncFromPage();
}

QVector<RoiToolsDialog::Choice> RoiToolsDialog::CollectChoices() const
{
    QVector<Choice> choices;
    if (!m_window) return choices;
    const auto session = m_window->GetHostSession();
    if (!session) return choices;
    const auto input = session->GetImageDescriptor();
    if (!input) return choices;
    const auto currentSource = GetRefText(input->dataRevision);
    QSet<QString> published;
    const auto graph = m_window->GetObjects();
    for (const auto& value : graph.value(QStringLiteral("nodes")).toArray()) {
        const auto node = value.toObject();
        if (node.value(QStringLiteral("parentKey")).toString() == QLatin1String("roi"))
            published.insert(node.value(QStringLiteral("ref")).toString());
    }
    for (const auto& roi : session->GetRoiDescriptors(true)) {
        if (roi.metadata.isArchived) continue;
        const auto ref = GetRefText(roi.revision);
        if (ref.isEmpty()) continue;
        // 运算要求 ROI 与当前输入修订同源；只列可直接参与运算的当前数据集 ROI。
        if (!currentSource.isEmpty() && GetRefText(roi.definition.source) != currentSource) continue;
        // 场景树发布目录用于快速确认已发布 ROI；树刷新可能晚于会话目录，
        // 因此以会话目录为准，避免刚创建的 ROI 在下拉列表中短暂缺失。
        if (!published.isEmpty() && !published.contains(ref))
            std::cout << "ROI_TOOLS_CHOICE_PENDING ref=" << ref.toStdString() << '\n';
        choices.append(Choice{ref, QString::fromStdString(roi.metadata.name)});
    }
    // 场景树已发布的 ROI 排在前面；其余按名称排序，保证下拉列表与树一致且稳定。
    std::stable_sort(choices.begin(), choices.end(),
        [&published](const Choice& first, const Choice& second) {
            const bool firstPublished = published.contains(first.ref);
            const bool secondPublished = published.contains(second.ref);
            if (firstPublished != secondPublished) return firstPublished;
            return first.name.localeAwareCompare(second.name) < 0;
        });
    return choices;
}

PrototypePage* RoiToolsDialog::Page() const
{
    if (!m_window) return nullptr;
    return dynamic_cast<PrototypePage*>(m_window->GetPageWidget(QStringLiteral("roi")));
}

QString RoiToolsDialog::CurrentFamily() const
{
    if (!m_tabs || !m_tabs->currentWidget()) return QStringLiteral("set");
    const auto family = m_tabs->currentWidget()->property("roiFamily").toString();
    return family.isEmpty() ? QStringLiteral("set") : family;
}

QString RoiToolsDialog::CurrentOperation() const
{
    const auto family = CurrentFamily();
    return m_opValues.value(family, family);
}

QComboBox* RoiToolsDialog::CurrentInputCombo() const
{
    return m_inputs.value(CurrentFamily());
}

QString RoiToolsDialog::OperandRef(QComboBox* combo)
{
    return combo ? combo->currentData().toString() : QString();
}

QString RoiToolsDialog::OperandName(QComboBox* combo)
{
    return combo ? combo->currentText() : QString();
}

void RoiToolsDialog::FillCombo(QComboBox* combo, const QVector<Choice>& choices,
    const QString& keepRef)
{
    if (!combo) return;
    const QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem(QStringLiteral("— 请选择 ROI —"), QString());
    for (const auto& choice : choices)
        combo->addItem(choice.name.isEmpty() ? choice.ref : choice.name, choice.ref);
    const int index = keepRef.isEmpty() ? -1 : combo->findData(keepRef);
    combo->setCurrentIndex(index >= 0 ? index : 0);
}

void RoiToolsDialog::RefreshChoices()
{
    if (!m_a) return;
    const auto choices = CollectChoices();
    QStringList signature;
    for (const auto& choice : choices) signature << choice.ref;
    if (m_choicesInitialized && SameStringList(signature, m_choiceSignature)) return;
    m_choicesInitialized = true;
    m_choiceSignature = signature;
    FillCombo(m_a, choices, OperandRef(m_a));
    FillCombo(m_b, choices, OperandRef(m_b));
    for (auto it = m_inputs.begin(); it != m_inputs.end(); ++it)
        FillCombo(it.value(), choices, OperandRef(it.value()));
    FillDomainCombo(choices);
    UpdateExpression();
}

void RoiToolsDialog::SelectTab(const QString& family)
{
    if (!m_tabs) return;
    for (int index = 0; index < m_tabs->count(); ++index) {
        auto* widget = m_tabs->widget(index);
        if (widget && widget->property("roiFamily").toString() == family) {
            m_tabs->setCurrentIndex(index);
            return;
        }
    }
    m_tabs->setCurrentIndex(0);
}

void RoiToolsDialog::SetTabForTest(const QString& family)
{
    SelectTab(family);
    UpdateExpression();
    UpdateParameterVisibility();
}

void RoiToolsDialog::SyncFromPage()
{
    RefreshChoices();
    auto* page = Page();
    if (!page) {
        SetStatus(QStringLiteral("ROI 页尚未就绪，请先打开 ROI 页。"), true);
        return;
    }
    SetStatus(QString(), false);
    auto family = page->GetFieldValueForTest(QStringLiteral("roi-op-family")).toString();
    if (family.isEmpty()) {
        const auto legacy = page->GetFieldValueForTest(QStringLiteral("roi-family")).toString();
        if (QStringList{"set", "morphology", "components", "invert", "transform"}.contains(legacy))
            family = legacy;
    }
    if (family.isEmpty()) family = QStringLiteral("set");
    SelectTab(family);
    const auto refOf = [page](const QString& id) {
        auto* edit = page->findChild<QLineEdit*>(id);
        if (!edit) return QString();
        const auto ref = edit->property("refId").toString();
        return ref.isEmpty() ? QString() : ref;
    };
    const auto selectRef = [](QComboBox* combo, const QString& ref) {
        if (!combo || ref.isEmpty()) return;
        const int index = combo->findData(ref);
        if (index >= 0) combo->setCurrentIndex(index);
    };
    selectRef(m_a, refOf(QStringLiteral("roi-operand-a")));
    selectRef(m_b, refOf(QStringLiteral("roi-operand-b")));
    const QHash<QString, QString> inputFields{{QStringLiteral("morphology"), QStringLiteral("roi-morph-input")},
        {QStringLiteral("components"), QStringLiteral("roi-component-input")},
        {QStringLiteral("invert"), QStringLiteral("roi-invert-input")},
        {QStringLiteral("transform"), QStringLiteral("roi-transform-input")}};
    for (auto it = inputFields.cbegin(); it != inputFields.cend(); ++it)
        selectRef(m_inputs.value(it.key()), refOf(it.value()));
    const QHash<QString, QString> opFields{{QStringLiteral("set"), QStringLiteral("roi-set-operation")},
        {QStringLiteral("morphology"), QStringLiteral("roi-morph-operation")},
        {QStringLiteral("components"), QStringLiteral("roi-component-operation")}};
    const auto opField = opFields.constFind(family);
    if (opField != opFields.cend()) {
        const auto value = page->GetFieldValueForTest(opField.value()).toString();
        if (!value.isEmpty()) m_opValues.insert(family, value);
    }
    for (auto it = m_opButtons.cbegin(); it != m_opButtons.cend(); ++it) {
        const auto value = m_opValues.value(it.key());
        for (auto* button : it.value())
            button->setChecked(!value.isEmpty()
                && button->property("roiOpValue").toString() == value);
    }
    SetOutputModeForTest(page->GetFieldValueForTest(QStringLiteral("roi-output-mode"))
        .toString(QStringLiteral("CreateNew")));
    SyncParametersFromPage();
    UpdateParameterVisibility();
    UpdateExpression();
}

void RoiToolsDialog::SetOperandForTest(const QString& which, const QString& ref)
{
    auto* combo = which == QLatin1String("b") ? m_b : m_a;
    if (!combo) return;
    const int index = combo->findData(ref);
    if (index >= 0) combo->setCurrentIndex(index);
    UpdateExpression();
}

void RoiToolsDialog::SetOutputModeForTest(const QString& mode)
{
    const bool update = mode == QLatin1String("UpdateTarget");
    if (m_outputUpdate) m_outputUpdate->setChecked(update);
    if (m_outputNew) m_outputNew->setChecked(!update);
}

QString RoiToolsDialog::GetExpressionForTest() const
{
    return m_expression ? m_expression->text() : QString();
}

QString RoiToolsDialog::GetOperandRefForTest(const QString& which) const
{
    return OperandRef(which == QLatin1String("b") ? m_b : m_a);
}

QString RoiToolsDialog::GetFamilyForTest() const
{
    return CurrentFamily();
}

QJsonObject RoiToolsDialog::GetStateForTest() const
{
    QJsonObject state;
    state.insert(QStringLiteral("family"), CurrentFamily());
    state.insert(QStringLiteral("operation"), CurrentOperation());
    state.insert(QStringLiteral("a"), OperandRef(m_a));
    state.insert(QStringLiteral("b"), OperandRef(m_b));
    state.insert(QStringLiteral("aName"), OperandName(m_a));
    state.insert(QStringLiteral("bName"), OperandName(m_b));
    state.insert(QStringLiteral("expression"), GetExpressionForTest());
    state.insert(QStringLiteral("output"),
        m_outputUpdate && m_outputUpdate->isChecked()
            ? QStringLiteral("UpdateTarget") : QStringLiteral("CreateNew"));
    state.insert(QStringLiteral("choices"), m_a ? m_a->count() - 1 : 0);
    state.insert(QStringLiteral("color"), m_color.name(QColor::HexRgb));
    state.insert(QStringLiteral("nonModal"), !isModal());
    return state;
}

void RoiToolsDialog::UpdateExpression()
{
    if (!m_expression) return;
    const auto family = CurrentFamily();
    QString text;
    if (family == QLatin1String("set")) {
        const auto operation = CurrentOperation();
        const auto symbol = operation == QLatin1String("intersection") ? QStringLiteral("∩")
            : operation == QLatin1String("difference") ? QStringLiteral("−")
            : QStringLiteral("∪");
        const auto a = OperandName(m_a);
        const auto b = OperandName(m_b);
        text = (a.isEmpty() || b.isEmpty())
            ? QStringLiteral("结果 = A %1 B（请选择 A 与 B）").arg(symbol)
            : QStringLiteral("结果 = %1 %2 %3").arg(a, symbol, b);
    } else {
        const auto input = OperandName(CurrentInputCombo());
        const auto name = input.isEmpty() ? QStringLiteral("请选择输入 ROI") : input;
        if (family == QLatin1String("invert"))
            text = QStringLiteral("结果 = 反选（%1）").arg(name);
        else if (family == QLatin1String("transform"))
            text = QStringLiteral("结果 = 坐标变换（%1）").arg(name);
        else
            text = QStringLiteral("结果 = %1（%2）")
                .arg(OperationTitle(family, CurrentOperation()), name);
    }
    m_expression->setText(text);
}

void RoiToolsDialog::UpdateSwatch()
{
    if (!m_colorPreview) return;
    const auto audit = VgmaxDialog::AuditColor(m_color);
    m_colorPreview->setStyleSheet(QStringLiteral(
        "QLabel#roi-tools-color-preview { background:rgba(%1,%2,%3,%4);"
        " border:1px solid %5; border-radius:2px; }")
        .arg(audit.red()).arg(audit.green()).arg(audit.blue())
        .arg(QString::number(m_color.alphaF(), 'f', 3))
        .arg(AuditHex(IndustrialDarkTokens().divider)));
    m_colorPreview->setToolTip(m_color.name(QColor::HexRgb));
}

void RoiToolsDialog::FillFromTree(bool forB)
{
    auto* combo = forB ? m_b : m_a;
    if (!combo) return;
    auto* browser = m_window ? m_window->GetObjectBrowser() : nullptr;
    if (!browser) {
        SetStatus(QStringLiteral("场景树不可用。"), true);
        return;
    }
    const auto context = browser->GetSelectionContext();
    QStringList candidates;
    if (!context.primaryRef.isEmpty()) candidates << context.primaryRef;
    candidates << context.selectedRefs;
    const auto exclude = forB ? OperandRef(m_a) : QString();
    for (const auto& ref : candidates) {
        if (ref.isEmpty() || ref == exclude) continue;
        const int index = combo->findData(ref);
        if (index < 0) continue;
        combo->setCurrentIndex(index);
        UpdateExpression();
        SetStatus(QString(), false);
        return;
    }
    SetStatus(forB ? QStringLiteral("场景树没有可填入 B 的 ROI。")
                   : QStringLiteral("场景树没有可填入 A 的 ROI。"), true);
}

void RoiToolsDialog::SwapOperands()
{
    if (!m_a || !m_b) return;
    const int first = m_a->currentIndex();
    const int second = m_b->currentIndex();
    {
        const QSignalBlocker firstBlocker(m_a);
        const QSignalBlocker secondBlocker(m_b);
        m_a->setCurrentIndex(second);
        m_b->setCurrentIndex(first);
    }
    UpdateExpression();
}

bool RoiToolsDialog::ClickPageMode(const QString& objectName, QString* error)
{
    auto* page = Page();
    if (!page) {
        if (error) *error = QStringLiteral("ROI 页尚未就绪。");
        return false;
    }
    auto* button = page->findChild<QAbstractButton*>(objectName);
    if (!button) {
        if (error) *error = QStringLiteral("未找到页面控件 %1。").arg(objectName);
        return false;
    }
    if (!button->isEnabled()) {
        if (error) *error = QStringLiteral("页面控件 %1 当前不可用。").arg(objectName);
        return false;
    }
    // 可取消的模式按钮再次点击会取消选择；已选中时保持原值。
    if (!button->isCheckable() || !button->isChecked()) button->click();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
    return true;
}

bool RoiToolsDialog::WriteOutputModeToPage(QString* error)
{
    auto* page = Page();
    if (!page) {
        if (error) *error = QStringLiteral("ROI 页尚未就绪。");
        return false;
    }
    const auto mode = m_outputUpdate && m_outputUpdate->isChecked()
        ? QStringLiteral("UpdateTarget") : QStringLiteral("CreateNew");
    if (mode == QLatin1String("UpdateTarget")) {
        const auto target = CurrentFamily() == QLatin1String("set")
            ? OperandRef(m_a) : OperandRef(CurrentInputCombo());
        if (target.isEmpty()) {
            if (error) *error = QStringLiteral("更新已有需要先选择目标 ROI。");
            return false;
        }
        if (!page->SetFieldText(QStringLiteral("roi-edit-target"), target)) {
            if (error) *error = QStringLiteral("无法写入更新目标。");
            return false;
        }
    }
    return ClickPageMode(QStringLiteral("roi-output-mode-") + mode, error);
}

bool RoiToolsDialog::ApplyOperation(QString* error)
{
    const auto fail = [this, error](const QString& text) {
        if (error) *error = text;
        SetStatus(text, true);
        return false;
    };
    auto* page = Page();
    if (!page) return fail(QStringLiteral("ROI 页尚未就绪。"));
    if (page->GetFieldValueForTest(QStringLiteral("roi-task")).toString(QStringLiteral("create"))
        != QLatin1String("create")) {
        QString clickError;
        if (!ClickPageMode(QStringLiteral("roi-task-create"), &clickError)) return fail(clickError);
    }
    const auto family = CurrentFamily();
    QString inputRef;
    if (family == QLatin1String("set")) {
        const auto a = OperandRef(m_a);
        const auto b = OperandRef(m_b);
        if (a.isEmpty() || b.isEmpty()) return fail(QStringLiteral("请先选择操作数 A 与 B。"));
        if (a == b) return fail(QStringLiteral("操作数 A 与 B 不能是同一个 ROI。"));
        if (!page->SetFieldText(QStringLiteral("roi-operand-a"), a)
            || !page->SetFieldText(QStringLiteral("roi-operand-b"), b))
            return fail(QStringLiteral("无法写入 ROI 操作数。"));
        // 集合运算实际消费树端输入集合；同步 A/B 与显式主 ROI（差集 A − B 的 base=A）。
        page->SetRoiInputs({OperandName(m_a), OperandName(m_b)}, {a, b}, a);
        QString clickError;
        if (!ClickPageMode(QStringLiteral("roi-op-family-set"), &clickError)) return fail(clickError);
        if (!ClickPageMode(QStringLiteral("roi-set-operation-") + CurrentOperation(), &clickError))
            return fail(clickError);
    } else {
        QString field;
        if (family == QLatin1String("morphology")) field = QStringLiteral("roi-morph-input");
        else if (family == QLatin1String("components")) field = QStringLiteral("roi-component-input");
        else if (family == QLatin1String("invert")) field = QStringLiteral("roi-invert-input");
        else if (family == QLatin1String("transform")) field = QStringLiteral("roi-transform-input");
        if (field.isEmpty()) return fail(QStringLiteral("未知运算类型。"));
        inputRef = OperandRef(CurrentInputCombo());
        if (inputRef.isEmpty()) return fail(QStringLiteral("请先选择输入 ROI。"));
        if (!page->SetFieldText(field, inputRef)) return fail(QStringLiteral("无法写入输入 ROI。"));
        QString clickError;
        if (!ClickPageMode(QStringLiteral("roi-op-family-") + family, &clickError))
            return fail(clickError);
        if (family == QLatin1String("morphology")
            && !ClickPageMode(QStringLiteral("roi-morph-operation-") + CurrentOperation(), &clickError))
            return fail(clickError);
        if (family == QLatin1String("components")
            && !ClickPageMode(QStringLiteral("roi-component-operation-") + CurrentOperation(), &clickError))
            return fail(clickError);
    }
    // 参数镜像与运算族/二级操作一同回写：先选族与操作，避免 when 过滤把参数行重置，
    // 再写半径/结构元/分量阈值/变换矩阵等规范字段，最后统一执行确认。
    QString paramError;
    if (!WriteParametersToPage(&paramError)) return fail(paramError);
    QString outputError;
    if (!WriteOutputModeToPage(&outputError)) return fail(outputError);
    if (!page->IsPageActionEnabled(QStringLiteral("roi-confirm")))
        return fail(QStringLiteral("当前参数不满足执行条件，请检查输入与输出方式。"));
    if (!page->InvokePageAction(QStringLiteral("roi-confirm")))
        return fail(QStringLiteral("无法执行 ROI 运算。"));
    SetStatus(QStringLiteral("已提交 ROI 运算，结果将出现在场景树。"), false);
    return true;
}

void RoiToolsDialog::OpenColorPicker()
{
    // 以工作台窗口为父：VgmaxDialog 才能登记截图叠层；取色器本身仍是非模态。
    QWidget* pickerParent = m_window ? static_cast<QWidget*>(m_window) : this;
    const QPointer<RoiToolsDialog> self(this);
    VgmaxColorPicker::ShowFor(pickerParent, m_color, false, [self](const QColor& color) {
        if (!self || !color.isValid()) return;
        self->m_color = color;
        self->UpdateSwatch();
        if (auto* page = self->Page()) {
            page->SetFieldVectorForTest(QStringLiteral("roi-colour"),
                QJsonArray{color.redF(), color.greenF(), color.blueF()});
            const auto ref = self->CurrentFamily() == QLatin1String("set")
                ? OperandRef(self->m_a) : OperandRef(self->CurrentInputCombo());
            if (!ref.isEmpty()) {
                auto* display = page->findChild<QLineEdit*>(QStringLiteral("roi-display-roi"));
                if (display && display->property("refId").toString().isEmpty())
                    page->SetFieldText(QStringLiteral("roi-display-roi"), ref);
            }
        }
        self->SetStatus(QStringLiteral("已更新 ROI 区域颜色。"), false);
    });
    SetStatus(QStringLiteral("已打开颜色选择器（非模态）。"), false);
}

RoiToolsDialog* ShowRoiToolsDialog(TestWindow& window)
{
    auto* dialog = dynamic_cast<RoiToolsDialog*>(
        window.findChild<QWidget*>(QStringLiteral("vgmaxRoiToolsDialog")));
    if (!dialog) {
        dialog = new RoiToolsDialog(window, &window);
        dialog->setAttribute(Qt::WA_DeleteOnClose, false);
    }
    dialog->RefreshChoices();
    dialog->SyncFromPage();
    dialog->show();
    dialog->raise();
    return dialog;
}

void WireRoiTools(TestWindow& window)
{
    RegisterExtensionStateHandler(HandleRoiExtensionState);
    const QPointer<TestWindow> guard(&window);
    PrototypePage::RegisterPageBuiltHook(QStringLiteral("roi"),
        [guard](PrototypePage& page) {
            if (!guard) return;
            DecorateRoiPage(*guard, page);
        });
    // Lane B 同时负责裁切页；仅用页面构建钩子做装饰，不改基座控件树定义。
    PrototypePage::RegisterPageBuiltHook(QStringLiteral("crop"),
        [](PrototypePage& page) { DecorateCropPage(page); });
}
} // namespace Manual
