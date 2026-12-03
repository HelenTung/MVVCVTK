// 测试用途：用场景节点选择对象，通过业务按钮直接分派请求并编辑紧凑参数。
#include "ModulePanel.h"
#if defined(MANUAL_PART)
#include "PartInput.h"
#endif
#include <iostream>
#include "Support/ColorLegendEditor.h"
#include "Support/ReferenceDataSource.h"
#include "Support/UiText.h"
#include "Support/ActionPolicy.h"
#include "Support/AlignedMenuStyle.h"
#include "Support/SceneNodes.h"
#include "Support/CatalogNodes.h"
#include "Support/SceneGraph.h"
#include "Support/PathInput.h"
#include "Support/ParameterEditor.h"
#include "Support/CsvFormat.h"
#include "Support/RoiSelection.h"
#include "Support/BusinessStep.h"
#include <QCheckBox>
#include <QAbstractButton>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QGroupBox>
#include <QGridLayout>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QSet>
#include <QHeaderView>
#include <QMenu>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QUrl>
#include <QHash>
#include <QStyle>
#include <QApplication>
#include <QScreen>
#include <QClipboard>
#include <QSplitter>
#include <QToolButton>
#include <QScrollBar>
#include <QTabWidget>
#include <QTabBar>
#include <QTimer>
#include <QResizeEvent>
#include <QSaveFile>
#include <atomic>
#include <future>
#include <algorithm>
namespace Manual {
namespace {
struct ReadTaskCancelled {};
struct ReadTaskExpired {};

bool SetsPrimaryOpacity(const QJsonObject& record)
{
    if (record["module"] != "View") return false;
    const auto action = record["action"].toString();
    const auto params = record["parameters"].toObject();
    return action == "SetVolumeVisible" || action == "SetContentVisible"
        || (action == "Set" && params["viewId"] == "primary-3d" && params["opacity"].isDouble());
}
}
class ModulePanel::ReadTask final {
public:
    using Clock=std::chrono::steady_clock;
    struct Timings final { Clock::time_point created=Clock::now(),started{},finished{}; };
    // 0=工作中，1=已接纳取消，2=完成/提交已开始，3=期限已到。
    std::shared_ptr<std::atomic_int> phase = std::make_shared<std::atomic_int>(0);
    std::shared_ptr<Timings> timings=std::make_shared<Timings>();
    std::future<QJsonObject> future;
    QTimer* timer = nullptr;
    ~ReadTask() { int running=0;phase->compare_exchange_strong(running,1);if(timer)delete timer;if(future.valid())future.wait(); }
};
ModulePanel::ModulePanel(TestContext context, QString name, QWidget* parent)
    : QWidget(parent), m_context(context), m_name(std::move(name))
{
    setAcceptDrops(true);
    m_statistics=new BusinessStatistics(this);m_statistics->hide();
    m_grayStatistics=new BusinessStatistics(this);m_grayStatistics->hide();
    auto* layout = new QVBoxLayout(this); layout->setContentsMargins(8,8,8,8); layout->setSpacing(8);
    auto* heading = new QHBoxLayout;
    auto* title = new QLabel(GetDisplayName(), this); title->setObjectName("moduleTitle"); title->setWordWrap(true); heading->addWidget(title,1);
    m_help = new QToolButton(this); m_help->setText("?"); m_help->setAccessibleName("使用说明"); m_help->setToolTip("展开当前模块的用途与使用说明。"); m_help->setCheckable(true); m_help->setObjectName("showOperationHelp"); heading->addWidget(m_help); layout->addLayout(heading);
    m_noticeLabel = new QLabel(this); m_noticeLabel->setObjectName("moduleNotice"); m_noticeLabel->setWordWrap(true); m_noticeLabel->hide();
    connect(m_help,&QToolButton::toggled,this,[this](bool visible){
        m_noticeLabel->setVisible((visible || m_entries.empty()) && !m_notice.isEmpty());
        m_hasRefreshed=false;RefreshWorkflow();
    });
    if(m_name=="Data"){auto* format=new QLabel("RAW · Float32 / UInt16 / Float16 · 小端 · X 轴最快",this);format->setObjectName("inputFormat");format->setWordWrap(true);layout->addWidget(format);}
    m_businessStage = new QLabel(this); m_businessStage->setObjectName("businessStage"); m_businessStage->setWordWrap(true); m_businessStage->hide();
    m_feedback=new QLabel(this);m_feedback->setObjectName("moduleFeedback");m_feedback->setWordWrap(true);
    m_feedback->setTextFormat(Qt::PlainText);m_feedback->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);
    m_feedback->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);m_feedback->hide();
    auto feedbackPolicy=m_feedback->sizePolicy();feedbackPolicy.setHeightForWidth(true);m_feedback->setSizePolicy(feedbackPolicy);
    m_businessSource = new QLabel(this); m_businessSource->setObjectName("businessInput"); m_businessSource->setWordWrap(false);
    m_businessSource->setTextFormat(Qt::PlainText);m_businessSource->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);m_businessSource->hide();
    m_businessDisplay = new QLabel(this);m_businessDisplay->setObjectName("businessDisplay");m_businessDisplay->setWordWrap(true);m_businessDisplay->hide();
    m_businessNext = new QLabel(this); m_businessNext->setObjectName("businessNext"); m_businessNext->setWordWrap(true);
    auto* commandFooter=new QWidget(this);commandFooter->setObjectName("businessCommandFooter");commandFooter->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);
    auto* footerLayout=new QVBoxLayout(commandFooter);footerLayout->setContentsMargins(0,8,0,0);footerLayout->setSpacing(6);footerLayout->setAlignment(Qt::AlignTop);
    footerLayout->addWidget(m_feedback);
    auto* primaryRow=new QHBoxLayout;primaryRow->setSpacing(6);footerLayout->addLayout(primaryRow);
    m_primary = new QPushButton(commandFooter); m_primary->setObjectName("businessPrimary"); m_primary->setProperty("primaryCommand",true); m_primary->setMinimumHeight(38); primaryRow->addWidget(m_primary,1);
    if(m_name=="Surface"){
        auto* preview=new QPushButton("预览",commandFooter);preview->setObjectName("previewSurface");primaryRow->insertWidget(0,preview);
        connect(preview,&QPushButton::clicked,this,[this]{SendBusinessAction("Preview");});
        auto* estimate=new QLabel("初始阈值尚未估计。",this);estimate->setObjectName("surfaceEstimateStatus");estimate->setWordWrap(true);layout->addWidget(estimate);
    }
    m_executionMessage = new QLabel(commandFooter); m_executionMessage->setObjectName("businessRecovery"); m_executionMessage->setWordWrap(true); m_executionMessage->hide(); footerLayout->addWidget(m_executionMessage);
    // 与 m_feedback 相同的高度换行契约：SetCommandHeight 需要按宽度计算可见行高度，
    // 否则长失败提示只按单行高度入账，底栏仍会把它裁掉。
    m_executionMessage->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    auto executionPolicy=m_executionMessage->sizePolicy();executionPolicy.setHeightForWidth(true);
    m_executionMessage->setSizePolicy(executionPolicy);
    m_viewReport=new QPushButton("查看结果明细",commandFooter);m_viewReport->setObjectName("viewBusinessReport");m_viewReport->hide();footerLayout->addWidget(m_viewReport);
    connect(m_viewReport,&QPushButton::clicked,this,[this]{if(m_context.workflow.onShowBusinessReport)m_context.workflow.onShowBusinessReport(m_name,m_viewReport->property("reportResult").toString());});
    // 保留动作的同一个按钮入口供菜单与自动化使用，不再把次要出口排成挤窄的按钮网格。
    m_nextActions = new QWidget(commandFooter);m_nextActions->hide(); m_nextLayout = new QGridLayout(m_nextActions); m_nextLayout->setContentsMargins(0,0,0,0); m_nextLayout->setSpacing(4);
    connect(m_primary,&QPushButton::clicked,this,[this] {
        try {
        // 保留点击意图；SendAction 会重新观察并校验当前状态，必要时生成 Rejected 终态。
        // 此处先刷新会把主动作换掉或禁用按钮，导致已经发生的点击没有任何操作记录。
        const auto action=m_primary->property("businessAction").toString();
        const auto usesOutput=m_primary->property("usesOutput").toBool();
        if (!action.isEmpty()) SendBusinessAction(action,usesOutput);
        } catch(const std::exception& e){SetState({{"inputError",QString::fromUtf8(e.what())}});}
    });
    // 计算/停止是命令按钮，下拉框只选择参数，不执行业务命令。
    m_quickActions = new QWidget(this); m_quickActions->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    m_quickLayout = new QGridLayout(m_quickActions); m_quickLayout->setContentsMargins(0,0,0,0); m_quickLayout->setSpacing(6);primaryRow->addWidget(m_quickActions);
    auto* navigation = new QVBoxLayout;navigation->setSpacing(6);
    m_parameterTabs = new QComboBox(this); m_parameterTabs->setObjectName("parameterTabs");m_parameterTabs->setAccessibleName("当前操作");
    m_parameterTabs->setMinimumContentsLength(8);m_parameterTabs->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_moreOperations = new QToolButton(this); m_moreOperations->setObjectName("moreOperations"); m_moreOperations->setText("工具");m_moreOperations->setAccessibleName("操作工具");
    m_moreOperations->setPopupMode(QToolButton::InstantPopup); m_operationMenu = new QMenu(m_moreOperations); m_operationMenu->setToolTipsVisible(true); m_moreOperations->setMenu(m_operationMenu);primaryRow->addWidget(m_moreOperations);
    AlignedMenuStyle::ApplyMenuStyle(m_operationMenu);
    m_taskTabs=new QComboBox(this);m_taskTabs->setObjectName("businessTaskTabs");m_taskTabs->setAccessibleName("操作分组");
    const QStringList taskGroups=m_name=="Roi"?QStringList{"创建","编辑","运算","管理"}:m_name=="Alignment"?QStringList{"对齐","体素体积","几何拟合","截面与尺寸","偏差","报告"}:QStringList{};
    for(const auto& group:taskGroups){m_taskTabs->addItem(group);if(m_taskGroup.isEmpty())m_taskGroup=group;}
    m_taskTabs->hide();
    auto* taskNavigation=new QTabBar(this);taskNavigation->setObjectName("businessTaskNavigation");taskNavigation->setExpanding(false);taskNavigation->setUsesScrollButtons(true);
    for(const auto& group:taskGroups)taskNavigation->addTab(group);taskNavigation->hide();
    connect(taskNavigation,&QTabBar::currentChanged,m_taskTabs,&QComboBox::setCurrentIndex);
    connect(m_taskTabs,QOverload<int>::of(&QComboBox::currentIndexChanged),taskNavigation,&QTabBar::setCurrentIndex);m_taskTabs->setMinimumContentsLength(2);
    m_taskTabs->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    auto* operationRow=new QHBoxLayout;operationRow->setSpacing(8);
    operationRow->addWidget(m_taskTabs);
    auto* operationLabel=new QLabel("操作",this);operationLabel->setBuddy(m_parameterTabs);operationRow->addWidget(operationLabel);operationRow->addWidget(m_parameterTabs,1);
    navigation->addLayout(operationRow);layout->addLayout(navigation);
    m_requirementArea=new QWidget(this);m_requirementArea->setObjectName("operationPrerequisites");
    auto* requirementLayout=new QVBoxLayout(m_requirementArea);requirementLayout->setContentsMargins(6,2,6,2);requirementLayout->setSpacing(4);
    m_requirementToggle=new QToolButton(m_requirementArea);m_requirementToggle->setObjectName("showOperationPrerequisites");
    m_requirementToggle->setText("前置条件未满足");m_requirementToggle->setCheckable(true);m_requirementToggle->setArrowType(Qt::RightArrow);
    m_requirementToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);m_requirementToggle->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
    m_requirementCommands=new QGridLayout;m_requirementCommands->setHorizontalSpacing(6);m_requirementCommands->setColumnStretch(0,1);m_requirementCommands->addWidget(m_requirementToggle,0,0);requirementLayout->addLayout(m_requirementCommands);
    int preparationColumn=1;
    for(const auto& item:{std::pair<QString,QString>{"Part","准备标签"},{"Surface","准备表面"}}){auto* prepare=new QPushButton(item.second,m_requirementArea);prepare->setObjectName("required_"+item.first);prepare->hide();m_requirementCommands->addWidget(prepare,0,preparationColumn++);connect(prepare,&QPushButton::clicked,this,[this,module=item.first]{SendBusinessAction("Open"+module);});}
    layout->addWidget(m_requirementArea);m_requirementArea->hide();
    connect(m_requirementToggle,&QToolButton::toggled,this,[this](bool expanded){
        m_requirementToggle->setArrowType(expanded?Qt::DownArrow:Qt::RightArrow);
        if(m_currentRequirement)m_currentRequirement->setVisible(expanded);
    });
    connect(m_taskTabs,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](int index) {
        if(index<0)return;m_taskGroup=m_taskTabs->itemText(index);
        auto action=m_taskSelections.value(m_taskGroup);
        if(action.isEmpty())for(const auto& name:m_actionOrder)if(GetActionGroup(name)==m_taskGroup && m_commandRows.count(name)){action=name;break;}
        if(!action.isEmpty())SelectAction(action);else {m_hasRefreshed=false;RefreshWorkflow();}
    });
    connect(m_parameterTabs, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (index >= 0) SelectAction(m_parameterTabs->itemData(index).toString());
    });
    m_operationTitle = new QLabel(this); m_operationTitle->setObjectName("operationTitle"); m_operationTitle->setWordWrap(true);
    m_operationDescription = new QLabel(this); m_operationDescription->setObjectName("operationDescription"); m_operationDescription->setWordWrap(true);
    m_browser = new QTabWidget(this); m_browser->setObjectName("objectBrowser");
    auto* catalogPage = new QWidget(m_browser); auto* catalogLayout = new QVBoxLayout(catalogPage);
    catalogLayout->setContentsMargins(4, 6, 4, 4);
    m_scene = new QTreeWidget(m_browser); m_scene->setObjectName("sceneNodes");
    m_scene->setColumnCount(2); m_scene->setHeaderLabels({"场景对象", "显示状态"});
    m_scene->setUniformRowHeights(true); m_scene->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_scene->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_browser->addTab(m_scene, "对象"); m_browser->addTab(catalogPage, "历史与目录");
    m_sources = new QTreeWidget(m_browser); m_sources->setObjectName("businessSources"); m_sources->setHeaderLabels({"来源关系", "版本"});
    m_sources->header()->setSectionResizeMode(0,QHeaderView::Stretch); m_browser->addTab(m_sources,"来源");
    connect(m_browser,&QTabWidget::currentChanged,this,[this](int index) {
        if(index==2) RefreshSources(m_context.workflow.getPublishedGraph ? m_context.workflow.getPublishedGraph() : QJsonObject(),GetDescriptor(GetSession()->GetImageDescriptor()));
    });
    if (m_name == "Part") {
        m_nodeSearch = new QLineEdit(this); m_nodeSearch->setObjectName("nodeSearch");
        m_nodeSearch->setPlaceholderText("搜索零件名称或标签"); m_nodeSearch->setClearButtonEnabled(true);
        catalogLayout->addWidget(m_nodeSearch);
        auto* tools = new QHBoxLayout;
        struct PartLocator { const char* label; const char* objectName; bool isHighlight; };
        for (const auto& entry : {PartLocator{"高亮零件", "focus_part-highlights", true},
            PartLocator{"编辑对象", "focus_part-edit-targets", false}}) {
            auto* button = new QPushButton(QString::fromUtf8(entry.label), this); button->setObjectName(entry.objectName);
            tools->addWidget(button);
            // 定位动作只选择唯一零件节点，不复制高亮/编辑投影目录。
            connect(button, &QPushButton::clicked, this, [this, entry] {
                QTreeWidgetItem* target = nullptr;
                for (QTreeWidgetItemIterator it(m_nodes); *it; ++it) {
                    const auto node = (*it)->data(0, Qt::UserRole).toJsonObject();
                    if (node["binding"].toObject().isEmpty()) continue;
                    const bool marked = entry.isHighlight
                        ? node["isHighlighted"].toBool() : node["isEditingTarget"].toBool();
                    if (!marked) continue;
                    target = *it; break;
                }
                if (target) SelectSceneItem(target);
                else if (onMessage) onMessage("当前没有可定位的" + QString::fromUtf8(entry.label) + "。");
            });
        }
        catalogLayout->addLayout(tools);
        connect(m_nodeSearch, &QLineEdit::textChanged, this, [this] {
            if (m_name == "Part") RefreshWorkflow();
            FilterNodes();
        });
    }
    m_nodes = new SceneGraphTree(this); m_nodes->setObjectName("resultCatalog");
    m_nodes->setAlternatingRowColors(true);
    m_nodes->setMinimumHeight(100); m_nodes->setRootIsDecorated(true); m_nodes->setUniformRowHeights(true);
    if (m_name == "Part") m_nodes->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_nodes->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_nodes->header()->setStretchLastSection(false);
    m_nodes->header()->setSectionResizeMode(1,QHeaderView::ResizeToContents);m_nodes->setColumnHidden(2,true);
    catalogLayout->addWidget(m_nodes);
    connect(m_nodes, &QTreeWidget::itemClicked, this, [this](auto* item, int) { SetNode(item); });
    m_nodes->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_nodes, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& point) {
        auto* item = m_nodes->itemAt(point); if (!item) return;
        if (!item->isSelected()) { m_nodes->clearSelection(); item->setSelected(true); }
        m_nodes->setCurrentItem(item, 0, QItemSelectionModel::NoUpdate); SetNode(item);
        const auto context = m_node;
        QMenu menu(this); menu.setObjectName("sceneNodeMenu");
        AlignedMenuStyle::ApplyMenuStyle(&menu);
        for (const auto v : m_node["actions"].toArray()) {
            const auto action = v.toString(); if (!m_entries.count(action)) continue;
            auto* entry = menu.addAction(GetActionText(m_name, action), this, [this, action, context] { SendButton(action, context); });
            entry->setObjectName("node_" + action);
            entry->setEnabled(m_buttons.at(action)->isEnabled());
            entry->setToolTip(m_buttons.at(action)->toolTip());
        }
        menu.exec(m_nodes->viewport()->mapToGlobal(point));
    });
    m_parameterScroll = new QScrollArea(this); m_parameterScroll->setObjectName("operationScroll");
    m_parameterScroll->setWidgetResizable(true); m_parameterScroll->setFrameShape(QFrame::NoFrame);
    m_parameterScroll->setMinimumHeight(100);m_parameterScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);m_parameterScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    auto* operations = new QWidget(m_parameterScroll); operations->setObjectName("operationFields"); m_actionLayout = new QVBoxLayout(operations);
    m_actionLayout->setSizeConstraint(QLayout::SetMinAndMaxSize);
    m_actionLayout->setContentsMargins(0,0,4,0); m_actionLayout->setSpacing(6); m_actionLayout->setAlignment(Qt::AlignTop);
    // 仅属性和展开的说明滚动；输入身份、反馈与命令固定在属性区外。
    auto* businessContext = new QWidget(operations); businessContext->setObjectName("businessContext");
    auto* contextLayout = new QVBoxLayout(businessContext); contextLayout->setContentsMargins(6,4,6,4); contextLayout->setSpacing(4);
    contextLayout->addWidget(m_businessNext); contextLayout->addWidget(m_businessDisplay);
    m_actionLayout->addWidget(m_noticeLabel);m_actionLayout->addWidget(businessContext);
    m_actionLayout->addWidget(m_operationTitle);m_actionLayout->addWidget(m_operationDescription);
    m_parameterScroll->setWidget(operations); layout->addWidget(m_parameterScroll,1);
    // 仅当前命令页进入布局。Qt 5 的堆叠布局会把隐藏页的最小高度一起计入。
    m_commandArea = new QWidget(this); m_commandArea->setObjectName("operationCommands");
    m_commandLayout=new QVBoxLayout(m_commandArea);m_commandLayout->setContentsMargins(0,0,0,0);m_commandLayout->setSpacing(0);
    m_commandArea->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);footerLayout->addWidget(m_commandArea);
    layout->addWidget(commandFooter);
    connect(m_scene, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int) {
        const auto id = item->data(0, Qt::UserRole).toJsonObject()["id"];
        for (QTreeWidgetItemIterator it(m_nodes); *it; ++it) {
            if ((*it)->data(0, Qt::UserRole).toJsonObject()["id"] != id) continue;
            m_nodes->clearSelection(); m_nodes->setCurrentItem(*it); (*it)->setSelected(true); SetNode(*it); return;
        }
    });
}
QWidget* ModulePanel::GetBrowser() const { return m_browser; }
void ModulePanel::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);SetCommandHeight();QueueFocusOrder();
}
void ModulePanel::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);SetCommandHeight();SetRequirementLayout();
}
void ModulePanel::SetRequirementLayout()
{
    if(!m_requirementCommands||m_requirementArea->isHidden())return;
    const auto controls=m_requirementArea->findChildren<QAbstractButton*>(QString(),Qt::FindDirectChildrenOnly);
    int required=0;
    for(auto* control:controls)if(!control->isHidden()){
        control->setMinimumWidth(control->sizeHint().width());
        if(required)required+=m_requirementCommands->horizontalSpacing();required+=control->sizeHint().width();
    }
    const bool below=required>m_requirementArea->width()-12;
    if(m_requirementArea->property("commandsBelow").toBool()==below)return;
    m_requirementArea->setProperty("commandsBelow",below);
    for(auto* control:controls)m_requirementCommands->removeWidget(control);
    m_requirementCommands->addWidget(m_requirementToggle,0,0,1,below?2:1);
    int column=below?0:1;
    for(auto* control:controls)if(control!=m_requirementToggle)m_requirementCommands->addWidget(control,below?1:0,column++);
    m_requirementCommands->setColumnStretch(1,below?1:0);
}
void ModulePanel::SetCommandHeight()
{
    if(m_commandHeightQueued)return;m_commandHeightQueued=true;
    // 记录通知可在同一轮事件中多次到达；只缓存最新反馈，不在通知栈内测量文字。
    // 接收对象销毁会取消此投递，关闭后也不再构建布局；不发业务或渲染请求。
    QMetaObject::invokeMethod(this,[this]{
        m_commandHeightQueued=false;if(!m_primary||!isVisible()||m_context.workflow.GetIsClosing())return;
        const TestTiming timing(m_context.records,"UI.CommandLayout."+m_name);
        if(m_feedback->text()!=m_feedbackText){
            m_feedback->setText(m_feedbackText);m_feedback->setAccessibleName(m_feedbackText);m_feedback->setToolTip(m_feedbackText);
        }
        m_feedback->setVisible(!m_feedbackText.isEmpty());
        if(m_feedback->property("feedbackTone").toString()!=m_feedbackTone){
            m_feedback->setProperty("feedbackTone",m_feedbackTone);m_feedback->style()->unpolish(m_feedback);m_feedback->style()->polish(m_feedback);
        }
        auto* footer=m_primary->parentWidget();auto* layout=footer->layout();const auto margins=layout->contentsMargins();
        const int width=std::max(1,footer->contentsRect().width()-margins.left()-margins.right());
        int height=margins.top()+margins.bottom(),rows=0;
        // 只按可见行预留底栏；Qt 缓存未变化标签的换行布局。
        for(int i=0;i<layout->count();++i){
            auto* item=layout->itemAt(i);if(item->isEmpty())continue;
            if(rows++)height+=layout->spacing();
            height+=std::max(0,item->hasHeightForWidth()?item->heightForWidth(width):item->sizeHint().height());
        }
        const int maximum=height+footer->height()-footer->contentsRect().height();
        if(footer->maximumHeight()!=maximum)footer->setMaximumHeight(maximum);
    },Qt::QueuedConnection);
}
void ModulePanel::SetFeedback(const QString& text,const char* tone)
{
    if(m_feedbackText==text&&m_feedbackTone==tone)return;
    m_feedbackText=text;m_feedbackTone=tone;
    SetCommandHeight();
}
QString ModulePanel::GetFeedback() const { return m_feedbackText; }
ModulePanel::~ModulePanel(){if(m_colorEditor)m_colorEditor->close();CancelReadTasks();m_readTasks.clear();CancelBackgroundReadTask();m_backgroundTasks.clear();m_statistics->Cancel();m_grayStatistics->Cancel();delete m_statistics;delete m_grayStatistics;}
void ModulePanel::StartReadTask(std::uint64_t id, QString status,
    std::function<QJsonObject(const ReadTaskContext&)> work, std::function<void()> onSucceeded, ReadTaskConfig config)
{
    if(!m_readTasks.empty())throw std::runtime_error("请等待当前读取任务完成或取消后重试");
    using Clock=ReadTask::Clock;
    if(config.timeout.count()<=0 || config.timeout>std::chrono::duration_cast<std::chrono::milliseconds>(Clock::duration::max())
        || (config.preparationTime && config.preparationTime->count()<0))throw std::invalid_argument("读取任务需要有效的有限期限");
    const auto budget=std::chrono::duration_cast<Clock::duration>(config.timeout);
    const auto now=config.getNow?config.getNow():Clock::now();
    if(now>Clock::time_point::max()-budget)throw std::invalid_argument("读取任务期限超出时钟范围");
    const auto deadline=now+budget;
    auto task=std::make_unique<ReadTask>();const auto phase=task->phase;const auto timings=task->timings;
    task->future=std::async(std::launch::async,[work=std::move(work),phase,timings,deadline,getNow=config.getNow] {
        timings->started=Clock::now();
        struct FinishTiming {ReadTask::Timings& values;~FinishTiming(){values.finished=Clock::now();}} finish{*timings};
        ReadTaskContext context;
        context.getCancelled=[phase,deadline,getNow] {
            auto state=phase->load();
            if(state==0 && (getNow?getNow():Clock::now())>=deadline) {
                int running=0;phase->compare_exchange_strong(running,3);state=phase->load();
            }
            return state==1 || state==3;
        };
        context.checkpoint=[phase,getCancelled=context.getCancelled] {
            if(getCancelled()) {if(phase->load()==3)throw ReadTaskExpired{};throw ReadTaskCancelled{};}
        };
        context.commit=[phase,checkpoint=context.checkpoint](const std::function<void()>& publish){
            checkpoint();
            int running=0;
            if(!phase->compare_exchange_strong(running,2)){
                if(running==1)throw ReadTaskCancelled{};
                if(running==3)throw ReadTaskExpired{};
                throw std::logic_error("读取任务不能重复提交");
            }
            publish();
        };
        context.checkpoint();auto result=work(context);
        context.checkpoint();
        int running=0;
        if(!phase->compare_exchange_strong(running,2)) {
            if(running==1)throw ReadTaskCancelled{};
            if(running==3)throw ReadTaskExpired{};
        }
        return result;
    });
    // Qt 5.14.2 Win32 的短定时器通过投递事件递送，嵌套事件循环可能延后唤醒。
    // Coarse/20 ms 使用原生 WM_TIMER，空闲时也能收口；业务期限与提交仲裁不变。
    // 证据：out/final-confluence-post-stall/diagnosis/merged/native-wakeup/。
    task->timer=new QTimer(this);task->timer->setTimerType(Qt::CoarseTimer);task->timer->setInterval(20);
    connect(task->timer,&QTimer::timeout,this,[this,id,status=std::move(status),onSucceeded=std::move(onSucceeded),config] {
        auto found=m_readTasks.find(id);if(found==m_readTasks.end())return;
        auto& task=*found->second;
        if(task.future.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready)return;
        QJsonObject result;auto terminal=status;Clock::time_point received{};
        try {result=task.future.get();received=Clock::now();if(onSucceeded)onSucceeded();}
        catch(const ReadTaskCancelled&){terminal="Cancelled";result={{"message","读取任务已取消"}};}
        catch(const ReadTaskExpired&){terminal="Failed";result={{"message","读取任务已达到配置期限"},{"failureReason","DeadlineExceeded"}};}
        catch(const std::exception& error){terminal="Failed";result={{"message",QString::fromUtf8(error.what())}};}
        if(received==Clock::time_point{})received=Clock::now();
        const auto timing=task.timings;
        const QJsonObject measured{{"freezePreparationMs",config.preparationTime?QJsonValue(std::chrono::duration<double,std::milli>(*config.preparationTime).count()):QJsonValue()},
            {"workerQueueMs",std::chrono::duration<double,std::milli>(timing->started-timing->created).count()},
            {"workerExecutionMs",std::chrono::duration<double,std::milli>(timing->finished-timing->started).count()},
            {"ownerReceiveMs",std::chrono::duration<double,std::milli>(received-timing->finished).count()},
            {"timeoutMs",QString::number(config.timeout.count())}};
        // timer 的信号回调仍在执行，延迟销毁 QObject。
        task.timer->stop();task.timer->deleteLater();task.timer=nullptr;m_readTasks.erase(found);
        setProperty("readTasksBusy",!m_readTasks.empty());
        if (config.onFinished) config.onFinished();
        m_context.records.SetReadTaskTimings(id,measured);
        SetComplete(id,terminal,std::move(result));
    });
    task->timer->start();m_readTasks.emplace(id,std::move(task));setProperty("readTasksBusy",true);
}
std::size_t ModulePanel::CancelReadTasks(){std::size_t accepted=0;for(auto& item:m_readTasks){int running=0;if(item.second->phase->compare_exchange_strong(running,1))++accepted;}return accepted;}

void ModulePanel::StartBackgroundReadTask(std::function<QJsonObject(const ReadTaskContext&)> work,
    BackgroundReadCompletion onFinished, ReadTaskConfig config)
{
    if (!work) throw std::invalid_argument("后台读取任务缺少工作函数");
    using Clock=ReadTask::Clock;
    if(config.timeout.count()<=0 || config.timeout>std::chrono::duration_cast<std::chrono::milliseconds>(Clock::duration::max())
        || (config.preparationTime && config.preparationTime->count()<0))throw std::invalid_argument("读取任务需要有效的有限期限");
    const auto budget=std::chrono::duration_cast<Clock::duration>(config.timeout);
    const auto now=config.getNow?config.getNow():Clock::now();
    if(now>Clock::time_point::max()-budget)throw std::invalid_argument("读取任务期限超出时钟范围");
    const auto deadline=now+budget;
    // 新任务取代旧任务：先请求取消，旧任务在各自定时器里等到 worker 退出后再回收。
    for(auto& item:m_backgroundTasks){int running=0;item.second->phase->compare_exchange_strong(running,1);}
    const auto serial=++m_backgroundSerial;
    auto task=std::make_unique<ReadTask>();const auto phase=task->phase;const auto timings=task->timings;
    task->future=std::async(std::launch::async,[work=std::move(work),phase,timings,deadline,getNow=config.getNow] {
        timings->started=Clock::now();
        struct FinishTiming {ReadTask::Timings& values;~FinishTiming(){values.finished=Clock::now();}} finish{*timings};
        ReadTaskContext context;
        context.getCancelled=[phase,deadline,getNow] {
            auto state=phase->load();
            if(state==0 && (getNow?getNow():Clock::now())>=deadline) {
                int running=0;phase->compare_exchange_strong(running,3);state=phase->load();
            }
            return state==1 || state==3;
        };
        context.checkpoint=[phase,getCancelled=context.getCancelled] {
            if(getCancelled()) {if(phase->load()==3)throw ReadTaskExpired{};throw ReadTaskCancelled{};}
        };
        context.commit=[phase,checkpoint=context.checkpoint](const std::function<void()>& publish){
            checkpoint();
            int running=0;
            if(!phase->compare_exchange_strong(running,2)){
                if(running==1)throw ReadTaskCancelled{};
                if(running==3)throw ReadTaskExpired{};
                throw std::logic_error("读取任务不能重复提交");
            }
            publish();
        };
        context.checkpoint();auto result=work(context);
        context.checkpoint();
        int running=0;
        if(!phase->compare_exchange_strong(running,2)) {
            if(running==1)throw ReadTaskCancelled{};
            if(running==3)throw ReadTaskExpired{};
        }
        return result;
    });
    task->timer=new QTimer(this);task->timer->setTimerType(Qt::CoarseTimer);task->timer->setInterval(20);
    connect(task->timer,&QTimer::timeout,this,[this,serial,onFinished=std::move(onFinished),config] {
        auto found=m_backgroundTasks.find(serial);if(found==m_backgroundTasks.end())return;
        auto& task=*found->second;
        if(task.future.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready)return;
        QJsonObject result;bool succeeded=true;
        try {result=task.future.get();}
        catch(const ReadTaskCancelled&){succeeded=false;result={{"message","读取任务已取消"}};}
        catch(const ReadTaskExpired&){succeeded=false;result={{"message","读取任务已达到配置期限"},{"failureReason","DeadlineExceeded"}};}
        catch(const std::exception& error){succeeded=false;result={{"message",QString::fromUtf8(error.what())}};}
        task.timer->stop();task.timer->deleteLater();task.timer=nullptr;m_backgroundTasks.erase(found);
        if(config.onFinished) config.onFinished();
        // 已被新任务取代或显式取消：旧代次不再改变页面状态。
        if(serial!=m_backgroundSerial) return;
        if(onFinished) onFinished(succeeded,result);
    });
    task->timer->start();m_backgroundTasks.emplace(serial,std::move(task));
}
void ModulePanel::CancelBackgroundReadTask()
{
    if(m_backgroundTasks.empty())return;
    // 代次先失效：即使工作函数不响应取消，其完成结果也不会回调到页面。
    ++m_backgroundSerial;
    for(auto& item:m_backgroundTasks){int running=0;item.second->phase->compare_exchange_strong(running,1);}
}

void ModulePanel::SelectSceneItem(QTreeWidgetItem* item)
{
    if (!item || m_context.workflow.GetIsClosing()) return;
    m_browser->setCurrentIndex(1);
    if (m_nodeSearch) m_nodeSearch->clear();
    for (auto* parent = item->parent(); parent; parent = parent->parent()) parent->setExpanded(true);
    m_nodes->clearSelection(); m_nodes->setCurrentItem(item); item->setSelected(true);
    m_nodes->doItemsLayout();
    m_nodes->scrollToItem(item, QAbstractItemView::PositionAtCenter); SetNode(item);
}
bool ModulePanel::SelectNodeGroup(const QString& id)
{
    if (m_context.workflow.GetIsClosing()) return false;
    for (QTreeWidgetItemIterator it(m_nodes); *it; ++it) if ((*it)->data(0, Qt::UserRole).toJsonObject()["id"] == id) {
        auto* item = *it;
        if (!item->childCount() && !id.startsWith("edit-preview:")) return false;
        item->setExpanded(true);
        SelectSceneItem(item->childCount() == 1 ? item->child(0) : item);
        return true;
    }
    return false;
}
bool ModulePanel::SelectPartTarget(const QJsonObject& binding)
{
    if (m_name != "Part") return false;
    Observe(); QTreeWidgetItem* target = nullptr;
    for (QTreeWidgetItemIterator it(m_nodes); *it; ++it) {
        const auto node = (*it)->data(0, Qt::UserRole).toJsonObject();
        // 零件只投影一个真实节点；高亮/编辑状态是该节点上的标记字段。
        if (node["binding"] != binding) continue;
        target = *it; break;
    }
    if (!target) return false;
    SelectSceneItem(target); return true;
}
void ModulePanel::FilterNodes()
{
    if (!m_nodeSearch || !m_nodes) return;
    const auto query = m_nodeSearch->text().trimmed(); const bool searching = !query.isEmpty();
    if (searching && !m_isSearching) {
        m_searchExpanded.clear();
        for (QTreeWidgetItemIterator it(m_nodes); *it; ++it) if ((*it)->isExpanded())
            m_searchExpanded.insert((*it)->data(0, Qt::UserRole).toJsonObject()["id"].toString());
    }
    const std::function<bool(QTreeWidgetItem*)> filter = [&](QTreeWidgetItem* item) {
        bool hasChild = false;
        for (int i = 0; i < item->childCount(); ++i) hasChild = filter(item->child(i)) || hasChild;
        const bool visible = !searching || hasChild || item->text(0).contains(query, Qt::CaseInsensitive);
        item->setHidden(!visible);
        if (searching && hasChild) item->setExpanded(true);
        else if (!searching && m_isSearching)
            item->setExpanded(m_searchExpanded.contains(item->data(0, Qt::UserRole).toJsonObject()["id"].toString()));
        return visible;
    };
    for (int i = 0; i < m_nodes->topLevelItemCount(); ++i) filter(m_nodes->topLevelItem(i));
    m_isSearching = searching; m_nodes->viewport()->update();
}
void ModulePanel::AttachAction(const QString& name, const QJsonObject& defaults, Action action, TestPolicy policy, bool exitTools)
{
    m_entries.emplace(name, Entry{defaults, std::move(action), policy, exitTools}); m_actionOrder.append(name);
    auto* button = new QPushButton(GetActionText(m_name, name), this); button->setObjectName("action_" + name);
    button->setMinimumHeight(30); m_buttons[name] = button;
    connect(button, &QPushButton::clicked, this, [this, name] { SendButton(name); });
    ParameterEditor* form = nullptr;
    if (!defaults.isEmpty()) { form = new ParameterEditor(m_name, name, {}, defaults, defaults, this,false,{},true,true); m_forms[name] = form; }
    if (form && form->GetHasInputs()) {
        auto* card = new QWidget(m_parameterScroll); card->setObjectName("card_" + name); card->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);card->hide();
        auto* layout = new QVBoxLayout(card); layout->setSpacing(6); layout->setContentsMargins(0,0,0,0);
        form->onEdited = [this, name] {
            if(name=="GraphInfo")m_sourceRoot.clear();
            m_parameterAction=name;
            if (onParametersEdited) try {onParametersEdited(name,GetActionParameters(name));} catch (const std::exception&) {}
            if (m_currentAction != name) { m_currentAction = name; if (onMessage) onMessage(GetDisplayName() + " · " + GetActionText(m_name, name)); }
            Observe();
            QueueFocusOrder();
        };
        layout->addWidget(form);
        auto* commands = new QWidget(m_commandArea); commands->setObjectName("commands_" + name);
        auto* commandLayout = new QVBoxLayout(commands); commandLayout->setContentsMargins(0,0,0,0); commandLayout->setSpacing(6);
        auto* requirement = new QLabel(m_requirementArea); requirement->setObjectName("commandRequirement"); requirement->setWordWrap(true);
        requirement->setMinimumWidth(0); requirement->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        auto requirementPolicy=requirement->sizePolicy();requirementPolicy.setHeightForWidth(true);requirement->setSizePolicy(requirementPolicy);
        requirement->hide(); m_requirements[name] = requirement;
        auto* footer = new QHBoxLayout; footer->setContentsMargins(0,0,0,0); commandLayout->addLayout(footer);
        button->setProperty("primaryCommand",false);
        footer->addWidget(button);commands->hide();m_commandRows[name] = commands;
        m_actionLayout->addWidget(card); m_cards[name] = card;
        const QSignalBlocker blocker(m_parameterTabs);
        m_parameterTabs->addItem(GetActionText(m_name, name),name);
        if (m_parameterAction.isEmpty()) m_parameterAction = name;
    } else { m_cards[name] = button;button->hide();if (form) form->hide(); }
    if (m_currentAction.isEmpty()) m_currentAction = name;
    // 注册只记录命令与参数结构；完成注册后才刷新实际可见操作，避免每添一项重排整页。
    m_hasRefreshed=false;
    if (m_entries.size() == 1) {
        auto data = [this](const QJsonObject& params) {
            const auto ref = GetText(params, "graphRevision");
            if (m_context.workflow.getPublishedGraph) for (const auto value : m_context.workflow.getPublishedGraph()["nodes"].toArray())
                if (value.toObject()["ref"] == ref) return value.toObject();
            throw std::invalid_argument("所选数据已不可用，请重新选择场景节点");
        };
        AttachAction("GraphInfo", {{"graphRevision", ""}}, [this, data](auto id, const auto& params) { SetComplete(id, "Observed", data(params)); }, TestPolicy::Read);
        AttachAction("UseData", {{"graphRevision", ""}}, [this, data](auto id, const auto& params) {
            const auto node = data(params); if (!node["isVolume"].toBool()) throw std::invalid_argument("此节点不是可用作输入的体数据");
            SetInput(id, GetRef(node["ref"]));
        }, TestPolicy::Input, true);
        const auto complete = [this](auto id, const DataCommitResult& result) {
            QJsonArray blockers;
            for (const auto& blocker : result.blockers) blockers.append(QString::fromStdString(blocker.owner));
            SetComplete(id,result.status==DataCommitStatus::Succeeded?"Succeeded":"Failed",
                {{"message",QString::fromStdString(result.message)},{"blockers",blockers}});
        };
        for (const auto& action : {QString("KeepResult"),QString("ReleaseResult")})
            AttachAction(action,{{"graphRevision",""}},[this,data,complete,action](auto id,const auto& params) {
                const auto ref=GetRef(data(params)["ref"]);
                complete(id,m_context.workflow.setResultRetained(ref,action=="KeepResult"));
            },TestPolicy::Change);
        // 裁切结果由裁切文档的作用域持有，删除由 Crop 页的退役入口接管；
        // 通用保留入口只服务宿主数据与其他模块结果。
        if (m_name != QLatin1String("Crop"))
            AttachAction("UnloadResult",{{"graphRevision",""},{"releaseRetained",false}},[this,data,complete](auto id,const auto& params) {
                const auto node=data(params); const auto ref=GetRef(node["ref"]);
                if (node["producer"]=="org.mvvcvtk.host") {
                    HostDataUnloadRequest request; request.dataRevision=ref; SendHost(id,std::move(request));
                } else complete(id,m_context.workflow.unloadResult(ref,params["releaseRetained"].toBool()));
            },TestPolicy::Input,true);
    }
}
QString ModulePanel::GetUiActionDisabledReason(const QString& action, bool checkRequirements) const
{
    if (m_context.workflow.GetIsClosing()) return QStringLiteral("测试会话正在关闭。");
    const auto entry = m_entries.find(action);
    if (entry == m_entries.end())
        return m_entries.empty() && !m_notice.isEmpty() ? m_notice : QStringLiteral("此操作当前不可用。");
    const auto session = GetSession();
    if (!session) return QStringLiteral("测试会话尚未就绪。");
    if (m_context.workflow.GetBusyOperation() && entry->second.policy != TestPolicy::Read
        && entry->second.policy != TestPolicy::View && entry->second.policy != TestPolicy::Stop)
        return QStringLiteral("当前任务未完成，请等待或取消。");
    if (checkRequirements)
        return GetActionRequirement(m_name, action, m_observed, session->GetImageDescriptor().has_value());
    if (m_name != "Data" && !session->GetImageDescriptor())
        return QStringLiteral("请先加载输入数据。");
    return {};
}
void ModulePanel::ShowColorEditor(const QPoint& position,const QString& viewId)
{
    const QString action=m_name=="Alignment" ? "SetDeviationDisplay":"SetDisplay";
    if(!getColorParameters || !m_entries.count(action))return;
    try {
        auto parameters=getColorParameters();
        if(getColorPosition && !viewId.isEmpty()){const auto p=getColorPosition(viewId);parameters["legendPosition"]=QJsonArray{p.x(),p.y()};}
        if(parameters.isEmpty()){if(onMessage)onMessage("暂无可编辑的分析结果。");return;}
        if(m_colorEditor)m_colorEditor->close();
        const QPointer<ModulePanel> colorOwner(this);
        m_colorEditor=new ColorLegendEditor(m_name,action,parameters,[colorOwner,action,viewId](QJsonObject draft) {
            if(!colorOwner)return;
            draft["legendView"]=viewId;
            colorOwner->SendAction(action,draft,[owner=colorOwner](const QString& status,const QJsonObject&) {
                if(!owner)return;
                const auto text=owner->getColorDescription ? owner->getColorDescription():QString();
                if(owner->m_colorEditor)owner->m_colorEditor->SetApplied(status+"\n"+text);
                if(status=="Rejected" || status=="Failed")if(owner->onMessage)owner->onMessage("色标更新失败，保留此前生效配置。"+text);
            });
        },window());
        m_colorEditor->SetApplied(getColorDescription ? getColorDescription():QString());
        auto* screen = QGuiApplication::screenAt(position);
        if (!screen) screen = window()->screen();
        // Let Qt own the native tool window and its screen transition.
        const auto place = [&](const QScreen* screen) {
            if (!screen) { m_colorEditor->move(position); return; }
            const auto available = screen->availableGeometry();
            const auto decorations = m_colorEditor->frameGeometry().size() - m_colorEditor->size();
            const auto fitted = m_colorEditor->size().boundedTo(available.size() - decorations);
            if (fitted != m_colorEditor->size()) m_colorEditor->resize(fitted);
            const auto frame = m_colorEditor->frameGeometry().size();
            m_colorEditor->move(
                qBound(available.left(), position.x(),
                       qMax(available.left(), available.right() - frame.width() + 1)),
                qBound(available.top(), position.y(),
                       qMax(available.top(), available.bottom() - frame.height() + 1)));
        };
        place(screen);
        m_colorEditor->show();
        // Frame margins and device pixel ratio can change when the tool becomes visible.
        place(m_colorEditor->screen());
    } catch(const std::exception& e){if(onMessage)onMessage(QString::fromUtf8(e.what()));}
}
std::optional<std::array<float, 2>> ModulePanel::GetGapScalarRange(const ImageDescriptor& input) const
{
    const auto reference = std::dynamic_pointer_cast<ReferenceDataSource>(
        m_context.runtime.GetTestFeature("manual.reference-input"));
    return reference ? reference->ReadGapScalarRange(input.dataRevision) : std::nullopt;
}
void ModulePanel::UpdateActionDraftSilently(const QString& action, const QJsonObject& patch)
{
    if (patch.isEmpty()) return;
    // 只更新参数编辑器草稿：不改 m_currentAction/m_parameterAction，不 Observe、
    // 不 RefreshWorkflow、不 QueueParameterFocus，避免后台默认值抢走用户当前页签/焦点。
    // GetActionParameters/Collect 直接读 form 值，因此静默补丁对提交与直方图立即可见。
    try {
        if (auto* form = GetParameterEditor(action)) form->SetPatch(patch);
    } catch (const std::exception&) {
        // 默认值投影失败不能中断业务状态刷新；提交时仍由表单校验兜底。
    }
}
void ModulePanel::SelectAction(const QString& action)
{
    if (action.isEmpty()) return;
    try {
        SetParameterPatch(action, GetNodeActionPatch(m_node, action));
        if (onMessage) onMessage(GetDisplayName() + " · " + GetActionText(m_name, action));
    } catch (const std::exception& e) { SetState({{"inputError", QString::fromUtf8(e.what())}}); }
}
void ModulePanel::SetInitialAction(const QString& action)
{
    if(!m_entries.count(action))return;m_currentAction=action;
    if(auto* form=GetParameterEditor(action);form&&form->GetHasInputs())m_parameterAction=action;
    m_hasRefreshed=false;
}
void ModulePanel::QueueFocusOrder()
{
    if(m_focusOrderQueued)return;m_focusOrderQueued=true;
    QMetaObject::invokeMethod(this,[this]{
        m_focusOrderQueued=false;if(!isVisible()||m_context.workflow.GetIsClosing())return;
        layout()->activate();std::vector<QWidget*> controls;
        for(auto* widget:findChildren<QWidget*>()){
            if(!widget->isVisibleTo(this)||widget->window()!=window())continue;
            if(!qobject_cast<QAbstractButton*>(widget)&&!qobject_cast<QComboBox*>(widget)&&!qobject_cast<QLineEdit*>(widget)&&!qobject_cast<QPlainTextEdit*>(widget))continue;
            widget->setFocusPolicy(Qt::StrongFocus);controls.push_back(widget);
        }
        std::stable_sort(controls.begin(),controls.end(),[this](QWidget* first,QWidget* second){const auto a=first->mapTo(this,QPoint()),b=second->mapTo(this,QPoint());return a.y()!=b.y()?a.y()<b.y():a.x()<b.x();});
        for(std::size_t i=1;i<controls.size();++i)QWidget::setTabOrder(controls[i-1],controls[i]);
    },Qt::QueuedConnection);
}
void ModulePanel::SendButton(const QString& action, const QJsonObject& context)
{
    try {
        auto node = context.isEmpty() ? m_node : context;
        Observe();
        bool present = node["id"] == "root" || node.isEmpty();
        QJsonArray currentParts;
        for (QTreeWidgetItemIterator it(m_nodes); *it; ++it) {
            const auto current = (*it)->data(0, Qt::UserRole).toJsonObject();
            if (current["id"] == node["id"]) { present = true; node = current; }
            if (current["binding"].isObject()) currentParts.append(current["binding"]);
        }
        if (node["id"] == "part-selection") {
            present = true;
            for (const auto part : node["patches"].toObject()["Merge"].toObject()["parts"].toArray()) present = present && currentParts.contains(part);
        }
        if (!present) {
            const auto id = m_context.records.StartRecord(m_name, action, {}, GetDescriptor(GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{}));
            SetComplete(id, "Rejected", {{"message", "所选场景节点已变化，请重新选择对象"}}); return;
        }
        auto patch = GetNodeActionPatch(node, action);
        if (context.isEmpty()) {
            const auto bound = GetBoundParameters(m_name, action);
            for (const auto& key : patch.keys()) if (!bound.contains(key)) patch.remove(key);
        }
        SetParameterPatch(action, patch);
        if (onMessage) onMessage(GetDisplayName() + " · " + GetActionText(m_name, action));
        SendAction(action, GetParameters());
    } catch (const std::exception& e) { SetState({{"inputError", QString::fromUtf8(e.what())}}); }
}
void ModulePanel::SetNode(QTreeWidgetItem* item)
{
    const auto previousNode = m_node;
    try {
    if (!item) return; auto node = item->data(0, Qt::UserRole).toJsonObject();
    const auto selectedText = item->text(0) + " ｜ " + item->text(1);
    if (m_name == "Part") {
        QJsonArray parts;
        for (auto* selected : m_nodes->selectedItems()) {
            const auto binding = selected->data(0, Qt::UserRole).toJsonObject()["binding"].toObject();
            if (!binding.isEmpty() && !parts.contains(binding)) parts.append(binding);
        }
        if (m_entries.count("Merge") && m_entries.at("Merge").defaults.contains("parts")) {
            auto patches = node["patches"].toObject(); patches["Merge"] = QJsonObject{{"parts", parts}};
            node["patches"] = patches;
        }
        if (parts.size() > 1) node = {{"id", "part-selection"}, {"actions", QJsonArray{"Merge"}}, {"patches", QJsonObject{{"Merge", QJsonObject{{"parts", parts}}}}}};
    }
    auto patches = node["patches"].toObject();
    if (node.contains("binding")) {
        for (const auto value : node["actions"].toArray()) {
            const auto action = value.toString();
            const auto patch = GetNodeActionPatch(node, action);
            if (!patch.isEmpty()) patches[action] = patch;
        }
    }
    // 先检查整组字段，避免后面的无参/未知字段错误留下部分已切换的目标。
    // isResult/isRetained/resultKind/generation 是删除语义的内部元数据，由
    // TestWindow/对象树消费，不属于参数页可编辑字段。
    for (auto it = patches.begin(); it != patches.end(); ++it) if (m_entries.count(it.key())) {
        const auto& defaults = m_entries.at(it.key()).defaults;
        for (const auto& key : it.value().toObject().keys()) {
            if (it.key() == QStringLiteral("UnloadResult")
                && QStringList{"isResult", "isRetained", "resultKind", "generation"}.contains(key)) continue;
            if (defaults.isEmpty()) throw std::invalid_argument("此操作不需要参数");
            if (!defaults.contains(key)) throw std::invalid_argument(("未知参数：" + key).toStdString());
        }
    }
    m_node = node;
    m_sourceRoot.clear();
    // 正式 ROI 的目录选择不改正在编辑的草稿或运算输出；只有明确选择操作才绑定目标。
    if(m_name!="Roi")for (auto it = patches.begin(); it != patches.end(); ++it) if (m_entries.count(it.key())) SetParameterPatch(it.key(), it.value().toObject());
    if (onMessage) onMessage("选中：" + selectedText + (m_node["description"].toString().isEmpty() ? QString() : " ｜ " + m_node["description"].toString()));
    const auto actions = m_node["actions"].toArray();
    if (m_name!="Roi" && !actions.isEmpty() && m_entries.count(actions.first().toString())) SelectAction(actions.first().toString());
    RefreshWorkflow();
    } catch (const std::exception& e) {
        // Qt 树事件不能向事件循环抛出参数异常；错误提示不覆盖真实业务状态。
        m_node = previousNode;
        const QSignalBlocker blocker(m_nodes); m_nodes->clearSelection();
        const auto parts = m_node["patches"].toObject()["Merge"].toObject()["parts"].toArray();
        bool restored = false;
        for (QTreeWidgetItemIterator it(m_nodes); *it; ++it) {
            const auto candidate = (*it)->data(0, Qt::UserRole).toJsonObject();
            if (candidate["id"] == m_node["id"] || (m_node["id"] == "part-selection" && parts.contains(candidate["binding"]))) {
                if (!restored) m_nodes->setCurrentItem(*it, 0, QItemSelectionModel::NoUpdate);
                (*it)->setSelected(true); restored = true;
            }
        }
        SetState({{"inputError", QString::fromUtf8(e.what())}});
    }
}
QJsonArray ModulePanel::GetObjectNodes(const QString& partSearch, const QSet<QString>& retainedParts) const
{
    if (m_name != "Part" || (partSearch.isEmpty() && retainedParts.isEmpty())) return m_sceneNodes;
    return ProjectParts(partSearch, retainedParts);
}

QJsonArray ModulePanel::ProjectParts(const QString& search, const QSet<QString>& retained) const
{
    const auto session = GetSession();
    const auto graph = m_context.workflow.getPublishedGraph ? m_context.workflow.getPublishedGraph() : QJsonObject();
    return GetCatalogNodes(m_name, m_observed,
        GetDescriptor(session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{}),
        GetActions(), m_lastResult, graph, search, retained);
}

// Data 页的 GraphInfo/KeepResult/ReleaseResult 只保留给对象树补丁与自动化内部派发，
// 不投影成用户可见的“执行操作”卡片或菜单项；直接 SendAction 仍走原处理。
static bool IsInternalDataAction(const QString& module, const QString& action)
{
    return module == QLatin1String("Data")
        && (action == QLatin1String("GraphInfo") || action == QLatin1String("KeepResult")
            || action == QLatin1String("ReleaseResult"));
}

void ModulePanel::RefreshWorkflow()
{
    if (m_isObserving) return;
    const TestTiming timing(m_context.records, "Refresh." + m_name);
    if (!m_nodes) return;
    const auto session = GetSession(); const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    auto state = m_observed;
    if (!m_pending.empty() && !state["isBusy"].toBool()) state["isBusy"] = true;
    const auto input = GetDescriptor(descriptor);
    const auto actions = GetActions();
    const auto graph = m_context.workflow.getPublishedGraph ? m_context.workflow.getPublishedGraph() : QJsonObject();
    ParameterChoices sources, labels, meshes;
    for (const auto value : graph["nodes"].toArray()) {
        const auto node = value.toObject(); const auto ref = node["ref"].toString();
        // 引用下拉只显示可读名称；不拼接内部序号与修订哈希。
        const auto label = QString("%1 · #%2").arg(node["producer"].toString("数据"), node["order"].toString());
        if (node["isVolume"].toBool()) sources.append({ref,label});
        if (node["type"].toString().contains("label",Qt::CaseInsensitive)) labels.append({ref,label});
        if (node["type"] == "org.mvvcvtk.surface-mesh") meshes.append({ref,label});
    }
    std::map<DataRevisionRef,ParameterChoices> regionsBySource;
    for (const auto& form : m_forms) {
        if(!form.second->GetFieldsBuilt())continue;
        if (auto* field = form.second->GetField("source")) field->SetReferenceChoices(sources);
        if (auto* field = form.second->GetField("labels")) field->SetReferenceChoices(labels);
        if (auto* field = form.second->GetField("mesh")) field->SetReferenceChoices(meshes);
        if (session) {
            std::vector<std::pair<QString,ParameterEditor*>> roiFields;
            for (const auto* key : {"analysisRoi", "processingRoi", "protectionRoi", "qualityRoi",
                "editRoi", "evaluationRoi", "inputRoi", "roi","domainRoi","operands","stayRoi","excludedRois","seedRoi"})
                if(auto* field=form.second->GetField(key))roiFields.emplace_back(key,field);
            if(roiFields.empty())continue;
            auto source = descriptor ? descriptor->dataRevision : DataRevisionRef{};
            if (auto* field = form.second->GetField("source")) {
                const auto value = field->GetValue();
                if (value.isString() && value != "current") {
                    try { source = GetRef(value); } catch (const std::invalid_argument&) { source = {}; }
                }
            }
            const auto inserted=regionsBySource.emplace(source,ParameterChoices{});
            if(inserted.second)inserted.first->second=GetRoiChoices(*session, source, m_name=="Roi");
            const auto& regions=inserted.first->second;
            for (const auto& roiField : roiFields) {
                    auto* field=roiField.second;
                    field->SetReferenceChoices(regions);
#if defined(MANUAL_ROI)
                    if (m_name != "Roi") field->SetRegionCreator([this, action = form.first, key = roiField.first, source] {
                        const auto current=GetSession()->GetImageDescriptor();
                        if(!current || current->dataRevision!=source) {
                            SetNotice("编辑 ROI 前，请先把本次使用的数据设为当前输入。");return;
                        }
                        m_context.workflow.roiConsumer = {{"module", m_name}, {"action", action}, {"key", key}};
                        if (m_context.workflow.onNavigate) m_context.workflow.onNavigate("Roi", "Begin", {});
                    });
#endif
                }
        }
    }
    const auto busy = m_context.workflow.GetBusyOperation(); const bool closing = m_context.workflow.GetIsClosing();
    RefreshBusinessStep(state,input);
    if (m_browser->currentIndex()==2) RefreshSources(graph,input);
    const auto partSearch = m_name == "Part" && m_nodeSearch ? m_nodeSearch->text().trimmed() : QString();
    if (m_hasRefreshed && m_refreshState.partSearch == partSearch && m_refreshState.state == state && m_refreshState.input == input
        && m_refreshState.node == m_node && m_refreshState.result == m_lastResult && m_refreshState.graph == graph && m_refreshState.action == m_currentAction
        && m_refreshState.busy == busy && m_refreshState.closing == closing
        && actions.size() == m_refreshState.actions.size() && std::equal(actions.cbegin(), actions.cend(), m_refreshState.actions.cbegin())) return;
    QSet<QString> retained;
#if defined(MANUAL_PART)
    if (m_name == "Part") {
        for (auto* item : m_nodes->selectedItems()) {
            const auto binding = item->data(0, Qt::UserRole).toJsonObject()["binding"].toObject();
            if (!binding.isEmpty()) retained.insert(GetPartStableKey(binding));
        }
    }
#endif
    const auto nodes = GetCatalogNodes(m_name, state, input, actions, m_lastResult, graph, partSearch, retained);
    m_sceneNodes = partSearch.isEmpty() ? nodes
        : GetCatalogNodes(m_name, state, input, actions, m_lastResult, graph, {}, retained);
    const auto displayNodes = GetSceneNodes(m_name, state, input, actions, m_sceneNodes);
    if (displayNodes != m_displayNodes) {
        m_displayNodes = displayNodes;
        const auto selected = m_scene->currentItem() ? m_scene->currentItem()->data(0, Qt::UserRole).toJsonObject()["id"].toString() : "root";
        const auto scroll = m_scene->verticalScrollBar()->value();
        const QSignalBlocker blocker(m_scene);
        // 场景对象按稳定身份更新，选择/展开与目录完全独立。
        const std::function<void(QTreeWidgetItem*, const QJsonArray&)> update = [&](QTreeWidgetItem* parent, const QJsonArray& values) {
            QMap<QString, QTreeWidgetItem*> old;
            for (int i = 0; i < parent->childCount(); ++i) old[parent->child(i)->data(0, Qt::UserRole).toJsonObject()["id"].toString()] = parent->child(i);
            for (int i = 0; i < values.size(); ++i) {
                const auto node = values[i].toObject(); auto* item = old.take(node["id"].toString());
                const bool created = !item;
                if (!item) { item = new QTreeWidgetItem; parent->insertChild(i, item); }
                else if (parent->indexOfChild(item) != i) { parent->takeChild(parent->indexOfChild(item)); parent->insertChild(i, item); }
                item->setText(0, node["title"].toString()); item->setText(1, node["status"].toString()); item->setData(0, Qt::UserRole, node);
                update(item, node["children"].toArray());
                if (created) item->setExpanded(true);
                if (node["id"] == selected) m_scene->setCurrentItem(item);
            }
            for (auto* item : old) delete item;
        };
        update(m_scene->invisibleRootItem(), displayNodes); m_scene->verticalScrollBar()->setValue(scroll);
    }
    if (nodes != m_catalogNodes) {
        const TestTiming treeTiming(m_context.records, "Tree.Update." + m_name);
        m_catalogNodes = nodes; const QSignalBlocker blocker(m_nodes);
        const auto selected = m_nodes->currentItem() ? m_nodes->currentItem()->data(0, Qt::UserRole).toJsonObject()["id"].toString() : "root";
        QSet<QString> selectedKeys;
        for (auto* item : m_nodes->selectedItems()) selectedKeys.insert(item->data(0, Qt::UserRole).toJsonObject()["id"].toString());
        const auto scroll = m_nodes->verticalScrollBar()->value();
        // 按稳定 ID 原位协调子节点；高亮/编辑状态只更新唯一零件节点，不重建目录。
        const std::function<void(QTreeWidgetItem*, const QJsonArray&)> reconcile = [&](QTreeWidgetItem* parent, const QJsonArray& values) {
            QMap<QString,QTreeWidgetItem*> previous;
            for (int i = 0; i < parent->childCount(); ++i) {
                auto* item = parent->child(i); previous[item->data(0, Qt::UserRole).toJsonObject()["id"].toString()] = item;
            }
            for (int i = 0; i < values.size(); ++i) {
                const auto node = values[i].toObject();
                auto* item = previous.take(node["id"].toString()); const bool created = !item;
                if (!item) { item = new QTreeWidgetItem; parent->insertChild(i, item); }
                else if (parent->indexOfChild(item) != i) { parent->takeChild(parent->indexOfChild(item)); parent->insertChild(i, item); }
                if (item->data(0, Qt::UserRole).toJsonObject() != node) {
                    item->setText(0, node["title"].toString()); item->setText(1, node["status"].toString());
                    item->setToolTip(0, node["title"].toString()); item->setToolTip(1, node["status"].toString());
                    item->setData(0, Qt::UserRole, node);
                }
                reconcile(item, node["children"].toArray());
                if (created) item->setExpanded(node["id"] == "root" || (item->childCount() && node["defaultExpanded"].toBool(true)));
            }
            for (auto* item : previous) delete item;
        };
        reconcile(m_nodes->invisibleRootItem(), nodes);
        QTreeWidgetItem* selection = nullptr;
        for (QTreeWidgetItemIterator it(m_nodes); *it; ++it) {
            const auto id = (*it)->data(0, Qt::UserRole).toJsonObject()["id"].toString();
            (*it)->setSelected(selectedKeys.contains(id)); if (id == selected) selection = *it;
        }
        if (!selection) selection = m_nodes->topLevelItem(0);
        if (selection) {
            m_nodes->setCurrentItem(selection, 0, QItemSelectionModel::NoUpdate);
            if (m_nodes->selectedItems().isEmpty()) selection->setSelected(true);
            m_node = selection->data(0, Qt::UserRole).toJsonObject();
        }
        m_nodes->verticalScrollBar()->setValue(scroll);
        static_cast<SceneGraphTree*>(m_nodes)->SetGraph(nodes);
        FilterNodes();
        if (m_name == "Part") {
            QJsonArray parts;
            for (auto* item : m_nodes->selectedItems()) {
                const auto binding = item->data(0, Qt::UserRole).toJsonObject()["binding"].toObject();
                if (!binding.isEmpty() && !parts.contains(binding)) parts.append(binding);
            }
            if (parts.size() > 1) m_node = {{"id", "part-selection"}, {"actions", QJsonArray{"Merge"}}, {"patches", QJsonObject{{"Merge", QJsonObject{{"parts", parts}}}}}};
        }
    }
    QStringList allowed; for (const auto value : m_node["actions"].toArray()) allowed.append(value.toString());
    static const QHash<QString, QStringList> globalActions{{"Data", {"Load"}}, {"View", {"Set", "Reset", "Visibility","SetVolumeVisible"}},
        {"Crop", {"Box", "Plane", "KeepInside", "RemoveInside", "PositionOnly"}}, {"Part", {"Start"}}, {"Gap", {"Start","SetDisplay"}},
        {"Artifact", {"Ring", "Diffusion", "Combined"}}, {"Surface", {"GlobalAutomatic"}},
        {"Wall", {"Start", "Cancel", "Result", "Clear","SetDisplay"}}, {"Alignment", {"ImportReference","SetDeviationDisplay"}}, {"Rotation", {"Rotate", "SetEnabled"}}};
    allowed.append(globalActions.value(m_name));
    if(m_name=="Roi")allowed.append(actions);
    for (const auto& entry : m_entries) if (entry.second.policy == TestPolicy::Stop) allowed.append(entry.first);
    static const QHash<QString, QStringList> primaryPages{
        {"Data",{"Load","Select","ExportData"}}, {"View",{"Set","Visibility","Cursor"}},
        {"Part",{"Start","SetState","Paint","Split"}}, {"Surface",{"GlobalAutomatic","Visibility","SamplePoints"}},
        {"Wall",{"Start","SetDisplay","SetEvaluation","Result"}}, {"Artifact",{"Ring","Diffusion","Combined"}},
        {"Alignment",{"ImportReference","SaveRecipe","Start","Result"}}, {"Crop",{"Start","Mode","BuildResult","AppendExact"}},
        {"Roi",{"Begin","SetDraft"}}, {"Rotation",{"Rotate","SetEnabled"}}, {"Gap",{"Start","Evaluate","SetDisplay"}}};
    QStringList pages;
    if(m_name=="Roi"||m_name=="Alignment")for(const auto& name:m_actionOrder){if(m_commandRows.count(name))pages.append(name);}
    else for(const auto& name:primaryPages.value(m_name))if(m_commandRows.count(name))pages.append(name);
    if (m_commandRows.count(m_parameterAction) && !IsInternalDataAction(m_name, m_parameterAction)
        && !pages.contains(m_parameterAction)) pages.append(m_parameterAction);
    if (pages.isEmpty()) for (const auto& name : m_actionOrder) if (m_commandRows.count(name) && !IsInternalDataAction(m_name, name)) { pages.append(name); break; }
    // 内部动作不占参数页签；默认选中改落到第一个可见参数页（Data 页为导入）。
    if (IsInternalDataAction(m_name, m_parameterAction) && !pages.isEmpty())
        m_parameterAction = pages.first();

    {
        const QSignalBlocker blocker(m_parameterTabs);
        QStringList previous;
        for (int i = 0; i < m_parameterTabs->count(); ++i) previous.append(m_parameterTabs->itemData(i).toString());
        if (previous.size() != pages.size() || !std::equal(previous.cbegin(), previous.cend(), pages.cbegin())) {
            m_parameterTabs->clear();
            for (const auto& name : pages) {
                m_parameterTabs->addItem(m_name=="Surface"&&name=="GlobalAutomatic"?QString("测定参数"):(m_name=="Roi"||m_name=="Alignment"?GetActionGroup(name)+" · ":QString())+GetActionText(m_name,name),name);
                m_parameterTabs->setItemData(m_parameterTabs->count()-1,GetActionDescription(m_name,name),Qt::ToolTipRole);
            }
        }
        int active = -1;
        for (int i = 0; i < m_parameterTabs->count(); ++i) {
            const auto name = m_parameterTabs->itemData(i).toString();
            if (name == m_parameterAction) active = i;
        }
        m_parameterTabs->setCurrentIndex(active);m_parameterTabs->setEnabled(!closing); m_parameterTabs->setVisible(!pages.isEmpty());
    }
    static const QHash<QString, QStringList> quickCommands{
        {"Data", {"Descriptor"}}, {"View", {"State"}}, {"Roi", {"Commit", "Cancel"}},
        {"Crop", {"FinishEditing", "Exit"}}, {"Part", {"Commit", "Discard", "Stop", "EditSelected"}},
        {"Surface", {"OpenAlignment", "Stop"}}, {"Artifact", {"Commit", "Discard", "Cancel"}},
        {"Alignment", {"Result", "Cancel"}}, {"Wall", {"Result", "Cancel"}},
        {"Rotation", {"Cancel"}}, {"Gap", {"Overlay", "Exit"}}};
    QStringList visible;
    for (const auto& name : quickCommands.value(m_name))
        if (m_entries.count(name) && m_entries.at(name).policy==TestPolicy::Stop && m_cards.at(name) == m_buttons.at(name) && name!=m_primary->property("businessAction").toString()
            && (state["isBusy"].toBool()||state["isActive"].toBool()||state["hasDraft"].toBool()||state["hasCandidate"].toBool()||m_context.workflow.GetBusyOperation())) visible.append(name);
    if (visible.size() != m_visibleActions.size() || !std::equal(visible.cbegin(), visible.cend(), m_visibleActions.cbegin())) {
        const TestTiming layoutTiming(m_context.records, "Layout.Rebuild." + m_name);
        while (auto* item = m_quickLayout->takeAt(0)) delete item;
        for (int i = 0; i < visible.size(); ++i) m_quickLayout->addWidget(m_buttons.at(visible[i]), i, 0);
        m_visibleActions = visible;
    }
    const TestTiming actionTiming(m_context.records, "Actions." + m_name);
    for (const auto& name : m_actionOrder) {
        auto* button = m_buttons.at(name);
        const bool shown = (m_cards.at(name) == button ? visible.contains(name) : name == m_parameterAction)
            && !IsInternalDataAction(m_name, name);
        if(shown&&m_forms.count(name)&&!m_forms.at(name)->GetFieldsBuilt()){
            const TestTiming fieldTiming(m_context.records,"UI.BuildFields."+m_name+"."+name);
            m_forms.at(name)->BuildFields();
        }
        m_cards.at(name)->setVisible(shown);
        button->setVisible(shown && !(m_name=="Surface"&&name=="GlobalAutomatic") && (name!=m_primary->property("businessAction").toString() || m_primary->property("usesOutput").toBool()));
        auto reason = GetUiActionDisabledReason(name);
        if (!allowed.contains(name) && reason.isEmpty()) reason = "请在左侧选择适用对象，或先完成所需步骤。";
        if (closing) reason = "测试会话正在关闭。";
        // 控件投影已有历史计数；不改变请求入口和 Feature 的拒绝规则。
        if(reason.isEmpty() && m_name=="Roi") {
            if(name=="Undo" && state["undoCount"].toInt()==0) reason="先应用当前选择或运算，形成历史后再撤销。";
            else if(name=="Redo" && state["redoCount"].toInt()==0) reason="当前没有可重做的历史；先撤销一次已应用的选择或运算。";
        }
        if (m_requirements.count(name)) {
            m_requirements.at(name)->setText(reason);
        }
        // 按业务能力禁用命令并说明原因；参数页仍可浏览，后台完成后自动恢复。
        button->setEnabled(!m_context.workflow.GetIsClosing() && reason.isEmpty());
        if(!button->isEnabled() && !m_primary->isEnabled() && m_commandRows.count(name))button->hide();
        button->setToolTip(GetActionDescription(m_name, name) + (reason.isEmpty() ? "" : "\n" + reason));
        button->setProperty("selectedOperation", name == m_currentAction);
        if (m_name == "Crop" && (name == "KeepInside" || name == "RemoveInside" || name == "PositionOnly")) {
            button->setCheckable(true);
            button->setChecked(state["isActive"].toBool() && state["editMode"].toInt() == (name == "KeepInside" ? 1 : name == "RemoveInside" ? 2 : 0));
        }
    }
    auto* commands=m_commandRows.count(m_parameterAction)?m_commandRows.at(m_parameterAction):nullptr;
    if(commands!=m_currentCommands) {
        if(m_currentCommands){m_commandLayout->removeWidget(m_currentCommands);m_currentCommands->hide();}
        m_currentCommands=commands;
        if(commands){m_commandLayout->addWidget(commands);commands->show();}
    }
    m_commandArea->setVisible(commands && std::any_of(m_buttons.begin(),m_buttons.end(),[&](const auto& entry){return commands->isAncestorOf(entry.second)&&!entry.second->isHidden();}));m_commandArea->updateGeometry();
    auto* requirement=m_requirements.count(m_parameterAction)?m_requirements.at(m_parameterAction):nullptr;
    if(requirement!=m_currentRequirement) {
        if(m_currentRequirement){m_requirementArea->layout()->removeWidget(m_currentRequirement);m_currentRequirement->hide();}
        m_currentRequirement=requirement;
        if(requirement)m_requirementArea->layout()->addWidget(requirement);
    }
    const auto reason=requirement?requirement->text():QString();
    if(m_requirementToggle->property("reasonText").toString()!=reason){const QSignalBlocker blocker(m_requirementToggle);m_requirementToggle->setChecked(false);m_requirementToggle->setArrowType(Qt::RightArrow);m_requirementToggle->setProperty("reasonText",reason);}
    const bool needsLabels=reason.contains("标签"),needsSurface=reason.contains("测量表面")||reason.contains("表面测定");
    m_requirementToggle->setText(needsLabels&&needsSurface?"缺少输入":needsLabels?"缺少标签":needsSurface?"缺少表面":"输入未就绪");
    findChild<QPushButton*>("required_Part")->setVisible(needsLabels);findChild<QPushButton*>("required_Surface")->setVisible(needsSurface);
    m_requirementToggle->setToolTip(reason);m_requirementToggle->setAccessibleName(m_requirementToggle->text());m_requirementToggle->setAccessibleDescription(reason);
    m_requirementArea->setVisible(!reason.isEmpty());
    SetRequirementLayout();
    if(requirement)requirement->setVisible(!reason.isEmpty() && m_requirementToggle->isChecked());
    if(auto* preview=findChild<QPushButton*>("previewSurface"))preview->setEnabled(!closing&&!m_context.workflow.GetBusyOperation()&&GetActionRequirement(m_name,"Preview",state,descriptor.has_value()).isEmpty());
    if(auto* estimate=findChild<QLabel*>("surfaceEstimateStatus")){
        const auto values=state["isoEstimate"].toObject();
        estimate->setText(state["hasIso"].toBool()?(values.contains("background")?QString("最近估计：初值 %1 · 背景 %2 · 材料 %3").arg(values["iso"].toDouble(),0,'g',6).arg(values["background"].toDouble(),0,'g',6).arg(values["material"].toDouble(),0,'g',6):QString("上次初值 %1 · 使用指定范围，未做自动估计").arg(values["iso"].toDouble(),0,'g',6)):"当前范围尚未估计；预览后查看背景、材料与初值。");
    }
    m_quickActions->setVisible(!visible.isEmpty());
    m_moreOperations->setVisible(!m_entries.empty());
    m_noticeLabel->setVisible((m_help->isChecked() || m_entries.empty()) && !m_notice.isEmpty());
    m_parameterScroll->setVisible(!m_commandRows.empty());
    m_operationTitle->setText(GetActionText(m_name, m_parameterAction));
    m_operationDescription->clear();
    if(m_name=="Roi" && m_parameterAction=="Difference")
        m_operationDescription->setText("输出：A − B");
    // 区域编辑的名称已在标签页中显示；专门运算的定义和前置条件仍保持可见。
    m_operationTitle->hide();m_operationDescription->setVisible(!m_parameterAction.isEmpty() && (m_help->isChecked() || (m_name=="Roi" && m_parameterAction=="Difference")));
    // QMenu::clear 不负责销毁子菜单；刷新前显式回收原分类容器。
    const auto oldMenus = m_operationMenu->findChildren<QMenu*>(QString(), Qt::FindDirectChildrenOnly);
    m_operationMenu->clear(); qDeleteAll(oldMenus);
    if(m_name=="Surface" && m_buttons.count("GlobalAutomatic")){
        auto* execute=m_operationMenu->addAction("按当前参数测定表面",m_buttons.at("GlobalAutomatic"),&QPushButton::click);execute->setObjectName("command_GlobalAutomatic");execute->setEnabled(m_buttons.at("GlobalAutomatic")->isEnabled());m_operationMenu->addSeparator();
    }
    if(m_forms.count(m_parameterAction)) {
        const auto name=m_parameterAction;
        auto* parameters=m_operationMenu->addMenu("当前操作参数");
        parameters->addAction("导入参数…",this,[this,name]{const auto path=QFileDialog::getOpenFileName(this,"导入参数",{},"JSON (*.json)");if(path.isEmpty())return;try{SetParameters(name,LoadJson(path));}catch(const std::exception& e){SetState({{"inputError",QString::fromUtf8(e.what())}});}});
        parameters->addAction("导出参数（JSON）…",this,[this,name]{const auto path=QFileDialog::getSaveFileName(this,"导出参数",{},"JSON (*.json)");if(path.isEmpty())return;try{if(!ExportParameters(name,path,"json"))throw std::runtime_error("当前操作没有可导出的参数");}catch(const std::exception& e){SetState({{"inputError",QString::fromUtf8(e.what())}});}});
        parameters->addAction("导出参数（CSV）…",this,[this,name]{const auto path=QFileDialog::getSaveFileName(this,"导出参数",{},"CSV (*.csv)");if(path.isEmpty())return;try{if(!ExportParameters(name,path,"csv"))throw std::runtime_error("当前操作没有可导出的参数");}catch(const std::exception& e){SetState({{"inputError",QString::fromUtf8(e.what())}});}});
        parameters->addAction("恢复默认",this,[this,name]{SetParameters(name,m_entries.at(name).defaults);});m_operationMenu->addSeparator();
    }
    for(const auto& action:m_nextActionIds) {
        auto* button=m_nextActions->findChild<QPushButton*>("next_"+action);
        if(!button || button->isHidden())continue;
        auto* entry=m_operationMenu->addAction(button->text(),button,&QPushButton::click);
        entry->setObjectName("nextMenu_"+action);entry->setEnabled(button->isEnabled());entry->setToolTip(button->toolTip());
    }
    if(!m_nextActionIds.isEmpty())m_operationMenu->addSeparator();
    QMap<QString, QMenu*> menus;
    for (const auto& name : m_actionOrder) {
        if (IsInternalDataAction(m_name, name)) continue;
        const auto group = GetActionGroup(name);

        if (!menus.contains(group)) { menus[group] = m_operationMenu->addMenu(group); menus[group]->setToolTipsVisible(true); }
        const bool parameter = m_commandRows.count(name) != 0;
        auto* entry = menus[group]->addAction(GetActionText(m_name,name),this,[this,name,parameter]{
            QMetaObject::invokeMethod(this,[this,name,parameter]{
                if (m_context.workflow.GetIsClosing()) return;
                if (parameter) SelectAction(name); else m_buttons.at(name)->click();
            },Qt::QueuedConnection);
        });
        entry->setObjectName((parameter ? "navigate_" : "command_") + name);
        entry->setCheckable(parameter); entry->setChecked(parameter && name == m_parameterAction);
        entry->setEnabled(parameter ? !closing : m_buttons.at(name)->isEnabled()); entry->setToolTip(m_buttons.at(name)->toolTip());
    }
    m_refreshState = {state, input, m_node, m_lastResult, graph, actions, m_currentAction, busy, closing, partSearch};
    m_hasRefreshed = true;
    QueueFocusOrder();
    SetCommandHeight();
}
QString ModulePanel::GetActionGroup(const QString& action) const
{
    if(m_name=="Roi") {
        if(action=="Begin" || action.startsWith("Draw") || QStringList{"PickSeed","Threshold","Grow","AdaptiveRectangle","AdaptivePolygon","AdaptiveLine","Crack"}.contains(action))return "创建";
        if(QStringList{"SetDraft","Edit","EditControlPoint","EndDrawing","ApplySelection","Undo","Redo"}.contains(action))return "编辑";
        if(QStringList{"SetMetadata","Copy","Visibility","Remove","OpenCrop","OpenGap"}.contains(action))return "管理";
        if(action=="SetPresentation")return "显示";
        if(QStringList{"Union","Intersection","Difference","Merge","Dilate","Erode","Open","Close","Refinement","Smoothing","RemoveSmall","KeepLargest","KeepSelected","Split","FillHoles","Invert","Clear","Transform","ApplyOperation","CancelOperation"}.contains(action))return "运算";
    }
    if (m_name == "Alignment") {
        if (action.startsWith("Export") && action.endsWith("Template")) return "对齐";
        if (QStringList{"ImportReference", "SaveRecipe", "Activate", "Deactivate","Start", "ApplyModelPose", "Cancel"}.contains(action)) return "对齐";
        if(action=="InspectGeometry")return "几何拟合";
        if(QStringList{"EvaluateVoxelVolume","VoxelVolumeResult"}.contains(action))return "体素体积";
        if(QStringList{"InspectSection","InspectPair","InspectionResult"}.contains(action))return "截面与尺寸";
        if (QStringList{"ImportNominalMesh", "EvaluateSurface", "DeviationResult", "SetDeviationDisplay"}.contains(action)) return "偏差";
        if (QStringList{"Visibility", "Result", "SetSceneDisplay"}.contains(action)) return "显示与结果";
        if (QStringList{"ExportArchive", "ExportReport", "Restore"}.contains(action)) return "报告";
    }
    if (m_name == "Crop") {
        if (QStringList{"Start", "FinishEditing", "BuildResult", "SelectOutput", "Exit", "ResetPreview"}.contains(action)) return "预览与发布";
        if (QStringList{"Mode", "AppendExact", "Box", "Plane", "Sphere", "Cylinder", "KeepInside", "RemoveInside", "PositionOnly", "SetMeshInput", "ClearMeshInput"}.contains(action)) return "裁切工具";
        if (action == "SaveRoi") return "数据与导出";
        if (action != "UseData" && action != "UnloadResult") return "文档与历史";
    }
    if (QStringList{"UseData", "UnloadResult", "Select", "SelectOutput", "Descriptor", "ResultEvidence", "LabelDescriptors", "ReadTransform", "ReadRoi"}.contains(action) || action.startsWith("Export")) return "数据与导出";
    if (QStringList{"Commit", "Discard", "Cancel", "Stop", "Exit"}.contains(action)) return "确认与退出";
    if (QStringList{"SetDisplay", "Visibility", "State", "Overlay", "Result", "SetActive", "CopyIsoToDisplay", "CopyIsoToGap", "CopyIsoToPart", "OpenAlignment"}.contains(action)) return "显示与结果";
    if (QStringList{"Paint", "Erase", "Fill", "Island", "Grow", "Undo", "Redo", "Split", "Merge", "EditSelected", "Catalog"}.contains(action)) return "对象与编辑";
    return m_commandRows.count(action) ? "参数操作" : "其他命令";
}
void ModulePanel::ObserveIfChanged()
{
    if (m_lastObservedRevision == m_observeRevision) return;
    Observe(false);
}
void ModulePanel::Observe(bool refresh)
{
    if (!onObserve || m_context.workflow.GetIsClosing() || m_isObserving) return;
    m_lastObservedRevision = m_observeRevision;
    m_isObserving = true;
    try { onObserve(); } catch (...) { m_isObserving = false; throw; }
    m_isObserving = false;
    if (refresh) RefreshWorkflow();
    if (refresh) RefreshStatistics();
    if (refresh) RefreshGrayStatistics();
}
void ModulePanel::dragEnterEvent(QDragEnterEvent* event)
{
    const auto urls = event->mimeData()->urls(); if (urls.size() == 1 && urls.front().isLocalFile()) event->acceptProposedAction();
}
void ModulePanel::dropEvent(QDropEvent* event)
{
    const auto urls = event->mimeData()->urls(); if (urls.size() != 1 || !urls.front().isLocalFile()) return;
    SetDroppedPath(urls.front().toLocalFile()); event->acceptProposedAction();
}
void ModulePanel::SetDroppedPath(const QString& path)
{
    const QFileInfo file(path); if (!file.exists()) { SetState({{"inputError", "拖入的本地路径不存在"}}); return; }
    try {
        auto* form = GetParameterEditor(m_currentAction);
        for (const auto* key : {"filePath", "plyPath", "archivePath", "outputPath", "outputDir"}) {
            auto* field = form ? form->GetField(key) : nullptr; if (!field) continue;
            auto* input = field->findChild<QLineEdit*>("value"); if (!input) continue;
            if (QString(key) != "outputDir" && !file.isFile()) { SetState({{"inputError", "此参数需要文件，不能填入目录"}}); return; }
            input->setText(QString(key) == "outputDir" && file.isFile() ? file.absolutePath() : file.absoluteFilePath());
            if (onMessage) onMessage("已填入路径：" + input->text()); return;
        }
        QString action = m_name == "Data" ? "Load" : m_name == "Crop" ? "SetMeshInput" : m_name == "Alignment" ? "ImportReference" : QString();
        if (!action.isEmpty() && m_entries.count(action)) {
            SetParameterPatch(action, {{m_name == "Crop" ? "plyPath" : "filePath", file.absoluteFilePath()}});
            if (onMessage) onMessage("已填入路径：" + file.absoluteFilePath() + "，请核对参数后点击对应业务按钮。");
        } else if (onMessage) onMessage("请将文件拖入对应的路径输入框。");
    } catch (const std::exception& e) { SetState({{"inputError", QString::fromUtf8(e.what())}}); }
}
ParameterEditor* ModulePanel::GetParameterEditor(const QString& action) const
{
    const auto it = m_forms.find(action); return it == m_forms.end() ? nullptr : it->second;
}
QJsonObject ModulePanel::GetParameters() const
{
    const auto* form = GetParameterEditor(m_currentAction); return form ? form->GetValue().toObject() : QJsonObject{};
}
void ModulePanel::SetParameters(const QString& action, const QJsonObject& values)
{
    if (!m_entries.count(action)) throw std::invalid_argument("不存在该操作");
    auto parameters = m_entries.at(action).defaults;
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (!parameters.contains(it.key())) throw std::invalid_argument(("此操作不支持参数：" + GetParameterText(it.key())).toStdString());
        parameters[it.key()] = it.value();
    }
    m_currentAction = action;
    if (auto* form = GetParameterEditor(action)) {
        if (form->GetHasInputs()) m_parameterAction = action;
        form->SetValue(parameters);
        Observe(false);
        // 观察先同步外部模式/目标上下文，再保留调用者本次明确提供的草稿。
        if (!values.isEmpty()) form->SetPatch(values);
    }
    else if (!values.isEmpty()) throw std::invalid_argument("此操作不需要参数");
    Observe(false); RefreshWorkflow();
    QueueParameterFocus();
}
void ModulePanel::SetParameterPatch(const QString& action, const QJsonObject& patch)
{
    if (!m_entries.count(action)) throw std::invalid_argument("参数目标不存在");
    if(action=="GraphInfo" && patch.contains("graphRevision"))m_sourceRoot.clear();
    if(m_currentAction!=action && getColorParameters && (action=="SetDisplay"||action=="SetDeviationDisplay")) {
        if(auto* form=GetParameterEditor(action)){const auto applied=getColorParameters();if(!applied.isEmpty())form->SetPatch(applied);}
    }
    m_currentAction = action;
    if (auto* form = GetParameterEditor(action)) {
        if (form->GetHasInputs()) m_parameterAction = action;
        auto values = patch; QJsonObject target;
        // 删除语义的内部元数据只给业务处理器，不进入参数表单。
        if (action == QStringLiteral("UnloadResult"))
            for (const auto* key : {"isResult", "isRetained", "resultKind", "generation"}) values.remove(QString::fromLatin1(key));
        for (const auto* key : {"viewId", "viewScope", "target"}) if (values.contains(key)) { target[key] = values.take(key); }
        if (!target.isEmpty()) form->SetPatch(target);
        // 即使没有显式 target，外部输入/工具栏也可能已改变观察上下文。
        Observe(false);
        if (!values.isEmpty()) form->SetPatch(values);
    }
    else if (!patch.isEmpty()) throw std::invalid_argument("此操作不需要参数");
    // 每张卡片保留自己的控件；切换或修改其他字段不读取、重建或丢弃未完成输入。
    Observe(false); RefreshWorkflow();
    QueueParameterFocus();
}
void ModulePanel::QueueParameterFocus()
{
    if (m_parameterFocusQueued) return;
    m_parameterFocusQueued = true;
    QMetaObject::invokeMethod(this, [this] {
        if (!isVisible()) { m_parameterFocusQueued = false; return; }
        // 激活新页面布局后，待其产生的 resize/layout 事件送达再定位；只安排两次事件，不使用刷新 timer。
        m_actionLayout->activate();
        QMetaObject::invokeMethod(this, [this] {
            m_parameterFocusQueued = false;
            if (!isVisible() || m_context.workflow.GetIsClosing() || !m_cards.count(m_parameterAction) || !m_cards.at(m_parameterAction)->isVisible()) return;
            m_parameterScroll->verticalScrollBar()->setValue(m_cards.at(m_parameterAction)->mapTo(m_parameterScroll->widget(), QPoint()).y());
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}
namespace {
enum class AlgorithmVerb { Calculate, Segment, Measure };
struct AlgorithmSpec final {
    const char* module;
    const char* action;
    const char* name;
    AlgorithmVerb verb;
    const char* cancel = "";
    bool targetRequest = false;
};

const AlgorithmSpec* FindAlgorithm(const QString& module, const QString& action)
{
    using V = AlgorithmVerb;
    // 动作白名单独立于 TestPolicy。PartEdit 动作注册在 Part 面板。
    static const AlgorithmSpec actions[]{
        {"Surface", "GlobalAutomatic", "表面测定", V::Measure, "Stop", true},
        {"Surface", "Determine", "表面测定", V::Measure, "Stop", true},
        {"Surface", "Preview", "表面测定", V::Measure, "Stop", true},
        {"Part", "Start", "零件分割", V::Segment, "Stop"},
        {"Part", "Grow", "区域生长", V::Segment, "Stop"},
        {"Part", "Split", "零件拆分", V::Segment, "Stop"},
        {"Part", "Merge", "零件合并", V::Segment, "Stop"},
        {"Part", "Fill", "孔洞填充", V::Segment, "Stop"},
        {"Part", "Island", "孤岛移除", V::Segment, "Stop"},
        {"Part", "Paint", "零件画笔", V::Segment, "Stop"},
        {"Part", "Erase", "零件擦除", V::Segment, "Stop"},
        {"Part", "Remove", "零件移除", V::Segment, "Stop"},
        {"Part", "Undo", "零件撤销", V::Segment, "Stop"},
        {"Part", "Redo", "零件重做", V::Segment, "Stop"},
        {"Part", "Commit", "零件编辑", V::Segment},
        {"Roi", "Threshold", "阈值分割", V::Segment, "CancelOperation"},
        {"Roi", "Grow", "区域生长", V::Segment, "CancelOperation"},
        {"Roi", "Crack", "暗裂纹", V::Segment, "CancelOperation"},
        {"Roi", "Split", "连通域分割", V::Segment, "CancelOperation"},
        {"Roi", "KeepLargest", "保留最大连通域", V::Segment, "CancelOperation"},
        {"Roi", "KeepSelected", "保留选定连通域", V::Segment, "CancelOperation"},
        {"Roi", "RemoveSmall", "移除小连通域", V::Segment, "CancelOperation"},
        {"Roi", "SurfaceMesh", "表面选区", V::Segment, "CancelOperation"},
        {"Roi", "AdaptiveRectangle", "自适应矩形", V::Segment, "CancelOperation"},
        {"Roi", "AdaptivePolygon", "自适应多边形", V::Segment, "CancelOperation"},
        {"Roi", "AdaptiveLine", "自适应线", V::Segment, "CancelOperation"},
        {"Roi", "Union", "布尔并集", V::Calculate, "CancelOperation"},
        {"Roi", "Intersection", "布尔交集", V::Calculate, "CancelOperation"},
        {"Roi", "Difference", "布尔差集", V::Calculate, "CancelOperation"},
        {"Roi", "Merge", "区域合并", V::Calculate, "CancelOperation"},
        {"Roi", "Dilate", "区域膨胀", V::Calculate, "CancelOperation"},
        {"Roi", "Erode", "区域腐蚀", V::Calculate, "CancelOperation"},
        {"Roi", "Open", "形态学开运算", V::Calculate, "CancelOperation"},
        {"Roi", "Close", "形态学闭运算", V::Calculate, "CancelOperation"},
        {"Roi", "Refinement", "轮廓优化", V::Calculate, "CancelOperation"},
        {"Roi", "Smoothing", "轮廓平滑", V::Calculate, "CancelOperation"},
        {"Roi", "FillHoles", "区域填孔", V::Calculate, "CancelOperation"},
        {"Roi", "Invert", "区域反选", V::Calculate, "CancelOperation"},
        {"Roi", "Clear", "区域清除", V::Calculate, "CancelOperation"},
        {"Roi", "Transform", "区域变换", V::Calculate, "CancelOperation"},
        {"Wall", "Start", "壁厚分析", V::Calculate, "Cancel", true},
        {"Wall", "SetEvaluation", "壁厚分析", V::Calculate, "Cancel", true},
        {"Gap", "Start", "间隙分析", V::Calculate, "Exit"},
        {"Gap", "Evaluate", "间隙分析", V::Calculate, "Exit"},
        {"Artifact", "Ring", "伪影去除", V::Calculate, "Cancel"},
        {"Artifact", "Diffusion", "伪影去除", V::Calculate, "Cancel"},
        {"Artifact", "Combined", "伪影去除", V::Calculate, "Cancel"},
        {"Artifact", "Recompute", "伪影去除", V::Calculate, "Cancel"},
        {"Alignment", "Start", "配准对齐", V::Calculate, "Cancel", true},
        {"Alignment", "EvaluateSurface", "表面偏差", V::Calculate, "Cancel", true},
        {"Alignment", "InspectGeometry", "几何拟合", V::Calculate, "Cancel", true},
        {"Alignment", "InspectSection", "截面与尺寸", V::Calculate, "Cancel", true},
        {"Alignment", "InspectPair", "截面与尺寸", V::Calculate, "Cancel", true},
        {"Alignment", "EvaluateVoxelVolume", "体素体积", V::Calculate, "Cancel", true},
        {"Crop", "BuildResult", "正交裁切", V::Calculate},
    };
    for (const auto& spec : actions)
        if (module == QLatin1String(spec.module) && action == QLatin1String(spec.action)) return &spec;
    return nullptr;
}
}

std::optional<AlgorithmActivity> ModulePanel::GetAlgorithmActivity() const
{
    if (m_context.workflow.GetIsClosing()) return std::nullopt;
    const auto record = m_algorithmId ? m_context.records.GetRecord(m_algorithmId) : QJsonObject{};
    const auto action = getRunningRoiAction ? getRunningRoiAction() : record["action"].toString();
    if (action.isEmpty()) return std::nullopt;
    const auto* spec = FindAlgorithm(m_name, action);
    if (!spec) return std::nullopt;

    AlgorithmActivity activity;
    activity.operationId = m_algorithmId;
    activity.message = QString::fromUtf8(spec->name);
    switch (spec->verb) {
    case AlgorithmVerb::Calculate: activity.message += QStringLiteral("正在计算中…"); break;
    case AlgorithmVerb::Segment: activity.message += QStringLiteral("正在分割中…"); break;
    case AlgorithmVerb::Measure: activity.message += QStringLiteral("正在测定中…"); break;
    }
    const auto requestId = record["admission"].toObject()["requestId"].toString();
    activity.action = action;
    activity.requestId = requestId;
    const auto cancel = QString::fromLatin1(spec->cancel);
    if (activity.operationId && m_entries.count(cancel)
        && (!spec->targetRequest || (!requestId.isEmpty() && requestId != "0"))) {
        activity.cancelAction = cancel;
        if (spec->targetRequest) activity.cancelParameters["targetRequestId"] = requestId;
    }
    if (getAlgorithmProgress) activity.progress01 = getAlgorithmProgress(requestId);
    return activity;
}

std::uint64_t ModulePanel::SendAction(const QString& name, const QJsonObject& params, Completion onComplete)
{
    Observe();
    const auto session = GetSession();
    const auto id = m_context.records.StartRecord(m_name, name, params,
        GetDescriptor(session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{}));
    if (onComplete) m_completions.emplace(id,std::move(onComplete));
    if (!session || !m_entries.count(name)) {
        SetComplete(id, "Rejected", {{"message", "会话或操作不可用"}});
        return id;
    }
    const auto& entry = m_entries.at(name);
    auto reason = GetActionRequirement(m_name, name, m_observed, session->GetImageDescriptor().has_value(), params);
    try { if (reason.isEmpty() && validateAction) reason = validateAction(name, params); }
    catch (const std::exception& error) { SetComplete(id, "InvalidInput", {{"message", QString::fromUtf8(error.what())}}); return id; }
    if (!reason.isEmpty()) { SetComplete(id, "Rejected", {{"message", reason}}); return id; }
    if (!m_context.workflow.StartOperation(id, entry.policy, entry.exitTools, m_name)) {
        const auto busy=m_context.workflow.GetBusyOperation();
        const auto record=busy?m_context.records.GetRecord(busy):QJsonObject{};
        std::cout<<"ACTION_REJECT module="<<m_name.toStdString()<<" action="<<name.toStdString()
                 <<" busy="<<QString::number(busy).toStdString()
                 <<" busyModule="<<record["module"].toString().toStdString()
                 <<" busyAction="<<record["action"].toString().toStdString()
                 <<" closing="<<(m_context.workflow.GetIsClosing()?1:0)<<std::endl;
        SetComplete(id, "Rejected", {{"message", "正在关闭、计算占用或交互尚未收口"}});
        return id;
    }
    m_pending.insert(id);
    if(m_name=="View" && entry.policy!=TestPolicy::Read
        && params["viewId"].toString("primary-3d")=="primary-3d"
        && params["viewScope"].toString("all")!="slices")
        m_context.workflow.primaryPresentationCommand=id;
    try { entry.action(id, params); }
    catch (const std::exception& error) { SetComplete(id, "InvalidInput", {{"message", QString::fromUtf8(error.what())}}); }
    RefreshWorkflow();
    return id;
}
bool ModulePanel::ExportParameters(const QString& action, const QString& path, const QString& format)
{
    const auto form = m_forms.find(action);
    if (form == m_forms.end() || !form->second) return false;
    const auto value = form->second->GetValue().toObject();
    if (format != "csv") {
        ExportJson(path, value);
        return true;
    }
    QVector<Csv::Row> rows;
    for (auto it = value.begin(); it != value.end(); ++it)
        Csv::AppendRows("参数", it.key(), it.value(), rows);
    QString text = Csv::Line({"参数", "值", "类型"});
    for (const auto& row : rows) text += Csv::Line({row.field, row.value, row.type});
    // UTF-8 BOM 便于 Excel 识别中文；正文 CRLF。
    const auto bytes = QByteArray("\xEF\xBB\xBF") + text.toUtf8();
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        throw std::runtime_error("参数 CSV 保存失败");
    std::cout << "PARAMEXPORT action=" << action.toStdString() << " format=csv rows="
              << rows.size() << " path=" << path.toStdString() << '\n';
    return true;
}
QString ModulePanel::GetExecutionFailureText(const QString& moduleName, const QString& status,
    const QJsonObject& result)
{
    Q_UNUSED(status)
    const auto detail = result.value("message").toString();
    // 表面峰估失败（ThresholdUnreliable=6）与英文峰估原文要变成可操作的中文引导，
    // 不能吞成笼统兜底句；其它模块只给对应业务的简明中文。
    const bool peakEstimateFailure = (moduleName == "Surface" && result.value("failureReason").toInt(-1) == 6)
        || detail.contains("could not identify two reliable peaks",Qt::CaseInsensitive)
        || detail.contains("Material ISO threshold must lie strictly",Qt::CaseInsensitive)
        || detail.contains("无法识别可靠双峰");
    if(peakEstimateFailure) {
        return moduleName=="Surface"
            ? QStringLiteral("表面材料灰度区间估计未能识别可靠的背景/材料双峰；请在“灰度模式”把阈值来源切换为“手动设置”，填写初始 ISO 或背景/材料灰度后重试。")
            : QStringLiteral("灰度直方图未能识别可靠的背景/材料双峰；请手动填写背景/材料灰度或检出阈值后重试。");
    }
    // SurfaceFailureReason：4=InvalidRoi，5=UnsupportedRoi。ROI 原因必须给出可执行的
    // 下一步，不能落成“请检查输入与参数”的笼统兜底。
    const auto surfaceFailure = moduleName == "Surface" ? result.value("failureReason").toInt(-1) : -1;
    if (surfaceFailure == 5)
        return QStringLiteral("表面测定的 ROI 无法按当前方式处理：局部表面测定只支持盒形裁切等凸平面 ROI（球/圆柱/掩码/带挖除/平面裁切暂不支持），部分 ROI 形状也不支持选区裁片。请改用“裁片（完整表面）”，或把 ROI 改为盒形裁切后重试。");
    if (surfaceFailure == 4)
        return QStringLiteral("表面测定使用的 ROI 无效或与当前数据源不一致；请重新选择当前数据源的 ROI 后再生成表面。");
    bool hasCjk=false;for(const QChar ch:detail)if(ch.unicode()>=0x4E00&&ch.unicode()<=0x9FFF){hasCjk=true;break;}
    const bool technical=detail.contains('=') || detail.contains("bytes",Qt::CaseInsensitive)
        || detail.contains("revision",Qt::CaseInsensitive);
    if(moduleName=="Surface") {
        // 表面页的失败必须落到可执行的下一步，不能显示通用“操作未完成”。
        if(hasCjk && !technical && !detail.trimmed().isEmpty())
            return QStringLiteral("表面测定未完成：") + detail;
        return QStringLiteral("表面测定未完成；请检查当前输入与参数后重试；若使用自动阈值，可在“灰度模式”切换为“手动设置”并填写初始 ISO 或背景/材料灰度。");
    }
    if(!hasCjk || technical)
        return QStringLiteral("操作未完成，请检查输入与前置条件。");
    return detail;
}
void ModulePanel::SetComplete(std::uint64_t id, const QString& status, QJsonObject result){
    if (m_name == "View") {
        auto& workflow = m_context.workflow;
        const auto pending = workflow.pendingOpacityIntents.extract(id);
        auto& intent = workflow.primaryOpacityIntent;
        if (status == "Succeeded" && id > intent.operation) {
            if (!pending.empty()) intent = pending.mapped();
            else {
                // SendRequest 可以在返回接纳前同步完成，此时尚无在途记录。
                const auto record = m_context.records.GetRecord(id);
                const auto session = GetSession();
                if (session && !record["isTerminal"].toBool() && SetsPrimaryOpacity(record)) {
                    if (const auto view = session->GetRenderViewState({"primary-3d"}))
                        intent = {id, view->dataRevision};
                }
            }
        }
    }
    m_pending.erase(id);
    if (m_algorithmId == id) {
        m_algorithmId = 0;
        if (onAlgorithmActivityChanged) onAlgorithmActivityChanged();
    } else if (getRunningRoiAction && onAlgorithmActivityChanged) {
        const auto action = m_context.records.GetRecord(id)["action"].toString();
        // 取种预览没有独立动作记录，用户取消时仍在本轮关闭浮窗。
        if (action == "Cancel" || action == "CancelOperation") onAlgorithmActivityChanged();
    }
    // 最后一个在途请求结束：只发一次通知，由接收方经既有队列合并后再观察/回读。
    if (m_pending.empty() && onPendingDrained) onPendingDrained();
    const auto session = GetSession();
    m_context.records.SetComplete(id, status, result,
        GetDescriptor(session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{}));
    m_context.workflow.SetComplete(id);
    m_viewReport->hide();m_viewReport->setProperty("reportResult",QString());
    if(m_context.workflow.getReportAvailable && m_context.workflow.readReports.count(m_name)
        && QStringList{"Succeeded","SucceededWithDisplayFailure","FullyDetermined","Observed","Published"}.contains(status)) {
        const auto action=m_context.records.GetRecord(id)["action"].toString();
        const auto preferred=m_name=="Surface"?QString("generation"):m_name=="Artifact"?QString("qualityReport"):m_name=="Alignment" && action=="EvaluateSurface"?QString("deviation"):m_name=="Alignment" && action.startsWith("Inspect")?QString("inspection"):QString();
        if(!preferred.isEmpty() && m_context.workflow.getReportAvailable(m_name,result[preferred].toString())) {
            m_viewReport->setProperty("reportResult",result[preferred].toString());m_viewReport->show();
        } else if(m_name!="Surface" || result["generation"].toString().isEmpty())
        for(const auto* key:{"inspection","deviation","voxelVolume","resultSet","mesh","generation","qualityReport","result"}) {
            const auto ref=result[key].toString();if(!ref.isEmpty() && !ref.endsWith(":0") && m_context.workflow.getReportAvailable(m_name,ref)){m_viewReport->setProperty("reportResult",ref);m_viewReport->show();break;}
        }
    }
    if(QStringList{"Failed","Rejected","InvalidInput","SourceChanged"}.contains(status)) {
        // 后端原文只进日志与诊断面板；界面只保留中文可读说明。
        const auto detail = GetExecutionFailureText(m_name, status, result);
        m_executionMessage->setText("上次操作 · "+detail); m_executionMessage->show();
        // 底栏高度按可见行重算；否则 maximumHeight 仍锁在无消息高度，提示被裁剪。
        SetCommandHeight();
    } else if(status!="Observed" && status!="ParametersCopied") {
        const bool wasVisible = m_executionMessage->isVisible();
        m_executionMessage->clear(); m_executionMessage->hide();
        // 成功/普通观察后收起提示，同时把底栏高度还给内容区。
        if (wasVisible) SetCommandHeight();
    }
    SetState(m_context.records.GetRecord(id));
    const auto found=m_completions.find(id);
    if(found!=m_completions.end()) {
        auto complete=std::move(found->second); m_completions.erase(found);
        // The receiver owns delivery; consumers with replaceable requests validate their epoch hereafter.
        QMetaObject::invokeMethod(this,[complete=std::move(complete),status,result]{complete(status,result);},Qt::QueuedConnection);
    }
}
void ModulePanel::SetAdmission(std::uint64_t id, bool accepted, QJsonObject raw)
{
    raw["isAccepted"] = accepted;
    m_context.records.SetAdmission(id, raw);
    const auto record = m_context.records.GetRecord(id);
    if (!accepted && !record["isTerminal"].toBool()) SetComplete(id, "Rejected", raw);
    if (accepted && !record["isTerminal"].toBool() && SetsPrimaryOpacity(record)) {
        if (const auto session = GetSession()) {
            if (const auto view = session->GetRenderViewState({"primary-3d"}))
                m_context.workflow.pendingOpacityIntents.insert_or_assign(id, TestWorkflow::OpacityIntent{id, view->dataRevision});
        }
    }
    if (accepted && m_pending.count(id) && FindAlgorithm(m_name, record["action"].toString())) {
        m_algorithmId = id;
        // 在派发栈返回后再呈现，同步终态会先清除该 id。
        QMetaObject::invokeMethod(this, [this] {
            if (onAlgorithmActivityChanged) onAlgorithmActivityChanged();
        }, Qt::QueuedConnection);
    }
    RefreshWorkflow();
}
void ModulePanel::SetState(const QJsonObject& value)
{
    ++m_observeRevision;
    if (value.contains("operationId") && value["isTerminal"].toBool()) {
        const auto result = value["result"].toObject();
        if (result.contains("mask") || result.contains("samples") || result.contains("residuals")) m_lastResult = result;
    }
    if (!value.contains("operationId") && !value.contains("inputError")) {
        m_observed = value;
        if (onStateChanged) onStateChanged(m_observed);
    }
    if (value.contains("inputError")) {
        const auto message=GetDisplayName() + " ｜ 参数错误：" + value["inputError"].toString();
        if(onMessage)onMessage(message);SetFeedback(message,"error");
    }
    if (!value.contains("operationId") && (value["progress"].isDouble() || value["progressPercent"].isDouble())) {
        if (!value["requestId"].isString()) return;
        const double progress = value["progressPercent"].isDouble() ? value["progressPercent"].toDouble() : value["progress"].toDouble() * 100.0;
        if (!std::isfinite(progress) || progress < 0 || progress > 100) return;
        for (const auto id : m_pending) {
            const auto admission = m_context.records.GetRecord(id)["admission"].toObject();
            if (value["requestId"] != admission["requestId"]) continue;
            m_context.records.SetProgress(id, static_cast<int>(progress));
        }
    }
    RefreshWorkflow();
}
QString ModulePanel::GetDisplayName() const { return GetModuleText(m_name); }
void ModulePanel::SetNotice(const QString& text)
{
    m_notice = text; m_noticeLabel->setText(text); m_help->setToolTip(text);
    m_noticeLabel->setVisible((m_help->isChecked() || m_entries.empty()) && !text.isEmpty());
    if (m_entries.empty()) {
        m_parameterScroll->hide(); m_parameterTabs->hide(); m_commandArea->hide();
        m_quickActions->hide(); m_moreOperations->hide(); m_operationTitle->hide(); m_operationDescription->hide();
    }
}
QStringList ModulePanel::GetActions() const
{
    QStringList result;
    for (const auto& entry : m_entries) result.append(entry.first);
    return result;
}
void ModulePanel::SendHost(std::uint64_t id, HostRequest&& request, const QString& admissionTarget)
{
    const auto session = GetSession();
    if (!session) { SetComplete(id, "Rejected", {{"message", "会话已停止"}}); return; }
    const QPointer<ModulePanel> owner(this);
    const auto admission = session->SendRequest(std::move(request), [owner, id](HostResult result) {
        if (owner) owner->SetComplete(id, result.isSucceeded ? "Succeeded" : "Failed",
            {{"errorCode", static_cast<int>(result.errorCode)}, {"message", QString::fromStdString(result.message)}});
    });
    QJsonObject raw{{"errorCode", static_cast<int>(admission.errorCode)}, {"message", QString::fromStdString(admission.message)}};
    if (!admissionTarget.isEmpty()) raw["target"] = admissionTarget;
    SetAdmission(id, admission.status == HostAdmissionStatus::Accepted, raw);
}
void ModulePanel::SetInput(std::uint64_t id, const DataRevisionRef& revision)
{
    const auto descriptor = GetSession()->GetImageDescriptor();
    if (!descriptor) throw std::invalid_argument("当前输入不存在");
    HostDataSelectRequest request;
    request.dataRevision = revision;
    request.expectedBindingRevision = descriptor->bindingRevision;
    m_context.records.SetAdmission(id, {{"target", GetRefText(revision)},
        {"expectedBindingRevision", QString::number(request.expectedBindingRevision)}});
    SendHost(id, std::move(request));
}
HostViewTargets GetAllViews()
{
    return {{"primary-3d", "slice-top-down", "slice-front-back", "slice-left-right"}, {}};
}
HostViewTargets GetMainViews() { return {{"primary-3d"}, {}}; }
HostViewTargets GetPartViews() { return GetAllViews(); }
}
