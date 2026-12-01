#include "Support/ObjectBrowser.h"
#include <QStyleOptionViewItem>
#include <vtkScalarBarActor.h>
#include <vtkActor2D.h>
#include <vtkPolyDataMapper2D.h>
#include <vtkPropCollection.h>
#include <vtkTextMapper.h>
#include <vtkTextProperty.h>
#include <QRegularExpression>
// 测试用途：自动执行实际页面入口的合成回归或指定用例，验证中文分派、业务日志和生命周期。
#include "TestCaseRunner.h"
#include "Host/HostFeature.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Host/Internal/FeatureRuntimePort.h"
#include "Host/Internal/HostSessionAccess.h"
#if defined(MANUAL_ROI)
#include "Host/RoiEditingHostFeature.h"
#endif
#if defined(MANUAL_WALL)
#include "Host/WallThicknessHostFeature.h"
#endif
#include "App/TestWindow.h"
#include "Support/JsonInput.h"
#include "Support/UiText.h"
#include "Support/ParameterEditor.h"
#include "Support/RoiSelection.h"
#include "Support/SceneGraph.h"
#include "Support/SceneNodes.h"
#include "Support/CatalogNodes.h"
#include "Support/ResultReport.h"

#include "Support/ReferenceDataSource.h"
#include "ReportWorkflowTests.h"
#include "Support/WorkbenchStyle.h"
#include "Support/PrototypePage.h"
#include "Support/TransferEditor.h"
#include "Interaction/InteractionControllerAccess.h"
#include <QAction>
#include "App/PrototypePages.h"
#include <QTabWidget>
#include <QDialog>
#include <QToolButton>
#include <QMessageBox>
#include <QMenu>
#include <QTableWidget>
#include <QSplitter>
#include <QScrollArea>
#include <QScrollBar>
#if defined(MANUAL_ALIGNMENT)
#include "Modules/AlignmentInput.h"
#endif
#if defined(MANUAL_PART)
#include "Modules/PartInput.h"
#endif
#include <QScopeGuard>
#include <atomic>
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QEventLoop>
#include <QAbstractEventDispatcher>
#include <QFile>
#include <QSaveFile>
#include <QDir>
#include <QFileInfo>
#include <QFileDialog>
#include <QGridLayout>
#include <QPushButton>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QImage>
#include <QSet>
#include <QTimer>
#include <QThread>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QMouseEvent>
#include <QFocusEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QUrl>
#include <QApplication>
#include <QSignalBlocker>
#include <QGroupBox>
#include <QLineEdit>
#include <QCheckBox>
#include <QLabel>
#include <QMenu>
#include <QContextMenuEvent>
#include <QPointer>
#include <QElapsedTimer>
#include <QList>
#include <QProxyStyle>
#include <QStyleOptionComboBox>
#include <exception>
#include <stdexcept>
#include <QAbstractItemModel>
#include <QKeyEvent>
#include <QSettings>
#include <iostream>
#include <functional>
#include <optional>
#include <chrono>
#include <future>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <limits>
#include <set>
#include <utility>
#include <vector>
#include <cmath>
#include <vtkCommand.h>
#include <vtkCallbackCommand.h>
#include <vtkRenderer.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkActor.h>
#include <vtkActorCollection.h>
#include <vtkMapper.h>
#include <vtkDataSet.h>
#include <vtkImageData.h>
#include <vtkPolyData.h>
#include <vtkMatrix4x4.h>
#include <vtkProperty.h>
#include <vtkCamera.h>
#include <vtkLookupTable.h>
#include <vtkImageSlice.h>
#include <vtkImageProperty.h>
#include <vtkImageMapper3D.h>
#include <vtkPolyDataMapper.h>
#include <vtkPropCollection.h>
#include <vtkHandleRepresentation.h>
#include <vtkBoxRepresentation.h>
#include <vtkImplicitPlaneRepresentation.h>
#include <vtkPropPicker.h>
#include <vtkVolume.h>
#include <vtkVolumeCollection.h>
#include <vtkVolumeProperty.h>
#include <vtkPiecewiseFunction.h>
#include <QVTKOpenGLNativeWidget.h>
#include <QDockWidget>
#include <QToolBar>
#include <QTabBar>
namespace Manual {
void DrivePopupInteraction(const std::function<void()>& open,const std::function<bool()>& complete,
    const char* failureMessage,int timeoutMs)
{
    constexpr int pollMs=20;
    if(timeoutMs<pollMs)throw std::invalid_argument("弹窗夹具期限不能短于原生轮询周期");
    const auto closePopups=[] {
        QList<QPointer<QWidget>> widgets;
        for(auto* widget:QApplication::topLevelWidgets())widgets.append(widget);
        for(const auto& widget:widgets)if(widget && widget->isVisible()
            && (widget->windowType()==Qt::Popup || widget->isModal())) {
            if(auto* dialog=qobject_cast<QDialog*>(widget.data()))dialog->reject();
            else widget->close();
        }
    };
    bool completed=false,expired=false;std::exception_ptr failure;
    QElapsedTimer elapsed;elapsed.start();
    QTimer retry,deadline;
    // Qt5 Win32 中单次 queued 回调可在同步弹窗入口重入时先于 QMenu 出现而被消费。
    // 原生 Coarse/20ms 持续等目标；独立期限还能结束交互回调进入的嵌套弹窗。
    // 5s 默认值沿用本文件既有文件选择器夹具期限，不改变业务或渲染的期限。
    retry.setTimerType(Qt::CoarseTimer);retry.setInterval(pollMs);
    deadline.setTimerType(Qt::CoarseTimer);deadline.setSingleShot(true);
    const auto stop=[&]{retry.stop();deadline.stop();};
    const auto expire=[&]{expired=true;retry.stop();closePopups();};
    QObject::connect(&deadline,&QTimer::timeout,&deadline,[&] {
        const auto remaining=timeoutMs-elapsed.elapsed();
        if(remaining>0){deadline.start(static_cast<int>(std::max<qint64>(pollMs,remaining)));return;}
        expire();
    });
    QObject::connect(&retry,&QTimer::timeout,&retry,[&] {
        if(elapsed.elapsed()>=timeoutMs){expire();return;}
        // 回调返回成功后，同步 open 仍可能停在原生嵌套循环，期限保留到它真正返回。
        try {if(complete()){completed=true;retry.stop();}}
        catch(...){failure=std::current_exception();retry.stop();closePopups();}
    });
    retry.start();deadline.start(timeoutMs);
    try {open();}
    catch(...){stop();closePopups();throw;}
    stop();
    if(failure)std::rethrow_exception(failure);
    if(expired || !completed || elapsed.elapsed()>=timeoutMs){closePopups();throw std::runtime_error(failureMessage);}
}
namespace {
QPixmap GrabWindow(TestWindow& window)
{
    QElapsedTimer clock;clock.start();const auto result=window.grab();window.SetSynchronousSpan("Automation.Capture",clock.nsecsElapsed());return result;
}
bool GetComboEnabled(QComboBox* combo,int index) { return combo->model()->flags(combo->model()->index(index,0)).testFlag(Qt::ItemIsEnabled); }
void SelectComboIndex(QComboBox* combo,int index)
{
    constexpr int pollMs=20,timeoutMs=5000;
    auto* view=combo->view();auto* popup=view->window();
    const bool alreadyOpen=!popup->isHidden() || QApplication::activePopupWidget()==popup;
    if(combo->currentIndex()==index && !alreadyOpen)return;
    QElapsedTimer elapsed;elapsed.start();
    const auto waitFor=[&](const std::function<bool()>& ready,const char* message) {
        while(!ready() && elapsed.elapsed()<timeoutMs) {
            QEventLoop loop;QTimer observer;observer.setTimerType(Qt::CoarseTimer);observer.setInterval(pollMs);
            QObject::connect(&observer,&QTimer::timeout,&loop,[&]{if(ready() || elapsed.elapsed()>=timeoutMs)loop.quit();});
            observer.start();loop.exec();
        }
        if(elapsed.elapsed()>=timeoutMs || !ready()) {
            combo->hidePopup();popup->close();throw std::runtime_error(message);
        }
    };
    const auto waitUntilClosed=[&] {
        waitFor([&]{return popup->isHidden() && !view->isVisible() && QApplication::activePopupWidget()!=popup;},
            "原生下拉列表未在夹具期限内关闭");
    };
    if(alreadyOpen) {
        waitFor([&]{return popup->isVisible() && view->isVisible() && QApplication::activePopupWidget()==popup;},
            "已有下拉列表未在夹具期限内就绪");
        if(combo->currentIndex()==index || !combo->isVisible()) {
            QKeyEvent cancel(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(view,&cancel);
            waitUntilClosed();
            if(combo->currentIndex()==index)return;
        }
    }
    if(combo->isVisible()){
        // 展开后移动高亮，Enter 才选定；关闭列表时逐项按 Down 会实际打开每个中间表单。
        // Qt5 的展开动画会延后真正的 popup；未激活就按 Enter，动画结束可能重现旧列表。
        // 证据见任务报告“下拉列表动画与残留弹窗”；原生 Coarse/20ms 同时避免 Win32 短 timer 唤醒缺口。
        if(popup->isHidden()) {
            QKeyEvent open(QEvent::KeyPress,Qt::Key_Down,Qt::AltModifier);QApplication::sendEvent(combo,&open);
        }
        waitFor([&]{return popup->isVisible() && view->isVisible() && QApplication::activePopupWidget()==popup;},
            "原生下拉列表未在夹具期限内就绪");
        QKeyEvent first(QEvent::KeyPress,Qt::Key_Home,Qt::NoModifier);QApplication::sendEvent(view,&first);
        for(int attempt=0;view->currentIndex().row()!=index&&attempt<=combo->count();++attempt){
            QKeyEvent next(QEvent::KeyPress,view->currentIndex().row()<index?Qt::Key_Down:Qt::Key_Up,Qt::NoModifier);QApplication::sendEvent(view,&next);
        }
        QKeyEvent enter(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);QApplication::sendEvent(view,&enter);
        const bool selected=combo->currentIndex()==index;
        if(!selected){combo->hidePopup();popup->close();}
        waitUntilClosed();
        if(!selected)throw std::runtime_error("原生下拉列表未选中目标条目");
        return;
    }
    QKeyEvent home(QEvent::KeyPress,Qt::Key_Home,Qt::NoModifier);QApplication::sendEvent(combo,&home);
    for(int i=0;i<index;++i){QKeyEvent next(QEvent::KeyPress,Qt::Key_Down,Qt::NoModifier);QApplication::sendEvent(combo,&next);}
}

bool Wait(const std::function<bool()>& done, int timeoutMs = 0)
{
    QElapsedTimer elapsed;elapsed.start();
    for(;;) {
        if(done())return true;
        const auto remaining=static_cast<qint64>(timeoutMs)-elapsed.elapsed();
        if(timeoutMs>0 && remaining<=0)return false;
        QEventLoop loop;QTimer deadline,observer;deadline.setSingleShot(true);
        bool quitting=false;
        QObject::connect(QCoreApplication::instance(),&QCoreApplication::aboutToQuit,&loop,[&]{quitting=true;loop.quit();});
        if(timeoutMs==0) {
            // StopPending 等状态未必继续投递事件；观察周期不构成任务期限。
            QObject::connect(&observer,&QTimer::timeout,&loop,[&]{if(done())loop.quit();});observer.start(10);
        } else QObject::connect(QAbstractEventDispatcher::instance(),&QAbstractEventDispatcher::aboutToBlock,&loop,
            [&]{if(done())loop.quit();});
        QObject::connect(&deadline,&QTimer::timeout,&loop,&QEventLoop::quit);
        if(timeoutMs>0)deadline.start(static_cast<int>(remaining));loop.exec();
        if(quitting)return false;
        // 观察回调可能在退出事件循环时又触发视图更新；未到期限则继续等真正就绪。
    }
}
bool GetCropFramesReady(const QJsonObject& state)
{
    // 相同输入仍可能显示旧历史头；视图就绪位不能替代本次裁剪帧的身份。
    return state["framesReady"].toBool() && !state["isBusy"].toBool()
        && state["appliedHead"].isString() && state["renderedHead"].isString()
        && state["appliedHead"] == state["renderedHead"];
}
QAction* GetCropConfirmationCommand(ModulePanel* panel)
{
    return panel->findChild<QToolButton*>("moreOperations")->menu()->findChild<QAction*>("command_FinishEditing");
}
bool GetCropConfirmationEnabled(ModulePanel* panel)
{
    const auto* primary=panel->findChild<QPushButton*>("businessPrimary");
    if(primary && primary->isVisible() && primary->property("businessAction")=="FinishEditing")return primary->isEnabled();
    const auto* command=GetCropConfirmationCommand(panel);return command && command->isEnabled();
}
void DumpCropConfirmation(ModulePanel* panel)
{
    const auto* command=GetCropConfirmationCommand(panel);const auto* primary=panel->findChild<QPushButton*>("businessPrimary");
    std::cerr<<"CROP_NOTIFICATION_STATE command="<<(command && command->isEnabled())
        <<" primary="<<(primary?primary->property("businessAction").toString().toStdString():"missing")
        <<" primaryEnabled="<<(primary && primary->isEnabled())<<" state="<<GetJsonText(panel->GetObservedState()).toStdString()<<std::endl;
}
void Check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
    std::cout << "PASS: " << message << std::endl;
}
// 工作台现行侧栏入口是 QDockWidget 的 toggleViewAction（窗口菜单项），旧按钮名已不存在。
static bool SidebarControlsHidden()
{
    const auto value=qEnvironmentVariable("MVVCVTK_AUTOMATION_HIDE_SIDEBARS");
    return value=="1" || value.compare("true",Qt::CaseInsensitive)==0;
}
static QAction* GetColumnToggle(TestWindow& window, const char* column)
{
    if(SidebarControlsHidden())return nullptr;
    return window.findChild<QAction*>(QString::fromLatin1(column)=="objects" ? "toggleObjectDock" : "toggleParameterDock");
}
static QDockWidget* GetColumnDock(TestWindow& window, const char* column)
{
    if(SidebarControlsHidden())return nullptr;
    return window.findChild<QDockWidget*>(QString::fromLatin1(column)=="objects" ? "sceneDock" : "parameterDock");
}
// 现行导航入口是顶栏 QAction nav-<page>；触发后必须看到对应业务页，不能只发请求不验证。
// 重设计工作台把面板控件嵌入原型页，ModulePanel 容器本身不显示，因此以“当前实际页面绑定
// 该模块面板”判定导航结果；页面是否可见由 checkPage 随后的可见页/主入口断言继续把关。
// quiet 供定时器轮换使用：不在定时回调里抛异常或刷屏，覆盖断言由调用方前置检查。
static bool NavigateToModule(TestWindow& window,const QString& module,bool quiet=false)
{
    auto* action=window.findChild<QAction*>("nav-"+module);
    if(!action){ if(quiet)return false; throw std::runtime_error("current navigation exposes the requested module"); }
    action->trigger();
    QCoreApplication::processEvents();
    auto* panel=window.GetModule(module);
    if(!panel){ if(quiet)return false; throw std::runtime_error("navigation names a compiled module"); }
    // ActivePanel() 是当前可见页对应的后端模块（公开只读）；ModulePanel 容器本身不显示。
    const bool revealed=window.ActivePanel()==panel;
    if(!quiet)Check(revealed,"actual navigation control reveals the requested module page");
    return revealed;
}
static bool ApplyColumnVisible(TestWindow& window, const char* column, bool visible)
{
    auto* toggle=GetColumnToggle(window,column);
    if(!toggle)return false;
    if(toggle->isChecked()!=visible)toggle->trigger();
    return true;
}
// 当前可见业务入口在原型页页脚：objectName 为动作 id、uiPrimary=true 的主按钮。
static QPushButton* FindPrototypePrimary(QWidget* page)
{
    for(auto* button:page->findChildren<QPushButton*>())
        if(button->isVisible() && button->property("uiPrimary").toBool())return button;
    return nullptr;
}
void CheckCropPendingConfirmation(ModulePanel* panel,const QJsonObject& state)
{
    // 正式 ROI 可在工具未激活时确认；可见主按钮的约束不能依赖 isActive。
    const auto* primary=panel->findChild<QPushButton*>("businessPrimary");
    if(primary && primary->isVisible() && primary->property("businessAction")=="FinishEditing")
        Check(!primary->isEnabled() && !primary->toolTip().isEmpty(),
            "unfinished crop presentation disables the visible confirmation primary with a reason");
    // 后台面板的隐藏投影不代表当前可操作入口；活动页再核对真实菜单动作。
    if(panel->isVisible() && state["isActive"].toBool()) {
        const auto* action=GetCropConfirmationCommand(panel);
        Check(action && action->isVisible() && !action->isEnabled() && !action->toolTip().isEmpty(),
            "unfinished active crop presentation disables the actual FinishEditing menu command with a reason");
    }
}
void CheckPopupInteraction()
{
    constexpr int intervalMs=20;
    QMenu delayed;auto* action=delayed.addAction("目标动作");int triggers=0,earlyChecks=0;
    QObject::connect(action,&QAction::triggered,&delayed,[&]{++triggers;});
    DrivePopupInteraction([&] {
        QEventLoop beforePopup;QTimer pause;pause.setTimerType(Qt::CoarseTimer);pause.setSingleShot(true);
        QObject::connect(&pause,&QTimer::timeout,&beforePopup,&QEventLoop::quit);
        pause.start(intervalMs*3);beforePopup.exec();delayed.exec(QPoint(30,30));
    },[&] {
        if(QApplication::activePopupWidget()!=&delayed){++earlyChecks;return false;}
        action->trigger();delayed.close();return true;
    },"delayed popup fixture did not complete");
    Check(earlyChecks>0 && triggers==1 && !delayed.isVisible(),
        "popup interaction retries readiness before dispatching the real action exactly once");

    // 原生菜单取消可让 exec 提前返回；下面三项需要入口一直阻塞到夹具主动结束。
    // 先显示 modal 固定就绪前提，再开始原有的交互期限，避免把窗口准备调度当成被测超时。
    QDialog outer;QDialog unavailable(&outer);outer.setWindowTitle("外层窗口");unavailable.setWindowTitle("等待目标");
    outer.setModal(true);outer.show();unavailable.setModal(true);unavailable.show();QCoreApplication::processEvents();
    bool expired=false,sawExpectedPopup=QApplication::activeModalWidget()==&unavailable;
    Check(sawExpectedPopup&&outer.isVisible()&&unavailable.isVisible(),"nested native modal fixture is ready before its interaction deadline");
    QElapsedTimer waited;waited.start();
    try {
        DrivePopupInteraction([&]{unavailable.exec();},
            [&]{sawExpectedPopup|=QApplication::activeModalWidget()==&unavailable;return false;},
            "intentional popup fixture timeout",intervalMs*5);
    }catch(const std::runtime_error& error){expired=std::string(error.what())=="intentional popup fixture timeout";}
    Check(expired && sawExpectedPopup && waited.elapsed()>=intervalMs*5 && !outer.isVisible() && !unavailable.isVisible(),
        "popup fixture timeout closes nested popups and reports an explicit failure");

    QDialog failing;failing.setWindowTitle("断言失败");failing.setModal(true);failing.show();QCoreApplication::processEvents();
    Check(QApplication::activeModalWidget()==&failing,"native assertion fixture is ready before entering its nested loop");
    bool preserved=false,attempted=false,nativeLoopReturned=false;
    try {
        DrivePopupInteraction([&]{failing.exec();nativeLoopReturned=true;},[&]()->bool {
            if(QApplication::activeModalWidget()!=&failing)return false;
            attempted=true;
            throw std::runtime_error("intentional popup assertion");
        },"popup assertion fixture did not complete");
    }catch(const std::runtime_error& error){preserved=std::string(error.what())=="intentional popup assertion";}
    Check(preserved && attempted && nativeLoopReturned && !failing.isVisible(),"popup assertion is rethrown after closing the native nested loop");

    QDialog unfinished;unfinished.setWindowTitle("回调已完成但入口未返回");unfinished.setModal(true);unfinished.show();QCoreApplication::processEvents();
    Check(QApplication::activeModalWidget()==&unfinished,"native completion fixture is ready before entering its nested loop");
    bool dispatched=false,unfinishedExpired=false;
    try {
        DrivePopupInteraction([&]{unfinished.exec();},[&] {
            if(QApplication::activeModalWidget()!=&unfinished)return false;
            dispatched=true;return true;
        },"completed callback left its popup open",intervalMs*5);
    }catch(const std::runtime_error& error){unfinishedExpired=std::string(error.what())=="completed callback left its popup open";}
    Check(dispatched && unfinishedExpired && !unfinished.isVisible(),
        "popup deadline remains armed after completion until the synchronous entry returns");

    struct RestoreEffects {
        bool general=QApplication::isEffectEnabled(Qt::UI_General),combo=QApplication::isEffectEnabled(Qt::UI_AnimateCombo);
        ~RestoreEffects(){QApplication::setEffectEnabled(Qt::UI_General,general);QApplication::setEffectEnabled(Qt::UI_AnimateCombo,combo);}
    } restoreEffects;
    QApplication::setEffectEnabled(Qt::UI_General,true);QApplication::setEffectEnabled(Qt::UI_AnimateCombo,true);
    class AnimatedComboStyle final:public QProxyStyle {
        int styleHint(QStyle::StyleHint hint,const QStyleOption* option,const QWidget* widget,QStyleHintReturn* data)const override {
            return hint==QStyle::SH_ComboBox_Popup?0:QProxyStyle::styleHint(hint,option,widget,data);
        }
    };
    class DelayedCombo final:public QComboBox {
    public:
        explicit DelayedCombo(int delayMs) {
            opening.setTimerType(Qt::CoarseTimer);opening.setSingleShot(true);opening.setInterval(delayMs);
            QObject::connect(&opening,&QTimer::timeout,this,[this]{++openings;QComboBox::showPopup();});
        }
        void showPopup()override{opening.start();returnedBeforeVisible=QApplication::activePopupWidget()!=view()->window();}
        QTimer opening;bool returnedBeforeVisible=false;int openings=0;
    } combo(intervalMs*3);
    auto* style=new AnimatedComboStyle;style->setParent(&combo);combo.setStyle(style);
    combo.addItems({"第一项","第二项","第三项"});combo.resize(240,32);combo.show();QCoreApplication::processEvents();
    int activations=0;QObject::connect(&combo,QOverload<int>::of(&QComboBox::activated),&combo,[&](int){++activations;});
    QStyleOptionComboBox option;option.initFrom(&combo);
    Check(QApplication::isEffectEnabled(Qt::UI_AnimateCombo) && !combo.testAttribute(Qt::WA_DontShowOnScreen)
        && !combo.style()->styleHint(QStyle::SH_ComboBox_Popup,&option,&combo),"native combo animation is enabled for the popup fixture");
    SelectComboIndex(&combo,2);
    Check(combo.returnedBeforeVisible && combo.openings==1 && combo.currentIndex()==2 && activations==1
        && combo.view()->window()->isHidden() && QApplication::activePopupWidget()!=combo.view()->window(),
        "delayed animated combo selects once and closes before navigation continues");
    combo.QComboBox::showPopup();SelectComboIndex(&combo,2);
    Check(combo.currentIndex()==2 && activations==1 && combo.view()->window()->isHidden(),
        "same-index selection closes its existing popup without activating another operation");

    QMenu blocked;blocked.addAction("保持原菜单动作");bool sawResidual=false,residualExpired=false;
    QTimer residue;residue.setTimerType(Qt::CoarseTimer);residue.setSingleShot(true);residue.setInterval(intervalMs);
    QObject::connect(&residue,&QTimer::timeout,&combo,[&]{combo.QComboBox::showPopup();});
    try {
        DrivePopupInteraction([&]{residue.start();blocked.exec(QPoint(30,30));},[&] {
            sawResidual|=QApplication::activePopupWidget()==combo.view()->window();return false;
        },"unrelated combo popup cannot satisfy a menu interaction",intervalMs*25);
    }catch(const std::runtime_error& error){residualExpired=std::string(error.what())=="unrelated combo popup cannot satisfy a menu interaction";}
    Check(sawResidual && residualExpired && !blocked.isVisible() && combo.view()->window()->isHidden()
        && combo.currentIndex()==2 && activations==1,"unrelated residual combo is rejected and closed without dispatching a menu action");
}
QJsonObject GetCaptureScene(const HostInternal::FrameSceneState& frame)
{
    const auto& scene = frame.scene;
    QJsonArray inputs, displays, features;
    for (const auto& input : scene.inputs)
        inputs.append(QJsonObject{{"role",QString::fromStdString(input.role)},{"source",GetRefText(input.source)}});
    for (const auto& display : scene.displays)
        displays.append(QJsonObject{{"view",QString::fromStdString(display.viewId)},
            {"feature",QString::fromStdString(display.featureId)},{"localId",QString::fromStdString(display.localId)},
            {"data",GetRefText(display.data)},
            {"operation",QJsonObject{{"feature",QString::fromStdString(display.operation.featureId)},
                {"attachmentId",QString::number(display.operation.attachmentId)},
                {"requestId",QString::number(display.operation.requestId)}}}});
    for (const auto& feature : scene.activeFeatureIds) features.append(QString::fromStdString(feature));
    QJsonObject result{{"view",QString::fromStdString(scene.id)},{"role",int(scene.role)},
        {"isAvailable",scene.isAvailable},{"presentationRevision",QString::number(scene.presentationRevision)},
        {"sceneEpoch",QString::number(frame.sceneEpoch)},{"renderedEpoch",QString::number(frame.renderedEpoch)},
        {"graphCommitId",QString::number(scene.graphCommitId)},
        {"source",scene.presentation ? GetRefText(scene.presentation->dataRevision) : QString()},
        {"bindingRevision",QString::number(scene.presentation ? scene.presentation->bindingRevision : 0)},
        {"inputs",inputs},{"displays",displays},{"activeFeatureIds",features}};
    if (scene.camera) {
        const auto& camera=*scene.camera;
        result["camera"]=QJsonObject{{"position",GetValues(camera.position)},{"focalPoint",GetValues(camera.focalPoint)},
            {"viewUp",GetValues(camera.viewUp)},{"clippingRange",GetValues(camera.clippingRange)},
            {"parallelScale",camera.parallelScale},{"viewAngle",camera.viewAngle},{"isParallel",camera.isParallel}};
    }
    return result;
}
std::optional<QJsonObject> GetBusinessCaptureState(TestWindow& window,const QJsonObject& step={})
{
    QJsonObject roiState;
    if(step["waitForRoiDisplay"].toBool()) {
        auto* roi=window.GetModule("Roi");Check(roi!=nullptr,"ROI capture has its existing module");roi->Observe();
        const auto observed=roi->GetObservedState();
        if(observed["isSaving"].toBool()||observed["isComputing"].toBool()||observed["displayStatus"].toInt()==0)return {};
        Check(observed["displayStatus"].toInt()!=3&&observed["displayError"].toInt()==0
            &&observed["displayFailures"].toArray().isEmpty(),"business ROI display succeeds at each capture check");
        for(const auto* key:{"hasDraft","isVisible","isDragging","isComputing","isSaving","undoCount","redoCount",
                "displayError","displayStatus","displayFailures","source","committedRoi","draftParametersChanged"})
            roiState[key]=observed[key];
    }
    const auto session=window.GetSession();
    const auto input=session?session->GetImageDescriptor():std::optional<ImageDescriptor>{};
    const auto state=session?HostInternal::GetSessionSnapshot(*session):std::nullopt;
    if(!input||!state||state->sessionGeneration==0||state->scenes.size()!=4||state->scenes.front().sceneEpoch==0
        ||!window.GetWorkflow().getRenderPending||GetId(window.GetDiagnostics()["pendingUpdateFailures"])!=0)return {};
    QJsonArray scenes,viewports,operations;
    // 整窗还展示全局对象目录和任务状态，全部已挂载 Feature 执行均属于截图上下文，不能只看可见 actor。
    for(const auto& operation:state->operations) {
        QJsonArray inputs,outputs;
        for(const auto& input:operation.inputs)
            inputs.append(QJsonObject{{"role",QString::fromStdString(input.role)},{"source",GetRefText(input.source)}});
        for(const auto& output:operation.outputs)outputs.append(GetRefText(output));
        operations.append(QJsonObject{{"feature",QString::fromStdString(operation.operation.featureId)},
            {"attachmentId",QString::number(operation.operation.attachmentId)},{"requestId",QString::number(operation.operation.requestId)},
            {"stateRevision",QString::number(operation.stateRevision)},{"status",int(operation.status)},
            {"inputs",inputs},{"outputs",outputs},{"progress",operation.progress}});
    }
    QSet<QString> sceneIds,widgetIds;
    for(const auto& scene:state->scenes) {
        const auto current=session->GetRenderViewState({scene.scene.id});
        if(!scene.scene.isAvailable||!scene.scene.presentation||!scene.scene.camera||!current
            ||scene.scene.presentation->dataRevision!=input->dataRevision||scene.scene.presentation->bindingRevision!=input->bindingRevision
            ||current->dataRevision!=input->dataRevision||current->bindingRevision!=input->bindingRevision
            ||scene.sceneEpoch!=state->scenes.front().sceneEpoch||scene.renderedEpoch==0||scene.renderedEpoch>scene.sceneEpoch
            ||window.GetWorkflow().getRenderPending(scene.scene.id))return {};
        scenes.append(GetCaptureScene(scene));sceneIds.insert(QString::fromStdString(scene.scene.id));
    }
    for(auto* widget:window.findChildren<QVTKOpenGLNativeWidget*>())if(widget->isVisible()) {
        const auto id=widget->objectName()=="primary3D"?QString("primary-3d"):widget->objectName();
        widgetIds.insert(id);const auto rect=widget->geometry();
        viewports.append(QJsonObject{{"widget",widget->objectName()},{"view",id},
            {"geometry",QJsonArray{rect.x(),rect.y(),rect.width(),rect.height()}},{"devicePixelRatio",widget->devicePixelRatioF()}});
    }
    if(sceneIds.size()!=4||widgetIds!=sceneIds||viewports.size()!=4)return {};
    return QJsonObject{{"sessionGeneration",QString::number(state->sessionGeneration)},
        {"graphCommitId",QString::number(state->graphCommitId)},
        {"expectedDataRevision",GetRefText(input->dataRevision)},{"expectedBindingRevision",QString::number(input->bindingRevision)},
        {"scenes",scenes},{"operations",operations},{"roi",roiState},
        {"viewports",viewports},{"windowSize",QJsonArray{window.width(),window.height()}}};
}
void SaveBusinessCapture(TestWindow& window, const QString& folder, const QJsonObject& step,
    std::uint64_t operationId, const std::function<void(int)>& beforeFrame = {})
{
    const QFileInfo destination(folder);
    Check(!destination.exists(),"business capture never overwrites a completed group");
    Check(QDir().mkpath(destination.absolutePath()),"business capture parent directory is available");
    // Wait在事件循环返回后还会重查谓词；已发布的整组不能被当成下一次拍摄。
    bool isPublished=false;
    Check(Wait([&] {
        if(isPublished)return true;
        const auto before=GetBusinessCaptureState(window,step);
        if(!before)return false;
        // 先保存在内存；grab/重入可改变相机、绑定或 Feature 投影，不能只信截图前的等待。
        std::vector<std::pair<QString,QImage>> images;QJsonArray files;
        for(auto* widget:window.findChildren<QVTKOpenGLNativeWidget*>())if(widget->isVisible()) {
            if(beforeFrame)beforeFrame(static_cast<int>(images.size())); // 仅直接守卫传入，业务调用为空。
            auto frame=widget->grabFramebuffer();
            Check(!frame.isNull()&&frame.size()==widget->size()*widget->devicePixelRatioF(),
                "business capture reads the actual visible framebuffer");
            const auto name=widget->objectName()+".png";
            files.append(QJsonObject{{"view",widget->objectName()},{"file",name},{"width",frame.width()},{"height",frame.height()}});
            images.emplace_back(name,std::move(frame));
        }
        Check(images.size()==4,"business capture contains one 3D and three 2D views");
        const auto context=GrabWindow(window);Check(!context.isNull(),"business window context is captured in memory");
        const auto after=GetBusinessCaptureState(window,step);
        if(!after||*before!=*after)return false; // 整组丢弃，等待现有公共状态稳定后重拍。

        // 同目录暂存保证最终 rename 在同一文件系统；任何保存失败都不发布半组图片或完成记录。
        QTemporaryDir staging(QDir(destination.absolutePath()).filePath("."+destination.fileName()+"-XXXXXX"));
        Check(staging.isValid(),"business capture staging directory is available");
        for(const auto& image:images)
            Check(image.second.save(QDir(staging.path()).filePath(image.first)),"business framebuffer saved to staging");
        Check(context.save(QDir(staging.path()).filePath("window.png")),"business window context saved to staging");
        auto metadata=*before;metadata["operationId"]=QString::number(operationId);metadata["label"]=step["stageLabel"];
        metadata["module"]=step["module"];metadata["action"]=step["action"];metadata["views"]=files;
        ExportJson(QDir(staging.path()).filePath("capture.json"),metadata);
        const auto ready=GetBusinessCaptureState(window,step);
        if(!ready||*before!=*ready)return false;
        Check(!QFileInfo::exists(destination.absoluteFilePath())&&QDir().rename(staging.path(),destination.absoluteFilePath()),
            "business capture publishes one stable complete group");
        isPublished=true;
        staging.setAutoRemove(false);
        return true;
    },step["timeoutMs"].toInt(0)),"business capture verifies public scene, data and binding before and after all images");
}
std::uint64_t Send(TestWindow& window, const QString& module, const QString& action, const QJsonObject& patch = {})
{
    auto* panel = window.GetModule(module);
    if (!panel || !panel->GetActions().contains(action)) throw std::invalid_argument("当前构建不含请求的测试入口");
    auto formPatch = patch;
    // Load 动作需要 valueType，但参数表单不暴露该字段；脚本显式给出的类型在表单赋值后原样并入。
    const auto valueType = formPatch.take("valueType");
    panel->SetParameterPatch(action, formPatch);
    auto params = panel->GetParameters();
    if (valueType.isString() && !valueType.toString().isEmpty()) params["valueType"] = valueType;
    return panel->SendAction(action, params);
}
QJsonObject GetComplete(TestWindow& window, std::uint64_t id, const QString& status = {}, int timeoutMs = 0)
{
    const bool completed = Wait([&] { return window.GetRecords().GetRecord(id)["isTerminal"].toBool(); }, timeoutMs);
    if (!completed) {
        const auto pending = window.GetRecords().GetRecord(id);
        std::cerr << GetJsonText(pending).toStdString();
        if (const auto* panel = window.GetModule(pending["module"].toString()))
            std::cerr << GetJsonText(panel->GetObservedState()).toStdString();
    }
    Check(completed, "operation reaches terminal without polling Host ticks");
    const auto result = window.GetRecords().GetRecord(id);
    std::cout << GetJsonText(result).toStdString() << std::endl;
    Check(result["completeCount"].toInt() == 1, "exactly one completion");
    if (!status.isEmpty()) Check(result["status"].toString() == status, ("expected status " + status).toStdString().c_str());
    return result;
}
QStringList GetExpectedStatuses(const QJsonObject& step)
{
    QStringList statuses;
    if (step.contains("expectStatuses")) {
        if (step.contains("expectStatus") || !step["expectStatuses"].isArray())
            throw std::invalid_argument("expectStatuses 必须为数组且不能与 expectStatus 同时指定");
        for (const auto value : step["expectStatuses"].toArray()) {
            if (!value.isString() || value.toString().isEmpty() || statuses.contains(value.toString()))
                throw std::invalid_argument("预期终态必须是非空且不重复的字符串");
            statuses.append(value.toString());
        }
    } else statuses.append(GetText(step, "expectStatus"));
    if (statuses.isEmpty() || statuses.contains(QString{})) throw std::invalid_argument("必须指定非空预期终态");
    return statuses;
}
bool GetEnabled(TestWindow& window, const QString& module)
{
    const auto* panel = window.GetModule(module);
    const bool enabled = panel && !panel->GetActions().isEmpty();
    if (!enabled) std::cout << "NOT BUILT: " << module.toStdString() << std::endl;
    return enabled;
}
QPoint GetNodePoint(QTreeWidget* tree,QTreeWidgetItem* item)
{
    const auto row=tree->visualItemRect(item);
    const auto visible=QRect(tree->columnViewportPosition(0),row.top(),tree->columnWidth(0),row.height())
        .intersected(tree->viewport()->rect());
    // 点击行右侧而非几何中心：层级变浅时中心可能落在复选指示器上，
    // 那样只会切换显隐而不会选中该行。
    return QPoint(visible.right()-4, visible.center().y());
}
void ClickNode(QTreeWidget* tree, QTreeWidgetItem* item, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    const auto key = item->data(0, Qt::UserRole).toJsonObject()["id"].toString();
    auto* main=qobject_cast<QMainWindow*>(tree->window());if(!main)main=tree->parentWidget()->findChild<QMainWindow*>();
    for(auto* parent=tree->parentWidget();parent;parent=parent->parentWidget())if(auto* host=qobject_cast<QMainWindow*>(parent)){main=host;break;}
    if(main){if(auto* scene=main->findChild<QDockWidget*>("sceneDock")){scene->show();scene->raise();}if(auto* filter=main->findChild<QComboBox*>("sceneView"))filter->setCurrentIndex(1);}
    for (auto* page = tree->parentWidget(); page; page = page->parentWidget()) {
        auto* tabs = qobject_cast<QTabWidget*>(page->parentWidget() ? page->parentWidget()->parentWidget() : nullptr);
        if (tabs && tabs->indexOf(page) >= 0) { tabs->setCurrentWidget(page); break; }
    }
    QCoreApplication::processEvents();
    item = nullptr;
    for (QTreeWidgetItemIterator it(tree); *it; ++it) if ((*it)->data(0, Qt::UserRole).toJsonObject()["id"].toString() == key) { item = *it; break; }
    Check(item != nullptr, "scene selection resolves stable ID after pending updates");
    for (auto* parent = item->parent(); parent; parent = parent->parent()) parent->setExpanded(true);
    tree->scrollToItem(item); tree->doItemsLayout();
    const auto point = GetNodePoint(tree,item);
    Check(tree->itemAt(point)==item,"scene selection clicks the visible object-name cell");
    QMouseEvent press(QEvent::MouseButtonPress, point, Qt::LeftButton, Qt::LeftButton, modifiers);
    QMouseEvent release(QEvent::MouseButtonRelease, point, Qt::LeftButton, Qt::NoButton, modifiers);
    QApplication::sendEvent(tree->viewport(), &press); QApplication::sendEvent(tree->viewport(), &release);
}
void NavigateTool(TestWindow& window,const QString& module,const QString& action={})
{
    auto* panel=window.GetModule(module);Check(panel,"navigation names a compiled module");
    if(window.findChild<QDockWidget*>("parameterDock")->isHidden())window.findChild<QAction*>("toggleParameterDock")->trigger();
    const int stage=QStringList{"Data","View","Rotation","Artifact"}.contains(module)?0:module=="Surface"?1:QStringList{"Roi","Crop"}.contains(module)?2:3;
    auto* stages=window.findChild<QTabBar*>("workflowSteps");Check(stages&&stages->isVisible()&&stages->isTabEnabled(stage),"the new workflow stage is visible and enabled");
    const auto point=stages->tabRect(stage).center();
    QMouseEvent press(QEvent::MouseButtonPress,point,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier),release(QEvent::MouseButtonRelease,point,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(stages,&press);QApplication::sendEvent(stages,&release);QCoreApplication::processEvents();
    if(!panel->isVisible()){
        auto* tools=window.findChild<QToolBar*>("contextToolbar");QAction* entry=nullptr;
        for(auto* candidate:tools->actions())if(candidate->data().toString()==module)entry=candidate;
        auto* button=entry?qobject_cast<QToolButton*>(tools->widgetForAction(entry)):nullptr;
        Check(button&&button->isVisible()&&button->isEnabled(),"the new contextual module button is visible and enabled");button->click();QCoreApplication::processEvents();
    }
    Check(panel->isVisible(),"actual workflow and contextual buttons reveal the requested module");
    if(!action.isEmpty()){
        auto* choices=panel->findChild<QComboBox*>("parameterTabs");const auto index=choices->findData(action);
        if(index>=0){Check(choices->isVisible()&&GetComboEnabled(choices,index),"the single operation selector exposes the requested form");SelectComboIndex(choices,index);QCoreApplication::processEvents();}
    }
}
std::uint64_t Click(TestWindow& window, const QString& module, const QString& action, const QJsonObject& patch = {}, int timeoutMs = 2000)
{
    auto* panel = window.GetModule(module); NavigateTool(window,module,action);
    // 普通模块从会话命令上下文执行；ROI 保存保留当前草稿和对象选择。
    if(module!="Roi") {
        auto* tree=panel->GetCatalogTree();ClickNode(tree,tree->topLevelItem(0));
    }
    panel->SetParameterPatch(action, patch);
    return ClickPreparedAction(panel,action,timeoutMs);
}
std::uint64_t ClickCurrentPrimary(TestWindow& window,const QString& module,const QString& expected)
{
    auto* panel=window.GetModule(module);Check(panel && panel->isVisible(),"current primary uses the visible page without navigation");panel->Observe();
    auto* button=panel->findChild<QPushButton*>("businessPrimary");
    if(!button || !button->isEnabled() || button->property("businessAction")!=expected)std::cerr<<"CURRENT PRIMARY: expected="<<expected.toStdString()<<" actual="<<(button?button->property("businessAction").toString().toStdString():"missing")<<" parameterAction="<<panel->GetParameterAction().toStdString()<<" state="<<QJsonDocument(panel->GetObservedState()).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
    Check(button && button->isVisible() && button->isEnabled() && button->property("businessAction")==expected,"current primary presents the expected natural phase");
    const auto id=static_cast<std::uint64_t>(window.GetRecords().GetRecords()["records"].toArray().size())+1;button->click();return id;
}
std::uint64_t SendUnavailable(TestWindow& window, const QString& module, const QString& action)
{
    auto* panel = window.GetModule(module); panel->Observe();
    auto* button = panel->findChild<QPushButton*>("action_" + action);
    Check(button && !button->isEnabled() && !button->toolTip().isEmpty(),
        "unavailable business commands are disabled with an explanation");
    return Send(window, module, action);
}
void DropFile(QWidget* widget, const QString& path)
{
    QMimeData mime; mime.setUrls({QUrl::fromLocalFile(path)});
    QDragEnterEvent enter(QPoint(8,8), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(widget, &enter); Check(enter.isAccepted(), "local file drag is accepted");
    QDropEvent drop(QPointF(8,8), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(widget, &drop); Check(drop.isAccepted(), "local file drop is handled");
}
void SetBoolean(ParameterEditor* field, bool enabled)
{
    auto* box = field->findChild<QCheckBox*>("value");
    const auto state = enabled ? Qt::Checked : Qt::Unchecked;
    for (int attempt = 0; box->checkState() != state && attempt < 2; ++attempt) box->click();
    Check(field->GetValue() == QJsonValue(enabled), "checkbox value matches explicit Boolean intent");
}
void CheckFourViewGeometry(TestWindow& window)
{
    const auto views = window.findChildren<QVTKOpenGLNativeWidget*>(); const auto original = window.size();
    auto* layoutChoice = window.findChild<QComboBox*>("viewLayout");
    window.findChild<QAction*>("viewLayout_FourViews")->trigger();QCoreApplication::processEvents();
    const auto sameSize = [&] {
        if (views.size() != 4) return false;
        int minWidth = views.front()->width(), maxWidth = minWidth, minHeight = views.front()->height(), maxHeight = minHeight;
        for (const auto* view : views) {
            minWidth = std::min(minWidth, view->width()); maxWidth = std::max(maxWidth, view->width());
            minHeight = std::min(minHeight, view->height()); maxHeight = std::max(maxHeight, view->height());
        }
        // 奇数像素的等分最多有一个像素的取整差。
        return maxWidth-minWidth <= 1 && maxHeight-minHeight <= 1
            && std::all_of(views.begin(),views.end(),[](const auto* view){return view->width()>=view->minimumWidth() && view->height()>=view->minimumHeight();});
    };
    Check(window.minimumSize()!=window.maximumSize(),"manual window has a resizable default size");
    const bool equal=Wait(sameSize,3000);
    if(!equal)for(const auto* view:views)std::cerr<<"Viewport geometry "<<view->objectName().toStdString()<<'='<<view->width()<<'x'<<view->height()<<std::endl;
    Check(equal,"four-view layout has equal image regions inside the current window");
    const auto windows = window.GetSession()->GetRenderViewStates();
    auto* primary = window.findChild<QVTKOpenGLNativeWidget*>("primary3D");
    const auto primarySize = primary->size();
    auto* renderWindow = primary->renderWindow();
    layoutChoice->setCurrentIndex(layoutChoice->findData("ThreeDOnly")); QCoreApplication::processEvents();
    const bool expanded=Wait([&] { return primary->width() > primarySize.width() && primary->height() > primarySize.height(); },3000);
    if(!expanded)std::cerr<<"3D geometry before="<<primarySize.width()<<"x"<<primarySize.height()<<" actual="<<primary->width()<<"x"<<primary->height()<<std::endl;
    Check(expanded,"3D-only layout expands the existing primary viewport");
    for (const auto* view : views) if (view != primary) Check(!view->isVisible(), "slice viewports are hidden in 3D-only layout");
    Check(primary->renderWindow() == renderWindow && window.GetSession()->GetRenderViewStates().size() == windows.size(),
        "layout switching preserves the original render windows and host view identities");
    layoutChoice->setCurrentIndex(layoutChoice->findData("FourViews")); QCoreApplication::processEvents();
    Check(Wait(sameSize,3000), "returning to four views restores equal image regions");
    Check(window.size()==original,"view layout changes never resize the complete manual window");
    if(window.height()>=900) {
        layoutChoice->setCurrentIndex(layoutChoice->findData("Inspection"));QCoreApplication::processEvents();
        Check(Wait([&]{return primary->width()>views[1]->width() && primary->height()>views[1]->height();},3000),"inspection layout gives the existing 3D viewport the main canvas");
        Check(primary->renderWindow()==renderWindow && window.size()==original,"inspection layout preserves render identity and current outer size");
        layoutChoice->setCurrentIndex(layoutChoice->findData("FourViews"));QCoreApplication::processEvents();
    }
}
void CheckUiAndRecords(TestWindow& window)
{
    // 侧栏可见性属于可选布局初始化：走现行 toggle 动作，缺控件时不阻断本项 UI 检查。
    ApplyColumnVisible(window,"objects",true);
    ApplyColumnVisible(window,"parameters",true);
    QCoreApplication::processEvents();
    auto* workspaces = window.findChild<QComboBox*>("workspaceTabs");
    auto* tabs = window.findChild<QComboBox*>("featureTabs");
    // 该旧 UI 全量检查仍依赖已移除的 workspace/feature 组合框；当前先明确失败，不再空指针崩溃。
    Check(workspaces && tabs,"CheckUiAndRecords legacy workspace selectors are absent in the redesigned workbench");
    auto* pages = window.findChild<QStackedWidget*>("parameterPages");
    auto* browsers = window.findChild<QStackedWidget*>("browserStack");
    Check(workspaces && workspaces->count()==4 && tabs && window.findChild<QTabBar*>("workflowSteps")->isVisible(),
        "task workspaces organize horizontal module navigation");
    QSet<QString> moduleIds;
    QStringList remembered{"","","",""};
    {
        const QStringList groups[]{{"Data","View","Rotation","Artifact"},{"Surface"},{"Roi","Crop"},{"Part","Alignment","Wall","Gap"}};
        for(int group=0;group<4;++group) {
            const bool hasModules=std::any_of(groups[group].begin(),groups[group].end(),[&](const QString& id){return GetEnabled(window,id);});
            Check(GetComboEnabled(workspaces,group)==hasModules,"workspace availability follows its compiled business modules");
            if(!hasModules)continue;
            workspaces->setCurrentIndex(group);
            for (int i = 0; i < tabs->count(); ++i) {
                tabs->setCurrentIndex(i);
                const auto id = tabs->itemData(i).toString(); moduleIds.insert(id);
                auto* module = window.GetModule(id);
                Check(groups[group].contains(id) && module && !module->GetActions().isEmpty(),"group navigation shows only compiled business pages");
                Check(pages->currentWidget() == module && browsers->currentWidget() == module->GetBrowser(),
                    "module identity keeps its parameter page and source browser synchronized");
            }
            remembered[group]=tabs->itemData(tabs->currentIndex()).toString();
        }
    }
    int enabled=0;for(const auto* id:{"Data","View","Rotation","Roi","Crop","Artifact","Part","Surface","Alignment","Wall","Gap"})if(GetEnabled(window,id))++enabled;
    Check(moduleIds.size() == enabled,"all compiled modules remain reachable");
    if(GetEnabled(window,"Part"))Check(moduleIds.contains("Part")
        && window.GetModule("PartEdit") == window.GetModule("Part"), "segmentation and editing share one compiled page");
    for (int group = 0; group < workspaces->count(); ++group) {
        if(!GetComboEnabled(workspaces,group))continue;
        workspaces->setCurrentIndex(group);
        Check(tabs->itemData(tabs->currentIndex()).toString() == remembered[group], "each workspace remembers its last selected module");
    }
    window.GetWorkflow().onNavigate("Data", "Load", {});
    Check(workspaces->currentIndex() == 0 && tabs->itemData(tabs->currentIndex()) == "Data", "cross-workspace navigation returns to input");
    Check(window.GetModule("Data")->GetFeedback().isEmpty(),"navigation instructions stay in help and the log without reserving fixed feedback height");
    auto* diagnostics=window.findChild<QAction*>("showDiagnostics");
    auto* details=window.findChild<QWidget*>("diagnosticDetails");
    auto* showResults=window.findChild<QToolButton*>("showBusinessStatistics");
    auto* help=window.GetModule("Data")->findChild<QToolButton*>("showOperationHelp");help->setChecked(true);
    Check(diagnostics && details && details->isHidden() && !window.findChild<QWidget*>("diagnosticBar")
        && window.GetModule("Data")->findChild<QLabel*>("businessNext")->isVisible()
        && !window.GetModule("Data")->findChild<QLabel*>("businessNext")->text().isEmpty(),
        "module guidance is available through the visible help control without a bottom message strip");
    help->setChecked(false);
    const auto compactSize=window.size();
    diagnostics->trigger();Check(Wait([&]{return details->isVisible() && window.size()==compactSize;},3000),"diagnostics expand within the unchanged outer window");
    GrabWindow(window).save("diagnostics-expanded.png");showResults->setChecked(false);Check(Wait([&]{return !details->isVisible() && window.size()==compactSize;},3000),"closing diagnostics keeps the prior outer size");
    auto* objects=GetColumnDock(window,"objects");Check(objects&&GetColumnToggle(window,"objects"),"current object sidebar and its toggle exist");ApplyColumnVisible(window,"objects",false);Check(!objects->isVisible(),"object sidebar can be collapsed");ApplyColumnVisible(window,"objects",true);Check(objects->isVisible(),"object sidebar can be restored");
    const auto resized=compactSize+QSize(40,20);window.resize(resized);
    Check(Wait([&]{return window.size()==resized;},3000),"user can resize the main window beyond its default size");
    window.resize(compactSize);QCoreApplication::processEvents();GrabWindow(window).save("workbench-default.png");
    window.showMaximized();Check(Wait([&]{return window.isMaximized();},3000),"main window can be maximized");QCoreApplication::processEvents();
    diagnostics->trigger();
    Check(Wait([&]{return window.isMaximized() && details->isVisible();},3000),"diagnostics keep a maximized window maximized");
    showResults->setChecked(false);Check(Wait([&]{return window.isMaximized();},3000),"closing diagnostics restores the previous maximized state");
    window.showNormal();window.resize(compactSize);QCoreApplication::processEvents();
    Check(window.findChild<QToolButton*>("testTools")->menu()->findChild<QAction*>("performanceCapture")
        && !window.findChild<QPushButton*>("stopCalculation")->isEnabled(), "diagnostic tools are grouped and idle stop is disabled");
    auto* open = window.findChild<QPushButton*>("openVolume");
    Check(open && open->isVisible() && open->isEnabled() && open->shortcut() == QKeySequence(QKeySequence::Open),
        "input can be opened from the top toolbar or Ctrl+O");
    Check(window.GetSession()->GetRenderViewStates().size() == 4 && window.findChildren<QVTKOpenGLNativeWidget*>().size() == 4,
        "manual workspace contains one 3D viewport and three slice viewports");
    Check(!window.findChild<QComboBox*>("renderMode")->isEnabled() && !window.findChild<QPushButton*>("fitView")->isEnabled(),
        "3D toolbar waits for input before offering display operations");
    auto* dataDefaults = window.GetModule("Data")->GetParameterEditor("Load");
    const auto defaults = dataDefaults->GetValue().toObject();
    Check(defaults["datasetId"] == "" && defaults["dimensions"].isNull()
        && defaults["spacingLPS"] == QJsonArray{1,1,1}
        && defaults["filePath"] == "", "manual input defaults are independent of a particular CT file and geometry");
    if (GetEnabled(window, "Wall")) {
        const auto wallDefaults = window.GetModule("Wall")->GetParameterEditor("Start")->GetValue().toObject();
        Check(wallDefaults["maxBoundaryError"].isNull() && wallDefaults["sampleSpacing"].isNull() && wallDefaults["maxDistance"].isNull(),
            "wall default lengths are resolved from the selected input instead of fixed test geometry");
    }
    const QRegularExpression chinese("[\\x{4e00}-\\x{9fff}]");
    for (const QString name : {QString("Data"), QString("View"), QString("Crop"), QString("Gap"), QString("Part"),
            QString("Surface"), QString("Artifact"), QString("Rotation"), QString("Alignment"), QString("Wall")}) {
        auto* panel = window.GetModule(name);
        Check(panel && chinese.match(panel->GetDisplayName()).hasMatch(), "module display name is Chinese and stable ID resolves");
        Check(panel->GetCatalogTree() && panel->GetSceneTree() && panel->GetSceneTree() != panel->GetCatalogTree(), "scene objects and result catalog have distinct widgets");
        Check(!panel->findChild<QComboBox*>("operationPicker") && !panel->findChild<QComboBox*>("operationSelector") && !panel->findChild<QPushButton*>("executeOperation"),
            "commands are buttons and never entries in an operation dropdown");
        for (const auto& action : panel->GetActions()) {
            const auto* button = panel->findChild<QPushButton*>("action_" + action);
            Check(button && chinese.match(button->text()).hasMatch(), "direct action button uses Chinese business name");
            panel->SetParameterPatch(action, {});
            const auto params = panel->GetParameters();
            for (auto it = params.begin(); it != params.end(); ++it) {
                const auto* field = panel->GetParameterEditor(action)->GetField(it.key());
                if (!field || !chinese.match(field->accessibleName()).hasMatch())
                    throw std::runtime_error((name + "." + action + ": untranslated parameter " + it.key()).toStdString());
            }
        }
    }
    for (const auto* name : {"Part", "Artifact", "Surface", "Wall"}) {
        auto* page = window.GetModule(name); if (page->GetActions().isEmpty()) continue;
        const QString initial = QString(name) == "Artifact" ? "Ring" : QString(name) == "Surface" ? "GlobalAutomatic" : "Start";
        window.GetWorkflow().onNavigate(name, initial, {});
        auto* groups = page->findChild<QComboBox*>("parameterTabs"); const auto before = window.GetRecords().GetRecords()["records"].toArray().size();
        for (int i=0; i<groups->count(); ++i) if (GetComboEnabled(groups,i)) {
            Check(groups->itemData(i) != "Stop" && groups->itemData(i) != "Cancel" && groups->itemData(i) != "Clear", "parameter tabs exclude stop, cancel and clear commands");
            groups->setCurrentIndex(i);
        }
        Check(window.GetRecords().GetRecords()["records"].toArray().size() == before, "parameter group navigation never submits an operation");
        page->SelectAction(initial);
        const auto stop = page->GetActions().contains("Stop") ? QString("Stop") : QString("Cancel");
        page->SelectAction(stop);
        Check(page->GetParameterEditor(initial)->isVisible() && window.findChild<QPushButton*>("stopCalculation")->isVisible()
            && page->findChild<QToolButton*>("moreOperations")->menu()->findChild<QAction*>("command_"+stop),
            "stop remains a direct button without replacing the active algorithm parameters");
    }
    auto* view = window.GetModule("View");
    auto* form = view->GetParameterEditor("Set");
    auto* quality = form->GetField("quality");
    Check(view->GetParameterEditor("Cursor") && !view->findChild<QPlainTextEdit*>(), "separate operation forms exist without JSON editors");
    Check(form->GetValue().toObject()["quality"].isNull(), "optional enum starts unspecified");
    quality->findChild<QCheckBox*>("specified")->setChecked(true);
    auto* choices = quality->findChild<QComboBox*>("value"); choices->setCurrentIndex(choices->findData("Low"));
    Check(form->GetValue().toObject()["quality"] == "Low" && chinese.match(choices->currentText()).hasMatch(), "Chinese choice keeps protocol value");
    auto* iso = form->GetField("iso"); iso->findChild<QCheckBox*>("specified")->setChecked(true);
    auto* input = iso->findChild<QLineEdit*>("value"); input->setText("-");
    auto* axes = form->GetField("axes"); SetBoolean(axes, true); SetBoolean(axes, false);
    view->SelectAction("Reset");
    Check(view->GetCurrentAction() == "Reset" && view->GetParameters()["viewId"] == "primary-3d", "unfinished numeric input does not block another operation");
    view->SelectAction("Set"); view->SetParameterPatch("Set", {{"opacity", 0.75}});
    Check(iso->findChild<QLineEdit*>("value") == input && input->text() == "-", "switch and unrelated node patch preserve unfinished field without rebuilding");
    Check(choices->currentData() == "Low" && axes->GetValue() == QJsonValue(false), "independent forms preserve enum and explicit false");
    input->setText("0.5"); quality->findChild<QCheckBox*>("specified")->setChecked(false);
    Check(form->GetValue().toObject()["quality"].isNull(), "optional field returns null when unspecified");
    view->SetParameterPatch("Set", {{"viewId", "primary-3d"}, {"quality", QJsonValue()}, {"axes", QJsonValue()}, {"iso", QJsonValue()}});
    view->SelectAction("Reset");

    QJsonArray bulkIds;
    for (int i=0; i<1024; ++i) bulkIds.append(QString::number(9007199254740992ULL+static_cast<unsigned>(i)));
    ParameterEditor bulk("Alignment","SaveRecipe","vertexIds",bulkIds,bulkIds);
    Check(bulk.findChildren<QPlainTextEdit*>().size()==1 && bulk.GetCount()==1024
        && bulk.GetValue()==QJsonValue(bulkIds), "bulk measurement IDs preserve every exact integer string in one editor");
    auto* bulkInput=bulk.findChild<QPlainTextEdit*>("bulkIndices"); bulkInput->setPlainText("[");
    bool malformedRejected=false;
    try { (void)bulk.GetValue(); } catch(const std::invalid_argument&) { malformedRejected=true; }
    Check(malformedRejected,"malformed bulk indices are rejected instead of being truncated");
    const auto statuses=GetExpectedStatuses({{"expectStatuses",QJsonArray{"FullyDetermined","NotConverged"}}});
    Check(statuses.contains("NotConverged") && !statuses.contains("Rejected"),"real quality outcomes do not accept unrelated failures");

    TestRecordWriter records;
    QStringList events;
    records.onChanged = [&](const auto& record) { events.append(GetFlowText(record)); };
    const auto immediate = records.StartRecord("View", "Reset", {}, {});
    records.SetComplete(immediate, "Succeeded", {}, {});
    records.SetAdmission(immediate, {{"isAccepted", true}});
    Check(events.size() == 2 && events[0].contains("提交操作") && events[1].contains("操作成功"),
        "synchronous completion is logged once before late admission metadata");
    const auto rejected = records.StartRecord("Data", "Load", {}, {});
    records.SetAdmission(rejected, {{"expectedBindingRevision", "1"}});
    records.SetAdmission(rejected, {{"isAccepted", false}});
    Check(records.GetRecord(rejected)["status"] == "Sending", "metadata and rejection never imply accepted work");
    records.SetComplete(rejected, "Rejected", {{"message", "测试拒绝原因"}}, {});
    Check(events.last().contains("测试拒绝原因"), "business failure reason is visible");
    const auto pending = records.StartRecord("Artifact", "Diffusion", {}, {});
    records.SetAdmission(pending, {{"isAccepted", true}});
    const auto eventCount = events.size();
    records.SetProgress(pending, 20); records.SetProgress(pending, 20);
    Check(events.size() == eventCount + 1 && events.last().contains("20%"), "unchanged progress does not flood the business log");
    records.SetComplete(pending, "Ready", {}, {});
    records.SetProgress(pending, 100);
    Check(events.last().contains("校正结果已生成"), "terminal log explains next business action and rejects late progress");
    const auto loaded = records.StartRecord("Data", "Load", {}, {});
    records.SetRendered("primary-3d", "old:1", 10);
    records.SetRendered("primary-3d", "loaded:1", 20);
    records.SetComplete(loaded, "Succeeded", {}, {{"dataRevision", "loaded:1"}});
    records.SetRendered("slice-top-down", "loaded:1", 30);
    records.SetRendered("primary-3d", "other:1", 40);
    const auto duplicate = records.StartRecord("Data", "Load", {}, {});
    records.SetComplete(duplicate, "Rejected", {}, {{"dataRevision", "loaded:1"}});
    records.SetRendered("slice-left-right", "loaded:1", 50);
    const auto measured = records.GetRecord(loaded)["firstRenderedViews"].toObject();
    Check(measured.size() == 3 && measured["primary-3d"].toObject()["dataRevision"] == "loaded:1"
        && measured["primary-3d"].toObject()["renderMeasurementScope"] == "frame"
        && measured["primary-3d"].toObject()["frameRenderCallMs"] == .02
        && measured["slice-top-down"].toObject()["frameRenderCallMs"] == .03,
        "first rendering survives completion order and ignores later unrelated revisions");
    Check(records.GetMeasurements()["load"].toObject()["operationId"] == QString::number(loaded),
        "rejected duplicate load does not hide measurements for the loaded input");
}
void CheckSceneRefresh(TestWindow& window)
{
    const auto node = [](const char* id, const QJsonArray& parents) { return QJsonObject{{"id", id}, {"parents", parents}}; };
    const auto linear = GetGraphLayout({node("c", {"b"}), node("b", {"a"}), node("a", {})});
    Check(linear.lanes == 1 && linear.rows.size() == 3, "linear history uses exactly one graph lane");
    const auto branched = GetGraphLayout({node("merge", {"left", "right"}), node("left", {"base"}), node("right", {"base"}), node("base", {})});
    Check(branched.lanes > 1 && branched.edges.size()==4 && branched.edges.contains(QJsonObject{{"child","merge"},{"parent","left"}}) && branched.edges.contains(QJsonObject{{"child","merge"},{"parent","right"}})
        && branched.edges.contains(QJsonObject{{"child","left"},{"parent","base"}}) && branched.edges.contains(QJsonObject{{"child","right"},{"parent","base"}}),
        "real split and merge retain both routes and converge on their shared parent");
    const auto ordinary = GetGraphLayout({QJsonObject{{"id", "views"}, {"children", QJsonArray{QJsonObject{{"id", "one"}}, QJsonObject{{"id", "two"}}}}}});
    Check(ordinary.rows.isEmpty(), "ordinary UI hierarchy is never mistaken for a business branch");
    // 合成的两千零件目录只验证 UI 更新成本与节点身份，不冒充算法/真实 CT 验收。
    TestRecordWriter records; TestWorkflow workflow;
    ModulePanel panel({window.GetModule("View")->GetContext().runtime, workflow, records}, "Part");
    panel.AttachAction("Merge", {}, [](auto, const auto&) {});
    QJsonArray parts;
    for (int i = 0; i < 2000; ++i) parts.append(QJsonObject{{"binding", QJsonObject{{"partId", QString::number(i)}}},
        {"labelId", QString::number(i)}, {"name", "零件"}, {"voxelCount", "100"}});
    QJsonObject state{{"hasCurrentParts", true}, {"parts", parts}};
    panel.SetState(state);
    auto* tree = panel.GetCatalogTree();
    QTreeWidgetItem* part = nullptr;
    for (QTreeWidgetItemIterator it(tree); *it; ++it) if ((*it)->data(0, Qt::UserRole).toJsonObject().contains("binding")) { part = *it; break; }
    Check(part != nullptr, "large scene catalog contains selectable parts");
    tree->setCurrentItem(part); part->setSelected(true);
    int changes = 0, resets = 0, removals = 0;
    QObject::connect(tree->model(), &QAbstractItemModel::dataChanged, &panel, [&] { ++changes; });
    QObject::connect(tree->model(), &QAbstractItemModel::modelReset, &panel, [&] { ++resets; });
    QObject::connect(tree->model(), &QAbstractItemModel::rowsRemoved, &panel, [&] { ++removals; });
    records.StartTiming();
    for (int i = 0; i < 100; ++i) panel.SetState(state);
    Check(changes == 0 && resets == 0 && removals == 0, "identical large scene states cause zero model changes or resets");
    const auto identical = records.GetTimings(); records.StartTiming();
    auto changed = parts[0].toObject(); changed["name"] = "更新后的零件"; parts[0] = changed; state["parts"] = parts;
    panel.SetState(state);
    Check(resets == 0 && removals == 0 && tree->currentItem() == part && part->isSelected() && part->text(0).startsWith("更新后的零件"),
        "status/name update preserves actual scene item and selection without rebuilding");
    ExportJson("scene-refresh-performance.json", QJsonObject{{"fixture", "synthetic 2000 parts"}, {"repeatedState", identical}, {"changedName", records.GetTimings()}});
}
void CheckIdle(TestWindow& window)
{
    // 单次观测窗口是空闲调度测试的时间边界，不执行状态刷新。
    QEventLoop settle; QTimer::singleShot(150, &settle, &QEventLoop::quit); settle.exec();
    const auto updates = window.GetUpdateCount(), renders = window.GetRenderCount();
    QEventLoop idle; QTimer::singleShot(350, &idle, &QEventLoop::quit); idle.exec();
    Check(window.GetUpdateCount() == updates && window.GetRenderCount() == renders,
        "idle application performs zero Host updates and zero render requests");
}
QTreeWidgetItem* FindNode(QTreeWidget* tree, const QString& id)
{
    for (QTreeWidgetItemIterator it(tree); *it; ++it) if ((*it)->data(0, Qt::UserRole).toJsonObject()["id"] == id) return *it;
    return nullptr;
}
QTreeWidgetItem* FindFirstPartBatch(QTreeWidget* tree)
{
    if (!tree) return nullptr;
    for (QTreeWidgetItemIterator it(tree); *it; ++it)
        if ((*it)->data(0, Qt::UserRole).toJsonObject()["id"].toString()
                .startsWith(QStringLiteral("part-batch:"))) return *it;
    return nullptr;
}
void SaveScene(TestWindow& window, QTreeWidget* tree, const QString& path)
{
    Q_UNUSED(window);
    tree->expandAll(); tree->scrollToTop(); QCoreApplication::processEvents();
    tree->grab().save(path);
}
void ClickPartNode(TestWindow& window, int index)
{
    // 必须经过实际树事件；仅调用 SetState 会漏掉节点向无参操作传参导致的退出。
    auto* panel = window.GetModule("Part");
    Check(panel != nullptr, "part page exists for node selection");
    window.GetWorkflow().onNavigate("Part", "Catalog", {}); panel->Observe();
    const auto parts = panel->GetObservedState()["parts"].toArray();
    Check(index >= 0 && index < parts.size(), "part node index belongs to current catalog");
    const auto binding = parts[index].toObject()["binding"].toObject();
    const auto key = "part:" + QString::fromUtf8(QJsonDocument(binding).toJson(QJsonDocument::Compact));
    auto* tree = panel->GetCatalogTree();
    auto* node = FindNode(tree, key); Check(node != nullptr, "current part has a scene node");
    const auto count = window.GetRecords().GetRecords()["records"].toArray().size();
    ClickNode(tree, node);
    Check(panel->GetCurrentAction() == "Highlight"
        && panel->GetParameterEditor("Highlight")->GetField("target")->GetValue() == binding
        && panel->GetParameterEditor("ClearHighlight")->GetField("target")->GetValue() == binding
        && panel->GetParameterEditor("EditSelected")->GetField("target")->GetValue() == binding
        && panel->GetParameterEditor("SetState")->GetField("target")->GetValue() == binding,
        "clicking a part node binds the exact object to editing and state operations");
    Check(window.GetRecords().GetRecords()["records"].toArray().size() == count,
        "selecting a part node does not execute a business operation");
}
void CheckPartHighlightSwitches(TestWindow& window, int count)
{
    auto* panel = window.GetModule("Part");
    window.SetViewsVisible(true);
    std::map<std::string, QImage> previousImages;
    Check(count > 0 && count <= 1024, "highlight switch count is bounded");
    for (int i = 0; i < count; ++i) {
        const int index = i % 2;
        ClickPartNode(window, index);
        const QJsonObject binding = panel->GetObservedState()["parts"].toArray()[index].toObject()["binding"].toObject();
        Check(Wait([&] { return !window.GetWorkflow().getRenderPending("primary-3d"); }),
            "previous view work settles before the next highlight");
        auto* button = panel->findChild<QPushButton*>("action_Highlight");
        Check(button && button->isVisible() && button->isEnabled(), "selected-node state button is actionable");
        const auto before = window.GetRecords().GetRecords()["records"].toArray().size();
        const auto rendersBefore = window.GetRenderCount();
        // 保留所选节点上下文；通用 Click helper 会先切回根节点，不能复现此用户路径。
        button->click();
        Check(window.GetRecords().GetRecords()["records"].toArray().size() == before + 1,
            "highlight button submits exactly one operation from the selected node");
        const auto record = GetComplete(window, static_cast<std::uint64_t>(before + 1), "Succeeded");
        Check(record["parameters"].toObject()["target"] == binding && record["result"].toObject()["isSelected"] == true,
            "highlight request uses the clicked node without requiring a checkbox or resending false");
        panel->Observe(); int selectedCount = 0;
        for (const auto& value : panel->GetObservedState()["parts"].toArray()) {
            const auto part = value.toObject(); if (!part["selected"].toBool()) continue;
            ++selectedCount; Check(part["binding"] == binding, "highlight belongs to the newly clicked part");
        }
        Check(selectedCount == 1, "continuous node highlight switching keeps exactly one selected part");
        Check(Wait([&] { return window.GetRenderCount() > rendersBefore
            && !window.GetWorkflow().getRenderPending("primary-3d"); }, 5000),
            "highlight-only change triggers rendering without cursor or camera changes");
        for (const auto* viewId : {"primary-3d"}) {
            Check(Wait([&] { return !window.GetWorkflow().getRenderPending(viewId); }), "highlight view finishes rendering");
            auto& previousImage = previousImages[viewId];
            for (auto* widget : window.findChildren<QVTKOpenGLNativeWidget*>())
            if (widget->renderWindow() == window.GetSession()->GetRenderViewEndpoint(viewId)->renderWindow) {
                const auto currentImage = widget->grab().toImage();
                currentImage.save(QString("out/part-volume-highlight-%1-%2.png").arg(viewId).arg(i));
                Check(previousImage.isNull() || currentImage != previousImage,
                    "consecutive different highlights change the actual framebuffer");
                previousImage = currentImage;
            }
        }
    }
}
QJsonObject BuildPartSeeds(TestWindow& window, const QJsonObject& catalog)
{
    std::optional<LabelMapDescriptor> descriptor;
    for (const auto& item : window.GetSession()->GetLabelMapDescriptors())
        if (GetRefText(item.dataRevision) == catalog["labelMap"].toString()) descriptor = item;
    Check(descriptor && descriptor->valueType == ImageValueType::UInt32, "formal part labels are available through the public read API");
    QJsonArray seeds; const auto parts = catalog["parts"].toArray();
    Check(!parts.isEmpty(), "real edit seed audit has source parts");
    for (int p = 0; p < std::min(parts.size(), 2); ++p) {
        const auto part = parts[p].toObject(); const auto extent = GetArray<int,6>(part["extent"]);
        const auto wantedLabel = GetId(part["labelId"]);
        ImageReadRegion region;
        for (int a = 0; a < 3; ++a) { region.offset[a] = static_cast<std::size_t>(extent[a*2]-descriptor->extent[a*2]); region.size[a] = static_cast<std::size_t>(extent[a*2+1]-extent[a*2]+1); }
        LabelMapReadRequest request; request.id = descriptor->id; request.expectedRevision = descriptor->dataRevision;
        request.region = region; request.maxBytes = 1024U*1024U;
        std::size_t offset = 0; std::optional<std::array<int,3>> seed;
        while (!seed) {
            const auto chunk = window.GetSession()->GetLabelMapReadChunk(request, offset);
            Check(chunk.error == LabelMapError::None && chunk.state && chunk.state->values, "read actual source labels in bounded chunks");
            Check(chunk.state->voxelCount <= request.maxBytes/sizeof(std::uint32_t)
                && chunk.state->values->size() == chunk.state->voxelCount*sizeof(std::uint32_t), "label chunk byte count matches its typed values");
            for (std::size_t i = 0; i < chunk.state->voxelCount; ++i) {
                std::uint32_t label = 0; std::memcpy(&label, chunk.state->values->data()+i*sizeof(label), sizeof(label));
                if (label != wantedLabel) continue;
                const auto local = chunk.state->voxelOffset+i;
                seed = std::array<int,3>{extent[0]+static_cast<int>(local%region.size[0]),
                    extent[2]+static_cast<int>((local/region.size[0])%region.size[1]),
                    extent[4]+static_cast<int>(local/(static_cast<std::size_t>(region.size[0])*region.size[1]))};
                break;
            }
            if (seed || chunk.isDone) break;
            Check(chunk.nextVoxelOffset > offset, "bounded label reader advances"); offset = chunk.nextVoxelOffset;
        }
        Check(seed.has_value(), "seed belongs to the exact requested part label, not an assumed centroid");
        seeds.append(QJsonObject{{"binding", part["binding"]}, {"labelId", part["labelId"]}, {"seed", GetValues(*seed)}});
    }
    return {{"source", GetRefText(descriptor->sourceRevision)}, {"labelMap", GetRefText(descriptor->dataRevision)},
        {"dimensions", GetValues(descriptor->dims)}, {"voxelCount", QString::number(descriptor->voxelCount)}, {"parts", seeds}};
}
QJsonObject CheckPartDirectories(TestWindow& window)
{
    auto* panel = window.GetModule("Part"); panel->Observe();
    const auto parts = panel->GetObservedState()["parts"].toArray(); Check(parts.size() >= 2, "directory audit has two real parts");
    const auto a = parts[0].toObject()["binding"].toObject(), b = parts[1].toObject()["binding"].toObject();
    auto* tree = panel->GetCatalogTree();
    const auto nodeId = [](const QString& prefix, const QJsonObject& binding) { return prefix+QString::fromUtf8(QJsonDocument(binding).toJson(QJsonDocument::Compact)); };
    auto* batchNode = FindFirstPartBatch(tree); auto* first = FindNode(tree, nodeId("part:",a));
    int resets = 0; QObject receiver;
    QObject::connect(tree->model(), &QAbstractItemModel::modelReset, &receiver, [&] { ++resets; });
    ClickPartNode(window, 0);
    const auto id = static_cast<std::uint64_t>(window.GetRecords().GetRecords()["records"].toArray().size()+1);
    panel->findChild<QPushButton*>("action_EditSelected")->click(); GetComplete(window, id, "ParametersCopied");
    auto* edit = window.GetModule("Part");
    for (const auto* action : {"Paint","Erase","Fill","Island","Grow","Split"})
        Check(edit->GetParameterEditor(action)->GetField("target")->GetValue() == a, "entering edit binds every tool to the exact chosen scene object");
    ClickPartNode(window, 1);
    const auto highlightId = static_cast<std::uint64_t>(window.GetRecords().GetRecords()["records"].toArray().size()+1);
    panel->findChild<QPushButton*>("action_Highlight")->click(); GetComplete(window, highlightId, "Succeeded"); panel->Observe();
    auto* highlightedNode = FindNode(tree, nodeId("part:", b));
    auto* editingNode = FindNode(tree, nodeId("part:", a));
    Check(!FindNode(tree, "part-highlights") && !FindNode(tree, "part-edit-targets")
        && highlightedNode && highlightedNode->data(0, Qt::UserRole).toJsonObject()["isHighlighted"].toBool()
        && editingNode && editingNode->data(0, Qt::UserRole).toJsonObject()["isEditingTarget"].toBool(),
        "highlight and actual editing targets are marked on their unique truthful catalog nodes");
    Check(FindFirstPartBatch(tree) == batchNode && FindNode(tree,nodeId("part:",a)) == first && resets == 0,
        "part state markers preserve the complete catalog items without model reset");
    auto* browser = panel->GetBrowser();
    auto* search = browser->findChild<QLineEdit*>("nodeSearch");
    auto* focusHighlights = browser->findChild<QPushButton*>("focus_part-highlights");
    auto* focusEditing = browser->findChild<QPushButton*>("focus_part-edit-targets");
    Check(search && focusHighlights && focusEditing, "Part catalog browser owns search and state locator controls");
    search->setText(first->text(0));
    auto* second = FindNode(tree, nodeId("part:", b));
    Check(second && !first->isHidden() && second->isHidden(), "part name/label search filters scene items");
    focusHighlights->click();
    Check(search->text().isEmpty() && tree->currentItem()->data(0, Qt::UserRole).toJsonObject()["binding"] == b
        && tree->viewport()->rect().intersects(tree->visualItemRect(tree->currentItem())), "highlight locator reveals the actual selected part in the viewport");
    focusEditing->click();
    Check(tree->currentItem() && tree->currentItem()->data(0, Qt::UserRole).toJsonObject()["binding"] == a
        && tree->currentItem()->data(0, Qt::UserRole).toJsonObject()["isEditingTarget"].toBool(),
        "editing locator reveals the unique marked part node");
    window.GetWorkflow().onNavigate("Part","Paint",{{"target",a}}); edit->Observe();
    auto* editTree = edit->GetCatalogTree();
    auto* singlePartNode = FindNode(editTree, nodeId("part:", a));
    Check(singlePartNode && !FindNode(editTree, nodeId("editing-part:", a))
        && !FindNode(editTree, "part-edit-targets"),
        "editing target is carried by the only real part node");
    auto* firstBatchForEdit = FindFirstPartBatch(editTree);
    if (firstBatchForEdit && firstBatchForEdit->childCount() > 0) ClickNode(editTree, firstBatchForEdit->child(0));
    Check(edit->GetParameterEditor("Merge")->GetField("parts")->GetValue().toArray().isEmpty(),
        "selecting a batch node clears stale merge sources");
    if (singlePartNode) ClickNode(editTree, singlePartNode);
    Check(edit->GetParameterEditor("Merge")->GetField("parts")->GetValue().toArray().size() == 1,
        "the unique part node cannot become two merge sources or retain stale merge targets");
    GetComplete(window, Send(window,"Part","ClearHighlight",{{"target",b}}), "Succeeded");
    return {{"partCount",parts.size()},{"modelResets",resets},{"editingTarget",a},{"highlightTarget",b}};
}
QJsonObject CheckPartEditPreview(TestWindow& window, const QJsonObject& spec)
{
    auto* panel = window.GetModule("Part"); panel->Observe(); const auto state = panel->GetObservedState();
    Check(state["hasPreview"].toBool(), "real edit has an unpublished candidate");
    const auto base = spec["base"].toObject(); const auto parts = base["parts"].toArray();
    QMap<QString,QJsonObject> before;
    const auto key = [](QJsonObject binding) { binding.remove("resultRevision"); return QString::fromUtf8(QJsonDocument(binding).toJson(QJsonDocument::Compact)); };
    qint64 total = 0;
    for (const auto value : parts) { const auto p = value.toObject(); before[key(p["binding"].toObject())] = p; total += static_cast<qint64>(GetId(p["voxelCount"])); }
    const auto previousTotal = total; const auto changes = state["previewChanges"].toObject();
    for (const auto value : changes["changed"].toArray()) {
        const auto p = value.toObject(); const auto old = before.value(key(p["binding"].toObject()));
        if (!old.isEmpty()) total -= static_cast<qint64>(GetId(old["voxelCount"]));
        total += static_cast<qint64>(GetId(p["voxelCount"]));
    }
    for (const auto value : changes["removed"].toArray()) total -= static_cast<qint64>(GetId(value.toObject()["voxelCount"]));
    Check(static_cast<int>(GetId(state["candidatePartCount"])) == spec["partCount"].toInt()
        && changes["changed"].toArray().size() == spec["changed"].toInt()
        && changes["removed"].toArray().size() == spec["removed"].toInt()
        && total-previousTotal == static_cast<qint64>(spec["foregroundDelta"].toDouble()),
        "real edit changes exactly the expected parts and foreground voxel ownership");
    window.GetModule("Part")->Observe();
    Check(window.GetModule("Part")->GetObservedState()["labelMap"] == base["labelMap"], "preview preserves formal label revision");
    auto* tree = panel->GetCatalogTree();
    auto* group = FindNode(tree,"edit-preview:"+state["previewId"].toString());
    Check(group && group->childCount() == changes["changed"].toArray().size()+changes["removed"].toArray().size(),
        "candidate directory lists only changed and removed objects");
    for (int i = 0; i < group->childCount(); ++i) {
        const auto node = group->child(i)->data(0, Qt::UserRole).toJsonObject();
        Check(!node.contains("binding") && node["actions"] == QJsonArray{"Commit","Discard"}, "candidate nodes cannot be used as formal edit inputs");
    }
    return {{"formalLabelMap",base["labelMap"]},{"foregroundBefore",QString::number(previousTotal)},
        {"foregroundCandidate",QString::number(total)},{"state",state}};
}
void CheckNodeParameters(TestWindow& window)
{
    for (const auto& name : {"Data", "View", "Crop", "Gap", "Part", "Surface", "Artifact", "Rotation", "Alignment"}) {
        auto* panel = window.GetModule(name); if (!panel) continue;
        auto* tree = panel->GetCatalogTree();
        for (QTreeWidgetItemIterator it(tree); *it; ++it) {
            const auto patches = (*it)->data(0, Qt::UserRole).toJsonObject()["patches"].toObject();
            for (auto action = patches.begin(); action != patches.end(); ++action) {
                if (!panel->GetActions().contains(action.key())) continue;
                auto* form = panel->GetParameterEditor(action.key());
                for (const auto& key : action.value().toObject().keys())
                    if (!form || !form->GetField(key)) throw std::runtime_error((QString(name)+" / "+action.key()+" does not accept scene parameter "+key).toStdString());
            }
        }
    }
    Check(true, "scene node parameters match their actual operation forms");
}
void CheckNodeErrorBoundary(TestWindow& window)
{
    TestRecordWriter records; TestWorkflow workflow;
    ModulePanel panel({window.GetModule("View")->GetContext().runtime, workflow, records}, "Part");
    panel.AttachAction("Catalog", {}, [](auto, const auto&) {});
    panel.AttachAction("AState", {{"target", "original-target"}}, [](auto, const auto&) {});
    const QJsonObject state{{"hasCurrentParts", true}, {"parts", QJsonArray{}}, {"partCount", 0}};
    panel.SetState(state); QString message; panel.onMessage = [&](const QString& value) { message = value; };
    auto* tree = panel.GetCatalogTree(); auto* item = tree->topLevelItem(0);
    auto node = item->data(0, Qt::UserRole).toJsonObject();
    node["patches"] = QJsonObject{{"AState", QJsonObject{{"target", "wrong-target"}}}, {"Catalog", QJsonObject{{"target", "invalid-node-parameter"}}}};
    item->setData(0, Qt::UserRole, node);
    tree->itemClicked(item, 0);
    Check(message.contains("此操作不需要参数") && panel.GetObservedState() == state
        && panel.GetParameterEditor("AState")->GetField("target")->GetValue() == "original-target"
        && records.GetRecords()["records"].toArray().isEmpty(),
        "invalid scene metadata is rejected before changing any target, without losing business state or executing actions");
}
std::uint64_t ClickNodeAction(TestWindow& window, QTreeWidget* tree, QTreeWidgetItem* item, const QString& action)
{
    const auto nodeId=item->data(0,Qt::UserRole).toJsonObject()["id"].toString();
    auto* pages=window.findChild<QStackedWidget*>("parameterPages");
    ModulePanel* owner=nullptr;if(pages)for(int i=0;i<pages->count();++i)if(auto* panel=dynamic_cast<ModulePanel*>(pages->widget(i)))if(panel->GetCatalogTree()==tree){owner=panel;break;}
    Check(owner!=nullptr,"scene context menu has an actual owning business page");
    // 后台 Send 不切页面；右键必须先走真实导航，不能向隐藏历史树伪造点击。
    window.GetWorkflow().onNavigate(owner->GetName(),action,{});QCoreApplication::processEvents();
    // 工作台的来源/历史已位于视图区；先结束“隐藏视图也可提交输入”的独立场景。
    window.SetViewsVisible(true);
    item=FindNode(tree,nodeId);Check(item!=nullptr,"scene context target survives business-page navigation");
    ClickNode(tree, item); item=FindNode(tree,nodeId);tree->scrollToItem(item);tree->doItemsLayout();
    Check(tree->isVisible(),"scene context menu uses a visible history tree");
    const auto point = GetNodePoint(tree,item);
    Check(tree->itemAt(point)==item,"scene context menu targets the exact requested object-name cell");
    const auto clicked = std::make_shared<bool>(false);
    const auto id = static_cast<std::uint64_t>(window.GetRecords().GetRecords()["records"].toArray().size()) + 1;
    QContextMenuEvent event(QContextMenuEvent::Mouse, point, tree->viewport()->mapToGlobal(point));
    DrivePopupInteraction([&]{QApplication::sendEvent(tree->viewport(), &event);},[clicked, action,owner] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu || menu->objectName()!="sceneNodeMenu" || menu->parentWidget()!=owner) return false;
        for (auto* entry : menu->actions()) if (entry->objectName() == "node_" + action) { *clicked = true; entry->trigger(); break; }
        menu->close();
        return true;
    },"scene context menu did not become ready within the fixture deadline");
    if(!*clicked) {
        const auto* hit=tree->itemAt(point);
        std::cerr<<"Scene menu diagnostic: visible="<<tree->isVisible()<<" viewport="<<tree->viewport()->width()<<'x'<<tree->viewport()->height()
            <<" point="<<point.x()<<','<<point.y()<<" action="<<action.toStdString()
            <<" hit="<<(hit?GetJsonText(hit->data(0,Qt::UserRole).toJsonObject()).toStdString():"none")<<std::endl;
    }
    Check(*clicked, "actual scene context menu dispatches requested node operation");
    return id;
}
void CheckBusinessParameters(TestWindow& window)
{
    if (auto* undo = window.GetModule("Part")->GetParameterEditor("Undo")) {
        Check(!undo->GetHasInputs() && !undo->GetField("target") && !undo->GetField("extent") && !undo->GetField("protectedParts"), "history undo has no unused editing target or scope controls");
        Check(!window.GetModule("Part")->GetParameterEditor("Merge")->GetField("target"), "merge does not expose an unused single target");
    }
    if (auto* ring = window.GetModule("Artifact")->GetParameterEditor("Ring")) {
        Check(ring->GetField("ring") && !ring->GetField("diffusion") && !ring->GetField("source")->isHidden()
            && ring->GetField("source")->findChild<QComboBox*>("value"), "ring algorithm and selectable published source remain separate inputs");
        auto* diffusion = window.GetModule("Artifact")->GetParameterEditor("Diffusion");
        Check(diffusion->GetField("diffusion") && !diffusion->GetField("ring"), "diffusion card has no ring parameters");
    }
    if (auto* material = window.GetModule("Surface")->GetParameterEditor("GlobalAutomatic")) {
        Check(material->GetField("materialRange") && material->GetField("initialIsoValue") &&
              !material->GetField("profileHalfLengthModel"), "material form has calibration and no retired fitting controls");
        bool rejected=false;
        try {window.GetModule("Surface")->SetParameters("GlobalAutomatic", {{"localFraction", 0.5}});}
        catch(const std::invalid_argument&) {rejected=true;}
        Check(rejected, "retired fitting parameters are rejected without changing the material form");
    }
    if (auto* node = window.GetModule("Crop")->GetParameterEditor("Node")) Check(!node->GetHasInputs(), "crop history position is supplied by selected node without a numeric form");
}
void CheckParameterLayout(TestWindow& window)
{
    window.GetWorkflow().onNavigate("View", "Set", {}); QCoreApplication::processEvents();
    auto* view = window.GetModule("View"); auto* form = view->GetParameterEditor("Set");
    auto* scroll = view->findChild<QScrollArea*>("operationScroll");
    Check(scroll && scroll->height() > 96 && view->GetBrowser()->parentWidget() != view,
        "parameters occupy a separate full-height column beside the scene browser");
    auto* commandArea = view->findChild<QWidget*>("operationCommands");
    auto* execute = view->findChild<QPushButton*>("action_Set");
    auto* primary=view->findChild<QPushButton*>("businessPrimary");
    Check(primary && !scroll->isAncestorOf(primary) && commandArea && commandArea->isAncestorOf(execute),
        "stage primary remains outside the parameter scroll area; advanced command belongs to its form");
    auto* operationTabs = view->findChild<QComboBox*>("parameterTabs");
    auto* more = view->findChild<QToolButton*>("moreOperations");
    Check(operationTabs && operationTabs->count() <= 5 && operationTabs->minimumContentsLength() > 0 && more && more->menu(),
        "common operations fit a compact row and all additional operations have a discoverable menu");
    const auto originalSize = window.size(); QCoreApplication::processEvents();
    const auto commandBounds = QRect(primary->mapTo(view,QPoint()),primary->size());
    Check(window.size() == originalSize && primary->isVisible() && view->rect().contains(commandBounds),
        "the stage primary fits inside the fixed parameter column");
    GrabWindow(window).save("manual-layout-1280.png");
    QCoreApplication::processEvents();
    const auto canvasSize = window.findChild<QWidget*>("primary3D")->size();
    window.findChild<QPushButton*>("showResultReport")->click(); QCoreApplication::processEvents();
    auto* reportWindow = window.findChild<QDockWidget*>("reportDock");
    Check(reportWindow && reportWindow->isVisible() && window.findChild<QWidget*>("primary3D")->size() == canvasSize,
        "result report opens independently without reducing the four-view canvas");
    reportWindow->hide();
    Check(form->isVisible() && !view->GetParameterEditor("Cursor")->isVisible(), "only the selected operation form is expanded");
    auto* windowLevel = form->GetField("windowLevel"); windowLevel->findChild<QCheckBox*>("specified")->setChecked(true);
    windowLevel->GetElement(0)->findChild<QLineEdit*>("value")->setText("1200");
    windowLevel->GetElement(1)->findChild<QLineEdit*>("value")->setText("600");
    Check(windowLevel->GetValue() == QJsonValue(QJsonArray{1200,600}), "separate window width and level fields assemble exact request values");
    const auto beforeNavigation = window.GetRecords().GetRecords()["records"].toArray().size();
    auto* resetNavigation = more->menu()->findChild<QAction*>("navigate_Reset");
    Check(resetNavigation && resetNavigation->isEnabled(), "additional parameter operations remain accessible through the more menu");
    resetNavigation->trigger(); QCoreApplication::processEvents();
    Check(view->GetParameterEditor("Reset")->isVisible()
        && window.GetRecords().GetRecords()["records"].toArray().size() == beforeNavigation,
        "more menu parameter navigation opens its form without submitting a command");
    view->SelectAction("Set"); QCoreApplication::processEvents();
    Check(windowLevel->GetValue() == QJsonValue(QJsonArray{1200,600}), "more menu navigation preserves the edited parameter draft");
    auto* visibility = view->GetParameterEditor("Visibility");
    auto* planes = visibility->GetField("planes");
    SetBoolean(planes, true); SetBoolean(planes, false);
    Check(visibility->GetValue().toObject()["planes"] == QJsonValue(false), "auxiliary display card retains explicit false");
    view->SetParameterPatch("Set", {{"windowLevel", QJsonValue()}});
    view->SetParameterPatch("Visibility", {{"planes", QJsonValue()}});
    view->SetParameterPatch("Set", {{"viewId", "primary-3d"}}); view->SelectAction("Set");
    const auto direct = GetComplete(window, SendUnavailable(window, "View", "Set"), "Rejected");
    Check(direct["action"] == "Set" && direct["parameters"].toObject()["viewId"] == "primary-3d",
        "disabled display command still rejects programmatic input before data is loaded");
    view->SetParameterPatch("Set", {{"viewId", "primary-3d"}});

    const auto identity = QJsonArray{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    ParameterEditor poses("Alignment", "Start", "initialPoses", QJsonArray{QJsonValue(identity)}, QJsonArray{QJsonValue(identity)});
    auto* matrix = poses.GetElement(0);
    auto* grid = matrix->findChild<QGridLayout*>("matrixGrid");
    Check(grid && matrix->findChildren<QLineEdit*>("value").size() == 16, "pose is displayed as a complete 4 by 4 matrix");
    for (int i = 0; i < 16; ++i) {
        Check(!matrix->GetElement(i)->findChild<QLabel*>("parameterTitle"), "matrix cells have no repetitive row and column headings");
        Check(grid->itemAtPosition(i/4, i%4+1)->widget() == matrix->GetElement(i), "matrix cells retain their row and column positions");
    }
    ParameterEditor direction("Data", "Load", "directionLPS", QJsonArray{1,0,0,0,1,0,0,0,1}, QJsonArray{1,0,0,0,1,0,0,0,1});
    Check(direction.findChild<QGridLayout*>("matrixGrid") && direction.GetCount() == 9, "direction uses the same compact 3 by 3 matrix");
    ParameterEditor optional("Roi", "Begin", "boxToSource", QJsonValue(), QJsonValue());
    Check(optional.GetValue().isNull(), "unspecified transform matrix keeps the business default");
    optional.findChild<QCheckBox*>("specified")->setChecked(true);
    Check(optional.GetValue() == QJsonValue(identity), "enabling the optional transform supplies the identity matrix");
    const auto invalidMatrix = [&](QJsonArray values) {
        try { (void)GetAffineMatrix(values); return false; } catch (const std::invalid_argument&) { return true; }
    };
    auto singular = identity; singular[10] = 0;
    auto projective = identity; projective[12] = 1;
    Check(invalidMatrix(singular) && invalidMatrix(projective), "manual matrix validation rejects singular and non-affine input before request dispatch");
    auto shear = identity; shear[1] = .25;
    Check(GetAffineMatrix(shear)[1] == .25, "valid affine shear is preserved without forcing a rigid transform");
    bool rigidRejected = false;
    try { (void)GetAffineMatrix(shear,true); } catch (const std::invalid_argument&) { rigidRejected = true; }
    Check(rigidRejected, "alignment pose validation rejects non-rigid input in the manual layer");
    ParameterEditor adaptive("Part","Start","threshold",QJsonValue(),QJsonValue());
    adaptive.SetDefaultValue(.0005);
    Check(adaptive.GetValue().isNull() && adaptive.findChild<QLineEdit*>("value")->text().toDouble() == .0005,
        "automatic threshold is visible while its omission remains distinct from explicit input");
    adaptive.SetValue(.05); adaptive.findChild<QLineEdit*>("value")->setText("-"); adaptive.SetDefaultValue(500.);
    Check(adaptive.findChild<QLineEdit*>("value")->text() == "-", "input changes never overwrite an unfinished explicitly supplied threshold");
    ImageDescriptor largeRange, signedRange;
    largeRange.scalarRange = {0.,1000.}; signedRange.scalarRange = {-.12,.04};
    signedRange.spacing = {.02125,.0425,.085}; signedRange.dims = {10,20,30};
    Check(GetInputNumber({{"threshold",QJsonValue()}},"threshold",GetScalarMidpoint(largeRange)) == 500.
        && std::abs(GetInputNumber({{"threshold",QJsonValue()}},"threshold",GetScalarMidpoint(signedRange)) + .04) < 1e-12
        && GetInputNumber({{"threshold",0.}},"threshold",GetScalarMidpoint(signedRange)) == 0.,
        "default thresholds adapt to unsigned and signed gray ranges while explicit zero stays explicit");
    Check(GetVoxelSpacing(signedRange) == .02125 && GetInputDiagonal(signedRange) > 2.55,
        "default measurement lengths use the input geometry rather than one CT fixture");
    auto* dataForm = window.GetModule("Data")->GetParameterEditor("Load");
    auto* grouped = dataForm->findChild<QWidget*>("parameterGroups");
    Check(grouped && grouped->findChildren<QToolButton*>("sectionToggle").size() >= 2, "data input and geometry use named collapsible sections");
    const auto groupValues = window.GetModule("Data")->GetParameterEditor("Load")->GetValue();
    const auto groupRecordCount = window.GetRecords().GetRecords()["records"].toArray().size();
    int edits = 0; const auto previousCallback = dataForm->onEdited;
    dataForm->onEdited = [&] { ++edits; };
    for (auto* section : grouped->findChildren<QToolButton*>("sectionToggle")) { section->click(); section->click(); }
    dataForm->onEdited = previousCallback;
    Check(edits == 0, "section folding never emits parameter edits");
    Check(window.GetModule("Data")->GetParameterEditor("Load")->GetValue() == groupValues
        && window.GetRecords().GetRecords()["records"].toArray().size() == groupRecordCount,
        "parameter group navigation preserves all values and never dispatches a request");
    // 使用真实字段构造检查窄栏；不依赖整窗分割器把参数列撑宽。
    for (const auto& sample : {std::pair<QString,QString>{"Data", "Load"}, {"View", "Set"}, {"Gap", "SetDisplay"}}) {
        auto* source = window.GetModule(sample.first)->GetParameterEditor(sample.second); if (!source) continue;
        QScrollArea narrow; narrow.setStyleSheet(GetWorkbenchStyle()); narrow.setWidgetResizable(true); narrow.resize(340,600);
        auto* editor = new ParameterEditor(sample.first,sample.second,{},source->GetValue(),source->GetValue()); narrow.setWidget(editor);
        if (auto* segments = editor->GetField("segments")) {
            if (auto* add = segments->findChild<QPushButton*>("addRow")) add->click();
        }
        narrow.show(); QCoreApplication::processEvents();
        Check(Wait([&] { return narrow.horizontalScrollBar()->maximum() == 0; },2000), "narrow parameter samples fit without horizontal scrolling");
        narrow.hide();
    }
    const QJsonObject report{{"operationId","7"},{"module","Roi"},{"action","Begin"},{"status","Succeeded"},
        {"parameters",QJsonObject{{"matrix",identity},{"name","含逗号,引号\"与\n换行"}}},{"result",QJsonObject{{"value",.05}}},{"source",QJsonObject{} },
        {"current",QJsonObject{{"dims",QJsonArray{32,32,32}}}}};
    const auto csv = GetReportCsv(report);
    Check(csv.contains("matrix[4,4]") && csv.contains("current.dims[0]") && csv.contains("\"含逗号,引号\"\"与\n换行\""),
        "CSV report includes post-operation input, matrix row/column indices, and escaped commas, quotes and newlines");
    QTemporaryDir reportDirectory; Check(reportDirectory.isValid(), "report export directory exists");
    const auto reportPath = reportDirectory.filePath("结果报告.csv"); ExportReportCsv(reportPath,report);
    QFile reportFile(reportPath); Check(reportFile.open(QIODevice::ReadOnly), "CSV report can be read back");
    const auto reportBytes = reportFile.readAll();
    Check(reportBytes.startsWith(QByteArray("\xef\xbb\xbf")) && reportBytes.mid(3) == csv.toUtf8(), "CSV export preserves Chinese content and all report rows");
    ResultReport reportView;
    auto firstRecord = report; firstRecord["isTerminal"] = true;
    auto secondRecord = firstRecord; secondRecord["operationId"] = "8";
    QJsonArray largeReport; for (int index = 0; index < 1010; ++index) largeReport.append(index);
    secondRecord["result"] = QJsonObject{{"rows",largeReport}};
    reportView.SetRecord(firstRecord); reportView.SetRecord(secondRecord);
    Check(reportView.GetSelectedRecord()["operationId"] == "7", "new completion preserves report selection");
    reportView.SelectReport("operation:8");
    reportView.show(); QCoreApplication::processEvents();
    Check(reportView.GetSelectedReport().table->GetCount() > 1000 && GetReportCsv(reportView.GetSelectedRecord()).contains("rows[1009]"), "report keeps all rows in a paged model");
    reportView.SelectReport("operation:7");
    Check(reportView.GetSelectedRecord()["operationId"] == "7", "report can select an earlier completed operation without changing business state");
    reportView.hide();
#if defined(MANUAL_ROI)
    window.GetWorkflow().onNavigate("Roi", "Begin", {}); QCoreApplication::processEvents();
    window.GetModule("Roi")->findChild<QWidget*>("card_Begin")->grab().save("parameter-ui-roi-matrix.png");
#endif
    poses.GetElement(0)->GetElement(3)->findChild<QLineEdit*>("value")->setText("12.5");
    Check(poses.GetValue().toArray()[0].toArray()[3].toDouble() == 12.5, "individual matrix cell retains row-major position");
    poses.findChild<QPushButton*>("addRow")->click(); Check(poses.GetCount() == 2, "another initial pose can be added without array text");
    ParameterEditor ids("Alignment", "SaveRecipe", "vertexIds", QJsonArray{"18446744073709551615"}, QJsonArray{});
    Check(ids.GetValue().toArray()[0].toString() == "18446744073709551615", "structured lists preserve full uint64 strings");
    const QJsonObject firstSegment{{"segmentFrom",QJsonValue()},{"segmentTo",1.0},{"palette","Constant"},
        {"lowColor",QJsonArray{.6,.2,.7}},{"highColor",QJsonArray{.2,.3,.8}}};
    const QJsonObject lastSegment{{"segmentFrom",1.0},{"segmentTo",QJsonValue()},{"palette","Constant"},
        {"lowColor",QJsonArray{.2,.3,.8}},{"highColor",QJsonArray{.2,.3,.8}}};
    ParameterEditor segments("Gap","SetDisplay","segments",QJsonArray{firstSegment,lastSegment},QJsonArray{});
    Check(segments.GetElement(0)->GetField("segmentFrom")->GetValue().isNull()
        && segments.GetElement(1)->GetField("segmentTo")->GetValue().isNull()
        && segments.GetElement(0)->GetField("highColor")->isHidden(),
        "segment rows retain infinite endpoints and hide unused constant-color controls");
    segments.GetElement(1)->parentWidget()->findChild<QPushButton*>("moveUp",Qt::FindDirectChildrenOnly)->click();
    Check(segments.GetValue().toArray()[0].toObject()["segmentFrom"]==1,
        "segment reorder is reflected in the submitted value");
    segments.GetElement(0)->parentWidget()->findChild<QPushButton*>("moveDown",Qt::FindDirectChildrenOnly)->click();
    segments.GetElement(1)->parentWidget()->findChild<QPushButton*>("removeRow",Qt::FindDirectChildrenOnly)->click();
    Check(segments.GetCount()==1 && segments.GetValue().toArray()[0].toObject()["segmentTo"]==1,
        "segment removal preserves the remaining physical interval");
    if (auto* split = window.GetModule("Part")->GetParameterEditor("Split")) {
        window.GetWorkflow().onNavigate("Part", "Split", {});
        auto* card = window.GetModule("Part")->findChild<QWidget*>("card_Split");
        auto* splitScroll = window.GetModule("Part")->findChild<QScrollArea*>("operationScroll");
        Check(Wait([&] { return qAbs(card->mapTo(splitScroll->viewport(), QPoint()).y()) < 30; }, 3000),
            "navigation reveals requested card after hidden page layout settles");
        auto* seeds = split->GetField("seeds");
        const auto original = seeds->GetValue(); const int rows = seeds->GetCount(); seeds->findChild<QPushButton*>("addRow")->click();
        auto* added = seeds->GetElement(rows); added->GetField("target")->findChild<QLineEdit*>("value")->setText("3");
        added->GetField("imageIndex")->GetElement(2)->findChild<QLineEdit*>("value")->setText("7");
        Check(seeds->GetValue().toArray().last().toObject()["target"] == "3" && seeds->GetValue().toArray().last().toObject()["imageIndex"].toArray()[2] == 7,
            "split seed row combines independent coordinates and target label");
        seeds->GetElement(0)->parentWidget()->findChild<QPushButton*>("removeRow", Qt::FindDirectChildrenOnly)->click();
        Check(seeds->GetCount() == rows && seeds->GetValue().toArray().last().toObject()["target"] == "3", "deleting a row retains remaining values");
        QCoreApplication::processEvents();
        window.GetWorkflow().onNavigate("Part", "Split", {});
        Check(Wait([&] { return qAbs(card->mapTo(splitScroll->viewport(), QPoint()).y()) < 30; }, 3000), "edited card can be focused again without resetting rows");
        GrabWindow(window).save("parameter-ui-split.png");
        QJsonArray longSeeds; for (int index = 0; index < 12; ++index) longSeeds.append(seeds->GetValue().toArray().first());
        seeds->SetValue(longSeeds);
        QCoreApplication::processEvents();
        Check(Wait([&] { return splitScroll->verticalScrollBar()->maximum() > 0; },3000), "long seed lists scroll in a small window");
        auto* splitCommand = window.GetModule("Part")->findChild<QPushButton*>("businessPrimary");
        const auto commandPosition = splitCommand->mapTo(window.GetModule("Part"),QPoint());
        splitScroll->verticalScrollBar()->setValue(splitScroll->verticalScrollBar()->maximum()); QCoreApplication::processEvents();
        Check(splitCommand->isVisible() && splitCommand->mapTo(window.GetModule("Part"),QPoint()) == commandPosition
            && window.GetModule("Part")->rect().contains(QRect(commandPosition,splitCommand->size())),
            "scrolling a long form leaves the stage primary in its fixed position");
        GrabWindow(window).save("manual-layout-long-form-1280.png");
        Check(window.size()==originalSize,"long parameter forms never resize the complete window");QCoreApplication::processEvents();
        seeds->SetValue(original);
    }
    window.GetWorkflow().onNavigate("Data", "Load", {}); QCoreApplication::processEvents(); GrabWindow(window).save("parameter-ui-data.png");
}
void CheckBooleanControls(TestWindow& window)
{
    int checked = 0;
    for (const QString module : {QString("Data"), QString("View"), QString("Crop"), QString("Gap"), QString("Part"),
            QString("Surface"), QString("Artifact"), QString("Rotation"), QString("Alignment"), QString("Wall")}) {
        const auto boxes = window.GetModule(module)->findChildren<QCheckBox*>("value");
        for (auto* box : boxes) {
            if (!box->isEnabled()) continue;
            auto* field = dynamic_cast<ParameterEditor*>(box->parentWidget()->parentWidget());
            Check(field && !field->findChild<QCheckBox*>("specified"), "business Boolean has one checkbox, never a second specified checkbox");
            const auto before = field->GetValue();
            SetBoolean(field, true);
            box->click(); Check(field->GetValue() == QJsonValue(false), "unchecking a business Boolean always produces false");
            if (auto* unset = field->findChild<QPushButton*>("unsetBoolean")) {
                unset->click(); Check(field->GetValue() == (field->GetIsStateBound() ? field->GetAppliedBoolean() : QJsonValue()), "reset restores applied state for switches or omission for calculation parameters");
                SetBoolean(field, true);
                box->click(); Check(field->GetValue() == QJsonValue(false), "unchecking after unspecified never cycles back into omission");
            }
            field->SetValue(before); ++checked;
        }
    }
    Check(checked >= 6, "Boolean regression covers controls across available modules");
    std::cout << "BOOLEAN CONTROLS: " << checked << std::endl;
    auto* view = window.GetModule("View");
    auto* visibility = view->GetParameterEditor("Visibility");
    Check(!view->GetParameterEditor("Set")->GetField("visibility") && visibility->GetField("viewScope"), "auxiliary switches have an explicit scope and are separate from single-view display settings");
    view->SetParameters("Visibility", {{"viewScope", "all"}, {"planes", false}, {"gray", true}});
    Check(visibility->GetValue().toObject()["planes"] == QJsonValue(false) && visibility->GetValue().toObject()["gray"] == QJsonValue(true), "imported Boolean changes survive applied-state synchronization");
    view->SetParameterPatch("Set", {{"axes", false}});
    Check(visibility->GetValue().toObject()["planes"] == QJsonValue(false), "unrelated card edits preserve auxiliary drafts");
    const auto exported = visibility->GetValue().toObject(); view->SetParameters("Visibility", exported);
    Check(visibility->GetValue().toObject() == exported, "Boolean import and export retain exact current and draft values");
    view->SetParameterPatch("Set", {{"axes", QJsonValue()}});
    view->SetParameterPatch("Visibility", {{"planes", QJsonValue()}, {"crosshair", QJsonValue()}, {"gray", QJsonValue()}});
}
void CheckBooleanRequests(TestWindow& window)
{
    auto* panel = window.GetModule("View");
    auto* form = panel->GetParameterEditor("Set"); auto* auxiliary = panel->GetParameterEditor("Visibility");
    const auto original = form->GetValue().toObject();
    panel->SetParameterPatch("Set", {{"viewId", "primary-3d"}});
    panel->SetParameterPatch("Visibility", {{"viewScope", "all"}});
    auto* axes = form->GetField("axes");
    for (const bool enabled : {true, false}) {
        SetBoolean(axes, enabled);
        const auto display = GetComplete(window, Click(window, "View", "Set"), "Succeeded");
        Check(display["parameters"].toObject()["axes"] == QJsonValue(enabled) && window.GetSession()->GetRenderViewState({"primary-3d"})->isAxesVisible == enabled,
            "axes checkbox and applied Host state agree after execution");
        for (const auto* key : {"planes", "crosshair", "gray"}) SetBoolean(auxiliary->GetField(key), enabled);
        const auto record = GetComplete(window, Click(window, "View", "Visibility"), "Succeeded");
        Check(record["result"].toObject()["views"].toArray().size() == 4, "auxiliary action completes all four target requests once");
        for (const auto& view : window.GetSession()->GetRenderViewStates()) {
            const bool slice = view.viewMode == HostRenderMode::SliceTopDown || view.viewMode == HostRenderMode::SliceFrontBack || view.viewMode == HostRenderMode::SliceLeftRight;
            for (const auto bit : slice ? std::vector<unsigned>{2U, 8U} : std::vector<unsigned>{1U})
                Check(((view.visibilityMask & bit) != 0) == enabled, "each actual view has the requested applicable auxiliary state");
        }
        for (const auto* key : {"planes", "crosshair", "gray"}) Check(auxiliary->GetField(key)->GetAppliedBoolean() == QJsonValue(enabled), "auxiliary checkbox reads back its effective scope");
    }
    GetComplete(window, Click(window, "View", "Visibility", {{"viewScope", "slice-top-down"}, {"crosshair", true}}), "Succeeded");
    panel->SetParameterPatch("Visibility", {{"viewScope", "all"}});
    Check(auxiliary->GetField("crosshair")->GetAppliedBoolean().isNull(), "different slice crosshairs are shown as mixed");
    GetComplete(window, Click(window, "View", "Visibility", {{"planes", true}}), "Succeeded");
    for (const auto& view : window.GetSession()->GetRenderViewStates()) if (view.id.find("slice-") == 0)
        Check(((view.visibilityMask & 2U) != 0) == (view.id == "slice-top-down"), "3D plane changes preserve independent slice crosshairs");
    GetComplete(window, Click(window, "View", "Visibility", {{"viewScope", "slices"}, {"crosshair", true}}), "Succeeded");
    for (const auto* key : {"planes"}) Check(!auxiliary->GetField(key)->findChild<QCheckBox*>("value")->isEnabled(), "slice scope disables inapplicable 3D controls");
    GetComplete(window, Click(window, "View", "Visibility", {{"viewScope", "all"}, {"planes", false}, {"crosshair", false}, {"gray", false}}), "Succeeded");
    panel->SetParameterPatch("Set", {{"viewId", "slice-top-down"}, {"windowLevel", QJsonArray{100.,50.}}});
    Check(form->GetField("mode")->isHidden() && form->GetField("quality")->isHidden(), "slice parameters exclude 3D rendering modes and quality");
    GetComplete(window, Click(window, "View", "Set"), "Succeeded");
    Check(window.GetSession()->GetRenderViewState({"slice-top-down"})->viewMode == HostRenderMode::SliceTopDown, "editing slice window level preserves the slice direction");
    panel->SetParameterPatch("Set", {{"viewId", "primary-3d"}, {"windowLevel", QJsonValue()}});
    SetBoolean(auxiliary->GetField("gray"), true);
    Check(auxiliary->GetField("gray")->findChild<QLabel*>("booleanState")->text().contains("待应用"), "pending edits are distinguished from applied display state");
    auxiliary->GetField("gray")->findChild<QPushButton*>("unsetBoolean")->click();
    Check(auxiliary->GetField("gray")->GetValue() == QJsonValue(false), "retracting a draft restores the applied state");
    panel->SetParameterPatch("Visibility", {{"viewScope", "primary-3d"}});
    Check(auxiliary->GetField("crosshair")->GetValue().isNull() && !auxiliary->GetField("crosshair")->findChild<QCheckBox*>("value")->isEnabled(), "3D view never claims to display a slice crosshair");
    GetComplete(window, Click(window, "View", "Set", {{"viewId", "primary-3d"}, {"mode", "IsoSurface"}}), "Succeeded");
    Check(auxiliary->GetField("planes")->GetValue().isNull() && !auxiliary->GetField("planes")->findChild<QCheckBox*>("value")->isEnabled(), "plain isosurface mode cannot display composite reference planes");
    GetComplete(window, Click(window, "View", "Set", {{"mode", "CompositeIsoSurface"}}), "Succeeded");
    panel->SetParameterPatch("Set", {{"mode", QJsonValue()}});
    panel->SetParameterPatch("Visibility", {{"viewScope", "primary-3d"}});
    window.GetWorkflow().onNavigate("View", "Visibility", {}); QCoreApplication::processEvents(); GrabWindow(window).save("applied-state-view.png");
    GetComplete(window, Click(window, "View", "Visibility", {{"viewScope", "all"}, {"planes", true}, {"crosshair", true}, {"gray", true}}), "Succeeded");
    panel->SetParameters("Set", original);
}
QJsonObject CheckPartDisplay(TestWindow& window);
void CheckPartBooleanRequests(TestWindow& window, const QJsonObject& part)
{
    auto* panel = window.GetModule("Part"); auto* form = panel->GetParameterEditor("SetState");
    const auto original = form->GetValue().toObject();
    panel->SetParameterPatch("SetState", {{"target", part["binding"]}});
    for (const bool enabled : {true, false}) {
        for (const auto* key : {"isVisible", "isSelected", "isReviewed"}) {
            auto* field = form->GetField(key); auto* box = field->findChild<QCheckBox*>("value"); if (field->GetValue() != QJsonValue(enabled)) box->click();
        }
        const auto record = GetComplete(window, Click(window, "Part", "SetState"), "Succeeded");
        for (const auto* key : {"isVisible", "isSelected", "isReviewed"}) Check(record["parameters"].toObject()[key] == QJsonValue(enabled), "part state request preserves explicitly unchecked fields");
        const auto catalog = GetComplete(window, Send(window, "Part", "Catalog"), "Observed")["result"].toObject();
        bool matched = false;
        for (const auto value : catalog["parts"].toArray()) if (value.toObject()["binding"] == part["binding"]) {
            const auto state = value.toObject(); matched = state["visible"] == QJsonValue(enabled) && state["selected"] == QJsonValue(enabled) && state["reviewed"] == QJsonValue(enabled);
        }
        Check(matched, "catalog readback confirms visible, selected and reviewed all follow true-to-false clicks");
        (void)CheckPartDisplay(window);
    }
    GetComplete(window, Click(window, "Part", "SetState", {{"target", part["binding"]}, {"isVisible", part["visible"]}, {"isSelected", part["selected"]}, {"isReviewed", part["reviewed"]}}), "Succeeded");
    panel->SetParameters("SetState", original);
}
void CheckOverlaySwitch(TestWindow& window, const QString& module,
    const std::map<std::string, double>& originalOpacities = {})
{
    auto* panel = window.GetModule(module); panel->Observe();
    auto* field = panel->GetParameterEditor("Visibility")->GetField("isVisible");
    for (const bool enabled : {true, false, true}) {
        SetBoolean(field, enabled);
        const auto record = GetComplete(window, Click(window, module, "Visibility"));
        Check(record["status"] != "Rejected" && record["status"] != "Failed" && record["status"] != "InvalidInput", "overlay switch request is accepted by its real feature");
        Check(Wait([&] { panel->Observe(); return panel->GetObservedState()["isOverlayVisible"] == QJsonValue(enabled) && field->GetAppliedBoolean() == QJsonValue(enabled); }),
            "required overlay checkbox follows real feature state through on-off-on transitions");
        if (module == "Part") (void)CheckPartDisplay(window);
        if (!enabled) for (const auto& original : originalOpacities) {
            const auto state = window.GetSession()->GetRenderViewState({original.first});
            Check(state && state->material.opacity == original.second, "disabling part preview restores each user's original source opacity");
        }
    }
}
void CheckViewCapabilities(TestWindow& window)
{
    auto* panel = window.GetModule("View"); auto* form = panel->GetParameterEditor("Set");
    const auto original = form->GetValue().toObject();
    const auto hasField = [&](const char* key, bool expected) {
        Check(form->GetField(key)->isHidden() != expected
            && form->GetValue().toObject().contains(key) == expected,
            "view fields and submitted parameters follow the effective rendering mode");
    };
    for (const auto* mode : {"CompositeVolume", "CompositeIsoSurface", "Volume", "IsoSurface"}) {
        GetComplete(window, Click(window, "View", "Set", {{"viewId", "primary-3d"}, {"mode", mode}}), "Succeeded");
        panel->Observe(); const bool volume = QString(mode).endsWith("Volume");
        hasField("iso", !volume); hasField("transfer", volume); hasField("windowLevel", false);
        hasField("quality", true); hasField("opacity", true); hasField("mode", true);
        const auto threshold = window.GetSession()->GetRenderViewState({"primary-3d"})->isoThreshold;
        const auto invalid = volume ? QJsonObject{{"viewId", "primary-3d"}, {"iso", 123.}}
            : QJsonObject{{"viewId", "primary-3d"}, {"transfer", QJsonObject{}}};
        GetComplete(window, panel->SendAction("Set", invalid), "InvalidInput");
        Check(window.GetSession()->GetRenderViewState({"primary-3d"})->isoThreshold == threshold,
            "direct requests cannot apply fields unsupported by the current manual view");
    }
    for (const auto* view : {"slice-top-down", "slice-front-back", "slice-left-right"}) {
        panel->SetParameterPatch("Set", {{"viewId", view}}); panel->Observe();
        for (const auto* key : {"mode", "iso", "transfer", "quality", "opacity"}) hasField(key, false);
        hasField("windowLevel", true);
    }
    panel->SetParameters("Set", original);
    // 工具栏直接发请求，不经过参数页；参数显隐仍须立即跟随实际模式。
    panel->SetParameterPatch("Set", {{"mode", "invalid-imported-mode"}});
    GetComplete(window, Send(window, "View", "Set"), "InvalidInput");
    auto* toolbar = window.findChild<QComboBox*>("renderMode");
    for (const int index : {1, 0}) {
        const auto id = static_cast<std::uint64_t>(window.GetRecords().GetRecords()["records"].toArray().size()) + 1;
        toolbar->setCurrentIndex(index); toolbar->activated(index); GetComplete(window, id, "Succeeded");
        panel->Observe(); hasField("iso", index == 0); hasField("transfer", index == 1); hasField("quality", true);
        QCoreApplication::processEvents(); GrabWindow(window).save(index ? "view-volume-capabilities.png" : "view-iso-capabilities.png");
    }
}
void SendCropDrag(TestWindow& window, const std::array<double,3>& fraction)
{
    const auto original = *window.GetSession()->GetImageDescriptor();
    const auto* endpoint = window.GetSession()->GetPrimaryEndpoint();
        std::optional<std::array<double,16>> modelToWorld;
        for(const auto value:window.GetWorkflow().getViewTransforms()["views"].toArray())if(value.toObject()["view"]==QString::fromStdString(endpoint->id))modelToWorld=GetAffineMatrix(value.toObject()["modelToWorld"]);
        Check(modelToWorld.has_value(),"crop input has an explicit model-to-world transform");
        std::array<double,6> bounds{std::numeric_limits<double>::max(),std::numeric_limits<double>::lowest(),std::numeric_limits<double>::max(),std::numeric_limits<double>::lowest(),std::numeric_limits<double>::max(),std::numeric_limits<double>::lowest()};
        // 描述符是模型坐标；盒控件位于世界 AABB，先变换八角点再选取世界面中心。
        for(int corner=0;corner<8;++corner) {
            auto model=original.origin;
            for(int row=0;row<3;++row)for(int axis=0;axis<3;++axis)model[row]+=original.direction[row*3+axis]*original.spacing[axis]*original.extent[2*axis+((corner>>axis)&1)];
            for(int row=0;row<3;++row){double point=(*modelToWorld)[row*4+3];for(int axis=0;axis<3;++axis)point+=(*modelToWorld)[row*4+axis]*model[axis];bounds[2*row]=std::min(bounds[2*row],point);bounds[2*row+1]=std::max(bounds[2*row+1],point);}
        }
        std::array<double,3> world{};for(int axis=0;axis<3;++axis)world[axis]=bounds[2*axis]+fraction[axis]*(bounds[2*axis+1]-bounds[2*axis]);
        endpoint->renderer->SetWorldPoint(world[0], world[1], world[2], 1.0); endpoint->renderer->WorldToDisplay();
        const auto* display = endpoint->renderer->GetDisplayPoint();
        auto* widget=window.findChild<QVTKOpenGLNativeWidget*>("primary3D");const auto size=endpoint->renderWindow->GetSize();
        Check(widget && size[0]>0 && size[1]>0,"crop pointer target has an actual rendered viewport");
        const QPointF start(display[0]*widget->width()/size[0],(size[1]-1-display[1])*widget->height()/size[1]);
        const QPointF end=start+QPointF(8,0);
        // 经实际 Qt/VTK 适配器投递，正确转换像素比例、Y 方向与按钮状态。
        QMouseEvent press(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(widget,&press);QCoreApplication::processEvents();
        QMouseEvent move(QEvent::MouseMove,end,Qt::NoButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(widget,&move);QCoreApplication::processEvents();
        QMouseEvent release(QEvent::MouseButtonRelease,end,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(widget,&release);QCoreApplication::processEvents();
}
class CropRenderHold final {
public:
    explicit CropRenderHold(TestWindow& window) {
        for(auto* view:window.findChildren<QVTKOpenGLNativeWidget*>())m_windows.emplace_back(vtkGenericOpenGLRenderWindow::SafeDownCast(view->renderWindow()));
        Check(m_windows.size()==4 && std::all_of(m_windows.begin(),m_windows.end(),[](const auto& view){return view && view->GetReadyForRendering();}),
            "crop presentation hold starts with four real ready render windows");
        m_callback=vtkSmartPointer<vtkCallbackCommand>::New();m_callback->SetClientData(this);
        m_callback->SetCallback([](vtkObject* sender,unsigned long,void* data,void*) {
            auto& hold=*static_cast<CropRenderHold*>(data);hold.m_prepared.insert(sender);
            // 首轮真实绘制准备各视图的 shader；在下一轮呈现前，仅暂停测试窗口的 ready 门控。
            if(hold.m_prepared.size()==hold.m_windows.size()) {
                hold.m_isHeld=true;for(const auto& view:hold.m_windows)view->SetReadyForRendering(false);
            }
        });
        for(const auto& view:m_windows)m_tags.push_back(view->AddObserver(vtkCommand::EndEvent,m_callback));
    }
    ~CropRenderHold(){Resume();}
    bool GetIsHeld() const {return m_isHeld;}
    void Resume() {
        for(std::size_t i=0;i<m_tags.size();++i)m_windows[i]->RemoveObserver(m_tags[i]);
        m_tags.clear();for(const auto& view:m_windows)view->SetReadyForRendering(true);
    }
private:
    std::vector<vtkSmartPointer<vtkGenericOpenGLRenderWindow>> m_windows;
    std::vector<unsigned long> m_tags;
    std::set<vtkObject*> m_prepared;
    vtkSmartPointer<vtkCallbackCommand> m_callback;
    bool m_isHeld=false;
};
void CheckCropWorkflow(TestWindow& window)
{
    if (!GetEnabled(window, "Crop")) return;
    QJsonObject projected{{"framesReady",true},{"isBusy",false},{"appliedHead","17"},{"renderedHead","0"}};
    Check(!GetCropFramesReady(projected),"a ready view of the previous crop head cannot admit the next history operation");
    projected["renderedHead"]="17";
    Check(GetCropFramesReady(projected),"the idle crop operation becomes ready after its exact history head is presented");
    projected["isBusy"]=true;
    Check(!GetCropFramesReady(projected),"a busy crop remains unavailable even after the history heads match");
    projected["isBusy"]=false;projected["framesReady"]=false;
    Check(!GetCropFramesReady(projected),"matching history heads cannot replace unfinished view work");
    window.SetViewsVisible(true);
    auto* panel = window.GetModule("Crop");
    Check(Wait([&] { return panel->GetObservedState()["framesReady"].toBool(); }), "all four crop views settle through events");
    GetComplete(window, Click(window,"Crop","CreateDocument"),"Succeeded");
    const auto firstDocument=panel->GetObservedState()["documentId"].toString();
    GetComplete(window, Click(window,"Crop","CreateDocument"),"Succeeded");
    const auto secondDocument=panel->GetObservedState()["documentId"].toString();
    Check(firstDocument!=secondDocument,"each explicit document has a new identity");
    GetComplete(window,Send(window,"Crop","ActivateDocument",{{"documentId",firstDocument}}),"Succeeded");
    GetComplete(window, Send(window, "View", "Set", {{"iso", 1000.0}}), "Succeeded");
    const auto unavailable = GetComplete(window, SendUnavailable(window, "Crop", "Box"), "Rejected");
    Check(unavailable["result"].toObject()["message"].toString().contains("显示等值阈值") && panel->GetObservedState()["operationCount"].toString()=="0" && panel->GetObservedState()["editMode"].toInt()==0, "empty display is rejected before enabling a crop tool or accumulating invisible previews");
    GetComplete(window,Click(window,"Crop","CloseDocument"),"Succeeded");
    Check(panel->GetObservedState()["documents"].toArray().size()==1,"empty iso display still allows document cleanup");
    GetComplete(window, Send(window, "View", "Set", {{"iso", 50.0},{"opacity",1.0}}), "Succeeded");
    GetComplete(window,Send(window,"Crop","ActivateDocument",{{"documentId",secondDocument}}),"Succeeded");
    Check(Wait([&] { panel->Observe(); return panel->GetObservedState()["framesReady"].toBool(); }),
        "reactivated crop document renders before history actions");
    GetComplete(window, SendUnavailable(window, "Crop", "BuildResult"), "Rejected");
    GetComplete(window, Click(window, "Crop", "Box"), "Succeeded");
    auto* cropLayoutChoice=window.findChild<QComboBox*>("viewLayout");cropLayoutChoice->setCurrentIndex(cropLayoutChoice->findData("ThreeDOnly"));QCoreApplication::processEvents();
    const auto cropViews=window.findChildren<QVTKOpenGLNativeWidget*>();
    Check(cropLayoutChoice->currentData()=="FourViews" && std::all_of(cropViews.begin(),cropViews.end(),[](const auto* view){return view->isVisible();}),"crop editing restores visible frame guards when 3D-only layout is requested");
    GetComplete(window, Click(window, "Crop", "RemoveInside"), "Succeeded");
    GetComplete(window, Click(window, "Crop", "KeepInside"), "Succeeded");
    Check(Wait([&]{panel->Observe();return panel->GetObservedState()["framesReady"].toBool();}),"crop mode changes settle before finishing editing");
    GetComplete(window, SendUnavailable(window, "Crop", "FinishEditing"), "Rejected");
    GetComplete(window, Click(window, "Crop", "Plane"), "Succeeded");
    Check(Wait([&] { return panel->GetObservedState()["framesReady"].toBool(); }), "plane tool renders");
    GetComplete(window, Click(window, "Crop", "Box"), "Succeeded");
    Check(Wait([&] { return panel->GetObservedState()["framesReady"].toBool(); }), "box tool renders");
    Check(panel->GetObservedState()["editMode"].toInt() == 1, "changing crop shape preserves KeepInside mode");
    Check(Wait([&] { return panel->GetObservedState()["framesReady"].toBool(); }), "first crop entry frames its controls through events without a separate view reset");
    const auto original = *window.GetSession()->GetImageDescriptor();
    const auto* endpoint = window.GetSession()->GetPrimaryEndpoint();
    Check(endpoint && endpoint->renderer && endpoint->interactor, "public crop input endpoint exists");
    const std::array<std::array<double, 3>, 10> fractions{{
        {1,.5,.5}, {0,.5,.5}, {.5,1,.5}, {.5,0,.5}, {.5,.5,1}, {.5,.5,0}, {1,1,1}, {0,0,0}, {1,0,1}, {0,1,0}}};
    const auto drag=[&](const std::array<double,3>& fraction) { SendCropDrag(window, fraction); };
    for (const auto& fraction : fractions) {
        const auto beforeDrag = panel->GetObservedState()["operationCount"].toString().toULongLong();
        drag(fraction);
        if (Wait([&] { return panel->GetObservedState()["operationCount"].toString().toULongLong() > beforeDrag
                && panel->GetObservedState()["framesReady"].toBool(); }, 1500)
                && panel->GetObservedState()["operationCount"].toString().toULongLong() >= 3) break;
    }
    const auto count = panel->GetObservedState()["operationCount"].toString().toULongLong();
    if (!count) {
        panel->onObserve();
        std::cerr << "Crop diagnostic: " << GetJsonText(panel->GetObservedState()).toStdString()
            << "updates=" << window.GetUpdateCount() << ", renders=" << window.GetRenderCount() << std::endl;
        for (const auto& scene : HostInternal::GetFrameScenes(*window.GetSession())) std::cerr << scene.scene.id << " epoch " << scene.sceneEpoch
            << "/" << scene.renderedEpoch << " interacting=" << (scene.scene.presentation && scene.scene.presentation->isInteracting) << std::endl;
    }
    Check(count >= 2,"actual VTK drags create immutable crop history nodes");
    const auto history=panel->GetObservedState()["nodes"].toArray();
    const auto currentNode=panel->GetObservedState()["appliedHead"].toString();
    QString otherNode,rootNode;
    for(const auto item:history){const auto node=item.toObject();if(node["parentNodeId"].toString()=="0")rootNode=node["nodeId"].toString();
        else if(node["nodeId"].toString()!=currentNode)otherNode=node["nodeId"].toString();}
    Check(!otherNode.isEmpty()&&!rootNode.isEmpty(),"history exposes stable branch and Root IDs");
    auto* tree=panel->GetCatalogTree();tree->expandAll();QTreeWidgetItem* historyNode=nullptr;
    for(QTreeWidgetItemIterator it(tree);*it;++it)if((*it)->data(0,Qt::UserRole).toJsonObject()["patches"].toObject()["Node"].toObject()["nodeId"].toString()==otherNode){historyNode=*it;break;}
    Check(historyNode!=nullptr,"crop tree exposes selectable stable nodes");ClickNode(tree,historyNode);
    Check(panel->GetParameters()["nodeId"].toString()==otherNode,"scene selection supplies stable node identity");
    const auto finishAvailable=[&] {return GetCropConfirmationEnabled(panel);};
    const auto checkFinishBlocked=[&] {
        const auto* command=GetCropConfirmationCommand(panel);
        Check(command && !command->isEnabled() && command->toolTip().contains("等待"),
            "natural notifications disable crop confirmation with a reason while rendering is suspended");
        const auto* primary=panel->findChild<QPushButton*>("businessPrimary");
        if(primary && primary->property("businessAction")=="FinishEditing")
            Check(!primary->isEnabled() && primary->toolTip().contains("等待"),
                "natural notifications disable the visible crop confirmation primary with a reason");
    };
    const bool initiallyAvailable=Wait(finishAvailable,2000);if(!initiallyAvailable)DumpCropConfirmation(panel);
    Check(initiallyAvailable,"actual crop confirmation is available before suspending rendering");
    const auto selectedHistory=static_cast<std::uint64_t>(window.GetRecords().GetRecords()["records"].toArray().size())+1;
    const auto rendersBeforeHidden=window.GetRenderCount();
    window.SetViewsVisible(false);panel->findChild<QPushButton*>("action_Node")->click();CheckIdle(window);
    Check(!window.GetRecords().GetRecord(selectedHistory)["isTerminal"].toBool(),"hidden crop waits for a presented frame without notification spin");
    std::cout<<"CROP_NOTIFICATION_HELD applied="<<panel->GetObservedState()["appliedHead"].toString().toStdString()
        <<" rendered="<<panel->GetObservedState()["renderedHead"].toString().toStdString()<<" requested="<<otherNode.toStdString()
        <<" framesReady="<<panel->GetObservedState()["framesReady"].toBool()<<" busy="<<panel->GetObservedState()["isBusy"].toBool()
        <<" rendersBefore="<<rendersBeforeHidden<<" rendersAfter="<<window.GetRenderCount()<<std::endl;
    Check(window.GetRenderCount()==rendersBeforeHidden,
        "hidden views suspend actual rendering for the accepted crop history request");
    checkFinishBlocked();
    // 恢复只唤醒真实绘制；下面的谓词只读控件，不能替通知链主动 Observe/修改参数/导航。
    window.SetViewsVisible(true);GetComplete(window,selectedHistory,"Succeeded");
    Check(Wait(finishAvailable,2000),"render completion notifications alone re-enable actual crop confirmation");
    Check(panel->GetObservedState()["appliedHead"].toString()==otherNode&&panel->GetObservedState()["renderedHead"].toString()==otherNode,"selected node and presented node agree");
    CropRenderHold failedPresentation(window);
    const auto missingFrame=panel->SendAction("Node",{{"nodeId",currentNode}});
    const bool appliedWithoutFrame=Wait([&]{const auto state=panel->GetObservedState();return failedPresentation.GetIsHeld()
        && state["appliedHead"].toString()==currentNode && state["renderedHead"].toString()!=currentNode;},2000);
    if(!appliedWithoutFrame){std::cerr<<"CROP_PRESENTATION_HELD="<<failedPresentation.GetIsHeld()<<std::endl;DumpCropConfirmation(panel);}
    Check(appliedWithoutFrame,
        "the failure fixture reaches an applied history head without presenting it");
    checkFinishBlocked();
    // 沿用页面既有15秒呈现期限，真实触发失败；20秒仅为观察保护，不修改业务期限。
    const auto failedFrame=GetComplete(window,missingFrame,"Failed",20000);
    Check(failedFrame["result"].toObject()["message"].toString().contains("等待视图完成超时"),
        "missing real render completion fails through the existing presentation deadline");
    checkFinishBlocked();
    failedPresentation.Resume();window.SetViewsVisible(true);
    Check(Wait(finishAvailable,2000) && GetCropFramesReady(panel->GetObservedState()),
        "render notifications recover crop confirmation after a real presentation failure without active refresh");
    GetComplete(window,Click(window,"Crop","Previous"),"Succeeded");
    GetComplete(window,Send(window,"Crop","Node",{{"nodeId",currentNode}}),"Succeeded");
    GetComplete(window,ClickNodeAction(window,tree,FindNode(tree,"crop-history"),"ResetPreview"),"Succeeded");
    Check(panel->GetObservedState()["appliedHead"].toString()==rootNode,"Root selection retains the tree");
    int rootChildren=0;for(const auto item:history)rootChildren+=item.toObject()["parentNodeId"].toString()==rootNode;
    GetComplete(window,Click(window,"Crop","Next"),rootChildren==1?"Succeeded":"Rejected");
    GetComplete(window,Send(window,"Crop","Node",{{"nodeId",currentNode}}),"Succeeded");
    GetComplete(window,Send(window,"Crop","Node",{{"nodeId","18446744073709551615"}}),"Rejected");
    // 从 Root 再次开始实际拖动，显式创建分支；连续拖动可以合法地形成单条路径。
    GetComplete(window,ClickNodeAction(window,tree,FindNode(tree,"crop-history"),"ResetPreview"),"Succeeded");
    GetComplete(window,Click(window,"Crop","Box"),"Succeeded");
    Check(Wait([&]{return panel->GetObservedState()["framesReady"].toBool();}),"branch widget renders");
    for(const auto& fraction:fractions){drag(fraction);
        if(Wait([&]{return panel->GetObservedState()["nodes"].toArray().size()>history.size()
            &&panel->GetObservedState()["framesReady"].toBool();},1500))break;}
    const auto pruneNode=panel->GetObservedState()["appliedHead"].toString();
    const auto branchHistory=panel->GetObservedState()["nodes"].toArray();
    Check(pruneNode!=rootNode&&pruneNode!=currentNode&&branchHistory.size()>history.size(),"editing Root creates an independent branch while retaining the original path");
    GetComplete(window,Send(window,"Crop","Node",{{"nodeId",currentNode}}),"Succeeded");
    QTreeWidgetItem* prunedNode=nullptr;for(QTreeWidgetItemIterator it(tree);*it;++it)
        if((*it)->data(0,Qt::UserRole).toJsonObject()["patches"].toObject()["PruneSubtree"].toObject()["nodeId"].toString()==pruneNode){prunedNode=*it;break;}
    Check(prunedNode!=nullptr,"branch context action uses Prune with stable identity");
    GetComplete(window,ClickNodeAction(window,tree,prunedNode,"PruneSubtree"),"Succeeded");
    const auto remaining=panel->GetObservedState()["nodes"].toArray();bool exact=remaining.size()==branchHistory.size()-1;
    for(const auto item:remaining)exact=exact&&item.toObject()["nodeId"].toString()!=pruneNode;
    Check(exact&&panel->GetObservedState()["appliedHead"].toString()==currentNode,"pruning another branch preserves the current node and all other identities");
    GetComplete(window,Send(window,"Crop","PruneSubtree",{{"nodeId",pruneNode}}),"Rejected");
    GetComplete(window, Click(window, "Crop", "FinishEditing"), "PreviewConfirmed");
    Check(Wait([&]{panel->Observe();return panel->GetObservedState()["framesReady"].toBool();}),"widget removal finishes rendering before publication");
    auto published = GetComplete(window, Send(window, "Crop", "BuildResult", {{"nodeId",currentNode}}), "Published")["result"].toObject();
    Check(window.GetSession()->GetImageDescriptor()->dataRevision == original.dataRevision, "crop publish keeps source selected");
    const auto firstOutput=published["output"].toString();
    // 同源视图命中缓存；第二次发布仍须通过工作通知推进旧结果退休和提交。
    GetComplete(window,Click(window,"Crop","Box"),"Succeeded");
    Check(Wait([&]{panel->Observe();return panel->GetObservedState()["framesReady"].toBool();}),"new crop tool settles while the first output is retained");
    QJsonArray secondBox;
    for(int row=0;row<4;++row)for(int column=0;column<4;++column) {
        double value=row==3 && column==3 ? 1.0 : 0.0;
        if(row<3 && column<3)value=original.direction[row*3+column]*original.spacing[column]*(original.extent[column*2+1]-original.extent[column*2])*0.25;
        if(row<3 && column==3){value=original.origin[row];for(int axis=0;axis<3;++axis)value+=original.direction[row*3+axis]*original.spacing[axis]*(original.extent[axis*2]+original.extent[axis*2+1])*0.5;}
        secondBox.append(value);
    }
    GetComplete(window,Send(window,"Crop","AppendExact",{{"matrix",secondBox}}),"Succeeded");
    Check(Wait([&]{panel->Observe();return panel->GetObservedState()["framesReady"].toBool();}),"new preview presents before its confirmation");
    GetComplete(window,Click(window,"Crop","FinishEditing"),"PreviewConfirmed");
    Check(Wait([&]{panel->Observe();return panel->GetObservedState()["framesReady"].toBool();}),"reconfirmed cached source views are ready before the second publication");
    const auto combined=ClickCurrentPrimary(window,"Crop","BuildResult");
    published=GetComplete(window,combined,"Published")["result"].toObject();
    Check(Wait([&]{return !window.GetRecords().GetRecord(combined+1).isEmpty();},2000),"a publication's own source restore still dispatches automatic adoption");
    GetComplete(window,combined+1,"Succeeded");
    Check(published["output"].toString()!=firstOutput && GetRefText(window.GetSession()->GetImageDescriptor()->dataRevision)==published["output"].toString(),
        "repeated publication on cached source views adopts its exact new output through the natural primary");
    GetComplete(window, Click(window, "Crop", "SelectOutput"), "Succeeded");
    Check(GetRefText(window.GetSession()->GetImageDescriptor()->dataRevision) == published["output"].toString(), "select uses exact published crop output");
    const auto stoppedCrop=static_cast<std::uint64_t>(window.GetRecords().GetRecords()["records"].toArray().size())+1;
    panel->onStop();GetComplete(window,stoppedCrop,"Succeeded");
    Check(Wait([&]{const auto* start=panel->findChild<QPushButton*>("action_Start");
        return start && start->isEnabled() && !panel->GetObservedState()["isBusy"].toBool();},2000),
        "module Stop notifications leave crop ready to start again without active refresh");
    Check(window.GetSession()->GetImageDescriptor()->dataRevision == original.dataRevision, "restore returns exact crop source");
    GetComplete(window, Click(window, "Crop", "RestoreSource"), "Succeeded");
    window.GetWorkflow().onNavigate("Crop", "Box", {});
    QCoreApplication::processEvents(); GrabWindow(window).save("scene-ui-crop.png");
    CheckIdle(window);
    GetComplete(window,Click(window,"Crop","CloseDocument"),"Succeeded");
    Check(panel->GetObservedState()["documents"].toArray().isEmpty(),"all explicitly created crop documents close");
}
void CheckCropMouseInteraction(TestWindow& window,bool cylinderOnly=false)
{
    if (!GetEnabled(window, "Crop")) return;
    auto* panel = window.GetModule("Crop");
    auto* view = window.findChild<QVTKOpenGLNativeWidget*>("primary3D");
    const auto* endpoint = window.GetSession()->GetPrimaryEndpoint();
    Check(view && endpoint && view->renderWindow()->GetInteractor() == endpoint->interactor,
        "manual QVTK mouse input uses the crop interactor");
    const auto settled = [&] { panel->Observe(); return panel->GetObservedState()["framesReady"].toBool(); };
    bool checkedCancelNotification=false;
    GetComplete(window, Click(window, "Crop", "CreateDocument"), "Succeeded");
    for (const auto* renderMode : {"CompositeIsoSurface", "CompositeVolume"}) {
        GetComplete(window, Send(window, "View", "Set", {{"viewId", "primary-3d"}, {"mode", renderMode}}), "Succeeded");
        Check(Wait(settled), "display mode settles before crop input");
        for (const auto* shape : {"Box", "Plane", "Sphere", "Cylinder"}) {
            if(cylinderOnly&&QString(shape)!="Cylinder")continue;
            for (const auto* removal : {"KeepInside", "RemoveInside", "PositionOnly"}) {
                auto* historyTree=panel->GetCatalogTree();
                GetComplete(window,ClickNodeAction(window,historyTree,FindNode(historyTree,"crop-history"),"ResetPreview"),"Succeeded");
                GetComplete(window, Click(window, "Crop", shape), "Succeeded");
                GetComplete(window, Click(window, "Crop", removal), "Succeeded");
                Check(Wait(settled), "crop controls render before mouse input");
                using Point = std::array<double, 3>;
                std::vector<std::function<Point()>> handles;
                std::function<std::vector<double>()> geometry;
                auto* props = endpoint->renderer->GetViewProps(); props->InitTraversal();
                while (auto* prop = props->GetNextProp()) {
                    if (auto* handle = vtkHandleRepresentation::SafeDownCast(prop)) {
                        handles.push_back([handle] { Point point{}; handle->GetWorldPosition(point.data()); return point; });
                    } else if (auto* box = vtkBoxRepresentation::SafeDownCast(prop)) {
                        for (const int index : {14, 8, 10}) handles.push_back([box, index] {
                            vtkNew<vtkPolyData> poly; box->GetPolyData(poly); Point point{}; poly->GetPoint(index, point.data()); return point;
                        });
                        geometry = [box] {
                            vtkNew<vtkPolyData> poly; box->GetPolyData(poly); std::vector<double> values;
                            for (int i = 0; i < 8; ++i) { const auto* p = poly->GetPoint(i); values.insert(values.end(), p, p+3); }
                            return values;
                        };
                    } else if (auto* plane = vtkImplicitPlaneRepresentation::SafeDownCast(prop)) {
                        handles.push_back([plane] { Point point{}; plane->GetOrigin(point.data()); return point; });
                        geometry = [plane] {
                            std::vector<double> values(6); plane->GetOrigin(values.data()); plane->GetNormal(values.data()+3); return values;
                        };
                    }
                }
                if (!geometry) geometry = [handles] {
                    std::vector<double> values;
                    for (const auto& position : handles) { const auto p = position(); values.insert(values.end(), p.begin(), p.end()); }
                    return values;
                };
                const int expected = QString(shape) == "Cylinder" ? 5 : QString(shape) == "Box" ? 3 : QString(shape) == "Plane" ? 1 : 2;
                Check(handles.size() == expected, "crop exposes its controls in the 3D renderer");
                for (const auto& handle : handles) {
                    const auto before = geometry(); const auto point = handle();
                    endpoint->renderer->SetWorldPoint(point[0], point[1], point[2], 1.0);
                    endpoint->renderer->WorldToDisplay();
                    const auto* display = endpoint->renderer->GetDisplayPoint();
                    const auto* size = endpoint->renderWindow->GetSize();
                    const QPointF start(display[0] * view->width() / size[0],
                        (size[1] - 1 - display[1]) * view->height() / size[1]);
                    const auto sendMouse = [&](QEvent::Type type, QPointF position, Qt::MouseButton button, Qt::MouseButtons buttons) {
                        const auto modifiers = QString(shape) == "Box" && &handle == handles.data() ? Qt::ShiftModifier : Qt::NoModifier;
                        QMouseEvent event(type, position, button, buttons, modifiers);
                        QApplication::sendEvent(view, &event);
                    };
                    const auto count = panel->GetObservedState()["operationCount"].toString().toULongLong();
                    const auto cursorBefore = window.GetSession()->GetRenderViewState({"primary-3d"})->cursorWorld;
                    std::array<double, 3> cameraBefore{};
                    endpoint->renderer->GetActiveCamera()->GetPosition(cameraBefore.data());
                    const auto rendersBefore = window.GetRenderCount();
                    sendMouse(QEvent::MouseMove, start, Qt::NoButton, Qt::NoButton);
                    sendMouse(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
                    for (int step = 1; step <= 4; ++step)
                        sendMouse(QEvent::MouseMove, start + QPointF(step * 4, step * 3), Qt::NoButton, Qt::LeftButton);
                    panel->Observe();
                    const bool dragging = panel->GetObservedState()["isBusy"].toBool();
                    const bool renderedDuringDrag = Wait([&] { return window.GetRenderCount() > rendersBefore; }, 2000);
                    sendMouse(QEvent::MouseButtonRelease, start + QPointF(16, 12), Qt::LeftButton, Qt::NoButton);
                    const auto after = geometry();
                    std::array<double, 3> cameraAfter{};
                    endpoint->renderer->GetActiveCamera()->GetPosition(cameraAfter.data());
                    const bool positionOnly = QString(removal) == "PositionOnly";
                    std::cout << "Crop mouse: " << renderMode << '/' << shape << '/' << removal << " handle " << (&handle - handles.data()) << std::endl;
                    if (!(positionOnly || dragging) || before == after || !renderedDuringDrag)
                        std::cerr << "Crop drag diagnostic: dragging=" << dragging << " changed=" << (before != after)
                            << " rendered=" << renderedDuringDrag << std::endl;
                Check((positionOnly || dragging) && before != after && renderedDuringDrag, "Qt mouse drag changes and renders crop geometry before release");
                Check(Wait([&] { return settled() && panel->GetObservedState()["operationCount"].toString().toULongLong() == count + (positionOnly ? 0 : 1); }),
                    "crop drag renders all views and records history only in removal modes");
                Check(cursorBefore == window.GetSession()->GetRenderViewState({"primary-3d"})->cursorWorld && cameraBefore == cameraAfter,
                    "crop controls take precedence over reference planes without moving the slices or camera");
                if(!checkedCancelNotification && !positionOnly) {
                    const auto retained=panel->GetObservedState();
                    const auto cancelPoint=handle();endpoint->renderer->SetWorldPoint(cancelPoint[0],cancelPoint[1],cancelPoint[2],1.0);endpoint->renderer->WorldToDisplay();
                    const auto* projected=endpoint->renderer->GetDisplayPoint();
                    const QPointF cancelStart(projected[0]*view->width()/size[0],(size[1]-1-projected[1])*view->height()/size[1]);
                    sendMouse(QEvent::MouseMove,cancelStart,Qt::NoButton,Qt::NoButton);
                    sendMouse(QEvent::MouseButtonPress,cancelStart,Qt::LeftButton,Qt::LeftButton);
                    sendMouse(QEvent::MouseMove,cancelStart+QPointF(8,6),Qt::NoButton,Qt::LeftButton);
                    Check(Wait([&]{return panel->GetObservedState()["isBusy"].toBool();},2000),
                        "a real crop gesture becomes busy through natural notifications");
                    const auto* confirmation=GetCropConfirmationCommand(panel);
                    Check(confirmation && !confirmation->isEnabled() && confirmation->toolTip().contains("等待"),
                        "natural drag notifications disable crop confirmation with a reason");
                    QFocusEvent lostFocus(QEvent::FocusOut);QApplication::sendEvent(view,&lostFocus);
                    sendMouse(QEvent::MouseButtonRelease,cancelStart+QPointF(8,6),Qt::LeftButton,Qt::NoButton);
                    const bool cancelledReady=Wait([&]{return GetCropFramesReady(panel->GetObservedState()) && GetCropConfirmationEnabled(panel);},2000);
                    if(!cancelledReady)DumpCropConfirmation(panel);
                    Check(cancelledReady,
                        "focus cancellation notifications alone restore crop confirmation without active refresh");
                    Check(panel->GetObservedState()["appliedHead"]==retained["appliedHead"]
                        && panel->GetObservedState()["operationCount"]==retained["operationCount"],
                        "cancelled input preserves the previously committed crop preview");
                    checkedCancelNotification=true;
                }
                }
            }
        }
    }
    Check(checkedCancelNotification,"crop input cancellation notification regression executes");
    GetComplete(window, Click(window, "Crop", "CloseDocument"), "Succeeded");
    GetComplete(window, Send(window, "View", "Set", {{"viewId", "primary-3d"}, {"mode", "CompositeIsoSurface"}}), "Succeeded");
    Check(Wait(settled), "closing crop removes its controls before reference-plane input");
    // 斜视使切片法线在屏幕上有非零投影，避开正视时无法沿深度拖动的退化情况。
    auto* camera = endpoint->renderer->GetActiveCamera(); camera->Azimuth(30); camera->Elevation(20);
    endpoint->interactor->Render(); Check(Wait(settled), "oblique reference-plane view renders");
    bool movedPlane = false; int planeCandidates = 0, visiblePlanes = 0;
    vtkNew<vtkPropPicker> picker;
    auto* actors = endpoint->renderer->GetActors(); actors->InitTraversal();
    std::vector<vtkSmartPointer<vtkActor>> referenceActors;
    // 硬件拾取会重新遍历 renderer 的 actor collection，先保留本轮候选。
    while (auto* actor = actors->GetNextActor()) referenceActors.emplace_back(actor);
    for (const auto& actor : referenceActors) {
        if (movedPlane || !actor->GetVisibility() || !actor->GetPickable() || !actor->GetMapper()) continue;
        auto* data = actor->GetMapper()->GetInput();
        if (!data || data->GetNumberOfPoints() != 4) continue;
        ++planeCandidates;
        const auto* bounds = actor->GetBounds();
        std::array<double, 3> point{};
        for (int i = 0; i < 3; ++i) point[i] = bounds[2*i] * .96 + bounds[2*i+1] * .04;
        endpoint->renderer->SetWorldPoint(point[0], point[1], point[2], 1.); endpoint->renderer->WorldToDisplay();
        std::array<double, 3> display{}; endpoint->renderer->GetDisplayPoint(display.data());
        if (!picker->Pick(display[0], display[1], 0, endpoint->renderer) || picker->GetActor() != actor) continue;
        ++visiblePlanes;
        const auto* size = endpoint->renderWindow->GetSize();
        const QPointF start(display[0] * view->width() / size[0], (size[1]-1-display[1]) * view->height() / size[1]);
        const auto before = window.GetSession()->GetRenderViewState({"primary-3d"})->cursorWorld;
        QMouseEvent press(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view, &press);
        QMouseEvent move(QEvent::MouseMove, start+QPointF(16,12), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view, &move);
        QMouseEvent release(QEvent::MouseButtonRelease, start+QPointF(16,12), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view, &release);
        movedPlane = Wait([&] { return before != window.GetSession()->GetRenderViewState({"primary-3d"})->cursorWorld; }, 1000);
    }
    if (!movedPlane) std::cerr << "Reference-plane diagnostic: candidates=" << planeCandidates << " visible=" << visiblePlanes << std::endl;
    Check(movedPlane && Wait(settled), "reference planes remain draggable after exiting every crop mode");
    GetComplete(window, Click(window, "View", "Reset", {{"viewId", "primary-3d"}}), "Succeeded");
}
void CheckRenderModeSwitch(TestWindow& window)
{
    auto* mode = window.findChild<QComboBox*>("renderMode");
    auto* renderWindow = window.GetSession()->GetRenderViewEndpoint("primary-3d")->renderWindow;
    const auto source = window.GetSession()->GetImageDescriptor()->dataRevision;
    for (const int index : {1, 0}) {
        const auto id = static_cast<std::uint64_t>(window.GetRecords().GetRecords()["records"].toArray().size()) + 1;
        mode->setCurrentIndex(index); mode->activated(index);
        GetComplete(window, id, "Succeeded");
        Check(Wait([&] { return !window.GetWorkflow().getRenderPending("primary-3d"); }), "mode switch reaches a rendered frame");
        const auto state = window.GetSession()->GetRenderViewState({"primary-3d"});
        Check(state && state->viewMode == (index ? HostRenderMode::CompositeVolume : HostRenderMode::CompositeIsoSurface)
            && state->dataRevision == source && window.GetSession()->GetRenderViewEndpoint("primary-3d")->renderWindow == renderWindow,
            "toolbar changes mode in the same 3D window and preserves data identity");
        int slices = 0;
        for (const auto& view : window.GetSession()->GetRenderViewStates()) if (view.id != "primary-3d") {
            Check(view.viewMode == HostRenderMode::SliceTopDown || view.viewMode == HostRenderMode::SliceFrontBack || view.viewMode == HostRenderMode::SliceLeftRight,
                "3D mode switch preserves each slice mode"); ++slices;
        }
        Check(slices == 3, "all three slices remain available after 3D mode switching");
        if (window.GetModule("Part")->GetObservedState()["hasCurrentParts"].toBool()) (void)CheckPartDisplay(window);
    }
    auto* part=window.GetModule("Part");
    if(part && part->GetObservedState()["hasCurrentParts"].toBool()) {
        const bool wasVisible=part->GetObservedState()["isOverlayVisible"].toBool();
        if(!wasVisible)GetComplete(window,Click(window,"Part","Visibility",{{"isVisible",true}}),"Accepted");
        Check(Wait([&]{part->Observe();const auto state=part->GetObservedState();return state["isOverlayVisible"].toBool()
            && state["isDisplayReady"].toBool() && state["sourcePreviewReady"].toBool();}),"part material regression has a ready visible native preview");
        for(const auto target:{HostRenderMode::CompositeVolume,HostRenderMode::CompositeIsoSurface}) {
            auto& workflow=window.GetWorkflow();const auto busy=std::numeric_limits<std::uint64_t>::max();
            Check(workflow.StartOperation(busy,TestPolicy::Compute,false),"part material regression reserves a calculation transaction");
            try {
                const auto before=window.GetSession()->GetRenderViewState({"primary-3d"});
                auto completed=std::make_shared<std::optional<bool>>();
                HostViewSetRequest request;request.targetView.viewId="primary-3d";request.mode=target;
                const auto admission=window.GetSession()->SendRequest(std::move(request),[completed](HostResult result){*completed=result.isSucceeded;});
                Check(admission.status==HostAdmissionStatus::Accepted,"temporary mode request is admitted during calculation");
                // 提交模式但尚未绘制时，确定性触发后台观察，而非依赖定时器碰巧交错。
                (void)HostInternal::UpdateFrame(*window.GetSession());
                part->Observe();const auto after=window.GetSession()->GetRenderViewState({"primary-3d"});
                Check(before && after && after->material.opacity==before->material.opacity,"busy calculation defers automatic part material changes");
                Check(Wait([&]{return completed->has_value();}) && completed->value(),"temporary mode completion survives background part observation");
            } catch(...) {workflow.SetComplete(busy);throw;}
            workflow.SetComplete(busy);part->Observe();
            (void)CheckPartDisplay(window);
        }
        if(!wasVisible)GetComplete(window,Click(window,"Part","Visibility",{{"isVisible",false}}),"Accepted");
    }
}
void CheckWallWorkflow(TestWindow& window, const QString& directory)
{
    if (!GetEnabled(window, "Wall") || !GetEnabled(window, "Part") || !GetEnabled(window, "Surface")) return;
    std::vector<float> data(32*32*32);
    for (int z=0; z<32; ++z) for (int y=0; y<32; ++y) for (int x=0; x<32; ++x) {
        const auto distance = std::max({std::abs(x-15.5)-10, std::abs(y-15.5)-10, std::abs(z-15.5)-4});
        data[x+32*(y+32*z)] = static_cast<float>(500*(1-std::tanh(distance/0.7)));
    }
    const auto path = directory + "/wall-slab.raw";
    QFile file(path); Check(file.open(QIODevice::WriteOnly), "wall fixture opens");
    Check(file.write(reinterpret_cast<const char*>(data.data()), static_cast<qint64>(data.size()*sizeof(float))) == static_cast<qint64>(data.size()*sizeof(float)), "wall fixture writes"); file.close();
    GetComplete(window, Click(window, "Data", "Load", {{"filePath", path}, {"datasetId", "wall-manual-slab"},
        {"dimensions", QJsonArray{32,32,32}}, {"spacingLPS", QJsonArray{1,1,1}}, {"originLPS", QJsonArray{-31,-31,0}}, {"sourceDigest", ""}}), "Succeeded");
    GetComplete(window, SendUnavailable(window, "Wall", "Start"), "Rejected");
    const auto parts = GetComplete(window, Click(window, "Part", "Start", {{"threshold", 500.}, {"minPartVoxels", "1"}}), "Succeeded");
    GetComplete(window, Click(window, "Surface", "GlobalAutomatic", {{"componentSelection", "Largest"}, {"initialIsoValue", 500.}, {"materialRange", QJsonArray{0.,1000.}},
        {"analysisRoi", ""}}), "Succeeded");
    RoiRequest evaluation; evaluation.definition.source=window.GetSession()->GetImageDescriptor()->dataRevision;
    const auto catalog=window.GetSession()->GetRoiDescriptors(true);
    evaluation.expectedCatalogRevision=catalog.empty()?0:catalog.front().catalogRevision;evaluation.metadata.name="壁厚评价范围";
    RoiNode region;region.primitive.localToSource={5.5,0,0,15.5,0,5.5,0,15.5,0,0,15.5,15.5,0,0,0,1};evaluation.definition.nodes={region};
    const auto evaluatedRoi=window.GetSession()->SetRoi(evaluation);
    Check(evaluatedRoi.error==RoiError::None && evaluatedRoi.roi,"wall workflow saves an independent evaluation ROI");
    GetComplete(window,Click(window,"View","Set",{{"mode","CompositeVolume"}}),"Succeeded");
    auto* preparation=window.GetModule("Wall");
    auto cancelledParameters=preparation->GetActionParameters("Start");cancelledParameters["directionCount"]=1;
    const auto cancelledStart=preparation->SendAction("Start",cancelledParameters);
    const auto cancelledPreparation=preparation->SendAction("Cancel",{{"targetRequestId","0"}});
    GetComplete(window,cancelledPreparation,"Succeeded");GetComplete(window,cancelledStart,"Cancelled");
    Check(window.GetSession()->GetRenderViewState({"primary-3d"})->viewMode==HostRenderMode::CompositeVolume,
        "cancelling display preparation restores the volume after its queued mode change");
    const auto lateStart=preparation->SendAction("Start",cancelledParameters);
    QCoreApplication::processEvents();
    const auto lateCancel=preparation->SendAction("Cancel",{{"targetRequestId","0"}});
    GetComplete(window,lateCancel,"Succeeded");GetComplete(window,lateStart,"Cancelled");
    Check(window.GetSession()->GetRenderViewState({"primary-3d"})->viewMode==HostRenderMode::CompositeVolume,
        "cancelling an already queued view transition restores the original volume");
    const auto local = GetComplete(window, Click(window, "Wall", "Start", {{"maxBoundaryError", 0.5},
        {"directionCount",1},{"evaluationRoi",GetRefText(evaluatedRoi.roi->revision)}}), "Succeeded");
    Check(window.GetSession()->GetRenderViewState({"primary-3d"})->viewMode==HostRenderMode::CompositeVolume
        && local["result"].toObject()["viewRestoreSucceeded"].toBool(),
        "completed native wall measurement restores its original volume presentation");
    GetComplete(window,Click(window,"Wall","KeepResult",{{"graphRevision",local["result"].toObject()["result"]}}),"Succeeded");
    Check(local["result"].toObject()["validCount"].toString().toULongLong()>0
        && local["result"].toObject()["algorithmVersion"]=="wall-thickness-cuda-gray-ray-field-4",
        "local gray wall measurement accepts component-filtered sampling seeds");
    const auto surface = GetComplete(window, Click(window, "Surface", "GlobalAutomatic", {{"componentSelection", "All"}, {"initialIsoValue", 500.}, {"materialRange", QJsonArray{0.,1000.}},
        {"analysisRoi", ""}}), "Succeeded");
    const auto savedLabels = window.GetWorkflow().getPartLabels;
    const auto savedSurface = window.GetWorkflow().getMeasurementSurface;
    window.GetWorkflow().getPartLabels = [] { return DataRevisionRef{}; };
    window.GetWorkflow().getMeasurementSurface = [] { return std::optional<MeasurementSurface>{}; };
    const auto record = GetComplete(window, Click(window, "Wall", "Start", {{"maxDistance", 24.}, {"sampleSpacing", 1.},
        {"maxBoundaryError", 0.5}, {"directionCount", 1}, {"evaluationRoi", GetRefText(evaluatedRoi.roi->revision)},
        {"labels",parts["result"].toObject()["labelMap"]},{"mesh",surface["result"].toObject()["mesh"]},{"materialThreshold",500.}}), "Succeeded");
    window.GetWorkflow().getPartLabels = savedLabels;
    window.GetWorkflow().getMeasurementSurface = savedSurface;
    Check(record["parameters"].toObject()["labels"] == parts["result"].toObject()["labelMap"]
        && record["parameters"].toObject()["mesh"] == surface["result"].toObject()["mesh"],
        "wall reuses explicitly selected published inputs without latest-operation workflow aliases");
    const auto result = record["result"].toObject();
    Check(result["isDisplayReady"].toBool() && result["coverage"].toDouble() >= 0.5
        && !result["minimum"].isNull() && std::abs(result["minimum"].toDouble()-8.) <= 0.2,
        "manual wall entry measures the known 8 mm slab and creates its 3D display");
    const auto queried = GetComplete(window, Click(window, "Wall", "Result"), "Observed")["result"].toObject();
    Check(queried["result"] == result["result"] && queried["sampleCount"] == result["sampleCount"], "wall query retains exact published result identity");
    const auto inputBeforeHistory=window.GetSession()->GetImageDescriptor()->dataRevision;
    const auto historical=local["result"].toObject()["result"].toString();GetComplete(window,Click(window,"Wall","Result",{{"result",historical}}),"Observed");
    auto* historicalPage=window.GetModule("Wall");historicalPage->Observe();Check(historicalPage->GetObservedState()["viewedResult"]==historical,"history detail binds the selected result");
    GetComplete(window,ClickCurrentPrimary(window,"Wall","ActivateViewed"),"Succeeded");
    Check(window.GetSession()->GetImageDescriptor()->dataRevision==inputBeforeHistory,"activating a wall history result preserves the global image input");
    GetComplete(window, Click(window, "Wall", "SetEvaluation", {{"lower", 7.}, {"upper", 9.}, {"histogramRange", QJsonArray{0,24}}}), "Succeeded");
    historicalPage->Observe();Check(historicalPage->GetObservedState()["viewedResult"]!=historical && historicalPage->GetObservedState()["viewedIsActive"].toBool(),"successful history evaluation selects its new result revision");
    for (const bool visible : {false, true}) GetComplete(window, Click(window, "Wall", "SetDisplay", {{"mode", "Tolerance"}, {"range", QJsonArray{0,24}}, {"isVisible", visible}}), "Succeeded");
    GetComplete(window, Click(window, "Wall", "SelectSample", {{"sampleIndex", "0"}}), "Succeeded");
    auto* wall = window.GetModule("Wall"); wall->Observe();
    Check(FindNode(wall->GetSceneTree(), "wall-result:" + wall->GetObservedState()["result"].toString()) != nullptr,
        "wall scene contains the current visible result");
    Check(!FindNode(wall->GetSceneTree(), "published-graph") && FindNode(wall->GetCatalogTree(), "published-graph"),
        "wall scene objects exclude the independent published-result catalog");
    window.GetWorkflow().onNavigate("Wall", "SetDisplay", {}); QCoreApplication::processEvents(); GrabWindow(window).save("wall-manual-ui.png");
    GetComplete(window, Click(window, "Wall", "Clear"), "Succeeded");
    wall->Observe(); Check(wall->GetObservedState()["activeResult"].toString().isEmpty() && !wall->GetObservedState()["viewedIsActive"].toBool(), "wall clear removes activation while retained historical results remain readable");
}
void CheckFeatureSwitchDuringSegmentation(TestWindow& window, const QString& directory)
{
    if (!GetEnabled(window, "Part")) return;
    constexpr int n = 96;
    std::vector<float> data(n*n*n, 0.f);
    for (int z=12; z<84; ++z) for (int y=12; y<84; ++y) for (int x=12; x<84; ++x)
        if (x < 42 || x > 54) data[x+n*(y+n*z)] = 100.f;
    const auto path = directory + "/switch-during-part.raw";
    QFile file(path); Check(file.open(QIODevice::WriteOnly), "switch regression fixture opens");
    Check(file.write(reinterpret_cast<const char*>(data.data()), static_cast<qint64>(data.size()*sizeof(float))) == static_cast<qint64>(data.size()*sizeof(float)), "switch regression fixture writes"); file.close();
    GetComplete(window, Send(window, "Data", "Load", {{"filePath", path}, {"datasetId", "feature-switch-regression"},
        {"dimensions", QJsonArray{n,n,n}}, {"spacingLPS", QJsonArray{1,1,1}}, {"originLPS", QJsonArray{0,0,0}}, {"sourceDigest", ""},
        {"valueType", "Float32"}}), "Succeeded");
    QStringList pages;
    for(const auto* id:{"Data","View","Rotation","Artifact","Surface","Roi","Crop","Part","Alignment","Wall","Gap"})
        if(GetEnabled(window,id))pages.append(QString::fromLatin1(id));
    Check(!pages.isEmpty(),"feature switching has at least one enabled module page");
    auto* part = window.GetModule("Part"); auto* form = part->GetParameterEditor("Start");
    const auto threshold = form->GetField("threshold");
    for (int round = 0; round < 3; ++round) {
        const auto id = Click(window, "Part", "Start", {{"threshold", 50.}, {"minPartVoxels", "1"}});
        Check(!window.GetRecords().GetRecord(id)["isTerminal"].toBool(), "feature switching begins while segmentation is pending");
        int switches = 0;
        int switchIndex = 0;
        const auto change = [&] {
            NavigateToModule(window,pages[switchIndex++ % pages.size()]);
            ++switches;
        };
        for (int i = 0; i < pages.size()+1; ++i) change();
        QTimer switching; switching.setInterval(1); QObject::connect(&switching, &QTimer::timeout, &window, [&] {
            if (window.GetRecords().GetRecord(id)["isTerminal"].toBool()) switching.stop();
            else { (void)NavigateToModule(window,pages[switchIndex++ % pages.size()],true); ++switches; }
        }); switching.start();
        GetComplete(window, id, "Succeeded"); switching.stop();
        window.GetWorkflow().onNavigate("Part", "Start", {}); part->Observe();
        Check(switches >= pages.size() && form == part->GetParameterEditor("Start") && threshold == form->GetField("threshold"),
            "pending segmentation survives all module pages and preserves parameter widgets");
        Check(!part->GetObservedState()["isBusy"].toBool() && part->GetObservedState()["hasCurrentParts"].toBool(),
            "returning to Part displays the completed result exactly once");
    }
    CheckFourViewGeometry(window);
    QCoreApplication::processEvents(); GrabWindow(window).save("four-view-part-ui.png");
    if (GetEnabled(window, "Artifact")) {
        window.GetWorkflow().onNavigate("Artifact", "Ring", {}); QCoreApplication::processEvents(); GrabWindow(window).save("artifact-buttons-ui.png");
    }
}
void CheckReadTaskStop()
{
    TestWindow closing;closing.SetViewsVisible(false);closing.show();
    Check(Wait([&]{return closing.GetIsReady() || !closing.GetFailure().isEmpty();},5000)
        && closing.GetIsReady(),"read Stop fixture initializes its actual Host session");
    auto* data=closing.GetModule("Data");
    std::promise<void> started,resume;auto release=resume.get_future().share();
    const auto id=closing.GetRecords().StartRecord("Data","ReadRoi",{},{});
    data->StartReadTask(id,"Observed",[&started,release](const ReadTaskContext& context) {
        started.set_value();release.wait();context.checkpoint();return QJsonObject{};
    });
    const bool reached=started.get_future().wait_for(std::chrono::seconds(5))==std::future_status::ready;
    try { if(reached)CheckReportStop(closing); }
    catch(...) { resume.set_value(); throw; }
    const bool stopped=closing.StopSession();
    const bool pending=!closing.GetRecords().GetRecord(id)["isTerminal"].toBool();
    resume.set_value();
    const bool drained=Wait([&]{return closing.StopSession();},5000);
    QCoreApplication::processEvents();
    const auto record=closing.GetRecords().GetRecord(id);
    Check(reached && !stopped && pending && drained && !data->property("readTasksBusy").toBool(),
        "Stop remains retryable until the read worker and owner completion have drained");
    Check(record["status"]=="Cancelled" && record["completeCount"].toInt()==1,
        "Stop delivers the read cancellation once instead of a Stopped record followed by late completion");

    TestWindow expiring;expiring.SetViewsVisible(false);expiring.show();
    Check(Wait([&]{return expiring.GetIsReady() || !expiring.GetFailure().isEmpty();},5000)
        && expiring.GetIsReady(),"deadline Stop fixture initializes its actual Host session");
    auto* expiringData=expiring.GetModule("Data");QTemporaryDir directory;
    const auto path=directory.filePath("deadline.raw");const QByteArray original("deadline preserves old target");
    QFile file(path);Check(directory.isValid() && file.open(QIODevice::WriteOnly) && file.write(original)==original.size(),
        "deadline fixture starts with an existing output");file.close();
    const auto entries=QDir(directory.path()).entryList(QDir::Files|QDir::Hidden|QDir::System);
    const auto ticks=std::make_shared<std::atomic<int>>(0);ReadTaskConfig config;
    // 一毫秒只表示可控时钟的一个推进单位，不是实际执行的性能门限。
    config.timeout=std::chrono::milliseconds(1);
    config.getNow=[ticks]{return std::chrono::steady_clock::time_point{}+std::chrono::milliseconds(ticks->load());};
    std::promise<ReadTaskContext> entered;std::promise<void> finish;auto resumeExpired=finish.get_future().share();
    const auto expiredId=expiring.GetRecords().StartRecord("Data","ReadRoi",{},{});
    expiringData->StartReadTask(expiredId,"Observed",[&](const ReadTaskContext& context) {
        QSaveFile output(path);if(!output.open(QIODevice::WriteOnly) || output.write("candidate",9)!=9)throw std::runtime_error("deadline output fixture failed");
        entered.set_value(context);resumeExpired.wait();context.checkpoint();
        context.commit([&]{if(!output.commit())throw std::runtime_error("deadline fixture commit failed");});return QJsonObject{};
    },{},config);
    auto enteredFuture=entered.get_future();const bool enteredInTime=enteredFuture.wait_for(std::chrono::seconds(5))==std::future_status::ready;
    bool deadlineReached=false;
    if(enteredInTime) {const auto control=enteredFuture.get();ticks->store(1);deadlineReached=control.getCancelled();}
    const bool premature=expiring.StopSession();
    const bool stillPending=!expiring.GetRecords().GetRecord(expiredId)["isTerminal"].toBool();
    finish.set_value();const bool drainedExpired=Wait([&]{return expiring.StopSession();},5000);
    QCoreApplication::processEvents();const auto expiredRecord=expiring.GetRecords().GetRecord(expiredId);
    Check(enteredInTime && deadlineReached && !premature && stillPending && drainedExpired,
        "an expired read keeps Stop retryable until its worker and owner terminal have drained");
    Check(expiredRecord["status"]=="Failed" && expiredRecord["completeCount"].toInt()==1
        && expiredRecord["result"].toObject()["failureReason"]=="DeadlineExceeded",
        "the frozen task deadline completes once with an explicit failure reason");
    Check(file.open(QIODevice::ReadOnly) && file.readAll()==original,"deadline expiry preserves the previous output");file.close();
    const auto deadlineFiles=QDir(directory.path()).entryList(QDir::Files|QDir::Hidden|QDir::System);
    Check(deadlineFiles.size()==entries.size() && std::equal(deadlineFiles.cbegin(),deadlineFiles.cend(),entries.cbegin()),
        "deadline Stop cleans its unpublished temporary output");
}
#if defined(MANUAL_ROI)
void CheckRoiReadTasks(TestWindow& window,DataRevisionRef roi,DataRevisionRef source,const QJsonObject& expected)
{
    class ReadFixture final : public HostFeature {
    public:
        ReferenceDataSource reader;
        std::string_view GetFeatureId() const noexcept override {return "roi-read-task-regression";}
        bool AttachHost(const HostFeatureContext& context) override {return reader.AttachHost(context);}
        bool DetachHost() override {return reader.DetachHost();}
        bool OnHostTick() override {return false;}
    };
    QTemporaryDir directory;Check(directory.isValid(),"ROI read output fixture exists");
    const auto path=directory.filePath("mask.raw");const QByteArray original("preserved ROI output");
    QFile file(path);Check(file.open(QIODevice::WriteOnly) && file.write(original)==original.size(),"ROI read fixture preserves an existing target");file.close();
    const auto fixture=std::make_shared<ReadFixture>();
    Check(window.GetSession()->AttachFeature(fixture),"ROI read fixture obtains the actual trusted data port on the owner thread");
    const auto work=fixture->reader.CreateRoiReadTask(roi,source,path);
    const auto failedWork=fixture->reader.CreateRoiReadTask(roi,source,path+"/mask.raw");
    Check(window.GetSession()->DetachFeature(*fixture),"ROI read work is frozen before its adapter detaches");
    auto* data=window.GetModule("Data");
    std::promise<void> reading,resume;auto release=resume.get_future().share();bool offOwner=false,heartbeat=false;
    const auto owner=QThread::currentThread();
    const auto cancelled=window.GetRecords().StartRecord("Data","ReadRoi",{},{});
    data->StartReadTask(cancelled,"Observed",[&](const ReadTaskContext& context) {
        offOwner=QThread::currentThread()!=owner;bool paused=false;auto controlled=context;
        // 在实际掩码行检查中暂停，取消原因经外层检查点回到协调器。
        controlled.getCancelled=[&] {if(!paused){paused=true;reading.set_value();release.wait();}return context.getCancelled();};
        return work(controlled);
    });
    const bool reached=reading.get_future().wait_for(std::chrono::seconds(5))==std::future_status::ready;
    QTimer::singleShot(0,&window,[&]{heartbeat=true;});
    const bool responsive=Wait([&]{return heartbeat;},5000);
    const auto accepted=data->CancelReadTasks();resume.set_value();
    GetComplete(window,cancelled,"Cancelled",5000);
    Check(reached && responsive && offOwner && accepted==1,"ROI mask cancellation is cooperative while the owner event loop stays responsive");
    Check(file.open(QIODevice::ReadOnly) && file.readAll()==original,"cancelled ROI mask read leaves the existing output intact");file.close();
    std::promise<void> committing,finish;auto finishCommit=finish.get_future().share();bool ownerComplete=false;
    const auto commitTicks=std::make_shared<std::atomic<int>>(0);ReadTaskConfig commitConfig;
    commitConfig.timeout=std::chrono::milliseconds(1);
    commitConfig.getNow=[commitTicks]{return std::chrono::steady_clock::time_point{}+std::chrono::milliseconds(commitTicks->load());};
    const auto committed=window.GetRecords().StartRecord("Data","ReadRoi",{},{});
    data->StartReadTask(committed,"Observed",[&](const ReadTaskContext& context) {
        auto controlled=context;
        controlled.commit=[&](const std::function<void()>& publish) {
            context.commit([&]{committing.set_value();finishCommit.wait();publish();});
        };
        return work(controlled);
    },[&]{ownerComplete=QThread::currentThread()==owner;},commitConfig);
    const bool began=committing.get_future().wait_for(std::chrono::seconds(5))==std::future_status::ready;
    commitTicks->store(1);const auto late=data->CancelReadTasks();finish.set_value();
    const auto result=GetComplete(window,committed,"Observed",5000)["result"].toObject();
    Check(began && late==0 && ownerComplete && result==expected,"frozen ROI read preserves exact results and ignores late cancellation or expiry after commit begins");
    const QByteArray allSelected(static_cast<int>(expected["gridCount"].toString().toULongLong()),char(1));
    Check(file.open(QIODevice::ReadOnly) && file.readAll()==allSelected,"whole-source threshold exports exactly one selected byte per source voxel");file.close();
    const auto failed=window.GetRecords().StartRecord("Data","ReadRoi",{},{});
    data->StartReadTask(failed,"Observed",failedWork);
    GetComplete(window,failed,"Failed",5000);
    Check(file.open(QIODevice::ReadOnly) && file.readAll()==allSelected,"ROI output failure does not replace the prior complete mask");file.close();

    const auto deadlineTicks=std::make_shared<std::atomic<int>>(0);ReadTaskConfig deadlineConfig;
    deadlineConfig.timeout=std::chrono::milliseconds(1);
    deadlineConfig.getNow=[deadlineTicks]{return std::chrono::steady_clock::time_point{}+std::chrono::milliseconds(deadlineTicks->load());};
    std::promise<void> atRow,continueRow;auto rowRelease=continueRow.get_future().share();
    const auto expired=window.GetRecords().StartRecord("Data","ReadRoi",{},{});
    data->StartReadTask(expired,"Observed",[&](const ReadTaskContext& context) {
        auto controlled=context;bool paused=false;
        controlled.getCancelled=[&] {if(!paused){paused=true;atRow.set_value();rowRelease.wait();}return context.getCancelled();};
        return work(controlled);
    },{},deadlineConfig);
    const bool reachedRow=atRow.get_future().wait_for(std::chrono::seconds(5))==std::future_status::ready;
    deadlineTicks->store(1);continueRow.set_value();const auto expiry=GetComplete(window,expired,"Failed",5000);
    Check(reachedRow && expiry["result"].toObject()["failureReason"]=="DeadlineExceeded",
        "ROI row predicate observes the task's frozen absolute deadline");
    Check(file.open(QIODevice::ReadOnly) && file.readAll()==allSelected,"expired ROI read preserves its old output");file.close();

#ifdef Q_OS_WIN
    struct LockedTarget final {
        HANDLE value=INVALID_HANDLE_VALUE;
        ~LockedTarget(){if(value!=INVALID_HANDLE_VALUE)CloseHandle(value);}
    } locked;
    locked.value=CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()),GENERIC_READ,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    Check(locked.value!=INVALID_HANDLE_VALUE,"Windows replacement fixture denies delete sharing on the existing target");
    const auto existingFiles=QDir(directory.path()).entryList(QDir::Files|QDir::Hidden|QDir::System);bool reachedCommit=false;
    const auto replaceFailed=window.GetRecords().StartRecord("Data","ReadRoi",{},{});
    data->StartReadTask(replaceFailed,"Observed",[&](const ReadTaskContext& context) {
        auto controlled=context;
        controlled.commit=[&](const std::function<void()>& publish) {context.commit([&]{reachedCommit=true;publish();});};
        return work(controlled);
    });
    const auto replacement=GetComplete(window,replaceFailed,"Failed",5000);
    Check(reachedCommit && replacement["completeCount"].toInt()==1
        && replacement["result"].toObject()["message"].toString().contains("提交失败"),
        "Windows denies final ROI replacement only after the complete temporary mask reaches commit");
    Check(file.open(QIODevice::ReadOnly) && file.readAll()==allSelected,"failed final ROI replacement preserves exact old bytes");file.close();
    const auto remainingFiles=QDir(directory.path()).entryList(QDir::Files|QDir::Hidden|QDir::System);
    Check(remainingFiles.size()==existingFiles.size() && std::equal(remainingFiles.cbegin(),remainingFiles.cend(),existingFiles.cbegin()),
        "failed final ROI replacement removes its temporary file");
#endif
}
#endif
void CheckSharedRoi(TestWindow& window)
{
#if defined(MANUAL_ROI)
    {
        // 可控观察状态覆盖输入切换窗口；请求必须重新检查，不能沿用先前启用的按钮。
        TestWorkflow workflow;TestRecordWriter records;
        ModulePanel panel({window.GetModule("Roi")->GetContext().runtime,workflow,records},"Roi");
        int executions=0;bool inputReady=false,hasDraft=false;QJsonObject disabled;
        for(const auto* action:{"Begin","Edit","Union","Cancel"})panel.AttachAction(action,{},[&](auto id,const auto&){
            ++executions;panel.SetComplete(id,"Succeeded");
        });
        panel.onObserve=[&]{panel.SetState({{"isInputReady",inputReady},{"hasDraft",hasDraft},{"disabled",disabled}});};
        for(int phase=0;phase<4;++phase) {
            inputReady=phase==1;hasDraft=phase==3;
            disabled=inputReady?QJsonObject{}:QJsonObject{{"Begin","输入切换"},{"Edit","输入切换"},{"Union","输入切换"}};
            if(hasDraft)disabled.remove("Union");
            panel.Observe();
            for(const auto* action:{"Begin","Edit","Union","Cancel"}) {
                const bool ready=inputReady || QString(action)=="Cancel" || (hasDraft && QString(action)=="Union");
                auto* button=panel.findChild<QPushButton*>(QString("action_")+action);
                Check(button && button->isEnabled()==ready && (ready || !button->toolTip().isEmpty()),
                    "ROI draft entry controls follow reference input readiness and preserve cancellation");
                const auto id=panel.SendAction(action,{});const auto record=records.GetRecord(id);
                Check(record["status"].toString()==(ready?"Succeeded":"Rejected") && record["completeCount"].toInt()==1,
                    "ROI readiness admission rejects stale input and completes exactly once");
            }
        }
        Check(executions==8,"ROI readiness blocks stale draft entry and preserves settled or existing-draft operations");
    }
    const auto source=window.GetSession()->GetImageDescriptor()->dataRevision;
    GetComplete(window,Send(window,"Roi","Begin",{{"name","共享区域"}}),"Succeeded");
    const auto record=GetComplete(window,Send(window,"Roi","Commit"),"Succeeded");
    const auto ref=GetRef(record["result"].toObject()["roi"]);
    const auto defaultImage=window.GetSession()->GetImageDescriptor();
    const auto region=window.GetSession()->GetRoiDescriptor(ref);
    Check(defaultImage && region && region->definition.nodes.size()==1,
        "default region preserves a single source-relative primitive");
    const auto& box=region->definition.nodes.front().primitive.localToSource;
    for(int row=0;row<3;++row) {
        double center=defaultImage->origin[row];
        for(int axis=0;axis<3;++axis) {
            const auto expected=defaultImage->direction[row*3+axis]*defaultImage->spacing[axis]
                *(defaultImage->extent[2*axis+1]-defaultImage->extent[2*axis]+1)*0.25;
            Check(std::abs(box[row*4+axis]-expected)<=1e-10,
                "default region affine axes follow half the physical source domain");
            center+=defaultImage->direction[row*3+axis]*defaultImage->spacing[axis]
                *(defaultImage->extent[2*axis]+defaultImage->extent[2*axis+1])*0.5;
        }
        Check(std::abs(box[row*4+3]-center)<=1e-10,
            "default region remains centered in the source coordinate frame");
    }
    Check(window.GetSession()->GetImageDescriptor()->dataRevision==source,"saving a region preserves the business input");
    // 不同工具形状切换后直接保存运算候选，不能把适用字段变化当作几何编辑。
    {
    const std::array<double,3> center{box[3],box[7],box[11]};
    const auto radius=1.2*std::sqrt(box[0]*box[0]+box[4]*box[4]+box[8]*box[8]);
    GetComplete(window,Click(window,"Roi","Begin",{{"name","运算另一形状"},{"shape","Sphere"},{"centerMM",GetValues(center)},{"radius",radius}}),"Succeeded");
    const auto other=GetComplete(window,Click(window,"Roi","Commit"),"Succeeded").value("result").toObject().value("roi");
    GetComplete(window,Click(window,"Roi","Union",{{"roi",GetRefText(ref)},{"operands",QJsonArray{other}},{"outputMode","CreateNew"}}),"PreviewReady");
    const auto combined=GetComplete(window,Click(window,"Roi","Commit"),"Succeeded").value("result").toObject().value("roi");
    const auto combinedRoi=window.GetSession()->GetRoiDescriptor(GetRef(combined));
    Check(combinedRoi && combinedRoi->definition.nodes.back().kind==RoiNodeKind::Union,
        "direct business save preserves the cross-shape Boolean candidate instead of its primitive input");
    if(combinedRoi && combinedRoi->metadata.name!=region->metadata.name)
        std::cerr<<"Boolean metadata mismatch: expected="<<region->metadata.name<<" actual="<<combinedRoi->metadata.name<<std::endl;
    Check(combinedRoi && combinedRoi->metadata.name==region->metadata.name,
        "Boolean save inherits the selected input name instead of the previously edited region");
    GetComplete(window,Send(window,"Roi","Remove",{{"roi",combined}}),"Succeeded");
    GetComplete(window,Send(window,"Roi","Remove",{{"roi",other}}),"Succeeded");
    }
    // 各分量操作的表单会剔除其他操作字段；必须经过真按钮验证请求仍可接纳。
    for(const auto& action:QStringList{"RemoveSmall","KeepLargest","KeepSelected","Split","FillHoles","Threshold","Grow"}) {
        QJsonObject parameters{{"roi",GetRefText(ref)},{"outputMode","CreateNew"}};
        if(action=="KeepSelected")parameters["componentLabels"]=QJsonArray{"1"};
        if(action=="Threshold" || action=="Grow")parameters["grayRange"]=GetValues(defaultImage->scalarRange);
        if(action=="Grow")parameters["seedsMM"]=QJsonArray{QJsonValue(QJsonArray{box[3],box[7],box[11]})};
        const auto preview=GetComplete(window,Click(window,"Roi",action,parameters),"PreviewReady");
        Check(preview["result"].toObject()["error"].toInt(-1)==0
            &&preview["result"].toObject()["outputCount"].toInt()==1,
            "ROI form submits only its applicable fields and preserves the selected component");
        GetComplete(window,Click(window,"Roi","Cancel"),"Succeeded");
    }
    Check(GetSelectedRoi(*window.GetSession(),GetRefText(ref),source)==ref,"selection freezes the exact saved region revision");
    for(const auto& use:std::vector<std::array<QString,3>>{{"Surface","GlobalAutomatic","analysisRoi"},
        {"Artifact","Diffusion","processingRoi"},{"Part","Paint","editRoi"},{"Alignment","SaveRecipe","inputRoi"}}) {
        if(!GetEnabled(window,use[0]))continue;
        auto* page=window.GetModule(use[0]);page->Observe();
        if(auto* form=page->GetParameterEditor(use[1]))if(auto* field=form->GetField(use[2])) {
            const auto* choices=field->findChild<QComboBox*>("value");
            Check(choices && choices->findData(GetRefText(ref))>=0,"saved ROI is selectable in the consumer form");
        }
    }
    auto* surface=window.GetModule("Surface");
    const auto createRegion=[&] {
        surface->Observe();
        auto* button=surface->GetParameterEditor("GlobalAutomatic")->GetField("analysisRoi")->findChild<QPushButton*>("createRegion");
        Check(button!=nullptr,"business range exposes the shared region editor");button->click();
    };
    if(GetEnabled(window,"Surface")) {
    createRegion();
    GetComplete(window,Send(window,"Roi","Begin",{{"name","业务内新区域"}}),"Succeeded");
    const auto created=GetComplete(window,Send(window,"Roi","Commit"),"Succeeded").value("result").toObject().value("roi");
    if(surface->GetActionParameters("GlobalAutomatic")["analysisRoi"]!=created || !window.GetWorkflow().roiConsumer.isEmpty())
        std::cerr<<GetJsonText(QJsonObject{{"expectedRoi",created},
            {"actualRoi",surface->GetActionParameters("GlobalAutomatic")["analysisRoi"]},
            {"consumer",window.GetWorkflow().roiConsumer}}).toStdString();
    Check(surface->GetActionParameters("GlobalAutomatic")["analysisRoi"]==created
        && window.GetWorkflow().roiConsumer.isEmpty(),"saving a new region returns its exact revision to the requesting business");
    surface->SetParameterPatch("GlobalAutomatic",{{"analysisRoi",""}});
    createRegion();
    GetComplete(window,Send(window,"Roi","Begin"),"Succeeded");
    window.GetModule("Roi")->onStop();
    Check(window.GetWorkflow().roiConsumer.isEmpty(),"stopping the shared editor clears the old return destination");
    }
#if defined(MANUAL_CROP)
    window.SetViewsVisible(true);window.GetWorkflow().onNavigate("Crop","PrepareRoi",{});
    auto* crop=window.GetModule("Crop");
    const auto framesReady=[&]{crop->Observe();const auto state=crop->GetObservedState();return state["framesReady"].toBool() && !state["isBusy"].toBool() && state["appliedHead"]==state["renderedHead"];};
    GetComplete(window,Send(window,"Crop","PrepareRoi",{{"inputRoi",GetRefText(ref)}}),"ParametersCopied");
    Check(Wait(framesReady),"formal ROI confirmation waits for actual crop frames");
    GetComplete(window,Send(window,"Crop","FinishEditing"),"PreviewConfirmed");
    Check(window.GetSession()->GetImageDescriptor()->dataRevision==source,"preparing a saved ROI for crop preserves the source input");
    crop->SetParameterPatch("BuildResult",{{"inputRoi",""}});
    const auto document=crop->GetObservedState().value("documentId");
    const auto root=crop->GetObservedState().value("appliedHead");
    GetComplete(window,Send(window,"Crop","AppendExact",{{"matrix",GetValues(window.GetSession()->GetRoiDescriptor(ref)->definition.nodes.front().primitive.localToSource)}}),"Succeeded");
    Check(Wait(framesReady),"interactive history is presented before switching to a formal ROI");
    const auto historyOperations=crop->GetObservedState().value("operationCount");
    const auto historyNodes=crop->GetObservedState().value("nodes");
    Check(crop->GetObservedState()["appliedHead"]!=root,"history fixture selects a non-root crop node");
    GetComplete(window,Send(window,"Crop","PrepareRoi",{{"inputRoi",GetRefText(ref)}}),"ParametersCopied");
    // 首次确认已结束交互工具；再次选择正式 ROI 后，确认入口仍应受待呈现帧约束。
    const auto originalOpacity=window.GetSession()->GetRenderViewState({"primary-3d"})->material.opacity;
    window.SetViewsVisible(false);
    GetComplete(window,Send(window,"View","Set",{{"viewId","primary-3d"},{"opacity",originalOpacity>0.5?originalOpacity-0.125:originalOpacity+0.125}}),"Succeeded");
    window.GetWorkflow().onNavigate("Crop","PrepareRoi",{});window.SetViewsVisible(false);
    auto* roiConfirmation=crop->findChild<QPushButton*>("businessPrimary");
    const bool inactivePending=Wait([&]{const auto state=crop->GetObservedState();return !state["isActive"].toBool()
        && !state["framesReady"].toBool() && roiConfirmation->isVisible()
        && roiConfirmation->property("businessAction")=="FinishEditing";},2000);
    if(!inactivePending)DumpCropConfirmation(crop);
    Check(inactivePending,"formal ROI exposes a visible confirmation primary while inactive with real view work pending");
    const auto inactiveState=crop->GetObservedState();
    CheckCropPendingConfirmation(crop,inactiveState);
    bool brokenPrimaryRejected=false;
    {
        struct RestoreEnabled {QPushButton* button;bool enabled;~RestoreEnabled(){button->setEnabled(enabled);}} restore{roiConfirmation,roiConfirmation->isEnabled()};
        roiConfirmation->setEnabled(true);
        try {CheckCropPendingConfirmation(crop,inactiveState);}
        catch(const std::runtime_error& error){brokenPrimaryRejected=std::string(error.what())=="unfinished crop presentation disables the visible confirmation primary with a reason";}
    }
    Check(brokenPrimaryRejected,"pending confirmation checks reject an enabled visible ROI primary even when crop is inactive");
    window.SetViewsVisible(true);
    Check(Wait([&]{return GetCropFramesReady(crop->GetObservedState()) && roiConfirmation->isEnabled();},2000),
        "render notifications restore the inactive ROI confirmation primary without active refresh");
    GetComplete(window,Send(window,"View","Set",{{"viewId","primary-3d"},{"opacity",originalOpacity}}),"Succeeded");
    window.GetWorkflow().onNavigate("Crop","PrepareRoi",{});
    Check(Wait(framesReady),"formal ROI root selection reaches the displayed preview");
    Check(crop->GetObservedState()["documentId"]==document && crop->GetObservedState()["operationCount"]==historyOperations && crop->GetObservedState()["nodes"]==historyNodes
        && crop->GetObservedState()["appliedHead"]==root,"formal ROI selection preserves the document and history while selecting the build root");
    GetComplete(window,Send(window,"Crop","FinishEditing"),"PreviewConfirmed");
    const auto scope=crop->getGrayScope();
    Check(scope.roi==ref && !scope.filter,"formal ROI statistics use the region without intersecting old crop history");
    crop->SetParameterPatch("BuildResult",{{"inputRoi",""}});
    GetComplete(window,Send(window,"Crop","CloseDocument"),"Succeeded");
    window.SetViewsVisible(false);
#endif
    const auto selectableBeforeArchive=GetRoiChoices(*window.GetSession(),source).size();
    const auto catalogBeforeArchive=GetRoiChoices(*window.GetSession(),source,true).size();
    GetComplete(window,Send(window,"Roi","SetMetadata",{{"roi",GetRefText(ref)},{"isArchived",true}}),"Succeeded");
    Check(GetRoiChoices(*window.GetSession(),source).size()+1==selectableBeforeArchive
        && GetRoiChoices(*window.GetSession(),source,true).size()==catalogBeforeArchive,"archived regions remain manageable and leave consumer choices");
    bool rejected=false;try{(void)GetSelectedRoi(*window.GetSession(),GetRefText(ref),source);}catch(const std::invalid_argument&){rejected=true;}
    Check(rejected,"an archived region cannot silently run as a selected analysis range");
    GetComplete(window,Send(window,"Roi","SetMetadata",{{"roi",GetRefText(ref)},{"isArchived",false}}),"Succeeded");
    auto other=source;++other.generation;rejected=false;
    try{(void)GetSelectedRoi(*window.GetSession(),GetRefText(ref),other);}catch(const std::invalid_argument&){rejected=true;}
    Check(rejected,"a saved ROI from another source revision is explicitly rejected");
    window.GetModule("Roi")->Observe();
    Check(FindNode(window.GetModule("Roi")->GetCatalogTree(),"roi:"+GetRefText(ref))!=nullptr,"region management exposes the saved catalog object");
    const auto image=window.GetSession()->GetImageDescriptor();std::array<double,3> center=image->origin;
    for(int row=0;row<3;++row)for(int axis=0;axis<3;++axis)
        center[row]+=image->direction[row*3+axis]*image->spacing[axis]*(image->extent[axis*2]+image->extent[axis*2+1])*.5;
    for(const auto* shape:{"Sphere","Cylinder"}) {
        GetComplete(window,Send(window,"Roi","Begin",{{"shape",shape},{"centerMM",GetValues(center)},
            {"radius",2.0},{"height",4.0}}),"Succeeded");
        auto* roiPanel=window.GetModule("Roi");roiPanel->SetParameterPatch("SetDraft",{{"radius",3.0},{"group","曲面测试"}});roiPanel->Observe();
        Check(roiPanel->GetObservedState()["draftParametersChanged"].toBool(),"curve geometry and metadata edits require applying the draft before save");
        GetComplete(window,Send(window,"Roi","SetDraft"),"Succeeded");roiPanel->Observe();
        Check(!roiPanel->GetObservedState()["draftParametersChanged"].toBool(),"applying curve geometry and metadata clears the dirty draft state");
        const auto curve=GetComplete(window,Send(window,"Roi","Commit"),"Succeeded").value("result").toObject().value("roi");
        const auto descriptor=window.GetSession()->GetRoiDescriptor(GetRef(curve));
        Check(descriptor && descriptor->definition.nodes.front().primitive.origin==center
            && descriptor->definition.nodes.front().primitive.radius==3.0 && descriptor->metadata.group=="曲面测试","curve editor fields save the intended source-space geometry");
    }
    std::array<double,3> voxelCenter=image->origin;
    for(int row=0;row<3;++row)for(int axis=0;axis<3;++axis)
        voxelCenter[row]+=image->direction[row*3+axis]*image->spacing[axis]*((image->extent[axis*2]+image->extent[axis*2+1])/2);
    const double angle=2*std::acos(-1.)/180.,half=.3;
    const std::array<double,16> rotated{half*std::cos(angle),-half*std::sin(angle),0,voxelCenter[0],
        half*std::sin(angle),half*std::cos(angle),0,voxelCenter[1],0,0,half,voxelCenter[2],0,0,0,1};
    for(const bool apply:{false,true}){
        GetComplete(window,Send(window,"Roi","Begin",{{"name","旋转盒候选"},{"shape","Box"},{"boxToSource",GetValues(rotated)}}),"Succeeded");
        auto* roiPanel=window.GetModule("Roi");roiPanel->Observe();
        Check(!roiPanel->GetObservedState()["draftParametersChanged"].toBool(),"an untouched rotated box is not an edited parameter draft");
        GetComplete(window,Send(window,"Roi","Dilate",{{"radius",2.0},{"radiusUnit","Voxels"}}),"PreviewReady");
        if(apply)GetComplete(window,Send(window,"Roi","ApplyOperation"),"Succeeded");
        const auto candidate=roiPanel->getGrayScope().key;
        auto* name=roiPanel->GetParameterEditor("SetDraft")->GetField("name")->findChild<QLineEdit*>("value");
        Check(name!=nullptr,"ROI metadata field is available");name->setText("仅改名称的旋转结果");
        Check(roiPanel->getGrayScope().key==candidate,"metadata editing preserves the operation candidate version");
        const auto saved=GetComplete(window,Send(window,"Roi","Commit"),"Succeeded").value("result").toObject().value("roi");
        const auto descriptor=window.GetSession()->GetRoiDescriptor(GetRef(saved));
        Check(descriptor && descriptor->definition.nodes.front().primitive.shape==RoiShape::VoxelSet
            && descriptor->metadata.name=="仅改名称的旋转结果","saving an unchanged rotated tool preserves the computed region before and after applying");
    }
    if(GetEnabled(window,"Surface")) {
    surface->SetParameterPatch("GlobalAutomatic",{{"analysisRoi",""}});createRegion();
    GetComplete(window,Send(window,"Roi","Begin",{{"name","异步业务回填"},{"shape","Box"},{"boxToSource",GetValues(rotated)}}),"Succeeded");
    const auto operation=Send(window,"Roi","Dilate",{{"radius",2.0},{"radiusUnit","Voxels"}});
    const auto pending=Send(window,"Roi","Commit");
    Check(!window.GetRecords().GetRecord(pending)["isTerminal"].toBool(),"saving during the operation uses the pending completion path");
    const auto asynchronous=GetComplete(window,pending,"Succeeded").value("result").toObject().value("roi");
    GetComplete(window,operation,"PreviewReady");
    Check(surface->GetActionParameters("GlobalAutomatic")["analysisRoi"]==asynchronous
        && window.GetWorkflow().roiConsumer.isEmpty(),"pending ROI save returns its exact result to the requesting business once");
    }
    // 已保存的派生区域再次运算后直接提交，不能被残留的解析工具控件覆盖。
    GetComplete(window,Click(window,"Roi","Threshold",{{"roi",""},{"outputMode","CreateNew"},
        {"grayRange",GetValues(image->scalarRange)}}),"PreviewReady");
    const auto whole=GetComplete(window,Click(window,"Roi","Commit"),"Succeeded")["result"].toObject()["roi"];
    const auto readId=Send(window,"Data","ReadRoi",{{"roi",whole},{"maskPath",""}});
    Check(window.GetModule("Data")->property("readTasksBusy").toBool()
        && !window.GetRecords().GetRecord(readId)["isTerminal"].toBool(),"Data.ReadRoi returns to the owner before completing its full mask scan");
    const auto beforeClose=GetComplete(window,readId,"Observed")["result"].toObject();
    const auto readTimings=window.GetRecords().GetRecord(readId)["readTaskTimings"].toObject();
    for(const auto* phase:{"freezePreparationMs","workerQueueMs","workerExecutionMs","ownerReceiveMs"})
        Check(readTimings[phase].isDouble() && std::isfinite(readTimings[phase].toDouble()) && readTimings[phase].toDouble()>=0,
            "ROI read records a finite nonnegative duration for each measured phase");
    GetComplete(window,Click(window,"Roi","Close",{{"roi",whole},{"outputMode","CreateNew"},
        {"radius",1.0},{"radiusUnit","Voxels"}}),"PreviewReady");
    const auto closed=GetComplete(window,Click(window,"Roi","Commit"),"Succeeded")["result"].toObject()["roi"];
    const auto afterClose=GetComplete(window,Send(window,"Data","ReadRoi",{{"roi",closed},{"maskPath",""}}),"Observed")["result"].toObject();
    const auto closedDescriptor=window.GetSession()->GetRoiDescriptor(GetRef(closed));
    Check(closedDescriptor && closedDescriptor->definition.nodes.front().primitive.shape==RoiShape::VoxelSet
        && beforeClose["voxelCount"].toString().toULongLong()>0
        && beforeClose["voxelCount"]==beforeClose["gridCount"]
        && beforeClose["voxelCount"]==afterClose["voxelCount"]
        && beforeClose["binaryMaskSha256"]==afterClose["binaryMaskSha256"],
        "closing a saved full-source threshold preserves all members when committed through the real ROI buttons");
    CheckRoiReadTasks(window,GetRef(whole),image->dataRevision,beforeClose);
#endif
}
QJsonValue GetResolved(const QJsonValue& value, const QJsonObject& results)
{
    if (value.isString() && value.toString().startsWith("$")) {
        const auto path = value.toString().mid(1).split('.');
        QJsonValue current = results;
        for (const auto& key : path) current = current.isArray() ? current.toArray().at(key.toInt()) : current.toObject().value(key);
        if (current.isUndefined()) throw std::invalid_argument("用例结果引用不存在");
        return current;
    }
    if (value.isObject()) { QJsonObject result; const auto object = value.toObject(); for (auto it = object.begin(); it != object.end(); ++it) result[it.key()] = GetResolved(it.value(), results); return result; }
    if (value.isArray()) { QJsonArray result; for (const auto entry : value.toArray()) result.append(GetResolved(entry, results)); return result; }
    return value;
}
#if defined(MANUAL_ALIGNMENT)
QJsonObject BuildKnownTransformReference(const QJsonObject& parameters)
{
    // 真实网格上的已知变换回归；不冒充外部名义 CAD 或计量认证。
    const auto transform = GetArray<double, 16>(parameters["transform"]);
    for (int row = 0; row < 3; ++row) for (int column = 0; column < 3; ++column) {
        double dot = 0; for (int axis = 0; axis < 3; ++axis) dot += transform[row*4+axis]*transform[column*4+axis];
        Check(std::abs(dot-(row == column ? 1. : 0.)) < 1e-8, "known reference transform has an orthonormal rotation");
    }
    Check(std::abs(transform[12])+std::abs(transform[13])+std::abs(transform[14])+std::abs(transform[15]-1.) < 1e-8, "known reference transform is affine");
    const double determinant = transform[0]*(transform[5]*transform[10]-transform[6]*transform[9])-transform[1]*(transform[4]*transform[10]-transform[6]*transform[8])+transform[2]*(transform[4]*transform[9]-transform[5]*transform[8]);
    Check(std::abs(determinant-1.) < 1e-8, "known reference transform preserves handedness");
    QJsonArray points;
    for (const auto value : parameters["samples"].toArray()) {
        const auto sample = value.toObject();
        if (sample["flags"].toInt() == 0 && sample["validSupportRatio"].toDouble() > 0) points.append(sample);
    }
    Check(points.size() >= 3, "real measured mesh provides valid reference samples");
    const auto origin = GetArray<double, 3>(points[0].toObject()["sourcePoint"]);
    const auto delta = [&](int i) { const auto point = GetArray<double, 3>(points[i].toObject()["sourcePoint"]); return std::array<double, 3>{point[0]-origin[0], point[1]-origin[1], point[2]-origin[2]}; };
    const auto squared = [](const auto& point) { return point[0]*point[0]+point[1]*point[1]+point[2]*point[2]; };
    int second = 1, third = 2;
    for (int i = 1; i < points.size(); ++i) if (squared(delta(i)) > squared(delta(second))) second = i;
    const auto axis = delta(second);
    const auto area = [&](int i) { const auto point = delta(i); return squared(std::array<double, 3>{axis[1]*point[2]-axis[2]*point[1], axis[2]*point[0]-axis[0]*point[2], axis[0]*point[1]-axis[1]*point[0]}); };
    for (int i = 1; i < points.size(); ++i) if (area(i) > area(third)) third = i;
    Check(area(third) > 1e-8, "real reference samples are not collinear");
    auto reference = GetReferenceTemplate(AlignmentMethod::Rps);
    reference["evidenceKind"] = "real-ct-known-transform-regression";
    reference["provenance"] = GetText(parameters, "provenance") + "; known rigid transform generated from measured CT vertices; not nominal CAD metrology acceptance";
    reference["expectedTransform"] = GetValues(transform);
    auto recipe = reference["recipe"].toObject(); auto geometries = recipe["geometries"].toArray(), constraints = recipe["constraints"].toArray();
    for (const auto& selection : {std::make_pair(0, 0), std::make_pair(1, second), std::make_pair(2, third)}) {
        const auto sample = points[selection.second].toObject(); auto geometry = geometries[selection.first].toObject();
        auto region = geometry["region"].toObject(); region["vertexIds"] = QJsonArray{sample["vertexId"]}; geometry["region"] = region; geometries[selection.first] = geometry;
        const auto source = GetArray<double, 3>(sample["sourcePoint"]); QJsonArray target;
        for (int row = 0; row < 3; ++row) target.append(transform[row*4]*source[0]+transform[row*4+1]*source[1]+transform[row*4+2]*source[2]+transform[row*4+3]);
        for (int component = 0; component < 3; ++component) { auto constraint = constraints[selection.first*3+component].toObject(); constraint["nominalPoint"] = target; constraints[selection.first*3+component] = constraint; }
    }
    recipe["geometries"] = geometries; recipe["constraints"] = constraints; reference["recipe"] = recipe;
    return reference;
}
#endif
int SaveRendererAudit(TestWindow& window, const QString& path)
{
    const auto* endpoint = window.GetSession()->GetPrimaryEndpoint();
    Check(endpoint && endpoint->renderer, "primary renderer is available for display audit");
    auto* renderer = endpoint->renderer; QJsonArray actors;
    auto* collection = renderer->GetActors(); collection->InitTraversal();
    while (auto* actor = collection->GetNextActor()) {
        QJsonArray bounds, matrix, color;
        for (int i = 0; i < 6; ++i) bounds.append(actor->GetBounds()[i]);
        for (int row = 0; row < 4; ++row) for (int col = 0; col < 4; ++col) matrix.append(actor->GetMatrix()->GetElement(row, col));
        for (int i = 0; i < 3; ++i) color.append(actor->GetProperty()->GetColor()[i]);
        auto* data = actor->GetMapper() ? actor->GetMapper()->GetInput() : nullptr;
        actors.append(QJsonObject{{"type", actor->GetClassName()}, {"visible", actor->GetVisibility() != 0}, {"opacity", actor->GetProperty()->GetOpacity()},
            {"bounds", bounds}, {"matrix", matrix}, {"color", color}, {"points", data ? QString::number(data->GetNumberOfPoints()) : "0"}, {"cells", data ? QString::number(data->GetNumberOfCells()) : "0"}});
    }
    auto* camera = renderer->GetActiveCamera(); QJsonArray position, focus, clipping;
    for (int i = 0; i < 3; ++i) { position.append(camera->GetPosition()[i]); focus.append(camera->GetFocalPoint()[i]); }
    for (int i = 0; i < 2; ++i) clipping.append(camera->GetClippingRange()[i]);
    int orangePixels = 0;
    for (auto* widget : window.findChildren<QVTKOpenGLNativeWidget*>()) if (widget->renderWindow() == endpoint->renderWindow) {
        const auto pixels = widget->grab().toImage();
        for (int y = 0; y < pixels.height(); ++y) for (int x = 0; x < pixels.width(); ++x) {
            const auto color = pixels.pixelColor(x, y);
            if (color.red() > 100 && color.green() > 40 && color.green() < color.red()*.8 && color.blue() < color.green()*.6) ++orangePixels;
        }
    }
    ExportJson(path, {{"actors", actors}, {"cameraPosition", position}, {"cameraFocus", focus}, {"clipping", clipping},
        {"depthPeeling", renderer->GetUseDepthPeeling() != 0}, {"usedDepthPeeling", renderer->GetLastRenderingUsedDepthPeeling() != 0},
        {"multiSamples", endpoint->renderWindow->GetMultiSamples()}, {"alphaBitPlanes", endpoint->renderWindow->GetAlphaBitPlanes()},
        {"orangePixels", orangePixels}, {"hostDiagnostics", window.GetDiagnostics()}});
    return orangePixels;
}
QJsonObject CheckPartDisplay(TestWindow& window)
{
    auto* panel = window.GetModule("Part");
    Check(Wait([&] { panel->Observe();
        const auto error = panel->GetObservedState()["sourcePreviewError"].toString();
        if (!error.isEmpty()) throw std::runtime_error(error.toStdString());
        return panel->GetObservedState()["sourcePreviewReady"].toBool(); }),
        "source display switches through owner events before checking part preview");
    const auto catalog = panel->GetObservedState();
    const auto parts = catalog["parts"].toArray();
    const bool enabled = catalog["hasCurrentParts"].toBool() && catalog["isOverlayVisible"].toBool();
    // Visibility 的 UI 接收先于 owner scene delta，等待门铃消费后的正式场景状态。
    Check(Wait([&] {
        for (const auto& id : GetPartViews().viewIds) {
            const auto scene = window.GetSession()->GetSceneViewState({id});
            if (!scene) return false;
            const auto count = std::count_if(scene->displays.begin(), scene->displays.end(),
                [](const auto& display) { return display.featureId == "part-segmentation"; });
            if (count != (enabled ? 1 : 0)) return false;
        }
        return true;
    }), "owner scene delta settles part preview visibility in the current 3D view");
    vtkDataSet* sharedSurface = nullptr;
    QJsonArray views;
    for (const auto& id : GetPartViews().viewIds) {
        const auto* endpoint = window.GetSession()->GetRenderViewEndpoint(id);
        Check(endpoint && endpoint->renderer, "part display endpoint exists");
        const auto scene = window.GetSession()->GetSceneViewState({id});
        Check(scene.has_value(), "part display scene exists");
        int displayCount = 0;
        for (const auto& display : scene->displays) if (display.featureId == "part-segmentation") {
            ++displayCount;
            Check(GetRefText(display.data) == catalog["labelMap"].toString(), "view displays the current formal label revision");
        }
        Check(displayCount == (enabled ? 1 : 0), "segmentation display registration is synchronized in the current 3D view");
        const auto presentation = window.GetSession()->GetRenderViewState({id});
        Check(presentation.has_value(), "part preview has an applied source presentation");
        if (!enabled) { views.append(QJsonObject{{"view", QString::fromStdString(id)}, {"displayCount", displayCount},
            {"sourceOpacity", presentation->material.opacity}}); continue; }
        const bool isSlice = presentation->viewMode == HostRenderMode::SliceTopDown || presentation->viewMode == HostRenderMode::SliceFrontBack || presentation->viewMode == HostRenderMode::SliceLeftRight;
        const bool isVolume = presentation->viewMode == HostRenderMode::Volume || presentation->viewMode == HostRenderMode::CompositeVolume;
        vtkLookupTable* table = nullptr; vtkDataSet* input = nullptr;
        int matches = 0, volumes = 0;
        auto* props = endpoint->renderer->GetViewProps(); props->InitTraversal();
        while (auto* prop = props->GetNextProp()) {
            if (vtkVolume::SafeDownCast(prop)) ++volumes;
            vtkLookupTable* candidate = nullptr; vtkDataSet* data = nullptr;
            if (auto* slice = vtkImageSlice::SafeDownCast(prop)) {
                candidate = vtkLookupTable::SafeDownCast(slice->GetProperty()->GetLookupTable());
                data = slice->GetMapper()->GetInput();
            }
            if (auto* actor = vtkActor::SafeDownCast(prop)) {
                auto* mapper = vtkPolyDataMapper::SafeDownCast(actor->GetMapper());
                if (mapper && mapper->GetScalarVisibility()) {
                    candidate = vtkLookupTable::SafeDownCast(mapper->GetLookupTable()); data = mapper->GetInput();
                }
            }
            if (candidate && candidate->GetNumberOfTableValues() == parts.size() + 1) {
                ++matches; table = candidate; input = data;
            }
        }
        Check(matches == 1 && table && input, "view has exactly one current part preview with all labels");
        if (!isSlice) {
            const auto state = window.GetSession()->GetRenderViewState({id});
            Check(state && (isVolume ? state->material.opacity > 0 : state->material.opacity == 0),
                "only primary shell is hidden; native DVR opacity stays positive");
            Check(!sharedSurface || sharedSurface == input, "primary and volume previews share the exact same surface product");
            sharedSurface = input;
        }
        if (isVolume) Check(volumes > 0, "volume background remains a real volume renderer");
        QJsonArray colors;
        for (const auto& value : parts) {
            const auto part = value.toObject(); const auto label = GetId(part["labelId"]);
            Check(label > 0 && label < static_cast<std::uint64_t>(table->GetNumberOfTableValues()), "part label indexes the view lookup table");
            double actual[4]{}; table->GetTableValue(static_cast<vtkIdType>(label), actual);
            auto expected = GetArray<double, 4>(part["colorRGBA"]);
            expected[3] *= part["visible"].toBool() ? part["opacity"].toDouble() : 0;
            if (isSlice) expected[3] *= part["selected"].toBool() ? 0.8 : 0.18;
            if (scene->role == HostRenderViewRole::Composite3D) expected[3] *= part["selected"].toBool() ? 0.35 : 0;
            for (int c = 0; c < 4; ++c) if (std::abs(expected[c] - actual[c]) > 1.0/255.0)
                throw std::runtime_error("零件显示色、显隐或选中状态与目录不一致：" + id);
            colors.append(QJsonObject{{"label", QString::number(label)}, {"rgba", QJsonArray{actual[0],actual[1],actual[2],actual[3]}}});
        }
        views.append(QJsonObject{{"view", QString::fromStdString(id)}, {"displayCount", displayCount},
            {"sourceOpacity", presentation->material.opacity}, {"volumeCount", volumes}, {"points", QString::number(input->GetNumberOfPoints())}, {"colors", colors}});
    }
    Check(true, "part colours, visibility and selection match the catalog in the current 3D mode");
    return {{"catalog", catalog}, {"views", views}};
}
void StartSequence(TestWindow& window, const QString& path, int& shutdownTimeoutMs)
{
    const auto script = LoadJson(path);
    const auto audit=script["uiAudit"].toObject();
    if(!audit.isEmpty()){
        if(audit.contains("fontPoints")){auto font=qApp->font();font.setPointSizeF(GetNumber(audit,"fontPoints"));qApp->setFont(font);}
        if(audit["dark"].toBool()){auto palette=qApp->palette();palette.setColor(QPalette::Window,QColor("#18212c"));palette.setColor(QPalette::WindowText,QColor("#e5edf5"));palette.setColor(QPalette::Text,QColor("#e5edf5"));palette.setColor(QPalette::Base,QColor("#222e3c"));qApp->setPalette(palette);}
        qApp->setProperty("uiAuditGrayscale",audit["grayscale"].toBool());qApp->setStyleSheet(GetWorkbenchStyle());InstallWorkbenchWindowTheme();QCoreApplication::processEvents();
    }
    const auto steps=script["steps"].toArray();
    const bool unbounded=std::any_of(steps.cbegin(),steps.cend(),[](const auto& step){const auto timeout=step.toObject().value("timeoutMs");return timeout.isUndefined() || (timeout.isDouble() && timeout.toDouble()==0);});
    const auto shutdown=script.contains("shutdownTimeoutMs")?GetNumber(script,"shutdownTimeoutMs"):(unbounded?0.:30000.);
    if(shutdown<0 || shutdown>std::numeric_limits<int>::max() || shutdown!=std::trunc(shutdown))
        throw std::invalid_argument("用例 shutdownTimeoutMs 必须为 0..2147483647 毫秒整数；0 表示不设退出期限");
    shutdownTimeoutMs=static_cast<int>(shutdown);
    if(script.contains("windowSize")) {
        const auto size=script["windowSize"].toArray();
        Check(size.size()==2 && size[0].toInt()>=window.minimumWidth() && size[1].toInt()>=window.minimumHeight(),
            "scenario declares a usable business screenshot window");
        window.resize(size[0].toInt(),size[1].toInt());QCoreApplication::processEvents();
    }
    if(script["expectColumns"].isObject()) {
        const auto expected=script["expectColumns"].toObject();
        for(const auto& entry:{std::pair<const char*,const char*>{"objects","sceneDock"},{"parameters","parameterDock"}}) {
            if(!expected.contains(entry.first))continue;
            auto* dock=window.findChild<QDockWidget*>(entry.second);
            Check(dock,"expectColumns names an existing current sidebar dock");
            Check(dock->isVisible()==expected[entry.first].toBool(),"a new process restores the saved sidebar state");
        }
    }
    // 可选布局初始化：侧栏可见性走现行 toggle 动作，控件缺失时不阻断后续步骤。
    ApplyColumnVisible(window,"objects",true);
    ApplyColumnVisible(window,"parameters",true);
    QCoreApplication::processEvents();
    const auto initialWindowSize=window.size();
    if(script["viewLayout"].isString()) {
        auto* choice=window.findChild<QComboBox*>("viewLayout");const auto index=choice->findData(script["viewLayout"].toString());
        if(index<0)throw std::invalid_argument("未知内部视图布局");choice->setCurrentIndex(index);QCoreApplication::processEvents();
    }
    QJsonObject results;
    QMap<QString, QImage> volumeFrames;
    QTimer previewWatch;
    int preparingSamples = 0;
    bool hasHiddenSource = false, hasPreparationCapture = false;
    if (script["checkPartPreparation"].toBool()) {
        QObject::connect(&previewWatch, &QTimer::timeout, &window, [&] {
            const auto* part = window.GetModule("Part");
            const auto state = part ? part->GetObservedState() : QJsonObject{};
            const auto session = window.GetSession();
            if (!session) return;
            const auto view = session->GetRenderViewState({"primary-3d"});
            if (!view || !state["isDisplayPreparing"].toBool()
                || window.GetWorkflow().getRenderPending("primary-3d")) return;
            ++preparingSamples;
            const bool iso = view->viewMode == HostRenderMode::IsoSurface || view->viewMode == HostRenderMode::CompositeIsoSurface;
            hasHiddenSource = hasHiddenSource || (iso && view->material.opacity <= 0);
            if (!hasPreparationCapture && script.contains("partPreparationScreenshot")) {
                hasPreparationCapture = GrabWindow(window).save(GetText(script, "partPreparationScreenshot"));
            }
        });
        previewWatch.start(100);
    }
    if (!script["steps"].isArray() || script["steps"].toArray().isEmpty()) throw std::invalid_argument("用例必须包含非空 steps");
    // 执行加载/计算前校验全部等待参数；范围来自 Qt 的 int 毫秒计时接口，不设业务时限。
    const auto getWaitMilliseconds=[](const QJsonObject& step){
        const auto timeout=step.contains("timeoutMs")?GetNumber(step,"timeoutMs"):0.;
        if(timeout<0 || timeout>std::numeric_limits<int>::max() || timeout!=std::trunc(timeout))
            throw std::invalid_argument("用例 timeoutMs 必须为 0..2147483647 毫秒整数；0 表示持续等待或用户取消");
        return static_cast<int>(timeout);
    };
    for(const auto value:script["steps"].toArray())
        if(!value.toObject()["generateKnownTransformReference"].toBool() && value.toObject()["control"]!="checkPage" && value.toObject()["control"]!="checkSidebars" && value.toObject()["control"]!="editParameters" && value.toObject()["control"]!="dockLayout" && value.toObject()["control"]!="histogramIso" && value.toObject()["control"]!="surfaceHistogramIso") {
            (void)getWaitMilliseconds(value.toObject());
            (void)GetExpectedStatuses(value.toObject());
        }
    if (script["viewsVisible"].isBool()) window.SetViewsVisible(script["viewsVisible"].toBool());
    const auto checkObserved=[&](const QJsonObject& step) {
        auto* panel=window.GetModule(GetText(step,"module"));
        const auto expected=GetResolved(step["expectState"],results).toObject();QJsonObject actual;
        if(step.contains("expectActionEnabled") && !step["expectActionEnabled"].isObject())
            throw std::invalid_argument("expectActionEnabled 必须是动作名到布尔值的对象");
        const auto expectedActions=step["expectActionEnabled"].toObject();
        for(auto it=expectedActions.begin();it!=expectedActions.end();++it)
            Check(it.value().isBool() && panel->findChild<QPushButton*>("action_"+it.key()),"scripted availability names an actual command and a boolean");
        const auto observedValue=[&](const QString& key){
            QJsonValue value=actual;for(const auto& part:key.split('.'))value=value.toObject().value(part);return value;
        };
        // 请求终态可以早于 Host 提交场景；等待页面观察到实际提交值，保持原断言。
        const bool settled=Wait([&] {
            panel->Observe();actual=panel->GetObservedState();
            for(auto it=expected.begin();it!=expected.end();++it)if(observedValue(it.key())!=it.value())return false;
            for(auto it=expectedActions.begin();it!=expectedActions.end();++it) {
                const auto* button=panel->findChild<QPushButton*>("action_"+it.key());
                if(!button || button->isEnabled()!=it.value().toBool())return false;
            }
            return true;
        },getWaitMilliseconds(step));
        if(!settled)std::cerr<<"STATE MISMATCH: expected="<<GetJsonText(expected).toStdString()<<" actual="<<GetJsonText(actual).toStdString()<<std::endl;
        for(auto it=expected.begin();it!=expected.end();++it)Check(observedValue(it.key())==it.value(),("observed business state matches "+it.key()).toStdString().c_str());
        for(auto it=expectedActions.begin();it!=expectedActions.end();++it)
            Check(panel->findChild<QPushButton*>("action_"+it.key())->isEnabled()==it.value().toBool(),("actual command availability matches "+it.key()).toStdString().c_str());
        if(step.contains("stateAudit"))ExportJson(GetText(step,"stateAudit"),{{"module",panel->GetName()},{"parameterAction",panel->GetParameterAction()},{"primary",panel->findChild<QPushButton*>("businessPrimary")->property("businessAction").toString()},{"state",actual}});
    };
    for (const auto value : script["steps"].toArray()) {
        const auto step = value.toObject();
        std::cout<<"UI_CONTROL control="<<step["control"].toString().toStdString()<<" module="<<step["module"].toString().toStdString()<<" action="<<step["action"].toString().toStdString()<<std::endl;
        const auto params = GetResolved(step["parameters"], results).toObject();
        if(step["control"]=="dockLayout") {
            const auto session=window.GetSession();const auto beforeViews=session->GetRenderViewStates();QMap<QString,vtkRenderWindow*> windows;
            for(auto* view:window.findChildren<QVTKOpenGLNativeWidget*>())windows[view->objectName()]=view->renderWindow();
            if(step["reset"].toBool())window.ResetLayout();
            const auto area=[](const QString& value){if(value=="Left")return Qt::LeftDockWidgetArea;if(value=="Right")return Qt::RightDockWidgetArea;if(value=="Top")return Qt::TopDockWidgetArea;if(value=="Bottom")return Qt::BottomDockWidgetArea;throw std::invalid_argument("unknown dock area");};
            for(const auto item:step["docks"].toArray()){
                const auto entry=item.toObject();auto* dock=window.findChild<QDockWidget*>(GetText(entry,"name"));Check(dock,"layout control names an existing dock");
                if(entry.contains("area")){dock->setFloating(false);window.addDockWidget(area(GetText(entry,"area")),dock);}
                if(entry.contains("splitWith")){auto* anchor=window.findChild<QDockWidget*>(GetText(entry,"splitWith"));Check(anchor,"split anchor exists");window.splitDockWidget(anchor,dock,entry["orientation"]=="Vertical"?Qt::Vertical:Qt::Horizontal);}
                if(entry.contains("tabWith")){auto* anchor=window.findChild<QDockWidget*>(GetText(entry,"tabWith"));Check(anchor,"tab anchor exists");window.tabifyDockWidget(anchor,dock);}
                if(entry.contains("floating"))dock->setFloating(entry["floating"].toBool());
                if(dock->isFloating()){dock->resize(700,400);dock->move(window.pos()+QPoint(40,40));}
                if(entry.contains("visible"))dock->setVisible(entry["visible"].toBool());if(entry["raise"].toBool())dock->raise();
                if (entry.contains("height")) {
                    const int logicalHeight = entry["height"].toInt();
                    if (dock->isFloating()) dock->resize(dock->width(), logicalHeight);
                    else window.resizeDocks({dock}, {logicalHeight}, Qt::Vertical);
                }
            }
            if (step.contains("navigate")) {
                auto* action = window.findChild<QAction*>("nav-" + GetText(step, "navigate"));
                Check(action, "layout navigation action exists");
                action->trigger();
            }
            if (step["toggleCollapsed"].toBool()) {
                auto* action = window.findChild<QAction*>("toggleGrayCollapsed");
                Check(action, "histogram collapse action exists");
                action->trigger();
            }
            QCoreApplication::processEvents();if(step["save"].toBool())window.SaveLayout();if(step["restore"].toBool())window.RestoreLayout();QCoreApplication::processEvents();
            for(const auto item:step["check"].toArray()) {const auto entry=item.toObject();auto* dock=window.findChild<QDockWidget*>(GetText(entry,"name"));Check(dock,"checked dock exists");if(entry.contains("area"))Check(window.dockWidgetArea(dock)==area(GetText(entry,"area")),"dock restores its requested edge");if(entry.contains("floating"))Check(dock->isFloating()==entry["floating"].toBool(),"dock restores its floating state");if(entry.contains("visible"))Check(!dock->isHidden()==entry["visible"].toBool(),"dock restores explicit visibility");if(entry.contains("tabWith"))Check(window.tabifiedDockWidgets(dock).contains(window.findChild<QDockWidget*>(GetText(entry,"tabWith"))),"dock restores its tab group");
                if (entry.contains("height"))
                    Check(std::abs(dock->height() - entry["height"].toInt()) <= 2, "dock restores its logical pixel height");
            }
            Check(session==window.GetSession() && session->GetRenderViewStates().size()==beforeViews.size(),"layout preserves the live Session and all Host view identities");
            for(auto* view:window.findChildren<QVTKOpenGLNativeWidget*>())Check(windows.value(view->objectName())==view->renderWindow(),"floating and docking retain the original VTK render window");
            if(step.contains("screenshot"))Check(GrabWindow(window).save(GetText(step,"screenshot")),"dock layout captured from the actual window");
            if(step.contains("floatingScreenshot")){auto* dock=window.findChild<QDockWidget*>(GetText(step,"captureDock"));Check(dock && dock->isFloating() && dock->grab().save(GetText(step,"floatingScreenshot")),"actual floating dock captured");}
            continue;
        }
        if(step["control"]=="surfaceHistogramIso") {
            auto* panel=window.GetModule("Surface");NavigateTool(window,"Surface","GlobalAutomatic");auto* toggle=window.findChild<QAction*>("showGrayHistogram");if(!toggle->isChecked())toggle->trigger();
            const auto timeout=getWaitMilliseconds(step);Check(Wait([&]{panel->Observe();return !panel->GetGrayStatisticsWidget()->GetHistogram()["counts"].toArray().isEmpty();},timeout),"Surface exposes the current scope's real histogram");
            auto* statistics=panel->GetGrayStatisticsWidget();auto* plot=statistics->findChild<QWidget*>("businessHistogramPlot");statistics->SelectInteractionMode("编辑表面初值");QCoreApplication::processEvents();GrabWindow(window);
            const auto data=statistics->GetHistogram(),before=panel->GetActionParameters("GlobalAutomatic"),stateBefore=panel->GetObservedState();const auto edges=data["edges"].toArray();QJsonObject marker;
            for(const auto item:data["markers"].toArray())if(item.toObject()["key"]=="initialIsoValue")marker=item.toObject();Check(marker["editable"].toBool(),"Surface has its separate editable initial threshold");
            const auto low=edges.first().toDouble(),high=edges.last().toDouble(),fraction=.58;const QPointF start(62+(plot->width()-82)*(marker["value"].toDouble()-low)/(high-low),40),end(62+(plot->width()-82)*fraction,40);
            const auto count=window.GetRecords().GetRecords()["records"].toArray().size();QMouseEvent press(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier),move(QEvent::MouseMove,end,Qt::NoButton,Qt::LeftButton,Qt::NoModifier),release(QEvent::MouseButtonRelease,end,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(plot,&press);QApplication::sendEvent(plot,&move);Check(panel->GetActionParameters("GlobalAutomatic")==before,"Surface marker movement changes no request parameters");
            const auto cancel=step["cancelBy"].toString();if(cancel=="Escape"){QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(plot,&escape);}else if(cancel=="scope")panel->SetParameterPatch("GlobalAutomatic",{{"analysisRoi",""}});
            QApplication::sendEvent(plot,&release);QCoreApplication::processEvents();Check(window.GetRecords().GetRecords()["records"].toArray().size()==count,"Surface marker release cannot invoke Preview or Determine");
            const auto after=panel->GetActionParameters("GlobalAutomatic");if(cancel.isEmpty()){Check(after["initialIsoValue"].isDouble()&&std::abs(after["initialIsoValue"].toDouble()-(low+(high-low)*fraction))<=(high-low)/std::max(1,plot->width()-82),"Surface release writes the pointed initial threshold to the draft");Check(panel->findChild<QComboBox*>("surfaceParameterSource")->currentData().toBool(),"Surface marker explicitly selects manual initial parameters");Check(panel->GetObservedState()["isoEstimate"]==stateBefore["isoEstimate"],"editing Surface initial threshold cannot replace the measured BG/M estimate");}
            else Check(after["initialIsoValue"]==before["initialIsoValue"],"cancelled or changed-scope Surface release preserves the old initial draft");
            continue;
        }
        if(step["control"]=="histogramIso") {
            auto* panel=window.GetModule("View");NavigateTool(window,"View","Set");panel->SetParameterPatch("Set",{{"viewId","primary-3d"},{"mode",QJsonValue()},{"iso",QJsonValue()}});
            auto* histogram=window.findChild<QAction*>("showGrayHistogram");if(!histogram->isChecked())histogram->trigger();
            Check(histogram->isChecked()&&window.findChild<QDockWidget*>("grayHistogramDock")->isVisible(),"the unique histogram toggle exposes its synchronized dock");
            const int timeout=getWaitMilliseconds(step);Check(Wait([&]{panel->Observe();return panel->GetGrayStatisticsWidget()->GetHistogram()["status"]=="Ready";},timeout),"real input gray histogram becomes ready");
            auto* statistics=panel->GetGrayStatisticsWidget();auto* plot=statistics->findChild<QWidget*>("businessHistogramPlot");statistics->SelectInteractionMode("设置等值阈值");QCoreApplication::processEvents();GrabWindow(window);
            const auto data=statistics->GetHistogram();const auto edges=data["edges"].toArray();const auto low=edges.first().toDouble(),high=edges.last().toDouble();
            window.GetRecords().AddTiming("UI.GrayHistogramMaximumBlock",static_cast<qint64>(data["maximumOwnerBlockMs"].toDouble()*1000000.));
            QJsonObject marker;for(const auto value:data["markers"].toArray())if(value.toObject()["key"]=="iso")marker=value.toObject();Check(marker["editable"].toBool(),"View ISO exposes an editable display marker");
            const auto before=window.GetSession()->GetRenderViewState({"primary-3d"});Check(before.has_value(),"display target exists");
            Check(Wait([&]{return !window.GetWorkflow().getRenderPending("primary-3d");},timeout),"the displayed volume settles before marker manipulation");
            const auto renderedBefore=window.GetRecords().GetMeasurements()["viewRenders"].toObject()["primary-3d"].toDouble();
            QMap<QString,QJsonObject> businessResults;
            if(step["preserveResults"].toBool())for(const auto* name:{"Surface","Part","Wall"}){
                auto* business=window.GetModule(name);business->Observe(false);const auto state=business->GetObservedState();QJsonObject frozen;
                for(const auto* key:{"formalMesh","formalParameterFingerprint","formalParameters","generation","result","source","labels","mesh","labelMap","catalogRevision"})if(state.contains(key))frozen[key]=state[key];
                Check(!frozen.isEmpty(),"display-only check starts with an existing formal business identity");businessResults[name]=frozen;
            }
            const auto beginCount=window.GetRecords().GetRecords()["records"].toArray().size();
            const auto xFor=[&](double value){return 62+(plot->width()-82)*(value-low)/(high-low);};
            const auto fraction=step.contains("toFraction")?GetNumber(step,"toFraction"):0.63;const QPointF start(xFor(marker["value"].toDouble()),40),end(62+(plot->width()-82)*fraction,40);
            QMouseEvent press(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(plot,&press);QMouseEvent move(QEvent::MouseMove,end,Qt::NoButton,Qt::LeftButton,Qt::NoModifier);QElapsedTimer previewClock;previewClock.start();QApplication::sendEvent(plot,&move);plot->repaint();const auto previewNs=previewClock.nsecsElapsed();window.GetRecords().AddTiming("UI.HistogramPreview",previewNs);Check(previewNs<=100000000,"Qt marker input and paint return within the 100 ms direct-feedback limit");
            Check(window.GetRecords().GetRecords()["records"].toArray().size()==beginCount && window.GetSession()->GetRenderViewState({"primary-3d"})->isoThreshold==before->isoThreshold,"marker movement changes only the local candidate");
            const auto cancel=step["cancelBy"].toString();
            if(cancel=="Escape"){QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(plot,&escape);}
            else if(cancel=="target")panel->SetParameterPatch("Set",{{"viewId","slice-top-down"}});
            else if(cancel=="mode")panel->SetParameterPatch("Set",{{"mode","CompositeVolume"}});
            else if(cancel=="hide")window.findChild<QDockWidget*>("grayHistogramDock")->hide();
            else if(cancel=="source"){const auto id=Click(window,"Data","Load",GetResolved(step["switchParameters"],results).toObject(),timeout);GetComplete(window,id,"Succeeded",timeout);Check(Wait([&]{const auto current=window.GetSession()->GetRenderViewState({"primary-3d"});panel->Observe();return current&&current->dataRevision!=before->dataRevision;},timeout),"actual input switch invalidates the old marker drag");}
            const auto countBeforeRelease=window.GetRecords().GetRecords()["records"].toArray().size();
            QMouseEvent release(QEvent::MouseButtonRelease,end,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(plot,&release);
            if(!cancel.isEmpty()){QCoreApplication::processEvents();Check(window.GetRecords().GetRecords()["records"].toArray().size()==countBeforeRelease,"cancelled or stale marker release submits no View.Set");}
            else {
                Check(window.GetRecords().GetRecords()["records"].toArray().size()==beginCount+1,"one release creates exactly one existing View.Set request");
                const auto record=GetComplete(window,static_cast<std::uint64_t>(beginCount+1),"Succeeded",timeout);Check(record["module"]=="View"&&record["action"]=="Set","drag uses the existing View.Set business action");
                const auto requested=record["parameters"].toObject()["iso"].toDouble();const auto pixel=(high-low)/std::max(1,plot->width()-82);
                Check(std::abs(requested-(low+(high-low)*fraction))<=pixel,"released display threshold matches the pointer within one logical plot pixel");
                Check(Wait([&]{const auto applied=window.GetSession()->GetRenderViewState({"primary-3d"});return applied && applied->isoThreshold==requested;},timeout),"Host observes the threshold submitted through View.Set");
                if(requested!=before->isoThreshold)Check(Wait([&]{return window.GetRecords().GetMeasurements()["viewRenders"].toObject()["primary-3d"].toDouble()>renderedBefore&&!window.GetWorkflow().getRenderPending("primary-3d");},timeout),"the actual 3D view renders after its changed display threshold");
                QApplication::sendEvent(plot,&release);Check(window.GetRecords().GetRecords()["records"].toArray().size()==beginCount+1,"repeated release cannot submit again");
            }
            for(auto it=businessResults.begin();it!=businessResults.end();++it){auto* business=window.GetModule(it.key());business->Observe(false);const auto state=business->GetObservedState();for(auto value=it->begin();value!=it->end();++value)Check(state[value.key()]==value.value(),"display ISO preserves the exact formal business identity and parameters");}
            if(step.contains("screenshot"))Check(GrabWindow(window).save(GetText(step,"screenshot")),"display histogram captured after the actual interaction");
            continue;
        }
        if(step["control"]=="checkSidebars") {
            // 只验证当前侧栏真实入口：显示/隐藏/恢复，并用同一 dock 回读状态。
            for(const char* column:{"objects","parameters"}) {
                auto* toggle=GetColumnToggle(window,column);auto* dock=GetColumnDock(window,column);
                Check(toggle&&dock,"sidebar check finds the current toggle and dock");
                if(!dock->isVisible())toggle->trigger();
                Check(dock->isVisible(),"sidebar check shows the dock");
                toggle->trigger();
                Check(!dock->isVisible(),"sidebar check hides the dock");
                toggle->trigger();
                Check(dock->isVisible(),"sidebar check restores the dock");
            }
            QCoreApplication::processEvents();
            if(step.contains("screenshot"))Check(GrabWindow(window).save(GetText(step,"screenshot")),"sidebar check screenshot saved");
            continue;
        }
        if(step["control"]=="checkPage") {
            for(const char* column:{"objects","parameters"}) {
                auto* toggle=GetColumnToggle(window,column);auto* dock=GetColumnDock(window,column);
                Check(toggle&&dock,"checkPage finds the current sidebar dock control");
                if(!toggle->isChecked())toggle->trigger();
                Check(dock->isVisible(),"checkPage reveals the current sidebar dock");
            }
            const auto module=GetText(step,"module");
            NavigateToModule(window,module);QCoreApplication::processEvents();
            auto* panel=window.GetModule(module);
            if(panel)panel->Observe();
            // Data 等模块含多个原型页（import/display/pose）；不能取“任意第一个可见页”。
            // 用现有稳定页映射（GetPageWidget 内部按 PrototypePageId 解析 module）；
            // checkPage 可用可选 page 字段显式选择页面，缺省取模块的规范页。
            const auto pageKey=step.contains("page")?GetText(step,"page"):module;
            auto* activePage=window.GetPageWidgetForTest(pageKey);
            const auto pageDetail=QString("actual navigation reveals the requested page key=%1 id=%2 visible=%3")
                .arg(pageKey).arg(activePage?activePage->GetPageId():QStringLiteral("<none>"))
                .arg(activePage&&activePage->isVisible()?1:0).toStdString();
            Check(activePage&&activePage->isVisible(),pageDetail.c_str());
            auto* primary=FindPrototypePrimary(activePage);
            Check(primary,"the visible prototype page exposes its primary business entry");
            Check(window.size()==initialWindowSize,"module navigation preserves the current outer window size");
            if(step.contains("parameterAction")){Check(panel,"parameterAction names an existing business page");panel->SelectAction(GetText(step,"parameterAction"));QCoreApplication::processEvents();}
            for(const auto& entry:{std::pair<const char*,const char*>{"objects","sceneDock"},{"parameters","parameterDock"}}) {
                if(!step["columns"].toObject().contains(entry.first))continue;
                auto* toggle=GetColumnToggle(window,entry.first);auto* dock=window.findChild<QDockWidget*>(entry.second);
                Check(toggle&&dock,"steps.columns names an existing current sidebar dock");
                const bool visible=step["columns"].toObject()[entry.first].toBool();
                if(toggle->isChecked()!=visible)toggle->trigger();
                Check(dock->isVisible()==visible,"steps.columns reaches the requested sidebar state");
            }
            QCoreApplication::processEvents();
            if(step["showHistogram"].toBool()){
                Check(panel,"showHistogram names an existing business page");
                window.GetWorkflow().onShowHistogram(module);
                Check(Wait([&]{panel->Observe();const auto data=panel->GetGrayStatisticsWidget()->GetHistogram();return data["status"]=="Ready"||!data["counts"].toArray().isEmpty();},getWaitMilliseconds(step)),"the selected tool exposes its real grayscale distribution");
            }
            if(step.contains("expectedDpr"))Check(window.devicePixelRatioF()==GetNumber(step,"expectedDpr"),"the capture uses the requested application scale");
            QPixmap pageCapture;
            if(step.contains("toolsScreenshot")) {
                Check(panel,"toolsScreenshot names an existing business page");
                auto* tools=panel->findChild<QToolButton*>("moreOperations");auto* menu=tools?tools->menu():nullptr;Check(tools&&menu,"tools menu control exists");
                menu->popup(tools->mapToGlobal(QPoint(0,tools->height())));QCoreApplication::processEvents();
                Check(menu->isVisible(),"the shared tools menu is visible");
                for(auto* action:menu->actions())if(action->isVisible() && !action->isSeparator())
                    Check(menu->actionGeometry(action).width()>=menu->fontMetrics().horizontalAdvance(action->text())+24,"tool menu text remains complete");
                Check(menu->grab().save(GetText(step,"toolsScreenshot")),"tools menu screenshot saved");
                QKeyEvent close(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(menu,&close);
                Check(!menu->isVisible(),"Escape closes the tools menu");
            }
            if(step["expectInputElided"].toBool()) {
                const auto* identity=window.findChild<QLabel*>("currentInputIdentity");const auto input=window.GetSession()->GetImageDescriptor();
                Check(identity && identity->text().endsWith(QChar(0x2026)),"long input identity yields space with a visible ellipsis");
                Check(input && identity->accessibleName().contains(QString::fromStdString(input->metadata.identity.datasetId))
                    && identity->toolTip().contains(identity->accessibleName()),"elided input keeps its full current identity in the tooltip and accessible name");
            }
            if(step["columns"].toObject().contains("parameters") && step["columns"].toObject()["parameters"].toBool()) {
                Check(panel,"columns.parameters names an existing business page");
                const auto* scroll=panel->findChild<QScrollArea*>("operationScroll");
                Check(scroll && scroll->height()>=100,"parameter area retains usable height in every visible mode");
            }
            checkObserved(step);if(step.contains("expectPrimaryAction")){auto* legacy=panel?panel->findChild<QPushButton*>("businessPrimary"):nullptr;Check(legacy&&legacy->property("businessAction")==step["expectPrimaryAction"].toString(),"current page presents the expected phase without selecting a form");}
            if(step.contains("screenshot")) {
                if(pageCapture.isNull())pageCapture=GrabWindow(window);
                Check(pageCapture.save(GetText(step,"screenshot")),"business page screenshot saved");
                auto* scene=window.findChild<QDockWidget*>("sceneDock");auto* properties=window.findChild<QDockWidget*>("parameterDock");auto* primary3d=window.findChild<QVTKOpenGLNativeWidget*>("primary3D");
                Check(scene&&properties&&primary3d,"business page screenshot finds the current docks and viewport");
                auto* visiblePrimary=FindPrototypePrimary(activePage);
                Check(visiblePrimary && activePage->rect().contains(QRect(visiblePrimary->mapTo(activePage,QPoint()),visiblePrimary->size())),
                    "visible prototype page fits its primary business entry");
                ExportJson(GetText(step,"screenshot")+".layout.json",{{"module",module},{"page",activePage->GetPageId()},{"pageTitle",activePage->GetTitle()},
                    {"pageWidth",activePage->width()},{"pageHeight",activePage->height()},
                    {"windowWidth",window.width()},{"windowHeight",window.height()},{"devicePixelRatio",window.devicePixelRatioF()},
                    {"objectDockVisible",scene->isVisible()},{"parameterDockVisible",properties->isVisible()},
                    {"primary",visiblePrimary?QJsonObject{{"id",visiblePrimary->objectName()},{"text",visiblePrimary->text()},{"x",visiblePrimary->x()},{"y",visiblePrimary->y()},{"width",visiblePrimary->width()},{"height",visiblePrimary->height()}}:QJsonObject{}}});
            }
            continue;
        }
        if(step["control"]=="editParameters") {
            auto* panel=window.GetModule(GetText(step,"module"));Check(panel && panel->isVisible(),"editing targets the already visible business page");
            const auto action=panel->GetParameterAction();if(step.contains("action"))Check(action==GetText(step,"action"),"editing preserves the currently selected form");
            panel->SetParameterPatch(action,params);QCoreApplication::processEvents();panel->Observe();
            if(step.contains("expectPrimaryAction"))Check(panel->findChild<QPushButton*>("businessPrimary")->property("businessAction")==step["expectPrimaryAction"].toString(),"edited current form changes its natural next action");
            if(step.contains("screenshot"))Check(GrabWindow(window).save(GetText(step,"screenshot")),"edited business page screenshot saved");
            checkObserved(step);
            continue;
        }
        if (step["generateKnownTransformReference"].toBool()) {
#if defined(MANUAL_ALIGNMENT)
            ExportJson(GetText(params, "outputPath"), BuildKnownTransformReference(params));
            std::cout << "REFERENCE EVIDENCE: real CT measured vertices with known rigid transform; not external nominal CAD acceptance" << std::endl;
            continue;
#else
            throw std::invalid_argument("当前构建未启用计量对齐");
#endif
        }
        const auto expected = GetExpectedStatuses(step);
        const auto timeout=getWaitMilliseconds(step);
        if (step["viewsVisible"].isBool()) window.SetViewsVisible(step["viewsVisible"].toBool());
        if (step["waitAvailable"].toBool()) {
            auto* panel = window.GetModule(GetText(step, "module"));
            const auto action = GetText(step, "action");
            Check(panel && Wait([&] {
                panel->Observe();
                auto* button = panel->findChild<QPushButton*>("action_" + action);
                return button && button->isEnabled();
            }, static_cast<int>(timeout)), "public business action becomes available after its actual frame guards");
        }
        if (step["waitForCropFrames"].toBool()) {
            auto* crop = window.GetModule("Crop");
            Check(crop && Wait([&] {
                const auto state=crop->GetObservedState();
                const bool isReady=GetCropFramesReady(state);
                if(!isReady)CheckCropPendingConfirmation(crop,state);
                return isReady;
            },
                static_cast<int>(timeout)), "crop business frames are ready before the next operation");
        }
        const auto checkpointPath = step["performanceCheckpoint"].toString();
        const auto timingsBefore = checkpointPath.isEmpty() ? QJsonObject{} : window.GetRecords().GetTimings();
        const auto measurementsBefore = checkpointPath.isEmpty() ? QJsonObject{} : window.GetRecords().GetMeasurements();
        const auto sceneBefore = checkpointPath.isEmpty() ? std::optional<HostInternal::FrameSceneState>{}
            : HostInternal::GetFrameScene(*window.GetSession(), {"primary-3d"});
        const auto requestedUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        QElapsedTimer checkpointClock; checkpointClock.start();
        if (!checkpointPath.isEmpty()) std::cout << "phase=" << GetText(step,"module").toStdString() << "."
            << GetText(step,"action").toStdString() << " event=start utc=" << requestedUtc.toStdString() << std::endl;
        const auto control=step["control"].toString();
        std::uint64_t id=0;
        if(control=="businessPrimary" || control=="nextButton" || control=="currentPrimary" || control=="previewButton") {
            const auto module=GetText(step,"module"),action=GetText(step,"action");auto* panel=window.GetModule(module);
            if(!panel)throw std::invalid_argument("脚本模块不存在");
            const auto parameterAction=step["parameterAction"].isString()?GetText(step,"parameterAction"):action;
            if(control=="currentPrimary") {Check(panel->isVisible(),"primary click targets the already visible page");Check(params.isEmpty(),"currentPrimary never injects parameters or navigation");}
            else {NavigateTool(window,module,parameterAction);panel->SetParameterPatch(parameterAction,params);}
            QCoreApplication::processEvents();panel->Observe();
            QPointer<QPushButton> button;
            QPointer<QAction> nextCommand;
            const bool available=Wait([&]{
                panel->Observe();button=panel->findChild<QPushButton*>(control=="nextButton" ? "next_"+action : control=="previewButton"?"previewSurface":"businessPrimary");
                if(control=="nextButton") {
                    auto* tools=panel->findChild<QToolButton*>("moreOperations");nextCommand=tools->menu()->findChild<QAction*>("nextMenu_"+action);
                    return tools->isVisible() && tools->isEnabled() && nextCommand && nextCommand->isVisible() && nextCommand->isEnabled();
                }
                return button && button->isVisible() && button->isEnabled();
            },timeout);
            if(!available)std::cout << "CONTROL BLOCKED: " << module.toStdString() << "." << action.toStdString()
                << " tooltip=" << (button ? button->toolTip().toStdString() : "missing control") << " state="
                << QJsonDocument(panel->GetObservedState()).toJson(QJsonDocument::Compact).toStdString() << std::endl;
            Check(available,"actual stage primary is visible and enabled");
            if(step["expectPrimaryAction"].isString())Check(button->property("businessAction").toString()==step["expectPrimaryAction"].toString(),"stage primary matches the planned business phase");
            id=static_cast<std::uint64_t>(window.GetRecords().GetRecords()["records"].toArray().size())+1;
            std::cout<<"PRIMARY CLICK: "<<module.toStdString()<<"."<<action.toStdString()<<" record="<<id<<std::endl;
            if(nextCommand)nextCommand->trigger();else button->click();
            std::cout<<"PRIMARY RETURN: "<<module.toStdString()<<"."<<action.toStdString()<<std::endl;
            const bool dispatched=Wait([&]{return !window.GetRecords().GetRecord(id).isEmpty();},timeout);
            if(!dispatched)std::cerr<<"PRIMARY DISPATCH MISSING: "<<module.toStdString()<<"."<<action.toStdString()
                <<" primary="<<button->property("businessAction").toString().toStdString()<<" enabled="<<button->isEnabled()
                <<" message="<<window.GetFeedback().toStdString()
                <<" state="<<GetJsonText(panel->GetObservedState()).toStdString()<<std::endl;
            Check(dispatched,"primary click creates the actual operation record");
        } else if(control=="catalogAction") {
            const auto module=GetText(step,"module"),action=GetText(step,"action");
            auto* panel=window.GetModule(module);
            NavigateTool(window,module,action);panel->Observe();
            auto* tree=panel->GetCatalogTree();QTreeWidgetItem* target=nullptr;
            Check(Wait([&] {
                panel->Observe();
                for(QTreeWidgetItemIterator it(tree);*it;++it) {
                    const auto patch=(*it)->data(0,Qt::UserRole).toJsonObject()["patches"].toObject()[action].toObject();
                    if(patch.isEmpty())continue;
                    bool matches=true;for(auto p=params.begin();p!=params.end();++p)matches=matches && patch[p.key()]==p.value();
                    if(matches){target=*it;return true;}
                }
                return false;
            }),"catalog exposes the exact requested history identity");
            id=ClickNodeAction(window,tree,target,action);
        } else if(control=="unavailableAction") {
            const auto module=GetText(step,"module"),action=GetText(step,"action");
            window.GetWorkflow().onNavigate(module,action,params);
            id=SendUnavailable(window,module,action);
        } else if(control=="actionButton")id=Click(window,GetText(step,"module"),GetText(step,"action"),params,timeout);
        else if(control.isEmpty())id=Send(window,GetText(step,"module"),GetText(step,"action"),params);
        else throw std::invalid_argument("control 仅支持 currentPrimary、editParameters、businessPrimary、nextButton、actionButton、catalogAction、unavailableAction、checkPage、checkSidebars");
        QTimer switching, cancellation;
        int switchCount = 0;
        if (step["switchFeaturesWhilePending"].toBool()) {
            QStringList pages;
            for(const auto* pageId:{"Data","View","Rotation","Artifact","Surface","Roi","Crop","Part","Alignment","Wall","Gap"})
                if(GetEnabled(window,pageId))pages.append(QString::fromLatin1(pageId));
            Check(!pages.isEmpty(),"feature switching has at least one enabled module page");
            for(const auto& page:pages)Check(window.findChild<QAction*>("nav-"+page),"feature switching exposes current navigation for every enabled page");
            QObject::connect(&switching, &QTimer::timeout, &window, [&, pages, switchIndex=0]() mutable {
                if (window.GetRecords().GetRecord(id)["isTerminal"].toBool()) { switching.stop(); return; }
                (void)NavigateToModule(window,pages[switchIndex++ % pages.size()],true);
                ++switchCount;
            });
            switching.start(20);
        }
        if (step.contains("cancelAfterMs")) {
            const auto delay = GetNumber(step, "cancelAfterMs");
            auto* module = window.GetModule(GetText(step, "module"));
            if (delay < 1 || (timeout>0 && delay >= timeout) || delay>std::numeric_limits<int>::max() || std::trunc(delay) != delay || !module->onStop)
                throw std::invalid_argument("取消审计需要有效的取消入口及 Qt 可表示的延迟；仅在设置等待期限时要求延迟小于期限");
            QString exactTarget;
            if(step["cancelExactRequestId"].toBool()) {
                Check(module->GetName()=="Surface","exact cancellation targets the supported surface request family");
                exactTarget=window.GetRecords().GetRecord(id)["admission"].toObject()["requestId"].toString();
                Check(GetId(QJsonValue(exactTarget))!=0,"exact cancellation freezes the admitted request ID");
            }
            cancellation.setSingleShot(true);
            QObject::connect(&cancellation, &QTimer::timeout, &window, [&, module,exactTarget] {
                if (!window.GetRecords().GetRecord(id)["isTerminal"].toBool()) {
                    if(exactTarget.isEmpty())module->onStop();
                    else module->SendAction("Stop",{{"targetRequestId",exactTarget}});
                }
            });
            cancellation.start(static_cast<int>(delay));
        }
        const auto record = GetComplete(window, id, {}, static_cast<int>(timeout));
        // 合法终态集合只描述可观测结局；实际质量状态仍完整保留在 record 中。
        if (!expected.contains(record["status"].toString()) && step.contains("businessCapture"))
            SaveBusinessCapture(window,GetText(step,"businessCapture"),step,id);
        Check(expected.contains(record["status"].toString()), ("expected terminal status " + expected.join(" / ")).toStdString().c_str());
        if (step.contains("expectMessageContains"))
            Check(record["result"].toObject()["message"].toString().contains(GetText(step,"expectMessageContains")),
                "negative request reports its declared input error");
        const auto expectedResult=GetResolved(step["expectResult"],results).toObject();
        for(auto field=expectedResult.begin();field!=expectedResult.end();++field)
            Check(record["result"].toObject()[field.key()]==field.value(),("business result matches "+field.key()).toStdString().c_str());
        const auto metrics=GetResolved(step["expectMetrics"],results).toObject();
        for(auto field=metrics.begin();field!=metrics.end();++field) {
            QJsonValue actual=record["result"];
            for(const auto& key:field.key().split('.')){if(actual.isArray()){bool validIndex=false;const auto index=key.toInt(&validIndex);Check(validIndex&&index>=0&&index<actual.toArray().size(),"metric array path names an existing result");actual=actual.toArray()[index];}else actual=actual.toObject().value(key);}
            bool valid=actual.isDouble();const auto number=actual.isString()?actual.toString().toDouble(&valid):actual.toDouble();
            Check(valid && std::isfinite(number),("business metric is finite: "+field.key()).toStdString().c_str());
            const auto bounds=field.value().toObject();
            if(bounds.contains("min"))Check(number>=GetNumber(bounds,"min"),("business metric meets minimum: "+field.key()).toStdString().c_str());
            if(bounds.contains("max"))Check(number<=GetNumber(bounds,"max"),("business metric meets maximum: "+field.key()).toStdString().c_str());
        }
        if(step.contains("expectCurrentInput")) {
            const auto current=window.GetSession()->GetImageDescriptor();
            Check(current && GetRefText(current->dataRevision)==GetResolved(step["expectCurrentInput"],results).toString(),"business step retains the expected exact input revision");
        }
        checkObserved(step);
        if(step.contains("expectFollowupStatus")) {
            const bool followed=Wait([&]{return !window.GetRecords().GetRecord(id+1).isEmpty();},2000);
            if(!followed)std::cerr<<"FOLLOWUP MISSING: "<<window.GetFeedback().toStdString()
                <<" state="<<GetJsonText(window.GetModule(GetText(step,"module"))->GetObservedState()).toStdString()<<std::endl;
            Check(followed,"combined primary dispatches its real follow-up transaction");
            const auto followup=GetComplete(window,id+1,GetText(step,"expectFollowupStatus"),timeout);
            Check(followup["action"]=="UseData","combined primary uses the real input adoption request");
            if(step["expectAdoptPublished"].toBool()) {
                const auto result=record["result"].toObject();const auto output=result["output"].isString()?result["output"].toString():result["correctedVolume"].toString();
                Check(!output.isEmpty() && GetRefText(window.GetSession()->GetImageDescriptor()->dataRevision)==output,"script adopts the precise result published by this primary");
            }
        }
        if(script["checkWindowStable"].toBool() || script["checkWindowLocked"].toBool())Check(window.size()==initialWindowSize,"business operations preserve the user-selected outer window size");
        if(step["showStatistics"].toBool()) {
            auto* panel=window.GetModule(GetText(step,"module"));
            const bool gray=step["waitHistogram"].toBool() || QStringList{"Data","View","Roi","Crop","Surface","Rotation"}.contains(panel->GetName());
            if(gray){window.GetWorkflow().onShowHistogram(panel->GetName());panel->RefreshGrayStatistics();}else{window.GetWorkflow().onShowStatistics(panel->GetName());panel->RefreshStatistics();}
            auto* statistics=gray?panel->GetGrayStatisticsWidget():panel->GetStatisticsWidget();
            if(step["waitHistogram"].toBool() || step["waitStatistics"].toBool()) {
                Check(Wait([&]{
                    const auto data=statistics->GetHistogram();
                    const bool directReady=step["waitHistogram"].toBool()
                        && !data["counts"].toArray().isEmpty()
                        && (data["status"].isUndefined() || data["status"]=="Ready");
                    return directReady || (data["cacheKey"].isString()
                        && QStringList{"Ready","Empty","Failed"}.contains(data["status"].toString()));
                },timeout),"real statistics reaches a terminal state within the bounded read");
                const auto data=statistics->GetHistogram();
                const bool directReady=step["waitHistogram"].toBool()
                    && !data["counts"].toArray().isEmpty()
                    && (data["status"].isUndefined() || data["status"]=="Ready");
                Check(directReady || data["status"]=="Ready" || data["status"]=="Empty",
                    "real statistics succeeds including a valid empty result");
                if(step["waitHistogram"].toBool() && data["status"]=="Ready")
                    Check(!data["counts"].toArray().isEmpty(),"ready histogram contains its declared bins");
            }
            if(step.contains("statisticsAudit"))ExportJson(GetText(step,"statisticsAudit"),statistics->GetHistogram());
            if(step.contains("statisticsScreenshot"))Check(statistics->grab().save(GetText(step,"statisticsScreenshot")),"actual embedded statistics controls are captured");
            // 灰度与分析统计分别属于可恢复的原生停靠窗。
            QCoreApplication::processEvents();
        }
        switching.stop(); cancellation.stop();
        if (GetText(step, "module") == "View" && GetText(step, "action") == "Set"
            && params["mode"].isString() && record["status"] == "Succeeded") {
            Check(record["parameters"].toObject()["mode"] == params["mode"], "explicit view mode survives editor context refresh");
            const auto expectedMode = GetEnum<HostRenderMode>(params, "mode", {
                {"Volume", HostRenderMode::Volume}, {"CompositeVolume", HostRenderMode::CompositeVolume},
                {"IsoSurface", HostRenderMode::IsoSurface}, {"CompositeIsoSurface", HostRenderMode::CompositeIsoSurface},
                {"SliceTopDown", HostRenderMode::SliceTopDown}, {"SliceFrontBack", HostRenderMode::SliceFrontBack},
                {"SliceLeftRight", HostRenderMode::SliceLeftRight}});
            const auto view = window.GetSession()->GetRenderViewState({(params.contains("viewId") ? GetText(params, "viewId") : QString("primary-3d")).toStdString()});
            Check(view && view->viewMode == expectedMode, "requested view mode is actually applied");
        }
        if (script["checkPartPreparation"].toBool()) Check(!hasHiddenSource, "source stays visible while part surface is preparing");
        if (step["checkDefaultImageRead"].toBool()) {
            const auto read = window.GetSession()->GetImageReadResult();
            Check(read.error == ImageReadError::None && read.state && read.state->values
                && read.state->dims == std::array<int,3>{1000,1000,1000}
                && read.requiredBytes == 4000000000ULL && read.state->values->size() == 4000000000ULL,
                "default image read copies the complete native 1000-cube");
        }
        if (step["checkDefaultLabelRead"].toBool()) {
            const auto descriptors = window.GetSession()->GetLabelMapDescriptors();
            Check(descriptors.size() == 1 && descriptors.front().dims == std::array<int,3>{1000,1000,1000},
                "the full-resolution segmentation label map is available");
            LabelMapReadRequest request; request.id = descriptors.front().id;
            const auto read = window.GetSession()->GetLabelMapReadResult(request);
            Check(read.error == LabelMapError::None && read.state && read.state->values
                && read.requiredBytes == 4000000000ULL && read.state->values->size() == 4000000000ULL,
                "default label read copies the complete native 1000-cube");
        }
        if (step["checkFullMaskArchive"].toBool()) {
            const auto descriptors=window.GetSession()->GetLabelMapDescriptors();
            const auto source=window.GetSession()->GetImageDescriptor();
            Check(descriptors.size()==1 && source && descriptors.front().sourceRevision==source->dataRevision,
                "full-grid label mask and current source have the same geometry");
            RoiRequest request;request.definition.source=source->dataRevision;
            request.metadata.name="full-grid-mask";
            RoiNode mask;mask.kind=RoiNodeKind::Primitive;
            mask.primitive.shape=RoiShape::MaskReference;
            mask.primitive.mask=descriptors.front().dataRevision;
            request.definition.nodes={mask};
            const auto created=window.GetSession()->SetRoi(request);
            Check(created.error==RoiError::None && created.roi,"full-grid mask ROI is created");
            const auto key=descriptors.front().datasetId;
            const auto saved=window.GetSession()->GetRoiArchiveReader({{created.roi->revision,key}});
            Check(saved.error==RoiError::None&&saved.reader&&saved.reader->GetMetadata().masks.size()==1
                &&saved.reader->GetMaskCount(0)==1000000000ULL,"ROI archive describes the entire mask without aggregating its values");
            RoiArchiveChunkRequest chunk;chunk.elementOffset=999999999;chunk.chunkElements=1;
            const auto tail=saved.reader->GetMaskChunk(chunk);
            Check(tail.error==RoiError::None&&tail.values.size()==1&&tail.isComplete,"full-grid archive exposes a bounded tail chunk");
            const auto restored=window.GetSession()->LoadRoiArchiveReader(*saved.reader,{{key,source->dataRevision}},{created.roi->catalogRevision});
            Check(restored.error==RoiError::None&&restored.rois.size()==1
                &&restored.rois[0].revision.entityId!=created.roi->revision.entityId,
                "full-grid ROI reader restores an independent identity in one publication");
        }
        if (step["cropDrag"].toBool()) {
            // 复用已有公共 interactor 鼠标路径，真实产生裁剪历史节点，禁止空发布冒充裁切。
            Check(GetText(step, "module") == "Crop", "cropDrag belongs to a crop operation");
            auto* panel = window.GetModule("Crop");
            Check(Wait([&] { panel->Observe(); return panel->GetObservedState()["framesReady"].toBool(); }, timeout),
                "crop input views settle before dragging");
            const auto before = panel->GetObservedState()["operationCount"].toString().toULongLong();
            bool hasDragged = false;
            QJsonArray probes;
            for (const std::array<double,3> fraction : {std::array<double,3>{1,.5,.5}, {0,.5,.5},
                    {.5,1,.5}, {.5,0,.5}, {.5,.5,1}, {.5,.5,0}, {1,1,1}, {0,0,0}, {1,0,1}, {0,1,0}}) {
                QElapsedTimer probeClock; probeClock.start();
                SendCropDrag(window, fraction);
                if (Wait([&] { panel->Observe(); return panel->GetObservedState()["operationCount"].toString().toULongLong() > before;
                    }, 1500)) hasDragged = true;
                probes.append(QJsonObject{{"fraction", GetValues(fraction)}, {"elapsedMs", QString::number(probeClock.elapsed())},
                    {"state", panel->GetObservedState()}});
                if (hasDragged) break;
            }
            // 无变化的拾取探测保持短等待；已经提交的节点按本步骤时限等待大数据真实帧。
            const bool framesReady = hasDragged && Wait([&] {
                panel->Observe(); const auto state = panel->GetObservedState();
                return state["framesReady"].toBool() && state["appliedHead"] == state["renderedHead"];
            }, timeout);
            const QJsonObject audit{{"operationCountBefore", QString::number(before)}, {"probes", probes},{"viewTransforms",window.GetWorkflow().getViewTransforms()},
                {"hasCommittedDrag", hasDragged}, {"framesReady", framesReady}, {"finalState", panel->GetObservedState()}};
            if (step.contains("cropDragAudit")) ExportJson(GetText(step, "cropDragAudit"), audit);
            if (!hasDragged || !framesReady) std::cerr << "Crop drag diagnostic: " << GetJsonText(audit).toStdString() << std::endl;
            Check(hasDragged, "real mouse drag commits a new crop history node");
            Check(framesReady, "all crop views present the exact committed history node within the step timeout");
        }
        if (step["switchFeaturesWhilePending"].toBool()) {
            Check(switchCount >= 11, "real pending operation survives switching across every feature page");
            std::cout << "FEATURE SWITCH COUNT: " << switchCount << std::endl;
        }
        if (step.contains("savePartSeeds")) {
            const auto seedKey = GetText(step,"savePartSeeds"); results[seedKey] = BuildPartSeeds(window,record["result"].toObject());
            if (step.contains("partSeedAudit")) ExportJson(GetText(step,"partSeedAudit"),results[seedKey].toObject());
        }
        if (step.contains("partDirectoryAudit")) ExportJson(GetText(step,"partDirectoryAudit"),CheckPartDirectories(window));
        if (step.contains("partEditAudit")) {
            const auto spec = GetResolved(step["partEditAudit"],results).toObject();
            ExportJson(GetText(spec,"path"),CheckPartEditPreview(window,spec));
        }
        if (step.contains("expectPartCount")) {
            const QJsonValue count = record["result"].toObject()["partCount"];
            Check((count.isString() ? GetId(count) : static_cast<std::uint64_t>(count.toInt())) == static_cast<std::uint64_t>(step["expectPartCount"].toInt()),
                "formal catalog has the expected part count");
        }
        if(step.contains("expectRoiCount")) {
            const auto regions=window.GetSession()->GetRoiDescriptors(true);
            Check(regions.size()==static_cast<std::size_t>(step["expectRoiCount"].toInt()),"formal ROI count matches the requested output mode");
            if(step["expectRoiShape"].isString()) {
                const auto roi=window.GetSession()->GetRoiDescriptor(GetRef(record["result"].toObject()["roi"]));
                const auto shape=GetEnum<RoiShape>(step,"expectRoiShape",{{"Box",RoiShape::Box},{"Sphere",RoiShape::Sphere},{"Cylinder",RoiShape::Cylinder},{"Ellipsoid",RoiShape::Ellipsoid},{"HalfSpace",RoiShape::HalfSpace},{"Contour",RoiShape::Contour},{"EllipticCylinder",RoiShape::EllipticCylinder}});
                if(roi && !(roi->definition.nodes.size()==1 && roi->definition.nodes.front().kind==RoiNodeKind::Primitive && roi->definition.nodes.front().primitive.shape==shape)) {
                    QJsonArray nodes;for(const auto& node:roi->definition.nodes)nodes.append(QJsonObject{{"kind",int(node.kind)},{"shape",int(node.primitive.shape)},{"radius",node.primitive.radius}});
                    std::cerr<<"ROI saved geometry diagnostic: "<<GetJsonText(QJsonObject{{"nodes",nodes},{"form",window.GetModule("Roi")->GetActionParameters("SetDraft")}}).toStdString()<<std::endl;
                }
                Check(roi && roi->definition.nodes.size()==1 && roi->definition.nodes.front().kind==RoiNodeKind::Primitive && roi->definition.nodes.front().primitive.shape==shape,"formal saved ROI preserves the requested primitive shape");
                if(step.contains("expectRoiSource"))Check(GetRefText(roi->definition.source)==GetResolved(step["expectRoiSource"],results).toString(),"formal ROI binds its exact declared source");
                const auto& p=roi->definition.nodes.front().primitive;
                const QJsonObject geometry{{"origin",GetValues(p.origin)},{"matrix",GetValues(p.localToSource)},{"radius",p.radius},{"height",p.height},{"axis",GetValues(p.normal)}};
                const auto expectedGeometry=GetResolved(step["expectRoiGeometry"],results).toObject();
                for(auto field=expectedGeometry.begin();field!=expectedGeometry.end();++field) {
                    const auto geometryMatches=[](double a,double b){return std::isfinite(a) && std::isfinite(b) && std::abs(a-b)<=1e-10*std::max({1.,std::abs(a),std::abs(b)});};
                    const auto actual=geometry.value(field.key());
                    if(field.value().isArray()) {
                        const auto a=actual.toArray(),b=field.value().toArray();Check(actual.isArray() && a.size()==b.size(),"ROI geometry array shape matches the declared primitive");
                        for(int i=0;i<a.size();++i)Check(geometryMatches(a[i].toDouble(),b[i].toDouble()),"ROI geometry matches declared model coordinates");
                    } else Check(actual.isDouble() && geometryMatches(actual.toDouble(),field.value().toDouble()),"ROI geometric value matches the declared primitive");
                }
                if(step.contains("roiAudit")) {
                    auto audit=geometry;audit["roi"]=GetRefText(roi->revision);audit["source"]=GetRefText(roi->definition.source);audit["shape"]=int(p.shape);
                    ExportJson(GetText(step,"roiAudit"),audit);
                }
            }
            if(step.contains("expectRetainedRoi")) {
                const auto original=GetRef(GetResolved(step["expectRetainedRoi"],results));
                Check(window.GetSession()->GetRoiDescriptor(original).has_value() && GetRef(record["result"].toObject()["roi"])!=original,"save as new ROI preserves the original exact revision");
            }
        }
        if (step.contains("expectEditingCount")) {
            auto* panel = window.GetModule("Part"); panel->Observe();
            Check(panel->GetObservedState()["editingParts"].toArray().size() == step["expectEditingCount"].toInt(), "editing directory follows committed split/merge/history outputs");
        }
        if (step.contains("expectLabelDimensions")) {
            const auto dimensions = GetArray<int,3>(step["expectLabelDimensions"]); bool matched = false;
            for (const auto& descriptor : window.GetSession()->GetLabelMapDescriptors())
                if (GetRefText(descriptor.dataRevision) == record["result"].toObject()["labelMap"].toString()) matched = descriptor.dims == dimensions;
            Check(matched,"edited labels retain the complete original grid dimensions");
        }
        if (step.contains("directoryScreenshot")) {
            auto* panel = window.GetModule(GetText(step,"module"));
            window.GetWorkflow().onNavigate(GetText(step,"module"),GetText(step,"action"),{});
            panel->Observe(); QCoreApplication::processEvents();
            Check(panel->grab().save(GetText(step,"directoryScreenshot")), "actual directory and operation panel screenshot saved");
        }
        if (step.contains("selectPartNode")) ClickPartNode(window, step["selectPartNode"].toInt(-1));
        if (step.contains("highlightSwitches")) CheckPartHighlightSwitches(window, step["highlightSwitches"].toInt());
        if (step["selectAllPartNodes"].toBool()) {
            auto* panel = window.GetModule("Part"); panel->Observe();
            const auto count = panel->GetObservedState()["parts"].toArray().size();
            for (int index = 0; index < count; ++index) ClickPartNode(window, index);
            CheckNodeParameters(window);
        }
        if (step.contains("saveAs")) results[GetText(step, "saveAs")] = record;
        if(!step["deferReportCheck"].toBool() && (script["checkReports"].toBool()||script["checkReportPreviews"].toBool())) {
            const auto preview=step.contains("reportPreview")?GetText(step,"reportPreview"):
                QDir::current().filePath(QString("report-previews-%1/%2-%3").arg(QCoreApplication::applicationPid()).arg(GetText(record,"module"),GetText(record,"operationId")));
            CheckBusinessReport(window,record,script["checkReports"].toBool(),preview,timeout,script["checkLargeReports"].toBool());
        }
        if (step.contains("expectedTransform")) {
            const auto expectedTransform = GetArray<double, 16>(step["expectedTransform"]);
            const auto actual = GetArray<double, 16>(record["result"].toObject()["sourceToTarget"]);
            double error = 0; for (int i = 0; i < 16; ++i) error = std::max(error, std::abs(expectedTransform[i]-actual[i]));
            std::cout << "KNOWN TRANSFORM MAX ERROR: " << error << std::endl;
            Check(error < 1e-5, "alignment recovers the known rigid transform from real measured points");
        }
        if (step.contains("partDisplayAudit")) ExportJson(GetText(step, "partDisplayAudit"), CheckPartDisplay(window));
        if (step.contains("expectVolumeOpacity")) {
            const auto state = window.GetSession()->GetRenderViewState({"primary-3d"});
            Check(state && std::abs(state->material.opacity - step["expectVolumeOpacity"].toDouble()) < 1e-12,
                "segmentation preserves the exact user-selected DVR opacity");
        }
        if (step.contains("volumeFrame")) {
            const auto spec = step["volumeFrame"].toObject();
            Check(Wait([&] { return !window.GetWorkflow().getRenderPending("primary-3d"); }), "native DVR render settles");
            QImage pixels;
            for (auto* widget : window.findChildren<QVTKOpenGLNativeWidget*>())
                if (widget->renderWindow() == window.GetSession()->GetRenderViewEndpoint("primary-3d")->renderWindow)
                    pixels = widget->grab().toImage();
            Check(!pixels.isNull(), "native DVR framebuffer exists");
            if (spec.contains("save")) volumeFrames[GetText(spec, "save")] = pixels;
            if (spec.contains("equals")) Check(volumeFrames.contains(GetText(spec, "equals"))
                && pixels == volumeFrames[GetText(spec, "equals")], "unselected segmentation leaves the native DVR framebuffer unchanged");
        }
        if (step.contains("expectIso")) {
            const auto expectedIso = GetNumber(step, "expectIso");
            Check(Wait([&] {
                const auto state = window.GetSession()->GetRenderViewState({"primary-3d"});
                if (!state || state->isoThreshold != expectedIso) return false;
                return true;
            }, static_cast<int>(timeout)), "primary 3D uses the expected ISO");
        }
        if (step.contains("screenshot")) {
            window.GetWorkflow().onNavigate(GetText(step, "module"), GetText(step, "action"), {});
            std::cout<<"CAPTURE: waiting for visible views"<<std::endl;
            Check(Wait([&] { for (const auto* widget : window.findChildren<QVTKOpenGLNativeWidget*>()) if(widget->isVisible()) {
                const auto id=widget->objectName()=="primary3D"?QString("primary-3d"):widget->objectName();
                if (window.GetWorkflow().getViewRenderPending && window.GetWorkflow().getViewRenderPending(id.toStdString())) return false;
                }
                return true; }, static_cast<int>(timeout)), "visible real-data views finish requested rendering before capture");
            QCoreApplication::processEvents();
            // 直接读取已完成的视图帧；截图不依赖顶层窗口再触发交换信号。
            for (auto* widget : window.findChildren<QVTKOpenGLNativeWidget*>()) if (widget->isVisible()) {
                std::cout<<"CAPTURE: reading "<<widget->objectName().toStdString()<<std::endl;
                const auto frame = widget->grabFramebuffer();
                Check(!frame.isNull() && frame.size() == widget->size() * widget->devicePixelRatioF(),
                    "visible view framebuffer is readable at its current size");
            }
            if(step["checkLegendText"].toBool()) {
                auto* view=window.findChild<QVTKOpenGLNativeWidget*>("primary3D");const auto* endpoint=window.GetSession()->GetPrimaryEndpoint();
                Check(view&&endpoint,"legend text check has an actual primary framebuffer");const auto image=view->grabFramebuffer();
                bool checked=false;auto* props=endpoint->renderer->GetViewProps();props->InitTraversal();
                while(auto* prop=props->GetNextProp())if(auto* legend=vtkScalarBarActor::SafeDownCast(prop);legend&&legend->GetVisibility()) {
                    const int x0=int(legend->GetPosition()[0]*image.width()),y0=int(legend->GetPosition()[1]*image.height());std::size_t white=0;
                    for(int y=y0+12;y<std::min(image.height()-24,y0+int(.6*image.height())-12);++y)
                        for(int x=x0+17;x<std::min(image.width(),x0+70);++x){const auto pixel=image.pixelColor(x,image.height()-1-y);white+=pixel.red()>180&&pixel.green()>180&&pixel.blue()>180;}
                    Check(white>20,"Qt framebuffer contains actual readable measurement scale labels");checked=true;
                }
                Check(checked,"current measured result exposes its legend");
                Check(window.findChildren<QToolButton*>(QRegularExpression("^legend_")).isEmpty(),"viewport contains no floating business legend controls");
                if(step["checkLegendResize"].toBool()) {
                    const auto layout=[&](){
                        std::pair<double,int> result{};auto* items=endpoint->renderer->GetViewProps();items->InitTraversal();
                        while(auto* prop=items->GetNextProp())if(auto* bar=vtkScalarBarActor::SafeDownCast(prop);bar&&bar->GetVisibility()) {
                            vtkNew<vtkPropCollection> parts;bar->GetActors2D(parts);
                            for(vtkIdType i=0;i<parts->GetNumberOfItems();++i)if(auto* actor=vtkActor2D::SafeDownCast(parts->GetItemAsObject(i))) {
                                if(auto* mapper=vtkPolyDataMapper2D::SafeDownCast(actor->GetMapper())){const auto* bounds=mapper->GetInput()->GetBounds();result.first=std::max(result.first,bounds[1]-bounds[0]);}
                                // DPI 会换算 point size；验收实际字形像素高度。
                                if(auto* mapper=vtkTextMapper::SafeDownCast(actor->GetMapper())){int pixels[2]{};mapper->GetSize(endpoint->renderer,pixels);result.second=std::max(result.second,pixels[1]);}
                            }
                        }
                        return result;
                    };
                    // 参数页/统计页会先改变布局；用一次真实缩窗及 owner 绘制建立稳定基准。
                    const auto original=window.size();const auto prior=window.GetRenderCount();window.resize(original*.85);
                    Check(Wait([&]{return window.GetRenderCount()>prior&&!window.GetWorkflow().getRenderPending("primary-3d");}),
                        "initial Qt viewport shrink completes an owner-rendered frame");
                    const auto reducedSize=window.size();const auto before=layout();window.resize(original);
                    const bool grew=Wait([&]{const auto after=layout();return after.first>before.first*1.05&&after.second>before.second;});
                    const auto grown=layout();const auto* viewport=endpoint->renderer->GetSize();
                    std::cout<<"Legend resize: strip="<<before.first<<" -> "<<grown.first<<" glyphPixels="<<before.second<<" -> "<<grown.second
                        <<" window="<<reducedSize.width()<<'x'<<reducedSize.height()<<" -> "<<window.width()<<'x'<<window.height()
                        <<" viewport="<<viewport[0]<<'x'<<viewport[1]<<" dpi="<<endpoint->renderWindow->GetDPI()<<std::endl;
                    Check(grew,
                        "growing the actual Qt viewport enlarges both the legend geometry and font");
                    window.resize(reducedSize);
                    Check(Wait([&]{const auto after=layout();return std::abs(after.first-before.first)<.1&&after.second==before.second;}),
                        "shrinking the actual Qt viewport restores both legend geometry and font");
                    const auto lastRender=window.GetRenderCount();window.resize(original);
                    Check(Wait([&]{return window.GetRenderCount()>lastRender&&!window.GetWorkflow().getRenderPending("primary-3d");}),
                        "original Qt viewport is rendered before the final screenshot");
                }
            }
            std::cout<<"CAPTURE: saving window"<<std::endl;
            Check(GrabWindow(window).save(GetText(step, "screenshot")), "case screenshot saved");
        }
        if (step["checkViewLayout"].toBool()) CheckFourViewGeometry(window);
        if (step["checkSceneConsistency"].toBool()) {
            const bool consistent = Wait([&] {
                const auto descriptor = window.GetSession()->GetImageDescriptor();
                const auto scenes = HostInternal::GetFrameScenes(*window.GetSession());
                if (!descriptor || scenes.size() != 4 || scenes.front().sceneEpoch == 0
                    || !window.GetWorkflow().getRenderPending
                    || GetId(window.GetDiagnostics()["pendingUpdateFailures"]) != 0) return false;
                return std::all_of(scenes.begin(), scenes.end(), [&](const auto& scene) {
                    return scene.scene.isAvailable && scene.scene.presentation
                        && scene.scene.presentation->dataRevision == descriptor->dataRevision
                        && scene.scene.presentation->bindingRevision == descriptor->bindingRevision
                        && scene.sceneEpoch == scenes.front().sceneEpoch
                        // HostDriven 无 dirty 的视图保留最后实际绘制的 epoch；完成以 owner/render 队列为空为准。
                        && scene.renderedEpoch > 0 && scene.renderedEpoch <= scene.sceneEpoch
                        && !window.GetWorkflow().getRenderPending(scene.scene.id);
                });
            }, static_cast<int>(timeout));
            if (!consistent) {
                QJsonArray scenes;
                const auto descriptor = window.GetSession()->GetImageDescriptor();
                for (const auto& scene : HostInternal::GetFrameScenes(*window.GetSession()))
                    scenes.append(QJsonObject{{"id", QString::fromStdString(scene.scene.id)}, {"isAvailable", scene.scene.isAvailable},
                        {"sceneEpoch", QString::number(scene.sceneEpoch)}, {"renderedEpoch", QString::number(scene.renderedEpoch)},
                        {"dataRevision", scene.scene.presentation ? GetRefText(scene.scene.presentation->dataRevision) : QString()},
                        {"bindingRevision", QString::number(scene.scene.presentation ? scene.scene.presentation->bindingRevision : 0)}});
                std::cerr << GetJsonText(QJsonObject{{"scenes", scenes},
                    {"selectedInput", descriptor ? GetRefText(descriptor->dataRevision) : QString()},
                    {"selectedBindingRevision", QString::number(descriptor ? descriptor->bindingRevision : 0)},
                    {"hostDiagnostics", window.GetDiagnostics()}}).toStdString();
            }
            Check(consistent, "all four committed scenes use the selected data and binding revisions and epoch with no pending updates or renders");
            if (GetText(step, "module") == "Data" && GetText(step, "action") == "Load") {
                const auto loaded = window.GetRecords().GetRecord(id);
                const auto rendered = loaded["firstRenderedViews"].toObject();
                const auto current = loaded["current"].toObject();
                const auto revision = current["dataRevision"];
                Check(rendered.size() == 4, "successful real load records first actual renders for all four views");
                for (const auto* viewId : {"primary-3d", "slice-top-down", "slice-front-back", "slice-left-right"}) {
                    const auto measured = rendered[viewId].toObject();
                    Check(measured["dataRevision"] == revision && measured["requestToRenderReturnMs"].toString().toLongLong() >= 0
                        && measured["renderMeasurementScope"] == "frame"
                        && measured["frameRenderCallMs"].isDouble(), "first render measurements use the exact view and loaded revision");
                }
            }
        }
        if (step.contains("businessCapture")) SaveBusinessCapture(window,GetText(step,"businessCapture"),step,id);
        if (!checkpointPath.isEmpty()) {
            const auto timingsAfter = window.GetRecords().GetTimings();
            const auto sceneAfter = HostInternal::GetFrameScene(*window.GetSession(), {"primary-3d"});
            const auto callCount = [&](const char* key) {
                return timingsAfter[key].toObject()["count"].toInt()
                    - timingsBefore[key].toObject()["count"].toInt();
            };
            const auto viewRendersBefore = measurementsBefore["viewRenders"].toObject();
            const auto viewRendersAfter = window.GetRecords().GetMeasurements()["viewRenders"].toObject();
            const auto viewRenderCount = [&](const char* id) {
                return viewRendersAfter[id].toInt() - viewRendersBefore[id].toInt();
            };
            // 区分owner推进、渲染请求（整帧墙钟）、真实视口绘制与场景提交；均不是屏幕刷新率。
            const QJsonObject convergence{{"ownerUpdateCalls", callCount("Host.Update")},
                {"renderBatchCalls", callCount("Host.Render")}, {"frameRenderCalls", callCount("Render.frame")},
                {"primaryRenderCalls", viewRenderCount("primary-3d")},
                {"sceneEpochBefore", sceneBefore ? QJsonValue(QString::number(sceneBefore->sceneEpoch)) : QJsonValue()},
                {"sceneEpochAfter", sceneAfter ? QJsonValue(QString::number(sceneAfter->sceneEpoch)) : QJsonValue()},
                {"elapsedToStableCheckMs", QString::number(checkpointClock.elapsed())}};
            QJsonArray viewports;
            for (const auto* widget : window.findChildren<QVTKOpenGLNativeWidget*>()) viewports.append(QJsonObject{
                {"id",widget->objectName()},{"width",widget->width()},{"height",widget->height()},
                {"devicePixelRatio",widget->devicePixelRatioF()},{"isVisible",widget->isVisible()}});
            const auto state = window.GetSession()->GetRenderViewState({"primary-3d"});
            // 仅在测试宿主保存阶段累计统计；绘制计时仍来自 Host 的实际 Render 返回。
            ExportJson(checkpointPath,{{"operationId",QString::number(id)},
                {"module",GetText(step,"module")},{"action",GetText(step,"action")},{"status",record["status"]},
                {"requestedUtc",requestedUtc},{"checkpointUtc",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
                {"elapsedToCheckpointMs",QString::number(checkpointClock.elapsed())},{"businessElapsedMs",record["elapsedMs"]},
                {"timingsBefore",timingsBefore},{"timingsAfter",timingsAfter},{"convergence",convergence},
                {"measurementsBefore",measurementsBefore},{"measurementsAfter",window.GetRecords().GetMeasurements()},
                {"viewports",viewports},{"isoThreshold",state ? QJsonValue(state->isoThreshold) : QJsonValue()},
                {"frameGuardChecked",step["checkSceneConsistency"].toBool()}});
            std::cout << "phase=" << GetText(step,"module").toStdString() << "." << GetText(step,"action").toStdString()
                << " event=complete businessMs=" << record["elapsedMs"].toString().toStdString() << std::endl;
        }
        if (step.contains("rendererAudit")) {
            const auto orangePixels = SaveRendererAudit(window, GetText(step, "rendererAudit"));
            if (step.contains("minimumOrangePixels")) Check(orangePixels >= GetNumber(step, "minimumOrangePixels"), "real surface overlay contributes visible orange pixels through the Host render path");
        }
    }
    previewWatch.stop();
    if (script["checkPartPreparation"].toBool()) {
        Check(preparingSamples > 0 && !hasHiddenSource, "observed pending part surface without hiding the source model");
        if (script.contains("partPreparationScreenshot")) Check(hasPreparationCapture, "pending part surface screenshot captured");
    }
    if(script["checkCylinderMouse"].toBool())CheckCropMouseInteraction(window,true);
    if (script["checkIdle"].toBool()) CheckIdle(window);
    if (script.contains("maximumUpdateFailures")) {
        const auto diagnostics = window.GetDiagnostics();
        Check(GetId(diagnostics["updateFailures"]) <= GetId(script["maximumUpdateFailures"]), "input transitions have bounded update failures without self-waking");
        Check(GetId(diagnostics["pendingUpdateFailures"]) == 0, "input transition finishes without pending update failures");
    }
}
}
std::uint64_t ClickPreparedAction(ModulePanel* panel,const QString& action,int timeoutMs)
{
    const auto module=panel->GetName();auto& records=panel->GetContext().records;
    // 导航与数据变更的页面状态异步刷新；仍检查真实按钮，不绕过入口直接发请求。
    const bool ready = Wait([&] {
        if(module=="Crop" && action=="Start") {
            const auto state=panel->GetObservedState();
            if(!panel->isVisible() || !state["framesReady"].toBool() || state["isBusy"].toBool()
                || !state["disabled"].toObject()["Start"].toString().isEmpty())return false;
            // worker 门铃可晚于最后一次按钮投影；等待自然更新，不主动 Observe，也不重发已拒绝的请求。
            // Start 能为新输入建文档，不要求旧文档的 appliedHead/renderedHead 相等。
            const auto& workflow=panel->GetContext().workflow;
            for(const auto& id:GetAllViews().viewIds)
                if(workflow.getRenderPending && workflow.getRenderPending(id))return false;
        }
        const auto* current = panel->findChild<QPushButton*>("action_" + action);
        const auto* menu = panel->findChild<QToolButton*>("moreOperations")->menu();
        const auto* command = menu->findChild<QAction*>("command_" + action);
        const auto* primary=panel->findChild<QPushButton*>("businessPrimary");
        const bool atPrimary=primary && primary->isVisible() && primary->isEnabled() && primary->property("businessAction")==action && !primary->property("usesOutput").toBool();
        const auto* next=panel->findChild<QPushButton*>("next_"+action);
        const auto* editor=panel->GetParameterEditor(action);
        const bool atNext=next && next->isVisible() && next->isEnabled() && (!editor || !editor->GetHasInputs());
        return atPrimary || atNext || (current && current->isEnabled() && (current->isVisible() || (command && command->isEnabled())));
    }, timeoutMs);
    if (!ready) std::cerr << "Button unavailable: " << module.toStdString() << '.' << action.toStdString() << '\n';
    Check(ready, "actual business button or classified menu command is available");
    auto* button = panel->findChild<QPushButton*>("action_" + action);
    auto* primary=panel->findChild<QPushButton*>("businessPrimary");
    const bool atPrimary=primary && primary->isVisible() && primary->isEnabled() && primary->property("businessAction")==action && !primary->property("usesOutput").toBool();
    auto* next=panel->findChild<QPushButton*>("next_"+action);
    const auto* editor=panel->GetParameterEditor(action);
    const bool atNext=next && next->isVisible() && next->isEnabled() && (!editor || !editor->GetHasInputs());
    Check(button && (atPrimary || atNext || button->isEnabled()), "actual business command is enabled");
    const auto id = static_cast<std::uint64_t>(records.GetRecords()["records"].toArray().size()) + 1;
    if(atPrimary)primary->click();
    else if(atNext)next->click();
    else if (button->isVisible()) button->click();
    else {
        auto* command = panel->findChild<QToolButton*>("moreOperations")->menu()->findChild<QAction*>("command_" + action);
        Check(command && command->isEnabled(), "direct command remains available in the classified menu");
        command->trigger();
    }
    const bool dispatched=Wait([&] { return !records.GetRecord(id).isEmpty(); },timeoutMs);
    if(!dispatched)std::cerr<<"ACTION DISPATCH MISSING: "<<module.toStdString()<<"."<<action.toStdString()
        <<" primary="<<(primary?primary->property("businessAction").toString().toStdString():"missing")
        <<" state="<<GetJsonText(panel->GetObservedState()).toStdString()<<std::endl;
    Check(dispatched,"actual command click creates its operation record");
    const auto record=records.GetRecord(id);
    Check(record["module"].toString()==module && record["action"].toString()==action,
        "actual command dispatch preserves the requested module and action");
    return id;
}
#if defined(MANUAL_WALL)
// 壁厚样本定位回归：现行工作台由原型页承载动作，直接派发同一页面动作入口；
// 校验 LocateMinimum/SelectSample 真实移动三向切片游标，并保留历史浏览/激活契约。
int RunWallWorkflow(TestWindow& window, const QString& directory)
{
    int result=0;
    try {
        Check(Wait([&]{return window.GetIsReady()||!window.GetFailure().isEmpty();}),"window initializes");
        Check(window.GetIsReady(),window.GetFailure().toStdString().c_str());
        Check(GetEnabled(window,"Wall") && GetEnabled(window,"Part") && GetEnabled(window,"Surface"),
            "wall workflow regression runs against the compiled Wall/Part/Surface pages");
        std::vector<float> data(32*32*32);
        for(int z=0;z<32;++z)for(int y=0;y<32;++y)for(int x=0;x<32;++x) {
            const auto distance=std::max({std::abs(x-15.5)-10,std::abs(y-15.5)-10,std::abs(z-15.5)-4});
            data[x+32*(y+32*z)]=static_cast<float>(500*(1-std::tanh(distance/0.7)));
        }
        const auto path=directory+"/wall-slab.raw";
        QFile file(path);Check(file.open(QIODevice::WriteOnly),"wall fixture opens");
        Check(file.write(reinterpret_cast<const char*>(data.data()),static_cast<qint64>(data.size()*sizeof(float)))==static_cast<qint64>(data.size()*sizeof(float)),"wall fixture writes");file.close();
        window.OpenRaw(path,{32,32,32},{1,1,1},{-31,-31,0},{},QStringLiteral("Float32"));
        Check(Wait([&]{return window.GetIsDataEvidenceReady();},20000),"wall fixture loads and activates through the real Data.Load protocol");
        GetComplete(window,Send(window,"Wall","Start"),"Rejected");
        const auto parts=GetComplete(window,Send(window,"Part","Start",{{"threshold",500.},{"minPartVoxels","1"}}),"Succeeded");
        GetComplete(window,Send(window,"Surface","GlobalAutomatic",{{"componentSelection","Largest"},{"initialIsoValue",500.},{"materialRange",QJsonArray{0.,1000.}},{"analysisRoi",""}}),"Succeeded");
        const auto local=GetComplete(window,Send(window,"Wall","Start",{{"maxBoundaryError",0.5},{"directionCount",1}}),"Succeeded");
        Check(local["result"].toObject()["validCount"].toString().toULongLong()>0
            && local["result"].toObject()["algorithmVersion"]=="wall-thickness-cuda-gray-ray-field-4",
            "local gray wall measurement accepts component-filtered sampling seeds");
        GetComplete(window,Send(window,"Wall","KeepResult",{{"graphRevision",local["result"].toObject()["result"]}}),"Succeeded");
        const auto surface=GetComplete(window,Send(window,"Surface","GlobalAutomatic",{{"componentSelection","All"},{"initialIsoValue",500.},{"materialRange",QJsonArray{0.,1000.}},{"analysisRoi",""}}),"Succeeded");
        const auto savedLabels=window.GetWorkflow().getPartLabels;
        const auto savedSurface=window.GetWorkflow().getMeasurementSurface;
        window.GetWorkflow().getPartLabels=[]{return DataRevisionRef{};};
        window.GetWorkflow().getMeasurementSurface=[]{return std::optional<MeasurementSurface>{};};
        const auto record=GetComplete(window,Send(window,"Wall","Start",{{"maxDistance",24.},{"sampleSpacing",1.},{"maxBoundaryError",0.5},{"directionCount",1},
            {"labels",parts["result"].toObject()["labelMap"]},{"mesh",surface["result"].toObject()["mesh"]},{"materialThreshold",500.}}),"Succeeded");
        window.GetWorkflow().getPartLabels=savedLabels;
        window.GetWorkflow().getMeasurementSurface=savedSurface;
        Check(record["parameters"].toObject()["labels"]==parts["result"].toObject()["labelMap"]
            && record["parameters"].toObject()["mesh"]==surface["result"].toObject()["mesh"],
            "wall reuses explicitly selected published inputs without latest-operation workflow aliases");
        const auto result=record["result"].toObject();
        Check(result["isDisplayReady"].toBool() && result["coverage"].toDouble()>=0.5
            && !result["minimum"].isNull() && std::abs(result["minimum"].toDouble()-8.)<=0.2,
            "manual wall entry measures the known 8 mm slab and creates its 3D display");
        const auto queried=GetComplete(window,Send(window,"Wall","Result"),"Observed")["result"].toObject();
        Check(queried["result"]==result["result"] && queried["sampleCount"]==result["sampleCount"],"wall query retains exact published result identity");
        // 定位契约：ThicknessSampleRequest 只移动样本白点，上位机必须把选中样本同步到三向切片游标。
        const auto wallFeature=std::dynamic_pointer_cast<WallThicknessHostFeature>(window.GetTestFeature("wall-thickness"));
        Check(wallFeature!=nullptr,"wall workflow borrows the attached public wall feature");
        const auto wallState=wallFeature->GetState();
        Check(GetRefText(wallState.result)==result["result"].toString(),"wall cursor regression uses the active measurement result");
        const auto snapshot=wallFeature->GetResult(wallState.result);
        bool minimumIndexValid=false;
        const auto minimumIndex=result["minimumSampleIndex"].toString().toULongLong(&minimumIndexValid);
        Check(minimumIndexValid && snapshot && snapshot->samples && minimumIndex<snapshot->samples->size(),"wall result exposes its minimum sample index");
        const auto& minimum=(*snapshot->samples)[static_cast<std::size_t>(minimumIndex)];
        Check(minimum.validity==ThicknessValidity::Valid
            && std::isfinite(minimum.source[0]) && std::isfinite(minimum.source[1]) && std::isfinite(minimum.source[2]),
            "minimum sample carries a valid finite model position");
        const auto source=snapshot->archive.input.source;
        const auto minimumWorld=window.GetWorkflow().getModelWorldPosition(source,minimum.source);
        auto awayWorld=minimumWorld;awayWorld[0]+=25.;
        const auto session=window.GetSession();
        bool awayDone=false;
        HostSessionSetRequest awayRequest;awayRequest.cursor=HostCursorParams{awayWorld,-1};
        Check(session->SendRequest(std::move(awayRequest),[&](HostResult hostResult){awayDone=hostResult.isSucceeded;}).status==HostAdmissionStatus::Accepted
            && Wait([&]{return awayDone;},2000),"cursor parks away from the minimum sample before locating");
        const auto beforeLocate=session->GetRenderViewState({"primary-3d"})->cursorWorld;
        Check(beforeLocate==awayWorld,"parked cursor equals the exactly requested world point");
        const auto located=GetComplete(window,Send(window,"Wall","LocateMinimum"),"Succeeded");
        const auto afterLocate=session->GetRenderViewState({"primary-3d"})->cursorWorld;
        Check(located["result"].toObject()["cursorLocateSucceeded"].toBool() && afterLocate==minimumWorld,
            "LocateMinimum moves the three-way slice cursor to the minimum sample world position");
        Check(afterLocate!=beforeLocate,"locating the minimum sample changes the slice cursor");
        std::optional<std::size_t> secondIndex;
        for(std::size_t i=0;i<snapshot->samples->size();++i) {
            const auto& candidate=(*snapshot->samples)[i];
            if(i==static_cast<std::size_t>(minimumIndex) || candidate.validity!=ThicknessValidity::Valid)continue;
            if(candidate.source==minimum.source)continue;
            secondIndex=i;break;
        }
        Check(secondIndex.has_value(),"wall result exposes a second valid sample for selection regression");
        const auto secondWorld=window.GetWorkflow().getModelWorldPosition(source,(*snapshot->samples)[*secondIndex].source);
        const auto selected=GetComplete(window,Send(window,"Wall","SelectSample",{{"sampleIndex",QString::number(*secondIndex)}}),"Succeeded");
        const auto afterSelect=session->GetRenderViewState({"primary-3d"})->cursorWorld;
        Check(selected["result"].toObject()["cursorLocateSucceeded"].toBool() && afterSelect==secondWorld && afterSelect!=afterLocate,
            "SelectSample moves the three-way slice cursor to the selected sample world position");
        const auto inputBeforeHistory=window.GetSession()->GetImageDescriptor()->dataRevision;
        const auto historical=local["result"].toObject()["result"].toString();
        GetComplete(window,Send(window,"Wall","Result",{{"result",historical}}),"Observed");
        auto* wall=window.GetModule("Wall");wall->Observe();
        Check(wall->GetObservedState()["viewedResult"]==historical,"history detail binds the selected result");
        GetComplete(window,Send(window,"Wall","ActivateViewed"),"Succeeded");
        Check(window.GetSession()->GetImageDescriptor()->dataRevision==inputBeforeHistory,"activating a wall history result preserves the global image input");
        GetComplete(window,Send(window,"Wall","SetEvaluation",{{"lower",7.},{"upper",9.},{"histogramRange",QJsonArray{0,24}}}),"Succeeded");
        wall->Observe();Check(wall->GetObservedState()["viewedResult"]!=historical && wall->GetObservedState()["viewedIsActive"].toBool(),"successful history evaluation selects its new result revision");
        for(const bool visible:{false,true})GetComplete(window,Send(window,"Wall","SetDisplay",{{"mode","Tolerance"},{"range",QJsonArray{0,24}},{"isVisible",visible}}),"Succeeded");
        GetComplete(window,Send(window,"Wall","SelectSample",{{"sampleIndex","0"}}),"Succeeded");
        wall->Observe();
        Check(FindNode(wall->GetSceneTree(),"wall-result:"+wall->GetObservedState()["result"].toString())!=nullptr,
            "wall scene contains the current visible result");
        Check(!FindNode(wall->GetSceneTree(),"published-graph") && FindNode(wall->GetCatalogTree(),"published-graph"),
            "wall scene objects exclude the independent published-result catalog");
        window.GetWorkflow().onNavigate("Wall","SetDisplay",{});QCoreApplication::processEvents();GrabWindow(window).save("wall-manual-ui.png");
        // Stage-11.5 靶向回归：以下三项都按对象树的真实动作入口派发，覆盖
        // “左树勾选/右键 → ObjectBrowser::SendObjectAction → TestWindow 分派”链路。
        auto* objects=window.GetObjectBrowserForTest();
        auto* objectsTree=window.findChild<QTreeWidget*>("workbenchObjects");
        Check(objects && objectsTree,"object browser exposes the tree-action regression entry");
        const auto findNodeIf=[&](const std::function<bool(const QJsonObject&)>& hit) -> QTreeWidgetItem* {
            for(QTreeWidgetItemIterator it(objectsTree);*it;++it)
                if(hit((*it)->data(0,Qt::UserRole).toJsonObject()))return *it;
            return nullptr;
        };
        const auto lastRecord=[&](const QString& module,const QString& action) {
            const auto records=window.GetRecords().GetRecords()["records"].toArray();
            for(auto it=records.constEnd();it!=records.constBegin();){const auto value=(*--it).toObject();
                if(value["module"]==module && value["action"]==action)return value;}
            return QJsonObject{};
        };

        // ② 正式表面显隐：先进入表面页让投影包含正式表面，再切到壁厚页操作左树，
        // 复现“非表面页勾选眼睛”的场景；勾选状态必须立即与后端显隐一致。
        window.GetWorkflow().onNavigate("Surface","GlobalAutomatic",{});QCoreApplication::processEvents();
        auto* surfacePanel=window.GetModule("Surface");
        surfacePanel->Observe(false);surfacePanel->RefreshWorkflow();
        GetComplete(window,Send(window,"Wall","Result"),"Observed");
        auto* surfaceRow=findNodeIf([](const QJsonObject& node) {
            return node["kind"]==QStringLiteral("surface") && node["isVisible"].isBool()
                && !node["patches"].toObject()["Visibility"].toObject()["generation"].toString().isEmpty();
        });
        Check(surfaceRow!=nullptr,"formal surface row exists in the object tree");
        const auto surfaceNode=surfaceRow->data(0,Qt::UserRole).toJsonObject();
        const auto surfaceId=surfaceNode["id"].toString();
        const auto surfaceGeneration=surfaceNode["patches"].toObject()["Visibility"].toObject()["generation"].toString();
        Check(surfaceRow->checkState(0)==Qt::Checked,"formal surface row starts checked");
        window.GetWorkflow().onNavigate("Wall","SetDisplay",{});QCoreApplication::processEvents();
        Check(window.ActivePanel()==window.GetModule("Wall"),"surface eye regression runs outside the surface page");
        const auto surfaceVisible=[&](bool expected) {
            surfacePanel->Observe(false);
            for(const auto& value:surfacePanel->GetObservedState()["surfaceResults"].toArray()) {
                const auto result=value.toObject();
                if(result["generation"].toString()==surfaceGeneration)return result["isVisible"].toBool()==expected;
            }
            return false;
        };
        surfaceRow->setCheckState(0,Qt::Unchecked);
        Check(Wait([&] {
            auto* row=findNodeIf([&](const QJsonObject& node) { return node["id"]==surfaceId; });
            return row && row->checkState(0)==Qt::Unchecked && surfaceVisible(false);
        },8000),"hiding a formal surface clears the tree checkbox immediately without leaving the page");
        auto* surfaceRowShown=findNodeIf([&](const QJsonObject& node) { return node["id"]==surfaceId; });
        Check(surfaceRowShown!=nullptr,"surface row stays current after the hide refresh");
        surfaceRowShown->setCheckState(0,Qt::Checked);
        Check(Wait([&] {
            auto* row=findNodeIf([&](const QJsonObject& node) { return node["id"]==surfaceId; });
            return row && row->checkState(0)==Qt::Checked && surfaceVisible(true);
        },8000),"showing a formal surface restores the tree checkbox immediately without leaving the page");

        // ③ 零件整批与逐件显隐：目录状态修订会以 edit-catalog 结果集写入数据图，
        // 但对象树只保留当前零件目录，历史分割结果不再投影；每个具体零件行都必须
        // 带复选框，且不依赖该行是当前选中行即可独立驱动显隐。
        window.GetWorkflow().onNavigate("Part","Catalog",{});QCoreApplication::processEvents();
        auto* partPanel=window.GetModule("Part");
        partPanel->Observe(false);partPanel->RefreshWorkflow();
        GetComplete(window,Send(window,"Part","Catalog"),"Observed");
        auto* batchRow=findNodeIf([](const QJsonObject& node) {
            return node["kind"]==QStringLiteral("part-batch")
                && node["actions"].toArray().contains(QStringLiteral("SetBatchVisible"));
        });
        Check(batchRow!=nullptr,"part batch row exposes batch visibility");
        const auto batchNode=batchRow->data(0,Qt::UserRole).toJsonObject();
        const auto batchId=batchNode["id"].toString();
        const auto hasPartHistory=[&] {
            return findNodeIf([](const QJsonObject& node) {
                return node["kind"]==QStringLiteral("part-history")
                    || node["title"].toString().startsWith(QStringLiteral("历史分割结果"));
            })!=nullptr;
        };
        Check(!hasPartHistory(),"object tree projects no historical segmentation results");
        const auto partRows=[&] {
            QList<QTreeWidgetItem*> rows;
            auto* batch=findNodeIf([&](const QJsonObject& node) { return node["id"]==batchId; });
            if(batch)for(int index=0;index<batch->childCount();++index){
                auto* leaf=batch->child(index);
                if(leaf->data(0,Qt::UserRole).toJsonObject()["kind"].toString()==QStringLiteral("part"))
                    rows.append(leaf);
            }
            return rows;
        };
        const auto partVisible=[&](const QJsonObject& binding) {
            partPanel->Observe(false);
            for(const auto& value:partPanel->GetObservedState()["parts"].toArray()) {
                const auto part=value.toObject();
                if(part["binding"].toObject()==binding)return part["visible"].toBool(true);
            }
            return false;
        };
        const auto partRowsBound=[&] {
            auto* batch=findNodeIf([&](const QJsonObject& node) { return node["id"]==batchId; });
            if(!batch||batch->childCount()==0)return false;
            int parts=0;
            for(int index=0;index<batch->childCount();++index){
                auto* leaf=batch->child(index);
                const auto node=leaf->data(0,Qt::UserRole).toJsonObject();
                if(node["kind"].toString()!=QStringLiteral("part"))continue;
                ++parts;
                if(!(leaf->flags()&Qt::ItemIsUserCheckable))return false;
                if(!node["binding"].isObject()
                    || !node["actions"].toArray().contains(QStringLiteral("SetPartVisible")))return false;
                if(leaf->checkState(0)!=(node["partVisible"].toBool(true)?Qt::Checked:Qt::Unchecked))return false;
            }
            return parts>0;
        };
        Check(partRowsBound(),"every projected part row carries a checkbox bound to its catalog visibility");
        batchRow->setCheckState(0,Qt::Unchecked);
        const auto batchRecord=Wait([&] {
            const auto record=lastRecord(QStringLiteral("Part"),QStringLiteral("SetBatchVisible"));
            return record["isTerminal"].toBool() && record["status"]==QStringLiteral("Succeeded");
        },8000);
        Check(batchRecord,"batch eye visibility reaches a succeeded terminal");
        const auto batch=lastRecord(QStringLiteral("Part"),QStringLiteral("SetBatchVisible"));
        Check(batch["result"].toObject()["changed"].toInt()>0,"batch eye actually changes member visibility");
        const auto batchMembersHidden=[&] {
            auto* row=findNodeIf([&](const QJsonObject& node) { return node["id"]==batchId; });
            if(!row || row->checkState(0)!=Qt::Unchecked)return false;
            for(int index=0;index<row->childCount();++index){
                const auto member=row->child(index)->data(0,Qt::UserRole).toJsonObject();
                if(member["kind"].toString()!=QStringLiteral("part"))continue;
                if(member["partVisible"].toBool(true))return false;
                if(row->child(index)->checkState(0)!=Qt::Unchecked)return false;
            }
            return true;
        };
        Check(Wait(batchMembersHidden,8000),"batch eye leaves its row and every member checkbox unchecked");
        const auto editCatalogPresent=[&] {
            for(const auto& value:window.GetWorkflow().getPublishedGraph()["nodes"].toArray()) {
                const auto node=value.toObject();
                if(node["type"]==QStringLiteral("org.mvvcvtk.part-segmentation.result-set")
                    && node["producer"]==QStringLiteral("part-segmentation")
                    && node["operation"]==QStringLiteral("edit-catalog"))return true;
            }
            return false;
        };
        Check(Wait([&] { return editCatalogPresent(); },8000),
            "catalog revision is committed to the data graph by the visibility toggle");
        GetComplete(window,Send(window,"Part","Catalog"),"Observed");
        Check(Wait([&] { return !hasPartHistory(); },8000),
            "pure visibility toggle adds no segmentation history entry");
        // 整批恢复全显示后，清空选中并直接切换具体零件行：动作必须携带该行绑定。
        auto* batchShown=findNodeIf([&](const QJsonObject& node) { return node["id"]==batchId; });
        Check(batchShown!=nullptr,"batch row stays current after its visibility refresh");
        batchShown->setCheckState(0,Qt::Checked);
        Check(Wait([&] {
            const auto record=lastRecord(QStringLiteral("Part"),QStringLiteral("SetBatchVisible"));
            return record["isTerminal"].toBool() && record["status"]==QStringLiteral("Succeeded")
                && record["parameters"].toObject()["isVisible"].toBool();
        },8000),"batch eye restores every member to visible");
        Check(Wait([&] {
            auto* row=findNodeIf([&](const QJsonObject& node) { return node["id"]==batchId; });
            if(!row||row->checkState(0)!=Qt::Checked)return false;
            for(int index=0;index<row->childCount();++index){
                const auto member=row->child(index)->data(0,Qt::UserRole).toJsonObject();
                if(member["kind"].toString()==QStringLiteral("part")
                    && row->child(index)->checkState(0)!=Qt::Checked)return false;
            }
            return true;
        },8000),"batch restore rechecks every member row");
        objectsTree->clearSelection();
        QCoreApplication::processEvents();
        auto rows=partRows();
        Check(!rows.isEmpty(),"part batch projects individual part rows for the visibility regression");
        auto* firstPartRow=rows.first();
        const auto firstNode=firstPartRow->data(0,Qt::UserRole).toJsonObject();
        const auto firstBinding=firstNode["binding"].toObject();
        const auto firstRowId=firstNode["id"].toString();
        Check(!firstPartRow->isSelected(),"individual part visibility does not rely on row selection");
        Check(firstPartRow->checkState(0)==Qt::Checked,"the individual regression starts from a checked part");
        firstPartRow->setCheckState(0,Qt::Unchecked);
        Check(Wait([&] {
            const auto record=lastRecord(QStringLiteral("Part"),QStringLiteral("SetPartVisible"));
            const auto parameters=record["parameters"].toObject();
            return record["isTerminal"].toBool() && record["status"]==QStringLiteral("Succeeded")
                && parameters["target"].toObject()==firstBinding
                && parameters["isVisible"]==QJsonValue(false);
        },8000),"an unselected part row dispatches SetPartVisible with its exact binding");
        Check(Wait([&] {
            auto* row=findNodeIf([&](const QJsonObject& node) { return node["id"]==firstRowId; });
            return row && row->checkState(0)==Qt::Unchecked && !partVisible(firstBinding);
        },8000),"the part checkbox and backend presentation stay in sync");
        rows=partRows();
        if(rows.size()>1){
            auto* secondPartRow=rows.at(1);
            const auto secondNode=secondPartRow->data(0,Qt::UserRole).toJsonObject();
            const auto secondBinding=secondNode["binding"].toObject();
            const auto secondRowId=secondNode["id"].toString();
            Check(!secondPartRow->isSelected(),"the second part row is independent of the selection");
            Check(secondPartRow->checkState(0)==Qt::Checked,"the second part row starts checked");
            secondPartRow->setCheckState(0,Qt::Unchecked);
            Check(Wait([&] {
                const auto record=lastRecord(QStringLiteral("Part"),QStringLiteral("SetPartVisible"));
                return record["isTerminal"].toBool() && record["status"]==QStringLiteral("Succeeded")
                    && record["parameters"].toObject()["target"].toObject()==secondBinding;
            },8000),"a second unselected part row toggles its own binding");
            Check(Wait([&] {
                auto* row=findNodeIf([&](const QJsonObject& node) { return node["id"]==secondRowId; });
                return row && row->checkState(0)==Qt::Unchecked && !partVisible(secondBinding);
            },8000),"the second part row follows its own independent visibility");
        }
        Check(Wait([&] {
            auto* row=findNodeIf([&](const QJsonObject& node) { return node["id"]==batchId; });
            if(!row)return false;
            partPanel->Observe(false);
            int total=0,visible=0;
            for(const auto& value:partPanel->GetObservedState()["parts"].toArray()){
                ++total;
                if(value.toObject()["visible"].toBool(true))++visible;
            }
            const auto expected=visible==0?Qt::Unchecked:visible==total?Qt::Checked:Qt::PartiallyChecked;
            return total>0 && row->checkState(0)==expected;
        },8000),"batch tri-state aggregates the individually toggled parts exactly");
        // 重新分割：只保留当前目录，新的零件集恢复全显示，下游标签仍指向当前结果。
        GetComplete(window,Send(window,"Part","Start",{{"threshold",500.},{"minPartVoxels","2"}}),"Succeeded");
        partPanel->Observe(false);partPanel->RefreshWorkflow();
        GetComplete(window,Send(window,"Part","Catalog"),"Observed");
        Check(Wait([&] {
            if(hasPartHistory())return false;
            // 批次直接挂在零件目录下：目录层不再有“全部零件”节点。
            QTreeWidgetItem* batch=nullptr;
            int batchCount=0;
            for(QTreeWidgetItemIterator it(objectsTree);*it;++it)
                if((*it)->data(0,Qt::UserRole).toJsonObject()["kind"].toString()
                        ==QStringLiteral("part-batch")){batch=*it;++batchCount;}
            if(batchCount!=1||!batch||batch->childCount()==0||batch->checkState(0)!=Qt::Checked)
                return false;
            for(int index=0;index<batch->childCount();++index)
                if(batch->child(index)->data(0,Qt::UserRole).toJsonObject()["kind"].toString()
                        ==QStringLiteral("part") && batch->child(index)->checkState(0)!=Qt::Checked)
                    return false;
            return true;
        },8000),"re-segmentation keeps only the current catalog with every part checked");
        const auto currentPartState=partPanel->GetObservedState();
        Check(currentPartState["hasCurrentParts"].toBool()
            && GetRefText(window.GetWorkflow().getPartLabels())==currentPartState["labelMap"].toString(),
            "downstream part-label consumers still bind the current segmentation result");

        // 图例跨页保持与显隐联动：结果可见时切换页面色带不消失；关闭图例或
        // 隐藏结果时色带同步收起，恢复后重新出现。放在历史激活/评估之后，
        // 避免额外的显示请求穿插历史结果激活的显示代次。
        const auto countVisibleScalarBars = [&window] {
            int count = 0;
            const auto session = window.GetSession();
            if (!session) return count;
            for (const auto& endpoint : session->GetRenderViewEndpoints()) {
                if (!endpoint.renderer) continue;
                auto* props = endpoint.renderer->GetViewProps(); props->InitTraversal();
                while (auto* prop = props->GetNextProp())
                    if (auto* bar = vtkScalarBarActor::SafeDownCast(prop); bar && bar->GetVisibility()) ++count;
            }
            return count;
        };
        Check(Wait([&]{ return countVisibleScalarBars() > 0; }, 10000), "wall result exposes a visible legend");
        window.ShowPage(QStringLiteral("display")); QCoreApplication::processEvents();
        Check(Wait([&]{ return countVisibleScalarBars() > 0; }, 10000), "wall legend persists on the display page");
        window.ShowPage(QStringLiteral("wall")); QCoreApplication::processEvents();
        auto* wallPanel = window.GetModule(QStringLiteral("Wall"));
        auto legendParams = wallPanel->getColorParameters ? wallPanel->getColorParameters() : QJsonObject{};
        if (legendParams.isEmpty()) legendParams = wallPanel->GetActionParameters(QStringLiteral("SetDisplay"));
        legendParams["hasLegend"] = false;
        GetComplete(window, Send(window, "Wall", "SetDisplay", legendParams), "Succeeded");
        Check(Wait([&]{ return countVisibleScalarBars() == 0; }, 10000), "wall legend switch hides the scalar bar");
        legendParams["hasLegend"] = true;
        GetComplete(window, Send(window, "Wall", "SetDisplay", legendParams), "Succeeded");
        Check(Wait([&]{ return countVisibleScalarBars() > 0; }, 10000), "wall legend switch restores the scalar bar");
        legendParams["isVisible"] = false;
        GetComplete(window, Send(window, "Wall", "SetDisplay", legendParams), "Succeeded");
        Check(Wait([&]{ return countVisibleScalarBars() == 0; }, 10000), "hiding the wall result hides the scalar bar");
        legendParams["isVisible"] = true;
        GetComplete(window, Send(window, "Wall", "SetDisplay", legendParams), "Succeeded");
        Check(Wait([&]{ return countVisibleScalarBars() > 0; }, 10000), "showing the wall result restores the scalar bar");
        // ① 壁厚结果右键清除：必须真正提交 Wall.Clear，并立即把壁厚节点撤出对象树。
        window.GetWorkflow().onNavigate("Wall","SetDisplay",{});QCoreApplication::processEvents();
        wall->Observe(false);wall->RefreshWorkflow();
        GetComplete(window,Send(window,"Wall","Result"),"Observed");
        const auto activeWall="published:"+wall->GetObservedState()["activeResult"].toString();
        Check(Wait([&] {
            return findNodeIf([&](const QJsonObject& node) { return node["id"]==activeWall; })!=nullptr;
        },8000),"active wall result row exists before the tree clear");
        auto* wallRow=findNodeIf([&](const QJsonObject& node) { return node["id"]==activeWall; });
        const auto wallSource=wallRow->data(0,Qt::UserRole).toJsonObject()["sourceDatasetId"].toString();
        const auto reportOptions=[&] {
            QStringList entries;
            for(auto* combo:window.findChildren<QComboBox*>(QStringLiteral("right-show-results")))
                for(int index=0;index<combo->count();++index)entries.append(combo->itemText(index));
            return entries;
        };
        window.ShowPage(QStringLiteral("results"));QCoreApplication::processEvents();
        const auto reportBefore=reportOptions();
        window.ShowPage(QStringLiteral("wall"));QCoreApplication::processEvents();
        QTimer answerClear;
        bool clearAsked=false;
        QObject::connect(&answerClear,&QTimer::timeout,&answerClear,[&] {
            if(auto* box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                clearAsked=true;
                if(auto* yes=box->button(QMessageBox::Yes))yes->click();
            }
        });
        answerClear.start(20);
        objects->onAction(QStringLiteral("Wall"),QStringLiteral("Clear"),
            QJsonObject{{"$sourceDatasetId",wallSource},{"$objectId",activeWall}});
        answerClear.stop();
        Check(clearAsked,"wall result tree clear asks for confirmation");
        Check(Wait([&] {
            const auto record=lastRecord(QStringLiteral("Wall"),QStringLiteral("Clear"));
            return record["isTerminal"].toBool() && record["status"]==QStringLiteral("Succeeded");
        },8000),"wall result tree clear reaches a succeeded backend action");
        Check(Wait([&] {
            return findNodeIf([&](const QJsonObject& node) { return node["id"]==activeWall; })==nullptr;
        },8000),"wall result row leaves the object tree immediately after the tree clear");
        // 报告页“查看结果”下拉只列真实测量记录：清除是管理动作，历史测量条目保留，
        // 当前业务结果与对象树节点消失。把两组条目写入回执供操作手册核对。
        window.ShowPage(QStringLiteral("results"));QCoreApplication::processEvents();
        const auto reportAfter=reportOptions();
        window.ShowPage(QStringLiteral("wall"));QCoreApplication::processEvents();
        std::cout<<"REPORT_VIEW_RESULTS before="<<reportBefore.join('|').toStdString()
                 <<" after="<<reportAfter.join('|').toStdString()<<std::endl;
        wall->Observe();Check(wall->GetObservedState()["activeResult"].toString().isEmpty() && !wall->GetObservedState()["viewedIsActive"].toBool(),
            "wall clear removes activation while retained historical results remain readable");
    } catch(const std::exception& error) {
        std::cerr<<"FAIL: "<<error.what()<<std::endl;
        GrabWindow(window).save("wall-workflow-failure.png");
        result=1;
    }
    return result;
}
#endif
int StartTestCase(TestWindow& window, const QString& path, const QString& recordPath)
{
    int result = 0,shutdownTimeoutMs=30000;
    try {
        Check(Wait([&] { return window.GetIsReady() || !window.GetFailure().isEmpty(); }), "window initializes");
        Check(window.GetIsReady(), window.GetFailure().toStdString().c_str());
        Check(window.findChild<QLabel*>("businessMeasurements") != nullptr, "manual business measurements panel exists");
        Check(window.GetRecords().GetMeasurements()["memory"].toObject()["available"].toBool(), "OS process resource measurement is available");
        StartSequence(window, path,shutdownTimeoutMs);
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << std::endl; GrabWindow(window).save("scene-ui-failure.png"); result = 1; }
    const auto businessDiagnostics = window.GetDiagnostics();
    QElapsedTimer stopClock; stopClock.start(); int stopAttempts = 0;
    const bool stopped = Wait([&] { ++stopAttempts; return window.StopSession(); },shutdownTimeoutMs);
    if (!stopped) { std::cerr << "FAIL: Stop remains pending" << std::endl; result = 1; }
    try { if (!recordPath.isEmpty()) { auto records = window.GetRecords().GetRecords(); records["resources"] = window.GetWorkflow().resources.GetJson(); records["hostDiagnostics"] = window.GetDiagnostics();
        records["businessDiagnostics"] = businessDiagnostics;
        records["shutdown"] = QJsonObject{{"isStopped", stopped}, {"elapsedMs", QString::number(stopClock.elapsed())}, {"attempts", stopAttempts}};
        ExportJson(recordPath, records); } }
    catch (const std::exception& error) { std::cerr << error.what() << std::endl; result = 1; }
    return result;
}
int StartCaptureConsistencyTest(TestWindow& window,const QString& output,const QString& recordPath)
{
    int result=0;QJsonArray checks;QString attemptOutput,recordOutput;
    constexpr int timeoutMs=30000; // 合成守卫的失效探测期限，不改变真实业务等待语义。
    try {
        Check(Wait([&]{return window.GetIsReady()||!window.GetFailure().isEmpty();},timeoutMs)&&window.GetIsReady(),
            "capture guard window initializes");
        Check(!output.isEmpty()&&QDir().mkpath(output),"capture guard output root is available");
        quint64 attempt=1;
        do {attemptOutput=QDir(output).filePath(QString("attempt-%1").arg(attempt++,2,10,QLatin1Char('0')));}
        while(QFileInfo::exists(attemptOutput));
        Check(QDir().mkdir(attemptOutput),"capture guard preserves previous attempts and creates a fresh attempt");
        recordOutput=recordPath.isEmpty()?QDir(attemptOutput).filePath("record.json"):recordPath;
        Check(!QFileInfo::exists(recordOutput),"capture guard record belongs to this fresh attempt");
        std::cout<<"CAPTURE_ATTEMPT: "<<attemptOutput.toStdString()<<std::endl;
        const auto load=[&](bool second) {
            std::array<float,64> values{};
            for(int z=0;z<4;++z)for(int y=0;y<4;++y)for(int x=0;x<4;++x)
                values[x+4*(y+4*z)]=(second?(x<2&&z<3):(x>=1&&x<=2&&y>=1&&y<=2&&z>=1&&z<=2))?1000.f:0.f;
            const auto path=QDir(attemptOutput).filePath(second?"input-b.raw":"input-a.raw");QFile file(path);
            Check(file.open(QIODevice::WriteOnly|QIODevice::NewOnly)
                &&file.write(reinterpret_cast<const char*>(values.data()),sizeof(values))==qint64(sizeof(values)),"capture guard writes its independent 4 cubed fixture");
            file.close();
            // Load 动作处理函数要求 valueType；该字段不在 SetParameterPatch 的表单模式里，
            // 与手动测试台 OpenRaw 相同，先在面板上应用其余参数，再直接带上 valueType 发送。
            auto* panel=window.GetModule("Data");
            panel->SetParameterPatch("Load",{{"filePath",path},{"dimensions",QJsonArray{4,4,4}},
                {"spacingLPS",QJsonArray{1.,1.,1.}},{"originLPS",QJsonArray{0.,0.,0.}},
                {"directionLPS",QJsonArray{1.,0.,0.,0.,1.,0.,0.,0.,1.}},
                {"datasetId",second?"capture-b":"capture-a"},{"sourceDigest",""},{"evidenceKind","synthetic-capture-guard"}});
            auto loadParams=panel->GetParameters();
            loadParams["valueType"]="Float32";
            GetComplete(window,panel->SendAction("Load",loadParams),"Succeeded",timeoutMs);
            return window.GetSession()->GetImageDescriptor()->dataRevision;
        };
        const auto first=load(false),second=load(true);
        const auto original=HostInternal::GetSessionSnapshot(*window.GetSession())->scenes.front();
        auto changedScene=original;changedScene.scene.camera->position[0]+=.5;
        Check(changedScene.scene.presentationRevision==original.scene.presentationRevision&&GetCaptureScene(changedScene)!=GetCaptureScene(original),
            "camera-only changes invalidate a capture even with unchanged presentation revision");
        changedScene=original;++changedScene.renderedEpoch;
        Check(GetCaptureScene(changedScene)!=GetCaptureScene(original),"draw epoch changes invalidate a capture group");
        changedScene=original;changedScene.scene.inputs.push_back({"capture-guard",first});
        Check(GetCaptureScene(changedScene)!=GetCaptureScene(original),"exact scene input changes invalidate a capture group");
        changedScene=original;changedScene.scene.displays.push_back({original.scene.id,"capture-guard","overlay",first,{"capture-guard",1,1}});
        Check(GetCaptureScene(changedScene)!=GetCaptureScene(original),"feature overlay changes invalidate a capture with unchanged presentation revision");
        const auto select=[&](DataRevisionRef revision) {
            GetComplete(window,Send(window,"Data","Select",{{"revision",GetRefText(revision)},{"expectedBindingRevision","current"}}),"Succeeded",timeoutMs);
            Check(Wait([&]{return GetBusinessCaptureState(window).has_value();},timeoutMs),"capture guard selection reaches the real four rendered views");
        };
        for(const bool bindingOnly:{true,false}) {
            select(first);
            const auto before=*window.GetSession()->GetImageDescriptor();
            bool changed=false;std::array<int,4> grabs{};
            const auto folder=QDir(attemptOutput).filePath(bindingOnly?"binding-switch":"data-switch");
            SaveBusinessCapture(window,folder,{{"stageLabel",bindingOnly?"same-data-new-binding":"new-data-binding"},{"timeoutMs",timeoutMs}},0,[&](int index) {
                ++grabs.at(index);
                if(index==1&&!changed){changed=true;select(second);if(bindingOnly)select(first);}
            });
            const auto after=*window.GetSession()->GetImageDescriptor();const auto capture=LoadJson(QDir(folder).filePath("capture.json"));
            checks.append(QJsonObject{{"kind",bindingOnly?"same-data-new-binding":"new-data-binding"},{"capture",folder},
                {"frameGrabs",GetValues(grabs)},{"beforeBindingRevision",QString::number(before.bindingRevision)},
                {"afterBindingRevision",QString::number(after.bindingRevision)}});
            Check(changed&&after.dataRevision==(bindingOnly?first:second)&&after.bindingRevision!=before.bindingRevision,
                "capture guard changes the real public input binding between the first and second image");
            Check(std::all_of(grabs.begin(),grabs.end(),[](int count){return count>=2;}),"unstable four-image group is discarded and all images are retaken");
            Check(capture["expectedDataRevision"]==GetRefText(after.dataRevision)
                &&capture["expectedBindingRevision"]==QString::number(after.bindingRevision),"published capture uses the successful group input and binding");
            const auto current=GetBusinessCaptureState(window);
            Check(current&&capture["scenes"]==current->value("scenes")&&capture["sessionGeneration"]==current->value("sessionGeneration"),
                "published metadata is the same verified public scene snapshot as the images");
            for(const auto file:capture["views"].toArray()) {
                const auto row=file.toObject();const QImage saved(QDir(folder).filePath(row["file"].toString()));
                auto* widget=window.findChild<QVTKOpenGLNativeWidget*>(row["view"].toString());
                Check(widget&&!saved.isNull()
                    &&saved.convertToFormat(QImage::Format_RGBA8888)==widget->grabFramebuffer().convertToFormat(QImage::Format_RGBA8888),
                    "every saved view equals its stable actual framebuffer");
            }
            bool rejected=false;try{SaveBusinessCapture(window,folder,{{"timeoutMs",timeoutMs}},0);}catch(...){rejected=true;}
            Check(rejected&&LoadJson(QDir(folder).filePath("capture.json"))==capture,"capture refuses to overwrite an existing completed group");
        }
        // 纯状态 Feature 通过真正的公开快照投影，不提交输入、场景或绘制变化。
        class CaptureStateFeature final : public HostFeature, public FeatureInternal::OperationStateProvider {
        public:
            HostInternal::FeatureOperationState state{{"capture-state-guard",0,1},1,HostInternal::FeatureRunStatus::Succeeded,{}, {},1.};
            std::string_view GetFeatureId() const noexcept override {return "capture-state-guard";}
            std::vector<HostInternal::FeatureOperationState> GetOperationStates() const override {return {state};}
            bool AttachHost(const HostFeatureContext& context) override {
                state.operation.attachmentId=context.host->GetAttachmentId();
                return FeatureInternal::RegisterOperationStateProvider(this,state.operation.attachmentId,this);
            }
            bool DetachHost() override {
                FeatureInternal::UnregisterOperationStateProvider(this,state.operation.attachmentId);
                state.operation.attachmentId=0;
                return true;
            }
            bool OnHostTick() override {return false;}
        };
        const auto feature=std::make_shared<CaptureStateFeature>();
        Check(window.GetSession()->AttachFeature(feature),"capture guard attaches a public state-only Feature fixture");
        select(first);
        const auto verifyImages=[&](const QString& folder) {
            const auto capture=LoadJson(QDir(folder).filePath("capture.json"));
            for(const auto file:capture["views"].toArray()) {
                const auto row=file.toObject();const QImage saved(QDir(folder).filePath(row["file"].toString()));
                auto* widget=window.findChild<QVTKOpenGLNativeWidget*>(row["view"].toString());
                Check(widget&&!saved.isNull()&&saved.convertToFormat(QImage::Format_RGBA8888)
                    ==widget->grabFramebuffer().convertToFormat(QImage::Format_RGBA8888),
                    "state guard saved view equals its stable actual framebuffer");
            }
            return capture;
        };
        for(const QString kind:{QString("identity"),QString("revision"),QString("status"),QString("stable")}) {
            Check(Wait([&]{return GetBusinessCaptureState(window).has_value();},timeoutMs),"state-only guard starts from settled actual views");
            const auto before=*GetBusinessCaptureState(window);bool changed=false;std::array<int,4> grabs{};
            const auto folder=QDir(attemptOutput).filePath("feature-"+kind);
            SaveBusinessCapture(window,folder,{{"stageLabel","feature-"+kind},{"timeoutMs",timeoutMs}},0,[&](int index) {
                ++grabs.at(index);
                if(index!=1||changed||kind=="stable")return;
                changed=true;
                if(kind=="identity")++feature->state.operation.requestId;
                else if(kind=="revision")++feature->state.stateRevision;
                else feature->state.status=HostInternal::FeatureRunStatus::Ready;
                const auto after=GetBusinessCaptureState(window);
                Check(after&&after->value("scenes")==before["scenes"]
                    &&after->value("graphCommitId")==before["graphCommitId"]
                    &&after->value("expectedDataRevision")==before["expectedDataRevision"]
                    &&after->value("expectedBindingRevision")==before["expectedBindingRevision"],
                    "Feature-only fixture preserves actual data, binding, scenes and cameras");
            });
            Check(std::all_of(grabs.begin(),grabs.end(),[&](int count){return kind=="stable"?count==1:count>=2;}),
                "Feature state change discards every image while the stable positive captures once");
            const auto capture=verifyImages(folder);bool matched=false;
            for(const auto value:capture["operations"].toArray()) {
                const auto operation=value.toObject();
                if(operation["feature"]!="capture-state-guard")continue;
                matched=operation["attachmentId"]==QString::number(feature->state.operation.attachmentId)
                    &&operation["requestId"]==QString::number(feature->state.operation.requestId)
                    &&operation["stateRevision"]==QString::number(feature->state.stateRevision)
                    &&operation["status"].toInt()==int(feature->state.status);
            }
            Check(matched,"successful capture records the exact public Feature identity, revision and status");
            checks.append(QJsonObject{{"kind","feature-"+kind},{"capture",folder},{"frameGrabs",GetValues(grabs)}});
        }
        Check(window.GetSession()->DetachFeature(*feature),"capture state-only fixture detaches normally");
#if defined(MANUAL_ROI)
        // 只注入观察层的单次忙状态，验证 helper 的三个检查点；不冒充真实 ROI 运算验收。
        auto* roi=window.GetModule("Roi");Check(roi&&bool(roi->onObserve),"ROI readiness guard uses the existing observed-state path");
        for(const QString field:{QString("isSaving"),QString("isComputing"),QString("displayStatus")}) {
            bool armed=false,changed=false;int busyObservations=0;std::array<int,4> grabs{};
            const auto originalObserve=roi->onObserve;
            struct RestoreObserve final {ModulePanel* panel;std::function<void()> callback;
                ~RestoreObserve(){panel->onObserve=std::move(callback);}} restore{roi,originalObserve};
            roi->onObserve=[&] {
                originalObserve();if(!armed)return;
                auto state=roi->GetObservedState();
                state[field]=field=="displayStatus"?QJsonValue(0):QJsonValue(true);
                roi->SetState(state);armed=false;++busyObservations;
            };
            Check(Wait([&]{return GetBusinessCaptureState(window).has_value();},timeoutMs),"ROI observed-state guard starts from settled actual views");
            const auto before=*GetBusinessCaptureState(window);const auto folder=QDir(attemptOutput).filePath("roi-"+field);
            SaveBusinessCapture(window,folder,{{"stageLabel","roi-"+field},{"waitForRoiDisplay",true},{"timeoutMs",timeoutMs}},0,[&](int index) {
                ++grabs.at(index);if(index!=1||changed)return;changed=true;armed=true;
                const auto after=GetBusinessCaptureState(window);
                Check(after&&after->value("scenes")==before["scenes"]
                    &&after->value("expectedDataRevision")==before["expectedDataRevision"]
                    &&after->value("expectedBindingRevision")==before["expectedBindingRevision"],
                    "ROI observed-state fixture preserves actual input, binding, scene and camera");
            });
            Check(changed&&busyObservations==1&&std::all_of(grabs.begin(),grabs.end(),[](int count){return count>=2;}),
                "ROI saving, computing or display readiness change discards and retakes the whole group");
            verifyImages(folder);
            checks.append(QJsonObject{{"kind","roi-"+field},{"capture",folder},{"frameGrabs",GetValues(grabs)},
                {"busyObservations",busyObservations}});
        }
#endif
        const auto blocked=QDir(attemptOutput).filePath("blocked");QFile file(blocked);
        Check(file.open(QIODevice::WriteOnly|QIODevice::NewOnly)&&file.write("x",1)==1,"capture guard creates a real output failure");file.close();
        bool rejected=false;try{SaveBusinessCapture(window,blocked+"/capture",{{"timeoutMs",timeoutMs}},0);}catch(...){rejected=true;}
        Check(rejected&&!QFileInfo::exists(blocked+"/capture/capture.json"),"failed save leaves no completed capture group");
    }catch(const std::exception& error){std::cerr<<"FAIL: capture consistency "<<error.what()<<std::endl;result=1;}
    const auto business=window.GetDiagnostics();QElapsedTimer clock;clock.start();int attempts=0;
    const bool stopped=Wait([&]{++attempts;return window.StopSession();},timeoutMs);
    if(!stopped){std::cerr<<"FAIL: capture guard Stop remains pending"<<std::endl;result=1;}
    try {
        auto record=window.GetRecords().GetRecords();record["captureChecks"]=checks;record["businessDiagnostics"]=business;
        record["captureOutput"]=attemptOutput;
        record["hostDiagnostics"]=window.GetDiagnostics();record["resources"]=window.GetWorkflow().resources.GetJson();
        record["shutdown"]=QJsonObject{{"isStopped",stopped},{"elapsedMs",QString::number(clock.elapsed())},{"attempts",attempts}};
        if(!recordOutput.isEmpty()) {
            Check(!QFileInfo::exists(recordOutput),"capture guard never overwrites an earlier record");
            ExportJson(recordOutput,record);
        }
    }catch(const std::exception& error){std::cerr<<error.what()<<std::endl;result=1;}
    return result;
}

namespace {
QFileDialog* FindVisibleFileDialog()
{
    for(auto* widget:QApplication::topLevelWidgets())
        if(auto* dialog=qobject_cast<QFileDialog*>(widget))
            if(dialog->isVisible())return dialog;
    return nullptr;
}
}

int CheckVolumeModePixels(TestWindow& window)
{
    constexpr int timeoutMs = 20000;
    int result = 0;
    try {
        auto* view = window.findChild<QVTKOpenGLNativeWidget*>("primary3D");
        Check(view && Wait([&] { return window.GetIsReady() && view->isValid(); }, timeoutMs),
            "the Qt primary 3D viewport is ready");
        const auto capture = [view] { return view->grabFramebuffer().convertToFormat(QImage::Format_RGB32); };
        const auto empty = capture();
        Check(!empty.isNull(), "the empty primary viewport provides a framebuffer");

        QTemporaryDir dir;
        Check(dir.isValid(), "volume pixel fixture directory exists");
        const auto raw = dir.filePath("volume-gradient-domain.raw");
        constexpr int side = 64;
        std::vector<std::uint16_t> values(side * side * side);
        // The DC offset is much larger than each intensity change across this smooth edge.
        // A gradient threshold derived from the absolute intensity domain erases the sphere.
        for (int z = 0; z < side; ++z) {
            for (int y = 0; y < side; ++y) {
                for (int x = 0; x < side; ++x) {
                    const double r = std::hypot(x - 31.5, y - 31.5, z - 31.5);
                    const double material = std::clamp((21.0 - r) / 10.0, 0.0, 1.0);
                    values[x + side * (y + side * z)] = static_cast<std::uint16_t>(12000 + 34000 * material);
                }
            }
        }
        QFile file(raw);
        const auto bytes = static_cast<qint64>(values.size() * sizeof(values.front()));
        Check(file.open(QIODevice::WriteOnly) && file.write(reinterpret_cast<const char*>(values.data()), bytes) == bytes,
            "the smooth UInt16 sphere is written");
        file.close();
        window.OpenRaw(raw, QJsonArray{side, side, side}, QJsonArray{1, 1, 1}, {}, {}, "UInt16");
        Check(Wait([&] { return window.GetIsDataEvidenceReady(); }, timeoutMs), "the sphere is loaded and presented");
        window.ShowPage("display");
        auto* page = window.GetPageWidgetForTest("display");
        auto* iso = page ? page->findChild<QAbstractButton*>("display-mode-IsoSurface") : nullptr;
        auto* volume = page ? page->findChild<QAbstractButton*>("display-mode-Volume") : nullptr;
        Check(iso && volume && iso->isVisible() && volume->isVisible() && iso->isChecked(),
            "the visible display page starts with isosurface selected");

        const auto visiblePixels = [&](const QString& mode) {
            const auto frame = capture();
            Check(frame.size() == empty.size(), "the compared primary framebuffers have equal dimensions");
            const auto region = frame.rect().adjusted(frame.width() / 8, frame.height() / 8,
                -frame.width() / 8, -frame.height() / 8);
            int changed = 0;
            for (int y = region.top(); y <= region.bottom(); ++y) {
                for (int x = region.left(); x <= region.right(); ++x) {
                    const auto actual = frame.pixel(x, y);
                    const auto before = empty.pixel(x, y);
                    const int delta = std::max({std::abs(qRed(actual) - qRed(before)),
                        std::abs(qGreen(actual) - qGreen(before)), std::abs(qBlue(actual) - qBlue(before))});
                    changed += delta > 12;
                }
            }
            std::cout << "VOLUME_MODE_PIXELS mode=" << mode.toStdString()
                      << " changed=" << changed << " sampled=" << region.width() * region.height() << std::endl;
            return changed > region.width() * region.height() / 500;
        };
        Check(visiblePixels("isosurface"), "isosurface draws object pixels before the mode switch");
        const auto selectMode = [&](QAbstractButton* button, bool isVolume) {
            const auto before = window.GetRecords().GetRecords()["records"].toArray().size();
            button->click();
            Check(Wait([&] {
                const auto state = window.GetSession()->GetRenderViewState({"primary-3d"});
                const auto records = window.GetRecords().GetRecords()["records"].toArray();
                if (!state || !button->isChecked()) return false;
                const bool appliedVolume = state->viewMode == HostRenderMode::Volume
                    || state->viewMode == HostRenderMode::CompositeVolume;
                if (appliedVolume != isVolume || window.GetWorkflow().getViewRenderPending("primary-3d")) return false;
                for (int index = before; index < records.size(); ++index) {
                    const auto record = records[index].toObject();
                    if (record["module"] == "View" && record["action"] == "Set" && record["status"] == "Succeeded")
                        return true;
                }
                return false;
            }, timeoutMs), "the display button commits a View.Set and its frame settles");
        };
        selectMode(volume, true);
        Check(visiblePixels("volume"), "automatic volume mode draws object pixels after the real UI click");

        const QJsonArray customGradient{QJsonArray{0., .5}, QJsonArray{1000., 1.}};
        auto* panel = window.GetModule("View");
        const auto id = panel->SendAction("Set", {{"viewId", "primary-3d"}, {"gradientOpacity", customGradient}});
        GetComplete(window, id, "Succeeded", timeoutMs);
        selectMode(iso, false);
        selectMode(volume, true);
        auto* renderer = window.GetSession()->GetPrimaryEndpoint()->renderer;
        auto* shownVolume = vtkVolume::SafeDownCast(renderer->GetVolumes()->GetItemAsObject(0));
        Check(shownVolume && shownVolume->GetProperty()->HasGradientOpacity(),
            "a deliberately submitted gradient is still active after a mode round trip");
        auto* gradient = shownVolume->GetProperty()->GetGradientOpacity();
        Check(gradient->GetSize() == 2 && gradient->GetRange()[0] == 0. && gradient->GetRange()[1] == 1000.
                && gradient->GetValue(0.) == .5,
            "mode switches preserve the explicit gradient nodes");
    } catch (const std::exception& error) {
        std::cerr << "VOLUME_MODE_PIXELS " << error.what() << std::endl;
        result = 1;
    }
    window.close();
    const bool stopped = Wait([&] { return window.IsShutdownSettled(); }, timeoutMs);
    if (!stopped || window.GetShutdownExitCode() != 0) result = 1;
    std::cout << "VOLUME_MODE_PIXELS_SHUTDOWN code=" << result << std::endl;
    return result;
}

#if defined(MANUAL_PART)
namespace {
std::atomic<int> partJsonWarnings{0};
std::atomic<QtMessageHandler> previousPartMessageHandler{nullptr};

void CountPartJsonWarnings(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (message.contains("QJson: Document too large")) ++partJsonWarnings;
    if (const auto handler = previousPartMessageHandler.load()) handler(type, context, message);
    else std::cerr << qFormatLogMessage(type, context, message).toLocal8Bit().constData() << std::endl;
}

void CheckLargePartCatalog(TestWindow& window, const QString& pedalRaw)
{
    constexpr int refreshLimitMs = 3000;
    const bool real = !pedalRaw.isEmpty();
    const int expected = real ? 10061 : 10500;
    QTemporaryDir fixture;
    if (real) {
        window.OpenRaw(pedalRaw, {900, 314, 967}, {0.116, 0.116, 0.116}, {}, {}, "UInt16");
    } else {
        Check(fixture.isValid(), "large Part fixture directory exists");
        // 25 × 21 × 20 isolated components. The last has a second voxel so volume ranking is observable.
        constexpr int nx = 100, ny = 84, nz = 80;
        std::vector<float> voxels(nx * ny * nz);
        for (int z = 1; z < nz; z += 4)
            for (int y = 1; y < ny; y += 4)
                for (int x = 1; x < nx; x += 4)
                    voxels[x + nx * (y + ny * z)] = 100.0f;
        voxels[98 + nx * (81 + ny * 77)] = 100.0f;
        QFile raw(fixture.filePath("large-part-catalog.raw"));
        const auto bytes = static_cast<qint64>(voxels.size() * sizeof(voxels.front()));
        Check(raw.open(QIODevice::WriteOnly) && raw.write(reinterpret_cast<const char*>(voxels.data()), bytes) == bytes,
            "large Part fixture is written");
        raw.close();
        window.OpenRaw(raw.fileName(), {nx, ny, nz}, {1, 1, 1}, {}, {}, "Float32");
    }
    const int operationTimeout = real ? 600000 : 20000;
    Check(Wait([&] { return window.GetIsDataEvidenceReady() || window.GetIsDataEvidenceFailed(); }, operationTimeout)
        && window.GetIsDataEvidenceReady(), "large Part input is ready");
    window.ShowPage("part");
    auto* panel = window.GetModule("Part");
    auto* page = window.GetPageWidgetForTest("part");
    auto* tree = window.findChild<QTreeWidget*>("workbenchObjects");
    auto* browser = tree ? dynamic_cast<ObjectBrowser*>(tree->parentWidget()) : nullptr;
    Check(panel && page && browser && browser->onSearchChanged, "large Part workbench hooks exist");
    auto* combo = page->findChild<QComboBox*>("part-target");
    auto* edit = page->findChild<QAbstractButton*>("part-tabs-edit");
    auto* segment = page->findChild<QAbstractButton*>("part-tabs-segment");
    Check(tree && combo && edit && segment && segment->isChecked(), "large Part starts on the segment tab");

    const QStringList listIds{"part-merge-parts", "part-protected-parts", "part-overwrite-parts"};
    const auto countChoices = [&] {
        int count = 0;
        for (const auto& id : listIds) count += page->findChild<QWidget*>(id)->findChildren<QCheckBox*>().size();
        return count;
    };
    const auto assertTree = [&](int emitted, int remaining) {
        auto* batch = FindFirstPartBatch(tree);
        const auto node = batch ? batch->data(0, Qt::UserRole).toJsonObject() : QJsonObject{};
        Check(batch && batch->text(0) == QStringLiteral("零件分割结果1")
            && node["childCount"].toInt() == expected && batch->childCount() == emitted
            && node["status"].toString() == QString("%1 件").arg(expected)
            && batch->text(1) == QString("%1 件").arg(expected),
            "batch title keeps only the readable name; the count stays in the status column");
        Check(FindNode(tree, "parts-all") == nullptr,
            "no 全部零件 intermediate directory remains");
        auto* more = FindNode(tree, "parts-show-more");
        Check(more && more->text(0) == QString("显示更多（+100） · 其余 %1 个").arg(remaining),
            "ShowMoreParts counts remaining catalog parts");
        int rows = 0;
        for (QTreeWidgetItemIterator it(tree); *it; ++it) ++rows;
        Check(rows < emitted + 40, "left tree has a bounded number of items");
    };

    partJsonWarnings = 0;
    previousPartMessageHandler = qInstallMessageHandler(CountPartJsonWarnings);
    const auto restoreHandler = qScopeGuard([] { qInstallMessageHandler(previousPartMessageHandler.load()); });
    QElapsedTimer timer;
    qint64 segmentMs;
    {
        // The engine publishes normally. Defer observation so the timed sample includes the first UI projection.
        const auto observe = panel->onObserve;
        const auto restoreObserve = qScopeGuard([&] { panel->onObserve = observe; });
        panel->onObserve = {};
        timer.start();
        const auto result = GetComplete(window, panel->SendAction("Start",
            {{"threshold", real ? 14647.0 : 50.0}, {"minPartVoxels", "1"}}), {}, operationTimeout);
        Check(result["status"] == "Succeeded" || result["status"] == "SucceededWithDisplayFailure",
            "large Part segmentation published a catalog");
        std::cout << "PART_CATALOG start_ms=" << timer.elapsed() << std::endl;
        panel->onObserve = observe;
        timer.restart();
        panel->Observe();
        page->Refresh();
        browser->onSearchChanged();
        segmentMs = timer.elapsed();
    }
    const auto parts = panel->GetObservedState()["parts"].toArray();
    Check(parts.size() == expected && combo->count() == 1 && countChoices() == 0,
        "segment refresh sees every part and creates no hidden edit choices");
    assertTree(100, expected - 100);
    for (auto* projected : {panel->GetCatalogTree(), panel->GetSceneTree()}) {
        int rows = 0;
        for (QTreeWidgetItemIterator it(projected); *it; ++it) ++rows;
        Check(rows < 140, "Part catalog and scene trees are both bounded");
    }
    const auto binding = parts.last().toObject()["binding"].toObject();
    auto oldKey = binding;
    oldKey.remove("resultRevision");
    Check(GetPartStableKey(binding) == QString::fromUtf8(QJsonDocument(oldKey).toJson(QJsonDocument::Compact)),
        "formatted batch key preserves compact Qt JSON byte order");

    timer.restart();
    edit->click();
    Check(Wait([&] { return combo->count() > 1; }, refreshLimitMs), "edit tab lazily fills its choices");
    const auto editMs = timer.elapsed();
    Check(combo->count() == 201 && countChoices() == 600, "edit exposes only 200 choices per field");
    for (const auto& id : listIds + QStringList{"part-target"}) {
        const auto* hint = page->findChild<QLabel*>(id + "-limit");
        Check(hint && hint->text().contains(QString::number(expected)), "edit choices disclose the full count");
    }
    if (!real) {
        const auto largest = std::max_element(parts.begin(), parts.end(), [](const auto& a, const auto& b) {
            return a.toObject()["volumeMM3"].toDouble() < b.toObject()["volumeMM3"].toDouble();
        });
        Check(combo->itemData(1).toJsonObject() == (*largest).toObject()["binding"].toObject(),
            "larger synthetic part is offered first");
    }
    for (const auto& id : listIds) page->findChild<QWidget*>(id)->findChild<QCheckBox*>()->setChecked(true);
    segment->click();
    const QPointer<QCheckBox> firstChoice = page->findChild<QWidget*>(listIds.first())->findChild<QCheckBox*>();
    Check(firstChoice, "return to segmentation preserves the edit draft");

    timer.restart();
    ClickNode(tree, FindNode(tree, "parts-show-more"));
    Check(Wait([&] {
        auto* batch = FindFirstPartBatch(tree);
        return batch && batch->childCount() == 200;
    }, refreshLimitMs), "clicking ShowMoreParts projects 100 more rows");
    const auto moreMs = timer.elapsed();
    assertTree(200, expected - 200);
    if (!real) {
        const auto outside = parts.at(expected - 2).toObject();
        const auto outsideBinding = outside["binding"].toObject();
        const auto outsideId = "part:" + QString::fromUtf8(QJsonDocument(outsideBinding).toJson(QJsonDocument::Compact));
        Check(!FindNode(tree, outsideId), "off-page part is absent before searching");
        browser->SetSearchText(outside["name"].toString().isEmpty()
            ? "零件 " + outside["labelId"].toString() : outside["name"].toString());
        auto* found = FindNode(tree, outsideId);
        Check(found && !found->isHidden(), "catalog search reaches a part outside the loaded page");
        ClickNode(tree, found);
        browser->SetSearchText({});
        Check(FindNode(tree, outsideId) && FindNode(tree, outsideId)->isSelected(),
            "clearing search retains an explicitly selected off-page part");
        const auto hiddenBinding = parts.at(expected - 3).toObject()["binding"].toObject();
        const auto hiddenId = "part:" + QString::fromUtf8(QJsonDocument(hiddenBinding).toJson(QJsonDocument::Compact));
        Check(!FindNode(tree, hiddenId), "part to hide is outside the rendered batch");
        GetComplete(window, panel->SendAction("SetPartVisible",
            {{"target", hiddenBinding}, {"expectedCatalogRevision", "current"}, {"isVisible", false}}),
            "Succeeded", operationTimeout);
        GetComplete(window, panel->SendAction("Highlight", {{"target", outsideBinding}}), "Succeeded", operationTimeout);
        panel->Observe();
        page->Refresh();
        browser->onSearchChanged();
        auto* batch = FindFirstPartBatch(tree);
        Check(batch && batch->checkState(0) == Qt::PartiallyChecked && batch->childCount() == 201 && !FindNode(tree, hiddenId)
            && batch->toolTip(0).contains(QString("总体积：%1.00 mm³").arg(expected + 1))
            && batch->toolTip(0).contains(QString("可见：%1 / %2").arg(expected - 1).arg(expected)),
            "batch tri-state and volume include omitted parts while a highlighted part remains projected");
        Check(firstChoice && firstChoice == page->findChild<QWidget*>(listIds.first())->findChild<QCheckBox*>(),
            "refresh on the segment tab leaves edit controls untouched");
        edit->click();
        Check(Wait([&] { return combo->currentData().toJsonObject() == outsideBinding; }, refreshLimitMs),
            "edit offers a selected part outside the volume limit");
        for (const auto& id : listIds) {
            const auto choices = page->findChild<QWidget*>(id)->findChildren<QCheckBox*>();
            Check(choices.size() == 200 && std::count_if(choices.begin(), choices.end(),
                [](QCheckBox* check) { return check->isChecked(); }) == 1,
                "refresh preserves checked choices while including the highlighted part");
        }
        segment->click();
    }
    std::cout << "PART_CATALOG parts=" << expected << " segment_ms=" << segmentMs << " edit_ms=" << editMs
        << " show_more_ms=" << moreMs << " checkboxes=" << countChoices() << " combo_items=" << combo->count()
        << " json_warnings=" << partJsonWarnings.load() << std::endl;
    Check(segmentMs <= refreshLimitMs && editMs <= refreshLimitMs && moreMs <= refreshLimitMs,
        "large Part UI stays within the Release regression limit");
    Check(partJsonWarnings == 0, "large Part refresh emits no QJson size warnings");
}
}
#endif

int CheckPartOpacityIntent(TestWindow& window, const QString& pedalRaw)
{
    constexpr int timeoutMs = 20000;
    constexpr double originalOpacity = 0.625;
    constexpr double explicitOpacity = 0.375;
    const auto checkOpacity = [&] {
        auto* part = window.GetModule("Part");
        auto* view = window.GetModule("View");
        Check(part && view, "part and view modules are available");

        QTemporaryDir fixture;
        Check(fixture.isValid(), "part opacity fixture directory exists");
        constexpr int side = 32;
        std::vector<float> voxels(side * side * side);
        for (int z = 8; z < 24; ++z)
            for (int y = 8; y < 24; ++y)
                for (int x = 8; x < 24; ++x)
                    voxels[x + side * (y + side * z)] = 100.0f;
        QFile raw(fixture.filePath("part-opacity.raw"));
        const auto bytes = static_cast<qint64>(voxels.size() * sizeof(voxels.front()));
        Check(raw.open(QIODevice::WriteOnly) && raw.write(reinterpret_cast<const char*>(voxels.data()), bytes) == bytes,
            "part opacity fixture is written");
        raw.close();
        window.OpenRaw(raw.fileName(), QJsonArray{side, side, side}, QJsonArray{1, 1, 1}, {}, {}, "Float32");
        Check(Wait([&] { return window.GetIsDataEvidenceReady(); }, timeoutMs), "part opacity source is loaded");

        auto& workflow = window.GetWorkflow();
        const auto opacityIs = [&](double expected) {
            const auto state = window.GetSession()->GetRenderViewState({"primary-3d"});
            return state && state->material.opacity == expected;
        };
        const auto previewIsReady = [&] {
            part->Observe(false);
            const auto state = part->GetObservedState();
            return state["hasCurrentParts"].toBool() && state["isOverlayVisible"].toBool()
                && state["isDisplayReady"].toBool() && state["sourcePreviewReady"].toBool();
        };
        const auto setVisibility = [&](bool visible) {
            GetComplete(window, part->SendAction("Visibility", {{"isVisible", visible}}), "Accepted", timeoutMs);
        };
        const auto startPart = [&] {
            return part->SendAction("Start", {{"threshold", 50.0}, {"minPartVoxels", "1"}});
        };
        const auto original = view->SendAction("Set",
            {{"viewId", "primary-3d"}, {"mode", "CompositeIsoSurface"}, {"opacity", originalOpacity}});
        GetComplete(window, original, "Succeeded", timeoutMs);
        const auto source = window.GetSession()->GetImageDescriptor()->dataRevision;
        const auto intentIs = [&](std::uint64_t operation) {
            return workflow.primaryOpacityIntent.operation == operation && workflow.primaryOpacityIntent.source == source;
        };
        Check(intentIs(original) && opacityIs(originalOpacity), "successful opacity becomes the source's explicit intent");
        const auto segmentation = startPart();
        Check(!window.GetRecords().GetRecord(segmentation)["isTerminal"].toBool(),
            "segmentation is still in flight before the explicit show");
        const auto show = view->SendAction("SetContentVisible", {{"isVisible", true}});
        GetComplete(window, show, "Succeeded", timeoutMs);
        Check(intentIs(show) && workflow.pendingOpacityIntents.empty(),
            "successful same-source show commits the newer intent");
        GetComplete(window, segmentation, "Succeeded", timeoutMs);
        Check(Wait(previewIsReady, timeoutMs) && opacityIs(originalOpacity),
            "delayed segmentation preview respects the later explicit show");

        setVisibility(false);
        setVisibility(true);
        Check(Wait([&] { return previewIsReady() && opacityIs(0.0); }, timeoutMs),
            "a newer preview request hides the source and saves its previous opacity");

        const QJsonObject invalidOpacity{{"viewId", "primary-3d"}, {"opacity", 2.0}};
        const auto invalid = view->SendAction("Set", invalidOpacity);
        const auto admission = window.GetRecords().GetRecord(invalid);
        const auto queued = workflow.pendingOpacityIntents.find(invalid);
        Check(admission["status"] == "AcceptedPending" && queued != workflow.pendingOpacityIntents.end()
            && queued->second.source == source && intentIs(show),
            "the accepted invalid Host opacity stages the source without changing the committed intent");
        setVisibility(false);
        part->Observe(false);
        Check(!window.GetRecords().GetRecord(invalid)["isTerminal"].toBool() && opacityIs(0.0),
            "preview exit leaves saved opacity untouched while the view request is pending");
        const auto failed = GetComplete(window, invalid, "Failed", timeoutMs);
        Check(failed["admission"].toObject()["isAccepted"].toBool()
            && workflow.pendingOpacityIntents.empty() && intentIs(show),
            "asynchronous Host failure clears pending state and preserves the previous intent");
        Check(Wait([&] { return opacityIs(originalOpacity); }, timeoutMs),
            "completion refresh restores the saved source opacity after failed view changes");

        Check(Wait([&] {
            part->Observe(false);
            return part->GetObservedState()["sourcePreviewReady"].toBool();
        }, timeoutMs), "restored source presentation completes before the next preview");

        setVisibility(true);
        Check(Wait([&] { return previewIsReady() && opacityIs(0.0); }, timeoutMs),
            "a new preview can save and hide the restored source");
        const auto change = view->SendAction("Set", {{"viewId", "primary-3d"}, {"opacity", explicitOpacity}});
        GetComplete(window, change, "Succeeded", timeoutMs);
        Check(intentIs(change) && workflow.pendingOpacityIntents.empty() && opacityIs(explicitOpacity),
            "successful explicit opacity replaces the older preview intent");
        setVisibility(false);
        part->Observe(false);
        Check(opacityIs(explicitOpacity), "preview exit keeps the new explicit opacity instead of restoring the saved value");

        // 固定同步完成先于接纳的顺序；此操作仍指向已应用该值的同源视图。
        const auto synchronous = window.GetRecords().StartRecord("View", "Set",
            {{"viewId", "primary-3d"}, {"opacity", explicitOpacity}}, {});
        view->SetComplete(synchronous, "Succeeded");
        view->SetAdmission(synchronous, true);
        Check(intentIs(synchronous) && workflow.pendingOpacityIntents.empty(),
            "completion before admission commits the live source without leaving a stale pending intent");
    };
    int result = 0;
    try {
        Check(Wait([&] { return window.GetIsReady() || !window.GetFailure().isEmpty(); }, timeoutMs)
            && window.GetIsReady(), "Part workbench is ready");
#if defined(MANUAL_PART)
        if (pedalRaw.isEmpty()) {
            checkOpacity();
            CheckLargePartCatalog(window, {});
            if (GetEnabled(window, "Wall")) {
                window.ShowPage("wall");
                auto* page = window.GetPageWidgetForTest("wall");
                auto* spacing = page ? page->findChild<QLineEdit*>("wall-spacing") : nullptr;
                const auto input = window.GetSession()->GetImageDescriptor();
                Check(input && spacing &&
                      spacing->text().toDouble() == 2 * *std::max_element(input->spacing.begin(), input->spacing.end()),
                      "the Wall page defaults to twice the voxel spacing");
                spacing->selectAll();
                QKeyEvent edit(QEvent::KeyPress, Qt::Key_3, Qt::NoModifier, "3");
                QApplication::sendEvent(spacing, &edit);
                window.ShowPage("display");
                window.ShowPage("wall");
                auto* reopened = window.GetPageWidgetForTest("wall")->findChild<QLineEdit*>("wall-spacing");
                Check(reopened && reopened->text().toDouble() == 3,
                      "reopening the Wall page keeps the manually edited spacing");
            }
        } else {
            CheckLargePartCatalog(window, pedalRaw);
        }
#else
        checkOpacity();
#endif
    } catch (const std::exception& error) {
        std::cerr << "PART_OPACITY_INTENT " << error.what() << std::endl;
        result = 1;
    }
    window.close();
    if (!Wait([&] { return window.IsShutdownSettled(); }, timeoutMs) || window.GetShutdownExitCode() != 0)
        result = 1;
    std::cout << "PART_OPACITY_INTENT_SHUTDOWN code=" << result << std::endl;
    return result;
}

int CheckPedalWall(TestWindow& window, const QString& raw)
{
    constexpr int operationTimeout = 600000;
    int exitCode = 0;
    try {
        Check(QFileInfo(raw).size() == 546548400, "pedal RAW matches the expected byte count");
        Check(Wait([&] { return window.GetIsReady(); }, 20000), "pedal workbench is ready");
        window.OpenRaw(raw, {900, 314, 967}, {0.116, 0.116, 0.116}, {}, {}, "UInt16");
        Check(Wait([&] { return window.GetIsDataEvidenceReady() || window.GetIsDataEvidenceFailed(); }, operationTimeout)
              && window.GetIsDataEvidenceReady(), "pedal volume is ready");

        const auto clickFooter = [&](const QString& pageId, const QString& buttonId) {
            auto* page = window.GetPageWidgetForTest(pageId);
            auto* button = page ? page->findChild<QPushButton*>(buttonId) : nullptr;
            Check(button && Wait([&] { return button->isVisible() && button->isEnabled(); }, 20000),
                  "the production footer action is ready");
            const auto next = window.GetRecords().GetRecords()["records"].toArray().size() + 1;
            button->click();
            return static_cast<std::uint64_t>(next);
        };
        window.ShowPage("surface");
        const auto surface = GetComplete(window, clickFooter("surface", "surface-run"), "Succeeded", operationTimeout);
        Check(surface["module"] == "Surface" && surface["action"] == "GlobalAutomatic",
              "pedal publishes its automatic measurement surface");
        window.ShowPage("part");
        auto* partPage = window.GetPageWidgetForTest("part");
        Check(partPage && partPage->SetFieldText("part-threshold", "14647") &&
              partPage->SetFieldText("part-minimum", "1"), "pedal Part form uses the recorded segmentation parameters");
        GetComplete(window, clickFooter("part", "part-start"), "Succeeded", operationTimeout);

        window.ShowPage("wall");
        auto* page = window.GetPageWidgetForTest("wall");
        const auto* spacing = page ? page->findChild<QLineEdit*>("wall-spacing") : nullptr;
        Check(spacing && std::abs(spacing->text().toDouble() - 0.232) < 1e-12,
              "the untouched pedal Wall form uses 0.232 mm");
        QElapsedTimer total, heartbeat;
        qint64 maxGapMs = 0;
        QTimer pulse;
        pulse.setTimerType(Qt::PreciseTimer);
        QObject::connect(&pulse, &QTimer::timeout, [&] {
            maxGapMs = std::max(maxGapMs, heartbeat.restart());
        });
        std::cout << "PEDAL_WALL_BEGIN" << std::endl;
        total.start();
        heartbeat.start();
        pulse.start(20);
        const auto operation = clickFooter("wall", "wall-run");
        const auto record = GetComplete(window, operation, "Succeeded", operationTimeout);
        const auto totalMs = total.elapsed();
        // Include the first queued renders following publication in the responsiveness evidence.
        QEventLoop settle;
        QTimer::singleShot(2000, &settle, &QEventLoop::quit);
        settle.exec();
        pulse.stop();
        maxGapMs = std::max(maxGapMs, heartbeat.elapsed());
        const auto parameters = record["parameters"].toObject();
        const auto result = record["result"].toObject();
        const auto sampleSpacing = parameters["sampleSpacing"].toDouble();
        Check(record["module"] == "Wall" && record["action"] == "Start" &&
              std::abs(sampleSpacing - 0.232) < 1e-12, "Wall.Start retains the form's 0.232 mm spacing");
        Check(result["isDisplayReady"].toBool() && result["validCount"].toString().toULongLong() > 0,
              "pedal thickness publishes valid samples and a display");
        const auto evidence = QJsonObject{
            {"totalMs", totalMs}, {"maxUiHeartbeatGapMs", maxGapMs},
            {"sampleSpacing", sampleSpacing}, {"maximum", result["maximum"]},
            {"minimum", result["minimum"]}, {"coverage", result["coverage"]},
            {"sampleCount", result["sampleCount"]}, {"validCount", result["validCount"]},
            {"algorithmVersion", result["algorithmVersion"]}, {"isDisplayReady", result["isDisplayReady"]}};
        std::cout << "PEDAL_WALL_RESULT " << QJsonDocument(evidence).toJson(QJsonDocument::Compact).constData()
                  << std::endl;
        Check(maxGapMs < 15000, "pedal Wall.Start stays below the 15 s UI freeze threshold");
    } catch (const std::exception& error) {
        std::cerr << "PEDAL_WALL " << error.what() << std::endl;
        exitCode = 1;
    }
    window.close();
    if (!Wait([&] { return window.IsShutdownSettled(); }, 60000) || window.GetShutdownExitCode() != 0)
        exitCode = 1;
    return exitCode;
}

namespace {
void CheckSceneContextSelection()
{
    ObjectBrowser browser;
    browser.resize(640,480);
    browser.show();
    const QJsonArray sources{
        QJsonObject{{"datasetId","A"},{"volumeRef","root-a:1"},{"isCurrent",true}},
        QJsonObject{{"datasetId","B"},{"volumeRef","root-b:1"}}};
    const QJsonArray surfaces{
        QJsonObject{{"id","surface:first:1"},{"module","Surface"},{"sourceDatasetId","A"},
            {"actions",QJsonArray{"CreateRoiFromSurface","UnloadResult"}}},
        QJsonObject{{"id","surface:second:1"},{"module","Surface"},{"sourceDatasetId","B"},
            {"actions",QJsonArray{"CreateRoiFromSurface","UnloadResult"}}}};
    const QJsonObject derived{{"roi","derived:1"},{"name","derived"},{"sourceDatasetId","A"},
        {"source","crop:1"},{"sourceRevision","crop:1"},{"sourceKind",2},{"isArchived",true},
        {"publishedRevision",QJsonObject{{"producer","Host.Roi"},{"parents",QJsonArray{"crop:1","operand:1"}},{"isRetained",true}}}};
    const QJsonObject parked{{"roi","parked:1"},{"name","parked"},{"sourceDatasetId","B"},{"source","root-b:1"}};
    auto moduleNodes=surfaces;
    moduleNodes.append(QJsonObject{{"id","crop-output:parked-crop:1"},{"module","Crop"},
        {"sourceDatasetId","B"},{"title","parked crop"}});
    const QJsonArray volumes{QJsonObject{{"ref","parked-crop:1"},{"sourceDatasetId","B"},
        {"producer","OrthogonalCrop"},{"isVolume",true}}};
    browser.SetObjects({{"sources",sources},{"nodes",volumes}}, {derived,parked}, moduleNodes,
        "root-a:1", {"Edit","SetMetadata","Visibility"});
    auto* tree=browser.findChild<QTreeWidget*>("workbenchObjects");
    Check(tree,"test scene tree exists");
    tree->expandAll();
    const auto find=[&](const QString& ref) -> QTreeWidgetItem* {
        for(QTreeWidgetItemIterator it(tree);*it;++it)
            if((*it)->data(0,Qt::UserRole).toJsonObject()["ref"]==ref)return *it;
        return nullptr;
    };
    auto* first=find("first:1");
    auto* second=find("second:1");
    auto* aRoi=find("derived:1");
    auto* bRoi=find("parked:1");
    auto* bCrop=find("parked-crop:1");
    Check(first && second && aRoi && bRoi && bCrop,"two-source scene fixture has all rows");
    const auto tooltip=aRoi->toolTip(0);
    Check(tooltip.contains(QStringLiteral("来源：裁切")) &&
        tooltip.contains(QStringLiteral("由其他结果生成")) &&
        !tooltip.contains(QStringLiteral("crop:1")) &&
        !tooltip.contains(QStringLiteral("operand:1")) &&
        tooltip.contains(QStringLiteral("已归档")),
        "B6a-10 derived ROI tooltip keeps readable origin without raw revisions");

    const auto useMenu=[&](QTreeWidgetItem* row,const std::function<void(QMenu&)>& read){
        tree->scrollToItem(row);
        const auto point=tree->visualItemRect(row).center();
        DrivePopupInteraction([&]{QMetaObject::invokeMethod(tree,"customContextMenuRequested",Q_ARG(QPoint,point));},
            [&]{
                auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if(!menu)return false;
                read(*menu);
                menu->close();
                return true;
            },"scene context menu did not open");
    };
    const auto enabled=[](QMenu& menu,const QString& label){
        for(const auto* action:menu.actions())
            if(action->text()==label && action->isEnabled())return true;
        return false;
    };
    useMenu(bRoi,[&](QMenu& menu){
        Check(!enabled(menu,QStringLiteral("编辑")) && !enabled(menu,QStringLiteral("设为 ROI 输入")),
            "B6a-06 inactive ROI exposed a revision-dependent action");
    });
    useMenu(bCrop,[&](QMenu& menu){
        Check(!enabled(menu,QStringLiteral("设为当前输入")),
            "B6a-06 an inactive crop result cannot replace that runtime's working revision");
    });
    const auto checkBatch=[&](QTreeWidgetItem* clicked,QTreeWidgetItem* other){
        tree->clearSelection();
        clicked->setSelected(true);
        other->setSelected(true);
        useMenu(clicked,[&](QMenu& menu){
            const auto actions = menu.actions();
            const bool hasEdit = std::any_of(actions.cbegin(), actions.cend(), [](const QAction* action) {
                return action->text() == QStringLiteral("编辑");
            });
            Check(enabled(menu,QStringLiteral("批量显示")) && !enabled(menu,QStringLiteral("查看报告"))
                && !enabled(menu,QStringLiteral("生成 ROI…")) && !hasEdit
                && !enabled(menu,QStringLiteral("设为 ROI 输入")), "B6a-11 multiselect exposed a single-object action");
        });
    };
    checkBatch(first,second);
    checkBatch(aRoi,first);

    ResultReport reports;
    reports.onReadReports=[](const QJsonObject& record,const QSet<QString>&){
        ReportDocument doc;
        doc.source=record["reportSourceDatasetId"].toString();
        doc.module="Surface";
        doc.category="本次会话结果";
        doc.id=doc.source+"-report";
        doc.title=doc.id;
        doc.result=record["result"].toObject()["mesh"].toString();
        doc.columns={{"value","value",{},false}};
        doc.table=std::make_shared<ReportTable>();
        doc.table->Append({"fixture"});
        return QVector<ReportDocument>{doc};
    };
    browser.onReport=[&](const QString& source,const QString& ref,bool volume){
        Check(!volume && ((source=="A" && ref=="first:1") || (source=="B" && ref=="second:1")),
            "B6a-07 scene menu did not transmit the clicked row's source and ref");
        reports.ShowRecordReport({{"operationId","1"},{"module","Surface"},{"reportSourceDatasetId",source},
            {"result",QJsonObject{{"mesh",ref}}}},ref);
        reports.show();
    };
    for(const auto& row:{second,first}){
        tree->clearSelection();
        useMenu(row,[&](QMenu& menu){
            for(auto* action:menu.actions())if(action->text()==QStringLiteral("查看报告"))action->trigger();
        });
        const auto id=row==first?QStringLiteral("A-report"):QStringLiteral("B-report");
        Check(Wait([&]{return reports.GetSelectedReport().id==id;},5000),
            "B6a-07 exact report selection mixed two source-local operation IDs");
    }
    Check(reports.GetReportIds().size()==2,"B6a-07 reports from separate sources were not both generated");
}

// 多次表面测定的“单一级父节点”回归（S1–S6）：直接驱动真实 ObjectBrowser 投影，
// 不依赖 OpenGL，可随 QtFeatureTests --background 在 CTest 中实际执行。
void CheckSurfaceSingleParent()
{
    const auto nodeOf=[](QTreeWidgetItem* item){
        return item?item->data(0,Qt::UserRole).toJsonObject():QJsonObject{};
    };
    const auto findItems=[&](QTreeWidget* tree,const std::function<bool(const QJsonObject&)>& match){
        QList<QTreeWidgetItem*> hits;
        std::function<void(QTreeWidgetItem*)> walk=[&](QTreeWidgetItem* item){
            if(!item)return;
            if(match(nodeOf(item)))hits.append(item);
            for(int index=0;index<item->childCount();++index)walk(item->child(index));
        };
        for(int index=0;index<tree->topLevelItemCount();++index)walk(tree->topLevelItem(index));
        return hits;
    };
    const auto surfaceCategories=[&](QTreeWidget* tree){
        return findItems(tree,[](const QJsonObject& node){
            return node["kind"].toString()==QStringLiteral("category")
                &&node["parentKey"].toString()==QStringLiteral("surface");});
    };
    const auto sourcesOf=[](const QList<QTreeWidgetItem*>& categories){
        QStringList result;
        for(auto* category:categories)
            for(int index=0;index<category->childCount();++index){
                const auto child=category->child(index)->data(0,Qt::UserRole).toJsonObject();
                if(child["kind"].toString()==QStringLiteral("surface"))
                    result<<child["sourceDatasetId"].toString()+QStringLiteral(":")
                        +child["ref"].toString()+QStringLiteral(":")
                        +category->child(index)->text(0);
            }
        return result;
    };
    const auto require=[&](bool ok,const char* message,const QString& detail){
        if(!ok)std::cerr<<"SURFACE_PARENT_TEST "<<message<<" detail="<<detail.toStdString()<<std::endl;
        Check(ok,message);
    };
    const auto source=[&](const QString& id,const QString& volumeRef,bool current){
        return QJsonObject{{"datasetId",id},{"displayName",id},{"isCurrent",current},
            {"volume",QJsonObject{{"ref",volumeRef},{"status",current?"当前输入":"其他体数据"}}}};
    };
    const auto surfaceNode=[&](const QString& sourceId,const QString& treeRef,
        const QString& mesh,int ordinal){
        return QJsonObject{{"id","surface:"+treeRef},{"module","Surface"},
            {"sourceDatasetId",sourceId},{"isVisible",true},{"mesh",mesh},
            {"surfaceOrdinal",ordinal},
            {"actions",QJsonArray{"Visibility","CreateRoiFromSurface","UnloadResult"}},
            {"patches",QJsonObject{{"Visibility",QJsonObject{{"generation",treeRef}}},
                {"CreateRoiFromSurface",QJsonObject{{"mesh",mesh},{"generation","gen:"+treeRef}}},
                {"UnloadResult",QJsonObject{{"graphRevision",mesh},{"isResult",true},
                    {"resultKind","surface"}}}}}};
    };
    const auto meshNode=[&](const QString& sourceId,const QString& mesh,const QString& order){
        return QJsonObject{{"ref",mesh},{"type","org.mvvcvtk.surface-mesh"},
            {"order",order},{"parents",QJsonArray{}},
            {"producer","surface-determination"},{"isVolume",false},
            {"isRetained",false},{"sourceDatasetId",sourceId}};
    };
    const auto graphOf=[&](const QJsonArray& sources,const QJsonArray& nodes){
        return QJsonObject{{"sources",sources},{"nodes",nodes}};
    };

    // S1：双源双表面 → 全树 parentKey==surface 分类恰为 1、子项 2，跨源动作精确路由。
    {
        ObjectBrowser browser;
        browser.resize(640,480);
        const QJsonArray sources{source("A","root-A:1",true),source("B","root-B:1",false)};
        const QJsonArray nodes{meshNode("A","0:1","1"),meshNode("B","1:1","1")};
        const QJsonArray moduleNodes{surfaceNode("A","0:1","0:1",1),
            surfaceNode("B","1:1","1:1",1)};
        browser.SetObjects(graphOf(sources,nodes),{},moduleNodes,"root-A:1",{});
        auto* tree=browser.findChild<QTreeWidget*>(QStringLiteral("workbenchObjects"));
        Check(tree!=nullptr,"S1 scene tree exists");
        const auto categories=surfaceCategories(tree);
        require(categories.size()==1,"S1 exactly one 表面 category across two sources",sourcesOf(categories).join('|'));
        auto* category=categories.value(0);
        require(nodeOf(category)["id"].toString()==QStringLiteral("category:surface")
            &&category->parent()==nullptr,
            "S1 merged 表面 category is a unique top-level node",nodeOf(category)["id"].toString());
        require(category->childCount()==2,"S1 merged category shows both source leaves",sourcesOf(categories).join('|'));
        QStringList leafSources;
        for(int index=0;index<category->childCount();++index){
            const auto leaf=nodeOf(category->child(index));
            leafSources<<leaf["sourceDatasetId"].toString();
            require(category->child(index)->parent()==category,
                "S1 surface leaf stays under the merged category",leaf["id"].toString());
        }
        leafSources.sort();
        require(leafSources.join(QLatin1Char('|'))==QStringLiteral("A|B"),
            "S1 leaves keep their own dataset sources",leafSources.join('|'));
        for(int index=0;index<category->childCount();++index){
            const auto leaf=nodeOf(category->child(index));
            const auto sourceId=leaf["sourceDatasetId"].toString();
            require(leaf["status"].toString().contains(sourceId)
                &&leaf["tooltip"].toString().contains(sourceId),
                "S1 merged surface leaf names its source dataset to distinguish 表面N",
                sourceId+QStringLiteral("/")+leaf["status"].toString()+QStringLiteral("/")
                    +leaf["tooltip"].toString());
        }
        QString routedSource,routedAction,routedObject;
        browser.onAction=[&](const QString&,const QString& action,const QJsonObject& params){
            routedSource=params.value(QStringLiteral("$sourceDatasetId")).toString();
            routedAction=action;
            routedObject=params.value(QStringLiteral("$objectId")).toString();
        };
        browser.SetNodeChecked(QStringLiteral("表面1"),false,QStringLiteral("A"));
        require(routedSource==QStringLiteral("A")&&routedAction==QStringLiteral("Visibility")
            &&routedObject==QStringLiteral("published:0:1"),
            "S1 visibility routes to source A only",
            routedSource+QStringLiteral("/")+routedAction+QStringLiteral("/")+routedObject);
        routedSource.clear();routedAction.clear();routedObject.clear();
        browser.SetNodeChecked(QStringLiteral("表面1"),false,QStringLiteral("B"));
        require(routedSource==QStringLiteral("B")&&routedAction==QStringLiteral("Visibility")
            &&routedObject==QStringLiteral("published:1:1"),
            "S1 visibility routes to source B only",
            routedSource+QStringLiteral("/")+routedAction+QStringLiteral("/")+routedObject);
        QString reportSource,reportRef;bool reportVolume=true;
        browser.onReport=[&](const QString& sourceId,const QString& ref,bool volume){
            reportSource=sourceId;reportRef=ref;reportVolume=volume;
        };
        const auto clickMenu=[&](QTreeWidgetItem* item,const QString& text){
            bool hit=false;
            tree->scrollToItem(item);
            const auto point=tree->visualItemRect(item).center();
            DrivePopupInteraction([&]{QMetaObject::invokeMethod(tree,"customContextMenuRequested",Q_ARG(QPoint,point));},
                [&]{
                    auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());
                    if(!menu)return false;
                    for(auto* action:menu->actions())
                        if(action->text()==text){action->trigger();hit=true;break;}
                    menu->close();
                    return true;
                },"S1 scene context menu did not open");
            return hit;
        };
        const auto leafItem=[&](const QString& sourceId)->QTreeWidgetItem*{
            for(int index=0;index<category->childCount();++index)
                if(nodeOf(category->child(index))["sourceDatasetId"].toString()==sourceId)
                    return category->child(index);
            return nullptr;
        };
        auto* leafA=leafItem(QStringLiteral("A"));
        auto* leafB=leafItem(QStringLiteral("B"));
        require(leafA&&leafB,"S1 both source leaves are addressable",QString());
        const auto unloadText=GetActionText(QStringLiteral("Surface"),QStringLiteral("UnloadResult"));
        require(clickMenu(leafA,QStringLiteral("查看报告")),
            "S1 report menu entry exists on source A surface",QString());
        require(reportSource==QStringLiteral("A")&&reportRef==QStringLiteral("0:1")&&!reportVolume,
            "S1 report routes to source A mesh",reportSource+QStringLiteral("/")+reportRef);
        routedSource.clear();routedAction.clear();routedObject.clear();
        require(clickMenu(leafA,unloadText),"S1 unload menu entry exists on source A surface",unloadText);
        require(routedSource==QStringLiteral("A")&&routedAction==QStringLiteral("UnloadResult"),
            "S1 unload routes to source A",routedSource+QStringLiteral("/")+routedAction);
        reportSource.clear();reportRef.clear();
        require(clickMenu(leafB,QStringLiteral("查看报告")),
            "S1 report menu entry exists on source B surface",QString());
        require(reportSource==QStringLiteral("B")&&reportRef==QStringLiteral("1:1")&&!reportVolume,
            "S1 report routes to source B mesh",reportSource+QStringLiteral("/")+reportRef);
        routedSource.clear();routedAction.clear();routedObject.clear();
        require(clickMenu(leafB,unloadText),"S1 unload menu entry exists on source B surface",unloadText);
        require(routedSource==QStringLiteral("B")&&routedAction==QStringLiteral("UnloadResult"),
            "S1 unload routes to source B",routedSource+QStringLiteral("/")+routedAction);
    }

    // S2：单源非衔接 3 代（第二个复用同一 mesh → treeRef 改用 generation）仍在唯一“表面”下。
    {
        ObjectBrowser browser;
        browser.resize(640,480);
        const QJsonArray sources{source("A","root-A:1",true)};
        const QJsonArray nodes{meshNode("A","0:1","1"),meshNode("A","0:2","2")};
        const QJsonArray moduleNodes{surfaceNode("A","0:1","0:1",1),
            surfaceNode("A","gen:2","0:1",2),surfaceNode("A","0:2","0:2",3)};
        browser.SetObjects(graphOf(sources,nodes),{},moduleNodes,"root-A:1",{});
        auto* tree=browser.findChild<QTreeWidget*>(QStringLiteral("workbenchObjects"));
        const auto categories=surfaceCategories(tree);
        require(categories.size()==1,"S2 single source keeps one 表面 category",sourcesOf(categories).join('|'));
        auto* category=categories.value(0);
        require(category->parent()!=nullptr
            &&nodeOf(category->parent())["kind"].toString()==QStringLiteral("root"),
            "S2 single-source 表面 stays under the dataset root",nodeOf(category).value("id").toString());
        require(category->childCount()==3,"S2 three generations stay in the same parent",sourcesOf(categories).join('|'));
        QStringList titles;
        for(int index=0;index<category->childCount();++index)titles<<category->child(index)->text(0);
        require(titles.join(QLatin1Char('|'))==QStringLiteral("表面1|表面2|表面3"),
            "S2 generation titles keep product ordinals",titles.join('|'));
    }

    // S3：单源 UseData 裁切采用/切回原始体并重测，表面分类恒为 1。
    {
        ObjectBrowser browser;
        browser.resize(640,480);
        const QJsonArray adoptedSources{source("A","crop:1",true)};
        const QJsonArray adoptedNodes{meshNode("A","0:1","1"),meshNode("A","0:2","2")};
        const QJsonArray adoptedModules{surfaceNode("A","0:1","0:1",1),surfaceNode("A","gen:2","0:2",2)};
        browser.SetObjects(graphOf(adoptedSources,adoptedNodes),{},adoptedModules,"crop:1",{});
        auto* tree=browser.findChild<QTreeWidget*>(QStringLiteral("workbenchObjects"));
        auto categories=surfaceCategories(tree);
        require(categories.size()==1&&categories.value(0)->childCount()==2,
            "S3 adopting a crop keeps one 表面 category",sourcesOf(categories).join('|'));
        const QJsonArray originalSources{source("A","root-A:1",true)};
        const QJsonArray originalNodes{meshNode("A","0:1","1"),meshNode("A","0:2","2"),meshNode("A","0:3","3")};
        const QJsonArray originalModules{surfaceNode("A","0:1","0:1",1),
            surfaceNode("A","gen:2","0:2",2),surfaceNode("A","0:3","0:3",3)};
        browser.SetObjects(graphOf(originalSources,originalNodes),{},originalModules,"root-A:1",{});
        categories=surfaceCategories(tree);
        require(categories.size()==1&&categories.value(0)->childCount()==3,
            "S3 switching back to the original volume keeps one 表面 category",sourcesOf(categories).join('|'));
    }

    // S4：无正式表面 → 不生成“表面”分类（单源/双源都一样）。
    {
        ObjectBrowser browser;
        browser.resize(640,480);
        const QJsonArray dualSources{source("A","root-A:1",true),source("B","root-B:1",false)};
        browser.SetObjects(graphOf(dualSources,{}),{},{},"root-A:1",{});
        auto* tree=browser.findChild<QTreeWidget*>(QStringLiteral("workbenchObjects"));
        require(surfaceCategories(tree).isEmpty(),"S4 dual-source without surfaces shows no 表面 category",
            sourcesOf(surfaceCategories(tree)).join('|'));
        const QJsonArray singleSources{source("A","root-A:1",true)};
        browser.SetObjects(graphOf(singleSources,{}),{},{},"root-A:1",{});
        require(surfaceCategories(tree).isEmpty(),"S4 single-source without surfaces shows no 表面 category",
            sourcesOf(surfaceCategories(tree)).join('|'));
    }

    // S5：双源同裸 ref（如 0:1）→ represented 源限定，第二源的图节点不被吞。
    {
        ObjectBrowser browser;
        browser.resize(640,480);
        const QJsonArray sources{source("A","root-A:1",true),source("B","root-B:1",false)};
        const QJsonArray nodes{meshNode("A","0:1","1"),meshNode("B","0:1","1")};
        const QJsonArray moduleNodes{surfaceNode("A","0:1","0:1",1)};
        browser.SetObjects(graphOf(sources,nodes),{},moduleNodes,"root-A:1",{});
        auto* tree=browser.findChild<QTreeWidget*>(QStringLiteral("workbenchObjects"));
        const auto categories=surfaceCategories(tree);
        require(categories.size()==1,"S5 same bare refs still merge into one 表面 category",sourcesOf(categories).join('|'));
        QStringList leafSources;
        for(int index=0;index<categories.value(0)->childCount();++index)
            leafSources<<nodeOf(categories.value(0)->child(index))["sourceDatasetId"].toString();
        leafSources.sort();
        require(categories.value(0)->childCount()==2
            &&leafSources.join(QLatin1Char('|'))==QStringLiteral("A|B"),
            "S5 source-qualified represented keeps both source leaves",leafSources.join('|'));
    }

    // S6：顶层“表面”上新建分组/拖拽/跨源拒绝，双源退回单源后唯一分类归位且无悬空选中。
    {
        ObjectBrowser browser;
        browser.resize(640,480);
        const QJsonArray sources{source("A","root-A:1",true),source("B","root-B:1",false)};
        const QJsonArray sourcesB{source("A","root-A:1",false),source("B","root-B:1",true)};
        const QJsonArray nodes{meshNode("A","0:1","1"),meshNode("B","1:1","1")};
        const QJsonArray moduleNodes{surfaceNode("A","0:1","0:1",1),
            surfaceNode("B","1:1","1:1",1)};
        browser.SetObjects(graphOf(sources,nodes),{},moduleNodes,"root-A:1",{});
        auto* tree=browser.findChild<QTreeWidget*>(QStringLiteral("workbenchObjects"));
        auto categories=surfaceCategories(tree);
        require(categories.size()==1&&categories.value(0)->childCount()==2,
            "S6 dual-source fixture starts with one 表面 category",sourcesOf(categories).join('|'));
        auto* globalCategory=categories.value(0);
        tree->setCurrentItem(globalCategory);globalCategory->setSelected(true);
        browser.AddLocalGroup();
        auto groups=findItems(tree,[](const QJsonObject& node){
            return node["kind"].toString()==QStringLiteral("group")&&node["isLocal"].toBool()
                &&node["parentKey"].toString()==QStringLiteral("surface");});
        require(groups.size()==1
            &&nodeOf(groups.value(0))["sourceDatasetId"].toString()==QStringLiteral("A")
            &&groups.value(0)->parent()&&nodeOf(groups.value(0)->parent())["id"].toString()
                ==QStringLiteral("category:surface"),
            "S6 new group under the merged 表面 belongs to the current source A",
            groups.isEmpty()?QString():nodeOf(groups.value(0))["id"].toString());
        auto* groupA=groups.value(0);
        tree->setCurrentItem(groupA);groupA->setSelected(true);
        browser.AddLocalGroup();
        groups=findItems(tree,[](const QJsonObject& node){
            return node["kind"].toString()==QStringLiteral("group")&&node["isLocal"].toBool()
                &&node["parentKey"].toString()==QStringLiteral("surface");});
        require(groups.size()==2&&groupA->childCount()==1,
            "S6 selected surface group accepts a nested group",QStringLiteral("groups=%1")
                .arg(groups.size()));
        browser.SetObjects(graphOf(sourcesB,nodes),{},moduleNodes,"root-B:1",{});
        categories=surfaceCategories(tree);
        require(categories.size()==1,"S6 switching the current source keeps one 表面 category",sourcesOf(categories).join('|'));
        globalCategory=categories.value(0);
        tree->setCurrentItem(globalCategory);globalCategory->setSelected(true);
        browser.AddLocalGroup();
        QTreeWidgetItem* groupB=nullptr;
        for(auto* item:findItems(tree,[](const QJsonObject& node){
                return node["kind"].toString()==QStringLiteral("group")&&node["isLocal"].toBool()
                    &&node["parentKey"].toString()==QStringLiteral("surface")
                    &&node["sourceDatasetId"].toString()==QStringLiteral("B");}))
            groupB=item;
        require(groupB!=nullptr,"S6 current source B also creates its own surface group",
            QStringLiteral("source=B"));
        require(!browser.SimulateRoiDrop(groupB,groupA),
            "S6 cross-source group drop into another source's group is rejected",QString());
        require(browser.SimulateRoiDrop(groupB,globalCategory),
            "S6 dropping a group back onto the merged 表面 category is allowed",QString());
        QCoreApplication::processEvents();
        tree->setCurrentItem(groupB);groupB->setSelected(true);
        const QJsonArray singleNodes{meshNode("A","0:1","1")};
        const QJsonArray singleModules{surfaceNode("A","0:1","0:1",1)};
        browser.SetObjects(graphOf(QJsonArray{source("A","root-A:1",true)},singleNodes),{},
            singleModules,"root-A:1",{});
        categories=surfaceCategories(tree);
        require(categories.size()==1,"S6 falling back to a single source keeps one 表面 category",
            sourcesOf(categories).join('|'));
        auto* singleCategory=categories.value(0);
        require(nodeOf(singleCategory)["id"].toString()==QStringLiteral("category:A:surface")
            &&singleCategory->parent()!=nullptr
            &&nodeOf(singleCategory->parent())["kind"].toString()==QStringLiteral("root"),
            "S6 single-source 表面 returns under the dataset root",nodeOf(singleCategory)["id"].toString());
        require(browser.GetSelectionContext().count==0,
            "S6 vanished source-B selection leaves no dangling current row",
            QStringLiteral("count=%1").arg(browser.GetSelectionContext().count));
    }
    std::cout<<"PASS: SurfaceSingleParent.S1-S6 merged parent, source-qualified routing and groups"<<std::endl;
}

void CheckAtomicResultRetention(TestWindow& window,QTreeWidget& tree)
{
    class RetentionFixture final : public HostFeature {
    public:
        std::shared_ptr<TrustedDataPort> data;
        std::string_view GetFeatureId() const noexcept override {return "retention-menu-fixture";}
        bool AttachHost(const HostFeatureContext& context) override {data=context.data;return bool(data);}
        bool DetachHost() override {data.reset();return true;}
        bool OnHostTick() override {return false;}
    };
    const auto fixture=std::make_shared<RetentionFixture>();
    const auto session=window.GetSession();
    Check(session->AttachFeature(fixture),"retention menu test obtained the real data port");
    const auto data=fixture->data;
    GridGeometry3D geometry;
    geometry.extent={0,1,0,0,0,0};
    geometry.dimensions={2,1,1};
    auto pixels=std::make_shared<const std::vector<std::uint8_t>>(2,1);
    const auto payload=std::make_shared<const LabelMap3DPayload>(geometry,pixels);
    const auto publish=[&](DataRevisionRef parent){
        const DataRevisionRef ref{data->CreateDataEntityId(),1};
        DataRevisionDraft draft{ref.entityId,0,DataTypes::labelMap3D,{{"source",parent}},payload,
            DataProvenance{"org.mvvcvtk.part.fixture","result","1","{}"}};
        draft.lifetimeScope=data->CreateDataEntityId();
        draft.lifetimePolicy=DataLifetimePolicy::ExplicitRetirement;
        DataTransaction tx;
        tx.outputs.push_back(std::move(draft));
        Check(data->SetDataCommit(std::move(tx)).status==DataCommitStatus::Succeeded,"retention fixture published");
        return ref;
    };
    const auto result=publish(session->GetImageDescriptor()->dataRevision);
    const auto downstream=publish(result);
    auto& workflow=window.GetWorkflow();
    Check(workflow.setResultRetained(result,true).status==DataCommitStatus::Succeeded,"retention fixture kept result");
    const auto find=[&]() -> QTreeWidgetItem* {
        for(QTreeWidgetItemIterator it(&tree);*it;++it){
            const auto node=(*it)->data(0,Qt::UserRole).toJsonObject();
            if(node["id"]=="published:"+GetRefText(result))return *it;
        }
        return nullptr;
    };
    const auto deleteRow=[&] {
        Check(Wait([&]{return !workflow.GetBusyOperation();},5000),"retention menu waits for dataset admission");
        Check(Wait([&]{return find()!=nullptr;},5000),"retained result appeared in scene tree");
        auto* item=find();
        tree.clearSelection();
        for(auto* parent=item->parent();parent;parent=parent->parent())parent->setExpanded(true);
        tree.scrollToItem(item);
        const auto point=tree.visualItemRect(item).center();
        bool confirmed=false;
        QTimer answer;
        QObject::connect(&answer,&QTimer::timeout,&answer,[&]{
            auto* dialog=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if(!dialog || dialog->windowTitle()!=QStringLiteral("删除结果"))return;
            auto* yes=dialog->button(QMessageBox::Yes);
            if(!yes)return;
            confirmed=true;
            yes->click();
        });
        answer.start(20);
        DrivePopupInteraction([&]{QMetaObject::invokeMethod(&tree,"customContextMenuRequested",Q_ARG(QPoint,point));},
            [&]{
                auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if(!menu)return false;
                for(auto* action:menu->actions()){
                    if(action->text()!=QStringLiteral("删除结果") || !action->isEnabled())continue;
                    menu->close();
                    action->trigger();
                    return true;
                }
                return false;
            },"retained result delete menu did not open");
        Check(confirmed,"the real delete confirmation was accepted");
    };
    deleteRow();
    const auto rejected=[&]{
        for(const auto value:window.GetRecords().GetRecords()["records"].toArray()){
            const auto record=value.toObject();
            if(record["action"]=="UnloadResult" && record["status"]=="Failed"
                && record["parameters"].toObject()["graphRevision"]==GetRefText(result)
                && record["result"].toObject()["blockers"].toArray().contains("DerivedRevision"))return true;
        }
        return false;
    };
    Check(Wait(rejected,5000) && workflow.getResultRetained(result) && data->GetData(data->GetDataGraph(),result),
        "B6a-08 a refused delete cleared retention or lost the downstream blocker");
    Check(workflow.unloadResult(downstream,false).status==DataCommitStatus::Succeeded,"downstream result retired");
    deleteRow();
    Check(Wait([&]{return !workflow.getResultRetained(result) && !data->GetData(data->GetDataGraph(),result);},5000),
        "B6a-08 a successful delete did not retire the result and retention together");
    // —— 模块 B：非当前体数据结果 / 裁切输出 / 目录记录三类保留产物删除都直接成功。
    const auto publishAs=[&](const char* producer){
        const DataRevisionRef ref{data->CreateDataEntityId(),1};
        DataRevisionDraft draft{ref.entityId,0,DataTypes::labelMap3D,{{"source",session->GetImageDescriptor()->dataRevision}},payload,
            DataProvenance{producer,"result","1","{}"}};
        draft.lifetimeScope=data->CreateDataEntityId();
        draft.lifetimePolicy=DataLifetimePolicy::ExplicitRetirement;
        DataTransaction tx; tx.outputs.push_back(std::move(draft));
        Check(data->SetDataCommit(std::move(tx)).status==DataCommitStatus::Succeeded,"module-B fixture published");
        Check(workflow.setResultRetained(ref,true).status==DataCommitStatus::Succeeded,"module-B fixture kept");
        return ref;
    };
    const auto currentRef=GetRefText(session->GetImageDescriptor()->dataRevision);
    const auto volumeResult=publishAs("OrthogonalCrop");
    const auto cropResult=publishAs("OrthogonalCrop");
    const auto catalogResult=publishAs("OrthogonalCrop");
    const auto graphNode=[&](const DataRevisionRef& ref,bool volume){
        return QJsonObject{{"ref",GetRefText(ref)},{"sourceDatasetId","A"},{"producer","OrthogonalCrop"},
            {"operation","result"},{"type","org.mvvcvtk.label-map-3d"},
            {"parents",QJsonArray{currentRef}},{"order","9900000000"},
            {"isVolume",volume},{"isRetained",true}};
    };
    const QJsonArray fixtureSources{QJsonObject{{"datasetId","A"},{"isCurrent",true},{"volumeRef",currentRef}}};
    ObjectBrowser volumeBrowser; volumeBrowser.resize(480,320); volumeBrowser.show();
    volumeBrowser.SetObjects(QJsonObject{{"nodes",QJsonArray{graphNode(volumeResult,true)}},{"sources",fixtureSources}},
        {}, {}, currentRef, {});
    auto* volumeTree=volumeBrowser.findChild<QTreeWidget*>("workbenchObjects");
    Check(volumeTree,"module-B volume tree exists");
    QJsonObject volumePatch, rootClosePatch;
    for(QTreeWidgetItemIterator it(volumeTree);*it;++it){
        const auto node=(*it)->data(0,Qt::UserRole).toJsonObject();
        if(node["id"].toString()=="published:"+GetRefText(volumeResult))
            volumePatch=node["patches"].toObject()["UnloadResult"].toObject();
        if(node["kind"].toString()=="root" && node["status"].toString()==QStringLiteral("当前输入"))
            rootClosePatch=node["patches"].toObject()["UnloadResult"].toObject();
    }
    Check(volumePatch.value("isResult").toBool() && volumePatch.value("releaseRetained").toBool(),
        "B15 a non-current volume result patch retires retention");
    Check(!rootClosePatch.contains("isResult") && !rootClosePatch.contains("releaseRetained"),
        "B15 closing the current dataset never auto-releases retention");
    ObjectBrowser cropBrowser; cropBrowser.resize(480,320); cropBrowser.show();
    cropBrowser.SetObjects(QJsonObject{{"nodes",QJsonArray{graphNode(cropResult,true)}},{"sources",fixtureSources}},
        {}, QJsonArray{QJsonObject{{"id","crop-output:"+GetRefText(cropResult)},{"module","Crop"},{"sourceDatasetId","A"},
            {"title","裁切结果 1"},{"actions",QJsonArray{"ViewOutput"}},
            {"patches",QJsonObject{{"ViewOutput",QJsonObject{{"revision",GetRefText(cropResult)}}}}}}}, currentRef, {});
    auto* cropTree=cropBrowser.findChild<QTreeWidget*>("workbenchObjects");
    Check(cropTree,"module-B crop tree exists");
    QJsonObject cropPatch;
    QTreeWidgetItem* cropRow=nullptr;
    for(QTreeWidgetItemIterator it(cropTree);*it;++it){
        const auto node=(*it)->data(0,Qt::UserRole).toJsonObject();
        if(node["kind"].toString()=="crop-result" && node["ref"].toString()==GetRefText(cropResult)){
            cropPatch=node["patches"].toObject()["UnloadResult"].toObject();
            cropRow=*it;
        }
    }
    Check(cropPatch.value("isResult").toBool() && cropPatch.value("releaseRetained").toBool(),
        "B15 a crop result patch retires retention");
    // 右键菜单不再暴露工程/保留入口；裁切输出只有一个“查看报告”。
    Check(cropRow,"module-B crop row exists");
    if(cropRow){
        for(auto* parent=cropRow->parent();parent;parent=parent->parent())parent->setExpanded(true);
        cropTree->scrollToItem(cropRow);
        cropTree->setCurrentItem(cropRow);
        QCoreApplication::processEvents();
        int reportEntries=0;
        bool engineering=false;
        DrivePopupInteraction([&]{QMetaObject::invokeMethod(cropTree,"customContextMenuRequested",
                Q_ARG(QPoint,cropTree->visualItemRect(cropRow).center()));},
            [&]{
                auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if(!menu)return false;
                for(const auto* action:menu->actions()){
                    const auto text=action->text();
                    if(text==QStringLiteral("查看报告"))++reportEntries;
                    if(text==QStringLiteral("查看发布记录")||text==QStringLiteral("长期保留")
                        ||text==QStringLiteral("取消长期保留")||text==QStringLiteral("复制信息")
                        ||text==QStringLiteral("复制节点信息"))engineering=true;
                }
                menu->close();
                return true;
            },"module-B crop menu did not open",5000);
        Check(!engineering,"B15 engineering entries are absent from the user menu");
        Check(reportEntries==1,"B15 crop output keeps exactly one report entry");
    }
    const auto catalog=GetCatalogNodes("Data", QJsonObject{{"isBusy",false}},
        QJsonObject{{"available",true},{"dataRevision",currentRef},{"datasetId","A"}},
        QStringList{"UnloadResult"}, QJsonObject{},
        QJsonObject{{"nodes",QJsonArray{graphNode(catalogResult,false)}}}, QString(), {});
    QJsonObject publishedPatch;
    std::function<void(const QJsonArray&)> findPublished=[&](const QJsonArray& values){
        for(const auto& value:values){
            const auto node=value.toObject();
            if(node["id"].toString()=="published:"+GetRefText(catalogResult))
                publishedPatch=node["patches"].toObject()["UnloadResult"].toObject();
            findPublished(node["children"].toArray());
        }
    };
    findPublished(catalog);
    Check(publishedPatch.value("isResult").toBool() && publishedPatch.value("releaseRetained").toBool(),
        "B15 a published catalog row retires retention");
    const auto deleteDirect=[&](const DataRevisionRef& ref,const QJsonObject& patch,const char* label){
        Check(patch.value("graphRevision").toString()==GetRefText(ref),"B15 patch targets the fixture result");
        auto* panel=window.GetModule("Data");
        Check(panel!=nullptr,"module-B data panel exists");
        if(!panel)return;
        Check(Wait([&]{return !workflow.GetBusyOperation();},5000),"module-B deletion waits for idle");
        const auto id=panel->SendAction("UnloadResult",patch);
        GetComplete(window,id,"Succeeded",15000);
        Check(Wait([&]{return !workflow.getResultRetained(ref) && !data->GetData(data->GetDataGraph(),ref);},5000),label);
    };
    deleteDirect(volumeResult,volumePatch,"B15 non-current volume result deletion released retention");
    deleteDirect(cropResult,cropPatch,"B15 crop result deletion released retention");
    deleteDirect(catalogResult,publishedPatch,"B15 catalog row deletion released retention");
    Check(session->DetachFeature(*fixture),"retention menu fixture detached");
}

void CheckPartUnbatchedRow()
{
    // P3-1：未分批零件左列只放组名，件数只在右侧状态列出现一次。
    const QJsonObject binding{{"objectHigh","1"},{"objectLow","2"},{"setHigh","3"},{"setLow","4"}};
    const QJsonObject state{{"hasCurrentParts",true},{"source","A:1"},{"setHigh","3"},{"setLow","4"},
        {"parts",QJsonArray{QJsonObject{{"binding",binding},{"name","零件A"},{"labelId","1"},
            {"volumeMM3",1.5},{"voxelCount","10"},{"visible",true},{"selected",false}}}},
        {"batches",QJsonArray{}},{"previewChanges",QJsonObject{}},{"partListLimit",100}};
    const QJsonArray nodes=GetCatalogNodes("Part",state,
        QJsonObject{{"available",true},{"dataRevision","A:1"},{"datasetId","A"}},
        QStringList{},QJsonObject{},QJsonObject{},QString(),{});
    QJsonObject unbatched;
    std::function<void(const QJsonArray&)> findUnbatched=[&](const QJsonArray& values){
        for(const auto& value:values){
            const auto node=value.toObject();
            if(node["id"].toString()=="parts-unbatched")unbatched=node;
            findUnbatched(node["children"].toArray());
        }
    };
    findUnbatched(nodes);
    Check(!unbatched.isEmpty(),"P3-1 unbatched part row exists");
    Check(unbatched["title"].toString()==QStringLiteral("其他零件")
        && unbatched["status"].toString()==QStringLiteral("1 件"),
        "P3-1 unbatched row shows the count once, on the right");
}

void CheckSceneCheckboxProjection()
{
    ObjectBrowser browser;
    browser.resize(480,320);
    browser.show();
    int visibilityWrites=0;
    browser.onAction=[&](const QString& module,const QString& action,const QJsonObject& patch){
        if (module=="Roi" && action=="Visibility" && patch.value("isVisible").isBool()) ++visibilityWrites;
    };
    QJsonObject first{{"roi","first:1"},{"name","first"},{"group","group"},{"isVisible",true}};
    const QJsonObject second{{"roi","second:1"},{"name","second"},{"group","group"},{"isVisible",false}};
    const QJsonObject draftPart{{"id","edit-preview:1"},{"module","Part"}};
    const QJsonObject draftArtifact{{"id","artifact-candidate:1"},{"module","Artifact"}};
    auto* tree=browser.findChild<QTreeWidget*>("workbenchObjects");
    Check(tree,"scene tree exists");
    const auto find=[&](const QString& id)->QTreeWidgetItem* {
        for (QTreeWidgetItemIterator it(tree);*it;++it)
            if ((*it)->data(0,Qt::UserRole).toJsonObject()["id"]==id) return *it;
        return nullptr;
    };
    browser.SetObjects({}, {first,second}, {draftPart,draftArtifact}, "volume:1", {"Visibility"});
    tree->expandAll();
    QCoreApplication::processEvents();
    auto* leaf=find("roi:first:1");
    Check(leaf && leaf->checkState(0)==Qt::Checked && leaf->parent()->checkState(0)==Qt::PartiallyChecked,
        "exact ROI visibility initializes the leaf and the group");
    Check(!find("edit-preview:1") && !find("artifact-candidate:1"),"unpublished candidates are absent from the scene");
    QStyleOptionViewItem style;
    style.initFrom(tree);
    style.widget=tree;
    style.rect=tree->visualItemRect(leaf);
    style.features|=QStyleOptionViewItem::HasCheckIndicator;
    style.checkState=leaf->checkState(0);
    const auto point=tree->style()->subElementRect(QStyle::SE_ItemViewItemCheckIndicator,&style,tree).center();
    for (const auto button:{Qt::RightButton,Qt::MiddleButton,Qt::LeftButton}) {
        QMouseEvent press(QEvent::MouseButtonPress,point,button,button,Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease,point,button,Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(tree->viewport(),&press);
        QApplication::sendEvent(tree->viewport(),&release);
        const bool toggles=button==Qt::LeftButton;
        Check(visibilityWrites==(toggles?1:0) && leaf->checkState(0)==(toggles?Qt::Unchecked:Qt::Checked),
            "only a left checkbox gesture writes ROI visibility");
    }
    first["isVisible"]=false;
    const QJsonObject published{{"id","part:formal"},{"module","Part"},{"title","formal"}};
    browser.SetObjects({}, {first,second}, {published}, "volume:1", {"Visibility"});
    leaf=find("roi:first:1");
    Check(leaf && leaf->checkState(0)==Qt::Unchecked && leaf->parent()->checkState(0)==Qt::Unchecked
        && visibilityWrites==1 && find("published:formal"),
        "refreshed, hidden ROI and the formal scene row match publication state");
}
// Stage-14 零件对象树契约：具体零件行逐个可勾选显隐（按行绑定提交，不依赖选中），
// 批次三态精确汇总，历史零件分割结果集不再投影。
void CheckPartTreeVisibilityProjection()
{
    const auto binding=[](const QString& objectLow) {
        return QJsonObject{{"objectHigh","1"},{"objectLow",objectLow},{"setHigh","1"},{"setLow","1"},
            {"resultRevision","7"}};
    };
    const auto stableKey=[](const QJsonObject& value) {
        auto key=value; key.remove("resultRevision");
        return QString::fromUtf8(QJsonDocument(key).toJson(QJsonDocument::Compact));
    };
    const auto partId=[](const QJsonObject& value) {
        return QStringLiteral("part:")
            +QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact));
    };
    const auto part=[](const QJsonObject& value,const QString& label,bool visible) {
        return QJsonObject{{"binding",value},{"labelId",label},{"name",""},
            {"voxelCount","8"},{"volumeMM3",1.5},{"visible",visible},{"selected",false}};
    };
    const auto b1=binding("1"), b2=binding("2"), b3=binding("3");
    const auto makeState=[&](bool v1,bool v2,bool v3) {
        return QJsonObject{{"hasCurrentParts",true},{"source","1:1"},
            {"setHigh","1"},{"setLow","1"},{"partListLimit","100"},{"relations",QJsonArray{}},
            {"parts",QJsonArray{part(b1,"1",v1),part(b2,"2",v2),part(b3,"3",v3)}},
            {"batches",QJsonArray{QJsonObject{{"id","seg|1:1|1|1|1"},{"name","零件分割结果1"},
                {"kind","segmentation"},{"sequence",1},{"source","1:1"},
                {"setHigh","1"},{"setLow","1"},
                {"members",QJsonArray{stableKey(b1),stableKey(b2),stableKey(b3)}}}}}};
    };
    const QJsonObject input{{"datasetId","fixture-source"}};
    const auto tag=[&](QJsonObject node) {
        std::function<void(QJsonObject&)> walk=[&](QJsonObject& current) {
            current["module"]="Part";
            if(current["sourceDatasetId"].toString().isEmpty())
                current["sourceDatasetId"]="fixture-source";
            QJsonArray children;
            for(const auto& child:current["children"].toArray()){
                auto nested=child.toObject(); walk(nested); children.append(nested);
            }
            current["children"]=children;
        };
        walk(node);
        return node;
    };
    const auto project=[&](const QJsonObject& state) {
        const auto root=GetCatalogNodes("Part",state,input,{"Catalog"},QJsonObject{},
            QJsonObject{}, {}, {}).first().toObject();
        QJsonArray groups;
        for(const auto& child:root["children"].toArray()) {
            const auto node=child.toObject(); const auto id=node["id"].toString();
            // 批次/其他零件/显示更多直接挂在零件分割下；对象树只消费这些分组节点。
            if(id.startsWith(QStringLiteral("part-batch:"))||id==QStringLiteral("parts-unbatched")
                ||id==QStringLiteral("parts-show-more")) groups.append(tag(node));
        }
        return groups;
    };
    // 数据图刻意带两个零件分割结果集（真实提交与目录修订快照）：对象树都不得投影。
    const QJsonObject graph{{"sources",QJsonArray{QJsonObject{{"datasetId","fixture-source"},
        {"displayName","fixture-source"},{"isCurrent",true},
        {"volume",QJsonObject{{"ref","1:1"},{"status","当前输入"}}}}}},
        {"nodes",QJsonArray{
            QJsonObject{{"ref","9:1"},{"type","org.mvvcvtk.part-segmentation.result-set"},
                {"producer","part-segmentation"},{"operation","commit"},{"order","2"},
                {"isVolume",false},{"sourceDatasetId","fixture-source"}},
            QJsonObject{{"ref","8:1"},{"type","org.mvvcvtk.part-segmentation.result-set"},
                {"producer","part-segmentation"},{"operation","edit-catalog"},{"order","3"},
                {"isVolume",false},{"sourceDatasetId","fixture-source"}}}}};
    ObjectBrowser browser;
    browser.resize(480,700);
    int partWrites=0,batchWrites=0;
    QString lastAction,lastPartId,lastBatchId;
    bool lastVisible=true;
    QJsonObject lastTarget;
    browser.onAction=[&](const QString& module,const QString& action,const QJsonObject& patch){
        if(module!="Part")return;
        if(action=="SetPartVisible"){
            ++partWrites;lastAction=action;lastVisible=patch["isVisible"].toBool();
            lastTarget=patch["target"].toObject();lastPartId=patch["$objectId"].toString();
        }else if(action=="SetBatchVisible"){
            ++batchWrites;lastAction=action;lastVisible=patch["isVisible"].toBool();
            lastBatchId=patch["batchId"].toString();
        }
    };
    auto* tree=browser.findChild<QTreeWidget*>("workbenchObjects");
    Check(tree,"part projection builds the shared object tree");
    const auto find=[&](const QString& id) -> QTreeWidgetItem* {
        for(QTreeWidgetItemIterator it(tree);*it;++it)
            if((*it)->data(0,Qt::UserRole).toJsonObject()["id"].toString()==id)return *it;
        return nullptr;
    };
    browser.SetObjects(graph,{},project(makeState(true,true,true)),"1:1",{});
    int batchCount=0; QTreeWidgetItem* batch=nullptr;
    for(QTreeWidgetItemIterator it(tree);*it;++it)
        if((*it)->data(0,Qt::UserRole).toJsonObject()["id"].toString()
                .startsWith(QStringLiteral("part-batch:"))){batch=*it;++batchCount;}
    Check(batchCount==1&&batch,"the part catalog shows exactly one current batch node");
    Check(batch&&batch->text(0)==QStringLiteral("零件分割结果1")&&batch->text(1)==QStringLiteral("3 件")
        &&!batch->text(0).contains(QStringLiteral("·")),
        "batch row shows its readable name once and the count in the status column");
    Check(find("parts-all")==nullptr,"no 全部零件 intermediate directory remains");
    const auto batchItemId=batch?batch->data(0,Qt::UserRole).toJsonObject()["id"].toString():QString();
    Check(batch->data(0,Qt::UserRole).toJsonObject()["kind"].toString()==QStringLiteral("part-batch")
        && batch->checkState(0)==Qt::Checked,"current batch starts fully visible");
    Check(batch->childCount()==3,"current batch projects every part");
    for(int index=0;index<batch->childCount();++index){
        Check(batch->child(index)->flags()&Qt::ItemIsUserCheckable,
            "every projected part leaf is user-checkable");
        Check(batch->child(index)->checkState(0)==Qt::Checked,
            "every projected part leaf starts checked");
    }
    bool historyTitle=false;
    for(QTreeWidgetItemIterator it(tree);*it;++it)
        if((*it)->text(0).startsWith(QStringLiteral("历史分割结果")))historyTitle=true;
    Check(!historyTitle&&find("part-history-results")==nullptr,
        "no 历史分割结果 container is projected");
    Check(find("published:9:1")==nullptr&&find("published:8:1")==nullptr,
        "historical part result sets are not projected as catalog rows");
    // 不选中该行，直接勾选第二个零件：动作必须携带该行绑定，而不是 selected。
    auto* targetRow=batch->child(1);
    Check(!targetRow->isSelected(),"the toggled part row is not selected");
    targetRow->setCheckState(0,Qt::Unchecked);
    Check(partWrites==1&&lastAction==QStringLiteral("SetPartVisible"),
        "an individual part checkbox writes SetPartVisible");
    Check(lastTarget==b2&&lastPartId==partId(b2),
        "the part action carries the exact row binding and object id");
    Check(!lastVisible,"the part action reflects the unchecked state");
    Check(batch->checkState(0)==Qt::PartiallyChecked,
        "the batch row aggregates a single hidden part immediately");
    // 批次整勾选下发 SetBatchVisible；再以目录刷新验证三态与逐件复选框。
    batch->setCheckState(0,Qt::Unchecked);
    Check(batchWrites==1&&lastAction==QStringLiteral("SetBatchVisible")
        && lastBatchId==QStringLiteral("seg|1:1|1|1|1")&&!lastVisible,
        "the batch checkbox writes SetBatchVisible for the whole batch");
    browser.SetObjects(graph,{},project(makeState(true,false,true)),"1:1",{});
    batch=find(batchItemId);
    Check(batch&&batch->checkState(0)==Qt::PartiallyChecked,
        "batch tri-state follows the refreshed catalog");
    Check(find(partId(b1))&&find(partId(b1))->checkState(0)==Qt::Checked
        && find(partId(b2))&&find(partId(b2))->checkState(0)==Qt::Unchecked
        && find(partId(b3))&&find(partId(b3))->checkState(0)==Qt::Checked,
        "each part checkbox follows its own refreshed visibility");
    browser.SetObjects(graph,{},project(makeState(false,false,false)),"1:1",{});
    batch=find(batchItemId);
    Check(batch&&batch->checkState(0)==Qt::Unchecked
        && find(partId(b1))&&find(partId(b1))->checkState(0)==Qt::Unchecked,
        "an all-hidden catalog leaves the batch and every part unchecked");
    // 严格按体素数取前 100：体素多但体积小的件优先于体素少但体积大的件。
    {
        QJsonArray manyParts, manyMembers;
        QJsonObject editingBinding;
        QString retainedKey;
        for (int index = 0; index < 130; ++index) {
            const auto binding = QJsonObject{{"objectHigh","1"},{"objectLow",QString::number(index+1)},
                {"setHigh","1"},{"setLow","1"},{"resultRevision","7"}};
            // 0 号：1 体素 / 体积 100；1 号：131 体素 / 体积 1；其余 130-index 体素 / 体积 1000。
            const auto voxels = index == 0 ? 1 : index == 1 ? 131 : 130 - index;
            const auto volume = index == 0 ? 100.0 : index == 1 ? 1.0 : 1000.0;
            manyParts.append(QJsonObject{{"binding",binding},{"labelId",QString::number(index+1)},{"name",""},
                {"voxelCount",QString::number(voxels)},{"volumeMM3",volume},{"visible",true},
                {"selected",index==120}});
            manyMembers.append(stableKey(binding));
            if (index == 125) editingBinding = binding;
            if (index == 121) retainedKey = stableKey(binding);
        }
        const QJsonObject manyState{{"hasCurrentParts",true},{"source","1:1"},{"setHigh","1"},{"setLow","1"},
            {"partListLimit","100"},{"relations",QJsonArray{}},
            {"parts",manyParts},
            {"editingParts",QJsonArray{QJsonObject{{"binding",editingBinding}}}},
            {"batches",QJsonArray{QJsonObject{{"id","seg|1:1|1|1|9"},{"name","零件分割结果9"},
                {"kind","segmentation"},{"sequence",9},{"source","1:1"},{"setHigh","1"},{"setLow","1"},
                {"members",manyMembers}}}}};
        QSet<QString> retained{retainedKey};
        const auto root=GetCatalogNodes("Part",manyState,input,{"Catalog"},QJsonObject{},
            QJsonObject{}, {}, retained).first().toObject();
        QJsonObject manyBatch;
        for(const auto& child:root["children"].toArray())
            if(child.toObject()["id"].toString().startsWith(QStringLiteral("part-batch:")))
                manyBatch=child.toObject();
        const auto emitted=manyBatch["children"].toArray();
        Check(manyBatch["title"].toString()==QStringLiteral("零件分割结果9")
            &&manyBatch["status"].toString()==QStringLiteral("130 件"),
            "large batch keeps the readable name and a single count column");
        Check(emitted.size()==103,"the first 100 plus selected/editing/retained parts stay projected");
        const auto lowOf=[](const QJsonValue& value) {
            return value.toObject()["binding"].toObject()["objectLow"].toString().toInt();
        };
        Check(!emitted.isEmpty()&&lowOf(emitted.first())==2,
            "the largest voxel count ranks first even when its volume is smallest");
        QSet<int> projected;
        for(const auto& value:emitted) projected.insert(lowOf(value));
        Check(!projected.contains(1),
            "a large-volume but low-voxel part is excluded by strict voxel ranking");
        Check(projected.contains(121)&&projected.contains(122)&&projected.contains(126),
            "selected, retained and editing parts outside the top 100 remain projected");
        // 除保留项外，前 100 的体素数必须单调不增。
        qulonglong previous=std::numeric_limits<qulonglong>::max();
        bool descending=true;
        int ranked=0;
        for(const auto& value:emitted){
            const auto low=lowOf(value);
            if(low==121||low==122||low==126)continue;
            const auto index=low-1;
            const auto voxels=index==0?1ULL:index==1?131ULL:static_cast<qulonglong>(130-index);
            if(voxels>previous)descending=false;
            previous=voxels;
            ++ranked;
        }
        Check(ranked==100&&descending,"the top 100 are emitted in voxelCount descending order");
    }
}
// ROI 显隐动作失败（后端目录完全不变）时，刷新仍必须把复选框拉回后端 isVisible。
void CheckObjectTreeVisibilityReadback()
{
    ObjectBrowser browser;
    browser.resize(480,320);
    browser.show();
    int writes=0;
    browser.onAction=[&](const QString& module,const QString& action,const QJsonObject&){
        if(module=="Roi" && action=="Visibility") ++writes; // 模拟失败：不回写目录
    };
    const QJsonObject hidden{{"roi","readback:1"},{"name","readback"},{"isVisible",false}};
    auto* tree=browser.findChild<QTreeWidget*>("workbenchObjects");
    Check(tree,"visibility readback tree exists");
    const auto find=[&](const QString& id)->QTreeWidgetItem* {
        for(QTreeWidgetItemIterator it(tree);*it;++it)
            if((*it)->data(0,Qt::UserRole).toJsonObject()["id"]==id)return *it;
        return nullptr;
    };
    browser.SetObjects({}, {hidden}, {}, "volume:1", {"Visibility"});
    tree->expandAll();QCoreApplication::processEvents();
    auto* leaf=find("roi:readback:1");
    Check(leaf && leaf->checkState(0)==Qt::Unchecked,"hidden ROI starts unchecked");
    leaf->setCheckState(0,Qt::Checked);
    QCoreApplication::processEvents();
    Check(writes==1 && leaf->checkState(0)==Qt::Checked,"user check writes the ROI visibility action");
    // 目录未变化（动作失败）：pending 行仍按后端 isVisible 回读。
    browser.SetObjects({}, {hidden}, {}, "volume:1", {"Visibility"});
    QCoreApplication::processEvents();
    leaf=find("roi:readback:1");
    Check(leaf && leaf->checkState(0)==Qt::Unchecked,"failed ROI visibility reverts the tree checkbox");
}
}

int CheckUiDatasetSessions(TestWindow& window)
{
    constexpr int timeoutMs = 20000;
    int result = 0;
    try {
        CheckSceneCheckboxProjection();
        CheckPartTreeVisibilityProjection();
        CheckObjectTreeVisibilityReadback();
        CheckSceneContextSelection();
        CheckSurfaceSingleParent();
        Check(Wait([&] { return window.GetIsReady() || !window.GetFailure().isEmpty(); }, timeoutMs)
            && window.GetIsReady(), "UI dataset workbench is ready");
        QTemporaryDir files;
        Check(files.isValid(), "UI dataset fixture directory exists");
        const auto aPath = files.filePath("ui-volume-a.raw");
        const auto bPath = files.filePath("ui-volume-b.raw");
        for (const auto& path : {aPath, bPath}) {
            std::array<float, 512> values{};
            const bool first = path == aPath;
            values.fill(first ? 0.f : 2000.f);
            const std::size_t offset = first ? 0 : values.size() / 2;
            std::fill_n(values.begin() + offset, values.size() / 4, first ? 1000.f : 3000.f);
            QFile file(path);
            Check(file.open(QIODevice::WriteOnly)
                && file.write(reinterpret_cast<const char*>(values.data()), sizeof(values)) == static_cast<qint64>(sizeof(values)),
                "UI dataset RAW fixture is written");
        }

        const auto datasetName = [&] {
            const auto descriptor = window.GetSession()->GetImageDescriptor();
            return descriptor ? QString::fromStdString(descriptor->metadata.identity.datasetId) : QString{};
        };
        auto* tree = window.findChild<QTreeWidget*>("workbenchObjects");
        auto* open = window.findChild<QToolButton*>("openVolume");
        Check(tree && open, "UI dataset tree and Open command exist");
        const auto root = [tree](const QString& name) -> QTreeWidgetItem* {
            for (int index = 0; index < tree->topLevelItemCount(); ++index) {
                auto* item = tree->topLevelItem(index);
                if (item->data(0, Qt::UserRole).toJsonObject()["title"] == name) return item;
            }
            return nullptr;
        };
        const auto import = [&](const QString& path, int x = 8) {
            Check(Wait([] { return !QApplication::activeModalWidget(); }, timeoutMs),
                "the previous import has released the workbench");
            open->click();
            auto* page = window.GetPageWidgetForTest("import");
            Check(page && page->isVisible() && page->SetFieldText("import-file", path),
                "Open shows the actual import form");
            for (int axis = 0; axis < 3; ++axis) {
                auto* dimension = page->findChild<QLineEdit*>(QString("import-dimension-%1").arg(axis));
                auto* spacing = page->findChild<QLineEdit*>(QString("import-spacing-%1").arg(axis));
                Check(dimension && spacing, "import dimension and spacing editors exist");
                dimension->setText(QString::number(axis == 0 ? x : 8));
                spacing->setText("1");
            }
            auto* submit = page->findChild<QPushButton*>("import-action");
            Check(submit && submit->isEnabled(), "actual Import and Use footer is enabled");
            submit->click();
        };
        QString dialogText;
        QString dialogTitle;
        QMessageBox::StandardButton answer = QMessageBox::Ok;
        QTimer dialogTimer;
        QObject::connect(&dialogTimer, &QTimer::timeout, &dialogTimer, [&] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box || box->windowTitle() != dialogTitle) return;
            if (auto* button = box->button(answer)) {
                dialogText = box->text();
                button->click();
            }
        });
        const auto expectFailure = [&](int x, const QString& text) {
            dialogText.clear();
            dialogTitle = QStringLiteral("导入失败");
            answer = QMessageBox::Ok;
            dialogTimer.start(20);
            import(bPath, x);
            const bool shown = Wait([&] { return !dialogText.isEmpty(); }, timeoutMs);
            dialogTimer.stop();
            Check(shown && dialogText.contains(text), "Import failure is visible with the correct reason");
        };

        const auto aName = QStringLiteral("ui-volume-a");
        const auto bName = QStringLiteral("ui-volume-b");
        // Keep the host pointer only while it is owned by the workbench.
        const auto* original = window.GetSession().get();
        import(aPath);
        Check(Wait([&] { return datasetName() == aName && root(aName); }, timeoutMs)
            && window.GetSession().get() == original && tree->topLevelItemCount() == 1,
            "the first UI import uses the original empty session");
        {
            auto* dock = window.findChild<QDockWidget*>("grayHistogramDock");
            auto* report = window.findChild<QAction*>("nav-results");
            auto* data = window.findChild<QAction*>("nav-Data");
            auto* collapse = window.findChild<QAction*>("toggleGrayCollapsed");
            Check(dock && report && data && collapse, "histogram layout commands are present");
            const auto processLayout = [] { QCoreApplication::processEvents(); };
            window.ResetLayout();
            window.resizeDocks({dock}, {315}, Qt::Vertical);
            processLayout();
            const int expanded = dock->height();
            Check(expanded > 240, "histogram uses a non-default logical height");
            report->trigger();
            processLayout();
            Check(dock->isHidden(), "report temporarily hides the histogram");
            window.SaveLayout();
            Check(Wait([&] {
                const auto path = qApp->property("workbenchLayoutPath").toString();
                QSettings saved(path, QSettings::IniFormat);
                const auto layout = QJsonDocument::fromJson(saved.value("center/layout").toByteArray()).object();
                const auto histogram = layout["histogram"].toObject();
                return histogram["visible"].toBool() && !histogram["collapsed"].toBool()
                    && std::abs(histogram["expandedHeight"].toInt() - expanded) <= 2;
            }, timeoutMs), "saving while reporting persists the user's expanded height and visibility");
            window.RestoreLayout();
            Check(dock->isHidden(), "restoring a layout while reporting keeps the dock temporarily hidden");
            data->trigger();
            processLayout();
            Check(!dock->isHidden() && std::abs(dock->height() - expanded) <= 2,
                "report round trip restores the user histogram height");
            collapse->trigger();
            processLayout();
            Check(dock->height() < 180, "collapse shows only the histogram title");
            collapse->trigger();
            processLayout();
            Check(std::abs(dock->height() - expanded) <= 2, "expansion restores the previous logical height");
            dock->hide();
            report->trigger();
            data->trigger();
            processLayout();
            Check(dock->isHidden(), "report round trip preserves explicit hidden state");
            dock->show();
            dock->setFloating(true);
            dock->resize(600, 336);
            processLayout();
            const auto floatingHeight = dock->height();
            report->trigger();
            data->trigger();
            processLayout();
            Check(dock->isFloating() && std::abs(dock->height() - floatingHeight) <= 2,
                "floating histogram restores its logical height");
            auto* lock = window.findChild<QAction*>("lockWorkbenchLayout");
            Check(lock, "histogram layout lock exists");
            lock->setChecked(true);
            window.ResetLayout();
            Check(dock->isFloating(), "locked layout prevents reset");
            lock->setChecked(false);
            window.ResetLayout();
            processLayout();
            Check(!dock->isFloating() && std::abs(dock->height() - 240) <= 2,
                "explicit reset restores the default logical height");
            processLayout();
        }
        CheckAtomicResultRetention(window,*tree);
        CheckPartUnbatchedRow();
#if defined(MANUAL_ROI)
        const auto editor=std::dynamic_pointer_cast<RoiEditingHostFeature>(window.GetTestFeature("roi-editing"));
        Check(static_cast<bool>(editor),"A owns the real ROI editing feature");
        RoiPrimitive sphere;
        sphere.shape=RoiShape::Sphere;
        sphere.origin={-3.,-3.,3.};
        sphere.radius=1.;
        RoiRequest region;
        region.metadata.name="visible-rois-readback";
        region.definition={window.GetSession()->GetImageDescriptor()->dataRevision,{{RoiNodeKind::Primitive,sphere}}};
        const auto created=window.GetSession()->SetRoi(region);
        Check(created.roi.has_value(),"A publishes a formal ROI");
        const auto revision=created.roi->revision;
        const auto roiNodeId="roi:"+GetRefText(revision);
        const auto matchesVisibility=[&](bool visible) {
            const auto host=editor->GetState().visibleRois;
            const auto* row=FindNode(tree,roiNodeId);
            return (std::find(host.begin(),host.end(),revision)!=host.end())==visible
                && row && row->checkState(0)==(visible?Qt::Checked:Qt::Unchecked);
        };
        for (const bool visible : {true,false}) {
            RoiEditingRequest visibility;
            visibility.action=RoiEditingAction::ShowRoi;
            visibility.roi=revision;
            visibility.isVisible=visible;
            Check(editor->SendRequest(visibility).error==RoiError::None
                && Wait([&] { return matchesVisibility(visible); },timeoutMs),
                "the workbench checkbox reads back the exact Host VisibleRois revision");
        }
        // Stage-14 路 D：左树连续勾选 ≥2 个 ROI 时两者必须同时保持勾选与显示，
        // 单独取消其一只影响自己。这里走真实的 ObjectBrowser 复选框路径
        // （itemChanged → SendObjectAction → Roi.Visibility → Host SetVisible）。
        RoiPrimitive second;second.shape=RoiShape::Sphere;second.origin={3.,3.,3.};second.radius=1.;
        RoiRequest region2;region2.metadata.name="visible-rois-readback-2";
        region2.definition={region.definition.source,{{RoiNodeKind::Primitive,second}}};
        const auto created2=window.GetSession()->SetRoi(region2);
        Check(created2.roi.has_value(),"A publishes a second formal ROI for the multi-show regression");
        const auto revision2=created2.roi->revision;
        const auto roiNodeId2="roi:"+GetRefText(revision2);
        // 走真实动作完成后的目录刷新，让对象树投影出第二个 ROI。
        window.GetModule("Roi")->SendAction("Visibility",{{"isVisible",false},{"roi",GetRefText(revision2)}});
        Check(Wait([&] { return FindNode(tree,roiNodeId2)!=nullptr; },timeoutMs),
            "the object tree projects the second formal ROI");
        const auto rowChecked=[&](const QString& id,bool checked) {
            const auto* row=FindNode(tree,id);
            return row && row->checkState(0)==(checked?Qt::Checked:Qt::Unchecked);
        };
        // 两条 ROI 节点按实体身份投影；行身份不依赖显示名称。
        Check(FindNode(tree,roiNodeId)!=nullptr && FindNode(tree,roiNodeId2)!=nullptr
            && FindNode(tree,roiNodeId)!=FindNode(tree,roiNodeId2),
            "both formal ROIs keep distinct object-tree rows keyed by entity identity");
        if(auto* row=FindNode(tree,roiNodeId))row->setCheckState(0,Qt::Unchecked);
        if(auto* row=FindNode(tree,roiNodeId2))row->setCheckState(0,Qt::Unchecked);
        Check(Wait([&] {
            const auto host=editor->GetState().visibleRois;
            return host.empty() && rowChecked(roiNodeId,false) && rowChecked(roiNodeId2,false);
        },timeoutMs),"unchecking both ROI checkboxes clears Host visibleRois");
        if(auto* row=FindNode(tree,roiNodeId))row->setCheckState(0,Qt::Checked);
        if(auto* row=FindNode(tree,roiNodeId2))row->setCheckState(0,Qt::Checked);
        Check(Wait([&] {
            const auto host=editor->GetState().visibleRois;
            return host.size()==2 && rowChecked(roiNodeId,true) && rowChecked(roiNodeId2,true);
        },timeoutMs),"two ROIs checked in a row stay checked and visible together");
        if(auto* row=FindNode(tree,roiNodeId))row->setCheckState(0,Qt::Unchecked);
        Check(Wait([&] {
            const auto host=editor->GetState().visibleRois;
            return host.size()==1 && std::find(host.begin(),host.end(),revision2)!=host.end()
                && rowChecked(roiNodeId,false) && rowChecked(roiNodeId2,true);
        },timeoutMs),"hiding one checked ROI keeps the other ROI checked and visible");
        if(auto* row=FindNode(tree,roiNodeId))row->setCheckState(0,Qt::Checked);
        Check(Wait([&] {
            const auto host=editor->GetState().visibleRois;
            return host.size()==2 && rowChecked(roiNodeId,true) && rowChecked(roiNodeId2,true);
        },timeoutMs),"re-checking the hidden ROI restores both ROIs together");
        // 恢复本用例后续数据集切换步骤依赖的“ROI 未勾选”基线。
        if(auto* row=FindNode(tree,roiNodeId))row->setCheckState(0,Qt::Unchecked);
        if(auto* row=FindNode(tree,roiNodeId2))row->setCheckState(0,Qt::Unchecked);
        Check(Wait([&] {
            return editor->GetState().visibleRois.empty()
                && rowChecked(roiNodeId,false) && rowChecked(roiNodeId2,false);
        },timeoutMs),"multi-ROI checks restore the hidden baseline");

        window.ShowPage("roi");
        auto* roiPage = window.GetPageWidgetForTest("roi");
        Check(roiPage && roiPage->isVisible(), "R1B-P1-01: ROI workbench is visible");
        auto* roiPanel = roiPage->GetPanel();
        Check(roiPanel && bool(roiPanel->onStateChanged), "R1B-P1-01: the real ROI observer refreshes the page");
        const auto mode = [roiPage](const QString& id) {
            auto* button = roiPage->findChild<QAbstractButton*>("roi-mode-" + id);
            Check(button && button->isVisible() && button->isEnabled(), "R1B-P1-01: mode is available");
            return button;
        };
        auto* tier = roiPage->findChild<QAbstractButton*>("roi-tier-intermediate");
        Check(tier && tier->isEnabled(), "R1B-P1-01: intermediate tier is available");
        tier->click();
        auto* rounded = mode("shape-RoundedRectangle");
        auto* brush2d = mode("tool-DrawBrush2D");
        auto* brush3d = mode("tool-DrawBrush3D");
        auto* contour = mode("tool-DrawContour2D");
        auto* cancelRoi = roiPage->findChild<QPushButton*>("roi-cancel");
        const auto cancelDraft = [&] {
            Check(cancelRoi && cancelRoi->isEnabled(), "R1B-P1-01: Cancel is available");
            cancelRoi->click();
            Check(Wait([&] { return !editor->GetState().hasDraft && !roiPage->HasRoiDraft(); }, timeoutMs),
                "R1B-P1-01: cancellation settles the Host and page draft");
        };
        rounded->click();
        Check(Wait([&] { return editor->GetState().hasDraft && roiPage->IsPageActionEnabled("roi-confirm"); }, timeoutMs),
            "R1B-P1-01: rounded rectangle draft opens");
        cancelDraft();
        Check(rounded->isChecked() && rounded->text() == QStringLiteral("✓圆角矩形"),
            "R1B-P1-01: rounded rectangle stays selected with no draft");
        const auto startBrush = [&](QAbstractButton* button, const QString& checkedText) {
            button->click();
            Check(button->isChecked() && button->text() == checkedText && !rounded->isChecked(),
                "R1B-P1-01: brush selection survives the pre-Begin observation");
            Check(Wait([&] {
                const auto state = editor->GetState();
                return state.hasDraft && state.drawingBrushRadius.has_value();
            }, timeoutMs), "R1B-P1-01: the Host starts the selected brush");
            roiPanel->Observe();
            Check(button->isChecked() && button->text() == checkedText && !rounded->isChecked(),
                "R1B-P1-01: brush selection survives subsequent observation");
        };
        startBrush(brush2d, QStringLiteral("✓二维笔刷"));
        cancelDraft();
        startBrush(brush3d, QStringLiteral("✓三维笔刷"));
        cancelDraft();
        Check(rounded->isChecked(), "R1B-P1-01: closing a brush draft restores the shape selection");
        const auto beforeContour = window.GetRecords().GetRecords()["records"].toArray().size();
        contour->click();
        Check(Wait([&] {
            const auto records = window.GetRecords().GetRecords()["records"].toArray();
            for (auto index = beforeContour; index < records.size(); ++index) {
                const auto record = records.at(index).toObject();
                if (record["action"] == "DrawContour2D" && record["status"] == "PreviewReady")
                    return editor->GetState().hasDraft && contour->isChecked()
                        && contour->text() == QStringLiteral("✓二维轮廓") && !rounded->isChecked();
            }
            return false;
        }, timeoutMs), "R1B-P1-01: the observed page starts and retains DrawContour2D");
        startBrush(brush2d, QStringLiteral("✓二维笔刷"));

        const auto sliceEndpoint = window.GetSession()->GetRenderViewEndpoint("slice-top-down");
        QVTKOpenGLNativeWidget* slice = nullptr;
        for (auto* widget : window.findChildren<QVTKOpenGLNativeWidget*>()) {
            if (sliceEndpoint && widget->renderWindow() == sliceEndpoint->renderWindow) {
                slice = widget;
                break;
            }
        }
        Check(slice && slice->isVisible(), "R1B-P1-01: the top-down slice viewport is visible");
        const auto mid = slice->rect().center();
        const int span = std::min(slice->width(), slice->height()) / 10;
        const auto paint = [&](int offset) {
            const auto send = [&](QEvent::Type type, const QPoint& at, Qt::MouseButton button, Qt::MouseButtons buttons) {
                QMouseEvent event(type, at, slice->mapToGlobal(at), button, buttons, Qt::NoModifier);
                QApplication::sendEvent(slice, &event);
            };
            const QPoint start = mid + QPoint(-span, offset);
            const QPoint end = mid + QPoint(span, offset);
            send(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
            for (int i = 1; i <= 6; ++i)
                send(QEvent::MouseMove, start + (end - start) * i / 6, Qt::NoButton, Qt::LeftButton);
            send(QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
        };
        const auto brushPaths = [](const RoiDefinition& definition) {
            std::vector<decltype(RoiPrimitive::path)> paths;
            for (const auto& node : definition.nodes)
                if (node.kind == RoiNodeKind::Primitive && node.primitive.shape == RoiShape::Brush)
                    paths.push_back(node.primitive.path);
            return paths;
        };
        const auto draftPaths = [&] {
            const auto state = editor->GetState();
            return state.draft ? brushPaths(*state.draft) : std::vector<decltype(RoiPrimitive::path)>{};
        };
        paint(-span);
        Check(Wait([&] { return draftPaths().size() == 1; }, timeoutMs),
            "R1B-P1-01: the first slice gesture adds a brush path");
        const auto firstStroke = draftPaths().front();
        paint(span);
        Check(Wait([&] { return draftPaths().size() == 2; }, timeoutMs),
            "R1B-P1-01: the second slice gesture retains both brush paths");
        const auto strokes = draftPaths();
        Check(firstStroke.size() > 1 && strokes.front() == firstStroke
            && strokes.back().size() > 1 && strokes.back() != firstStroke,
            "R1B-P1-01: both distinct strokes are present in the draft");
        auto* confirmRoi = roiPage->findChild<QPushButton*>("roi-confirm");
        Check(confirmRoi && Wait([&] { return confirmRoi->isEnabled(); }, timeoutMs),
            "R1B-P1-01: Confirm is available after the tool completion is delivered");
        confirmRoi->click();
        Check(Wait([&] {
            if (editor->GetState().hasDraft || roiPage->HasRoiDraft()) return false;
            for (const auto& roi : window.GetSession()->GetRoiDescriptors(false))
                if (brushPaths(roi.definition) == strokes) return true;
            return false;
        }, timeoutMs), "R1B-P1-01: Confirm publishes both distinct slice strokes");
        roiPanel->Observe();
        Check(brush2d->isChecked() && brush2d->text() == QStringLiteral("✓二维笔刷") && !rounded->isChecked(),
            "R1B-P1-01: the published brush remains selected");
        std::cout << "R1B-P1-01 PASS DrawBrush2D DrawBrush3D DrawContour2D contour-to-brush two-stroke-publication"
                  << " path_points=" << strokes.front().size() << ',' << strokes.back().size() << std::endl;

        const auto ownsRoiInput = [&] {
            return InteractionControllerAccess::GetOwner(
                *window.GetSession()->GetInteractionController(), "primary-3d") == "roi-editing";
        };
        auto* renderer = window.GetSession()->GetPrimaryEndpoint()->renderer;
        const auto props = [renderer] {
            std::vector<vtkSmartPointer<vtkProp>> result;
            auto* collection = renderer->GetViewProps();
            collection->InitTraversal();
            while (auto* prop = collection->GetNextProp()) result.emplace_back(prop);
            return result;
        };
        for (const bool editDraft : {false, true}) {
            window.ShowPage("roi");
            auto* page = window.GetPageWidgetForTest("roi");
            Check(page && page->isVisible(), "ROI workbench page is visible");
            const auto before = props();
            if (editDraft) page->OpenRoiTargetForEdit(GetRefText(revision));
            else {
                auto* shape = page->findChild<QAbstractButton*>("roi-mode-shape-Sphere");
                Check(shape && shape->isEnabled(), "new sphere is available");
                shape->click();
            }
            Check(Wait([&] {
                const auto state = editor->GetState();
                return state.hasDraft && state.isVisible && ownsRoiInput();
            }, timeoutMs), "new or edit ROI owns the visible draft and viewport input");
            const auto state = editor->GetState();
            std::vector<vtkSmartPointer<vtkProp>> draftProps;
            for (const auto& prop : props()) {
                // The x-ray pass draws only when its corresponding source actor is visible.
                if (!prop->IsA("RoiXrayActor") && prop->GetVisibility()
                    && std::find(before.begin(), before.end(), prop) == before.end())
                    draftProps.push_back(prop);
            }
            Check(!draftProps.empty(), "ROI draft attached visible geometry or control props");
            window.ShowPage("display");
            const auto visibleDraftProps = [&] {
                return std::count_if(draftProps.begin(), draftProps.end(), [&](const auto& prop) {
                    return renderer->HasViewProp(prop) && prop->GetVisibility();
                });
            };
            const bool paused = Wait([&] {
                const auto hidden = editor->GetState();
                return hidden.hasDraft && !hidden.isVisible && !ownsRoiInput() && visibleDraftProps() == 0;
            }, timeoutMs);
            if (!paused)
                std::cout << "ROI_PAGE_PAUSE hasDraft=" << editor->GetState().hasDraft
                          << " visible=" << editor->GetState().isVisible << " owner=" << ownsRoiInput()
                          << " visibleProps=" << visibleDraftProps() << std::endl;
            Check(paused, "B6b-03: leaving ROI hides draft props and releases viewport input");
            window.ShowPage("roi");
            Check(Wait([&] {
                const auto restored = editor->GetState();
                return restored.hasDraft && restored.isVisible && ownsRoiInput()
                    && restored.draft->source == state.draft->source
                    && restored.draft->nodes.front().primitive.localToSource == state.draft->nodes.front().primitive.localToSource
                    && std::any_of(draftProps.begin(), draftProps.end(), [&](const auto& prop) {
                        return renderer->HasViewProp(prop) && prop->GetVisibility();
                    });
            }, timeoutMs), "B6b-03: returning restores the same draft and overlays");
            auto* cancel = page->findChild<QPushButton*>("roi-cancel");
            Check(cancel && cancel->isEnabled(), "ROI explicit Cancel is available");
            cancel->click();
            Check(Wait([&] { return !editor->GetState().hasDraft && !ownsRoiInput(); }, timeoutMs),
                "B6b-03: explicit cancellation retires the draft and input ownership");
        }
#endif
#ifdef MANUAL_ROTATION
        window.ShowPage("pose");
        auto* posePage = window.GetPageWidgetForTest("pose");
        auto* beginPose = posePage->findChild<QPushButton*>("pose-begin");
        auto* confirmPose = posePage->findChild<QPushButton*>("pose-confirm");
        auto* translation = posePage->findChild<QLineEdit*>("pose-translation-0");
        Check(beginPose && confirmPose && translation, "pose editor has Begin, Confirm and translation");
        beginPose->click();
        Check(Wait([&] { return confirmPose->isVisible() && confirmPose->isEnabled()
            && !posePage->GetPanel()->GetHasPending(); }, timeoutMs), "pose editor entered");
        auto& poseRecords = window.GetRecords();
        const auto recordCount = [&] { return poseRecords.GetRecords()["records"].toArray().size(); };
        const auto baseline = recordCount();
        const auto readPose = [&] {
            const auto views = window.GetWorkflow().getViewTransforms()["views"].toArray();
            for (const auto& value : views) {
                const auto view = value.toObject();
                if (view["view"] == "primary-3d")
                    return GetArray<double, 16>(view["modelToWorld"]);
            }
            throw std::runtime_error("the primary view model pose is missing");
        };
        const auto originalPose = readPose();
        translation->setText("1");
        for (const auto& raw : {QString("abc"), QString("1e999"), QString()}) {
            translation->setText(raw);
            confirmPose->click();
            Check(recordCount() == baseline && confirmPose->isVisible() && translation->text() == raw,
                "B6b-02: invalid pose does not submit the last valid matrix or clear the draft");
        }
        translation->setText("2");
        const auto busy = std::numeric_limits<std::uint64_t>::max();
        Check(window.GetWorkflow().StartOperation(busy, TestPolicy::Compute, false, "test"), "reserve a busy slot");
        confirmPose->click();
        window.GetWorkflow().SetComplete(busy);
        Check(Wait([&] {
            return poseRecords.GetRecord(baseline + 1)["status"] == "Rejected"
                && confirmPose->isVisible() && confirmPose->isEnabled() && translation->text() == "2";
        }, timeoutMs), "B6b-02: backend rejection keeps the edit open and preserves the input");
        confirmPose->click();
        Check(Wait([&] {
            return poseRecords.GetRecord(baseline + 2)["status"] == "Succeeded" && !confirmPose->isVisible();
        }, timeoutMs), "B6b-02: correcting and retrying submits one successful matrix");
        Check(std::abs(readPose()[3] - originalPose[3] - 2.) < 1e-8,
            "B6b-02: retry applies the new matrix");
#endif
        const auto importPath = [&] {
            const auto* page = window.GetPageWidgetForTest("import");
            const auto* field = page ? page->findChild<QLineEdit*>("import-file") : nullptr;
            return field ? field->text() : QString{};
        };
        const auto viewState = [&](const QString& name) {
            const auto* runtime = window.RuntimeForSource({});
            Check(runtime && runtime->views.size() == 4, "the selected source owns four views");
            for (const auto& view : runtime->views)
                Check(view.widget->renderWindow() == view.window.GetPointer(), "each viewport is bound to the selected session");
            const auto* endpoint = window.GetSession()->GetPrimaryEndpoint();
            Check(endpoint && endpoint->renderer && datasetName() == name, "the selected volume owns the primary renderer");
            return endpoint->renderer->GetActiveCamera();
        };
        auto* cameraA = viewState(aName);
        cameraA->Azimuth(17);
        std::array<double, 3> poseA;
        cameraA->GetPosition(poseA.data());

        expectFailure(9, QStringLiteral("尺寸与文件长度"));
        Check(window.GetSession().get() == original && datasetName() == aName
            && root(aName) && !root(bName), "failed Load returns to the original dataset");
        import(bPath);
        Check(Wait([&] { return datasetName() == bName && root(aName) && root(bName); }, timeoutMs)
            && window.GetSession().get() != original && tree->topLevelItemCount() == 2,
            "the second UI import has a distinct runtime and both source roots");
        Check(Wait([&] { return importPath() == bPath; }, timeoutMs),
            "the new runtime receives the accepted import file");
        {
            // DEF-3H-17：达到 2 数据集上限时页脚内联提示并禁用动作，不再等点击后弹窗。
            auto* page = window.GetPageWidgetForTest("import");
            auto* submit = page ? page->findChild<QPushButton*>("import-action") : nullptr;
            auto* hint = page ? page->findChild<QLabel*>("import-limit-hint") : nullptr;
            // P3-C：先等页脚从“导入占用中”收口到数据集上限原因，避免读到瞬时提示。
            Check(Wait([&] {
                return submit && !submit->isEnabled() && hint && hint->isVisible()
                    && hint->text().contains(QStringLiteral("最多同时打开"));
            }, timeoutMs), "dataset limit disables Import and Use footer");
            Check(hint && hint->isVisible() && hint->text().contains(QStringLiteral("最多同时打开")),
                "dataset limit shows the inline footer hint");
            // 导入阶段弹窗由 150ms 轮询收口；先等它释放工作台，再断言“无阻塞弹窗”，
            // 与下方菜单动作前的同一等待一致，避免把收口中的进度窗误判为阻塞对话框。
            Check(Wait([] { return !QApplication::activeModalWidget(); }, timeoutMs),
                "the load progress window has released the workbench before the dataset limit check");
            Check(!QApplication::activeModalWidget(),
                "dataset limit is presented inline instead of a blocking dialog");

            // B1：页脚已阻断 UI 点击，这里直接调用页面公开导入回调，旁路触达宿主
            // ImportDataset 的会话上限守卫，验证第三次导入仍被宿主拒绝且不替换任何源。
            if (page && page->onImport) {
                page->SetFieldText(QStringLiteral("import-file"), bPath);
                for (int axis = 0; axis < 3; ++axis) {
                    if (auto* dimension = page->findChild<QLineEdit*>(
                            QString("import-dimension-%1").arg(axis)))
                        dimension->setText(QStringLiteral("8"));
                    if (auto* spacing = page->findChild<QLineEdit*>(
                            QString("import-spacing-%1").arg(axis)))
                        spacing->setText(QStringLiteral("1"));
                }
                bool valid = false;
                const auto thirdParams = page->CollectForTest(QStringLiteral("Load"), &valid);
                Check(valid, "the third import form still collects valid parameters");
                QString thirdStatus;
                QJsonObject thirdResult;
                bool thirdCompleted = false;
                page->onImport(thirdParams, [&](const QString& status, const QJsonObject& result) {
                    thirdStatus = status;
                    thirdResult = result;
                    thirdCompleted = true;
                });
                Check(thirdCompleted && thirdStatus == QStringLiteral("Rejected")
                        && thirdResult["importFailureCategory"] == QStringLiteral("session")
                        && thirdResult["message"].toString().contains(QStringLiteral("最多同时打开")),
                    "the host rejects the third import with the session limit reason");
                Check(tree->topLevelItemCount() == 2 && window.GetSession().get() != original
                        && datasetName() == bName && root(aName) && root(bName),
                    "the rejected third import creates no runtime and replaces no source");
                Check(!QApplication::activeModalWidget(),
                    "the host-level rejection stays inline without a blocking dialog");
            } else {
                Check(false, "the import page exposes the host import callback");
            }
        }
        Check(datasetName() == bName && root(aName) && root(bName),
            "a third valid import is refused without replacing either source");

        const auto menuAction = [&](const QString& source, const QString& action, bool confirm) {
            Check(Wait([] { return !QApplication::activeModalWidget(); }, timeoutMs),
                "the load progress window has released the workbench before opening the tree menu");
            auto* item = root(source);
            Check(item && tree->isVisible(), "the source root is visible in the workbench tree");
            tree->scrollToItem(item);
            tree->doItemsLayout();
            const auto point = GetNodePoint(tree, item);
            Check(tree->itemAt(point) == item, "the context menu targets the exact source root");
            QContextMenuEvent context(QContextMenuEvent::Mouse, point, tree->viewport()->mapToGlobal(point));
            if (confirm) {
                dialogText.clear();
                dialogTitle = action;
                answer = QMessageBox::Yes;
                dialogTimer.start(20);
            }
            DrivePopupInteraction([&] { QApplication::sendEvent(tree->viewport(), &context); }, [&] {
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (!menu) return false;
                for (auto* entry : menu->actions()) {
                    if (entry->text() != action) continue;
                    menu->close();
                    entry->trigger();
                    return true;
                }
                throw std::runtime_error("requested dataset action is absent from the real context menu");
            }, "dataset source context menu did not open");
            dialogTimer.stop();
            if (confirm) Check(!dialogText.isEmpty(), "the user confirmed closing a dataset");
        };

        const auto displayModeSelected = [&](bool volumeMode) {
            const auto* page = window.GetPageWidgetForTest("display");
            const auto* button = page ? page->findChild<QAbstractButton*>(
                volumeMode ? "display-mode-Volume" : "display-mode-IsoSurface") : nullptr;
            const auto state = window.GetSession()->GetRenderViewState({"primary-3d"});
            if (!button || !button->isChecked() || !state) return false;
            const bool isVolume = state->viewMode == HostRenderMode::Volume
                || state->viewMode == HostRenderMode::CompositeVolume;
            return isVolume == volumeMode;
        };
        window.ShowPage("display");
        auto* volumeButton = window.GetPageWidgetForTest("display")->findChild<QAbstractButton*>("display-mode-Volume");
        Check(volumeButton && volumeButton->isVisible(), "B's display page has the real Volume button");
        volumeButton->click();
        Check(Wait([&] { return displayModeSelected(true)
                && !window.GetWorkflow().getViewRenderPending("primary-3d"); }, timeoutMs), "B selects volume rendering");
        auto* cameraB = viewState(bName);
        cameraB->Azimuth(-29);
        std::array<double, 3> poseB;
        cameraB->GetPosition(poseB.data());
        menuAction(aName, QStringLiteral("设为当前输入"), false);
        window.ShowPage("display");
        Check(Wait([&] { return displayModeSelected(false); }, timeoutMs),
            "A's display page highlights its own isosurface after returning from B's volume");
        Check(viewState(aName) == cameraA, "switching to A reuses all four view windows");
        std::array<double, 3> restored;
        cameraA->GetPosition(restored.data());
        Check(restored == poseA && root(bName), "A retains its camera and parked B remains in the tree");
        Check(importPath() == aPath, "A restores its own accepted import file");
#if defined(MANUAL_ROI)
        Check(Wait([&] { return matchesVisibility(false); },timeoutMs),
            "A restores its hidden ROI checkbox after switching back from B");
#endif
        menuAction(bName, QStringLiteral("设为当前输入"), false);
        Check(Wait([&] { return displayModeSelected(true); }, timeoutMs),
            "B retains its own volume highlight after returning from A's isosurface");
        Check(viewState(bName) == cameraB, "switching back to B reuses all four view windows");
        cameraB->GetPosition(restored.data());
        Check(restored == poseB && root(aName), "B retains its camera and parked A remains in the tree");
        Check(importPath() == bPath, "B restores its own accepted import file");

        const auto bKey = root(bName)->data(0, Qt::UserRole).toJsonObject()["sourceDatasetId"].toString();
        {
            const auto aKey = root(aName)->data(0, Qt::UserRole).toJsonObject()["sourceDatasetId"].toString();
            const auto runtimeKey = [](const QString& source) { return source.section('@', -1); };
            Check(window.ActivateRuntime(runtimeKey(aKey)), "open the transfer editor while A is active");
            auto* openTransfer = window.findChild<QAction*>("openTransferEditor");
            Check(openTransfer, "the transfer editor action exists");
            openTransfer->trigger();
            TransferEditor* transfer = nullptr;
            for (auto* dialog : window.findChildren<QDialog*>("transfer-dialog"))
                if ((transfer = dynamic_cast<TransferEditor*>(dialog))) break;
            Check(transfer && transfer->isVisible(), "the real transfer editor opens");
            auto* overall = transfer->findChild<QLineEdit*>("tf-overall-opacity");
            auto* panelA = window.GetPageWidgetForTest("display")->GetPanel();
            Check(overall && Wait([&] { return !panelA->GetHasPending(); }, timeoutMs),
                "A display request has settled");
            auto& recordsA = window.GetRecords();
            const auto countTransfer = [](TestRecordWriter& records) {
                int count = 0;
                for (const auto& item : records.GetRecords()["records"].toArray())
                    if (item.toObject()["parameters"].toObject()["transfer"].isObject()) ++count;
                return count;
            };
            const auto baseA = countTransfer(recordsA);
            const auto firstA = transfer->GetNodes().first().toArray().first().toDouble();
            const auto rangeA = window.GetSession()->GetImageDescriptor()->scalarRange;
            Check(transfer->MoveNodeAt(0, firstA, .23, false) >= 0
                && transfer->MoveNodeAt(0, firstA, .47, true) >= 0,
                "queue a final A transfer edit while its preview is in flight");
            Check(window.ActivateRuntime(runtimeKey(bKey)), "switch directly to B before processing delayed A updates");
            auto* panelB = window.GetPageWidgetForTest("display")->GetPanel();
            const auto firstB = transfer->GetNodes().first().toArray().first().toDouble();
            const auto rangeB = window.GetSession()->GetImageDescriptor()->scalarRange;
            Check(rangeA[1] < rangeB[0] && firstB > firstA && transfer->HasCurrentContext(panelB),
                "B6b-01: the open editor owns B's disjoint scalar domain");
            const auto bSession = window.GetSession();
            auto& recordsB = window.GetRecords();
            const auto baseB = countTransfer(recordsB);
            Check(transfer->MoveNodeAt(0, firstB, .61, true) >= 0,
                "edit B's opacity transfer node");
            Check(Wait([&] {
                const auto nodes = bSession->GetRenderViewState({"primary-3d"})->volumeTransferFunction.opacityNodes;
                return !nodes.empty() && std::abs(nodes.front().opacity - .61) < 1e-8 && !panelB->GetHasPending();
            }, timeoutMs), "B6b-01: B receives its own transfer edit");
            overall->setText("0.72");
            Check(Wait([&] {
                return std::abs(bSession->GetRenderViewState({"primary-3d"})->material.opacity - .72) < 1e-8
                    && !panelB->GetHasPending();
            }, timeoutMs), "B6b-01: overall opacity is submitted to B");
            Check(window.ActivateRuntime(runtimeKey(aKey)) && transfer->HasCurrentContext(panelA),
                "B6b-01: the same editor rebinds to A");
            Check(countTransfer(recordsA) == baseA + 1 && countTransfer(recordsB) == baseB + 1
                && std::abs(window.GetSession()->GetRenderViewState({"primary-3d"})->material.opacity - .72) > 1e-8,
                "B6b-01: the delayed A final and B opacity do not cross contexts");
            transfer->hide();
            Check(window.ActivateRuntime(runtimeKey(bKey)), "restore B for the close-session test");
            window.raise();
            window.activateWindow();
            QApplication::setActiveWindow(&window);
            tree->setFocus();
            QCoreApplication::processEvents();
        }
        const std::weak_ptr<VtkAppHostSession> closing = window.GetSession();
        menuAction(bName, QStringLiteral("关闭当前数据"), true);
        Check(Wait([&] { return datasetName() == aName && !root(bName) && !window.RuntimeForSource(bKey) && closing.expired(); }, timeoutMs)
            && root(aName) && viewState(aName) == cameraA, "closing the active session retains A and switches its views back");
        // Reopen after closing the active session to prove its capacity was released.
        import(bPath);
        Check(Wait([&] { return datasetName() == bName && root(bName); }, timeoutMs),
            "a closed dataset releases its slot");
        const auto aKey = root(aName)->data(0, Qt::UserRole).toJsonObject()["sourceDatasetId"].toString();
        const std::weak_ptr<VtkAppHostSession> parked = window.RuntimeForSource(aKey)->runtime.GetSession();
        menuAction(aName, QStringLiteral("关闭数据集"), true);
        Check(Wait([&] { return !root(aName) && parked.expired(); }, timeoutMs)
            && datasetName() == bName && root(bName), "closing a parked session preserves the active one");
#if defined(MANUAL_CROP)
        {
            const auto input = *window.GetSession()->GetImageDescriptor();
            const auto original = GetRefText(input.dataRevision);
            window.ShowPage("crop");
            auto* crop = window.GetModule("Crop");
            Check(crop && Wait([&] {
                crop->Observe();
                return crop->GetObservedState()["isActive"].toBool() &&
                    GetCropFramesReady(crop->GetObservedState());
            }, timeoutMs), "close retry fixture starts a crop preview");
            QJsonArray matrix;
            for (int row = 0; row < 4; ++row) {
                for (int col = 0; col < 4; ++col) {
                    double value = row == 3 && col == 3 ? 1.0 : 0.0;
                    if (row < 3 && col < 3)
                        value = input.direction[row * 3 + col] * input.spacing[col] * 2.0;
                    if (row < 3 && col == 3) {
                        value = input.origin[row];
                        for (int axis = 0; axis < 3; ++axis)
                            value += input.direction[row * 3 + axis] * input.spacing[axis] *
                                (input.extent[2 * axis] + input.extent[2 * axis + 1]) * 0.5;
                    }
                    matrix.append(value);
                }
            }
            GetComplete(window, Send(window, "Crop", "AppendExact", {{"matrix", matrix}}), "Succeeded", timeoutMs);
            Check(Wait([&] { crop->Observe(); return GetCropFramesReady(crop->GetObservedState()); }, timeoutMs),
                "close retry fixture presents the exact crop");
            GetComplete(window, Send(window, "Crop", "FinishEditing", {}), "PreviewConfirmed", timeoutMs);
            Check(Wait([&] { crop->Observe(); return GetCropFramesReady(crop->GetObservedState()); }, timeoutMs),
                "close retry fixture settles confirmation");
            const auto built = GetComplete(window, Send(window, "Crop", "BuildResult",
                {{"nodeId", crop->GetObservedState()["appliedHead"]}}), "Published", timeoutMs);
            const auto output = built["result"].toObject()["output"].toString();
            Check(!output.isEmpty(), "close retry fixture publishes a derived input");
            GetComplete(window, Send(window, "Data", "UseData", {{"graphRevision", output}}), "Succeeded", timeoutMs);
            window.ShowPage("import");
            window.SetViewsVisible(true);
            auto* runtime = window.RuntimeForSource({});
            Check(runtime, "the adopted dataset owns the close retry state");
            const auto oldPending = runtime->workflow.getViewRenderPending;
            const auto held = std::make_shared<bool>(true);
            runtime->workflow.getViewRenderPending = [held, oldPending](const std::string& viewId) {
                return *held || (oldPending && oldPending(viewId));
            };
            menuAction(bName, QStringLiteral("关闭当前数据"), true);
            Check(Wait([&] {
                return window.RuntimeForSource({}) == runtime &&
                    runtime->closingCropOriginalRevision == original &&
                    window.GetFeedback().contains(QStringLiteral("视图尚未就绪"));
            }, timeoutMs), "first close times out after restoring the original input");
            menuAction(bName, QStringLiteral("关闭当前数据"), true);
            Check(!Wait([&] { return window.RuntimeForSource({}) != runtime || !root(bName); }, 250),
                "retried close still waits for the original input's views");
            *held = false;
        }
#else
        menuAction(bName, QStringLiteral("关闭当前数据"), true);
#endif
        Check(Wait([&] { return datasetName().isEmpty() && !root(bName); }, timeoutMs),
            "closing the last dataset restores the empty workbench");
    } catch (const std::exception& error) {
        std::cerr << "UI_DATASET_SESSIONS " << error.what() << '\n';
        result = 1;
    }

    window.close();
    const bool stopped = Wait([&] { return window.IsShutdownSettled(); }, timeoutMs);
    if (!stopped || window.GetShutdownExitCode() != 0) result = 1;
    std::cout << "UI_DATASET_SESSIONS_SHUTDOWN code=" << result << '\n';
    return result;
}

void CheckImportFooterGate()
{
    // SEC-216 回归：导入页“浏览…”由程序化 setText 回填，不产生 textEdited，也不经过
    // CommitField 的 dirty 提交链；页脚只能在回填处显式重算。修复前（回填后未调用
    // UpdateFooterState）本用例在“浏览回填非空路径后导入按钮仍禁用”处必然失败。
    QTemporaryDir directory;
    if(!directory.isValid())throw std::runtime_error("SEC-216: temporary directory unavailable");
    const auto rawPath=directory.filePath("sec216-browse.raw");
    QFile raw(rawPath);
    if(!raw.open(QIODevice::WriteOnly)||raw.write(QByteArray(64,'\0'))!=64)
        throw std::runtime_error("SEC-216: cannot create browse fixture file");
    raw.close();

    auto* page=BuildPrototypePage("import",nullptr);
    if(!page)throw std::runtime_error("SEC-216: import page unavailable");
    // 页脚条件按行可见性判定；--background 桌面下显示页面不会进入用户 GUI。
    page->show();
    QApplication::processEvents();
    auto* run=page->findChild<QPushButton*>("import-action");
    auto* choose=page->findChild<QPushButton*>("import-file-choose");
    auto* edit=page->findChild<QLineEdit*>("import-file");
    if(!run||!choose||!edit)throw std::runtime_error("SEC-216: import page controls missing");
    if(run->isEnabled())throw std::runtime_error("SEC-216: import button must start disabled with empty path");

    const auto samePath=[](const QString& left,const QString& right) {
        const auto canonicalLeft=QFileInfo(left).canonicalFilePath();
        const auto canonicalRight=QFileInfo(right).canonicalFilePath();
        return !canonicalLeft.isEmpty()&&canonicalLeft==canonicalRight;
    };
    // 取消选择：路径与禁用态都不得变化。
    DrivePopupInteraction([&] { choose->click(); },[&]() -> bool {
        auto* dialog=FindVisibleFileDialog();
        if(!dialog)return false;
        // QFileDialog 把 accept/reject 收窄为 protected；经 QDialog 公共槽调用仍走虚函数。
        static_cast<QDialog*>(dialog)->reject();
        return !dialog->isVisible();
    },"SEC-216: cancel file dialog failed",5000);
    if(!edit->text().trimmed().isEmpty()||run->isEnabled())
        throw std::runtime_error("SEC-216: cancel must keep empty path disabled");

    // 真实点击“选择…”→对话框回填→页脚立即可用；不补填任何其它字段。
    DrivePopupInteraction([&] { choose->click(); },[&]() -> bool {
        auto* dialog=FindVisibleFileDialog();
        if(!dialog)return false;
        // 对话框初始化/目录加载期间 selectFile 可能被模型重置清掉；直接写入
        // 文件名输入框并在未关闭时按轮询周期重试，直到 accept 真正生效。
        auto* nameEdit=dialog->findChild<QLineEdit*>("fileNameEdit");
        if(!nameEdit)return false;
        nameEdit->setText(rawPath);
        static_cast<QDialog*>(dialog)->accept();
        return !dialog->isVisible();
    },"SEC-216: browse select file failed",5000);
    if(!samePath(edit->text(),rawPath))
        throw std::runtime_error("SEC-216: browse fill path mismatch: "+edit->text().toStdString());
    if(!run->isEnabled())
        throw std::runtime_error("SEC-216: import button stayed disabled after browse fill");

    page->hide();
    page->deleteLater();
    QApplication::processEvents();
    std::cout<<"SEC216 import footer gate: empty=disabled, cancel=unchanged, browse fill=enabled\n";
}

int CheckRemediation3hUi(TestWindow& window, const QString& outputDir)
{
    // 合成 8³ 小体数据只用于 UI/协议回归，不构成真实数据业务验收。
    QTemporaryDir fixture;
    if (!fixture.isValid()) {
        std::cerr << "REMED3H_UI fixture directory unavailable\n";
        return 1;
    }
    const auto rawPath = fixture.filePath(QStringLiteral("remediation3h-8cube.raw"));
    QFile raw(rawPath);
    if (!raw.open(QIODevice::WriteOnly)) {
        std::cerr << "REMED3H_UI cannot create fixture raw\n";
        return 1;
    }
    QByteArray bytes(8 * 8 * 8 * static_cast<int>(sizeof(float)), '\0');
    auto* values = reinterpret_cast<float*>(bytes.data());
    for (int index = 0; index < 8 * 8 * 8; ++index) values[index] = static_cast<float>(index);
    const bool written = raw.write(bytes) == bytes.size();
    raw.close();
    if (!written) {
        std::cerr << "REMED3H_UI cannot write fixture raw\n";
        return 1;
    }
    if (!Wait([&] { return window.GetIsReady(); }, 60000)) {
        std::cerr << "REMED3H_UI window did not become ready\n";
        return 1;
    }
    window.OpenRaw(rawPath, QJsonArray{8, 8, 8}, QJsonArray{1, 1, 1}, {}, {}, QStringLiteral("Float32"));
    QString readyReason;
    const bool ready = Wait([&] {
        return window.GetIsDataEvidenceReady(&readyReason);
    }, 120000);
    if (!ready) {
        std::cerr << "REMED3H_UI fixture data not ready: " << readyReason.toStdString() << '\n';
        window.close();
        Wait([&] { return window.IsShutdownSettled(); }, 60000);
        return 1;
    }
    const bool probe = window.RunRemediationUiProbe(outputDir);
    window.close();
    const bool stopped = Wait([&] { return window.IsShutdownSettled(); }, 60000);
    const bool shutdownOk = stopped && window.GetShutdownExitCode() == 0;
    std::cout << "REMED3H_UI_SHUTDOWN probe=" << (probe ? 1 : 0)
              << " stopped=" << (stopped ? 1 : 0)
              << " exit=" << window.GetShutdownExitCode() << '\n';
    return probe && shutdownOk ? 0 : 1;
}
}
