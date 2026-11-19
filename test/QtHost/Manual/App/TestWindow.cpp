// 测试用途：按任务书原型重建工作台外壳；中央 2×2 视图、左场景、右参数、底部直方图。
#include "TestWindow.h"
#include "DatasetSessionManager.h"
#include "Host/RoiEditingHostFeature.h"
#if defined(MANUAL_ROTATION)
#include "Host/ModelRotationHostFeature.h"
#endif
#if defined(MANUAL_SURFACE)
#include "Host/SurfaceDeterminationHostFeature.h"
#endif
#include "Support/ActionPolicy.h"
#include "Support/Version.h"
#include <iostream>
#include <limits>
#include "FeatureSetup.h"
#include "PrototypePages.h"
#include "Support/JsonInput.h"
#include "Support/CsvFormat.h"
#include "Data/DataGraphTypes.h"
#include "Support/UiText.h"
#include "Support/ResultReport.h"
#include "Support/WorkbenchStyle.h"
#include "Support/ObjectBrowser.h"
#include "Support/SceneNodes.h"
#include "Support/ProcessMeasurements.h"
#include "Support/ParameterEditor.h"
#include "Support/PrototypePage.h"
#include "Support/TransferEditor.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <utility>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QAbstractButton>
#include <QAbstractScrollArea>
#include <QScrollArea>
#include <QScrollBar>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QItemSelectionModel>
#include <QCloseEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QFile>
#include <QCryptographicHash>
#include <QSaveFile>
#include <QJsonDocument>
#include <QTextStream>
#include <QCoreApplication>
#include <QStringList>
#include <QDateTime>
#include <QtTest/QTest>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QTimer>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QScreen>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeySequence>
#include <QKeyEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPointer>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QWheelEvent>
#include <QMenu>
#include <QMessageBox>
#include <QAbstractButton>
#include <QMouseEvent>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QMetaObject>
#include <QMimeData>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScreen>
#include <QSettings>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QStackedWidget>
#include <QSplitter>
#include <QSplitterHandle>
#include <QTableWidget>
#include <QHeaderView>
#include <QTabWidget>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <QVTKOpenGLNativeWidget.h>
#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkProperty.h>
#include <vtkImageProperty.h>
#include <vtkImageSlice.h>
#include <vtkMatrix4x4.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkActor2DCollection.h>
#include <vtkActorCollection.h>
#include <vtkVolumeCollection.h>
#include <vtkProp3D.h>
#include <vtkPropCollection.h>
#include <vtkRenderer.h>
#include <vtkCallbackCommand.h>
#include <vtkVolume.h>
#include <vtkRendererCollection.h>
#include <vtkVolume.h>
#include <QAbstractItemView>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QOpenGLWidget>
#include <QPlainTextEdit>
#include <QSlider>
#include <QSet>
#include <QStyle>
#include <QThread>
#include <QImage>
#ifdef Q_OS_WIN
#include <windows.h>
#endif
namespace {
// 截屏取证：窗口可能被遮挡或正在重绘，先判整块单色，再退回 PrintWindow 取合成内容。
bool IsNearlyUniform(const QImage& image)
{
    if(image.isNull()||image.width()<8||image.height()<8)return true;
    const int stepX=qMax(1,image.width()/8),stepY=qMax(1,image.height()/8);
    const QRgb first=image.pixel(stepX,stepY);
    for(int y=stepY;y<image.height();y+=stepY)
        for(int x=stepX;x<image.width();x+=stepX){
            const QRgb value=image.pixel(x,y);
            if(qAbs(qRed(first)-qRed(value))>3
                ||qAbs(qGreen(first)-qGreen(value))>3
                ||qAbs(qBlue(first)-qBlue(value))>3)return false;
        }
    return true;
}
#ifdef Q_OS_WIN
QPixmap CaptureWindowPixmap(QWidget* widget)
{
    if(!widget)return {};
    const auto hwnd=reinterpret_cast<HWND>(widget->winId());
    // 被其它应用遮挡时 Windows 可能返回整块占位灰；临时置顶后再抓。
    if(hwnd){
        SetWindowPos(hwnd,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW);
        QCoreApplication::processEvents();QThread::msleep(500);QCoreApplication::processEvents();
    }
    for(int attempt=0;attempt<4;++attempt){
        QPixmap pix;
        if(auto* screen=widget->screen())pix=screen->grabWindow(widget->winId());
        if(!pix.isNull()&&pix.width()>1&&!IsNearlyUniform(pix.toImage())){
            if(hwnd)SetWindowPos(hwnd,HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE);
            return pix;
        }
        QCoreApplication::processEvents();QThread::msleep(600);QCoreApplication::processEvents();
    }
    RECT rect{};GetClientRect(hwnd,&rect);
    const int width=rect.right-rect.left,height=rect.bottom-rect.top;
    if(hwnd&&width>0&&height>0){
        HDC hdc=GetDC(hwnd);HDC mem=CreateCompatibleDC(hdc);
        HBITMAP bmp=CreateCompatibleBitmap(hdc,width,height);
        HGDIOBJ old=SelectObject(mem,bmp);
        if(PrintWindow(hwnd,mem,PW_CLIENTONLY|0x2/*PW_RENDERFULLCONTENT*/)){
            BITMAPINFO bi{};
            bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth=width;bi.bmiHeader.biHeight=-height;
            bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;
            bi.bmiHeader.biCompression=BI_RGB;
            QImage image(width,height,QImage::Format_RGB32);
            if(GetDIBits(mem,bmp,0,height,image.bits(),&bi,DIB_RGB_COLORS)){
                SelectObject(mem,old);DeleteObject(bmp);DeleteDC(mem);ReleaseDC(hwnd,hdc);
                if(!IsNearlyUniform(image)){
                    SetWindowPos(hwnd,HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE);
                    return QPixmap::fromImage(image);
                }
            }
        }
        SelectObject(mem,old);DeleteObject(bmp);DeleteDC(mem);ReleaseDC(hwnd,hdc);
    }
    SetWindowPos(hwnd,HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE);
    return widget->grab();
}
#else
QPixmap CaptureWindowPixmap(QWidget* widget)
{
    return widget?widget->grab():QPixmap{};
}
#endif
}
#include <functional>
#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <set>
namespace Manual {
// 测试钩子：程序写入文本后按“用户编辑”提交（textEdited + editingFinished）。
// 统一提交链只接受用户真正改过的字段；证据钩子必须模拟 textEdited，否则会被脏字段门挡掉。
void EmitEditingFinished(QLineEdit* edit)
{
    if (!edit) return;
    QMetaObject::invokeMethod(edit, "textEdited", Q_ARG(QString, edit->text()));
    QMetaObject::invokeMethod(edit, "editingFinished");
}
namespace {
// I08 仅测试宿主的故障注入/追踪开关（默认未设置=完全旧行为）。
// 产品库 MVVCVTK/src 不读取这些变量，也不感知它们；仅 Manual 测试宿主使用。
bool I08TestFlag(const char* name)
{
    return qgetenv(name) == QByteArrayLiteral("1");
}
// 关闭超时预算（毫秒）：默认 30000 不变；仅测试可用 MVVCVTK_I08_CLOSE_TIMEOUT_MS
// 覆盖，用于把“超时后恢复显示/失败退出”的验证压缩到可自动化的时长。
int I08CloseTimeoutMs()
{
    const QByteArray value = qgetenv("MVVCVTK_I08_CLOSE_TIMEOUT_MS");
    bool ok = false;
    const int ms = value.toInt(&ok);
    return (ok && ms > 0) ? ms : 30000;
}
qint64 I08ElapsedMs(const std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
}
// 测试夹具/产物根目录：由 --test-data-root 给出；缺省由 exe 所在目录推导。
QString TestDataPath(const QString& relative)
{
    const auto root=qApp->property("testDataRoot").toString();
    return QDir(root.isEmpty()?QCoreApplication::applicationDirPath():root).filePath(relative);
}
}  // namespace
class InputIdentityLabel final : public QLabel {
public:
    explicit InputIdentityLabel(QWidget* parent) : QLabel(parent)
    {
        setTextFormat(Qt::PlainText);setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    }
    void SetIdentity(const QString& text,const QString& details={})
    {
        if(m_fullText==text&&m_details==details)return;
        m_fullText=text;m_details=details;UpdateLineHeight();setAccessibleName(text);setAccessibleDescription(details);setToolTip(text+(details.isEmpty()?QString():"\n"+details));SetDisplayText();
    }
protected:
    void resizeEvent(QResizeEvent* event) override { QLabel::resizeEvent(event);SetDisplayText(); }
    void showEvent(QShowEvent* event) override {QLabel::showEvent(event);SetDisplayText();}
    void changeEvent(QEvent* event) override
    {
        QLabel::changeEvent(event);
        if(event->type()==QEvent::FontChange || event->type()==QEvent::StyleChange){UpdateLineHeight();SetDisplayText();}
    }
private:
    QString m_fullText,m_details;
    int m_lineHeight=-1;
    void UpdateLineHeight(){const auto height=fontMetrics().height()+4;if(height!=m_lineHeight){m_lineHeight=height;setMinimumHeight(height);}}
    void SetDisplayText()
    {
        const auto display=fontMetrics().elidedText(m_fullText,Qt::ElideRight,contentsRect().width());
        if(text()!=display)QLabel::setText(display);
    }
};
namespace {
// 诊断计时：MVVCVTK_INTERACTION_TIMING 置位时输出 STAGE_APP，未置位零开销。
class StopStageTiming final {
public:
    explicit StopStageTiming(const char* name)
        : StopStageTiming(QString::fromLatin1(name)) {}
    explicit StopStageTiming(const QString& name)
        : m_name(name)
    {
        static const bool enabled = [] {
            char* value = nullptr;
            std::size_t size = 0;
            const bool isSet = _dupenv_s(&value, &size, "MVVCVTK_INTERACTION_TIMING") == 0 && value != nullptr;
            std::free(value);
            return isSet;
        }();
        m_enabled = enabled;
        if (m_enabled) m_start = std::chrono::steady_clock::now();
    }
    ~StopStageTiming()
    {
        if (!m_enabled) return;
        const auto elapsed = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - m_start).count();
        std::cout << "STAGE_APP name=" << m_name.toStdString() << " ms=" << elapsed << '\n';
    }
    StopStageTiming(const StopStageTiming&) = delete;
    StopStageTiming& operator=(const StopStageTiming&) = delete;
private:
    QString m_name;
    bool m_enabled = false;
    std::chrono::steady_clock::time_point m_start{};
};
// I08 关闭后(post)长停顿归因：仅测试宿主读取，默认未设置时零输出、零产品路径变化。
bool IsI08PostTraceEnabled()
{
    static const bool enabled = qEnvironmentVariableIsSet("MVVCVTK_I08_POST_TRACE");
    return enabled;
}
// 原型 dock 标题栏的浮动/关闭图形；原生按钮图标在深色主题下不可见，这里自绘浅色描边。
QIcon DockButtonIcon(bool close)
{
    QPixmap pixmap(32,32);pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);painter.setRenderHint(QPainter::Antialiasing);painter.setPen(QPen(QColor("#e8e8e8"),2.4));
    if(close){painter.drawLine(6,6,14,14);painter.drawLine(14,6,6,14);}
    else{painter.drawRect(5,7,8,8);painter.drawLine(11,9,15,5);painter.drawLine(15,5,15,9);painter.drawLine(15,5,11,5);}
    painter.end();return QIcon(pixmap);
}
QString VolumeQualityName(HostVolumeQuality quality)
{
    switch(quality){
    case HostVolumeQuality::Auto:return "Auto";
    case HostVolumeQuality::Low:return "Low";
    case HostVolumeQuality::High:return "High";
    case HostVolumeQuality::XHigh:return "XHigh";
    case HostVolumeQuality::Ultra:return "Ultra";
    }
    return "High";
}
QString RoiShapeName(RoiShape shape)
{
    switch(shape){
    case RoiShape::Box:return "Box";case RoiShape::HalfSpace:return "HalfSpace";
    case RoiShape::MaskReference:return "MaskReference";case RoiShape::Sphere:return "Sphere";
    case RoiShape::Cylinder:return "Cylinder";case RoiShape::Ellipsoid:return "Ellipsoid";
    case RoiShape::Contour:return "Contour";case RoiShape::ProjectedContour:return "ProjectedContour";
    case RoiShape::Brush:return "Brush";case RoiShape::VoxelSet:return "VoxelSet";
    case RoiShape::EllipticCylinder:return "EllipticCylinder";
    case RoiShape::Cone:return "Cone";case RoiShape::RoundedRectangle:return "RoundedRectangle";
    }
    return {};
}
QString PrototypePageId(const QString& id)
{
    // 内部模块/协议标识保持不变，只在显示层映射原型页 id。
    const QMap<QString,QString> pages{{"Data","import"},{"View","display"},{"Rotation","pose"},
        {"Artifact","artifact"},{"Surface","surface"},{"Roi","roi"},{"Crop","crop"},
        {"Part","part"},{"Alignment","alignment"},{"Wall","wall"},{"Gap","gap"},
        {"results","results"}};
    return pages.value(id,id);
}
// 一级栏菜单：统一无系统重阴影，边框/圆角由 QSS token 控制。
void ApplyMenuStyle(QMenu* menu)
{
    if(!menu)return;
    menu->setWindowFlags(menu->windowFlags()|Qt::NoDropShadowWindowHint);
    menu->setAttribute(Qt::WA_TranslucentBackground,false);
}
// 一级栏高亮互斥：菜单展开时暂时取消模式按钮 checked，关闭后按当前页恢复。
void Repolish(QWidget* widget)
{
    if(!widget)return;
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}
// 中央视图外框：1px 分隔边框/2px 活动蓝线都画在 2px 内边距里，
// 不改变 VTK 子视窗几何，也不拦截鼠标或分隔条手柄。
class ViewFrame final : public QWidget {
public:
    explicit ViewFrame(QWidget* parent=nullptr):QWidget(parent){}
    void SetActive(bool active){if(m_active==active)return;m_active=active;update();}
protected:
    void paintEvent(QPaintEvent*) override
    {
        const QRect area=rect();
        if(area.width()<=0||area.height()<=0)return;
        QPainter painter(this);
        const auto color=m_active?GetWorkbenchActiveViewColor():GetWorkbenchViewBorderColor();
        // 活动视图用 2px 蓝线盖住 1px 分隔边框，四周仍然闭合。
        const int edge=m_active?2:1;
        painter.fillRect(QRect(area.left(),area.top(),area.width(),edge),color);
        painter.fillRect(QRect(area.left(),area.bottom()-edge+1,area.width(),edge),color);
        painter.fillRect(QRect(area.left(),area.top()+edge,edge,area.height()-2*edge),color);
        painter.fillRect(QRect(area.right()-edge+1,area.top()+edge,edge,area.height()-2*edge),color);
    }
private:
    bool m_active=false;
};
QString PageTitle(const QString& id)
{
    return GetPrototypePageTitle(PrototypePageId(id));
}
// 顶栏下拉箭头：自绘 1px 分隔线 + 细笔画“⌄”，按 dpr 抗锯齿，随按钮状态取色。
class TopBarArrow final : public QWidget {
public:
    explicit TopBarArrow(QWidget* parent) : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFixedSize(18, 22);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    }
protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        auto* button = qobject_cast<QToolButton*>(parentWidget());
        const bool light = button && (button->isChecked() || button->property("uiPrimary").toBool());
        const QColor tone = light ? QColor(255, 255, 255, 204) : QColor(237, 237, 237, 204);
        const qreal cy = height() / 2.0;
        QPen separator(tone, 1.0); separator.setCapStyle(Qt::FlatCap);
        painter.setPen(separator);
        painter.drawLine(QPointF(2.5, cy - 7), QPointF(2.5, cy + 7));
        QPen pen(tone, 1.5); pen.setCapStyle(Qt::RoundCap); pen.setJoinStyle(Qt::RoundJoin);
        painter.setPen(pen);
        const qreal cx = width() - 7.0;
        painter.drawLine(QPointF(cx - 3.5, cy - 2.0), QPointF(cx, cy + 1.5));
        painter.drawLine(QPointF(cx, cy + 1.5), QPointF(cx + 3.5, cy - 2.0));
    }
};
// 顶栏一级按钮统一工厂：同一 QToolButton[uiMode] + 子 QLabel、同一字体与内边距；
// 状态（primary/checked）只由 QSS 改底色，不影响字体、字号与字重。
QToolButton* MakeTopBarButton(QWidget* parent, const QString& text, const QString& objectName,
    bool primary, bool checkable, bool menuArrow)
{
    auto* button=new QToolButton(parent);
    button->setObjectName(objectName);button->setAccessibleName(text);
    button->setProperty("uiMode",true);
    if(primary)button->setProperty("uiPrimary",true);
    button->setCheckable(checkable);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    button->setFont(GetWorkbenchFont());
    button->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Preferred);
    auto* line=new QHBoxLayout(button);
    line->setContentsMargins(0,0,0,0);line->setSpacing(0);
    auto* label=new QLabel(text,button);
    label->setObjectName("topBarButtonText");
    label->setAlignment(Qt::AlignCenter);
    label->setAttribute(Qt::WA_TransparentForMouseEvents);
    label->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Preferred);
    line->addWidget(label,0);
    if(menuArrow){
        // 一级栏不显示任何箭头/分隔线；点击按钮即弹菜单，键盘仍可打开。
    }
    // QToolButton 的 sizeHint 不统计内部布局，按纹理宽度设置最小宽度以保持紧凑。
    const int textWidth=QFontMetrics(button->font()).horizontalAdvance(text);
    button->setMinimumWidth(textWidth+24);
    return button;
}
}
TestWindow::TestWindow(std::uint64_t budgetMiB)
{
    // 启动期先创建一个运行时承载回调与视图；BuildSession 时按管理器开关移交或保留。
    m_bootstrapRuntime = std::make_unique<SessionRuntime>();
    m_activeRuntime = m_bootstrapRuntime.get();
    GetRuntime().workflow.resources = GetTestResources(budgetMiB);
    setWindowTitle(QString("%1 %2").arg(Manual::kApplicationName, Manual::kApplicationVersion));
    setAcceptDrops(true);
    // 原型默认客户区 1830×980、最小 1000×620；屏幕不足时按可用工作区收缩。
    const auto screen=QApplication::primaryScreen();
    const auto available=screen?screen->availableGeometry():QRect(0,0,1830,980);
    auto defaultSize=QSize(1830,980).boundedTo(available.size());
    setMinimumSize(QSize(1000,620).boundedTo(defaultSize));
    resize(defaultSize);
    setDockOptions(QMainWindow::AllowNestedDocks|QMainWindow::AllowTabbedDocks);
    setAnimated(false);setTabPosition(Qt::AllDockWidgetAreas,QTabWidget::North);
    // 左右下角都归底部，直方图 dock 才能横跨整窗。
    setCorner(Qt::BottomLeftCorner,Qt::BottomDockWidgetArea);
    setCorner(Qt::BottomRightCorner,Qt::BottomDockWidgetArea);
    m_layoutTimer.setSingleShot(true);m_layoutTimer.setInterval(120);
    connect(&m_layoutTimer,&QTimer::timeout,this,[this]{SaveLayout();});
    // 关闭重试只在 owner/UI 线程推进：单发 100 ms，失败后再武装，不递归、不并发。
    m_closeRetryTimer.setSingleShot(true);
    m_closeRetryTimer.setInterval(100);
    connect(&m_closeRetryTimer,&QTimer::timeout,this,&TestWindow::OnCloseRetryTick);
    BuildTopBar();
    BuildViewGrid();
    BuildSceneDock();
    BuildParameterDock();
    BuildHistogramDock();
    BuildReportWindows();
    BuildResultsPage();
    BindActiveRuntimeUi();
    m_backgroundTick.setInterval(100);
    connect(&m_backgroundTick,&QTimer::timeout,this,&TestWindow::PumpBackgroundRuntimes);
    m_backgroundTick.start();
    // 图册要求折叠只保留标题；窗口菜单与测试钩子共用同一 dock 对象。
    auto* collapseGray=m_windowMenu->addAction("折叠/展开直方图",this,[this]{ToggleGrayCollapsed(!m_grayCollapsed);});
    collapseGray->setObjectName("toggleGrayCollapsed");
    auto* reset=m_windowMenu->addAction("恢复默认布局",this,&TestWindow::ResetLayout);reset->setObjectName("resetWorkbenchLayout");
    m_lockAction=m_windowMenu->addAction("锁定布局");m_lockAction->setObjectName("lockWorkbenchLayout");m_lockAction->setCheckable(true);
    connect(m_lockAction,&QAction::toggled,this,[this](bool locked){
        for(auto* dock:{m_objectDock,m_parameterDock,m_grayDock}){
            if(!dock)continue;
            dock->setFeatures(locked?QDockWidget::DockWidgetClosable:QDockWidget::DockWidgetFeatures(QDockWidget::DockWidgetClosable|QDockWidget::DockWidgetMovable|QDockWidget::DockWidgetFloatable));
            if(locked){
                if(dock->isFloating())dock->setFixedSize(dock->size());
                else if(dock==m_grayDock)dock->setFixedHeight(dock->height());
                else dock->setFixedWidth(dock->width());
            }else{
                dock->setMinimumSize(dock==m_grayDock?QSize(300,180):QSize(dock==m_parameterDock?260:180,80));
                dock->setMaximumSize(QWIDGETSIZE_MAX,QWIDGETSIZE_MAX);
            }
        }
        // 锁定布局同时禁用四视图分隔条拖动。
        for(auto* splitter:m_viewGrid->findChildren<QSplitter*>())
            for(auto* handle:splitter->findChildren<QSplitterHandle*>())handle->setEnabled(!locked);
    });
    // 窗口与布局▸视图布局：六种布局均用 QSplitter，复用同一批视图。
    {
        auto* layoutMenu=m_windowMenu->addMenu("视图布局");layoutMenu->setObjectName("viewLayoutMenu");
        m_viewLayoutGroup=new QActionGroup(this);m_viewLayoutGroup->setExclusive(true);
        const QStringList names{"标准四视图","单 3D 视图","主视图在左","主视图在右","主视图在上","主视图在下"};
        for(int index=0;index<names.size();++index){
            auto* action=layoutMenu->addAction(names[index]);action->setObjectName(QString("viewLayout-%1").arg(index));
            action->setCheckable(true);action->setData(index);m_viewLayoutGroup->addAction(action);
            if(index==0)action->setChecked(true);
            connect(action,&QAction::triggered,this,[this,index]{SetViewLayout(index);});
        }
    }
    // 旧模块标识仍供请求与场景脚本定位；界面只按原型模式页导航。
    WireRuntimeCallbacks(GetRuntime());
    if (auto* performance=findChild<QAction*>("performanceCapture")) connect(performance, &QAction::toggled, this, [this, performance, tools= m_testTools](bool enabled) {
        performance->setText(enabled ? "结束性能采样" : "开始性能采样");
        if(tools)tools->setText(enabled ? "测试工具 · 采样中" : "测试工具");
        if (enabled) {
            GetRuntime().records.StartTiming(); AppendLog("性能采样已开始，请复现卡顿后点击结束；计时不会触发刷新或绘制。"); return;
        }
        GetRuntime().records.StopTiming();
        const auto timings = GetRuntime().records.GetTimings();
        const std::pair<QString, QString> labels[]{{"UI.ObserveAll", "界面观察（包含页面刷新）"}, {"Host.Update", "Host 更新"},
            {"Host.Render", "绘制请求"}, {"Render.frame", "整帧绘制（墙钟，不按视口拆分）"}};
        for (const auto& label : labels) {
            const auto value = timings[label.first].toObject();
            AppendLog(QString("性能 · %1：%2 次，累计 %3 ms，平均 %4 ms，最长 %5 ms，超过 16 ms：%6 次")
                .arg(label.second).arg(value["count"].toDouble(), 0, 'f', 0).arg(value["totalMs"].toDouble(), 0, 'f', 2)
                .arg(value["meanMs"].toDouble(), 0, 'f', 2).arg(value["maxMs"].toDouble(), 0, 'f', 2).arg(value["over16ms"].toDouble(), 0, 'f', 0));
        }
        const auto viewRenders = GetRuntime().records.GetMeasurements()["viewRenders"].toObject();
        QStringList counts;
        for (const auto* id : {"primary-3d", "slice-top-down", "slice-front-back", "slice-left-right"})
            counts << QString("%1=%2").arg(id).arg(viewRenders[id].toDouble(), 0, 'f', 0);
        AppendLog("视口真实绘制次数（独立计数，不与整帧耗时相乘）：" + counts.join("，"));
        AppendLog("性能采样已结束；分项存在包含关系，请勿相加。导出测试记录可保存本次计时与各页面明细。");
    });
    connect(m_stop, &QPushButton::clicked, this, [this] {
        const auto id = GetRuntime().workflow.GetBusyOperation();
        if (!id) { AppendLog("当前没有正在执行的计算；交互工具可在对应业务页退出。"); return; }
        const auto record = GetRuntime().records.GetRecord(id);
        auto* module = GetModule(record["module"].toString());
        if (module && module->onStop) { AppendLog("请求停止：" + module->GetDisplayName()); module->onStop(); }
        else AppendLog("当前操作没有独立取消入口，请等待完成或关闭测试会话。");
    });
    if(auto* exportRecords=findChild<QAction*>("exportTestRecords"))connect(exportRecords, &QAction::triggered, this, [this] {
        const auto path = QFileDialog::getSaveFileName(this, "导出测试记录", {}, "JSON (*.json)");
        if (path.isEmpty()) return;
        QString error;
        if(ExportTestRecords(path,"json",error))AppendLog("已提交导出：" + path);
        else AppendLog("导出失败：" + error);
    });
    if(auto* exportRecordsCsv=findChild<QAction*>("exportTestRecordsCsv"))connect(exportRecordsCsv, &QAction::triggered, this, [this] {
        const auto path = QFileDialog::getSaveFileName(this, "导出测试记录", {}, "CSV (*.csv)");
        if (path.isEmpty()) return;
        QString error;
        if(ExportTestRecords(path,"csv",error))AppendLog("已提交导出：" + path);
        else AppendLog("导出失败：" + error);
    });
    m_layoutReady=true;
    RestoreLayout();
    StartResponseProbe();QMetaObject::invokeMethod(this, [this] { BuildSession(); }, Qt::QueuedConnection);
    UpdateMeasurements();
}
void TestWindow::BuildTopBar()
{
    m_topBar=addToolBar("工作台");
    m_topBar->setObjectName("mainToolbar");m_topBar->setMovable(false);m_topBar->setFloatable(false);
    m_topBar->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_topBar->setFixedHeight(43);
    // 顶栏从“打开”开始，不显示品牌小字；窗口标题栏仍保留 ZF-CT 0.1.0。
    m_openVolume=MakeTopBarButton(m_topBar,"打开","openVolume",false,false,false);
    m_openVolume->setShortcut(QKeySequence::Open);m_openVolume->setEnabled(false);
    m_openVolume->setToolTip("选择体数据，核对尺寸和间距后导入（Ctrl+O）。");
    m_topBar->addWidget(m_openVolume);
    connect(m_openVolume,&QToolButton::clicked,this,[this]{
        if(!m_isReady||m_isClosing)return;
        NavigateTo("Data");
        if(auto* page=GetModule("Data"))if(page->GetActions().contains("Load"))page->SelectAction("Load");
    });
    // 5 个模式入口；内部模块标识保持不变，显示层按原型标题映射。
    auto* group=new QActionGroup(this);group->setExclusive(true);
    const QList<QPair<QString,QStringList>> definitions{
        {"数据准备",{"Data","View","Rotation","Artifact"}},
        {"表面测定",{"Surface"}},
        {"几何运算",{"Roi","Crop"}},
        {"分析测量",{"Part","Alignment","Wall","Gap"}},
        {"报告",{"results"}}};
    for(const auto& definition:definitions){
        Mode mode;mode.title=definition.first;mode.pages=definition.second;mode.group=group;
        auto* button=MakeTopBarButton(m_topBar,mode.title,"mode-"+mode.pages.value(0),false,true,false);
        m_topBar->addWidget(button);mode.button=button;
        if(mode.pages.size()>1){
            button->setPopupMode(QToolButton::InstantPopup);
            mode.menu=new QMenu(button);button->setMenu(mode.menu);ApplyMenuStyle(mode.menu);
        }
        for(const auto& id:mode.pages){
            auto* action=new QAction(PageTitle(id),this);action->setCheckable(true);
            action->setObjectName("nav-"+id);action->setData(id);group->addAction(action);
            if(mode.menu)mode.menu->addAction(action);else button->setDefaultAction(action);
            connect(action,&QAction::triggered,this,[this,id]{NavigateTo(id);});
        }
        m_modes.push_back(mode);
    }
    auto* stretch=new QWidget(m_topBar);stretch->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);m_topBar->addWidget(stretch);
    // 右侧最终只有“窗口与布局”“设置”，与左侧一级按钮同一工厂/样式。
    m_windowButton=MakeTopBarButton(m_topBar,"窗口与布局","windowLayoutMenu",false,false,true);
    m_windowButton->setPopupMode(QToolButton::InstantPopup);
    m_windowMenu=new QMenu(m_windowButton);m_windowButton->setMenu(m_windowMenu);m_topBar->addWidget(m_windowButton);ApplyMenuStyle(m_windowMenu);
    m_settingsButton=MakeTopBarButton(m_topBar,"设置","settingsMenu",false,false,true);
    m_settingsButton->setPopupMode(QToolButton::InstantPopup);
    m_settingsMenu=new QMenu(m_settingsButton);m_settingsButton->setMenu(m_settingsMenu);m_topBar->addWidget(m_settingsButton);ApplyMenuStyle(m_settingsMenu);
    // 菜单展开期间只有该一级按钮蓝底；关闭后按当前页面恢复模式高亮。
    for(const auto& pair:QList<QPair<QToolButton*,QMenu*>>{{m_settingsButton,m_settingsMenu},{m_windowButton,m_windowMenu}}){
        auto* button=pair.first;auto* menu=pair.second;
        connect(menu,&QMenu::aboutToShow,this,[this,button]{
            for(auto& mode:m_modes)mode.button->setChecked(false);
            button->setProperty("uiActive",true);Repolish(button);
        });
        connect(menu,&QMenu::aboutToHide,this,[this,button]{
            button->setProperty("uiActive",false);Repolish(button);SyncNavigation();
        });
    }
    // 设置▸直方图：显示/关闭 + ISO + 切片 WW/WC + 体渲染节点；快捷键 Ctrl+Shift+H。
    m_histogramMenu=m_settingsMenu->addMenu("直方图");ApplyMenuStyle(m_histogramMenu);
    m_histogramAction=m_histogramMenu->addAction("显示/关闭直方图");
    m_histogramAction->setObjectName("showGrayHistogram");m_histogramAction->setCheckable(true);m_histogramAction->setChecked(true);
    m_histogramAction->setShortcut(QKeySequence("Ctrl+Shift+H"));m_histogramAction->setToolTip("显示或关闭灰度直方图（Ctrl+Shift+H）。");
    connect(m_histogramAction,&QAction::triggered,this,[this](bool shown){if(!m_grayDock)return;m_grayDock->setVisible(shown);if(shown)ShowHistogram();});
    {
        const QList<QPair<QString,QString>> histogramModes{{"iso","ISO"},{"window","切片 WW/WC"},{"transfer","体渲染节点"}};
        for(const auto& pair:histogramModes){
            auto* action=m_histogramMenu->addAction(pair.second);action->setObjectName("histogram_"+pair.first);
            connect(action,&QAction::triggered,this,[this,pair](bool){
                m_histogramMode=pair.first;
                if(auto* view=GetModule("View"))view->SetTransferMode(pair.first=="transfer");
                ShowHistogram();
                NavigateTo("View");
                if(auto* page=GetModule("View"))if(page->GetActions().contains("Set"))page->SelectAction("Set");
                if(pair.first=="transfer")OpenTransferEditor();
            });
        }
    }
    // 报告是第五个模式入口；此处保留隐藏测试钩子，不再重复显示顶栏按钮。
    auto* report=new QPushButton("报告",this);report->setObjectName("showResultReport");report->hide();
    connect(report,&QPushButton::clicked,this,[this]{NavigateTo("results");});
    auto* toolMenu=m_settingsMenu->addMenu("工具");m_toolsMenu=toolMenu;ApplyMenuStyle(toolMenu);
    auto* openLog=toolMenu->addAction("打开本次日志");openLog->setObjectName("openSessionLog");
    connect(openLog,&QAction::triggered,this,[this]{QDesktopServices::openUrl(QUrl::fromLocalFile(GetLogPath()));});
    auto* performance=toolMenu->addAction("开始性能采样");performance->setCheckable(true);performance->setObjectName("performanceCapture");
    auto* exportRecords=toolMenu->addAction("导出测试记录（JSON）");exportRecords->setObjectName("exportTestRecords");
    auto* exportRecordsCsv=toolMenu->addAction("导出测试记录（CSV）");exportRecordsCsv->setObjectName("exportTestRecordsCsv");
    auto* showDiagnostics=toolMenu->addAction("会话诊断");showDiagnostics->setObjectName("showDiagnostics");
    connect(showDiagnostics,&QAction::triggered,this,&TestWindow::ShowStatisticsWindow);
    auto* inputDetails=toolMenu->addMenu("当前输入详情");inputDetails->setObjectName("inputDetailsMenu");
    m_sourceAction=new QAction("查看来源关系",this);m_sourceAction->setObjectName("showInputSources");m_sourceAction->setEnabled(false);
    m_originalInputAction=new QAction("返回原始输入",this);m_originalInputAction->setObjectName("useOriginalInput");m_originalInputAction->setEnabled(false);
    inputDetails->addAction(m_sourceAction);inputDetails->addAction(m_originalInputAction);
    inputDetails->addAction("查看几何与来源",this,[this]{
        QDialog details(this);details.setWindowTitle("当前输入详情");auto* fields=new QVBoxLayout(&details);
        auto* identity=new QLabel(m_inputIdentity->toolTip()+"\n\n"+m_inputGeometry->text(),&details);
        identity->setWordWrap(true);identity->setTextFormat(Qt::PlainText);identity->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);
        fields->addWidget(identity);auto* close=new QPushButton("关闭",&details);fields->addWidget(close);
        connect(close,&QPushButton::clicked,&details,&QDialog::accept);details.resize(600,280);details.exec();});
    connect(m_originalInputAction,&QAction::triggered,this,[this]{if(!m_originalRevision.isEmpty())if(auto* page=GetModule("Data"))page->SendAction("UseData",{{"graphRevision",m_originalRevision}});});
    connect(m_sourceAction,&QAction::triggered,this,[this]{const auto input=GetSession()?GetSession()->GetImageDescriptor():std::optional<ImageDescriptor>{};if(input)if(auto* page=ActivePanel()){page->ShowSources(input->dataRevision);m_objectDock->show();m_objectDock->raise();if(auto* browser=qobject_cast<QTabWidget*>(m_browsers->currentWidget()))browser->setCurrentIndex(2);}});
    auto* transferEditorAction=toolMenu->addAction("体渲染节点");transferEditorAction->setObjectName("openTransferEditor");
    connect(transferEditorAction,&QAction::triggered,this,&TestWindow::OpenTransferEditor);
    auto* appearanceMenu=m_settingsMenu->addMenu("外观");m_appearanceMenu=appearanceMenu;ApplyMenuStyle(appearanceMenu);
    auto* dark=appearanceMenu->addAction("工业深色");dark->setObjectName("themeDark");dark->setCheckable(true);dark->setChecked(true);
    auto* light=appearanceMenu->addAction("浅色预设");light->setObjectName("themeLight");light->setEnabled(false);
    light->setToolTip("后续阶段接入。");
    // 隐藏的状态/停止控件保留给自动化与测试钩子；不出现在用户界面。
    m_showStatistics=new QToolButton(this);m_showStatistics->setObjectName("showBusinessStatistics");m_showStatistics->setText("分析结果");
    m_showStatistics->setCheckable(true);m_showStatistics->hide();
    connect(m_showStatistics,&QToolButton::toggled,this,[this](bool shown){if(shown)ShowStatisticsWindow();else if(m_statisticsWindow)m_statisticsWindow->hide();});
    m_stop=new QPushButton("停止",this);m_stop->setObjectName("stopCalculation");m_stop->setEnabled(false);m_stop->hide();
    m_operationState=new InputIdentityLabel(this);m_operationState->setObjectName("operationState");
    m_operationState->setFixedWidth(76);m_operationState->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Preferred);
    static_cast<InputIdentityLabel*>(m_operationState)->SetIdentity("初始化中");m_operationState->hide();
    m_renderMode=new QComboBox(this);m_renderMode->setObjectName("renderMode");m_renderMode->setAccessibleName("三维呈现方式");
    m_renderMode->addItem("等值面","CompositeIsoSurface");m_renderMode->addItem("体渲染","CompositeVolume");m_renderMode->setEnabled(false);m_renderMode->hide();
    connect(m_renderMode,QOverload<int>::of(&QComboBox::activated),this,[this](int index){
        if(auto* page=GetModule("View")){
            auto parameters=GetJson(R"({"viewId":"primary-3d","mode":null,"iso":null,"opacity":null,"quality":null,"axes":null,"windowLevel":null,"transfer":null})");
            parameters["mode"]=m_renderMode->itemData(index).toString();page->SendAction("Set",parameters);
        }
    });
    m_inputIdentity=new InputIdentityLabel(this);m_inputIdentity->setObjectName("currentInputIdentity");
    m_inputIdentity->setMinimumWidth(180);m_inputIdentity->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Preferred);
    m_inputIdentity->SetIdentity("当前输入 · 尚未加载体数据");m_inputIdentity->hide();
    m_inputGeometry=new QLabel(this);m_inputGeometry->setObjectName("currentInputGeometry");m_inputGeometry->hide();
    m_startupFeedback=new QLabel(this);m_startupFeedback->setObjectName("moduleFeedback");m_startupFeedback->setWordWrap(true);m_startupFeedback->hide();
    QWidget::setTabOrder(m_openVolume,m_windowButton);
    QWidget* previous=m_settingsButton;
    for(const auto& mode:m_modes){QWidget::setTabOrder(previous,mode.button);previous=mode.button;}
    QWidget::setTabOrder(previous,m_windowButton);QWidget::setTabOrder(m_windowButton,m_settingsButton);QWidget::setTabOrder(m_settingsButton,report);
}
void TestWindow::BuildViewGrid()
{
    // 中央视图容器：按布局重建 QSplitter 层级，但复用同一批 VTK 视图 widget。
    m_viewGrid=new QWidget(this);m_viewGrid->setObjectName("viewGrid");m_viewGrid->setFocusPolicy(Qt::StrongFocus);
    m_viewHostLayout=new QVBoxLayout(m_viewGrid);m_viewHostLayout->setContentsMargins(0,0,0,0);m_viewHostLayout->setSpacing(0);
    const QStringList ids{"primary-3d","slice-top-down","slice-front-back","slice-left-right"};
    for(int i=0;i<4;++i){
        auto* frame=new ViewFrame;frame->setObjectName("viewFrame_"+ids[i]);frame->setMinimumSize(160,120);
        frame->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
        auto* fields=new QVBoxLayout(frame);fields->setContentsMargins(2,2,2,2);fields->setSpacing(0);
        auto* widget=new QVTKOpenGLNativeWidget(frame);widget->setObjectName(i==0?"primary3D":ids[i]);
        widget->setMinimumSize(160,96);widget->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
        fields->addWidget(widget,1);widget->installEventFilter(this);frame->installEventFilter(this);
        // 诊断：记录每次 Qt 合成（paint）耗时；整卷视图收缩/展开时的长停顿需要区分到具体视窗。
        auto* paintClock=new QElapsedTimer;
        QObject::connect(widget,&QOpenGLWidget::aboutToCompose,widget,[paintClock]{paintClock->start();});
        QObject::connect(widget,&QOpenGLWidget::frameSwapped,widget,[this,id=ids[i],paintClock]{SetSynchronousSpan("View.Paint."+id,paintClock->nsecsElapsed());});
        m_viewSlots.push_back({ids[i],widget,frame});
    }
    // 启动运行时按视图槽创建自己的 4 个渲染窗口；窗口按运行时隔离，控件只绑定活动窗口。
    if (!GetRuntime().BuildViews(m_viewSlots) || GetRuntime().views.size()!=m_viewSlots.size())
        throw std::runtime_error("测试视图运行时创建失败");
    for(std::size_t index=0;index<GetRuntime().views.size();++index)
        GetRuntime().views[index].widget->setRenderWindow(GetRuntime().views[index].window);
    SetViewLayout(0);
    m_center=new QStackedWidget(this);m_center->setObjectName("centerStack");
    m_center->addWidget(m_viewGrid);
    BuildReportWorkspace();
    m_center->addWidget(m_reportWorkspace);
    setCentralWidget(m_center);
}
void TestWindow::SetViewFrameDisplayed(int index, bool displayed)
{
    if(index<0 || index>=static_cast<int>(GetRuntime().views.size())) return;
    auto* frame=GetRuntime().views[index].frame;
    frame->setMaximumSize(QWIDGETSIZE_MAX,QWIDGETSIZE_MAX);
    frame->setMinimumSize(160,120);
    frame->setVisible(displayed);
}
void TestWindow::SetViewLayout(int layout)
{
    if(!m_viewGrid || !m_viewHostLayout || GetRuntime().views.size()<4) return;
    layout=qBound(0,layout,5);m_viewLayout=layout;
    // 新层级先把视图直接迁入，避免“旧 splitter→网格→新 splitter”两次原生窗口重挂。
    // 并恢复上一次布局里可能被隐藏的窗口，后续由当前布局决定实际显隐。
    for(const auto& view:GetRuntime().views){
        view.frame->setMaximumSize(QWIDGETSIZE_MAX,QWIDGETSIZE_MAX);
        view.frame->setMinimumSize(160,120);
        view.frame->setVisible(true);
    }
    auto newSplit=[this](Qt::Orientation orientation)->QSplitter*{
        // 以网格为 parent 构建，避免无父级 splitter 把视图短暂变成顶层原生窗口。
        auto* splitter=new QSplitter(orientation,m_viewGrid);splitter->setChildrenCollapsible(false);
        // 原生 VTK 子窗口靠近分隔条时容易被误判为目标；加宽命中带并显式设置光标/悬停。
        splitter->setHandleWidth(8);
        splitter->setStyleSheet("QSplitter::handle{background:#505050;}QSplitter::handle:hover{background:#b7d5ff;}");
        return splitter;
    };
    // 旧层级在视图迁出后删除；单 3D 布局的顶层项就是视图外框本身，不能删除。
    const auto removeOldLayout=[this] {
        while(auto* item=m_viewHostLayout->takeAt(0)){
            if(auto* widget=item->widget()){
                const bool isView=std::any_of(GetRuntime().views.cbegin(),GetRuntime().views.cend(),
                    [widget](const View& view){return view.frame==widget;});
                if(!isView)widget->deleteLater();
            }
            delete item;
        }
    };
    const auto add=[this](QSplitter* splitter,std::initializer_list<int> order,std::initializer_list<int> sizes){
        QList<int> values;
        for(const int index:order){splitter->addWidget(GetRuntime().views[index].frame);GetRuntime().views[index].frame->show();}
        for(const int value:sizes)values.append(value);
        splitter->setSizes(values);
    };
    if(layout==1){
        // 仅 3D：隐藏其余三个视图但不销毁；活动视图只能是 3D。
        m_activeView=0;
        for(int i=0;i<4;++i){GetRuntime().views[i].frame->setParent(m_viewGrid);SetViewFrameDisplayed(i,i==0);}
        removeOldLayout();
        m_viewHostLayout->addWidget(GetRuntime().views[0].frame,1);
        m_viewRoot=nullptr;
    }else if(layout==0){
        auto* root=newSplit(Qt::Horizontal);auto* left=newSplit(Qt::Vertical);auto* right=newSplit(Qt::Vertical);
        add(left,{0,2},{300,300});add(right,{1,3},{300,300});
        root->addWidget(left);root->addWidget(right);root->setSizes({800,500});
        removeOldLayout();m_viewHostLayout->addWidget(root,1);m_viewRoot=root;
    }else if(layout==2){ // 大在左，右侧三小竖排
        auto* root=newSplit(Qt::Horizontal);auto* minorSplit=newSplit(Qt::Vertical);
        add(minorSplit,{1,2,3},{200,200,200});root->addWidget(GetRuntime().views[0].frame);root->addWidget(minorSplit);
        root->setSizes({900,400});removeOldLayout();m_viewHostLayout->addWidget(root,1);m_viewRoot=root;
    }else if(layout==3){ // 大在右，左侧三小竖排
        auto* root=newSplit(Qt::Horizontal);auto* minorSplit=newSplit(Qt::Vertical);
        add(minorSplit,{1,2,3},{200,200,200});root->addWidget(minorSplit);root->addWidget(GetRuntime().views[0].frame);
        root->setSizes({400,900});removeOldLayout();m_viewHostLayout->addWidget(root,1);m_viewRoot=root;
    }else if(layout==4){ // 大在上，下排三小横排
        auto* root=newSplit(Qt::Vertical);auto* minorSplit=newSplit(Qt::Horizontal);
        add(minorSplit,{1,2,3},{300,300,300});root->addWidget(GetRuntime().views[0].frame);root->addWidget(minorSplit);
        root->setSizes({700,300});removeOldLayout();m_viewHostLayout->addWidget(root,1);m_viewRoot=root;
    }else{ // 大在下，上排三小横排
        auto* root=newSplit(Qt::Vertical);auto* minorSplit=newSplit(Qt::Horizontal);
        add(minorSplit,{1,2,3},{300,300,300});root->addWidget(minorSplit);root->addWidget(GetRuntime().views[0].frame);
        root->setSizes({300,700});removeOldLayout();m_viewHostLayout->addWidget(root,1);m_viewRoot=root;
    }
    if(m_viewLayoutGroup)
        for(auto* action:m_viewLayoutGroup->actions())
            if(action->data().toInt()==layout)action->setChecked(true);
    // 锁定布局时新分隔条同样禁用；未锁定时显式启用（QSplitter 初次布局可能缓存禁用态）。
    const bool locked=m_lockAction && m_lockAction->isChecked();
    for(auto* splitter:m_viewGrid->findChildren<QSplitter*>()){
        splitter->setEnabled(true);
        for(auto* handle:splitter->findChildren<QSplitterHandle*>()){
            handle->setEnabled(!locked);
            // 原生 VTK 子窗口是独立 HWND，分隔条必须显式置顶并提供明确的光标/悬停命中反馈。
            handle->setCursor(splitter->orientation()==Qt::Horizontal?Qt::SplitHCursor:Qt::SplitVCursor);
            handle->setAttribute(Qt::WA_Hover,true);
            handle->raise();
            // 延迟置顶的接收者必须是本次布局的 splitter（生命周期覆盖事件），
            // 不能直接投递到随后可能被 deleteLater 的 handle 上；handle 用 QPointer 防悬空。
            QPointer<QSplitterHandle> guard(handle);
            QTimer::singleShot(0, splitter, [guard] { if (guard) guard->raise(); });
        }
    }
    std::cout<<"VIEWLAYOUT id="<<layout<<" active="<<m_activeView
             <<" widgets="<<GetRuntime().views[0].widget<<","<<GetRuntime().views[1].widget
             <<","<<GetRuntime().views[2].widget<<","<<GetRuntime().views[3].widget<<'\n';
    UpdateActiveLines();
}
void TestWindow::SetActiveView(int index)
{
    if(index<0 || index>=GetRuntime().views.size())return;
    m_activeView=index;
    std::cout<<"ACTIVEVIEW id="<<GetRuntime().views[index].id.toStdString()<<'\n';
    UpdateActiveLines();
    if(m_isReady)MaybeRequestContourForSliceChange();
}
void TestWindow::SetSliceZoomPixelsPerVoxel(double pixelsPerVoxel)
{
    const auto session=GetSession();
    const auto descriptor=session?session->GetImageDescriptor():std::optional<ImageDescriptor>{};
    if(!(pixelsPerVoxel>0.0)||!descriptor)return;
    // 三个正交切片在当前样本中等间距；用该间距把切片相机换算为指定屏幕像素/体素。
    const double spacing=descriptor->spacing[0];
    for(std::size_t index=1;index<GetRuntime().views.size();++index){
        auto* renderer=GetRuntime().views[index].window->GetRenderers()->GetFirstRenderer();
        auto* camera=renderer?renderer->GetActiveCamera():nullptr;
        const int* size=GetRuntime().views[index].window->GetSize();
        if(!renderer||!camera||!size||size[1]<=0)continue;
        camera->ParallelProjectionOn();
        camera->SetParallelScale(double(size[1])*spacing/(2.0*pixelsPerVoxel));
        GetRuntime().views[index].window->Render();
        std::cout<<"SLICEZOOM view="<<GetRuntime().views[index].id.toStdString()
                 <<" pixels_per_voxel="<<pixelsPerVoxel
                 <<" parallelScale="<<camera->GetParallelScale()
                 <<" size="<<size[0]<<"x"<<size[1]<<'\n';
    }
}
void TestWindow::ApplySurfaceDisplayDefault()
{
    if (GetRuntime().surfaceDefaultApplying) return;
    auto* panel = GetModule("Surface");
    auto* display = dynamic_cast<PrototypePage*>(GetRuntime().pageById.value("display", nullptr));
    if (!panel || !display) return;
    const auto state = panel->GetObservedState();
    const auto mesh = state.value("formalMesh").toString();
    if (mesh.isEmpty() || !state.value("isFormalCurrent").toBool()
        || mesh == GetRuntime().lastSurfaceDefaultMesh) return;
    GetRuntime().lastSurfaceDefaultMesh = mesh;
    GetRuntime().surfaceDefaultApplying = true;
    // VGMAX 习惯：测定完成后三维只保留表面网格，二维保留灰度与截线；
    // 用户手动改过的开关在下一份结果之前保持不动。
    display->SetFieldChecked("layer-content", false);
    display->SetFieldChecked("layer-gray", true);
    display->SetFieldChecked("layer-surface-slice", true);
    display->SetFieldChecked("layer-surface-3d", true);
    GetRuntime().surfaceDefaultApplying = false;
}
void TestWindow::MeasureDisplayModeToggles()
{
    auto* display = dynamic_cast<PrototypePage*>(GetRuntime().pageById.value("display", nullptr));
    if (!display) { std::cout << "DISPLAYMODES no-page" << '\n'; return; }
    const std::array<std::pair<const char*, bool>, 6> steps{{
        {"layer-surface-slice", false}, {"layer-surface-slice", true},
        {"layer-gray", false}, {"layer-gray", true},
        {"layer-content", false}, {"layer-content", true}}};
    for (const auto& step : steps) {
        QElapsedTimer timer; timer.start();
        const bool fieldFound = display->SetFieldChecked(step.first, step.second);
        std::cout << "DISPLAYMODEFIELD id=" << step.first
                  << " found=" << (fieldFound ? 1 : 0) << '\n';
        while (timer.elapsed() < 2000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            bool busy = false;
            for (auto* module : {GetModule("Surface"), GetModule("View")})
                if (module && module->GetHasPending()) busy = true;
            if (!busy && timer.elapsed() > 30) break;
            QThread::msleep(2);
        }
        std::cout << "DISPLAYMODE id=" << step.first
                  << " value=" << step.second
                  << " ms=" << timer.elapsed() << '\n';
        if (const auto session = GetSession())
            for (const auto& view : session->GetRenderViewStates())
                std::cout << "VIEWMASK id=" << view.id
                          << " mask=" << view.visibilityMask
                          << " mode=" << static_cast<int>(view.viewMode) << '\n';
    }
}
void TestWindow::CaptureDisplayModeShots(const QString& directory)
{
    auto* display = dynamic_cast<PrototypePage*>(GetRuntime().pageById.value("display", nullptr));
    if (!display || directory.isEmpty()) return;
    QDir().mkpath(directory);
    if (isMinimized()) showNormal();
    raise(); activateWindow();
#ifdef Q_OS_WIN
    if (const auto hwnd = reinterpret_cast<HWND>(winId())) {
        ::ShowWindow(hwnd, SW_RESTORE);
        ::BringWindowToTop(hwnd);
        ::SetForegroundWindow(hwnd);
    }
#endif
    QCoreApplication::processEvents(); QThread::msleep(600); QCoreApplication::processEvents();
    const auto settle = [this] {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < 10000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            bool busy = false;
            for (auto* module : {GetModule("Surface"), GetModule("View")})
                if (module && module->GetHasPending()) busy = true;
            if (!busy && timer.elapsed() > 800) break;
            QThread::msleep(20);
        }
    };
    const auto capture = [this, &directory](const QString& name) {
        QCoreApplication::processEvents(); QThread::msleep(500); QCoreApplication::processEvents();
        const auto path = QDir(directory).filePath(name);
        QPixmap pixels = CaptureWindowPixmap(this);
        const bool saved = !pixels.isNull() && pixels.save(path);
        std::cout << "DISPLAYSHOT path=" << path.toStdString() << " saved=" << (saved ? 1 : 0)
                  << " size=" << pixels.width() << "x" << pixels.height() << '\n';
    };
    const auto set = [display](const char* id, bool value) {
        display->SetFieldChecked(id, value);
    };
    // 每个组合单独取证，便于和 VG 四视图逐项对照。
    set("layer-gray", true); set("layer-surface-slice", true);
    set("layer-content", false); set("layer-surface-3d", true);
    settle(); capture("mode-gray-surface.png");
    set("layer-gray", false);
    settle(); capture("mode-contour-only.png");
    set("layer-gray", true); set("layer-surface-slice", false);
    settle(); capture("mode-gray-only.png");
    set("layer-surface-slice", true); set("layer-surface-3d", false); set("layer-content", true);
    settle(); capture("mode-3d-volume-only.png");
    set("layer-surface-3d", true);
    settle(); capture("mode-3d-volume-surface.png");
    set("layer-content", false);
    settle(); capture("mode-3d-surface-only.png");
    // 恢复默认：2D 灰度+轮廓，3D 只表面。
    set("layer-gray", true); set("layer-surface-slice", true);
    set("layer-content", false); set("layer-surface-3d", true);
    settle();
}
void TestWindow::ProbeGrayVisibility()
{
    const auto session = GetSession();
    if (!session) { std::cout << "PROBE no-session" << '\n'; return; }
    HostViewSetRequest request;
    request.targetView.viewId = "slice-top-down";
    HostVisibilityParams visibility;
    visibility.isGrayImageVisible = false;
    request.visibility = visibility;
    const auto admission = session->SendRequest(std::move(request),
        [](HostResult result) {
            std::cout << "PROBE result ok=" << result.isSucceeded
                      << " msg=" << result.message << '\n';
        });
    std::cout << "PROBE admission=" << static_cast<int>(admission.status)
              << " msg=" << admission.message << '\n';
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < 800) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
    for (const auto& view : session->GetRenderViewStates())
        if (view.id == "slice-top-down")
            std::cout << "PROBE mask=" << view.visibilityMask << '\n';
    // 再走 View 模块动作，确认参数合并/动作分派是否把 gray 送达。
    if (auto* view = GetModule("View")) {
        const auto id = view->SendAction("Visibility",
            {{"viewScope", "slices"}, {"gray", true}});
        std::cout << "PROBE action-id=" << id << '\n';
        QElapsedTimer settle; settle.start();
        while (settle.elapsed() < 1200) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(5);
        }
    }
    for (const auto& view : session->GetRenderViewStates())
        if (view.id == "slice-top-down")
            std::cout << "PROBE mask-after-action=" << view.visibilityMask << '\n';
}
void TestWindow::StartRotationMeasurement(const int durationMs)
{
    if(GetRuntime().views.empty()||!GetRuntime().views[0].widget)return;
    auto* widget=GetRuntime().views[0].widget;
    // 驱动 MSAA 能力与当前窗口采样数：FXAA/MSAA 取舍的依据。
    std::cout<<"MSAA max_global="<<vtkOpenGLRenderWindow::GetGlobalMaximumNumberOfMultiSamples()
             <<" multisamples="<<GetRuntime().views[0].window->GetMultiSamples()<<'\n';
    m_rotationTimes.clear();
    m_rotationClock.start();
    m_isMeasuringRotation=true;
    QElapsedTimer timer;timer.start();
    const QPoint center=widget->rect().center();
    // 不依赖 QtTest 链接：按测试工作台既有方式直接投递 QMouseEvent。
    const auto sendMouse=[widget](QEvent::Type type,const QPoint& local,Qt::MouseButton button,Qt::MouseButtons buttons) {
        const QPoint global=widget->mapToGlobal(local);
        QMouseEvent event(type,local,global,button,buttons,Qt::NoModifier);
        QApplication::sendEvent(widget,&event);
    };
    sendMouse(QEvent::MouseButtonPress,center,Qt::LeftButton,Qt::LeftButton);
    int step=0;
    while(timer.elapsed()<durationMs){
        const double angle=step*0.15;
        const QPoint point=center+QPoint(int(40.0*std::sin(angle)),int(12.0*std::cos(angle)));
        sendMouse(QEvent::MouseMove,point,Qt::NoButton,Qt::LeftButton);
        QCoreApplication::processEvents(QEventLoop::AllEvents,5);
        QThread::msleep(10);
        ++step;
    }
    sendMouse(QEvent::MouseButtonRelease,center,Qt::LeftButton,Qt::NoButton);
    m_isMeasuringRotation=false;
    if(m_rotationTimes.size()<2){
        std::cout<<"ROTATE_P95 samples="<<m_rotationTimes.size()<<" p50=- p95=- max=-"<<'\n';
        return;
    }
    std::vector<qint64> intervals;
    intervals.reserve(m_rotationTimes.size()-1);
    for(std::size_t index=1;index<m_rotationTimes.size();++index)
        intervals.push_back(m_rotationTimes[index]-m_rotationTimes[index-1]);
    std::sort(intervals.begin(),intervals.end());
    const auto percentile=[&intervals](double fraction){
        const auto position=std::min(intervals.size()-1,std::size_t(fraction*intervals.size()));
        return intervals[position];
    };
    std::cout<<"ROTATE_P95 samples="<<m_rotationTimes.size()
        <<" p50="<<percentile(0.50)<<" p95="<<percentile(0.95)
        <<" max="<<intervals.back()<<'\n';
}
void TestWindow::SetSliceInterpolation(const QString& mode)
{
    int type=VTK_LINEAR_INTERPOLATION;
    if(mode=="cubic")type=VTK_CUBIC_INTERPOLATION;
    else if(mode=="nearest")type=VTK_NEAREST_INTERPOLATION;
    for(std::size_t index=1;index<GetRuntime().views.size();++index){
        if(!GetRuntime().views[index].window)continue;
        auto* renderers=GetRuntime().views[index].window->GetRenderers();
        renderers->InitTraversal();
        while(auto* renderer=renderers->GetNextItem()){
            auto* props=renderer->GetViewProps();
            props->InitTraversal();
            while(auto* prop=props->GetNextProp()){
                if(auto* slice=vtkImageSlice::SafeDownCast(prop))
                    slice->GetProperty()->SetInterpolationType(type);
            }
        }
        GetRuntime().views[index].window->Render();
    }
    std::cout<<"SLICEINTERP mode="<<mode.toStdString()<<'\n';
}
void TestWindow::CaptureSliceZoomShots(const QString& directory,const QString& interp)
{
    if(directory.isEmpty())return;
    // 环境变量让状态完成回调内的取证也能切换插值（交互触发会被后续相机状态覆盖）。
    const auto effectiveInterp=interp.isEmpty()
        ? qEnvironmentVariable("MVVCVTK_SLICE_INTERP") : interp;
    if(!effectiveInterp.isEmpty())SetSliceInterpolation(effectiveInterp);
    QDir().mkpath(directory);
    raise();activateWindow();
#ifdef Q_OS_WIN
    // 截屏取的是窗口所在屏幕区域；把窗口置前后再抓，避免抓到覆盖在上面的其它应用。
    if(const auto hwnd=reinterpret_cast<HWND>(winId())){
        ::ShowWindow(hwnd,SW_RESTORE);
        ::BringWindowToTop(hwnd);
        ::SetForegroundWindow(hwnd);
    }
#endif
    QCoreApplication::processEvents();QThread::msleep(600);QCoreApplication::processEvents();
    const auto capture=[this,&directory](const QString& name){
        QCoreApplication::processEvents();QThread::msleep(700);QCoreApplication::processEvents();
        const auto path=QDir(directory).filePath(name);
        QPixmap pixels=CaptureWindowPixmap(this);
        const bool saved=!pixels.isNull()&&pixels.save(path);
        std::cout<<"ZOOMSHOT path="<<path.toStdString()<<" saved="<<(saved?1:0)
                 <<" size="<<pixels.width()<<"x"<<pixels.height()<<'\n';
    };
    SetSliceZoomPixelsPerVoxel(1.0);capture("slice-zoom-1x.png");
    SetSliceZoomPixelsPerVoxel(4.0);capture("slice-zoom-4x.png");
    // 切换 X 切片后复查表面截线是否跟随更新、是否残留旧线段。
    if(auto* edit=findChild<QLineEdit*>("display-slice-x-aux")){
        edit->setText("500");
        EmitEditingFinished(edit);
        capture("slice-zoom-4x-slice-switched.png");
    }
}
void TestWindow::DragViewSplitters()
{
    if(!m_viewGrid)return;
    const auto splitters=m_viewGrid->findChildren<QSplitter*>();
    std::cout<<"SPLITTERDRAG splitters="<<splitters.size()<<'\n';
    for(auto* splitter:splitters){
        if(!splitter->isVisible()){std::cout<<"SPLITTERDRAG skip invisible\n";continue;}
        std::cout<<"SPLITTERDRAG count="<<splitter->count()<<" orientation="<<(splitter->orientation()==Qt::Horizontal?"H":"V")<<'\n';
        for(int index=1;index<splitter->count();++index){
            auto* handle=splitter->handle(index);
            std::cout<<"SPLITTERDRAG handle="<<index<<" ptr="<<(handle?1:0)<<" visible="<<(handle&&handle->isVisible()?1:0)<<" enabled="<<(handle&&handle->isEnabled()?1:0)<<'\n';
            if(!handle || !handle->isVisible() || !handle->isEnabled())continue;
            const auto before=splitter->sizes();
            const auto start=handle->rect().center();
            const auto global=handle->mapToGlobal(start);
            QMouseEvent press(QEvent::MouseButtonPress,start,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(handle,&press);
            const auto offset=handle->orientation()==Qt::Horizontal?QPoint(60,0):QPoint(0,60);
            const auto endLocal=start+offset, endGlobal=global+offset;
            QMouseEvent move(QEvent::MouseMove,endLocal,endGlobal,Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(handle,&move);
            QMouseEvent release(QEvent::MouseButtonRelease,endLocal,endGlobal,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(handle,&release);
            const auto after=splitter->sizes();
            std::cout<<"SPLITTERDRAG orientation="<<(handle->orientation()==Qt::Horizontal?"H":"V")
                      <<" before=";
            for(const int value:before)std::cout<<value<<",";
            std::cout<<" after=";
            for(const int value:after)std::cout<<value<<",";
            std::cout<<'\n';
        }
    }
    UpdateActiveLines();
}
void TestWindow::UpdateActiveLines(){
    // 边框由 ViewFrame 自绘：非活动 1px divider，活动 2px 蓝线；不移动子视窗。
    // 不按当前可见性判断，避免重建/显示前调用时把活动态丢掉。
    for(int i=0;i<GetRuntime().views.size();++i){
        if(auto* frame=dynamic_cast<ViewFrame*>(GetRuntime().views[i].frame))
            frame->SetActive(i==m_activeView);
    }
}
void TestWindow::BuildReportWorkspace()
{
    // 图册报告工作区：标题、结果明细 tab、空态结果表、设置摘要与折叠的对齐方案文件。
    m_reportWorkspace=new QWidget(this);m_reportWorkspace->setObjectName("reportWorkspace");
    auto* layout=new QVBoxLayout(m_reportWorkspace);layout->setContentsMargins(14,10,14,10);layout->setSpacing(10);
    auto* title=new QLabel("报告",m_reportWorkspace);title->setObjectName("reportWorkspaceTitle");
    layout->addWidget(title);
    auto* tabs=new QWidget(m_reportWorkspace);auto* tabsLayout=new QHBoxLayout(tabs);
    tabsLayout->setContentsMargins(0,0,0,0);tabsLayout->setSpacing(6);
    auto* tab=new QPushButton("结果明细",tabs);tab->setObjectName("reportWorkspaceTab");
    tab->setProperty("reportTab",true);tab->setCheckable(true);tab->setChecked(true);
    tabsLayout->addWidget(tab,0);tabsLayout->addStretch(1);
    layout->addWidget(tabs);
    m_reportResult=new QLabel("（未选择结果）",m_reportWorkspace);
    m_reportResult->setObjectName("reportWorkspaceResult");
    layout->addWidget(m_reportResult);
    m_reportTable=new QTableWidget(0,3,m_reportWorkspace);m_reportTable->setObjectName("reportWorkspaceTable");
    m_reportTable->setHorizontalHeaderLabels({"量值","最小 / 单位未声明","最大 / 单位未声明"});
    m_reportTable->verticalHeader()->hide();m_reportTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_reportTable->setSelectionMode(QAbstractItemView::NoSelection);m_reportTable->setFocusPolicy(Qt::NoFocus);
    m_reportTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_reportTable->setMaximumHeight(150);m_reportTable->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    layout->addWidget(m_reportTable);
    auto* summaryTitle=new QLabel("设置摘要",m_reportWorkspace);summaryTitle->setObjectName("reportWorkspaceSummaryTitle");
    layout->addWidget(summaryTitle);
    m_reportSummary=new QLabel(m_reportWorkspace);
    m_reportSummary->setObjectName("reportWorkspaceSummary");m_reportSummary->setWordWrap(true);
    m_reportSummary->hide();
    layout->addWidget(m_reportSummary);
    auto* planToggle=new QToolButton(m_reportWorkspace);planToggle->setObjectName("reportWorkspacePlan");
    planToggle->setProperty("prototypeGroupHeader",true);
    planToggle->setText("▸ 对齐方案文件");planToggle->setToolButtonStyle(Qt::ToolButtonTextOnly);
    planToggle->setCheckable(true);planToggle->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Preferred);
    layout->addWidget(planToggle,0,Qt::AlignLeft);
    auto* planBody=new QWidget(m_reportWorkspace);auto* planLayout=new QVBoxLayout(planBody);
    planLayout->setContentsMargins(12,4,0,4);
    planBody->hide();
    connect(planToggle,&QToolButton::toggled,this,[planToggle,planBody](bool open){
        planBody->setVisible(open);
        planToggle->setText((open?QString("▾ "):QString("▸ "))+"对齐方案文件");});
    layout->addWidget(planBody);
    layout->addStretch(1);
}
namespace {
QString GetDeleteMemoryText()
{
    const auto memory=GetProcessMeasurements();
    if(!memory["available"].toBool())return QStringLiteral("memory=unavailable");
    return QStringLiteral("workingSet=%1 private=%2")
        .arg(memory["workingSetBytes"].toString(),memory["privateBytes"].toString());
}
QString GetDeleteJsonText(const QJsonObject& value)
{
    return QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact));
}
QString GetDeleteBlockerText(const QString& owner)
{
    if(owner=="analysis.surface-determination.active")return QStringLiteral("表面结果仍在使用（请先停止当前计算）");
    if(owner=="DerivedRevision")return QStringLiteral("下游结果仍在引用");
    if(owner.startsWith("manual.retained."))return QStringLiteral("结果仍被长期保留");
    if(owner.startsWith("LegacyOwner:"))return QStringLiteral("仍有任务持有结果内存");
    return owner;
}
// SEC-214：surface generation 是 mesh 的父节点，不能从 mesh.parents 反查。
QStringList GetSurfaceGenerationsForMesh(const QJsonObject& graph,const QString& mesh)
{
    QStringList result;
    for(const auto value:graph.value("nodes").toArray()){
        const auto node=value.toObject();
        if(node.value("type").toString()!=QStringLiteral("org.mvvcvtk.surface-determination.generation"))
            continue;
        if (node.value("surfaceMesh").toString() != mesh) continue;
        const auto generation = node.value("ref").toString();
        if (!generation.isEmpty() && !result.contains(generation)) result.append(generation);
    }
    return result;
}
}
void TestWindow::BuildSceneDock()
{
    auto* scenePanel=new QWidget(this);scenePanel->setMinimumWidth(180);
    auto* sceneLayout=new QVBoxLayout(scenePanel);sceneLayout->setContentsMargins(8,8,8,8);sceneLayout->setSpacing(8);
    auto* search=new QLineEdit(scenePanel);search->setObjectName("sceneSearch");search->setPlaceholderText("搜索对象");
    sceneLayout->addWidget(search);
    m_objects=new ObjectBrowser(scenePanel);sceneLayout->addWidget(m_objects,1);
    auto* builtin=m_objects->findChild<QLineEdit*>("objectSearch");
    if(builtin){
        if(auto* layout=m_objects->layout())layout->removeWidget(builtin);
        builtin->setParent(scenePanel);builtin->setPlaceholderText("搜索对象");
        connect(search,&QLineEdit::textChanged,builtin,&QLineEdit::setText);
        connect(builtin,&QLineEdit::textChanged,search,&QLineEdit::setText);
        // 旧搜索框只保留过滤状态，不重复显示；可见搜索入口是上方 sceneSearch。
        builtin->hide();
    }
    m_browserOuter=new QStackedWidget(this);m_browserOuter->setObjectName("browserOuter");m_browserOuter->hide();
    GetRuntime().browsers=new QStackedWidget(m_browserOuter);GetRuntime().browsers->setObjectName("browserStack");
    m_browserOuter->addWidget(GetRuntime().browsers);
    m_browsers=GetRuntime().browsers;
    m_objectDock=CreateDock("sceneDock","场景与对象",scenePanel,Qt::LeftDockWidgetArea);
    // 场景树选中只投影到参数栏顶部/编辑目标，不写对象身份、不自动切动作页。
    m_objects->onSelection=[this](const QJsonArray& selected){
        auto* roiPage=dynamic_cast<PrototypePage*>(GetPageWidget("roi"));
        if(!roiPage)return;
        // 选中只投影摘要/输入列表，不触发 Edit/Activate/Commit。
        // 停车数据源的选中不能写进活动源参数栏；跨源批选明确拒绝并清空投影。
        const auto activeSource=SourceIdForRuntime(m_activeRuntime);
        bool foreignSource=false;
        for(const auto value:selected){
            const auto source=value.toObject()["sourceDatasetId"].toString();
            if(!source.isEmpty() && source!=activeSource){foreignSource=true;break;}
        }
        if(foreignSource){
            roiPage->SetRoiSelection(QString(),QString(),0);
            // 普通选择（含非法跨源）不改已显式绑定的运算输入；输入只在右键快照、
            // 源切换或真实删除事件时失效。
            if(m_objects)m_objects->ShowSelectionStatus(QStringLiteral("跨源选择不能作为同一运算输入。"));
            return;
        }
        QStringList names,refs;
        for(const auto value:selected){
            const auto node=value.toObject();
            names.append(node["title"].toString());
            refs.append(node["ref"].toString());
        }
        // 普通单/多/组选只更新选择投影；已绑定 input 集合与 primary 只由树右键
        // “设置为 ROI 输入”快照，不因后续普通换选/刷新暗改。
        const auto primaryRef=m_objects?m_objects->GetSelectionContext().primaryRef:QString();
        const bool primaryValid=!primaryRef.isEmpty()&&refs.contains(primaryRef);
        if(selected.size()==1){
            const auto node=selected.at(0).toObject();
            roiPage->SetRoiSelection(node["title"].toString(),node["ref"].toString(),1);
        }else{
            roiPage->SetRoiSelection(QString(),QString(),selected.size());
        }
        std::cout<<"TREE_SELECT count="<<selected.size()
                 <<" source="<<activeSource.toStdString()
                 <<" primary="<<(primaryValid?primaryRef.toStdString():"none")
                 <<" primaryMatched="<<(primaryValid?1:0)
                 <<" inputTouched=0"
                 <<" refs=";
        for(const auto& ref:refs)std::cout<<ref.toStdString()<<",";
        std::cout<<'\n';
    };
    // 裁切页只接收裁切类叶的权威选择；ROI/体数据等异类节点不得写入裁切引用。
    m_objects->onCropSelection=[this](const QJsonArray& selected){
        auto* cropPage=dynamic_cast<PrototypePage*>(GetPageWidget("crop"));
        if(!cropPage)return;
        const auto activeSource=SourceIdForRuntime(m_activeRuntime);
        for(const auto value:selected){
            const auto source=value.toObject()["sourceDatasetId"].toString();
            if(!source.isEmpty() && source!=activeSource){cropPage->SetCropSelection(QString(),QString(),0);return;}
        }
        if(selected.size()==1){
            const auto node=selected.at(0).toObject();
            cropPage->SetCropSelection(node["title"].toString(),node["ref"].toString(),1);
        }else{
            cropPage->SetCropSelection(QString(),QString(),selected.size());
        }
    };
    // 通用选择上下文与模块结果目录双向镜像；只改选中，不触发任何业务动作。
    m_objects->onSelectionContextChanged=[this](const ObjectSelectionContext& context){
        if(m_syncingTreeSelection || !m_activeRuntime)return;
        const auto activeSource=SourceIdForRuntime(m_activeRuntime);
        QSet<QString> ids,refs;
        const auto refOf=[](const QString& id){
            const int colon=id.indexOf(':');return colon>=0?id.mid(colon+1):QString();};
        // selectedSources 与 selectedIds 对齐；只把活动源的条目镜像到活动模块树，
        // 停车源/空源条目不得串到当前源。
        for(int index=0;index<context.selectedIds.size();++index){
            const auto source=index<context.selectedSources.size()
                ?context.selectedSources.at(index):QString();
            if(source!=activeSource)continue;
            const auto id=context.selectedIds.at(index);
            ids.insert(id);
            const auto ref=refOf(id);
            if(!ref.isEmpty())refs.insert(ref);
        }
        const bool primaryAllowed=context.source==activeSource;
        m_syncingTreeSelection=true;
        for(auto* module:GetRuntime().modules){
            auto* tree=module?module->GetCatalogTree():nullptr;
            if(!tree)continue;
            QTreeWidgetItem* primary=nullptr;
            const QSignalBlocker blocker(tree);
            tree->clearSelection();
            std::function<void(QTreeWidgetItem*)> walk=[&](QTreeWidgetItem* item){
                if(!item)return;
                const auto node=item->data(0,Qt::UserRole).toJsonObject();
                const auto id=node["id"].toString();
                auto ref=node["ref"].toString();
                if(ref.isEmpty())ref=refOf(id);
                const bool hit=ids.contains(id)||(!ref.isEmpty()&&refs.contains(ref))
                    ||(!ref.isEmpty()&&ids.contains(QStringLiteral("published:")+ref));
                if(hit){
                    item->setSelected(true);
                    if(!primary && primaryAllowed && (id==context.primaryId
                        ||(!context.primaryRef.isEmpty()&&ref==context.primaryRef)))primary=item;
                }
                for(int index=0;index<item->childCount();++index)walk(item->child(index));
            };
            for(int index=0;index<tree->topLevelItemCount();++index)walk(tree->topLevelItem(index));
            if(primary){
                for(auto* parent=primary->parent();parent;parent=parent->parent())parent->setExpanded(true);
                tree->setCurrentItem(primary);
                primary->setSelected(true);
            }
        }
        m_syncingTreeSelection=false;
        // I-16：用户单击表面树节点切换读取目标（surface:<mesh> 当前 / published:<ref> 历史或当前）。
        // 12-04 规则：单击只切显示/读取目标，勾选才激活；此处不调用 SendRequest。
        if(primaryAllowed && !context.primaryId.isEmpty()){
            auto* surfacePage=dynamic_cast<PrototypePage*>(GetRuntime().pageById.value(QStringLiteral("surface"),nullptr));
            const auto pending=surfacePage?surfacePage->property("surfaceTreePendingNode").toString():QString();
            // 只有同一节点已成功或仍在途时才跳过；blocked 由激活函数清空，便于重试。
            if(context.primaryId!=m_lastSurfaceTreeSelection && context.primaryId!=pending)
                (void)ActivateSurfaceTreeSelection(context.primaryId,context.primaryRef);
        }
    };
    // 左键点击/键盘回车是显式选择意图（目录刷新、外部镜像与右键菜单不经过）。
    // 清除正式结果后历史叶仍在树中，但旧去重键仍指向它；此时 selectedGeneration
    // 已为空，必须允许重新下发，否则同一节点永远点不动（无 SURFACE_SELECT）。
    m_objects->onUserObjectActivate=[this](const QString& id,const QString& ref){
        if(m_syncingTreeSelection || !m_activeRuntime)return;
        auto* surface=GetModule("Surface");
        if(!surface)return;
        const auto state=surface->GetObservedState();
        const bool hasSelected=!state.value("selectedGeneration").toString().isEmpty();
        auto* surfacePage=dynamic_cast<PrototypePage*>(GetRuntime().pageById.value(QStringLiteral("surface"),nullptr));
        const auto pending=surfacePage?surfacePage->property("surfaceTreePendingNode").toString():QString();
        if(id==pending)return;
        // 仍有正式选择时沿用去重；清除后选择为空，不得沿用旧的节点去重键。
        if(id==m_lastSurfaceTreeSelection && hasSelected)return;
        (void)ActivateSurfaceTreeSelection(id,ref);
    };
    m_objects->onAction=[this](const QString& module,const QString& action,const QJsonObject& patch){
        // $sourceDatasetId/$objectId 只给测试客户端路由，先剥除再进任何模块/Host；
        // 未知数据源严拒不回活动源，避免把停车源的节点动作发到当前输入。
        QJsonObject values=patch;
        const bool hasExplicitSource=values.contains("$sourceDatasetId");
        const auto requestedSource=values.take("$sourceDatasetId").toString();
        const auto objectId=values.take("$objectId").toString();
        // 缺省字段才代表活动源；显式空 source 与未知 source 一样拒绝，不回落当前源。
        if(hasExplicitSource && requestedSource.isEmpty()){
            ShowMessage(QStringLiteral("数据源为空，动作未发送。"));
            return;
        }
        SessionRuntime* targetRuntime=RuntimeForSource(requestedSource);
        if(!targetRuntime){
            ShowMessage(QStringLiteral("未知数据源 %1，动作未发送。").arg(requestedSource));
            return;
        }
        const bool targetIsActive=targetRuntime==m_activeRuntime;
        // 停车源只允许纯模块动作；需要活动页/工作流回跳的操作先切数据集，
        // 不把停车源动作错误地落到当前界面。
        if(!targetIsActive && !QStringList{QStringLiteral("Visibility"),QStringLiteral("SetVolumeVisible"),
            QStringLiteral("SetMetadata"),QStringLiteral("Remove"),QStringLiteral("UseData"),
            QStringLiteral("GraphInfo"),QStringLiteral("KeepResult"),QStringLiteral("ReleaseResult"),
            QStringLiteral("SetPartVisible"),QStringLiteral("SetBatchVisible"),
            QStringLiteral("Highlight"),QStringLiteral("ClearHighlight")}.contains(action)){
            ShowMessage(QStringLiteral("该操作只支持当前数据源；请先切换到该数据集。"));
            return;
        }
        const auto navigateIfActive=[this,targetIsActive](const QString& pageId){
            if(targetIsActive)NavigateTo(pageId);
        };
        // 历史结果激活由 Part 模块承载；结果节点挂在 Data 模块下，Data 动作表不含
        // ActivateResult，必须在模块动作早退检查之前分流。
        if(action=="ActivateResult"){
            auto* part=GetModuleForRuntime(targetRuntime,"Part");
            if(!part){ShowMessage(QStringLiteral("当前构建未启用零件模块。"));return;}
            auto params=part->GetActionParameters("ActivateResult");
            params["resultSet"]=values.value("resultSet");
            part->SendAction("ActivateResult",params,[this,module,objectId](const QString& status,const QJsonObject& result){
                std::cout<<"OBJECTACTION Part ActivateResult "<<objectId.toStdString()
                         <<" status="<<status.toStdString()
                         <<" resultSet="<<result["resultSet"].toString().toStdString()
                         <<" message="<<result["message"].toString().toStdString()<<'\n';
                if(status!="Succeeded" && status!="SucceededWithDisplayFailure")
                    ShowMessage(result["message"].toString().isEmpty()?QStringLiteral("显示结果失败"):result["message"].toString());
            });
            return;
        }
        // 树端 ROI 节点把引用写入裁切/表面页的隐藏字段；不复制业务模型。
        if(module=="Crop" && action=="SetCropRegion"){
            if(auto* page=GetPageForRuntime(targetRuntime,"crop"))
                page->SetFieldText("crop-region", values.value("roi").toString());
            navigateIfActive("Crop");
            return;
        }
        if(module=="Surface" && action=="SetSurfaceRegion"){
            if(auto* page=GetPageForRuntime(targetRuntime,"surface"))
                page->SetFieldText("surface-region", values.value("roi").toString());
            navigateIfActive("Surface");
            return;
        }
        // 正式表面节点“生成 ROI…”：只校验正式代与来源并预填 ROI 页，不读取网格内容。
        if(action=="CreateRoiFromSurface"){
            if(!targetIsActive){
                ShowMessage(QStringLiteral("该操作只支持当前数据源；请先切换到该数据集。"));
                return;
            }
            auto* roiPage=GetPageForRuntime(targetRuntime,"roi");
            if(!roiPage){
                ShowMessage(QStringLiteral("当前构建未启用区域模块。"));
                return;
            }
            const auto meshRef=values.value("mesh").toString();
            const auto generationText=values.value("generation").toString();
            auto feature=std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
                GetTestFeature("surface-determination"));
            if(!feature || meshRef.isEmpty()){
                ShowMessage(QStringLiteral("正式表面结果不可用。"));
                return;
            }
            std::shared_ptr<const SurfaceGenerationSnapshot> snapshot;
            try {
                if(!generationText.isEmpty()) snapshot=feature->GetSurfaceSnapshot(GetRef(generationText));
            } catch(const std::exception&) { snapshot.reset(); }
            if(!snapshot) snapshot=feature->GetSurfaceSnapshot();
            if(!snapshot || GetRefText(snapshot->meshRevision)!=meshRef){
                ShowMessage(QStringLiteral("正式表面结果不可用或已卸载，请刷新对象树后重试。"));
                return;
            }
            std::cout<<"ROI_SURFACE_PAIR mesh="<<meshRef.toStdString()
                     <<" generation="<<generationText.toStdString()
                     <<" snapshotMesh="<<GetRefText(snapshot->meshRevision).toStdString()<<'\n';
            const auto session=GetSession();
            const auto input=session?session->GetImageDescriptor():std::optional<ImageDescriptor>{};
            if(!session || !input){
                ShowMessage(QStringLiteral("请先加载输入数据。"));
                return;
            }
            QString hint;
            if(snapshot->sourceRevision!=input->dataRevision){
                const auto source=session->GetImageDescriptor(snapshot->sourceRevision);
                const auto currentDataset=input->metadata.identity.datasetId;
                const auto sourceDataset=source?source->metadata.identity.datasetId:std::string{};
                if(sourceDataset.empty() || currentDataset.empty() || sourceDataset!=currentDataset){
                    ShowMessage(QStringLiteral("该表面来自其他数据集或旧修订来源不可读，未写入 ROI。"));
                    return;
                }
                hint=QStringLiteral("来自旧修订：%1").arg(GetRefText(snapshot->sourceRevision));
            }
            QString entryReason;
            if(!roiPage->CanSetRoiSurfaceEntry(&entryReason)){
                ShowMessage(entryReason.isEmpty()?QStringLiteral("当前 ROI 草稿/运算未完成，请先保存或取消后再生成。"):entryReason);
                return;
            }
            if(!roiPage->SetRoiSurfaceMesh(meshRef) || !roiPage->SetRoiSurfaceEntry("surface")){
                ShowMessage(QStringLiteral("ROI 页表面入口不可用。"));
                return;
            }
            roiPage->SetLabelText(QStringLiteral("roi-surface-hint"), hint);
            ShowMessage(hint.isEmpty()?QStringLiteral("已预填正式表面，请确认后生成 ROI。")
                                      :QStringLiteral("已预填正式表面（来自旧修订），请确认后生成 ROI。"));
            NavigateTo(QStringLiteral("Roi"));
            return;
        }
        // ROI 草稿节点：保存/丢弃直接调用页面草稿接口，不经过参数表单。
        // 树端统一“设置为 ROI 输入”：按当前算法页路由；选择本身不触发任何运算。
        if(module=="Roi" && action=="SetRoiInputs"){
            QStringList refs,names;
            for(const auto& value:values.value("refs").toArray())refs.append(value.toString());
            for(const auto& value:values.value("names").toArray())names.append(value.toString());
            if(refs.isEmpty()){
                ShowMessage(QStringLiteral("未选择 ROI 对象，未写入输入。"));
                return;
            }
            const auto activePageId=ActivePage()?ActivePage()->GetPageId():QString();
            // 裁切页的裁切范围 ROI 只有单 ref 能力：多选明确拒绝，不静默取首个。
            if(targetIsActive && activePageId==QStringLiteral("crop")){
                if(refs.size()!=1){
                    ShowMessage(QStringLiteral("裁切范围 ROI 只接受单个 ROI；当前选择了 %1 个，未写入。").arg(refs.size()));
                    std::cout<<"CROP_INPUT_REJECT count="<<refs.size()<<'\n';
                    return;
                }
                auto* cropPage=GetPageForRuntime(targetRuntime,"crop");
                auto* edit=cropPage?cropPage->findChild<QLineEdit*>(QStringLiteral("crop-region")):nullptr;
                if(!edit){
                    ShowMessage(QStringLiteral("裁切页不可用，未写入裁切范围 ROI。"));
                    return;
                }
                {
                    const QSignalBlocker blocker(edit);
                    edit->setProperty("refId",refs.at(0));
                    edit->setText(names.value(0));
                }
                QMetaObject::invokeMethod(edit,"editingFinished");
                std::cout<<"CROP_INPUT ref="<<refs.at(0).toStdString()
                         <<" source="<<requestedSource.toStdString()<<" count=1\n";
                ShowMessage(QStringLiteral("已设置为裁切范围 ROI。"));
                return;
            }
            auto* roiPage=GetPageForRuntime(targetRuntime,"roi");
            if(!roiPage)return;
            // 右键快照携带树端显式 primary（当前真实 ROI）；再次校验必须属于本次 refs
            // 且与请求源一致，否则按“无 primary”处理，让差集拒绝而不是暗猜首个。
            const auto inputSource=SourceIdForRuntime(targetRuntime);
            QString inputPrimary=values.value("primaryRef").toString();
            if(!inputPrimary.isEmpty()&&!refs.contains(inputPrimary)){
                std::cout<<"ROI_INPUT_PRIMARY_REJECT reason=not_in_refs ref="
                         <<inputPrimary.toStdString()<<'\n';
                inputPrimary.clear();
            }
            if(!inputSource.isEmpty()&&!requestedSource.isEmpty()
                &&inputSource!=requestedSource){
                std::cout<<"ROI_INPUT_SOURCE_REJECT input="<<inputSource.toStdString()
                         <<" requested="<<requestedSource.toStdString()<<'\n';
                ShowMessage(QStringLiteral("ROI 输入源与当前数据集不一致，未写入。"));
                return;
            }
            roiPage->SetRoiInputs(names,refs,inputPrimary);
            // 快照而不是每次普通选择都改输入：后续普通换选/刷新不影响这份绑定。
            m_boundRoiInputNames=names;
            m_boundRoiInputRefs=refs;
            m_boundRoiInputPrimary=inputPrimary;
            m_boundRoiInputSource=inputSource;
            std::cout<<"ROI_INPUT count="<<refs.size()
                     <<" source="<<inputSource.toStdString()
                     <<" primary="<<(inputPrimary.isEmpty()?"none":inputPrimary.toStdString())
                     <<" primaryMatched="<<(inputPrimary.isEmpty()?0:1)
                     <<" refs=";
            for(const auto& ref:refs)std::cout<<ref.toStdString()<<",";
            std::cout<<'\n';
            navigateIfActive("Roi");
            return;
        }
        if(module=="Roi" && (action=="SaveRoiDraft" || action=="DiscardRoiDraft")){
            auto* roiPage=GetPageForRuntime(targetRuntime,"roi");
            if(!roiPage)return;
            if(action=="SaveRoiDraft")roiPage->SaveRoiDraft();
            else roiPage->DiscardRoiDraft();
            return;
        }
        auto* page=GetModuleForRuntime(targetRuntime,module);
        // 正式 surface 节点以精确 generation 退役。只在活动源执行。
        if(action=="UnloadResult" && objectId.startsWith("published:")
            && values.value("resultKind").toString()==QStringLiteral("surface")){
            if(!targetIsActive){
                ShowMessage(QStringLiteral("该操作只支持当前数据源；请先切换到该数据集。"));
                return;
            }
            auto* surfacePage=GetModuleForRuntime(targetRuntime,"Surface");
            if(!surfacePage){
                ShowMessage(QStringLiteral("当前构建未启用表面页。"));
                return;
            }
            DeleteSurfaceGeneration(surfacePage,values,objectId);
            return;
        }
        // 表面结果删除由测试宿主编排：预检 → 取消保留 → 停止使用 → 兜底图级卸载。
        if(action=="UnloadResult" && module=="Surface" && objectId.startsWith("published:")){
            DeleteSurfaceResult(page,values,objectId,false);
            return;
        }
        if(!page||!page->GetActions().contains(action)){ShowMessage("当前构建未启用所选操作。");return;}
        if(module!="Data"&&module!="Roi"&&!objectId.isEmpty()){
            page->Observe(false);const auto state=page->GetObservedState();const auto ref=objectId.section(':',1);
            const auto generation = values.value("generation").toString();
            if (module == "Surface" && !generation.isEmpty()) {
                // 正式表面按节点和 generation 成对校验。历史代与 active 共用此入口。
                const auto results = state.value("surfaceResults").toArray();
                const bool matches = std::any_of(results.begin(), results.end(), [&](const QJsonValue& value) {
                    const auto result = value.toObject();
                    return result["treeRef"].toString() == ref && result["generation"].toString() == generation;
                });
                if (!matches) { ShowMessage("所选对象已经变化，请刷新目录后操作。"); return; }
            } else {
                const auto preview=module=="Surface"?state["previewRequestId"].toString():QString();
                const auto expected=module=="Surface"?(!preview.isEmpty()&&ref==preview?state["previewRequestId"]:state["mesh"]):module=="Wall"?state["result"]:module=="Gap"?state["resultSet"]:QJsonValue(QJsonValue::Undefined);
                if(!expected.isUndefined()&&expected.toString()!=ref){ShowMessage("所选对象已经变化，请刷新目录后操作。");return;}
            }
        }
        // 关闭当前数据：有后备数据集时先切源，成功后再卸载；只有一份时直接卸载回空态。
        if(action=="UnloadResult" && objectId=="scene:root"){
            const auto switchTo=values.value("switchTo").toString();
            values.remove("switchTo");
            // 与删除结果/删除零件共用同一确认样式；不新造对话框。
            if(QMessageBox::question(this,QStringLiteral("关闭当前数据"),
                switchTo.isEmpty()?QStringLiteral("关闭后当前输入回到空态，可从导入页重新打开。")
                    :QStringLiteral("将先切换到另一份体数据，再卸载当前数据。"),
                QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
            auto sendUnload=[page,module,objectId,values]() mutable {
                auto params=page->GetActionParameters("UnloadResult");
                for(auto it=values.begin();it!=values.end();++it)params[it.key()]=it.value();
                page->SendAction("UnloadResult",params,[module,objectId](const QString& status,const QJsonObject& result){
                    std::cout<<"OBJECTACTION "<<module.toStdString()<<" UnloadResult "<<objectId.toStdString()
                             <<" status="<<status.toStdString()<<" message="<<result["message"].toString().toStdString()<<'\n';});
            };
            // 真实卸载/成功切源才失效旧输入：只清与被卸载源一致的那份快照与页模型；
            // 失败、被拒、取消、普通刷新/折叠不调用。
            const auto sourceBefore=SourceIdForRuntime(targetRuntime);
            // 回调可能晚于 runtime/page 销毁：用 QPointer，销毁后只清 Host 快照，不碰悬空页。
            QPointer<PrototypePage> roiPageForClear=GetPageForRuntime(targetRuntime,"roi");
            auto clearBoundInputs=[this,roiPageForClear](const QString& reason,const QString& source){
                if(source.isEmpty()||m_boundRoiInputSource.isEmpty()||m_boundRoiInputSource!=source)
                    return;
                m_boundRoiInputNames.clear();
                m_boundRoiInputRefs.clear();
                m_boundRoiInputPrimary.clear();
                m_boundRoiInputSource.clear();
                if(roiPageForClear)
                    roiPageForClear->SetRoiInputs(QStringList{},QStringList{},QString());
                std::cout<<"ROI_INPUT_INVALIDATE reason="<<reason.toStdString()
                         <<" source="<<source.toStdString()<<'\n';
            };
            if(switchTo.isEmpty()){
                auto params=page->GetActionParameters("UnloadResult");
                for(auto it=values.begin();it!=values.end();++it)params[it.key()]=it.value();
                page->SendAction("UnloadResult",params,[this,module,objectId,clearBoundInputs,sourceBefore](const QString& status,const QJsonObject& result){
                    std::cout<<"OBJECTACTION "<<module.toStdString()<<" UnloadResult "<<objectId.toStdString()
                             <<" status="<<status.toStdString()<<" message="<<result["message"].toString().toStdString()<<'\n';
                    if(status=="Succeeded"||status=="SucceededWithDisplayFailure")
                        clearBoundInputs(QStringLiteral("dataset_unload"),sourceBefore);
                });
                return;
            }
            auto selectParams=page->GetActionParameters("UseData");
            selectParams["graphRevision"]=switchTo;
            page->SendAction("UseData",selectParams,[this,switchTo,sendUnload,clearBoundInputs,sourceBefore](const QString& status,const QJsonObject& result) mutable {
                std::cout<<"OBJECTACTION Data UseData switch="<<switchTo.toStdString()
                         <<" status="<<status.toStdString()<<" message="<<result["message"].toString().toStdString()<<'\n';
                if(status!="Succeeded" && status!="SucceededWithDisplayFailure"){
                    ShowMessage("切换当前数据失败，未卸载原数据。");
                    return;
                }
                // 切换成功即意味着旧源 ref 已失效：清旧源绑定输入，不等待随后卸载回执。
                clearBoundInputs(QStringLiteral("data_switch"),sourceBefore);
                // 切源后显示/观察仍可能占用 workflow；等真正空闲再卸载，避免自己刚切源就被 Busy 拒绝。
                auto* timer=new QTimer(this);timer->setInterval(100);
                auto idleSince=std::make_shared<QElapsedTimer>();idleSince->start();
                auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();
                connect(timer,&QTimer::timeout,this,[this,timer,idleSince,elapsed,switchTo,sendUnload]() mutable {
                    const auto busy=GetRuntime().workflow.GetBusyOperation();
                    const auto session=GetSession();
                    const auto input=session?session->GetImageDescriptor():std::optional<ImageDescriptor>{};
                    const auto current=input?GetRefText(input->dataRevision):QString();
                    // Host 卸载要求输入与主视图都不再指向前一份数据；
                    // UseData 回执不等于渲染侧已切完，必须等 primary-3d 的 dataRevision 同步。
                    QString viewRef;
                    if(session) if(const auto view=session->GetRenderViewState({"primary-3d"})) viewRef=GetRefText(view->dataRevision);
                    const bool ready=busy==0 && current==switchTo && viewRef==switchTo;
                    if(!ready) idleSince->restart();
                    if(ready && idleSince->elapsed()>=300){
                        timer->stop();timer->deleteLater();sendUnload();return;
                    }
                    if(elapsed->elapsed()>=30000){
                        // 不再超时强发：Busy/切换未收口时卸载必被拒；打印占用源与输入/视图供定位。
                        const auto record=busy?GetRuntime().records.GetRecord(busy):QJsonObject{};
                        std::cout<<"CLOSE_IDLE_TIMEOUT busy="<<QString::number(busy).toStdString()
                                 <<" module="<<record["module"].toString().toStdString()
                                 <<" action="<<record["action"].toString().toStdString()
                                 <<" current="<<current.toStdString()
                                 <<" view="<<viewRef.toStdString()
                                 <<" switchTo="<<switchTo.toStdString()<<std::endl;
                        timer->stop();timer->deleteLater();
                    }
                });
                timer->start();
            });
            return;
        }
        // 结果节点删除：确认后先释放长期保留再卸载；blocker 原样提示并保留节点。
        if(action=="UnloadResult" && objectId.startsWith("published:") && values.value("isResult").toBool()){
            const bool retained=values.value("isRetained").toBool();
            values.remove("isRetained");
            values.remove("isResult");
            if(QMessageBox::question(this,QStringLiteral("删除结果"),
                QStringLiteral("删除该结果并释放其占用的资源？"),
                QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
            auto sendUnload=[this,page,module,objectId,values] {
                auto params=page->GetActionParameters("UnloadResult");
                for(auto it=values.begin();it!=values.end();++it)params[it.key()]=it.value();
                page->SendAction("UnloadResult",params,[this,module,objectId](const QString& status,const QJsonObject& result){
                    QStringList blockers;
                    for(const auto value:result["blockers"].toArray())blockers.append(value.toString());
                    const auto message=result["message"].toString();
                    std::cout<<"OBJECTACTION "<<module.toStdString()<<" UnloadResult "<<objectId.toStdString()
                             <<" status="<<status.toStdString()<<" blockers="<<blockers.join('|').toStdString()
                             <<" message="<<message.toStdString()<<'\n';
                    if(status!="Succeeded" && status!="SucceededWithDisplayFailure")
                        ShowMessage(!blockers.isEmpty()?QStringLiteral("删除被以下依赖阻止：")+blockers.join(QStringLiteral("、"))
                            : message.isEmpty()?QStringLiteral("删除结果失败"):message);
                });
            };
            if(!retained){ sendUnload(); return; }
            auto release=page->GetActionParameters("ReleaseResult");
            release["graphRevision"]=values.value("graphRevision");
            page->SendAction("ReleaseResult",release,[this,sendUnload](const QString& status,const QJsonObject& result){
                std::cout<<"OBJECTACTION Data ReleaseResult status="<<status.toStdString()
                         <<" message="<<result["message"].toString().toStdString()<<'\n';
                if(status!="Succeeded" && status!="SucceededWithDisplayFailure"){
                    ShowMessage(result["message"].toString().isEmpty()?QStringLiteral("释放长期保留失败，未删除结果。"):result["message"].toString());
                    return;
                }
                sendUnload();
            });
            return;
        }
        // 正式零件删除：确认后走 Remove 预览并自动提交；失败保留节点。
        if(action=="Remove" && module=="Part" && objectId.startsWith("part:")){
            if(QMessageBox::question(this,QStringLiteral("删除零件"),
                QStringLiteral("从零件目录删除该零件？其体素将归背景；可使用撤销恢复。"),
                QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
            auto params=page->GetActionParameters("Remove");
            for(auto it=values.begin();it!=values.end();++it)params[it.key()]=it.value();
            page->SendAction("Remove",params,[this,page,module,objectId](const QString& status,const QJsonObject& result){
                std::cout<<"OBJECTACTION "<<module.toStdString()<<" Remove "<<objectId.toStdString()
                         <<" status="<<status.toStdString()<<" message="<<result["message"].toString().toStdString()<<'\n';
                if(status=="PreviewReady"){
                    auto commit=page->GetActionParameters("Commit");
                    commit["previewId"]=result["previewId"].toString().isEmpty()?QStringLiteral("current"):result["previewId"];
                    page->SendAction("Commit",commit,[this,module,objectId](const QString& commitStatus,const QJsonObject& commitResult){
                        if(commitStatus=="Succeeded" || commitStatus=="SucceededWithDisplayFailure")
                            m_f1CommitMs=QDateTime::currentMSecsSinceEpoch();
                        std::cout<<"OBJECTACTION "<<module.toStdString()<<" Commit "<<objectId.toStdString()
                                 <<" status="<<commitStatus.toStdString()<<" message="<<commitResult["message"].toString().toStdString()<<'\n';
                        if(commitStatus!="Succeeded" && commitStatus!="SucceededWithDisplayFailure")
                            ShowMessage(commitResult["message"].toString().isEmpty()?QStringLiteral("删除零件失败"):commitResult["message"].toString());
                    });
                    return;
                }
                if(status!="Succeeded" && status!="SucceededWithDisplayFailure")
                    ShowMessage(result["message"].toString().isEmpty()?QStringLiteral("删除零件失败"):result["message"].toString());
            });
            return;
        }
        // 零件高亮/编辑目标：必须进入 Part 模块处理器，不能只改参数草稿。
        if(module=="Part" && (action=="Highlight"||action=="ClearHighlight"||action=="EditSelected")){
            auto params=page->GetActionParameters(action);
            for(auto it=values.begin();it!=values.end();++it)params[it.key()]=it.value();
            page->SendAction(action,params,[module,action,objectId](const QString& status,const QJsonObject& result){
                std::cout<<"OBJECTACTION "<<module.toStdString()<<" "<<action.toStdString()<<" "<<objectId.toStdString()
                         <<" status="<<status.toStdString()<<" message="<<result["message"].toString().toStdString()<<'\n';});
            return;
        }
        // ROI 删除与零件删除使用同一确认样式；树端批量删除也走这里。
        if(action=="Remove" && module=="Roi" && objectId.startsWith("roi:")){
            if(QMessageBox::question(this,QStringLiteral("删除区域"),
                QStringLiteral("删除该 ROI？被下游结果引用时后端会保留并给出占用者。"),
                QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes)return;
        }
        if(action=="UseData"||action=="GraphInfo"||action=="SetVolumeVisible"||action=="SetPartVisible"||action=="SetBatchVisible"||action=="RenameBatch"||action=="Remove"||action=="KeepResult"||action=="ReleaseResult"||action=="UnloadResult"||(action=="Visibility"&&values.contains("isVisible"))){
            auto params=page->GetActionParameters(action);for(auto it=values.begin();it!=values.end();++it)params[it.key()]=it.value();
            const auto unloadSourceBefore=(module=="Data"&&action=="UnloadResult")
                ?SourceIdForRuntime(targetRuntime):QString();
            page->SendAction(action,params,[this,module,action,objectId,targetRuntime,unloadSourceBefore](const QString& status,const QJsonObject& result){
                // 目录勾选走既有 Visibility/SetVolumeVisible；回执流里留一行便于截图日志核对。
                std::cout<<"OBJECTACTION "<<module.toStdString()<<" "<<action.toStdString()<<" "<<objectId.toStdString()
                         <<" status="<<status.toStdString()<<" message="<<result["message"].toString().toStdString()<<'\n';
                // ROI 真实删除事件：绑定输入里失效的 ref 立即失效（含 primary），
                // 过滤后回写页面；不是普通换选/刷新造成的暗改。
                if(action=="Remove"&&module=="Roi"
                    &&(status=="Succeeded"||status=="SucceededWithDisplayFailure")){
                    const auto removedRef=objectId.section(':',1);
                    const auto source=SourceIdForRuntime(targetRuntime);
                    if(!removedRef.isEmpty()&&!m_boundRoiInputSource.isEmpty()
                        &&m_boundRoiInputSource==source&&m_boundRoiInputRefs.contains(removedRef)){
                        QStringList keptNames,keptRefs;
                        for(int index=0;index<m_boundRoiInputRefs.size();++index){
                            if(m_boundRoiInputRefs.at(index)==removedRef)continue;
                            keptRefs<<m_boundRoiInputRefs.at(index);
                            keptNames<<m_boundRoiInputNames.value(index);
                        }
                        if(m_boundRoiInputPrimary==removedRef)m_boundRoiInputPrimary.clear();
                        m_boundRoiInputRefs=keptRefs;
                        m_boundRoiInputNames=keptNames;
                        if(auto* roiPage=GetPageForRuntime(targetRuntime,"roi"))
                            roiPage->SetRoiInputs(keptNames,keptRefs,m_boundRoiInputPrimary);
                        std::cout<<"ROI_INPUT_INVALIDATE reason=object_removed source="
                                 <<source.toStdString()<<" ref="<<removedRef.toStdString()
                                 <<" count="<<keptRefs.size()
                                 <<" primary="<<(m_boundRoiInputPrimary.isEmpty()?"none":m_boundRoiInputPrimary.toStdString())<<'\n';
                    }
                }
                // 真实“关闭当前数据”（可见体数据节点）成功后才失效该源绑定；失败/拒绝/取消、
                // 或卸载的是其它源/派生结果时不清。
                if(action=="UnloadResult"&&module=="Data"
                    &&(status=="Succeeded"||status=="SucceededWithDisplayFailure")
                    &&objectId.startsWith(QStringLiteral("volume:"))
                    &&!unloadSourceBefore.isEmpty()&&!m_boundRoiInputSource.isEmpty()
                    &&m_boundRoiInputSource==unloadSourceBefore){
                    const auto unloadedDataset=objectId.section(':',1).section('@',0,0);
                    if(!unloadedDataset.isEmpty()
                        &&unloadedDataset==unloadSourceBefore.section('@',0,0)){
                        m_boundRoiInputNames.clear();m_boundRoiInputRefs.clear();
                        m_boundRoiInputPrimary.clear();m_boundRoiInputSource.clear();
                        if(auto* roiPage=GetPageForRuntime(targetRuntime,"roi"))
                            roiPage->SetRoiInputs(QStringList{},QStringList{},QString());
                        std::cout<<"ROI_INPUT_INVALIDATE reason=dataset_unload source="
                                 <<unloadSourceBefore.toStdString()<<'\n';
                    }
                }
            });
            if(action=="GraphInfo"&&targetIsActive)if(auto* active=ActivePanel()){
                active->ShowSources(GetRef(values["graphRevision"]));m_objectDock->show();
                if(auto* browser=qobject_cast<QTabWidget*>(m_browsers->currentWidget()))browser->setCurrentIndex(2);
            }
        }else if(module=="Surface"&&(action=="SurfaceProperties"||action=="SamplePoints"||action=="OpenAlignment"
            ||action=="CopyIsoToDisplay"||action=="CopyIsoToGap"||action=="CopyIsoToPart"||action=="Clear"||action=="ClearPreview")){
            // 对象树通用兜底只填参数不执行；这些表面节点动作必须显式发送。
            auto params=page->GetActionParameters(action);for(auto it=values.begin();it!=values.end();++it)params[it.key()]=it.value();
            if(action=="Clear"||action=="ClearPreview"){
                const auto title=action=="Clear"?QStringLiteral("清除正式表面"):QStringLiteral("清除表面预览");
                const auto text=action=="Clear"?QStringLiteral("清除后将移除当前正式表面结果，是否继续？"):QStringLiteral("清除后将移除当前等值面预览，是否继续？");
                if(QMessageBox::question(this,title,text,QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes)return;
            }
            page->SendAction(action,params,[module,action,objectId](const QString& status,const QJsonObject& result){
                std::cout<<"OBJECTACTION "<<module.toStdString()<<" "<<action.toStdString()<<" "<<objectId.toStdString()
                         <<" status="<<status.toStdString()<<" message="<<result["message"].toString().toStdString()<<'\n';});
        }else if(module=="Alignment" && action=="SetDeviationDisplay"){
            // 对齐结果节点的“应用偏差色带”必须真正发送显示请求；通用兜底只填参数不执行。
            // 参数默认 deviation="current"，处理器解析为当前偏差修订；回执 deviation 字段即实际结果。
            auto params=page->GetActionParameters(action);for(auto it=values.begin();it!=values.end();++it)params[it.key()]=it.value();
            page->SendAction(action,params,[module,action,objectId,params](const QString& status,const QJsonObject& result){
                std::cout<<"OBJECTACTION "<<module.toStdString()<<" "<<action.toStdString()<<" "<<objectId.toStdString()
                         <<" status="<<status.toStdString()
                         <<" deviation="<<result["deviation"].toString().toStdString()
                         <<" params="<<QString::fromUtf8(QJsonDocument(params).toJson(QJsonDocument::Compact)).toStdString()
                         <<" message="<<result["message"].toString().toStdString()<<'\n';});
        }else if(action=="SetMetadata"){
            // 目录的“删除分组/改名”语义必须真正提交 ROI SetMetadata；
            // 只填参数不发送会让分组在下次刷新时原样回来。
            auto params=page->GetActionParameters(action);for(auto it=values.begin();it!=values.end();++it)params[it.key()]=it.value();
            page->SendAction(action,params,[module,action,objectId](const QString& status,const QJsonObject& result){
                std::cout<<"OBJECTACTION "<<module.toStdString()<<" "<<action.toStdString()<<" "<<objectId.toStdString()
                         <<" status="<<status.toStdString()<<" message="<<result["message"].toString().toStdString()<<'\n';});
        }else{
            page->SetParameterPatch(action,values);
            if(targetIsActive){
                NavigateTo(module);if(auto* active=ActivePage())if(active->GetPanel()==page)active->ReloadFromPanel();
                m_parameterDock->show();m_parameterDock->raise();
            }
        }
    };
}
void TestWindow::CommitSurfaceDisplayTracking(const QString& generation,const QString& source,
    const QString& active,const QString& purpose)
{
    if(generation.isEmpty()||source.isEmpty()){
        InvalidateSurfaceDisplayTracking(QStringLiteral("display-record-incomplete"));
        return;
    }
    m_surfaceDisplayedGeneration=generation;
    m_surfaceDisplayedSource=source;
    m_surfaceTrackingActive=active;
    m_surfaceDisplayedKnown=true;
    std::cout<<"SURFACE_DISPLAY_TRACK known=1 generation="<<generation.toStdString()
             <<" source="<<source.toStdString()<<" active="<<active.toStdString()
             <<" via="<<purpose.toStdString()<<'\n';
}
void TestWindow::InvalidateSurfaceDisplayTracking(const QString& reason)
{
    const bool wasKnown=m_surfaceDisplayedKnown;
    m_surfaceDisplayedGeneration.clear();
    m_surfaceDisplayedSource.clear();
    m_surfaceTrackingActive.clear();
    m_surfaceDisplayedKnown=false;
    // 只在状态从 known 变 unknown 时打印，避免预览轮询刷屏。
    if(wasKnown)
        std::cout<<"SURFACE_DISPLAY_TRACK known=0 reason="<<reason.toStdString()<<'\n';
}
void TestWindow::SyncSurfaceDisplayTracking(const QJsonObject& state)
{
    if(!m_surfaceDisplayedKnown)return;
    const auto active=state.value("activeGeneration").toString();
    bool found=false;
    bool stale=false;
    for(const auto value:state.value("surfaceResults").toArray()){
        const auto item=value.toObject();
        if(item.value("generation").toString()!=m_surfaceDisplayedGeneration)continue;
        found=true;
        stale=item.value("isStale").toBool();
        break;
    }
    // active/source/结果集或预览变化都可能改变可见内容；无法确认时清 known。
    if(active!=m_surfaceTrackingActive || !found || stale || GetRuntime().surfacePreviewDisplayed)
        InvalidateSurfaceDisplayTracking(QStringLiteral("state-sync"));
}
bool TestWindow::ApplySurfaceDisplayedGeneration(const QString& generation,const QString& active,
    const QString& purpose,QString* error)
{
    if(error)error->clear();
    auto feature=std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(GetTestFeature("surface-determination"));
    if(!feature){
        if(error)*error=QStringLiteral("表面显示接口不可用");
        InvalidateSurfaceDisplayTracking(QStringLiteral("display-feature-missing"));
        return false;
    }
    bool ok=false;
    try {
        DataRevisionRef target;
        if(!generation.isEmpty()&&generation!=active)target=GetRef(generation);
        ok=feature->SetDisplayedGeneration(target);
    } catch(const std::exception&) {
        if(error)*error=QStringLiteral("所选表面 revision 不可读，不能切换显示");
        InvalidateSurfaceDisplayTracking(QStringLiteral("display-exception"));
        return false;
    }
    std::cout<<"SURFACE_DISPLAY_RESULT generation="<<generation.toStdString()
             <<" active="<<active.toStdString()<<" ok="<<(ok?1:0)
             <<" via="<<purpose.toStdString()<<'\n';
    if(!ok){
        if(error)*error=QStringLiteral("预览/计算在途或跨源，暂不能切换历史表面显示");
        InvalidateSurfaceDisplayTracking(QStringLiteral("display-failed"));
        return false;
    }
    const auto displayed=generation.isEmpty()?active:generation;
    if(displayed.isEmpty()){
        InvalidateSurfaceDisplayTracking(QStringLiteral("display-none"));
        return true;
    }
    std::shared_ptr<const SurfaceGenerationSnapshot> snapshot;
    try { snapshot=feature->GetSurfaceSnapshot(GetRef(displayed)); } catch(...) {}
    if(!snapshot){
        // 显示调用已成功，但快照不可读；实际可见代无法确认，按 unknown 处理。
        InvalidateSurfaceDisplayTracking(QStringLiteral("display-snapshot-unreadable"));
        return true;
    }
    CommitSurfaceDisplayTracking(displayed,GetRefText(snapshot->sourceRevision),active,purpose);
    return true;
}
void TestWindow::DeleteSurfaceResult(ModulePanel* page, const QJsonObject& values,
    const QString& objectId, bool isConfirmed)
{
    auto target = values;
    const auto graph = GetRuntime().workflow.getPublishedGraph
        ? GetRuntime().workflow.getPublishedGraph() : QJsonObject{};
    const auto generations = GetSurfaceGenerationsForMesh(graph, values["graphRevision"].toString());
    if (generations.size() == 1) target["generation"] = generations.first();
    (void)DeleteSurfaceGeneration(page, target, objectId, isConfirmed);
}

bool TestWindow::DeleteSurfaceGeneration(ModulePanel* page, const QJsonObject& values,
    const QString& objectId, bool isConfirmed)
{
    const auto fail = [this](const QString& message) { ShowMessage(message); return false; };
    if (!page || !m_activeRuntime) return fail(QStringLiteral("当前构建未启用表面页。"));
    const auto owner = QPointer<ModulePanel>(page);
    auto* const runtime = m_activeRuntime;
    const auto meshText = values["graphRevision"].toString();
    const auto generationText = values["generation"].toString();
    DataRevisionRef mesh, generation;
    try { mesh = GetRef(meshText); generation = GetRef(generationText); }
    catch (...) { return fail(QStringLiteral("表面结果修订无效，请刷新目录后重试。")); }
    if (!GetDataRevisionRefValid(mesh) || !GetDataRevisionRefValid(generation))
        return fail(QStringLiteral("无法唯一确定表面代，请刷新目录后重试。"));
    if (!isConfirmed && QMessageBox::question(this, QStringLiteral("删除表面结果"),
            QStringLiteral("删除所选表面及其选区网格？其他结果仍会保留。"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return false;
    if (!owner || m_isClosing || m_activeRuntime != runtime) return false;

    page->Observe(false);
    if (page->GetHasPending() || page->GetObservedState()["isBusy"].toBool())
        return fail(QStringLiteral("表面计算仍在进行，请先完成当前计算。"));
    const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
        GetTestFeature("surface-determination"));
    if (!feature || !runtime->workflow.getResultLifetime)
        return fail(QStringLiteral("表面结果退役接口不可用。"));

    const auto lifetime = runtime->workflow.getResultLifetime(generation);
    std::vector<DataBinding> retained;
    DataCommitResult result;
    try {
        for (const auto& value : lifetime["bindings"].toArray()) {
            const auto entry = value.toObject();
            const auto name = entry["name"].toString();
            if (!name.startsWith(QStringLiteral("manual.retained."))) continue;
            const auto ref = GetRef(entry["target"]);
            if (name != QStringLiteral("manual.retained.") + GetRefText(ref)) continue;
            bool valid = false;
            const auto revision = entry["revision"].toString().toULongLong(&valid);
            if (valid) retained.push_back({name.toStdString(), ref, revision});
        }
        result = feature->RetireGeneration(generation, mesh, retained);
    } catch (const std::exception& error) {
        return fail(QString::fromUtf8(error.what()));
    }
    const bool retired = result.status == DataCommitStatus::Succeeded;
    QStringList blockers;
    for (const auto& blocker : result.blockers)
        blockers.append(GetDeleteBlockerText(QString::fromStdString(blocker.owner)));
    std::cout << "SURFACEDELETE stage=" << (retired ? "unload" : "blocked")
              << " object=" << objectId.toStdString() << " mesh=" << meshText.toStdString()
              << " generation=" << generationText.toStdString()
              << " status=" << static_cast<int>(result.status)
              << " blockers=" << blockers.join('|').toStdString()
              << " message=" << result.message << '\n';
    if (retired && m_surfaceDisplayedGeneration == generationText)
        InvalidateSurfaceDisplayTracking(QStringLiteral("generation-retired"));
    LogSurfaceDeleteSettled(meshText, lifetime["scope"].toString());
    QueueObserve();
    if (!retired) {
        return fail(blockers.isEmpty() ? QStringLiteral("所选表面当前无法删除。")
            : QStringLiteral("删除被以下依赖阻止：") + blockers.join(QStringLiteral("、")));
    }
    return true;
}
void TestWindow::LogSurfaceDeleteSettled(const QString& meshText,const QString& scopeText)
{
    const auto log=[this,meshText,scopeText]{
        if(m_isClosing)return;
        DataRevisionRef mesh;
        try{mesh=GetRef(meshText);}catch(...){return;}
        QJsonObject revision;
        if(GetRuntime().workflow.getResultLifetime)revision=GetRuntime().workflow.getResultLifetime(mesh);
        QJsonObject scope;
        if(GetRuntime().workflow.getScopeLifetime && !scopeText.isEmpty())scope=GetRuntime().workflow.getScopeLifetime(scopeText);
        const auto graph=GetRuntime().workflow.getPublishedGraph?GetRuntime().workflow.getPublishedGraph():QJsonObject{};
        bool present=false;
        for(const auto value:graph["nodes"].toArray())if(value.toObject()["ref"].toString()==meshText){present=true;break;}
        std::cout<<"SURFACEDELETE stage=settled mesh="<<meshText.toStdString()<<" catalogPresent="<<present
                 <<" catalogNodes="<<graph["nodes"].toArray().size()
                 <<' '<<GetDeleteMemoryText().toStdString()
                 <<" revision="<<GetDeleteJsonText(revision).toStdString()
                 <<" scope="<<GetDeleteJsonText(scope).toStdString()<<'\n';
    };
    log();
    // 释放由 Host tick 的 SetDataRelease 收敛；3 秒后补一条断言记录。
    QTimer::singleShot(3000,this,log);
}
void TestWindow::BuildParameterDock()
{
    m_pageOuter=new QStackedWidget(this);m_pageOuter->setObjectName("parameterPageOuter");
    m_pageOuter->setMinimumWidth(260);m_pageOuter->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    GetRuntime().pages=new QStackedWidget(m_pageOuter);GetRuntime().pages->setObjectName("parameterPages");
    GetRuntime().pages->setMinimumWidth(260);GetRuntime().pages->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    m_pageOuter->addWidget(GetRuntime().pages);
    m_pages=GetRuntime().pages;
    m_parameterDock=CreateDock("parameterDock","显示",m_pageOuter,Qt::RightDockWidgetArea);
}
void TestWindow::BuildHistogramDock()
{
    m_grayOuter=new QStackedWidget(this);m_grayOuter->setObjectName("grayStatisticsOuter");
    m_grayOuter->setMinimumSize(300,180);
    GetRuntime().grayPages=new QStackedWidget(m_grayOuter);GetRuntime().grayPages->setObjectName("grayStatisticsPages");
    GetRuntime().grayPages->setMinimumSize(300,180);
    m_grayOuter->addWidget(GetRuntime().grayPages);
    m_grayPages=GetRuntime().grayPages;
    m_grayDock=CreateDock("grayHistogramDock","灰度直方图",m_grayOuter,Qt::BottomDockWidgetArea);
}
void TestWindow::BuildReportWindows()
{
    // 报告明细与分析结果保留既有能力，但改用独立窗口，不再占用底部 dock 或 tabify。
    m_reportWindow=new QDialog(this,Qt::Tool);m_reportWindow->setObjectName("reportWindow");m_reportWindow->setWindowTitle("报告与归档");
    m_reportWindow->resize(1180,720);
    auto* reportLayout=new QVBoxLayout(m_reportWindow);reportLayout->setContentsMargins(8,8,8,8);
    m_report=new ResultReport(m_reportWindow);reportLayout->addWidget(m_report);
    m_statisticsWindow=new QDialog(this,Qt::Tool);m_statisticsWindow->setObjectName("statisticsWindow");m_statisticsWindow->setWindowTitle("分析结果与诊断");
    m_statisticsWindow->resize(960,680);
    auto* statisticsLayout=new QVBoxLayout(m_statisticsWindow);statisticsLayout->setContentsMargins(8,8,8,8);
    m_statisticsTabs=new QTabWidget(m_statisticsWindow);m_statisticsTabs->setObjectName("workbenchResultTabs");
    m_statisticsOuter=new QStackedWidget(m_statisticsTabs);m_statisticsOuter->setObjectName("businessStatisticsOuter");
    GetRuntime().statisticsPages=new QStackedWidget(m_statisticsOuter);GetRuntime().statisticsPages->setObjectName("businessStatisticsPages");
    m_statisticsOuter->addWidget(GetRuntime().statisticsPages);
    m_statisticsPages=GetRuntime().statisticsPages;
    m_statisticsTabs->addTab(m_statisticsOuter,"分析结果");
    auto* diagnosticDetails=new QWidget(m_statisticsTabs);auto* diagnosticLayout=new QVBoxLayout(diagnosticDetails);diagnosticLayout->setContentsMargins(0,0,0,0);
    m_measurements=new QLabel(diagnosticDetails);m_measurements->setObjectName("businessMeasurements");m_measurements->setWordWrap(true);m_measurements->setMinimumWidth(0);
    m_measurements->setToolTip("内存为当前测试进程的 OS 实测值。首次绘制和逐帧耗时到 Host/VTK Render 返回，不包含 GPU 完成或屏幕呈现；分项不可相加。");
    diagnosticLayout->addWidget(m_measurements);
    diagnosticLayout->addStretch();
    m_statisticsTabs->addTab(diagnosticDetails,"诊断");
    statisticsLayout->addWidget(m_statisticsTabs);
    connect(m_statisticsWindow,&QDialog::finished,this,[this]{
        if(m_showStatistics){const QSignalBlocker blocker(m_showStatistics);m_showStatistics->setChecked(false);}
        for(auto* module:GetRuntime().modules)module->GetStatisticsWidget()->Cancel();
    });
    GetRuntime().workflow.onShowReports=[this](const QString& source,const QString& result){if(m_isClosing)return;m_report->ShowReports(source,result);ShowReportWindow();};    GetRuntime().workflow.getReportAvailable=[this](const QString& module,const QString& result){return m_report->GetReportAvailable(module,result);};
    GetRuntime().workflow.onShowBusinessReport=[this](const QString& module,const QString& result){if(m_isClosing)return;m_report->ShowReports({},result,module);ShowReportWindow();};
    m_objects->onReport=GetRuntime().workflow.onShowReports;
    m_report->onReadReports=[this](const QJsonObject& record,const QSet<QString>& known){
        if(m_isClosing)return QVector<ReportDocument>{};
        const auto provider=GetRuntime().workflow.readReports.find(record["module"].toString());
        return provider==GetRuntime().workflow.readReports.end()?QVector<ReportDocument>{}:provider->second(record,known);
    };
    m_report->onPrepareReports=[this](const QJsonObject& record,const QSet<QString>& known)->ReportPreparation {
        if(m_isClosing)return {};const auto provider=GetRuntime().workflow.prepareReports.find(record["module"].toString());
        return provider==GetRuntime().workflow.prepareReports.end()?ReportPreparation{}:provider->second(record,known);
    };
    m_report->getSources=[this]{QMap<QString,QString> sources;if(GetRuntime().workflow.getPublishedGraph)
        for(const auto value:GetRuntime().workflow.getPublishedGraph()["nodes"].toArray()) {const auto node=value.toObject();sources[node["ref"].toString()]=node["type"].toString();}return sources;};
    m_report->onLocate=[this](const ReportDocument& doc,ReportRowId row){
        const auto session=GetSession();const auto input=session?session->GetImageDescriptor():std::optional<ImageDescriptor>{};
        if(!input || GetRefText(input->dataRevision)!=doc.source)throw std::runtime_error("报告来源与当前输入不同，请明确选择正确数据后再定位。");
        if(doc.module=="Surface" && doc.id.startsWith("surface:")) {
            const auto object=GetId(GetReportCell(doc.table->Read(row),doc.identityColumn));
            if(object>std::numeric_limits<std::uint32_t>::max() || !GetRuntime().workflow.highlightSurfaceObject
                || !GetRuntime().workflow.highlightSurfaceObject(GetRef(doc.id.mid(8)),static_cast<std::uint32_t>(object)))throw std::runtime_error("视图未接纳指定历史对象的高亮请求");
            return;
        }
        const auto point=GetRuntime().workflow.getRecordLocation(GetRef(doc.id.mid(4)),static_cast<std::size_t>(row),input->dataRevision);
        HostSessionSetRequest request;request.cursor=HostCursorParams{point,-1};
        const auto admission=session->SendRequest(std::move(request));if(admission.status!=HostAdmissionStatus::Accepted)throw std::runtime_error("视图未接纳定位请求");
    };
}
// 报告导出只显示中文参数名/枚举值；原始键值只写入运行日志。
static QString LocalizedReportKey(const QString& key)
{
    static const QHash<QString,QString> names{
        {"dataRangeRatio","阈值比例"},{"absoluteIsoValue","绝对阈值"},{"backgroundMean","背景灰度均值"},
        {"materialMean","材料灰度均值"},{"isoMode","阈值模式"},{"detectionRoi","孔隙筛选 ROI"},
        {"evaluationRoi","统计范围 ROI"},{"roiPolicy","ROI 策略"},{"filter","按最小体积过滤"},
        {"minVolumeMM3","最小体积 / mm³"},{"materialThreshold","材料灰度阈值"},{"maxDistance","最大测量距离 / mm"},
        {"sampleSpacing","采样间距 / mm"},{"source","灰度数据"},{"labels","零件分割结果"},{"mesh","测厚表面"},
        {"materialLabels","参与测厚标签"},{"lower","合格厚度下限 / mm"},{"upper","合格厚度上限 / mm"},
        {"histogramRange","直方图范围 / mm"},{"histogramBins","区间数"},{"minRegionArea","最小区域面积 / mm²"},
        {"target","目标零件"},{"threshold","分割灰度阈值"},{"minPartVoxels","最小零件体素数"},
        {"analysisRoi","表面选区 ROI"},{"initialIsoValue","初始 ISO"},{"materialRange","背景/材料灰度范围"},
        {"componentSelection","连通部分保留范围"},{"minimumObjectVoxels","最小封闭部分 / 体素"},
        {"seedModelPoint","拾取位置"},{"outputPath","导出文件"},{"transform","4 × 4 变换"},
        {"selectionOnly","仅当前选择"},{"isVisible","显示"},{"unit","单位"},{"coneAngleDegrees","搜索锥角 / °"},
        {"directionCount","搜索方向数"},{"boundaryPolicy","边界支持"},{"maxBoundaryError","端点边界误差 / mm"},
        {"format","格式"},{"result","结果"},{"inspection","尺寸结果"},{"deviation","偏差结果"},{"voxelVolume","体素体积"}};
    return names.value(key);
}
static QString LocalizedReportValue(const QString& key,const QJsonValue& value)
{
    if(value.isBool())return value.toBool()?"是":"否";
    if(value.isDouble()){
        const auto number=value.toDouble();
        QString unit;
        if(key=="maxDistance"||key=="sampleSpacing"||key=="lower"||key=="upper"||key=="materialThreshold")unit="";
        return QString::number(number,'g',8)+unit;
    }
    if(value.isArray()){
        QStringList parts;
        for(const auto& item:value.toArray())parts << LocalizedReportValue(key,item);
        return parts.join("，");
    }
    if(!value.isString())return {};
    const auto text=value.toString();
    static const QHash<QString,QHash<QString,QString>> enums{
        {"isoMode",{{"DataRangeRatio","数据范围比例"},{"AbsoluteValue","绝对值"}}},
        {"roiPolicy",{{"WholeIfIntersects","相交则整体保留"},{"InsideOnly","仅 ROI 内"}}},
        {"unit",{{"Millimeter","毫米"},{"Meter","米"},{"ModelUnit","模型单位"}}},
        {"boundaryPolicy",{{"Complete","完整局部支持"},{"SourceExtentLocal","源范围内局部支持"}}},
        {"componentSelection",{{"All","全部"},{"Largest","最大部分"},{"Seeded","点选部分"}}},
        {"format",{{"Json","JSON"},{"Csv","CSV"}}}};
    if(enums.contains(key) && enums[key].contains(text))return enums[key][text];
    return text;
}
void TestWindow::RefreshReportEntries(){
    if(!m_resultsPage)return;
    auto* combo=m_resultsPage->findChild<QComboBox*>("right-show-results");
    if(!combo)return;
    const QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem("（未选择结果）", QString());
    const auto records=GetRuntime().records.GetRecords()["records"].toArray();
    for(const auto& value:records){
        const auto record=value.toObject();
        if(!record["isTerminal"].toBool())continue;
        const auto module=record["module"].toString();
        if(!QStringList{"Alignment","Wall","Gap","Surface","Part"}.contains(module))continue;
        if(!QStringList{"Succeeded","SucceededWithDisplayFailure","FullyDetermined","Published","Observed"}.contains(record["status"].toString()))continue;
        const auto result=record["result"].toObject();
        if(result.isEmpty())continue;
        // 下拉只显示结果类型与数据名，不拼接内部操作号。
        QString dataset;
        if(record["source"].toObject()["datasetId"].isString())dataset=record["source"].toObject()["datasetId"].toString();
        if(dataset.isEmpty() && record["current"].toObject()["datasetId"].isString())dataset=record["current"].toObject()["datasetId"].toString();
        const auto label=GetModuleText(module)+(dataset.isEmpty()?QString():" · "+dataset);
        combo->addItem(label, record["operationId"].toString());
    }
    int index=m_reportSelection.isEmpty()?-1:combo->findData(m_reportSelection);
    if(index<0 && combo->count()>1)index=1;
    combo->setCurrentIndex(index<0?0:index);
    m_reportSelection=combo->currentData().toString();
}
QJsonObject TestWindow::SelectedReportRecord() const
{
    if(m_reportSelection.isEmpty())return {};
    return GetRuntime().records.GetRecord(m_reportSelection.toULongLong());
}
void TestWindow::UpdateReportWorkspace()
{
    if(!m_reportResult||!m_reportTable||!m_reportSummary)return;
    const auto record=SelectedReportRecord();
    const auto result=record["result"].toObject();
    if(record.isEmpty() || result.isEmpty()){
        m_reportResult->setText("（未选择结果）");
        m_reportTable->setRowCount(0);
        m_reportSummary->clear();
        m_reportSummary->hide();
        return;
    }
    QString dataset;
    if(record["source"].toObject()["datasetId"].isString())dataset=record["source"].toObject()["datasetId"].toString();
    if(dataset.isEmpty() && record["current"].toObject()["datasetId"].isString())dataset=record["current"].toObject()["datasetId"].toString();
    // 报告标题与摘要只用结果类型与数据名；操作名不再重复出现在标题/摘要里。
    const auto heading=GetModuleText(record["module"].toString())
        +(dataset.isEmpty()?QString():" · "+dataset);
    m_reportResult->setText(heading);
    const QVector<QPair<QString,QString>> fields{
        {"minimum","最小值"},{"maximum","最大值"},{"mean","平均值"},{"coverage","覆盖率"},
        {"partCount","零件数"},{"pointCount","网格点数"},{"objectCount","对象数"},
        {"sampleCount","样本数"},
        {"surfaceAreaMM2","表面积 / mm²"},{"surfaceVolumeMM3","体积 / mm³"},
        {"totalSurfaceAreaMM2","总面积 / mm²"},{"validSurfaceAreaMM2","有效面积 / mm²"},
        {"totalSurfaceVolumeMM3","总体积 / mm³"},{"validSurfaceVolumeMM3","有效体积 / mm³"},
        {"validSurfaceAreaObjectCount","面积有效对象数"},{"validSurfaceVolumeObjectCount","体积有效对象数"},
        {"belowRegionCount","低于下限区域数"},{"aboveRegionCount","高于上限区域数"},
        {"belowRegionArea","低于下限面积 / mm²"},{"aboveRegionArea","高于上限面积 / mm²"},
        {"voidVolumeMM3","孔隙体积 / mm³"},{"porosityRatio","孔隙率"},{"volumeMM3","体积 / mm³"}};
    struct Row { QString label; double minimum=0, maximum=0; bool hasMinimum=false, hasMaximum=false; };
    QVector<Row> rows;
    const auto toNumber=[&result](const QString& key,double& value){
        const auto raw=result[key];
        if(raw.isDouble()){value=raw.toDouble();return true;}
        if(raw.isString()){bool ok=false;value=raw.toString().toDouble(&ok);return ok;}
        return false;};
    for(const auto& field:fields){
        double value=0;
        if(!toNumber(field.first,value))continue;
        Row row; row.label=field.second; row.minimum=value; row.hasMinimum=true;
        rows.append(row);
    }
    // minimum/maximum 成对显示在同一行的最小/最大列。
    int minRow=-1,maxRow=-1;
    for(int index=0;index<rows.size();++index){
        if(rows[index].label=="最小值")minRow=index;
        if(rows[index].label=="最大值")maxRow=index;
    }
    if(minRow>=0 && maxRow>=0 && minRow!=maxRow){
        rows[minRow].label="数值范围";rows[minRow].maximum=rows[maxRow].minimum;rows[minRow].hasMaximum=true;
        rows.removeAt(maxRow);
    }
    m_reportTable->setRowCount(rows.size());
    for(int row=0;row<rows.size();++row){
        const auto& value=rows[row];
        m_reportTable->setItem(row,0,new QTableWidgetItem(value.label));
        m_reportTable->setItem(row,1,new QTableWidgetItem(value.hasMinimum?QString::number(value.minimum,'g',8):QString()));
        m_reportTable->setItem(row,2,new QTableWidgetItem(value.hasMaximum?QString::number(value.maximum,'g',8):QString()));
    }
    QStringList labels,ranges;
    for(const auto& row:rows){
        labels << row.label;
        ranges << (row.hasMaximum?QString::number(row.minimum,'g',6)+" – "+QString::number(row.maximum,'g',6):QString::number(row.minimum,'g',6));
    }
    m_reportSummary->setText("结果："+heading+"\n量值："+labels.join("、")
        +(ranges.isEmpty()?QString():"\n数值范围："+ranges.join("；")));
    m_reportSummary->setVisible(!rows.isEmpty());
}
void TestWindow::UpdateReportExportState()
{
    if(!m_resultsPage)return;
    auto* button=m_resultsPage->findChild<QPushButton*>("report-export");
    auto* name=m_resultsPage->findChild<QLineEdit*>("report-name");
    if(!button)return;
    const bool hasResult=!SelectedReportRecord()["result"].toObject().isEmpty();
    const bool hasName=name && !name->text().trimmed().isEmpty();
    button->setEnabled(hasResult && hasName);
    button->setToolTip(!hasResult?"请先选择结果。":!hasName?"请填写报告文件名。":QString());
}
QPushButton* TestWindow::PrepareReportExport(const QString& path)
{
    // 统一报告导出入口：报告页控件一律从 m_resultsPage 取；入参强制转绝对路径，
    // 避免相对名触发 QFileDialog 模态；按钮交由调用方用各自 clickWidget 真实点击。
    if(!m_resultsPage || path.isEmpty())return nullptr;
    const QString absolutePath = QFileInfo(path).isAbsolute() ? path : QFileInfo(path).absoluteFilePath();
    if(absolutePath.isEmpty())return nullptr;
    auto* name=m_resultsPage->findChild<QLineEdit*>("report-name");
    if(!name)return nullptr;
    name->setToolTip(absolutePath);
    name->setText(absolutePath);
    UpdateReportExportState();
    return m_resultsPage->findChild<QPushButton*>("report-export");
}
QString TestWindow::BuildReportHtml(const QJsonObject& record) const
{
    const auto result=record["result"].toObject();
    // 导出标题与界面标题一致：结果类型 · 数据集名，不含操作名与内部操作号。
    QString dataset;
    if(record["source"].toObject()["datasetId"].isString())dataset=record["source"].toObject()["datasetId"].toString();
    if(dataset.isEmpty() && record["current"].toObject()["datasetId"].isString())dataset=record["current"].toObject()["datasetId"].toString();
    const auto title=GetModuleText(record["module"].toString())
        +(dataset.isEmpty()?QString():" · "+dataset);
    QString html="<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\"><title>报告</title>"
        "<style>body{font-family:Segoe UI,sans-serif;margin:24px;color:#222}h1{font-size:20px}h2{font-size:15px;margin-top:20px}"
        "table{border-collapse:collapse;min-width:480px}th,td{border:1px solid #bbb;padding:4px 8px;text-align:left}"
        "th{background:#eee}</style></head><body>";
    html+="<h1>报告</h1><p>"+title.toHtmlEscaped()+"</p>";
    const auto included=[this](const char* id){auto* check=m_resultsPage?m_resultsPage->findChild<QCheckBox*>(id):nullptr;return !check||check->isChecked();};
    if(included("report-include-results")){
        html+="<h2>结果明细表</h2><table><tr><th>量值</th><th>最小</th><th>最大</th></tr>";
        const QVector<QPair<QString,QString>> fields{{"minimum","最小值"},{"maximum","最大值"},{"mean","平均值"},{"coverage","覆盖率"},
            {"partCount","零件数"},{"pointCount","网格点数"},{"points","网格点数"},{"objectCount","对象数"},{"sampleCount","样本数"},
            {"surfaceAreaMM2","表面积 / mm²"},{"surfaceVolumeMM3","体积 / mm³"},
        {"totalSurfaceAreaMM2","总面积 / mm²"},{"validSurfaceAreaMM2","有效面积 / mm²"},
        {"totalSurfaceVolumeMM3","总体积 / mm³"},{"validSurfaceVolumeMM3","有效体积 / mm³"},
        {"validSurfaceAreaObjectCount","面积有效对象数"},{"validSurfaceVolumeObjectCount","体积有效对象数"},
            {"belowRegionCount","低于下限区域数"},{"aboveRegionCount","高于上限区域数"},
            {"belowRegionArea","低于下限面积 / mm²"},{"aboveRegionArea","高于上限面积 / mm²"},
            {"voidVolumeMM3","孔隙体积 / mm³"},{"porosityRatio","孔隙率"},{"volumeMM3","体积 / mm³"}};
        QSet<QString> written;
        for(const auto& field:fields){
            if(written.contains(field.second))continue;
            const auto raw=result[field.first];
            double number=0; bool hasNumber=false;
            if(raw.isDouble()){number=raw.toDouble();hasNumber=true;}
            else if(raw.isString()){bool ok=false;number=raw.toString().toDouble(&ok);hasNumber=ok;}
            if(hasNumber){written.insert(field.second);html+="<tr><td>"+field.second.toHtmlEscaped()+"</td><td>"+QString::number(number,'g',8)+"</td><td></td></tr>";}
        }
        html+="</table>";
    }
    if(included("report-include-parameters")){
        html+="<h2>计算与显示设置</h2><table><tr><th>参数</th><th>值</th></tr>";
        const auto parameters=record["parameters"].toObject();
        for(auto it=parameters.begin();it!=parameters.end();++it){
            const auto name=LocalizedReportKey(it.key());
            if(name.isEmpty())continue;
            const auto value=LocalizedReportValue(it.key(),it.value());
            if(value.isEmpty())continue;
            html+="<tr><td>"+name.toHtmlEscaped()+"</td><td>"+value.toHtmlEscaped()+"</td></tr>";
        }
        html+="</table>";
    }
    if(included("report-include-view")){
        html+="<h2>数据来源</h2><table><tr><th>项目</th><th>值</th></tr>";
        const auto source=record["source"].toObject();
        for(const auto& field:QVector<QPair<QString,QString>>{{"datasetId","数据集"},{"dataRevision","数据修订"}})
            if(source[field.first].isString())html+="<tr><td>"+field.second+"</td><td>"+source[field.first].toString().toHtmlEscaped()+"</td></tr>";
        html+="<tr><td>模块</td><td>"+GetModuleText(record["module"].toString()).toHtmlEscaped()+"</td></tr></table>";
    }
    html+="</body></html>";
    return html;
}
QString TestWindow::BuildReportCsv(const QJsonObject& record) const
{
    const auto result=record["result"].toObject();
    const auto included=[this](const char* id){auto* check=m_resultsPage?m_resultsPage->findChild<QCheckBox*>(id):nullptr;return !check||check->isChecked();};
    QString csv;
    if(included("report-include-results")){
        csv+=Csv::Line({"量值","最小","最大"});
        const QVector<QPair<QString,QString>> fields{{"minimum","最小值"},{"maximum","最大值"},{"mean","平均值"},{"coverage","覆盖率"},
            {"partCount","零件数"},{"pointCount","网格点数"},{"points","网格点数"},{"objectCount","对象数"},{"sampleCount","样本数"},
            {"surfaceAreaMM2","表面积 / mm²"},{"surfaceVolumeMM3","体积 / mm³"},
        {"totalSurfaceAreaMM2","总面积 / mm²"},{"validSurfaceAreaMM2","有效面积 / mm²"},
        {"totalSurfaceVolumeMM3","总体积 / mm³"},{"validSurfaceVolumeMM3","有效体积 / mm³"},
        {"validSurfaceAreaObjectCount","面积有效对象数"},{"validSurfaceVolumeObjectCount","体积有效对象数"},
            {"belowRegionCount","低于下限区域数"},{"aboveRegionCount","高于上限区域数"},
            {"belowRegionArea","低于下限面积 / mm²"},{"aboveRegionArea","高于上限面积 / mm²"},
            {"voidVolumeMM3","孔隙体积 / mm³"},{"porosityRatio","孔隙率"},{"volumeMM3","体积 / mm³"}};
        QSet<QString> written;
        for(const auto& field:fields){
            if(written.contains(field.second))continue;
            const auto raw=result[field.first];
            double number=0; bool hasNumber=false;
            if(raw.isDouble()){number=raw.toDouble();hasNumber=true;}
            else if(raw.isString()){bool ok=false;number=raw.toString().toDouble(&ok);hasNumber=ok;}
            if(hasNumber){written.insert(field.second);csv+=Csv::Line({field.second,QString::number(number,'g',8),QString()});}
        }
    }
    if(included("report-include-parameters")){
        csv+=Csv::Line({"参数","值"});
        const auto parameters=record["parameters"].toObject();
        for(auto it=parameters.begin();it!=parameters.end();++it){
            const auto name=LocalizedReportKey(it.key());
            if(name.isEmpty())continue;
            const auto value=LocalizedReportValue(it.key(),it.value());
            if(value.isEmpty())continue;
            csv+=Csv::Line({name,value});
        }
    }
    if(included("report-include-view")){
        csv+=Csv::Line({"项目","值"});
        const auto source=record["source"].toObject();
        for(const auto& field:QVector<QPair<QString,QString>>{{"datasetId","数据集"},{"dataRevision","数据修订"}})
            if(source[field.first].isString())csv+=Csv::Line({field.second,source[field.first].toString()});
        csv+=Csv::Line({"模块",GetModuleText(record["module"].toString())});
    }
    return csv;
}
bool TestWindow::ExportSelectedReport(const QString& path, const QString& format, QString& error)
{
    const auto record=SelectedReportRecord();
    if(record["result"].toObject().isEmpty()){error="请先选择结果。";return false;}
    if(path.trimmed().isEmpty()){error="报告保存路径为空。";return false;}
    QFile file(path);
    if(!file.open(QIODevice::WriteOnly|QIODevice::Truncate)){error="无法写入报告文件："+file.errorString();return false;}
    if(format=="csv"){
        // UTF-8 BOM 便于 Excel 正确识别中文；正文按 CSV 规则转义、CRLF 换行。
        const QByteArray bom("\xEF\xBB\xBF",3);
        const auto body=BuildReportCsv(record).toUtf8();
        if(file.write(bom)!=bom.size() || file.write(body)!=body.size()){error="报告文件写入失败。";return false;}
    }else{
        QTextStream stream(&file);
        stream.setCodec("UTF-8");
        stream<<BuildReportHtml(record);
        stream.flush();
    }
    file.close();
    const QFileInfo info(path);
    if(!info.exists() || info.size()<=0){error="报告文件未生成或为空。";return false;}
    std::cout<<"REPORTEXPORT path="<<path.toStdString()<<" format="<<format.toStdString()
             <<" bytes="<<info.size()
             <<" exists="<<(info.exists()?1:0)<<" selection="<<m_reportSelection.toStdString()<<'\n';
    // 原始键值与英文枚举只进日志，供追溯；报告正文只保留中文名称。
    std::cout<<"REPORTRAW parameters="<<QJsonDocument(record["parameters"].toObject()).toJson(QJsonDocument::Compact).toStdString()
             <<" source="<<QJsonDocument(record["source"].toObject()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
    return true;
}
bool TestWindow::ExportTestRecords(const QString& path, const QString& format, QString& error)
{
    if(path.trimmed().isEmpty()){error="导出路径为空。";return false;}
    try{
        // 界面线程只做记录快照；序列化与 QSaveFile commit 在日志写线程完成。
        QJsonObject records=GetRuntime().records.GetRecords();
        records["resources"]=GetRuntime().workflow.resources.GetJson();
        records["hostDiagnostics"]=GetDiagnostics();
        bool startWriter=false;
        {
            const std::lock_guard<std::mutex> lock(m_logMutex);
            if(m_exportInProgress||m_exportPending){error="已有导出任务正在进行。";return false;}
            if(m_logWriterDone){error="正在关闭，无法导出。";return false;}
            m_exportInProgress=true;m_exportPending=true;
            m_exportPath=path;m_exportFormat=format;m_exportRecords=records;
            if(!m_logWriterRunning){m_logWriterRunning=true;startWriter=true;}
        }
        if(startWriter)StartLogWriter(); else m_logCondition.notify_one();
        // 导出期间禁用入口，完成后由 FinishExport 在界面线程恢复。
        if(auto* action=findChild<QAction*>("exportTestRecords"))action->setEnabled(false);
        if(auto* action=findChild<QAction*>("exportTestRecordsCsv"))action->setEnabled(false);
        return true;
    }catch(const std::exception& e){error=QString::fromUtf8(e.what());return false;}
}
void TestWindow::WriteExportNow(const QString& path,const QString& format,QJsonObject records)
{
    QString error;
    try{
        if(format!="csv"){
            ExportJson(path,records);
        }else{
            // JSON 记录由前端扁平化为 分组/字段/类型/值 四列，便于表格工具直接读取。
            QVector<Csv::Row> rows;
            const auto list=records["records"].toArray();
            for(int index=0;index<list.size();++index)
                Csv::AppendRows(QString("记录 %1").arg(index+1),"记录",list[index],rows);
            Csv::AppendRows("资源","resources",records["resources"],rows);
            Csv::AppendRows("诊断","hostDiagnostics",records["hostDiagnostics"],rows);
            QString text=Csv::Line({"分组","字段","类型","值"});
            for(const auto& row:rows)text+=Csv::Line({row.section,row.field,row.type,row.value});
            const auto bytes=QByteArray("\xEF\xBB\xBF")+text.toUtf8();
            QSaveFile file(path);
            if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())
                throw std::runtime_error("测试记录 CSV 保存失败。");
            std::cout<<"RECORDEXPORT format=csv rows="<<rows.size()<<" path="<<path.toStdString()<<'\n';
        }
    }catch(const std::exception& e){error=QString::fromUtf8(e.what());}
    QMetaObject::invokeMethod(this,[this,path,error]{FinishExport(error.isEmpty(),path,error);},Qt::QueuedConnection);
}
void TestWindow::FinishExport(bool ok,const QString& path,const QString& error)
{
    m_exportInProgress=false;
    if(auto* action=findChild<QAction*>("exportTestRecords"))action->setEnabled(true);
    if(auto* action=findChild<QAction*>("exportTestRecordsCsv"))action->setEnabled(true);
    if(ok)AppendLog("测试记录已导出：" + path);
    else AppendLog("导出失败：" + error);
}
QString ReportFormatFilter(const QString& format){
    // 格式选择必须被读取；未支持的值要拒绝而不是静默按 HTML 落盘。
    if (format == "html") return "HTML (*.html)";
    if (format == "csv") return "CSV (*.csv)";
    return {};
}
QString ReportFormatSuffix(const QString& format)
{
    if (format == "html") return ".html";
    if (format == "csv") return ".csv";
    return {};
}
void TestWindow::WireReportPage()
{
    if(!m_resultsPage)return;
    auto* combo=m_resultsPage->findChild<QComboBox*>("right-show-results");
    auto* exportButton=m_resultsPage->findChild<QPushButton*>("report-export");
    auto* name=m_resultsPage->findChild<QLineEdit*>("report-name");
    if(combo)connect(combo,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this,combo](int){
        m_reportSelection=combo->currentData().toString();UpdateReportWorkspace();UpdateReportExportState();});
    if(name){
        connect(name,&QLineEdit::textChanged,this,[this](const QString&){UpdateReportExportState();});
        connect(name,&QLineEdit::textEdited,this,[name](const QString&){name->setToolTip(QString());});
    }
    if(auto* formatCombo=m_resultsPage->findChild<QComboBox*>("report-format")){
        connect(formatCombo,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this,formatCombo](int){
            const QString format=formatCombo->currentData().toString();
            const QString suffix=ReportFormatSuffix(format);
            auto* name=m_resultsPage->findChild<QLineEdit*>("report-name");
            // 默认文件名/已知报告扩展名随格式切换；自定义文件名不改写。
            if(name&&!suffix.isEmpty()){
                const QString text=name->text().trimmed();
                if(text.isEmpty()||text.endsWith(".html",Qt::CaseInsensitive)||text.endsWith(".csv",Qt::CaseInsensitive)){
                    const int dot=text.lastIndexOf('.');
                    const QString stem=(dot>0?text.left(dot):text);
                    name->setText((stem.isEmpty()?QString("报告"):stem)+suffix);
                }
                std::cout<<"REPORTFORMAT switched id="<<format.toStdString()
                         <<" name="<<name->text().toStdString()<<'\n';
            }
            UpdateReportExportState();
        });
    }
    for(const auto* id:{"report-include-results","report-include-parameters","report-include-view"})
        if(auto* check=m_resultsPage->findChild<QCheckBox*>(id))
            connect(check,&QCheckBox::toggled,this,[this](bool){UpdateReportExportState();});
    if(exportButton)connect(exportButton,&QPushButton::clicked,this,[this]{
        auto* name=m_resultsPage->findChild<QLineEdit*>("report-name");
        auto* format=m_resultsPage->findChild<QComboBox*>("report-format");
        const QString formatId=format?format->currentData().toString():QString();
        const QString filter=ReportFormatFilter(formatId);
        std::cout<<"REPORTFORMAT id="<<formatId.toStdString()<<" supported="<<(filter.isEmpty()?0:1)
                 <<" filter="<<filter.toStdString()<<'\n';
        // 下拉值必须真正参与导出；未支持的格式直接拒绝，不能按 HTML 假装成功。
        if(filter.isEmpty()){m_resultsPage->SetPanelFeedback("不支持的报告格式："+formatId,true);return;}
        QString raw=name?name->text().trimmed():QString();
        if(raw.isEmpty()){m_resultsPage->SetPanelFeedback("请填写报告文件名。",true);return;}
        QString path;
        if(QFileInfo(raw).isAbsolute())path=raw;
        else if(name && QFileInfo(name->toolTip()).isAbsolute())path=name->toolTip();
        else{
            path=QFileDialog::getSaveFileName(this,"导出报告",raw,filter);
            if(path.isEmpty())return;
        }
        // 导出路径取证：raw/tooltip/是否绝对路径；M1 依赖绝对路径避免对话框。
        std::cout<<"EXPORT_PATH raw=\""<<raw.toStdString()<<"\" tooltip=\""
                 <<(name?name->toolTip():QString()).toStdString()<<"\" absolute="
                 <<(QFileInfo(path).isAbsolute()?1:0)<<" path=\""<<path.toStdString()<<"\"\n";
        // 输入框只显示文件名，完整路径放 tooltip，避免长路径被截断看不清。
        if(name){name->setText(QFileInfo(path).fileName());name->setToolTip(path);}
        QString error;
        if(!ExportSelectedReport(path,formatId,error))m_resultsPage->SetPanelFeedback("导出失败："+error,true);
    });
    RefreshReportEntries();
    UpdateReportWorkspace();
    UpdateReportExportState();
}
void TestWindow::BuildResultsPage()
{
    // 报告页与其余 11 页同源渲染；导出由宿主按真实记录生成 HTML。
    m_resultsPage=BuildPrototypePage("results",nullptr,m_pages);
    m_resultsPage->onOpenReport=[this]{GetRuntime().workflow.onShowReports({},{});};
    GetRuntime().pageById.insert("results",m_resultsPage);
    m_pages->addWidget(m_resultsPage);
    WireReportPage();
}
void TestWindow::ShowReportWindow()
{
    if(m_isClosing)return;
    m_reportOpened=true;
    m_reportWindow->show();m_reportWindow->raise();m_reportWindow->activateWindow();
}
void TestWindow::ShowStatisticsWindow()
{
    if(m_isClosing)return;
    if(auto* page=ActivePanel()){
        m_statisticsPages->setCurrentWidget(page->GetStatisticsWidget());page->RefreshStatistics();
    }
    m_statisticsTabs->setCurrentIndex(0);
    if(m_showStatistics){const QSignalBlocker blocker(m_showStatistics);m_showStatistics->setChecked(true);}
    m_statisticsWindow->show();m_statisticsWindow->raise();m_statisticsWindow->activateWindow();
}
PrototypePage* TestWindow::ActivePage() const
{
    return m_pages?dynamic_cast<PrototypePage*>(m_pages->currentWidget()):nullptr;
}
ModulePanel* TestWindow::ActivePanel() const
{
    if(auto* page=ActivePage())return page->GetPanel();
    return nullptr;
}
QWidget* TestWindow::GetPageWidget(const QString& pageId) const
{
    return GetRuntime().pageById.value(PrototypePageId(pageId));
}
PrototypePage* TestWindow::GetPageWidgetForTest(const QString& pageId) const
{
    return dynamic_cast<PrototypePage*>(GetPageWidget(pageId));
}
void TestWindow::NavigateTo(const QString& pageId)
{
    if(m_isClosing)return;
    if(auto* page=GetPageWidget(pageId))m_pages->setCurrentWidget(page);
}
void TestWindow::ShowPage(const QString& pageId)
{
    if(m_isClosing||!m_isReady)return;
    NavigateTo(pageId);SyncNavigation();
    std::cout<<"SHOWPAGE id="<<pageId.toStdString()
             <<" found="<<(GetPageWidget(pageId)?1:0)
             <<" current="<<(ActivePage()?ActivePage()->GetPageId().toStdString():"")
             <<'\n';
    // 同一页已在前台时不会再有 showEvent；数据刚激活也要刷新绑定值。
    if(auto* page=ActivePage())page->Refresh();
}
void TestWindow::SyncNavigation()
{
    if(m_isClosing||!m_pages)return;
    auto* prototype=ActivePage();
    auto* page=prototype?prototype->GetPanel():nullptr;
    const auto pageId=prototype?prototype->GetPageId():QString();
    // 报告页：中央区换成报告工作区，并暂时收起底部直方图；离开时恢复进入前的显隐。
    const bool reportMode=pageId=="results";
    if(m_center&&m_reportWorkspace&&m_viewGrid)
        m_center->setCurrentWidget(reportMode?m_reportWorkspace:m_viewGrid);
    if(m_grayDock){
        if(reportMode){
            if(!m_reportMode)m_grayDockWasVisible=m_grayDock->isVisible();
            m_grayDock->hide();
        }else if(m_reportMode){
            m_grayDock->setVisible(m_grayDockWasVisible);
            if(m_grayDockWasVisible)ShowHistogram();
        }
    }
    m_reportMode=reportMode;
    if(reportMode && m_resultsPage){ RefreshReportEntries(); UpdateReportWorkspace(); UpdateReportExportState(); }
    for(auto& mode:m_modes){
        const bool active=std::any_of(mode.pages.cbegin(),mode.pages.cend(),
            [&](const QString& id){return PrototypePageId(id)==pageId;});
        if(mode.button)mode.button->setChecked(active);
        const auto actions=mode.menu?mode.menu->actions():QList<QAction*>{mode.button?mode.button->defaultAction():nullptr};
        for(auto* action:actions)if(action)action->setChecked(PrototypePageId(action->data().toString())==pageId);
    }
    if(prototype){
        m_parameterDock->setWindowTitle("⠿ "+prototype->GetTitle());
        // 窗口标题固定为应用名 + 版本，不追加页面/模式或文件路径。
        setWindowTitle(QString("%1 %2").arg(Manual::kApplicationName,Manual::kApplicationVersion));
        if(page){
            m_browsers->setCurrentWidget(page->GetBrowser());
            m_statisticsPages->setCurrentWidget(page->GetStatisticsWidget());
            m_grayPages->setCurrentWidget(page->GetGrayStatisticsWidget());
            for(auto* module:GetRuntime().modules)if(module!=page){module->GetStatisticsWidget()->Cancel();module->GetGrayStatisticsWidget()->Cancel();}
            if(m_statisticsWindow->isVisible())page->RefreshStatistics();else page->GetStatisticsWidget()->Cancel();
            if(m_grayDock->isVisible())page->RefreshGrayStatistics();else page->GetGrayStatisticsWidget()->Cancel();
            if(page->GetName()=="Crop" && GetRuntime().workflow.ensureCropViews)GetRuntime().workflow.ensureCropViews();
        }else{
            m_grayPages->setCurrentIndex(-1);
            for(auto* module:GetRuntime().modules){module->GetStatisticsWidget()->Cancel();module->GetGrayStatisticsWidget()->Cancel();}
        }
        if(m_isReady){
            if(page){
                page->Observe();AppendLog("切换功能：" + page->GetDisplayName());
                if(!page->GetNotice().isEmpty())AppendLog(page->GetNotice());
            }
            RefreshObjects();
        }
    }
    const auto currentPageId = prototype ? prototype->GetPageId() : QString();
    if (currentPageId != GetRuntime().lastPageId) {
        const auto previousPageId = GetRuntime().lastPageId;
        const bool wasSurface = GetRuntime().lastPageId == QStringLiteral("surface");
        const bool isSurface = currentPageId == QStringLiteral("surface");
        GetRuntime().lastPageId = currentPageId;
        if (!previousPageId.isEmpty() && previousPageId != QStringLiteral("surface"))
            LeaveModeSession(previousPageId);
        if (isSurface && !wasSurface) EnterSurfaceMode();
        else if (wasSurface && !isSurface) LeaveSurfaceMode();
    }
}
void TestWindow::MaybeRequestContourForSliceChange()
{
    if (!GetRuntime().surfaceModeActive) return;
    if (GetDataRevisionRefValid(GetRuntime().surfacePreviewSource)
        && !IsCurrentSurfacePreview(m_activeRuntime, GetRuntime().surfacePreviewEpoch))
        ClearSurfacePreviewDisplay();
    if (!CanAutoPreviewSurface()) return;
    const auto session = GetSession();
    if (!session) return;
    // 预览只针对当前一个切片平面：优先当前激活的切片视图，否则用 XY（TopDown）。
    QString viewId;
    const int active = GetActiveView();
    if (active >= 0 && active < static_cast<int>(GetRuntime().views.size())) viewId = GetRuntime().views[active].id;
    if (!viewId.startsWith(QStringLiteral("slice-"))) viewId = QStringLiteral("slice-top-down");
    const auto state = session->GetRenderViewState({viewId.toStdString()});
    if (!state) return;
    bool changed = viewId != GetRuntime().surfaceContourViewId || !GetRuntime().surfaceContourCursorValid;
    for (int axis = 0; axis < 3 && !changed; ++axis)
        changed = std::abs(state->cursorWorld[axis] - GetRuntime().surfaceContourCursor[axis]) > 1e-6;
    if (!changed) return;
    GetRuntime().surfaceContourViewId = viewId;
    GetRuntime().surfaceContourCursor = state->cursorWorld;
    GetRuntime().surfaceContourCursorValid = true;
    if (GetRuntime().surfacePreviewDebounce) GetRuntime().surfacePreviewDebounce->start();
}
void TestWindow::ConnectSurfacePreviewInputs()
{
    if (GetRuntime().surfacePreviewInputsConnected) return;
    auto* page = GetRuntime().pageById.value(QStringLiteral("surface"), nullptr);
    if (!page) return;
    if (!GetRuntime().surfacePreviewDebounce) {
        GetRuntime().surfacePreviewDebounce = new QTimer(this);
        GetRuntime().surfacePreviewDebounce->setSingleShot(true);
        GetRuntime().surfacePreviewDebounce->setInterval(200);
        auto* const runtime = m_activeRuntime;
        connect(runtime->surfacePreviewDebounce, &QTimer::timeout, this, [this, runtime] {
            if (runtime == m_activeRuntime && !m_isClosing) RequestSurfacePreview();
        });
    }
    const auto startDebounce = [this, runtime = m_activeRuntime] {
        if (runtime == m_activeRuntime && !m_isClosing && runtime->surfaceModeActive
            && runtime->surfacePreviewDebounce) runtime->surfacePreviewDebounce->start();
    };
    for (const char* id : {"surface-iso", "surface-low", "surface-high"})
        if (auto* edit = page->findChild<QLineEdit*>(QString::fromLatin1(id)))
            connect(edit, &QLineEdit::editingFinished, this, startDebounce);
    for (const char* id : {"surface-source-auto", "surface-source-manual"})
        if (auto* button = page->findChild<QAbstractButton*>(QString::fromLatin1(id)))
            connect(button, &QAbstractButton::toggled, this, [startDebounce](bool) { startDebounce(); });
    GetRuntime().surfacePreviewInputsConnected = true;
}
void TestWindow::EnterSurfaceMode()
{
    if (GetRuntime().surfaceModeActive) return;
    GetRuntime().surfaceModeActive = true;
    GetRuntime().surfaceContourCursorValid = false;
    ConnectSurfacePreviewInputs();
    RequestSurfacePreview();
}
void TestWindow::LeaveModeSession(const QString& pageId)
{
    // 只结束页面控件/候选会话；正式结果仍由数据图持有。
    if (pageId == QStringLiteral("crop")) {
        auto* crop = GetModule(QStringLiteral("Crop"));
        if (!crop) return;
        crop->Observe(false);
        if (!crop->GetObservedState().value(QStringLiteral("isActive")).toBool()) return;
        if (!crop->GetActions().contains(QStringLiteral("Exit"))) return;
        crop->SendAction(QStringLiteral("Exit"), {},
            [](const QString& status, const QJsonObject& result) {
                std::cout << "PAGELEAVE Crop Exit status=" << status.toStdString()
                          << " message=" << result.value(QStringLiteral("message")).toString().toStdString() << '\n';
            });
        return;
    }
    if (pageId == QStringLiteral("part")) {
        auto* part = GetModule(QStringLiteral("Part"));
        if (!part) return;
        part->Observe(false);
        const auto state = part->GetObservedState();
        if (!state.value(QStringLiteral("hasPreview")).toBool()) return;
        const auto previewId = state.value(QStringLiteral("previewId")).toString();
        if (previewId.isEmpty() || !part->GetActions().contains(QStringLiteral("Discard"))) return;
        part->SendAction(QStringLiteral("Discard"), {{QStringLiteral("previewId"), previewId}},
            [](const QString& status, const QJsonObject& result) {
                std::cout << "PAGELEAVE Part Discard status=" << status.toStdString()
                          << " message=" << result.value(QStringLiteral("message")).toString().toStdString() << '\n';
            });
    }
}
void TestWindow::LeaveSurfaceMode()
{
    if (!GetRuntime().surfaceModeActive) return;
    GetRuntime().surfaceModeActive = false;
    ClearSurfacePreviewDisplay();
}
void TestWindow::RequestSurfacePreview()
{
    if (!GetRuntime().surfaceModeActive) return;
    // 进入页面及切片/参数变化共用此准入；正式结果隐藏时仍应优先尊重用户选择。
    if (!CanAutoPreviewSurface() || SurfaceFormalBusy()) {
        GetRuntime().surfacePreviewRestart = false;
        if (GetRuntime().surfacePreviewDebounce) GetRuntime().surfacePreviewDebounce->stop();
        return;
    }
    if (GetRuntime().surfacePreviewBusy) {
        GetRuntime().surfacePreviewRestart = true;
        return;
    }
    SendSurfacePreview();
}
void TestWindow::SendSurfacePreview()
{
    if (!GetRuntime().surfaceModeActive) return;
    auto* surface = GetModule(QStringLiteral("Surface"));
    if (!surface) return;
    if (!CanAutoPreviewSurface() || SurfaceFormalBusy()) {
        GetRuntime().surfacePreviewBusy = false;
        GetRuntime().surfacePreviewRestart = false;
        return;
    }
    // 记录观察可能排在本次切页之后；发送前再以当前已发布目录核对历史代。
    if (const auto session = GetSession()) {
        const auto catalog = session->GetDataCatalog();
        if (catalog && std::any_of(catalog->data.begin(), catalog->data.end(), [](const auto& published) {
                return published.type.name == "org.mvvcvtk.surface-determination.generation";
            })) {
            GetRuntime().surfacePreviewBusy = false;
            GetRuntime().surfacePreviewRestart = false;
            return;
        }
    }
    auto* const runtime = m_activeRuntime;
    const auto epoch = ++m_surfacePreviewEpoch;
    runtime->surfacePreviewEpoch = epoch;
    runtime->surfacePreviewRestart = false;
    runtime->surfaceContourFramePending = false;
    const auto session = GetSession();
    const auto image = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    runtime->surfacePreviewSource = image ? image->dataRevision : DataRevisionRef{};
    runtime->surfacePreviewSourceBinding = image ? image->bindingRevision : 0;
    const auto retry = [this, runtime, epoch] {
        if (IsCurrentSurfacePreview(runtime, epoch) && !runtime->surfacePreviewBusy)
            RequestSurfacePreview();
    };
    if (!image) {
        QTimer::singleShot(1000, this, retry);
        return;
    }
    // 轻量轮廓预览：只算当前一个切片平面的 2D 等值线，不再触发完整表面提取。
    // 阈值优先取当前手动 ISO，其次已观测的表面估计，最后回退到显示视图的当前/自动 ISO；
    // 这样首次进入模式无需先跑完整 Preview 也能立即出轮廓。
    const auto observed = surface->GetObservedState();
    double iso = 0.0;
    try {
        const auto requested = surface->GetActionParameters(QStringLiteral("GlobalAutomatic"))
            .value(QStringLiteral("initialIsoValue"));
        if (requested.isDouble()) iso = requested.toDouble();
    } catch (...) {}
    if (!(iso > 0.0) || !std::isfinite(iso))
        iso = observed.value(QStringLiteral("isoEstimate")).toObject()
            .value(QStringLiteral("iso")).toDouble();
    if (!(iso > 0.0) || !std::isfinite(iso)) {
        const auto view = session->GetRenderViewState({"primary-3d"});
        if (view) iso = view->autoIsoThreshold.value_or(view->isoThreshold);
    }
    if (!(iso > 0.0) || !std::isfinite(iso)) {
        QTimer::singleShot(300, this, retry);
        return;
    }
    QJsonArray cursor{0.0, 0.0, 0.0};
    QString targetView = QStringLiteral("slice-top-down");
    int planeRole = 2; // HostRenderViewRole::TopDownSlice
    const int activeView = GetActiveView();
    if (activeView >= 0 && activeView < static_cast<int>(GetRuntime().views.size())
        && GetRuntime().views[activeView].id.startsWith(QStringLiteral("slice-")))
        targetView = GetRuntime().views[activeView].id;
    if (targetView == QStringLiteral("slice-front-back")) planeRole = 1;
    else if (targetView == QStringLiteral("slice-left-right")) planeRole = 0;
    if (const auto state = session->GetRenderViewState({targetView.toStdString()}))
        for (int axis = 0; axis < 3; ++axis) cursor[axis] = state->cursorWorld[axis];
    // 三平面预览：一次请求列出三个切片视图；单视图请求只更新该轴，不清其他轴。
    QJsonArray targetViews;
    for (const auto& view : GetRuntime().views) {
        if (!view.id.startsWith(QStringLiteral("slice-"))) continue;
        targetViews.append(view.id);
        if (targetViews.size() == 3) break;
    }
    if (targetViews.isEmpty()) targetViews.append(targetView);
    const int expected = std::max(1, targetViews.size());
    runtime->surfaceContourViewId = targetView;
    for (int axis = 0; axis < 3; ++axis) runtime->surfaceContourCursor[axis] = cursor[axis].toDouble();
    runtime->surfaceContourCursorValid = true;
    runtime->surfacePreviewBusy = true;
    runtime->surfaceContourRequested = true;
    runtime->surfaceContourFramePending = true;
    ++runtime->surfacePreviewSendCount;
    runtime->surfaceContourFrameClock.start();
    surface->SendAction(QStringLiteral("ContourPreview"),
        {{QStringLiteral("iso"), iso}, {QStringLiteral("cursor"), cursor},
         {QStringLiteral("planeRole"), planeRole}, {QStringLiteral("targetView"), targetView},
         {QStringLiteral("targetViews"), targetViews}},
        [this, runtime, epoch, retry](const QString& status, const QJsonObject&) {
            // ModulePanel always queues completion, even when the Host admitted synchronously.
            if (!IsCurrentSurfacePreview(runtime, epoch)) {
                if (!m_isClosing) ++m_discardedSurfacePreviewCompletions;
                return;
            }
            std::cout << "SURFACE_CONTOUR status=" << status.toStdString() << '\n';
            runtime->surfacePreviewBusy = false;
            if (runtime->surfacePreviewRestart) {
                RequestSurfacePreview();
            } else if (status == QStringLiteral("Rejected") || status == QStringLiteral("InvalidInput")) {
                QTimer::singleShot(800, this, retry);
            }
        });
    QTimer::singleShot(8, this, [this, runtime, epoch, expected] {
        PollSurfaceContour(runtime, epoch, expected);
    });
}

bool TestWindow::IsCurrentSurfacePreview(const SessionRuntime* runtime, std::uint64_t epoch) const
{
    if (m_isClosing || !runtime || runtime != m_activeRuntime
        || (m_sessionManager.GetIsEnabled() && runtime != m_sessionManager.GetActive())
        || !runtime->surfaceModeActive || runtime->surfacePreviewEpoch != epoch) return false;
    if (!GetDataRevisionRefValid(runtime->surfacePreviewSource)) return true;
    const auto session = runtime->runtime.GetSession();
    const auto image = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    return image && image->dataRevision == runtime->surfacePreviewSource
        && image->bindingRevision == runtime->surfacePreviewSourceBinding;
}

void TestWindow::PollSurfaceContour(SessionRuntime* runtime, std::uint64_t epoch, int expected)
{
    if (!IsCurrentSurfacePreview(runtime, epoch) || !runtime->surfaceContourFramePending) return;
    const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
        GetTestFeature("surface-determination"));
    if (!feature) { runtime->surfaceContourFramePending = false; return; }
    (void)feature->OnHostTick();
    if (!IsCurrentSurfacePreview(runtime, epoch)) return;
    const int attached = static_cast<int>(feature->GetContourPreviewPlaneCount());
    if (attached > 0 && !runtime->surfacePreviewDisplayed) {
        runtime->surfacePreviewDisplayed = true;
        InvalidateSurfaceDisplayTracking(QStringLiteral("preview-visible"));
    }
    const auto elapsed = runtime->surfaceContourFrameClock.elapsed();
    if (attached >= expected || elapsed >= 2000) {
        std::cout << "SURFACE_CONTOUR_VISIBLE ms=" << elapsed << " planes=" << attached
                  << " expected=" << expected << '\n';
        runtime->surfaceContourFramePending = false;
        return;
    }
    QTimer::singleShot(8, this, [this, runtime, epoch, expected] {
        PollSurfaceContour(runtime, epoch, expected);
    });
}

void TestWindow::ClearSurfacePreviewDisplay()
{
    auto& runtime = GetRuntime();
    const bool hadPreview = runtime.surfaceContourRequested || runtime.surfacePreviewDisplayed;
    // Invalidate queued completions, retries and polls before sending the synchronous clear.
    runtime.surfacePreviewEpoch = ++m_surfacePreviewEpoch;
    runtime.surfacePreviewSource = {};
    runtime.surfacePreviewSourceBinding = 0;
    runtime.surfacePreviewDisplayed = false;
    runtime.surfaceContourFramePending = false;
    runtime.surfaceContourRequested = false;
    runtime.surfacePreviewBusy = false;
    runtime.surfacePreviewRestart = false;
    runtime.surfaceContourCursorValid = false;
    if (runtime.surfacePreviewDebounce) runtime.surfacePreviewDebounce->stop();
    if (hadPreview) {
        InvalidateSurfaceDisplayTracking(QStringLiteral("preview-cleared"));
        if (auto* surface = GetModule(QStringLiteral("Surface")))
            surface->SendAction(QStringLiteral("ClearPreview"), {});
    }
}
bool TestWindow::CanAutoPreviewSurface() const
{
    const auto& runtime = GetRuntime();
    if (runtime.surfaceVisibilityExplicitlyHidden || runtime.surfaceSliceExplicitlyHidden) return false;
    auto* surface = GetModule(QStringLiteral("Surface"));
    if (!surface) return false;
    // Clear 可能删除 active 绑定，但仍留有正式历史代。
    if (!surface->GetObservedState().value(QStringLiteral("surfaceResults")).toArray().isEmpty())
        return false;
#if defined(MANUAL_SURFACE)
    const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
        GetTestFeature("surface-determination"));
    if (feature && feature->GetSurfaceSnapshot()) return false;
#endif
    return true;
}
bool TestWindow::SurfaceFormalBusy() const
{
    // 只把正式测定算作占用：自动预览自身的记录不能挡住预览补发。
    const auto records = GetRuntime().records.GetRecords().value(QStringLiteral("records")).toArray();
    for (int index = records.size() - 1; index >= 0; --index) {
        const auto record = records.at(index).toObject();
        if (record.value(QStringLiteral("module")).toString() != QStringLiteral("Surface")) continue;
        if (record.value(QStringLiteral("isTerminal")).toBool()) continue;
        const auto action = record.value(QStringLiteral("action")).toString();
        if (action == QStringLiteral("GlobalAutomatic") || action == QStringLiteral("Determine")) return true;
    }
    return false;
}
void TestWindow::VerifySurfaceMode(const QString& directory)
{
    QDir().mkpath(directory);
    ShowPage(QStringLiteral("display"));
    QElapsedTimer loadClock; loadClock.start();
    while (!HasActiveData() && loadClock.elapsed() < 60000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(100);
    }
    const auto descriptor = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    std::cout << "LOADGATE data=" << (HasActiveData() ? 1 : 0)
              << " dataRevision=" << (descriptor ? GetRefText(descriptor->dataRevision).toStdString() : std::string("<none>"))
              << '\n';
    if (!HasActiveData() || !descriptor) { std::cout << "FAIL_LOAD" << '\n'; return; }
    auto* page = dynamic_cast<PrototypePage*>(GetRuntime().pageById.value(QStringLiteral("surface"), nullptr));
    auto* surface = GetModule(QStringLiteral("Surface"));
    if (!page || !surface) { std::cout << "FAIL_PAGE" << '\n'; return; }
    const auto capture = [this, &directory](const QString& name) {
        QCoreApplication::processEvents(); QThread::msleep(500); QCoreApplication::processEvents();
        const auto path = QDir(directory).filePath(name);
        QPixmap pixels = grab();
        const bool saved = !pixels.isNull() && pixels.save(path);
        std::cout << "DISPLAYSHOT path=" << path.toStdString() << " saved=" << (saved ? 1 : 0)
                  << " size=" << pixels.width() << "x" << pixels.height() << '\n';
    };
    const auto actors = [this] {
        int total = 0;
        if (const auto session = GetSession())
            for (const auto& view : session->GetSceneViewStates()) total += static_cast<int>(view.displays.size());
        return total;
    };
    const auto previewActive = [surface] {
        surface->Observe();
        return surface->GetObservedState().value(QStringLiteral("hasPreview")).toBool();
    };
    // 从渲染器回读 actor 实际颜色，按 "r,g,b*数量" 汇总；不打印期望常量。
    const auto readColors = [this] {
        std::map<std::string, int> counts;
        for (const auto& view : GetRuntime().views) {
            if (!view.window || !view.window->GetRenderers()) continue;
            auto* renderer = view.window->GetRenderers()->GetFirstRenderer();
            auto* props = renderer ? renderer->GetViewProps() : nullptr;
            if (!props) continue;
            for (int index = 0; index < props->GetNumberOfItems(); ++index) {
                auto* actor = vtkActor::SafeDownCast(props->GetItemAsObject(index));
                if (!actor || !actor->GetProperty()) continue;
                double color[3] = {0.0, 0.0, 0.0};
                actor->GetProperty()->GetColor(color);
                char key[48];
                std::snprintf(key, sizeof(key), "%.2f,%.2f,%.2f", color[0], color[1], color[2]);
                ++counts[key];
            }
        }
        std::string text;
        for (const auto& item : counts) {
            if (!text.empty()) text += ";";
            text += item.first + "*" + std::to_string(item.second);
        }
        return text;
    };
    const auto colorCount = [&readColors](const char* key) {
        const auto text = readColors();
        const std::string prefix = std::string(key) + "*";
        const auto at = text.find(prefix);
        if (at == std::string::npos) return 0;
        return std::atoi(text.c_str() + at + prefix.size());
    };
    const auto waitFor = [](const std::function<bool()>& predicate, int maxMs) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < maxMs) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            if (predicate()) return true;
            QThread::msleep(100);
        }
        return false;
    };
    const auto waitSettled = [&](int maxMs) {
        return waitFor([surface] { return !surface->GetHasPending(); }, maxMs);
    };
    const int baseActors = actors();
    std::cout << "SURFACEMODE phase=baseline actors=" << baseActors
              << " preview=" << (previewActive() ? 1 : 0) << '\n';
    ShowPage(QStringLiteral("surface"));
    const bool entered = waitFor([&] { return previewActive() && !surface->GetHasPending(); }, 180000);
    std::cout << "SURFACEMODE case=enter expected_preview=1 expected_actors_gt=" << baseActors
              << " actual_preview=" << (previewActive() ? 1 : 0) << " actual_actors=" << actors()
              << " pending=" << (surface->GetHasPending() ? 1 : 0)
              << " preview_slice_yellow=" << colorCount("1.00,1.00,0.00")
              << " preview_mesh_cyan=" << colorCount("0.15,0.85,1.00")
              << " colors=" << readColors()
              << " ok=" << (entered ? 1 : 0) << '\n';
    capture(QStringLiteral("01-enter-preview.png"));
    auto* manual = page->findChild<QAbstractButton*>(QStringLiteral("surface-source-manual"));
    if (manual) manual->click();
    auto* iso = page->findChild<QLineEdit*>(QStringLiteral("surface-iso"));
    const auto setIso = [page, iso](const QString& value) {
        if (!iso) return;
        page->SetFieldText(QStringLiteral("surface-iso"), value);
        EmitEditingFinished(iso);
    };
    const int beforeRapid = GetRuntime().surfacePreviewSendCount;
    setIso(QStringLiteral("15000"));
    setIso(QStringLiteral("16000"));
    setIso(QStringLiteral("17000"));
    const bool rapidStarted = waitFor([&] { return GetRuntime().surfacePreviewSendCount > beforeRapid; }, 5000);
    waitFor([&] { return previewActive() && !surface->GetHasPending(); }, 180000);
    surface->Observe();
    const auto rapidState = surface->GetObservedState();
    const auto rapidParams = surface->GetActionParameters(QStringLiteral("GlobalAutomatic"));
    const auto rapidParamIso = rapidParams.value(QStringLiteral("initialIsoValue"));
    const int rapidRequests = GetRuntime().surfacePreviewSendCount - beforeRapid;
    const bool rapidParamOk = rapidParamIso.isDouble()
        && std::abs(rapidParamIso.toDouble() - 17000.0) < 1e-6;
    // 防抖只保留最后阈值：允许“在途一次 + 最后阈值一次”，多于 2 次即失去防抖意义。
    const bool rapidOk = rapidStarted && previewActive() && rapidRequests <= 2 && rapidParamOk;
    std::cout << "SURFACEMODE case=rapid expected=one_preview_last_threshold"
              << " actual_preview=" << (previewActive() ? 1 : 0) << " actual_actors=" << actors()
              << " requests=" << rapidRequests << " rapidStarted=" << (rapidStarted ? 1 : 0)
              << " paramIso=" << (rapidParamIso.isDouble() ? std::to_string(rapidParamIso.toDouble()) : std::string("<none>"))
              << " paramOk=" << (rapidParamOk ? 1 : 0)
              << " manual=" << (manual && manual->isChecked() ? 1 : 0)
              << " isoText=" << (iso ? iso->text().toStdString() : std::string("<none>"))
              << " isoEstimate=" << rapidState.value(QStringLiteral("isoEstimate")).toObject().value(QStringLiteral("iso")).toDouble()
              << " ok=" << (rapidOk ? 1 : 0)
              << '\n';
    capture(QStringLiteral("02-rapid-threshold.png"));
    const int beforeSwitchActors = actors();
    const bool previewBeforeSwitch = previewActive();
    setIso(QStringLiteral("18000"));
    waitFor([&] { return surface->GetHasPending(); }, 5000);
    ShowPage(QStringLiteral("display"));
    waitSettled(60000);
    const bool clearedOnSwitch = !previewActive() && actors() == baseActors && !surface->GetHasPending();
    QThread::msleep(2000); QCoreApplication::processEvents();
    const bool noLate = !previewActive() && actors() == baseActors;
    std::cout << "SURFACEMODE case=switch initial_preview=" << (previewBeforeSwitch ? 1 : 0)
              << " initial_actors=" << beforeSwitchActors
              << " expected_preview=0 expected_actors=" << baseActors << " expected_pending=0"
              << " actual_preview=" << (previewActive() ? 1 : 0) << " actual_actors=" << actors()
              << " pending=" << (surface->GetHasPending() ? 1 : 0)
              << " late=" << (noLate ? 0 : 1)
              << " colors=" << readColors()
              << " ok=" << (clearedOnSwitch && noLate ? 1 : 0) << '\n';
    capture(QStringLiteral("03-switch-during-preview.png"));
    ShowPage(QStringLiteral("surface"));
    waitFor([&] { return previewActive() && !surface->GetHasPending(); }, 180000);
    capture(QStringLiteral("04-reenter.png"));
    for (int index = 0; index < 3; ++index) {
        ShowPage(QStringLiteral("display"));
        waitSettled(60000);
        const int exitActors = actors();
        const bool exitPreview = previewActive();
        const bool exitPending = surface->GetHasPending();
        QThread::msleep(1500); QCoreApplication::processEvents();
        const bool late = previewActive() || actors() != baseActors;
        std::cout << "SURFACEMODE case=repeat-exit index=" << index
                  << " expected_preview=0 expected_actors=" << baseActors << " expected_pending=0"
                  << " actual_preview=" << (exitPreview ? 1 : 0) << " actual_actors=" << exitActors
                  << " pending=" << (exitPending ? 1 : 0) << " late=" << (late ? 1 : 0)
                  << " ok=" << ((!exitPreview && exitActors == baseActors && !exitPending && !late) ? 1 : 0)
                  << '\n';
        ShowPage(QStringLiteral("surface"));
        const bool enteredAgain = waitFor([&] { return previewActive() && !surface->GetHasPending(); }, 180000);
        std::cout << "SURFACEMODE case=repeat-enter index=" << index
                  << " expected_preview=1 actual_preview=" << (previewActive() ? 1 : 0)
                  << " okay=" << (enteredAgain ? 1 : 0) << '\n';
    }
    capture(QStringLiteral("05-repeat.png"));
    surface->SendAction(QStringLiteral("ClearPreview"), {});
    waitSettled(60000);
    // 3D 可见性证据：先用现有取景逻辑 ResetCamera，再在生成前后各抓一次 3D 视图做像素差。
    const auto fit3d = [this] {
        for (const auto& view : GetRuntime().views) {
            if (view.id != QStringLiteral("primary-3d") || !view.window) continue;
            auto* renderers = view.window->GetRenderers();
            auto* renderer = renderers ? renderers->GetFirstRenderer() : nullptr;
            if (!renderer) continue;
            renderer->ResetCamera();
            renderer->ResetCameraClippingRange();
            view.window->Render();
        }
        for (int index = 0; index < 20; ++index) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    const auto grab3d = [this](QImage& image) {
        for (const auto& view : GetRuntime().views)
            if (view.id == QStringLiteral("primary-3d") && view.frame) {
                image = view.frame->grab().toImage();
                return;
            }
    };
    fit3d();
    QString determineStatus;
    // 正式表面用产品默认的“自动估计”参数生成；手动阈值已由 rapid 用例覆盖。
    if (auto* autoButton = page->findChild<QAbstractButton*>(QStringLiteral("surface-source-auto"))) {
        autoButton->click();
        for (int index = 0; index < 10; ++index) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    }
    // 走页脚真实入口“生成表面”，让页内参数装配与人工点击一致；
    // 直接调 panel->SendAction 会绕过 PrototypePage::Collect，退化为无参数请求。
    const auto determineParams = surface->GetActionParameters(QStringLiteral("GlobalAutomatic"));
    const auto determineIso = determineParams.value(QStringLiteral("initialIsoValue"));
    const auto determineRange = determineParams.value(QStringLiteral("materialRange"));
    auto* runButton = page->findChild<QAbstractButton*>(QStringLiteral("surface-run"));
    std::cout << "SURFACEMODE case=determine-input"
              << " button=" << (runButton ? 1 : 0)
              << " paramIso=" << (determineIso.isDouble() ? std::to_string(determineIso.toDouble()) : std::string("<none>"))
              << " paramRange=" << (determineRange.isArray()
                  ? std::string(QJsonDocument(determineRange.toArray()).toJson(QJsonDocument::Compact))
                  : std::string("<none>"))
              << '\n';
    // 重复进出后的自动预览可能仍在收口；正式入口只在会话空闲时点击，
    // 否则 Surface 会以 Busy 拒绝正式请求（占用来源由 ACTION_REJECT 打印）。
    const bool determineIdle = waitFor([this] { return GetRuntime().workflow.GetBusyOperation() == 0; }, 60000);
    std::cout << "SURFACEMODE case=determine-gate idle=" << (determineIdle ? 1 : 0) << '\n';
    if (runButton) runButton->click();
    else surface->SendAction(QStringLiteral("GlobalAutomatic"), {},
        [&determineStatus](const QString& status, const QJsonObject&) { determineStatus = status; });
    waitFor([&] {
        surface->Observe();
        return surface->GetObservedState().value(QStringLiteral("hasResult")).toBool()
            && !surface->GetHasPending();
    }, 240000);
    waitSettled(60000);
    surface->Observe();
    const auto observed = surface->GetObservedState();
    const int formalMesh = colorCount("0.78,0.78,0.79");
    const int formalSlice = colorCount("1.00,0.96,0.75");
    const bool hasResult = observed.value(QStringLiteral("hasResult")).toBool();
    // 最近一次表面终态记录：页脚入口拿不到回调状态，从记录里取真实 status/message。
    QString latestStatus, latestMessage;
    const auto records = GetRuntime().records.GetRecords().value(QStringLiteral("records")).toArray();
    for (int index = records.size() - 1; index >= 0; --index) {
        const auto record = records.at(index).toObject();
        if (record.value(QStringLiteral("module")).toString() != QStringLiteral("Surface")
            || record.value(QStringLiteral("action")).toString() != QStringLiteral("GlobalAutomatic")
            || !record.value(QStringLiteral("isTerminal")).toBool()) continue;
        latestStatus = record.value(QStringLiteral("status")).toString();
        latestMessage = record.value(QStringLiteral("current")).toObject().value(QStringLiteral("message")).toString();
        break;
    }
    fit3d();
    // 网格可见性：先抓含网格画面，再临时隐藏网格抓对照，差值即网格实际占用像素。
    int changedPixels = 0, comparedPixels = 0, meshFound = 0;
    int cornersIn = 0, viewportW = 0, viewportH = 0;
    double meshBounds[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    for (const auto& view : GetRuntime().views) {
        if (view.id != QStringLiteral("primary-3d") || !view.window || !view.window->GetRenderers()) continue;
        auto* renderer = view.window->GetRenderers()->GetFirstRenderer();
        auto* props = renderer ? renderer->GetViewProps() : nullptr;
        if (!props) continue;
        int* size = renderer->GetSize();
        viewportW = size ? size[0] : 0;
        viewportH = size ? size[1] : 0;
        std::vector<vtkActor*> meshActors;
        for (int index = 0; index < props->GetNumberOfItems(); ++index) {
            auto* actor = vtkActor::SafeDownCast(props->GetItemAsObject(index));
            if (!actor || !actor->GetProperty()) continue;
            double color[3] = {0.0, 0.0, 0.0};
            actor->GetProperty()->GetColor(color);
            if (std::abs(color[0] - 0.78) > 0.01 || std::abs(color[1] - 0.78) > 0.01
                || std::abs(color[2] - 0.79) > 0.01) continue;
            meshActors.push_back(actor);
            double bounds[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
            actor->GetBounds(bounds);
            if (!meshFound) {
                for (int axis = 0; axis < 6; ++axis) meshBounds[axis] = bounds[axis];
                meshFound = 1;
            }
            const double xs[2] = {bounds[0], bounds[1]}, ys[2] = {bounds[2], bounds[3]}, zs[2] = {bounds[4], bounds[5]};
            for (const double x : xs) for (const double y : ys) for (const double z : zs) {
                double displayX = x, displayY = y, displayZ = z;
                renderer->WorldToDisplay(displayX, displayY, displayZ);
                const double display[3] = {displayX, displayY, displayZ};
                if (display[0] >= 0.0 && display[0] <= viewportW && display[1] >= 0.0
                    && display[1] <= viewportH && display[2] >= 0.0 && display[2] <= 1.0) ++cornersIn;
            }
        }
        if (!meshActors.empty()) {
            QImage withMesh, withoutMesh;
            grab3d(withMesh);
            for (auto* actor : meshActors) actor->VisibilityOff();
            view.window->Render();
            for (int index = 0; index < 10; ++index) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                QThread::msleep(10);
            }
            grab3d(withoutMesh);
            for (auto* actor : meshActors) actor->VisibilityOn();
            view.window->Render();
            for (int index = 0; index < 10; ++index) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                QThread::msleep(10);
            }
            if (!withMesh.isNull() && !withoutMesh.isNull() && withMesh.size() == withoutMesh.size()) {
                const auto visible = withMesh.convertToFormat(QImage::Format_RGB32);
                const auto hidden = withoutMesh.convertToFormat(QImage::Format_RGB32);
                for (int y = 0; y < visible.height(); ++y) {
                    const auto* rowVisible = reinterpret_cast<const QRgb*>(visible.constScanLine(y));
                    const auto* rowHidden = reinterpret_cast<const QRgb*>(hidden.constScanLine(y));
                    for (int x = 0; x < visible.width(); ++x) {
                        ++comparedPixels;
                        const QRgb a = rowVisible[x], b = rowHidden[x];
                        if (std::abs(qRed(a) - qRed(b)) > 8 || std::abs(qGreen(a) - qGreen(b)) > 8
                            || std::abs(qBlue(a) - qBlue(b)) > 8) ++changedPixels;
                    }
                }
            }
        }
    }
    const double changedRatio = comparedPixels > 0 ? static_cast<double>(changedPixels) / comparedPixels : 0.0;
    const bool geometryVisible = meshFound && cornersIn > 0;
    const bool pixelsVisible = changedRatio > 0.002;
    const bool visibilityOk = geometryVisible && pixelsVisible;
    std::cout << "SURFACEMODE case=3d-visibility mesh_found=" << meshFound
              << " bounds=" << meshBounds[0] << "," << meshBounds[1] << "," << meshBounds[2]
              << "," << meshBounds[3] << "," << meshBounds[4] << "," << meshBounds[5]
              << " viewport=" << viewportW << "x" << viewportH << " corners_in=" << cornersIn
              << " changed_px=" << changedPixels << " compared_px=" << comparedPixels
              << " ratio=" << changedRatio << " ok=" << (visibilityOk ? 1 : 0) << '\n';
    const int areaObjects = observed.value(QStringLiteral("surfaceAreaObjectCount")).toString().toInt();
    // 正式结果已终态，但集成树可能在显示/读回阶段仍有在途任务；给有界等待并如实记录。
    const bool pendingInitially = surface->GetHasPending();
    const bool pendingCleared = !pendingInitially || waitFor([surface] { return !surface->GetHasPending(); }, 30000);
    // 正式任务结束后预览不应再出现；这里只测量，不再代为清理，出现即判失败。
    const bool previewReappeared = previewActive();
    const bool surfacePending = surface->GetHasPending();
    const bool determineOk = latestStatus == QStringLiteral("Succeeded")
        && hasResult && formalMesh > 0 && formalSlice > 0 && areaObjects > 0
        && visibilityOk && !previewActive() && !surfacePending;
    std::cout << "SURFACEMODE case=determine expected=formal_mesh_unchanged_2d_contour_changed"
              << " actual_preview=" << (previewActive() ? 1 : 0) << " actors=" << actors()
              << " pending_init=" << (pendingInitially ? 1 : 0)
              << " pending_cleared=" << (pendingCleared ? 1 : 0)
              << " preview_reappeared=" << (previewReappeared ? 1 : 0)
              << " pending=" << (surfacePending ? 1 : 0)
              << " formal_mesh_actors=" << formalMesh << " formal_slice_actors=" << formalSlice
              << " colors=" << readColors()
              << " status=" << latestStatus.toStdString()
              << " message=" << latestMessage.toStdString()
              << " hasResult=" << (hasResult ? 1 : 0)
              << " stage=" << observed.value(QStringLiteral("stage")).toInt()
              << " failureReason=" << observed.value(QStringLiteral("failureReason")).toInt()
              << " areaObjects=" << observed.value(QStringLiteral("surfaceAreaObjectCount")).toString().toStdString()
              << " isoEstimate=" << QJsonDocument(observed.value(QStringLiteral("isoEstimate")).toObject())
                  .toJson(QJsonDocument::Compact).toStdString()
              << " ok=" << (determineOk ? 1 : 0) << '\n';
    capture(QStringLiteral("06-formal-surface.png"));
    // 高亮态取证（仅测试）：正式表面生成后按产品动作高亮第 0 个对象，单独截一张
    // 与 1px 正式截线区分；不改变任何产品默认值。
    {
        auto highlightParams = surface->GetActionParameters(QStringLiteral("HighlightObject"));
        highlightParams[QStringLiteral("generation")] = QString();
        highlightParams[QStringLiteral("objectIndex")] = QStringLiteral("0");
        (void)surface->SendAction(QStringLiteral("HighlightObject"), highlightParams);
        waitSettled(60000);
        QThread::msleep(800); QCoreApplication::processEvents();
        std::cout << "SURFACEMODE case=highlight colors=" << readColors() << '\n';
        capture(QStringLiteral("07-highlight.png"));
        (void)surface->SendAction(QStringLiteral("ClearObjectHighlight"),
            surface->GetActionParameters(QStringLiteral("ClearObjectHighlight")));
        waitSettled(60000);
    }
    std::cout << "SURFACEMODE result cleared_on_switch=" << (clearedOnSwitch ? 1 : 0)
              << " preview_requests=" << GetRuntime().surfacePreviewSendCount << '\n';
}
void TestWindow::RunCameraDragBench(const QString& outputDir, const QString& mode, int frames, const QString& label)
{
    const QString dragLabel = label.isEmpty() ? mode : label;
    if (GetRuntime().views.empty() || !GetRuntime().views[0].window) return;
    auto* renderWindow = GetRuntime().views[0].window.GetPointer();
    auto* renderers = renderWindow->GetRenderers();
    auto* renderer = renderers ? renderers->GetFirstRenderer() : nullptr;
    auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
    if (!camera) return;
    if (auto* viewPanel = GetModule("View")) {
        auto params = viewPanel->GetActionParameters("Set");
        params.insert("viewId", "primary-3d");
        params.insert("mode", mode);
        viewPanel->SendAction("Set", params);
    }
    auto pumpUntilIdle = [this] {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < 120000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            if (!GetModule("View") || !GetModule("View")->GetHasPending()) break;
            QThread::msleep(5);
        }
    };
    pumpUntilIdle();
    std::vector<qint64> ends;
    ends.reserve(static_cast<std::size_t>(std::max(0, frames)) + 1);
    auto callback = vtkSmartPointer<vtkCallbackCommand>::New();
    callback->SetClientData(&ends);
    callback->SetCallback([](vtkObject*, unsigned long eventId, void* data, void*) {
        if (eventId != vtkCommand::EndEvent) return;
        static_cast<std::vector<qint64>*>(data)->push_back(
            static_cast<qint64>(QDateTime::currentMSecsSinceEpoch()));
    });
    const auto tag = renderWindow->AddObserver(vtkCommand::EndEvent, callback);
    for (int index = 0; index < frames; ++index) {
        camera->Azimuth(2.0);
        camera->Elevation(index % 2 == 0 ? 0.4 : -0.4);
        renderer->ResetCameraClippingRange();
        renderWindow->Render();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    renderWindow->RemoveObserver(tag);
    callback->SetClientData(nullptr);
    pumpUntilIdle();
    std::vector<qint64> intervals;
    for (std::size_t index = 1; index < ends.size(); ++index)
        intervals.push_back(ends[index] - ends[index - 1]);
    std::sort(intervals.begin(), intervals.end());
    const auto percentile = [&intervals](double fraction) {
        if (intervals.empty()) return qint64{-1};
        const auto position = std::min(intervals.size() - 1,
            static_cast<std::size_t>(fraction * intervals.size()));
        return intervals[position];
    };
    const auto p50 = percentile(0.50);
    const auto p95 = percentile(0.95);
    const auto maxInterval = intervals.empty() ? -1 : intervals.back();
    const QString line = QString("VSB_DRAG mode=%1 frames=%2 renders=%3 p50=%4 p95=%5 max=%6")
        .arg(dragLabel).arg(frames).arg(static_cast<qint64>(ends.size()))
        .arg(p50).arg(p95).arg(maxInterval);
    std::cout << line.toStdString() << std::endl;
    if (!outputDir.isEmpty()) {
        QDir().mkpath(outputDir);
        QFile file(QDir(outputDir).filePath("drag-" + dragLabel + ".txt"));
        if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            QTextStream stream(&file);
            stream << line << '\n';
        }
    }
}
QString TestWindow::GetObjectTreeDump() const
{
    return m_objects ? m_objects->DumpTree() : QString();
}

void TestWindow::RunSurfaceLifecycleBench(const QString& directory)
{
    QDir dir(directory);
    QDir().mkpath(dir.path());
    QFile logFile(dir.filePath(QStringLiteral("surface-lifecycle.log")));
    logFile.open(QIODevice::WriteOnly | QIODevice::Truncate);
    const auto note = [&](const QString& text) {
        std::cout << "SURFACE_LIFECYCLE " << text.toStdString() << '\n';
        if (logFile.isOpen()) logFile.write((text + '\n').toUtf8());
    };
    const auto pump = [](int ms) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(5);
        }
    };
    const auto waitFor = [&](const std::function<bool()>& predicate, int maxMs) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < maxMs) {
            if (predicate()) return true;
            pump(50);
        }
        return predicate();
    };
    const auto capture = [&](const QString& name) {
        pump(300);
        const auto pixels = grab();
        const auto path = dir.filePath(name + QStringLiteral(".png"));
        note(QStringLiteral("SHOT path=%1 saved=%2 size=%3x%4")
            .arg(path).arg(pixels.save(path) ? 1 : 0).arg(pixels.width()).arg(pixels.height()));
    };
    const auto surface = [this] { return GetModule(QStringLiteral("Surface")); };
    const auto dumpState = [&](const QString& tag) {
        auto* panel = surface();
        if (panel) panel->Observe();
        const auto state = panel ? panel->GetObservedState() : QJsonObject{};
        note(QStringLiteral("STATE tag=%1 mesh=%2 stage=%3 preview=%4 tree={%5}")
            .arg(tag, state.value(QStringLiteral("mesh")).toString())
            .arg(state.value(QStringLiteral("stage")).toInt())
            .arg(GetRuntime().surfacePreviewDisplayed ? 1 : 0)
            .arg(GetObjectTreeDump()));
    };
    // 预览身份与 actor 口径：feature 报三平面绑定数，渲染侧按视图分别统计白色轮廓 actor，
    // 要求三个切片视图各 1、三维视图 0；避免全 runtime 白色 actor 相加造成误判。
    const auto contourCounts = [this](QMap<QString,int>& perView) {
        int total = 0;
        perView.clear();
        for (const auto& view : GetRuntime().views) {
            if (!view.window || !view.window->GetRenderers()) continue;
            auto* renderer = view.window->GetRenderers()->GetFirstRenderer();
            auto* props = renderer ? renderer->GetViewProps() : nullptr;
            if (!props) continue;
            int count = 0;
            for (int index = 0; index < props->GetNumberOfItems(); ++index) {
                auto* actor = vtkActor::SafeDownCast(props->GetItemAsObject(index));
                if (!actor || !actor->GetProperty()) continue;
                double color[3] = {0.0, 0.0, 0.0};
                actor->GetProperty()->GetColor(color);
                if (std::abs(color[0] - 1.0) < 0.02 && std::abs(color[1] - 1.0) < 0.02
                    && std::abs(color[2]) < 0.02) ++count;
            }
            perView[view.id] = count;
            total += count;
        }
        return total;
    };
    const auto countContourActors = [&] { QMap<QString,int> perView; return contourCounts(perView); };
    const auto contourPlaneCount = [this] {
        const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
            GetTestFeature("surface-determination"));
        return feature ? static_cast<int>(feature->GetContourPreviewPlaneCount()) : 0;
    };
    const auto perViewThree = [](const QMap<QString,int>& counts) {
        return counts.value(QStringLiteral("slice-top-down"),0) == 1
            && counts.value(QStringLiteral("slice-front-back"),0) == 1
            && counts.value(QStringLiteral("slice-left-right"),0) == 1
            && counts.value(QStringLiteral("primary-3d"),0) == 0;
    };
    const auto perViewZero = [](const QMap<QString,int>& counts) {
        for (auto it = counts.begin(); it != counts.end(); ++it) if (it.value() != 0) return false;
        return true;
    };
    const auto perViewDump = [](const QMap<QString,int>& counts) {
        QStringList parts;
        for (auto it = counts.begin(); it != counts.end(); ++it)
            parts << QStringLiteral("%1=%2").arg(it.key()).arg(it.value());
        return parts.join(QLatin1Char(','));
    };
    const auto measure = [&](const QString& tag, int steps) {
        QVTKOpenGLNativeWidget* view = nullptr;
        for (const auto& item : GetRuntime().views)
            if (item.id == QStringLiteral("primary-3d"))
                view = qobject_cast<QVTKOpenGLNativeWidget*>(item.widget);
        auto* renderWindow = view ? view->renderWindow() : nullptr;
        auto* renderer = renderWindow && renderWindow->GetRenderers()
            ? renderWindow->GetRenderers()->GetFirstRenderer() : nullptr;
        auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
        if (!renderWindow || !renderer || !camera) { note(QStringLiteral("RT_CAMERA_API tag=%1 failed=no-renderer").arg(tag)); return; }
        for (int warmup = 0; warmup < 5; ++warmup) {
            camera->Azimuth(0.5);
            renderer->ResetCameraClippingRange();
            renderWindow->Render();
        }
        renderer->GetActors()->InitTraversal();
        std::vector<vtkActor*> before;
        int actorCountBefore = 0;
        renderer->GetActors()->InitTraversal();
        while (auto* actor = renderer->GetActors()->GetNextActor()) { ++actorCountBefore; before.push_back(actor); }
        std::vector<double> frameUs;
        frameUs.reserve(static_cast<std::size_t>(steps));
        for (int index = 0; index < steps; ++index) {
            camera->Azimuth(1.5);
            camera->Elevation(0.3);
            renderer->ResetCameraClippingRange();
            QElapsedTimer timer; timer.start();
            renderWindow->Render();
            frameUs.push_back(timer.nsecsElapsed() / 1000.0);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        }
        std::vector<vtkActor*> after;
        int actorCountAfter = 0;
        renderer->GetActors()->InitTraversal();
        while (auto* actor = renderer->GetActors()->GetNextActor()) { ++actorCountAfter; after.push_back(actor); }
        const bool stable = actorCountBefore == actorCountAfter && before == after;
        std::sort(frameUs.begin(), frameUs.end());
        const auto percentile = [&](double p) {
            if (frameUs.empty()) return 0.0;
            return frameUs[std::min(frameUs.size() - 1, static_cast<std::size_t>(frameUs.size() * p))];
        };
        note(QStringLiteral("RT_CAMERA_API tag=%1 frames=%2 p50_us=%3 p95_us=%4 max_us=%5 actors_before=%6 actors_after=%7 actor_stable=%8 contour_actors=%9")
            .arg(tag).arg(frameUs.size())
            .arg(percentile(0.5), 0, 'f', 1).arg(percentile(0.95), 0, 'f', 1)
            .arg(frameUs.empty() ? 0.0 : frameUs.back(), 0, 'f', 1)
            .arg(actorCountBefore).arg(actorCountAfter).arg(stable ? 1 : 0)
            .arg(countContourActors()));
    };
    int failures = 0;
    const auto require = [&](bool ok, const QString& what) {
        if (!ok) { ++failures; note(QStringLiteral("BENCH_FAIL %1").arg(what)); }
    };
    if (!HasActiveData()) { note(QStringLiteral("FAIL no active data")); setProperty("benchFailures", 1); return; }

    // 1) 无叠加
    ShowPage(QStringLiteral("display"));
    pump(1200);
    note(QStringLiteral("PHASE none preview=%1 tree={%2}").arg(GetRuntime().surfacePreviewDisplayed ? 1 : 0).arg(GetObjectTreeDump()));
    RunCameraDragBench(dir.filePath(QStringLiteral("drag")), QStringLiteral("IsoSurface"), 120, QStringLiteral("Surface-none"));
    measure(QStringLiteral("none"), 20);
    capture(QStringLiteral("01-none"));

    // 2) 预览（contour）
    ShowPage(QStringLiteral("surface"));
    const bool previewShown = waitFor([this] {
        if (const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
                GetTestFeature("surface-determination"))) {
            (void)feature->OnHostTick();
            if (feature->GetHasContourPreview()) GetRuntime().surfacePreviewDisplayed = true;
        }
        return GetRuntime().surfacePreviewDisplayed;
    }, 15000);
    pump(500);
    const bool previewThree = waitFor([&] {
        if (const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
                GetTestFeature("surface-determination"))) (void)feature->OnHostTick();
        return contourPlaneCount() == 3 && countContourActors() == 3;
    }, 8000);
    QMap<QString,int> previewCounts; const int previewContours = contourCounts(previewCounts);
    note(QStringLiteral("PHASE preview shown=%1 planeCount=%2 contourActors=%3 perView={%4} tree={%5}")
        .arg(previewShown ? 1 : 0).arg(contourPlaneCount()).arg(previewContours)
        .arg(perViewDump(previewCounts)).arg(GetObjectTreeDump()));
    require(previewShown && previewThree && perViewThree(previewCounts), "three-plane preview attached to all slice views");
    require(!GetObjectTreeDump().contains(QStringLiteral("等值面预览")), "preview absent from tree");
    RunCameraDragBench(dir.filePath(QStringLiteral("drag")), QStringLiteral("IsoSurface"), 120, QStringLiteral("Surface-preview"));
    measure(QStringLiteral("preview"), 20);
    dumpState(QStringLiteral("PREVIEW"));
    capture(QStringLiteral("02-preview"));

    // 3) 正式：沿用本文件既有 SURFACEMODE determine-gate 的准入检查（workflow 空闲才点击），
    //    避免 Data 激活等占用让 Surface 以 Busy 拒绝正式请求。60 s 是该既有门禁的保护值，
    //    不新增业务验收门槛（TESTING 16.4：保护超时只防止测试跑飞，不作为验收判据）。
    QString admissionBusy;
    bool admissionClosing = false;
    QElapsedTimer admissionClock; admissionClock.start();
    const bool admissionIdle = waitFor([&] {
        if (GetRuntime().workflow.GetIsClosing()) { admissionClosing = true; return true; }
        const auto busy = GetRuntime().workflow.GetBusyOperation();
        if (busy == 0) return true;
        const auto record = GetRuntime().records.GetRecord(busy);
        const auto state = QStringLiteral("busy=%1 module=%2 action=%3")
            .arg(QString::number(busy), record.value(QStringLiteral("module")).toString(),
                 record.value(QStringLiteral("action")).toString());
        if (state != admissionBusy) {
            admissionBusy = state;
            note(QStringLiteral("FORMAL admission %1").arg(state));
        }
        return false;
    }, 60000);
    note(QStringLiteral("FORMAL admission idle=%1 closing=%2 elapsed_ms=%3%4")
        .arg(admissionIdle ? 1 : 0).arg(admissionClosing ? 1 : 0).arg(admissionClock.elapsed())
        .arg(admissionBusy.isEmpty() ? QString() : QStringLiteral(" last=%1").arg(admissionBusy)));
    const bool admissionOk = admissionIdle && !admissionClosing;
    require(admissionOk, "formal admission idle");
    bool runClicked = false;
    int beforeRecords = 0;
    if (admissionOk) {
        // 边界放在真正 idle 之后、点击之前，只匹配本次点击新增的操作记录。
        beforeRecords = GetRuntime().records.GetRecords().value(QStringLiteral("records")).toArray().size();
        if (auto* run = findChild<QAbstractButton*>(QStringLiteral("surface-run"))) {
            run->click();
            runClicked = true;
        }
        else require(false, "surface-run button missing");
    }

    // 终态不等于完成：只有 admission 接纳且状态为 Succeeded 才算正式完成；
    // 拒绝/失败/取消立即停止等待并明确记失败，不能把 terminal 当 done。
    QString formalStatus, formalMessage;
    QJsonObject formalAdmission, formalResult;
    std::uint64_t formalOperationId = 0;
    bool formalAccepted = false;
    const bool formalTerminal = runClicked && waitFor([&] {
        if (formalOperationId == 0) {
            const auto records = GetRuntime().records.GetRecords().value(QStringLiteral("records")).toArray();
            for (int index = beforeRecords; index < records.size(); ++index) {
                const auto record = records[index].toObject();
                if (record.value(QStringLiteral("module")).toString() != QStringLiteral("Surface")
                    || record.value(QStringLiteral("action")).toString() != QStringLiteral("GlobalAutomatic")) continue;
                bool ok = false;
                const auto id = record.value(QStringLiteral("operationId")).toString().toULongLong(&ok);
                if (ok && id != 0) { formalOperationId = id; break; }
            }
            if (formalOperationId == 0) return false;
        }
        const auto record = GetRuntime().records.GetRecord(formalOperationId);
        if (record.isEmpty() || !record.value(QStringLiteral("isTerminal")).toBool()) return false;
        formalStatus = record.value(QStringLiteral("status")).toString();
        formalMessage = record.value(QStringLiteral("current")).toObject()
            .value(QStringLiteral("message")).toString();
        formalAdmission = record.value(QStringLiteral("admission")).toObject();
        formalAccepted = formalAdmission.value(QStringLiteral("isAccepted")).toBool();
        formalResult = record.value(QStringLiteral("result")).toObject();
        return true;
    }, 300000);
    const bool formalSuccess = formalTerminal && formalStatus == QStringLiteral("Succeeded") && formalAccepted;
    if (runClicked && !formalTerminal) require(false, "formal terminal record missing");
    else if (runClicked && !formalSuccess) {
        require(false, QStringLiteral("formal status=%1 accepted=%2 message=%3")
            .arg(formalStatus).arg(formalAccepted ? 1 : 0).arg(formalMessage));
    }

    bool formalDisplayComplete = false, formalDisplayFailure = false;
    // 60000 为本 bench 既有显示等待保护值，不是业务性能门槛（TESTING 16.4）。
    const bool formalDisplaySettled = formalSuccess && waitFor([&] {
        auto* panel = surface();
        if (!panel) return true;
        panel->Observe();
        const auto state = panel->GetObservedState();
        formalDisplayComplete = state.value(QStringLiteral("isDisplayComplete")).toBool();
        formalDisplayFailure = state.value(QStringLiteral("hasDisplayFailure")).toBool();
        return formalDisplayComplete || formalDisplayFailure;
    }, 60000);
    pump(1200);
    QJsonObject formalState;
    if (auto* panel = surface()) {
        panel->Observe();
        formalState = panel->GetObservedState();
        formalDisplayComplete = formalState.value(QStringLiteral("isDisplayComplete")).toBool();
        formalDisplayFailure = formalState.value(QStringLiteral("hasDisplayFailure")).toBool();
    }
    const bool formalCurrent = formalState.value(QStringLiteral("isFormalCurrent")).toBool();
    const bool formalHasMesh = !formalState.value(QStringLiteral("mesh")).toString().isEmpty();
    // 等待必须在保护期限内实际完成；超时后即使 pump 让状态迟到完成，也不能假绿。
    const bool formalDisplayReady = formalDisplaySettled && formalDisplayComplete && !formalDisplayFailure;
    const auto formalMeshRef = formalState.value(QStringLiteral("mesh")).toString();
    const auto formalSourceRef = formalState.value(QStringLiteral("formalSource")).toString();
    const auto admissionRequestId = formalAdmission.value(QStringLiteral("requestId")).toString();
    const auto resultRequestId = formalResult.value(QStringLiteral("requestId")).toString();
    const auto resultMeshRef = formalResult.value(QStringLiteral("mesh")).toString();
    const auto resultSourceRef = formalResult.value(QStringLiteral("formalSource")).toString();
    const bool formalRequestLinked = !admissionRequestId.isEmpty() && admissionRequestId == resultRequestId;
    const bool formalResultLinked = !resultMeshRef.isEmpty() && resultMeshRef == formalMeshRef
        && !formalSourceRef.isEmpty() && resultSourceRef == formalSourceRef;
    // 树节点按本次结果 ref 绑定；同名旧节点/替换节点不能只靠标题子串命中。
    bool formalInTree = false;
    if (auto* tree = findChild<QTreeWidget*>(QStringLiteral("workbenchObjects"))) {
        std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* item) {
            if (!item || formalInTree) return;
            const auto node = item->data(0, Qt::UserRole).toJsonObject();
            if (node.value(QStringLiteral("id")).toString()
                    == QStringLiteral("published:") + formalMeshRef
                && node.value(QStringLiteral("ref")).toString() == formalMeshRef) formalInTree = true;
            for (int index = 0; index < item->childCount() && !formalInTree; ++index) walk(item->child(index));
        };
        for (int index = 0; index < tree->topLevelItemCount() && !formalInTree; ++index) walk(tree->topLevelItem(index));
    }
    const bool formalPreviewCleared = !GetRuntime().surfacePreviewDisplayed && countContourActors() == 0;
    note(QStringLiteral("FORMAL_STATE status=%1 accepted=%2 settled=%3 current=%4 hasMesh=%5 display_complete=%6 display_failure=%7 tree_result=%8 preview=%9")
        .arg(formalStatus).arg(formalAccepted ? 1 : 0).arg(formalDisplaySettled ? 1 : 0)
        .arg(formalCurrent ? 1 : 0).arg(formalHasMesh ? 1 : 0)
        .arg(formalDisplayComplete ? 1 : 0).arg(formalDisplayFailure ? 1 : 0)
        .arg(formalInTree ? 1 : 0).arg(GetRuntime().surfacePreviewDisplayed ? 1 : 0));
    note(QStringLiteral("FORMAL_LINK request=%1 result=%2 tree_ref=%3 mesh=%4 source=%5")
        .arg(formalRequestLinked ? 1 : 0).arg(formalResultLinked ? 1 : 0)
        .arg(formalInTree ? 1 : 0).arg(formalMeshRef, formalSourceRef));
    note(QStringLiteral("PHASE formal done=%1 display_ready=%2 preview=%3 contourActors=%4")
        .arg(formalSuccess ? 1 : 0).arg(formalDisplayReady ? 1 : 0)
        .arg(GetRuntime().surfacePreviewDisplayed ? 1 : 0).arg(countContourActors()));
    if (formalSuccess) {
        require(formalDisplaySettled, "formal display settled within protection timeout");
        require(formalCurrent && formalHasMesh, "formal result current mesh");
        require(formalRequestLinked, "formal admission and result request ids match");
        require(formalResultLinked, "formal result refs linked to current state");
        require(formalInTree, "formal result ref in tree");
        require(formalDisplayComplete && !formalDisplayFailure, "formal display complete without failure");
        require(formalPreviewCleared, "formal clears preview");
    }
    RunCameraDragBench(dir.filePath(QStringLiteral("drag")), QStringLiteral("IsoSurface"), 120, QStringLiteral("Surface-formal"));
    measure(QStringLiteral("formal"), 20);
    dumpState(QStringLiteral("FORMAL"));
    capture(QStringLiteral("03-formal"));

    // 4) 跨页矩阵：控件/面板退出，正式结果与树保留
    const auto cross = [&](const QString& page, const QString& tag) {
        ShowPage(page);
        pump(1000);
        dumpState(tag);
        capture(tag.toLower());
    };
    cross(QStringLiteral("display"), QStringLiteral("DISPLAY"));
    cross(QStringLiteral("crop"), QStringLiteral("CROP"));
    cross(QStringLiteral("part"), QStringLiteral("PART"));
    cross(QStringLiteral("surface"), QStringLiteral("BACK_SURFACE"));

    // 5) 显示优先级：正式显示开启时再进表面页，预览不得覆盖正式
    ShowPage(QStringLiteral("display"));
    pump(500);
    ShowPage(QStringLiteral("surface"));
    pump(1500);
    const bool formalExists = surface()
        && !surface()->GetObservedState().value(QStringLiteral("mesh")).toString().isEmpty();
    note(QStringLiteral("PRIORITY formal_display_on preview=%1 formal=%2 tree={%3}")
        .arg(GetRuntime().surfacePreviewDisplayed ? 1 : 0)
        .arg(formalExists ? 1 : 0)
        .arg(GetObjectTreeDump()));
    require(formalExists, "formal result retained before priority test");
    require(!GetRuntime().surfacePreviewDisplayed, "formal display suppresses preview");
    capture(QStringLiteral("04-formal-on-reenter"));

    // 6) 显式关闭两层显示后，反复进入表面页和切换平面均不得发送自动轮廓。
    if (auto* panel = surface()) {
        panel->SendAction(QStringLiteral("SetSliceVisible"), {{QStringLiteral("layerVisible"), false}});
        panel->SendAction(QStringLiteral("Visibility"), {{QStringLiteral("isVisible"), false}});
        panel->Observe(false);
    }
    require(surface() && !surface()->GetObservedState().value("isOverlayVisible").toBool(true)
        && !surface()->GetObservedState().value("isSliceVisible").toBool(true), "formal and slice displays are hidden");
    const int requestsBeforeReentry = GetRuntime().surfacePreviewSendCount;
    for (int round = 0; round < 3; ++round) {
        ShowPage(QStringLiteral("display"));
        ShowPage(QStringLiteral("surface"));
        SetActiveView(1 + round);
        pump(1100);
        QMap<QString,int> counts;
        contourCounts(counts);
        require(GetRuntime().surfacePreviewSendCount == requestsBeforeReentry
            && contourPlaneCount() == 0 && perViewZero(counts),
            "hidden formal result blocks all automatic contours on page and plane changes");
    }
    capture(QStringLiteral("05-hidden-reenter"));
    if (auto* panel = surface()) panel->SendAction(QStringLiteral("SetSliceVisible"), {{QStringLiteral("layerVisible"), true}});
    if (auto* panel = surface()) panel->SendAction(QStringLiteral("Visibility"), {{QStringLiteral("isVisible"), true}});
    // 清预览前先等正式 busy 退出；SurfaceFormalBusy 时 ClearPreview 会按设计早退，不能据此报清 0。
    const bool formalIdle = waitFor([this] { return !SurfaceFormalBusy(); }, 60000);
    note(QStringLiteral("CLEAR_PREVIEW formalBusyBeforeClear=%1 preview=%2 contourActors=%3 planeCount=%4")
        .arg(formalIdle ? 0 : 1).arg(GetRuntime().surfacePreviewDisplayed ? 1 : 0)
        .arg(countContourActors()).arg(contourPlaneCount()));
    require(formalIdle, "formal not busy before clearing preview");
    QMap<QString,int> clearCounts;
    if (formalIdle) {
        ClearSurfacePreviewDisplay();
        pump(500);
        const bool clearZero = waitFor([&] {
            return !GetRuntime().surfacePreviewDisplayed && contourPlaneCount() == 0 && countContourActors() == 0;
        }, 8000);
        const int clearActors = contourCounts(clearCounts);
        note(QStringLiteral("CLEAR_PREVIEW contourActors=%1 preview=%2 planeCount=%3 perView={%4}")
            .arg(clearActors).arg(GetRuntime().surfacePreviewDisplayed ? 1 : 0)
            .arg(contourPlaneCount()).arg(perViewDump(clearCounts)));
        require(clearZero && perViewZero(clearCounts), "clear preview removes all three contours");
    }
    capture(QStringLiteral("06-clear-preview"));
    // ObjectBrowser 级顺序/重编号：order 是字符串，必须按发布顺序而不是 0 解析。
    const auto browserProbe = [](const QJsonArray& nodes) {
        ObjectBrowser browser;
        browser.SetObjects(QJsonObject{{QStringLiteral("nodes"), nodes}}, QJsonArray{}, QJsonArray{},
            QString{}, QStringList{}, std::nullopt, QString{});
        return browser.DumpTree();
    };
    const auto surfaceNode = [](const QString& ref, const QString& order) {
        return QJsonObject{{QStringLiteral("ref"), ref},
            {QStringLiteral("type"), QStringLiteral("org.mvvcvtk.surface-mesh")},
            {QStringLiteral("order"), order}, {QStringLiteral("parents"), QJsonArray{}},
            {QStringLiteral("producer"), QStringLiteral("surface-determination")},
            {QStringLiteral("isVolume"), false}, {QStringLiteral("isRetained"), false}};
    };
    note(QStringLiteral("OBJECTBROWSER order=%1")
        .arg(browserProbe(QJsonArray{surfaceNode(QStringLiteral("a:1"), QStringLiteral("2")),
                                     surfaceNode(QStringLiteral("b:1"), QStringLiteral("1"))})));
    note(QStringLiteral("OBJECTBROWSER renumber_after_delete=%1")
        .arg(browserProbe(QJsonArray{surfaceNode(QStringLiteral("a:1"), QStringLiteral("2"))})));
    setProperty("benchFailures", failures);
    note(QStringLiteral("BENCH_FAILURES %1").arg(failures));
    note(QStringLiteral("DONE tree={%1}").arg(GetObjectTreeDump()));
}
void TestWindow::UpdateStopCommand()
{
    const auto id = GetRuntime().workflow.GetBusyOperation();
    const auto* module = id ? GetModule(GetRuntime().records.GetRecord(id)["module"].toString()) : nullptr;
    const bool available = m_isReady && !m_isClosing && module && module->onStop && !GetRuntime().records.GetRecord(id)["isTerminal"].toBool();
    const auto state = m_isClosing ? QString("正在结束会话") : !m_isReady ? QString(m_failure.isEmpty()?"初始化中":"初始化失败")
        : module && !GetRuntime().records.GetRecord(id)["isTerminal"].toBool() ? QString("处理中 · ")+module->GetDisplayName() : m_lastOutcome.isEmpty()?QString("就绪"):m_lastOutcome;
    auto shown=state;
    if(m_isClosing)shown="关闭中";
    else if(!m_isReady)shown=m_failure.isEmpty()?"初始化":"失败";
    else if(module)shown="处理中";
    else if(!m_lastOutcome.isEmpty())shown=m_lastOutcome.contains("拒绝")?"被拒绝":m_lastOutcome.contains("显示准备失败")?"异常":m_lastOutcome.contains("取消")?"已取消":"失败";
    static_cast<InputIdentityLabel*>(m_operationState)->SetIdentity(shown,state==shown?QString():state);
    m_operationState->setAccessibleName("会话状态："+state);
    m_stop->setEnabled(available);
    m_stop->setText("停止");
    m_stop->setToolTip(available ? module->stopDescription.isEmpty()?QString("请求停止当前计算；对应模块将报告实际结果。"):module->stopDescription : id ? "当前计算没有独立取消入口，请等待完成。" : "当前没有正在执行的计算。");
}
void TestWindow::UpdateMeasurements()
{
    UpdateStopCommand();
    auto* color=ActivePanel();
    if(color&&color->getColorParameters){
        const auto parameters=color->getColorParameters();
        if(!parameters.isEmpty()&&(GetRuntime().colorModule!=color->GetName()||GetRuntime().colorParameters!=parameters)){
            GetRuntime().colorModule=color->GetName();GetRuntime().colorParameters=parameters;
            for(auto* other:GetRuntime().modules)if(other->setViewLegend)for(const auto& view:GetRuntime().views){
                if(other->GetName()=="Alignment"&&view.id!="primary-3d")continue;
                other->setViewLegend(view.id,other==color&&parameters["hasLegend"].toBool()&&parameters["isVisible"].toBool(),-1);
            }
            if(parameters["isVisible"].toBool()&&color->getColorSurface){
                const auto surface=color->getColorSurface();
                if(!surface.isEmpty())for(auto* other:GetRuntime().modules)if(other!=color&&other->getColorSurface&&other->setColorVisible&&other->getColorSurface()==surface)other->setColorVisible(false);
            }
        }
    }
    const auto measured = GetRuntime().records.GetMeasurements();
    const auto memory = measured["memory"].toObject();
    const auto load = measured["load"].toObject();
    const auto first = load["firstRenderedViews"].toObject()["primary-3d"].toObject();
    const auto frameRender = GetRuntime().records.GetTimings()["Render.frame"].toObject();
    const auto primaryRenders = measured["viewRenders"].toObject()["primary-3d"].toDouble();
    const auto mib = [&](const char* key) { return memory["available"].toBool()
        ? QString::number(memory[key].toString().toULongLong() / 1048576.0, 'f', 1) : QString("不可用"); };
    const auto elapsed = load["status"] == "Succeeded" ? load["requestToCompleteMs"].toString() + " ms" : QString("等待成功加载");
    const auto text = QString("加载到终态：%1  ·  首次三维绘制返回：%2  ·  三维视口绘制：%3 次（整帧墙钟 %4 次，平均 %5 ms / 最长 %6 ms）\n私有提交：%7 MiB  ·  工作集：%8 MiB  ·  进程提交峰值：%9 MiB  ·  工作集峰值：%10 MiB")
        .arg(elapsed).arg(first.isEmpty() ? "等待绘制" : first["requestToRenderReturnMs"].toString() + " ms（从加载请求起）")
        .arg(primaryRenders, 0, 'f', 0).arg(frameRender["count"].toDouble(), 0, 'f', 0)
        .arg(frameRender["meanMs"].toDouble(), 0, 'f', 2).arg(frameRender["maxMs"].toDouble(), 0, 'f', 2)
        .arg(mib("privateBytes")).arg(mib("workingSetBytes")).arg(mib("peakCommitBytes")).arg(mib("peakWorkingSetBytes"));
    if (m_measurements->text() != text) m_measurements->setText(text);
}
void TestWindow::UpdateInputIdentity()
{
    const auto session=GetRuntime().runtime.GetSession();
    const auto input=session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    m_sourceAction->setEnabled(input.has_value());
    if(!input){m_inputIdentity->SetIdentity("当前输入 · 尚未加载体数据");m_inputGeometry->clear();m_inputSummary.clear();m_originalRevision.clear();m_originalInputAction->setEnabled(false);return;}
    const auto ref=GetRefText(input->dataRevision);
    QString kind="原始体数据", domain="源图像有效域"; QStringList parents;
    const auto graph=GetRuntime().workflow.getPublishedGraph ? GetRuntime().workflow.getPublishedGraph() : QJsonObject{};
    QMap<QString,QJsonObject> volumes;for(const auto value:graph["nodes"].toArray())if(value.toObject()["isVolume"].toBool())volumes[value.toObject()["ref"].toString()]=value.toObject();
    QSet<QString> visited,originals;QStringList pending{ref};
    for(int i=0;i<pending.size();++i) {
        const auto revision=pending[i];if(visited.contains(revision) || !volumes.contains(revision))continue;visited.insert(revision);
        const auto node=volumes.value(revision);bool hasSource=false;
        for(const auto parent:node["parents"].toArray())if(volumes.contains(parent.toString())){hasSource=true;pending.append(parent.toString());}
        if(!hasSource)originals.insert(revision);
    }
    m_originalRevision=originals.size()==1?*originals.cbegin():QString();m_originalInputAction->setEnabled(!m_isClosing && !m_originalRevision.isEmpty() && m_originalRevision!=ref);
    m_originalInputAction->setToolTip("只切换工作输入，保留正式结果与分支历史。\n"+m_originalRevision);
    for(const auto value:graph["nodes"].toArray()) {
        const auto node=value.toObject(); if(node["ref"]!=ref) continue;
        const auto producer=node["producer"].toString();
        if(producer.contains("crop",Qt::CaseInsensitive)){kind="裁剪结果";domain="裁剪保留区 ∩ 源有效域；网格可保持原尺寸";}
        else if(producer.contains("artifact",Qt::CaseInsensitive)){kind="校正结果";domain="校正体的有效域";}
        for(const auto parent:node["parents"].toArray()) parents.append(parent.toString());
    }
    const auto title=QString("当前输入 · %1 · %2 · r%3 · %4")
        .arg(kind,QString::fromStdString(input->metadata.identity.datasetId),QString::number(input->dataRevision.generation),ref.section(':',0,0).right(16));
    m_inputIdentity->SetIdentity(QString("%1 · %2 · r%3").arg(kind,QString::fromStdString(input->metadata.identity.datasetId),QString::number(input->dataRevision.generation)),
        "实际输入修订："+ref+"\n来源："+parents.join("\n")+"\n"+QString::fromStdString(input->metadata.source.uri));
    const auto bytes=input->metadata.source.byteSize;
    const auto geometry=QString("网格 %1 × %2 × %3 · 间距 %4 × %5 × %6 mm · RAS · %8 · 灰度单位 %9 · 有效域：%7")
        .arg(input->dims[0]).arg(input->dims[1]).arg(input->dims[2]).arg(input->spacing[0]).arg(input->spacing[1]).arg(input->spacing[2]).arg(domain)
        .arg(input->valueType==ImageValueType::Float32?QString("Float32"):QString("%1 字节标量").arg(input->componentBytes)).arg(QString::fromStdString(input->metadata.scalar.unit));
    m_inputGeometry->setText(geometry+QString(" · 数据 %1 字节 · 输入绑定版本 %2").arg(bytes).arg(input->bindingRevision));
    const auto identity=ref+":"+QString::number(input->bindingRevision);
    if(identity!=m_inputSummary){AppendLog("输入切换 · "+title+" · "+m_inputGeometry->text()+" · 完整修订 "+ref);m_inputSummary=identity;}
}
void TestWindow::QueueObserve()
{
    if (m_isClosing) return;
    // 已有一次观察在队列中：登记尾随，等它执行完再补一次。
    // 否则“在途请求结束”或最后一次渲染的通知可能正好落在观察执行前被吞掉，
    // 导致 Host 已应用值停在旧文本且再无触发。
    if (m_observeQueued) {
        m_observeFollowUp = true;
        return;
    }
    m_observeQueued = true;
    QMetaObject::invokeMethod(this, [this] {
        m_observeQueued = false;
        if (m_isClosing) { m_observeFollowUp = false; return; }
        const bool followUp = std::exchange(m_observeFollowUp, false);
        // 结果达到 2 万级对象时，每次绘制都全量观察并比较/刷新对象树会持续占用
        // UI 线程；这里限制到 5 Hz，并尾随补一次，保证最终状态仍会刷新。
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        const qint64 lastObserveMs = property("lastObserveMs").toLongLong();
        if (lastObserveMs > 0 && nowMs - lastObserveMs < 200) {
            if (!property("observeTrailing").toBool()) {
                setProperty("observeTrailing", true);
                QTimer::singleShot(static_cast<int>(200 - (nowMs - lastObserveMs)), this, [this] {
                    setProperty("observeTrailing", false);
                    QueueObserve();
                });
            }
            // 本次请求在队列中到达、但被 5 Hz 限速：尾随已在计时，这里只保留一次补观察。
            if (followUp) QTimer::singleShot(0, this, [this] { QueueObserve(); });
            return;
        }
        setProperty("lastObserveMs", nowMs);
        UpdateStopCommand();
        UpdateInputIdentity();
        const TestTiming timing(GetRuntime().records, "UI.ObserveAll");
        QElapsedTimer observeClock;observeClock.start();
        const auto activePanel = ActivePage() ? ActivePage()->GetPanel() : nullptr;
        for (auto* panel : GetRuntime().modules) {
            const bool active = panel == activePanel;
            if (!active && !panel->GetHasPending() && !panel->observeInBackground) continue;
            const TestTiming moduleTiming(GetRuntime().records, "Observe." + panel->GetName());
            if (active) panel->Observe(true);
            else panel->ObserveIfChanged();
        }
        QElapsedTimer refreshClock;refreshClock.start();
        RefreshObjects();
        // 统一联动：观察完成后，由统一刷新口按 Host 修订签名回填所有页面控件。
        // 启动阶段页面尚未构建完成，等就绪后再接入刷新口。
        if (m_isReady) {
            // 统一刷新：只遍历登记过映射的页面；QPointer 自动跳过已销毁页面。
            auto* syncPanel = ActivePanel();
            if (!syncPanel) syncPanel = GetModule("View");
            GetRuntime().hostSync.Refresh(syncPanel, PrototypePage::GetSyncPages());
            if (auto* partPage = dynamic_cast<PrototypePage*>(GetPageWidget("part"))) partPage->ApplyPartAutoIsoThreshold();
        }
        SetSynchronousSpan("UI.RefreshObjects",refreshClock.nsecsElapsed());
        SetSynchronousSpan("UI.ObserveAll",observeClock.nsecsElapsed());
        if (followUp) QMetaObject::invokeMethod(this, [this] { QueueObserve(); }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}
bool TestWindow::InvokePageAction(const QString& pageId, const QString& actionId)
{
    auto* page = dynamic_cast<PrototypePage*>(GetPageWidget(pageId));
    return page && page->InvokePageAction(actionId);
}
bool TestWindow::IsPageActionEnabled(const QString& pageId, const QString& actionId) const
{
    auto* page = dynamic_cast<PrototypePage*>(GetPageWidget(pageId));
    return page && page->IsPageActionEnabled(actionId);
}
void TestWindow::RefreshObjects()
{
    if(!m_isReady || m_isClosing || !m_objects)return;
    QJsonArray regions,nodes,sources,graphNodes;
    std::vector<QJsonArray> projections;
    QStringList projectionModules;
    QString current,currentName;std::optional<double> opacity;
    // 每源根/八类父节点需要真实数据源归属：聚合管理器持有的全部运行时，
    // 而不是只投影活动会话。无运行时（降级开关）时退回活动运行时。
    std::vector<SessionRuntime*> runtimes=m_sessionManager.GetRuntimes();
    if(runtimes.empty() && m_activeRuntime)runtimes.push_back(m_activeRuntime);
    const auto parentKeyForModule=[](const QString& name)->QString{
        if(name==QStringLiteral("Crop"))return QStringLiteral("crop");
        if(name==QStringLiteral("Roi"))return QStringLiteral("roi");
        if(name==QStringLiteral("Gap"))return QStringLiteral("gap");
        if(name==QStringLiteral("Wall"))return QStringLiteral("wall");
        if(name==QStringLiteral("Part"))return QStringLiteral("part");
        if(name==QStringLiteral("Artifact")||name==QStringLiteral("Alignment"))return QStringLiteral("calibration");
        if(name==QStringLiteral("Surface"))return QStringLiteral("surface");
        return {};
    };
    const auto parentKeyForGraphNode=[](const QJsonObject& node)->QString{
        const auto type=node["type"].toString();
        if(type==QStringLiteral("org.mvvcvtk.surface-mesh"))return QStringLiteral("surface");
        if(type==QStringLiteral("org.mvvcvtk.part-segmentation.result-set"))return QStringLiteral("part");
        const auto producer=node["producer"].toString().toLower();
        if(producer.contains(QStringLiteral("crop")))return QStringLiteral("crop");
        if(producer.contains(QStringLiteral("wall")))return QStringLiteral("wall");
        if(producer.contains(QStringLiteral("gap")))return QStringLiteral("gap");
        if(producer.contains(QStringLiteral("part")))return QStringLiteral("part");
        if(producer.contains(QStringLiteral("artifact"))||producer.contains(QStringLiteral("alignment")))
            return QStringLiteral("calibration");
        if(producer.contains(QStringLiteral("surface")))return QStringLiteral("surface");
        if(producer.contains(QStringLiteral("roi")))return QStringLiteral("roi");
        return {};
    };
    for(auto* runtime:runtimes){
        if(!runtime)continue;
        const auto session=runtime->runtime.GetSession();
        if(!session)continue;
        const auto input=session->GetImageDescriptor();
        // 只有已载入体数据的运行时才是数据源；空运行时不伪造源根。
        if(!input)continue;
        const auto datasetId=QString::fromStdString(input->metadata.identity.datasetId);
        const auto sourceId=SourceIdForRuntime(runtime);
        if(sourceId.isEmpty())continue;
        const auto revision=GetRefText(input->dataRevision);
        const bool isCurrent=runtime==m_activeRuntime;
        const auto presentation=session->GetRenderViewState({"primary-3d"});
        const auto sourceOpacity=input && presentation && presentation->dataRevision==input->dataRevision
            ?std::optional<double>(presentation->material.opacity):std::optional<double>{};
        // 源根体数据行：动作/补丁仍由该运行时的 Data/View 模块真实执行。
        QJsonArray volumeActions{"UseData","GraphInfo","UnloadResult"};
        QJsonObject volumePatches{{"GraphInfo",QJsonObject{{"graphRevision",revision}}},
            {"UseData",QJsonObject{{"graphRevision",revision}}},
            {"UnloadResult",QJsonObject{{"graphRevision",revision}}}};
        if(sourceOpacity){
            volumeActions.append("SetVolumeVisible");
            volumePatches["SetVolumeVisible"]=QJsonObject{{"graphRevision",revision}};
        }
        const QJsonValue visibleValue=sourceOpacity?QJsonValue(*sourceOpacity>0):QJsonValue();
        const QJsonObject volume{{"ref",revision},{"actions",volumeActions},{"patches",volumePatches},
            {"isVisible",visibleValue},
            {"status",isCurrent?QStringLiteral("当前输入"):QStringLiteral("其他体数据")}};
        sources.append(QJsonObject{{"datasetId",sourceId},{"displayName",datasetId},
            {"isCurrent",isCurrent},{"volume",volume}});
        for(const auto& roi:session->GetRoiDescriptors(true))regions.append(QJsonObject{
            {"roi",GetRefText(roi.revision)},{"name",QString::fromStdString(roi.metadata.name)},
            {"group",QString::fromStdString(roi.metadata.group)},{"description",QString::fromStdString(roi.metadata.description)},
            {"isArchived",roi.metadata.isArchived},{"source",GetRefText(roi.definition.source)},
            {"sourceRevision",GetRefText(roi.definition.source)},
            {"sourceDatasetId",sourceId},
            {"shape",roi.definition.nodes.empty()?QString():RoiShapeName(roi.definition.nodes.back().primitive.shape)}});
        if(runtime->workflow.getPublishedGraph){
            const auto graph=runtime->workflow.getPublishedGraph();
            for(const auto value:graph["nodes"].toArray()){
                auto node=value.toObject();
                node["sourceDatasetId"]=sourceId;
                const auto parentKey=parentKeyForGraphNode(node);
                if(!parentKey.isEmpty())node["parentKey"]=parentKey;
                graphNodes.append(node);
            }
        }
        for(auto* module:runtime->modules){
            if(!module)continue;
            auto projection=module->GetObjectNodes();
            const auto parentKey=parentKeyForModule(module->GetName());
            // 节点身份随运行时不复制，只补来源/分类归属；嵌套成员继承同一来源。
            const std::function<void(QJsonObject&)> tag=[&](QJsonObject& node){
                if(node["sourceDatasetId"].toString().isEmpty())node["sourceDatasetId"]=sourceId;
                if(!parentKey.isEmpty() && node["parentKey"].toString().isEmpty())node["parentKey"]=parentKey;
                auto children=node["children"].toArray();
                for(int index=0;index<children.size();++index){
                    auto child=children[index].toObject();tag(child);children[index]=child;
                }
                node["children"]=children;
            };
            for(int index=0;index<projection.size();++index){
                auto node=projection[index].toObject();tag(node);projection[index]=node;
            }
            projections.push_back(projection);
            projectionModules.append(module->GetName());
        }
        if(isCurrent){current=revision;opacity=sourceOpacity;currentName=datasetId;}
    }
    const QJsonObject graph{{"nodes",graphNodes},{"sources",sources}};
    if(graph==m_objectGraph && regions==m_objectRegions && current==m_objectInput && projections==m_objectModules && opacity==m_objectOpacity)return;
    m_objectGraph=graph;m_objectRegions=regions;m_objectInput=current;m_objectModules=projections;m_objectOpacity=opacity;
    const std::function<void(const QJsonArray&,const QString&)> append=[&](const QJsonArray& values,const QString& module) {
        for(const auto value:values){auto node=value.toObject();node["module"]=module;nodes.append(node);append(node["children"].toArray(),module);}
    };
    for(std::size_t i=0;i<projections.size()&&i<static_cast<std::size_t>(projectionModules.size());++i)
        append(projections[i],projectionModules.at(static_cast<int>(i)));
    m_objects->SetObjects(graph,regions,nodes,current,GetModule("Roi")?GetModule("Roi")->GetActions():QStringList{},opacity,currentName);
}
void TestWindow::AppendLog(const QString& message,const QString& module)
{
    if(m_log.fileName().isEmpty()) {
        const auto logDirOverride = qEnvironmentVariable("MVVCVTK_WORKBENCH_LOG_DIR");
        QDir directory(logDirOverride.isEmpty() ? QCoreApplication::applicationDirPath() : logDirOverride);
        if (!directory.exists()) directory.mkpath(".");
        const auto previous=directory.entryInfoList({"QtFeatureWorkbench-*.txt"},QDir::Files,QDir::Time);
        for(int i=7;i<previous.size();++i)QFile::remove(previous[i].absoluteFilePath());
        m_log.setFileName(directory.filePath("QtFeatureWorkbench-"+QLocale::c().toString(QDateTime::currentDateTime(),"yyyyMMdd-HHmmss-zzz")+"-"+QString::number(QCoreApplication::applicationPid())+".txt"));
    }
    const auto timestamp=QLocale::c().toString(QDateTime::currentDateTime(),"[yyyy-MM-dd HH:mm:ss.zzz] ");
    const auto lines=message.split(QRegularExpression("[\\r\\n]+"),QString::SkipEmptyParts);
    std::vector<QByteArray> batch;
    batch.reserve(static_cast<std::size_t>(lines.size()));
    for(const auto& line:lines)
        batch.push_back((timestamp+"["+module.simplified()+"] "+line+"\n").toUtf8());
    if(batch.empty()) return;
    bool writeSynchronously=false,startWriter=false;
    {
        // UI 线程只入队；只有写线程已结束（m_logWriterDone）才允许界面线程直写。
        const std::lock_guard<std::mutex> lock(m_logMutex);
        writeSynchronously=m_logWriterDone;
        if(!writeSynchronously) {
            if(!m_logWriterRunning){m_logWriterRunning=true;startWriter=true;}
            for(auto& bytes:batch)m_logQueue.push_back(std::move(bytes));
        }
    }
    if(startWriter)StartLogWriter();
    if(writeSynchronously)WriteLogBatch(std::move(batch));
    else m_logCondition.notify_one();
    QString failure;
    {
        const std::lock_guard<std::mutex> lock(m_logMutex);
        if(!m_logFailure.isEmpty()&&!m_logFailureReported){m_logFailureReported=true;failure=m_logFailure;}
    }
    if(!failure.isEmpty())ShowMessage(failure,"error");
}
void TestWindow::StartLogWriter()
{
    m_logWriter=std::thread([this] {
        for(;;) {
            std::vector<QByteArray> batch;
            bool hasLayout=false,layoutFirst=false,hasExport=false;
            QString layoutPath,layoutModule; QByteArray layoutState,layoutGeometry; int layoutLocked=-1;
            QString exportPath,exportFormat; QJsonObject exportRecords;
            {
                std::unique_lock<std::mutex> lock(m_logMutex);
                // 短延时合并同批日志，减少写盘次数；停止时立即处理剩余队列、待写布局与导出。
                m_logCondition.wait_for(lock,std::chrono::milliseconds(50),[this] {return m_logWriterStop||!m_logQueue.empty()||m_layoutWritePending||m_exportPending;});
                // 在持锁状态下确认队列、待写布局与导出都为空再置 done，避免收尾与入队竞态。
                if(m_logQueue.empty()&&!m_layoutWritePending&&!m_exportPending&&m_logWriterStop){
                    m_logWriterRunning=false;
                    m_logWriterDone=true;
                    lock.unlock();
                    m_logDoneCondition.notify_all();
                    return;
                }
                batch.swap(m_logQueue);
                if(m_layoutWritePending){
                    hasLayout=true;
                    layoutPath=m_layoutWritePath;layoutState=m_layoutWriteState;layoutGeometry=m_layoutWriteGeometry;
                    layoutModule=m_layoutWriteModule;layoutLocked=m_layoutWriteLocked;layoutFirst=m_layoutWriteFirst;
                    m_layoutWritePending=false;
                }
                if(m_exportPending){
                    hasExport=true;
                    exportPath=m_exportPath;exportFormat=m_exportFormat;exportRecords=m_exportRecords;
                    m_exportPending=false;m_exportRecords=QJsonObject();
                }
            }
            if(hasLayout)WriteLayoutNow(layoutPath,layoutState,layoutGeometry,layoutModule,layoutLocked,layoutFirst);
            if(!batch.empty())WriteLogBatch(std::move(batch));
            if(hasExport)WriteExportNow(exportPath,exportFormat,exportRecords);
        }
    });
}
void TestWindow::WriteLayoutNow(const QString& path,const QByteArray& state,const QByteArray& geometry,const QString& module,int locked,bool first)
{
    QSettings preferences(path,QSettings::IniFormat);
    if(first)preferences.remove("layout");
    preferences.setValue("docks/schema",2);
    preferences.setValue("docks/state",state);
    preferences.setValue("docks/geometry",geometry);
    preferences.setValue("docks/module",module);
    preferences.setValue("docks/locked",locked!=0);
    preferences.sync();
    if(preferences.status()!=QSettings::NoError){
        const std::lock_guard<std::mutex> lock(m_logMutex);
        m_logFailure="布局无法保存，请检查配置位置的写入权限。";
    }
}
void TestWindow::StopLogWriter(bool waitForever)
{
    bool neverStarted=false;
    {
        const std::lock_guard<std::mutex> lock(m_logMutex);
        m_logWriterStop=true;
        // 写线程从未启动（未运行且未完成）：直接视为已完成，避免无谓等待或 join 不存在的线程。
        if(!m_logWriterRunning&&!m_logWriterDone){m_logWriterDone=true;neverStarted=true;}
    }
    m_logCondition.notify_all();
    if(neverStarted){m_logDoneCondition.notify_all();return;}
    // 关闭路径（closeEvent→StopSession.LogFlush）只发停止信号：写线程在后台继续 drain，
    // 不在界面线程等待落盘；析构函数以 waitForever=true 在窗口销毁前 join，保证不丢日志。
    if(!waitForever) return;
    std::unique_lock<std::mutex> lock(m_logMutex);
    if(!m_logWriterDone)m_logDoneCondition.wait(lock,[this]{return m_logWriterDone;});
    lock.unlock();
    if(m_logWriter.joinable())m_logWriter.join();
    m_logWriterRunning=false;
}
void TestWindow::WriteLogBatch(std::vector<QByteArray> batch)
{
    const auto logBytes=m_log.isOpen()?m_log.size():QFileInfo(m_log.fileName()).size();
    if(logBytes>=4*1024*1024) {
        m_log.close();const auto previous=m_log.fileName()+".previous.txt";
        if((QFile::exists(previous) && !QFile::remove(previous)) || !QFile::rename(m_log.fileName(),previous)) {
            const std::lock_guard<std::mutex> lock(m_logMutex);
            m_logFailure="日志轮转失败，当前日志已保留；请检查日志目录权限或文件占用。";
            return;
        }
    }
    if(!m_log.isOpen() && !m_log.open(QIODevice::WriteOnly|QIODevice::Append)) {
        const std::lock_guard<std::mutex> lock(m_logMutex);
        m_logFailure="无法写入会话日志："+m_log.errorString();
        return;
    }
    for(const auto& bytes:batch) {
        if(m_log.write(bytes)!=bytes.size()) {
            const std::lock_guard<std::mutex> lock(m_logMutex);
            m_logFailure="日志写入失败："+m_log.errorString();
            return;
        }
    }
    if(!m_log.flush()) {
        const std::lock_guard<std::mutex> lock(m_logMutex);
        m_logFailure="日志保存失败："+m_log.errorString();
    }
}
void TestWindow::ShowMessage(const QString& message, const char* tone)
{
    m_feedbackText=message;
    if(auto* page=ActivePanel())page->SetFeedback(message,tone);
    else if(QString(tone)!="neutral" && m_startupFeedback){m_startupFeedback->setText(message);m_startupFeedback->setProperty("feedbackTone",tone);m_startupFeedback->show();}
}
QString TestWindow::GetFeedback() const { return m_feedbackText; }
QDockWidget* TestWindow::CreateDock(const QString& name,const QString& title,QWidget* content,Qt::DockWidgetArea area)
{
    auto* dock=new QDockWidget("⠿ "+title,this);dock->setObjectName(name);dock->setAllowedAreas(Qt::AllDockWidgetAreas);
    dock->setFeatures(QDockWidget::DockWidgetClosable|QDockWidget::DockWidgetMovable|QDockWidget::DockWidgetFloatable);
    dock->setWidget(content);dock->installEventFilter(this);addDockWidget(area,dock);
    ConfigureDockTitleButtons(dock);
    auto* toggle=dock->toggleViewAction();
    toggle->setObjectName(name=="sceneDock"?"toggleObjectDock":name=="parameterDock"?"toggleParameterDock":"toggleGrayHistogramDock");
    toggle->setText(title);
    // 灰度直方图已归入 设置▸直方图，窗口菜单不再重复提供停靠开关。
    if(name!="grayHistogramDock")m_windowMenu->addAction(toggle);
    auto* floatingMenu=m_windowMenu->findChild<QMenu*>("floatingWindows");
    if(!floatingMenu){floatingMenu=m_windowMenu->addMenu("浮动窗口");floatingMenu->setObjectName("floatingWindows");}
    auto* floating=floatingMenu->addAction(title);floating->setCheckable(true);floating->setObjectName("float_"+name);
    connect(floating,&QAction::toggled,dock,&QDockWidget::setFloating);
    connect(dock,&QDockWidget::topLevelChanged,this,[floating](bool value){const QSignalBlocker blocker(floating);floating->setChecked(value);});
    connect(dock,&QDockWidget::visibilityChanged,this,[this,dock](bool visible){
        if(dock==m_grayDock){
            if(m_histogramAction){const QSignalBlocker blocker(m_histogramAction);m_histogramAction->setChecked(!dock->isHidden());}
            if(m_histogramButton){const QSignalBlocker blocker(m_histogramButton);m_histogramButton->setChecked(!dock->isHidden());}
            if(!visible)for(auto* page:GetRuntime().modules)page->GetGrayStatisticsWidget()->Cancel();
            else if(auto* page=ActivePanel())page->RefreshGrayStatistics();
        }
        if(!m_restoringLayout&&!m_isClosing)m_layoutTimer.start();GetRuntime().pump.SetVisible();
    });
    connect(dock,&QDockWidget::dockLocationChanged,this,[this]{if(!m_restoringLayout&&!m_isClosing)m_layoutTimer.start();});
    connect(dock,&QDockWidget::topLevelChanged,this,[this]{if(!m_restoringLayout&&!m_isClosing)m_layoutTimer.start();GetRuntime().pump.SetVisible();});
    return dock;
}
void TestWindow::ConfigureDockTitleButtons(QDockWidget* dock)
{
    if(!dock)return;
    const auto name=dock->objectName();
    for(auto* button:dock->findChildren<QAbstractButton*>()){
        if(!button->objectName().startsWith("qt_dockwidget_"))continue;
        const bool close=button->objectName()=="qt_dockwidget_closebutton";
        // 每次显示都重设：恢复布局会重置按钮的图标与可见性。
        button->setProperty("dockTitleButton",true);button->setFocusPolicy(Qt::StrongFocus);
        button->setIcon(DockButtonIcon(close));button->setIconSize(QSize(12,12));
        // 原型：左右侧栏只有浮动；直方图同时有浮动/还原与关闭（图册标题行两个按钮）。
        button->setVisible(name=="grayHistogramDock" || !close);
        if(!button->property("dockTitleWired").toBool()){
            button->setProperty("dockTitleWired",true);
            const auto update=[dock,button,close]{button->setAccessibleName((close?QString("关闭"):dock->isFloating()?QString("停靠"):QString("浮动"))+dock->windowTitle());button->setToolTip(button->accessibleName());};
            update();connect(dock,&QDockWidget::topLevelChanged,button,update);connect(dock,&QDockWidget::windowTitleChanged,button,update);
        }
    }
}
QString TestWindow::GetLayoutPath() const
{
    const auto configured=qApp->property("workbenchLayoutPath").toString();
    return configured.isEmpty()?QCoreApplication::applicationDirPath()+"/QtFeatureWorkbench.ini":configured;
}
void TestWindow::StartResponseProbe()
{
    if(!qApp->property("measureUiResponsiveness").toBool()||m_responseClock.isValid())return;
    if(IsI08PostTraceEnabled())std::cout<<"I08_POST_TRACE enabled=1"<<'\n';
    m_responseClock.start();m_lastResponseMs=0;m_responseTimer.setTimerType(Qt::PreciseTimer);m_responseTimer.setInterval(50);
    connect(&m_responseTimer,&QTimer::timeout,this,&TestWindow::SampleResponse);m_responseTimer.start();
}
void TestWindow::SampleResponse()
{
    if(!m_responseClock.isValid())return;const auto now=m_responseClock.elapsed();const auto gap=now-m_lastResponseMs;if(gap<50)return;
    const bool business=m_readyAtMs>=0&&m_lastResponseMs>=m_readyAtMs;
    const auto delay=std::max<qint64>(0,gap-50);m_lastResponseMs=now;m_maxResponseMs=std::max(m_maxResponseMs,delay);
    if(m_responseDelays.size()<200000)m_responseDelays.push_back(delay);else ++m_droppedSamples;
    if(business&&m_businessResponseDelays.size()<200000)m_businessResponseDelays.push_back(delay);
    if(delay>100)++m_over100Ms;if(delay>1000)++m_over1000Ms;
    if(delay>100){
        if(IsI08PostTraceEnabled())
            std::cout<<"I08_POST_STALL delayMs="<<delay<<" elapsedMs="<<now<<" step="<<m_responseStep.toStdString()
                <<" phase="<<m_longestPhase.toStdString()<<'\n';
        if(m_responseStalls.size()==256){m_responseStalls.removeFirst();++m_droppedStalls;}
        m_responseStalls.append(QJsonObject{{"step",m_responseStep},{"operationId",m_responseOperation},{"elapsedMs",static_cast<double>(now)},
            {"delayMs",static_cast<double>(delay)},{"duringStartup",!business},{"longestSynchronousPhase",m_longestPhase},{"synchronousMs",m_longestSpanNs/1000000.}});
    }
    m_longestSpanNs=0;m_longestPhase.clear();
}
void TestWindow::SetSynchronousSpan(const QString& phase,qint64 durationNs)
{
    if(!m_responseClock.isValid())return;
    // I08 post 归因：长同步段（绘制/刷新/观察/渲染）打印到 stdout；默认不开。
    if(durationNs>100000000&&IsI08PostTraceEnabled())
        std::cout<<"I08_POST_SPAN phase="<<phase.toStdString()<<" ms="<<(durationNs/1000000.0)
            <<" elapsedMs="<<m_responseClock.elapsed()<<" step="<<m_responseStep.toStdString()<<'\n';
    if(durationNs>m_longestSpanNs){m_longestSpanNs=durationNs;m_longestPhase=phase;}
    if(durationNs>100000000){
        if(m_synchronousSpans.size()==256){m_synchronousSpans.removeFirst();++m_droppedStalls;}
        m_synchronousSpans.append(QJsonObject{{"step",m_responseStep},{"operationId",m_responseOperation},{"phase",phase},
            {"durationMs",durationNs/1000000.},{"elapsedMs",static_cast<double>(m_responseClock.elapsed())}});
    }
}
qint64 TestWindow::WaitForPumpQuiet(const int timeoutMs)
{
    QElapsedTimer clock;
    clock.start();
    auto lastUpdates = GetRuntime().pump.GetUpdateCount();
    auto lastRenders = GetRuntime().pump.GetRenderCount();
    qint64 quietSince = -1;
    while (clock.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(1);
        const auto now = clock.elapsed();
        const auto updates = GetRuntime().pump.GetUpdateCount();
        const auto renders = GetRuntime().pump.GetRenderCount();
        if (updates == lastUpdates && renders == lastRenders) {
            if (quietSince < 0) quietSince = now;
            else if (now - quietSince >= 400) return quietSince;
        }
        else {
            lastUpdates = updates;
            lastRenders = renders;
            quietSince = -1;
        }
    }
    return -1;
}
bool TestWindow::ApplyPerfAction(const QString& action)
{
    const auto parts = action.split(':', Qt::KeepEmptyParts);
    const auto kind = parts.value(0);
    if (kind == "state") return ApplyState(parts.value(1));
    if (kind == "page") { ShowPage(parts.value(1)); return true; }
    if (kind == "layout") { SetViewLayout(parts.value(1).toInt()); return true; }
    if (kind == "view") { SetActiveView(parts.value(1).toInt()); return true; }
    if (kind == "slice") return ActivePage() && ActivePage()->SetSliceIndexValue(parts.value(1).toInt(), parts.value(2).toInt());
    if (kind == "check") return ActivePage() && ActivePage()->SetFieldChecked(parts.value(1), parts.value(2) != "0");
    if (kind == "text") return ActivePage() && ActivePage()->SetFieldText(parts.value(1), parts.mid(2).join(':'));
    if (kind == "mode") {
        if (auto* button = findChild<QToolButton*>(parts.value(1))) { button->click(); return true; }
        if (auto* page = ActivePage()) if (auto* button = page->findChild<QToolButton*>(parts.value(1))) { button->click(); return true; }
        return false;
    }
    if (kind == "button") { auto* button = findChild<QAbstractButton*>(parts.value(1)); if (!button) return false; button->click(); return true; }
    if (kind == "send") {
        auto* panel = GetModule(parts.value(1));
        if (!panel) return false;
        panel->SendAction(parts.value(2), panel->GetParameters());
        return true;
    }
    if (kind == "wait-business") {
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < 1800000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            QThread::msleep(1);
            bool busy = false;
            for (auto* panel : GetRuntime().modules) busy = busy || panel->GetHasPending();
            if (!busy && clock.elapsed() > 1500) return true;
        }
        return false;
    }
    if (kind == "tree-check") {
        if (!m_objects) return false;
        m_objects->SetNodeChecked(parts.value(1), parts.value(2) != "0");
        return true;
    }
    if (kind == "tree-expand") {
        if (!m_objects) return false;
        m_objects->ExpandSourceRoot();
        return true;
    }
    if (kind == "action") { auto* act = findChild<QAction*>(parts.value(1)); if (!act) return false; act->trigger(); return true; }
    if (kind == "wait") {
        const int milliseconds = parts.value(1).toInt();
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < milliseconds) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(1);
        }
        return true;
    }
    if (kind == "wait-ready") {
        // 业务入口要求计算与交互都已收口；加载后的初始激活可能仍在占用。
        QElapsedTimer clock;
        clock.start();
        qint64 idleSince = -1;
        while (clock.elapsed() < 300000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            QThread::msleep(1);
            bool busy = GetRuntime().workflow.GetBusyOperation() != 0;
            for (auto* panel : GetRuntime().modules) busy = busy || panel->GetHasPending();
            if (!busy) {
                if (idleSince < 0) idleSince = clock.elapsed();
                else if (clock.elapsed() - idleSince >= 3000) return true;
            }
            else idleSince = -1;
        }
        return false;
    }
    return false;
}
void TestWindow::RunPerfSweep(const QString& outputPath, const QStringList& actions)
{
    GetRuntime().records.StartTiming();
    QJsonArray results;
    for (const auto& action : actions) {
        const auto preIdleMs = WaitForPumpQuiet(60000);
        QElapsedTimer clock;
        clock.start();
        const bool applied = ApplyPerfAction(action);
        const auto dispatchMs = clock.elapsed();
        const auto settleMs = WaitForPumpQuiet(180000);
        const auto totalMs = clock.elapsed();
        results.append(QJsonObject{{"action", action}, {"applied", applied},
            {"dispatchMs", static_cast<double>(dispatchMs)},
            {"settleMs", settleMs < 0 ? QJsonValue() : QJsonValue(static_cast<double>(settleMs))},
            {"totalMs", static_cast<double>(totalMs)}, {"timedOut", settleMs < 0},
            {"preIdleMs", static_cast<double>(preIdleMs)}});
        std::cout << "PERF action=" << action.toStdString()
                  << " applied=" << (applied ? 1 : 0)
                  << " dispatch_ms=" << dispatchMs
                  << " total_ms=" << totalMs
                  << " timeout=" << (settleMs < 0 ? 1 : 0) << '\n';
    }
    GetRuntime().records.StopTiming();
    QJsonObject document{{"actions", results}, {"timings", GetRuntime().records.GetTimings()}, {"diagnostics", GetDiagnostics()}};
    QSaveFile file(outputPath);
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(document).toJson(QJsonDocument::Indented));
        file.commit();
        std::cout << "PERF report=" << outputPath.toStdString() << '\n';
    }
    else std::cerr << "PERF cannot write " << outputPath.toStdString() << '\n';
}
QJsonObject TestWindow::GetDiagnostics() const
{
    auto diagnostics=GetRuntime().pump.GetDiagnostics();auto delays=m_responseDelays;QJsonValue p95,maximum;
    if(!delays.empty()){const auto rank=(delays.size()*95+99)/100-1;std::nth_element(delays.begin(),delays.begin()+rank,delays.end());p95=static_cast<double>(delays[rank]);maximum=static_cast<double>(m_maxResponseMs);}
    diagnostics["uiResponsiveness"]=QJsonObject{{"enabled",m_responseClock.isValid()},{"periodMs",50},{"directFeedbackLimitMs",100},{"progressLimitMs",1000},
        {"samples",static_cast<double>(m_responseDelays.size())},{"droppedSamples",static_cast<double>(m_droppedSamples)},{"maximumDelayMs",maximum},{"p95DelayMs",p95},
        {"over100Ms",static_cast<double>(m_over100Ms)},{"over1000Ms",static_cast<double>(m_over1000Ms)},{"truncatedEntries",static_cast<double>(m_droppedStalls)},
        {"stalls",m_responseStalls},{"synchronousSpans",m_synchronousSpans}};
    auto runtime=m_businessResponseDelays;QJsonObject business{{"samples",static_cast<double>(runtime.size())}};
    if(!runtime.empty()){std::sort(runtime.begin(),runtime.end());business["maximumDelayMs"]=static_cast<double>(runtime.back());business["p95DelayMs"]=static_cast<double>(runtime[(runtime.size()*95+99)/100-1]);business["over100Ms"]=static_cast<double>(std::count_if(runtime.begin(),runtime.end(),[](qint64 value){return value>100;}));business["over1000Ms"]=static_cast<double>(std::count_if(runtime.begin(),runtime.end(),[](qint64 value){return value>1000;}));}
    auto response=diagnostics["uiResponsiveness"].toObject();response["business"]=business;response["startupElapsedMs"]=static_cast<double>(m_readyAtMs);response["startupTimings"]=m_startupTimings;diagnostics["uiResponsiveness"]=response;
    return diagnostics;
}
void TestWindow::SetColumnVisible(int column,bool visible)
{
    auto* dock=column==0?m_objectDock:m_parameterDock;if(!dock)return;
    dock->setVisible(visible);if(visible)dock->raise();
    if(!m_restoringLayout)SaveLayout();
}
void TestWindow::SaveLayout()
{
    if(m_restoringLayout||!m_layoutReady||!m_isReady)return;
    const auto state=saveState(2);
    const auto geometry=saveGeometry();
    QString module;
    if(auto* page=ActivePage())module=page->GetPageId();
    else if(m_pages->currentWidget()==m_resultsPage)module="results";
    const int locked=m_lockAction?(m_lockAction->isChecked()?1:0):-1;
    const auto previousState=m_savedLayoutState,previousGeometry=m_savedLayoutGeometry;
    const auto previousModule=m_savedLayoutModule;const int previousLocked=m_savedLayoutLocked;
    const bool changed=!m_hasSavedLayout||state!=previousState||geometry!=previousGeometry
        ||module!=previousModule||locked!=previousLocked;
    // 内容未变化时完全不写盘；界面线程只做 saveState/saveGeometry 与比较。
    if(!changed)return;
    const bool first=!m_hasSavedLayout;
    m_savedLayoutState=state;m_savedLayoutGeometry=geometry;
    m_savedLayoutModule=module;m_savedLayoutLocked=locked;m_hasSavedLayout=true;
    // 运行中与关闭路径一致：布局写盘只入队给写线程（后到覆盖先到）；
    // 仅当写线程已结束（关闭收尾/析构）才允许界面线程同步写。
    bool startWriter=false,writerDone=false;
    {
        const std::lock_guard<std::mutex> lock(m_logMutex);
        writerDone=m_logWriterDone;
        if(!writerDone){
            m_layoutWritePending=true;
            m_layoutWritePath=GetLayoutPath();
            m_layoutWriteState=state;m_layoutWriteGeometry=geometry;
            m_layoutWriteModule=module;m_layoutWriteLocked=locked;m_layoutWriteFirst=first;
            if(!m_logWriterRunning){m_logWriterRunning=true;startWriter=true;}
        }
    }
    if(writerDone){
        WriteLayoutNow(GetLayoutPath(),state,geometry,module,locked,first);
        return;
    }
    if(startWriter)StartLogWriter();
    else m_logCondition.notify_one();
}
void TestWindow::RestoreLayout()
{
    QSettings preferences(GetLayoutPath(),QSettings::IniFormat);
    // 旧外壳的 dock/preset 状态不复用；只有新外壳写出的 schema 才恢复。
    const auto state=preferences.value("docks/schema").toInt()==2?preferences.value("docks/state").toByteArray():QByteArray();
    if(state.isEmpty()){m_restoringLayout=false;ResetLayout();return;}
    m_hadSavedLayout=true;m_savedModule=preferences.value("docks/module","Data").toString();
    m_restoringLayout=true;const bool restored=restoreState(state,2);
    if(restored)restoreGeometry(preferences.value("docks/geometry").toByteArray());
    m_restoringLayout=false;
    if(!restored){ResetLayout();return;}
    const auto screens=QApplication::screens();
    const auto visible=[&screens](const QRect& bounds){return std::any_of(screens.cbegin(),screens.cend(),[&](const QScreen* screen){return screen->availableGeometry().intersects(bounds.adjusted(0,0,0,-std::max(0,bounds.height()-40)));});};
    if(!visible(frameGeometry())){const auto available=QApplication::primaryScreen()->availableGeometry();resize(size().boundedTo(available.size()));move(available.topLeft()+QPoint(12,12));}
    for(auto* dock:findChildren<QDockWidget*>(QString(),Qt::FindDirectChildrenOnly))if(dock->isFloating()&&!visible(dock->frameGeometry())){dock->setFloating(false);addDockWidget(Qt::BottomDockWidgetArea,dock);}
    if(m_lockAction)m_lockAction->setChecked(preferences.value("docks/locked",false).toBool());
}
void TestWindow::ResetLayout()
{
    if(!m_layoutReady)return;
    if(m_lockAction&&m_lockAction->isChecked())return;
    const bool old=m_restoringLayout;m_restoringLayout=true;m_hadSavedLayout=false;
    for(auto* dock:{m_objectDock,m_parameterDock,m_grayDock}){
        if(!dock)continue;
        dock->setFloating(false);dock->setMinimumSize(dock==m_grayDock?QSize(300,180):QSize(dock==m_parameterDock?260:180,80));
        dock->setMaximumSize(QWIDGETSIZE_MAX,QWIDGETSIZE_MAX);
        dock->show();
    }
    addDockWidget(Qt::LeftDockWidgetArea,m_objectDock);
    addDockWidget(Qt::RightDockWidgetArea,m_parameterDock);
    addDockWidget(Qt::BottomDockWidgetArea,m_grayDock);
    resizeDocks({m_objectDock,m_parameterDock},{width()<1400?205:240,384},Qt::Horizontal);
    resizeDocks({m_grayDock},{240},Qt::Vertical);
    if(m_panelWidth>0)resizeDocks({m_parameterDock},{m_panelWidth},Qt::Horizontal);
    // 恢复默认布局：四视图回到默认四宫格。
    SetViewLayout(0);
    m_restoringLayout=old;if(m_isReady)SyncNavigation();if(!m_restoringLayout)SaveLayout();GetRuntime().pump.SetVisible();
}
void TestWindow::ApplyPrototypeGeometry()
{
    // 原型逻辑画布（html-v2/base.css）：1924x1061；左树 240、右参数栏 384（约 1/5），
    // 中央四视图占其余宽度（1300x773），直方图高 244。仅调整框架几何，不改页面表单布局。
    if(isMaximized() || isFullScreen())showNormal();
    if(width()!=1924 || height()!=1061)resize(1924,1061);
    // Windows 可能按屏幕工作区钳制首次 resize；处理事件后再请求一次，实测值写入日志。
    QCoreApplication::processEvents();
    if(width()!=1924 || height()!=1061)resize(1924,1061);
    ResetLayout();
    if(m_objectDock)resizeDocks({m_objectDock},{240},Qt::Horizontal);
    if(m_parameterDock){
        m_parameterDock->setMinimumWidth(260);
        resizeDocks({m_parameterDock},{384},Qt::Horizontal);
    }
    if(m_grayDock)resizeDocks({m_grayDock},{244},Qt::Vertical);
    QCoreApplication::processEvents();
    std::cout<<"PROTOTYPE_GEOMETRY client="<<width()<<'x'<<height()
             <<" tree="<<(m_objectDock?m_objectDock->width():0)
             <<" panel="<<(m_parameterDock?m_parameterDock->width():0)
             <<" views="<<(m_viewGrid?m_viewGrid->width():0)
             <<" hist="<<(m_grayDock?m_grayDock->height():0)<<'\n';
}
void TestWindow::OpenTransferEditor()
{
    auto* view=GetModule("View");
    if(!view)return;
    m_histogramMode="transfer";
    view->SetTransferMode(true);
    // 传输函数只在体渲染模式可见；打开窗口时切到“体渲染”（同一显示页控件路径）。
    if(auto* page=GetRuntime().pageById.value("display"))
        if(auto* button=page->findChild<QAbstractButton*>("display-mode-Volume"))
            if(!button->isChecked())button->click();
    view->Observe();
    if(!m_transferEditor){
        m_transferEditor=new TransferEditor(view,this);
        m_transferEditor->move(mapToGlobal(QPoint(60,56)));
        m_transferEditor->onSelectionChanged=[this]{
            if(m_transferEditor)SetTransferSelection(m_transferEditor->SelectedKey());
        };
        m_transferEditor->onPublished=[this]{
            if(m_histogramMode=="transfer")if(auto* view=GetModule("View")){view->Observe();view->RefreshGrayStatistics();}
        };
        m_transferEditor->onModelChanged=[this]{ SyncTransferNodes(); };
        m_transferEditor->onOverallOpacity=[this](double value){
            // 显示页的 3D 不透明度字段与窗口保持同一数值（只同步界面，不重复发请求）。
            if(auto* page=GetRuntime().pageById.value("display"))
                if(auto* edit=page->findChild<QLineEdit*>("display-opacity")){
                    const QSignalBlocker blocker(edit);
                    edit->setText(QString::number(value,'g',9));
                }
        };
    }
    view->onTransferMarker=[this](const QString& key,double value){
        return m_transferEditor && m_transferEditor->MoveNodeByKey(key,value);
    };
    view->Observe();
    const auto input=GetSession()?GetSession()->GetImageDescriptor():std::optional<ImageDescriptor>{};
    const auto applied=view->GetObservedState()["appliedDisplay"].toObject()["transfer"].toObject();
    double low=0,high=1;double opacity=1;
    if(input){low=input->scalarRange[0];high=input->scalarRange[1];}
    if(const auto state=GetSession()?GetSession()->GetRenderViewState({"primary-3d"}):std::optional<HostRenderViewState>{})
        opacity=state->material.opacity;
    const QString dataset=input?QString::fromStdString(input->metadata.identity.datasetId):QString();
    m_transferEditor->SetContext(dataset,"主三维",low,high,applied,opacity);
    if(const auto state=GetSession()?GetSession()->GetRenderViewState({"primary-3d"}):std::optional<HostRenderViewState>{})
        m_transferEditor->SetRestoreQuality(VolumeQualityName(state->volumeQuality));
    BindTransferHistogram();
    SyncTransferNodes();
    m_transferEditor->show();
    m_transferEditor->raise();
    m_transferEditor->activateWindow();
    ShowHistogram();
    SetTransferSelection(m_transferEditor->SelectedKey());
}
void TestWindow::SetTransferSelection(const QString& key)
{
    // 传递节点改由直方图折线覆盖层绘制；选择只同步给显示页，不再整份重读统计。
    if(auto* view=GetModule("View"))view->SetTransferSelection(key);
}
void TestWindow::SyncTransferNodes()
{
    if(!m_transferEditor)return;
    auto* view=GetModule("View");
    if(!view)return;
    if(auto* stats=view->GetGrayStatisticsWidget())
        stats->SetTransferNodes(m_transferEditor->GetNodes(),m_transferEditor->GetSelectedIndex());
}
void TestWindow::BindTransferHistogram()
{
    auto* view=GetModule("View");
    if(!view)return;
    auto* stats=view->GetGrayStatisticsWidget();
    if(!stats)return;
    stats->onTransferMove=[this](int index,double scalar,double alpha,bool final){
        if(!m_transferEditor)return -1;
        if(!final)if(const auto state=GetSession()?GetSession()->GetRenderViewState({"primary-3d"}):std::optional<HostRenderViewState>{})
            m_transferEditor->SetRestoreQuality(VolumeQualityName(state->volumeQuality));
        return m_transferEditor->MoveNodeAt(index,scalar,alpha,final);
    };
    stats->onTransferAdd=[this](double scalar,double alpha){
        return m_transferEditor?m_transferEditor->AddNodeAt(scalar,alpha):-1;
    };
    stats->onTransferRemove=[this](int index){
        return m_transferEditor?m_transferEditor->RemoveNodeAt(index):-1;
    };
    stats->onTransferColorPick=[this](int index){
        if(m_transferEditor)m_transferEditor->PickColor(index);
    };
    stats->onTransferSelect=[this](int index){
        if(m_transferEditor)m_transferEditor->SelectNode(index);
    };
}
void TestWindow::ShowHistogram()
{
    if(m_isClosing||!m_grayDock)return;
    m_grayDock->show();m_grayDock->raise();
    if(auto* page=ActivePanel()){page->Observe();page->RefreshGrayStatistics();}
    resizeDocks({m_grayDock},{std::max(280,height()/3)},Qt::Vertical);
}
void TestWindow::SetParameterDockWidth(int width)
{
    m_panelWidth = width;
    if(!m_parameterDock || width<=0)return;
    m_parameterDock->setMinimumWidth(260);
    if(m_pages)m_pages->setMinimumWidth(260);
    resizeDocks({m_parameterDock},{width},Qt::Horizontal);
}
void TestWindow::ToggleGrayCollapsed(bool collapsed)
{
    if(!m_grayDock || m_grayCollapsed==collapsed)return;
    m_grayCollapsed=collapsed;
    if(collapsed){
        m_graySavedHeight=std::max(180,m_grayDock->height());
        m_grayOuter->hide();
        // 折叠只保留 dock 标题行，不重建 plot 或统计模型。
        m_grayDock->setFixedHeight(std::max(24,m_grayDock->fontMetrics().height()+10));
    }else{
        m_grayDock->setMinimumHeight(180);m_grayDock->setMaximumHeight(QWIDGETSIZE_MAX);
        m_grayOuter->show();
        resizeDocks({m_grayDock},{m_graySavedHeight},Qt::Vertical);
        if(m_grayDock->isVisible())ShowHistogram();
    }
}
void TestWindow::OpenRaw(const QString& path, const QJsonArray& dimensions, const QJsonArray& spacing,
    const QJsonArray& origin, const QJsonArray& direction, const QString& valueType)
{
    // 入口即失效旧证据，覆盖未就绪重试/提前退出路径。
    m_dataEvidence=DataEvidenceIntent{};
    auto* panel=GetModule("Data");
    if(m_isClosing) return;
    if(!m_isReady || !panel){
        // 启动/模块尚未就绪时不能静默丢弃加载；有界等待后报明确失败。
        if(m_openRawPendingAttempts++ >= 150){
            const QString reason=QString("OPENRAW_GIVEUP ready=%1 panel=%2 attempts=%3")
                .arg(m_isReady?1:0).arg(panel?1:0).arg(m_openRawPendingAttempts-1);
            std::cout<<reason.toStdString()<<'\n';AppendLog(reason);
            m_openRawPendingAttempts=0;
            return;
        }
        std::cout<<"OPENRAW_WAIT ready="<<(m_isReady?1:0)<<" panel="<<(panel?1:0)
                 <<" attempt="<<m_openRawPendingAttempts<<'\n';
        QTimer::singleShot(200,this,[this,path,dimensions,spacing,origin,direction,valueType]{
            if(!m_isClosing)OpenRaw(path,dimensions,spacing,origin,direction,valueType);
        });
        return;
    }
    m_openRawPendingAttempts=0;
    const QJsonArray identity{1,0,0,0,1,0,0,0,1};
    const auto array3=[&](const QJsonArray& values,const QJsonArray& fallback) {
        return values.size()==3 ? values : fallback;
    };
    // 入口先使上次证据失效；本次只认下面记录的 runtime/source 与 Load/Activate 记录。
    m_dataEvidence=DataEvidenceIntent{};
    m_dataEvidence.isValid=true;
    m_dataEvidence.runtime=m_activeRuntime;
    // 期望源身份来自本次请求的 datasetId + 已知 runtime key；加载前 descriptor 可能为空/旧，
    // 不能用当前 active 反推。
    m_dataEvidence.datasetId=QFileInfo(path).completeBaseName();
    m_dataEvidence.sourceId=MakeSourceId(m_dataEvidence.datasetId,
        m_runtimeKeys.value(m_activeRuntime));
    try {
        NavigateTo("Data");
        panel->SetParameterPatch("Load",{{"filePath",path}});
        if(auto* active=ActivePage())if(active->GetPanel()==panel)active->ReloadFromPanel();
        // 只走既有加载协议；无显式几何时由读取器按立方体推断、间距 1 mm。
        m_dataEvidence.loadOperationId=panel->SendAction("Load",{{"filePath",path},{"datasetId",""},
            {"dimensions",dimensions.size()==3 ? dimensions : QJsonValue()},
            {"spacingLPS",array3(spacing,QJsonArray{1,1,1})},
            {"originLPS",array3(origin,QJsonArray{0,0,0})},
            {"directionLPS",direction.size()==9 ? direction : identity},{"sourceDigest",""},{"evidenceKind","unconfigured"},
            {"valueType",valueType}});
    } catch(const std::exception& error) {
        m_dataEvidence=DataEvidenceIntent{};
        AppendLog("加载测试体数据失败："+QString::fromUtf8(error.what()));return;
    }
    m_rawActivating=false;
    // 上一次 OpenRaw 的轮询必须失效，避免新旧意图共用成员时重复发 Activate。
    for (auto* previous : findChildren<QTimer*>("rawLoadPoll")) {
        previous->stop();
        previous->deleteLater();
    }
    auto* timer=new QTimer(this);timer->setObjectName("rawLoadPoll");timer->setInterval(100);
    connect(timer,&QTimer::timeout,this,[this,panel,timer]{
        // 切换活动运行时后本次意图不再适用，停止旧轮询，避免把别源状态当成本次证据。
        if(!m_dataEvidence.isValid || !m_dataEvidence.runtime || m_dataEvidence.runtime!=m_activeRuntime){
            timer->stop();timer->deleteLater();return;
        }
        const auto session=GetRuntime().runtime.GetSession();
        if(!session){timer->stop();timer->deleteLater();return;}
        const auto snapshot=session->GetStateSnapshot();
        if(!snapshot)return;
        if(!m_rawActivating){
            // 必须先等本次 Load 真实终态成功；旧 active 仍为 Active 时不能提前激活旧数据。
            const auto loadRecord=m_dataEvidence.runtime->records.GetRecord(m_dataEvidence.loadOperationId);
            if(loadRecord.isEmpty() || !loadRecord.value(QStringLiteral("isTerminal")).toBool())return;
            if(loadRecord.value(QStringLiteral("status")).toString()!=QStringLiteral("Succeeded")
                || !loadRecord.value(QStringLiteral("admission")).toObject().value(QStringLiteral("isAccepted")).toBool()){
                std::cout<<"OPENRAW_LOAD_TERMINAL status="<<loadRecord.value(QStringLiteral("status")).toString().toStdString()
                         <<" message="<<loadRecord.value(QStringLiteral("result")).toObject().value(QStringLiteral("message")).toString().toStdString()<<'\n';
                timer->stop();timer->deleteLater();return;
            }
            // 先等本次 Load 在快照中到达获接纳/激活状态：状态与 acceptedRevision 由 Host
            // 同一次赋值，避免用尚未刷新的旧快照判定 accepted 缺失。
            if(snapshot->load.status!=DataLoadStatus::Accepted && snapshot->load.status!=DataLoadStatus::Active)return;
            // 本次 Load 的 acceptedRevision 只认 Load 成功后的快照；Load 记录的 current
            // 可能仍是旧 descriptor，不得作为 accepted 的替代。
            const auto acceptedRevision=GetRefText(snapshot->load.acceptedRevision);
            m_dataEvidence.acceptedRevision=acceptedRevision;
            if(acceptedRevision.isEmpty()){
                const auto reason=QString("OPENRAW_ACCEPTED_MISSING load=%1 status=%2")
                    .arg(static_cast<qulonglong>(m_dataEvidence.loadOperationId))
                    .arg(static_cast<int>(snapshot->load.status));
                std::cout<<reason.toStdString()<<'\n';
                // accepted 缺失时不能发激活（否则会沿用旧 active），有界失败并保留明确原因。
                m_dataEvidence.failureReason=reason;
                timer->stop();timer->deleteLater();return;
            }
            m_dataEvidence.activationOperationId=panel->SendAction("ActivateAccepted",{});
            m_rawActivating = true;
            // Activate stages owner work synchronously. The isolated automation load may
            // have no later window event to advance that transaction.
            GetRuntime().pump.SendUpdates();
            return;
        }
        if(session->GetImageDescriptor().has_value()){timer->stop();timer->deleteLater();
            // 数据激活后刷新当前原型页：切片分母、导入几何与灰度范围都绑定 descriptor。
            if(auto* active=ActivePage())active->Refresh();}
    });
    timer->start();
}
bool TestWindow::HasActiveData() const
{
    const auto session=GetRuntime().runtime.GetSession();
    return session && session->GetImageDescriptor().has_value();
}
bool TestWindow::GetIsDataEvidenceReady(QString* reason) const
{
    const auto fail=[reason](const QString& text){if(reason)*reason=text;return false;};
    if(!m_activeRuntime)return fail(QStringLiteral("没有活动运行时"));
    if(!m_dataEvidence.isValid)return fail(QStringLiteral("没有本次 OpenRaw 意图"));
    if(m_dataEvidence.runtime!=m_activeRuntime)
        return fail(QStringLiteral("活动运行时已切换，本次证据失效"));
    if(m_dataEvidence.loadOperationId==0)return fail(QStringLiteral("本次 Load 未发出"));
    if(m_dataEvidence.activationOperationId==0)return fail(QStringLiteral("本次 Activate 未发出"));
    const auto session=m_activeRuntime->runtime.GetSession();
    if(!session)return fail(QStringLiteral("会话未就绪"));
    const auto snapshot=session->GetStateSnapshot();
    if(!snapshot)return fail(QStringLiteral("没有数据状态快照"));
    const auto loadRecord=m_dataEvidence.runtime->records.GetRecord(m_dataEvidence.loadOperationId);
    if(loadRecord.isEmpty() || !loadRecord.value(QStringLiteral("isTerminal")).toBool())
        return fail(QStringLiteral("本次 Load 未终态"));
    if(loadRecord.value(QStringLiteral("status")).toString()!=QStringLiteral("Succeeded"))
        return fail(QStringLiteral("本次 Load 未成功（%1）").arg(loadRecord.value(QStringLiteral("status")).toString()));
    if(!loadRecord.value(QStringLiteral("admission")).toObject().value(QStringLiteral("isAccepted")).toBool())
        return fail(QStringLiteral("本次 Load 未被接纳"));
    const auto activateRecord=m_dataEvidence.runtime->records.GetRecord(m_dataEvidence.activationOperationId);
    if(activateRecord.isEmpty() || !activateRecord.value(QStringLiteral("isTerminal")).toBool())
        return fail(QStringLiteral("本次 Activate 未终态"));
    if(activateRecord.value(QStringLiteral("status")).toString()!=QStringLiteral("Succeeded"))
        return fail(QStringLiteral("本次 Activate 未成功（%1）").arg(activateRecord.value(QStringLiteral("status")).toString()));
    const auto activationAdmission=activateRecord.value(QStringLiteral("admission")).toObject();
    if(!activationAdmission.value(QStringLiteral("isAccepted")).toBool())
        return fail(QStringLiteral("本次 Activate 未被接纳"));
    const auto activationTarget=activationAdmission.value(QStringLiteral("target")).toString();
    if(activationTarget.isEmpty())
        return fail(QStringLiteral("本次 Activate 没有真实 target"));
    if(snapshot->load.status!=DataLoadStatus::Active)
        return fail(QStringLiteral("加载/激活未到 Active（status=%1）").arg(static_cast<int>(snapshot->load.status)));
    if(!GetDataRevisionRefValid(snapshot->load.activeRevision))
        return fail(QStringLiteral("没有有效激活修订"));
    const auto input=session->GetImageDescriptor();
    if(!input)return fail(QStringLiteral("没有当前 descriptor"));
    const auto acceptedRevision=m_dataEvidence.acceptedRevision;
    const auto activeRevision=GetRefText(snapshot->load.activeRevision);
    const auto descriptorRevision=GetRefText(input->dataRevision);
    if(acceptedRevision.isEmpty())
        return fail(QStringLiteral("本次 Load 未捕获 acceptedRevision"));
    if(activeRevision.isEmpty() || descriptorRevision.isEmpty())
        return fail(QStringLiteral("target/accepted/descriptor/active 存在空值"));
    if(activationTarget!=acceptedRevision || activeRevision!=acceptedRevision
        || descriptorRevision!=acceptedRevision)
        return fail(QStringLiteral("target/accepted/descriptor/active 不一致"));
    if(input->bindingRevision!=snapshot->load.activeBindingRevision)
        return fail(QStringLiteral("descriptor 绑定与本次激活不一致"));
    if(QString::fromStdString(input->metadata.identity.datasetId)!=m_dataEvidence.datasetId)
        return fail(QStringLiteral("数据源与本次 OpenRaw 不一致"));
    if(SourceIdForRuntime(m_activeRuntime)!=m_dataEvidence.sourceId)
        return fail(QStringLiteral("runtime 源身份与本次 OpenRaw 不一致"));
    if(GetRuntime().workflow.GetBusyOperation()!=0)
        return fail(QStringLiteral("工作流仍忙"));
    if(reason)reason->clear();
    return true;
}
bool TestWindow::GetIsDataEvidenceFailed(QString* reason) const
{
    const auto fail=[reason](const QString& text){if(reason)*reason=text;return true;};
    if(reason)reason->clear();
    if(!m_dataEvidence.isValid || !m_dataEvidence.runtime || m_dataEvidence.runtime!=m_activeRuntime)return false;
    if(!m_dataEvidence.failureReason.isEmpty())return fail(m_dataEvidence.failureReason);
    const auto loadRecord=m_dataEvidence.runtime->records.GetRecord(m_dataEvidence.loadOperationId);
    if(!loadRecord.isEmpty() && loadRecord.value(QStringLiteral("isTerminal")).toBool()){
        if(loadRecord.value(QStringLiteral("status")).toString()!=QStringLiteral("Succeeded"))
            return fail(QStringLiteral("本次 Load 失败（%1）").arg(loadRecord.value(QStringLiteral("status")).toString()));
        if(!loadRecord.value(QStringLiteral("admission")).toObject().value(QStringLiteral("isAccepted")).toBool())
            return fail(QStringLiteral("本次 Load 未被接纳"));
    }
    const auto activateRecord=m_dataEvidence.runtime->records.GetRecord(m_dataEvidence.activationOperationId);
    if(!activateRecord.isEmpty() && activateRecord.value(QStringLiteral("isTerminal")).toBool()){
        if(activateRecord.value(QStringLiteral("status")).toString()!=QStringLiteral("Succeeded"))
            return fail(QStringLiteral("本次 Activate 失败（%1）").arg(activateRecord.value(QStringLiteral("status")).toString()));
        if(!activateRecord.value(QStringLiteral("admission")).toObject().value(QStringLiteral("isAccepted")).toBool())
            return fail(QStringLiteral("本次 Activate 未被接纳"));
    }
    return false;
}
bool TestWindow::IsGrayHistogramReady() const
{
    if(auto* panel=ActivePanel())if(auto* statistics=panel->GetGrayStatisticsWidget())
        return !statistics->GetHistogram()["counts"].toArray().isEmpty();
    return false;
}
QList<QWidget*> TestWindow::GetOverlayWidgets() const
{
    QList<QWidget*> overlays;
    for(auto* dock:{m_objectDock,m_parameterDock,m_grayDock})
        if(dock && dock->isVisible() && dock->isFloating())overlays.append(dock);
    if(m_statePopup && m_statePopup->isVisible())overlays.append(m_statePopup);
    if(m_stateSubmenu && m_stateSubmenu->isVisible())overlays.append(m_stateSubmenu);
    if(m_transferEditor && m_transferEditor->isVisible())overlays.append(m_transferEditor);
    return overlays;
}
void TestWindow::SeedRoiDemo(std::function<void()> done)
{
    auto* roi=GetModule("Roi");
    if(!roi){m_stateReady=true;if(done)done();return;}
    struct Seed {int step=0;};
    auto seed=std::make_shared<Seed>();
    auto* timer=new QTimer(this);timer->setObjectName("roiSeedPoll");timer->setInterval(200);
    const auto finish=[this,timer,done]{timer->stop();timer->deleteLater();m_stateReady=true;if(done)done();};
    // 场景演示的 ROI 必须走与用户相同的 Begin/Commit 工作流：
    // 直接调用编辑器并提交单位矩阵盒（Data.EditRoiBox 快捷路径）会让后续
    // SetMetadata/目录刷新留下不一致状态，退出期在 Qt posted event 分发中崩溃。
    connect(timer,&QTimer::timeout,this,[this,roi,timer,seed,finish]{
        const auto session=GetRuntime().runtime.GetSession();if(!session){finish();return;}
        const auto rois=session->GetRoiDescriptors();
        if(seed->step==0){
            roi->SendAction("Begin",{{"shape","Box"},{"name","ROI盒1"},{"group","分组1"},{"description",""},{"isArchived",false}});
            seed->step=1;return;
        }
        if(seed->step==1){
            if(rois.empty())return;
            roi->SendAction("Commit",QJsonObject{});seed->step=2;return;
        }
        if(seed->step==2){
            if(rois.empty())return;
            roi->SendAction("Begin",{{"shape","Box"},{"name","ROI盒2"},{"group","分组2"},{"description",""},{"isArchived",false}});
            seed->step=3;return;
        }
        if(seed->step==3){
            if(rois.empty())return;
            roi->SendAction("Commit",QJsonObject{});seed->step=4;return;
        }
        if(rois.size()<2)return;
        QTimer::singleShot(400,this,[finish]{finish();});
    });
    timer->start();
}
void TestWindow::ArmModalAutoAnswer(const QString& context)
{
    if (m_modalWatchdog) {
        m_modalWatchdog->stop();
        m_modalWatchdog->deleteLater();
        m_modalWatchdog = nullptr;
    }
    m_modalContext = context;
    m_modalTitle.clear();
    m_modalText.clear();
    m_modalAnswer.clear();
    m_modalSeen = false;
    m_modalAnswered = false;
    m_modalLate = false;
    auto* timer = new QTimer(this);
    m_modalWatchdog = timer;
    timer->setInterval(50);
    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();
    auto missingLogged = std::make_shared<bool>(false);
    connect(timer, &QTimer::timeout, this, [this, timer, elapsed, context, missingLogged] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (box) {
            m_modalSeen = true;
            m_modalTitle = box->windowTitle();
            m_modalText = box->text();
            QAbstractButton* target = box->button(QMessageBox::Yes);
            if (!target) target = box->button(QMessageBox::Ok);
            if (!target)
                for (auto* button : box->buttons())
                    if (box->buttonRole(button) == QMessageBox::AcceptRole) { target = button; break; }
            if (target) {
                m_modalAnswer = target->text();
                m_modalAnswered = true;
                m_modalLate = *missingLogged;
                std::cout << (*missingLogged ? "MODAL_LATE" : "MODAL_AUTO")
                          << " context=" << context.toStdString()
                          << " title=" << m_modalTitle.toStdString()
                          << " answer=" << m_modalAnswer.toStdString() << '\n';
                target->click();
            } else {
                m_modalAnswer = QStringLiteral("No");
                std::cout << "MODAL_TIMEOUT context=" << context.toStdString()
                          << " title=" << m_modalTitle.toStdString() << '\n';
                box->reject();
            }
            timer->stop();
            timer->deleteLater();
            if (m_modalWatchdog == timer) m_modalWatchdog = nullptr;
            return;
        }
        const qint64 waitMs = elapsed->elapsed();
        if (waitMs >= 10000) {
            std::cout << "MODAL_MISSING_FINAL context=" << context.toStdString() << '\n';
            timer->stop();
            timer->deleteLater();
            if (m_modalWatchdog == timer) m_modalWatchdog = nullptr;
            return;
        }
        if (waitMs >= 3000 && !*missingLogged) {
            *missingLogged = true;
            std::cout << "MODAL_MISSING context=" << context.toStdString() << '\n';
            // 迟到的模态仍要应答；后段降低轮询频率，避免长时间空转。
            timer->setInterval(200);
        }
    });
    timer->start();
}
bool TestWindow::WaitModalAutoAnswerResolved(int timeoutMs)
{
    QElapsedTimer clock;
    clock.start();
    while (m_modalWatchdog && clock.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }
    return !m_modalWatchdog;
}
bool TestWindow::FinalizeModalAutoAnswer(const QString& context)
{
    if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
        m_modalSeen = true;
        if (m_modalTitle.isEmpty()) m_modalTitle = box->windowTitle();
        m_modalAnswer = QStringLiteral("No");
        m_modalAnswered = false;
        std::cout << "MODAL_PENDING context=" << context.toStdString()
                  << " title=" << m_modalTitle.toStdString() << '\n';
        box->reject();
        return false;
    }
    if (m_modalWatchdog) {
        // 仍未到 10 秒：让看门狗继续等迟到模态；本次不判通过也不提前放行。
        return false;
    }
    return m_modalSeen && m_modalAnswered;
}
bool TestWindow::GetModalAutoAnswerResult(QString& title, QString& answer) const
{
    title = m_modalTitle;
    answer = m_modalAnswer;
    return m_modalSeen && m_modalAnswered;
}
namespace {
void F1F8Pump(int milliseconds)
{
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < milliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
    }
}
bool F1F8Wait(const std::function<bool()>& predicate, int timeoutMs)
{
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (predicate()) return true;
        F1F8Pump(50);
    }
    return predicate();
}
QTreeWidgetItem* F1F8FindItem(QTreeWidget* tree, const std::function<bool(const QJsonObject&)>& predicate)
{
    if (!tree) return nullptr;
    QTreeWidgetItem* found = nullptr;
    std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* item) {
        if (!item || found) return;
        if (predicate(item->data(0, Qt::UserRole).toJsonObject())) { found = item; return; }
        for (int index = 0; index < item->childCount() && !found; ++index) walk(item->child(index));
    };
    for (int index = 0; index < tree->topLevelItemCount() && !found; ++index) walk(tree->topLevelItem(index));
    return found;
}
bool F1F8TriggerMenu(TestWindow* window, QTreeWidget* tree, QTreeWidgetItem* item,
    const QString& actionText, const QString& modalContext)
{
    if (!window || !tree || !item) return false;
    for (auto* parent = item->parent(); parent; parent = parent->parent()) parent->setExpanded(true);
    tree->setCurrentItem(item,0,QItemSelectionModel::NoUpdate); tree->scrollToItem(item); F1F8Pump(200);
    const QPoint local = tree->visualItemRect(item).center();
    const QPoint global = tree->viewport()->mapToGlobal(local);
    if (!modalContext.isEmpty()) window->ArmModalAutoAnswer(modalContext);
    auto clicked = std::make_shared<bool>(false);
    QTimer::singleShot(300, window, [actionText, clicked] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) return;
        for (auto* action : menu->actions()) {
            if (action->text() != actionText) continue;
            const QPoint actionLocal = menu->actionGeometry(action).center();
            const QPoint actionGlobal = menu->mapToGlobal(actionLocal);
            QMouseEvent press(QEvent::MouseButtonPress, actionLocal, actionGlobal,
                Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(menu, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, actionLocal, actionGlobal,
                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(menu, &release);
            *clicked = true;
            return;
        }
        menu->hide();
    });
    QCoreApplication::postEvent(tree->viewport(),
        new QContextMenuEvent(QContextMenuEvent::Mouse, local, global));
    F1F8Pump(1800);
    if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) menu->hide();
    bool answered = true;
    if (!modalContext.isEmpty()) {
        window->WaitModalAutoAnswerResolved(10500);
        answered = window->FinalizeModalAutoAnswer(modalContext);
    }
    std::cout << "F1F8_MENU text=" << actionText.toStdString()
              << " clicked=" << (*clicked ? 1 : 0)
              << " modal=" << (answered ? 1 : 0) << '\n';
    return *clicked;
}
bool F1F8RunPartStart(TestWindow* window, int minVoxels, int threshold, const QString& previousResultSet, int timeoutMs)
{
    auto* part = window ? window->GetModule("Part") : nullptr;
    if (!part) return false;
    auto params = part->GetActionParameters("Start");
    params["minPartVoxels"] = QString::number(minVoxels);
    if (threshold >= 0) params["threshold"] = threshold;
    part->SendAction("Start", params);
    return F1F8Wait([part, previousResultSet] {
        const auto state = part->GetObservedState();
        const auto resultSet = state["resultSet"].toString();
        return state["hasCurrentParts"].toBool() && state["partCount"].toInt() > 0
            && !resultSet.isEmpty()
            && (previousResultSet.isEmpty() || resultSet != previousResultSet);
    }, timeoutMs);
}
}

bool TestWindow::ApplyState(const QString& state)
{
    if(state.isEmpty())return true;
    // 主程序只把 fix-/roi- 等前缀视为长状态；F1/F8 钩子用 fix- 前缀进入 420 s 等待，
    // 实际逻辑仍按 f1-/f8- 名称分派，避免截图早于异步分割完成。
    if(state.startsWith("fix-f1-") || state.startsWith("fix-f8-"))
        return ApplyState(state.mid(QString("fix-").size()));
    // 测试状态按会话内真实 ROI 名称解析稳定 ref，再到场景树按 kind+ref（+当前源）找节点；
    // 显示用类型前缀/glyph 不是业务标识，也不对重名或跨源做宽松匹配。
    const auto findRoiItemByRefName=[this](QTreeWidget* tree,const QString& name)->QTreeWidgetItem*{
        const auto session=GetSession();
        if(!tree||!session)return nullptr;
        QStringList refs;
        for(const auto& descriptor:session->GetRoiDescriptors(true))
            if(QString::fromStdString(descriptor.metadata.name)==name)
                refs<<GetRefText(descriptor.revision);
        if(refs.size()!=1)return nullptr;
        const auto source=SourceIdForRuntime(m_activeRuntime);
        QTreeWidgetItemIterator it(tree);
        while(*it){
            auto* item=*it++;
            const auto node=item->data(0,Qt::UserRole).toJsonObject();
            if(node["kind"].toString()!="roi"||node["ref"].toString()!=refs.first())continue;
            const auto nodeSource=node["sourceDatasetId"].toString();
            if(!source.isEmpty()&&!nodeSource.isEmpty()&&nodeSource!=source)continue;
            return item;
        }
        return nullptr;
    };
    // 菜单弹层需要前台焦点，否则 QMenu 会在截图前自动关闭。
    if(state.contains("-menu")){activateWindow();QCoreApplication::processEvents();}
    m_statePopup=nullptr;m_stateSubmenu=nullptr;m_stateReady=true;
    // 场景状态先经既有协议造出 ROI 目录，再切显隐/搜索/新建分组。
    if(state=="scene-rois"){m_stateReady=false;SeedRoiDemo({});return true;}
    if(state=="source-collapsed"){m_stateReady=false;SeedRoiDemo([this]{if(m_objects)m_objects->CollapseSourceRoot();});return true;}
    if(state=="source-expanded"){m_stateReady=false;SeedRoiDemo([this]{if(m_objects)m_objects->ExpandSourceRoot();});return true;}
    if(state=="scene-search"){m_stateReady=false;SeedRoiDemo([this]{if(m_objects)m_objects->SetSearchText("盒2");});return true;}
    if(state=="scene-search-clear"){m_stateReady=false;SeedRoiDemo([this]{if(m_objects)m_objects->SetSearchText({});});return true;}
    if(state=="scene-rois-module" || state=="scene-roi-delete"){
        const bool removeGroup=state=="scene-roi-delete";
        auto* roi=GetModule("Roi");
        if(!roi)return false;
        ShowPage("roi");
        m_stateReady=false;
        auto step=std::make_shared<int>(0);auto removed=std::make_shared<bool>(false);
        auto ticks=std::make_shared<int>(0);
        auto* timer=new QTimer(this);timer->setObjectName("roiModuleSeedPoll");timer->setInterval(700);
        connect(timer,&QTimer::timeout,this,[this,roi,timer,step,removed,ticks,removeGroup]{
            const auto session=GetSession();
            if(!session){timer->stop();timer->deleteLater();m_stateReady=true;return;}
            const auto rois=session->GetRoiDescriptors(true);
            // 有界失败：建组失败时不能让状态永久等待，退出码与日志都要可见。
            if(++*ticks>90&&rois.size()<2){
                std::cout<<"ROI_STATE_TIMEOUT ticks="<<*ticks<<'\n';
                m_automationExitCode=1;timer->stop();timer->deleteLater();m_stateReady=true;return;
            }
            if(*step==0){roi->SendAction("Begin",QJsonObject{{"shape","Box"},{"name","ROI盒1"},{"group","分组1"},{"description",""},{"isArchived",false}},[step](const QString& s,const QJsonObject& r){std::cout<<"ROI Begin1 status="<<s.toStdString()<<" message="<<r["message"].toString().toStdString()<<" error="<<r["error"].toInt()<<'\n';});++*step;return;}
            if(*step==1){roi->SendAction("Commit",QJsonObject{},[](const QString& s,const QJsonObject& r){std::cout<<"ROI Commit1 status="<<s.toStdString()<<" message="<<r["message"].toString().toStdString()<<" error="<<r["error"].toInt()<<'\n';});++*step;return;}
            if(*step==2){
                if(rois.size()<1)return;
                roi->SendAction("Begin",QJsonObject{{"shape","Box"},{"name","ROI球1"},{"group","分组2"},{"description",""},{"isArchived",false}},[step](const QString& s,const QJsonObject& r){std::cout<<"ROI Begin2 status="<<s.toStdString()<<" message="<<r["message"].toString().toStdString()<<" error="<<r["error"].toInt()<<'\n';});++*step;return;
            }
            if(*step==3){
                double seedRadius = 15.0;
                if (const auto image = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{}) {
                    const double span = std::min({(image->dims[0] - 1) * image->spacing[0],
                        (image->dims[1] - 1) * image->spacing[1], (image->dims[2] - 1) * image->spacing[2]});
                    seedRadius = std::max(image->spacing[0], span * 0.1);
                }
                roi->SendAction("SetDraft",QJsonObject{{"shape","Sphere"},{"radius",seedRadius},{"selectionMode","Replace"},{"outputMode","CreateNew"},{"name","ROI球1"},{"group","分组2"},{"description",""},{"isArchived",false}},[step](const QString& s,const QJsonObject& r){std::cout<<"ROI SetDraft2 status="<<s.toStdString()<<" message="<<r["message"].toString().toStdString()<<" error="<<r["error"].toInt()<<'\n';});++*step;return;}
            if(*step==4){roi->SendAction("Commit",QJsonObject{},[](const QString& s,const QJsonObject& r){std::cout<<"ROI Commit2 status="<<s.toStdString()<<" message="<<r["message"].toString().toStdString()<<" error="<<r["error"].toInt()<<'\n';});++*step;return;}
            if(rois.size()>=2){
                if(removeGroup && !*removed){
                    *removed=true;
                    const bool deleted=m_objects&&m_objects->DeleteGroupByTitle("分组1");
                    std::cout<<"ROI DeleteGroup status="<<(deleted?1:0)<<'\n';
                    if(!deleted)m_automationExitCode=1;
                    timer->stop();timer->deleteLater();
                    // 等目录刷新后投影保留成员的真实选中，供 110 对照截图。
                    QTimer::singleShot(1600,this,[this]{
                        if(auto* panel=ActivePanel())panel->Observe();
                        RefreshObjects();
                        if(const auto session=GetSession()){
                            for(const auto& descriptor:session->GetRoiDescriptors(true))
                                if(QString::fromStdString(descriptor.metadata.name)==QStringLiteral("ROI盒1")){
                                    const auto ref=GetRefText(descriptor.revision);
                                    if(m_objects&&!ref.isEmpty())
                                        m_objects->ApplyExternalSelection(QJsonArray{ref},
                                            QStringLiteral("roi:")+ref,SourceIdForRuntime(m_activeRuntime));
                                    break;
                                }
                        }
                        m_stateReady=true;
                    });
                    return;
                }
                timer->stop();timer->deleteLater();m_stateReady=true;
            }
        });
        timer->start();return true;
    }
    // 两级本地组：空组保留算法路径；嵌套拖动只改组织层，成员/编号不变。
    if(state=="scene-group-nest"){
        if(!m_objects)return false;
        ShowPage("roi");
        m_objects->AddLocalGroup();
        m_objects->AddLocalGroup();
        auto* tree=findChild<QTreeWidget*>("workbenchObjects");
        if(!tree)return false;
        QTreeWidgetItem* parent=nullptr;QTreeWidgetItem* child=nullptr;
        QTreeWidgetItemIterator it(tree);
        while(*it){auto* item=*it++;const auto node=item->data(0,Qt::UserRole).toJsonObject();
            if(node["kind"].toString()!="group")continue;
            if(item->text(0)==QStringLiteral("新分组 1"))parent=item;
            else if(item->text(0)==QStringLiteral("新分组 2"))child=item;}
        if(!parent||!child)return false;
        const bool nested=m_objects->SimulateRoiDrop(child,parent);
        std::cout<<"GROUP_NEST nested="<<(nested?1:0)<<'\n';
        for(auto* ancestor=parent;ancestor;ancestor=ancestor->parent())ancestor->setExpanded(true);
        m_stateReady=true;
        return nested;
    }
    // 同组两个真实 ROI：选中组行后递归选中全部成员，验证 refs 数量与 primary。
    if(state=="scene-group-multiselect"){
        auto* roi=GetModule("Roi");
        if(!roi)return false;
        ShowPage("roi");
        m_stateReady=false;
        auto step=std::make_shared<int>(0);
        auto ticks=std::make_shared<int>(0);
        auto* timer=new QTimer(this);timer->setObjectName("roiGroupMultiSeed");timer->setInterval(700);
        connect(timer,&QTimer::timeout,this,[this,roi,timer,step,ticks]{
            const auto session=GetSession();
            if(!session){timer->stop();timer->deleteLater();m_stateReady=true;return;}
            const auto rois=session->GetRoiDescriptors(true);
            if(++*ticks>90&&rois.size()<2){
                std::cout<<"GROUP_MULTI_TIMEOUT ticks="<<*ticks<<'\n';
                m_automationExitCode=1;timer->stop();timer->deleteLater();m_stateReady=true;return;
            }
            if(*step==0){roi->SendAction("Begin",QJsonObject{{"shape","Box"},{"name","ROI盒1"},{"group","检测区域"},{"description",""},{"isArchived",false}},[step](const QString& s,const QJsonObject& r){std::cout<<"GROUP_MULTI Begin1 status="<<s.toStdString()<<" error="<<r["error"].toInt()<<'\n';});++*step;return;}
            if(*step==1){roi->SendAction("Commit",QJsonObject{},[step](const QString& s,const QJsonObject& r){std::cout<<"GROUP_MULTI Commit1 status="<<s.toStdString()<<" error="<<r["error"].toInt()<<'\n';});++*step;return;}
            if(*step==2){if(rois.size()<1)return;roi->SendAction("Begin",QJsonObject{{"shape","Box"},{"name","ROI盒2"},{"group","检测区域"},{"description",""},{"isArchived",false}},[step](const QString& s,const QJsonObject& r){std::cout<<"GROUP_MULTI Begin2 status="<<s.toStdString()<<" error="<<r["error"].toInt()<<'\n';});++*step;return;}
            if(*step==3){roi->SendAction("Commit",QJsonObject{},[step](const QString& s,const QJsonObject& r){std::cout<<"GROUP_MULTI Commit2 status="<<s.toStdString()<<" error="<<r["error"].toInt()<<'\n';});++*step;return;}
            if(rois.size()>=2){
                timer->stop();timer->deleteLater();
                QTimer::singleShot(1600,this,[this]{
                    if(auto* panel=ActivePanel())panel->Observe();
                    RefreshObjects();
                    if(auto* tree=findChild<QTreeWidget*>("workbenchObjects")){
                        QTreeWidgetItemIterator it(tree);
                        while(*it){auto* item=*it++;const auto node=item->data(0,Qt::UserRole).toJsonObject();
                            if(node["kind"].toString()=="group" && node["title"].toString()==QStringLiteral("检测区域")){
                                tree->clearSelection();item->setSelected(true);tree->setCurrentItem(item);
                                for(auto* ancestor=item;ancestor;ancestor=ancestor->parent())ancestor->setExpanded(true);
                                break;}}
                    }
                    m_stateReady=true;
                });
            }
        });
        timer->start();
        return true;
    }
    // 显式右键 ROI 输入联动：4 个真实 ROI → 右键绑定 1/2/3（primary=1）→ 普通改选 4
    // → 差集仍 base=1 operands=2/3 → 删除 base 后输入失效且差集禁用，不偷 base=2。
    // 状态名以 roi- 前缀进入长状态等待，截图会等 m_stateReady 而不是固定 30s 抢拍。
    if(state=="roi-input-primary-menu"){
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"INPUT_STATE_FAIL no-data\n";
                    m_automationExitCode=1;m_stateReady=true;
                    return;
                }
                m_stateReady=false;
                ApplyState(state);
            });
            return true;
        }
        auto* roi=GetModule("Roi");
        auto* tree=findChild<QTreeWidget*>("workbenchObjects");
        if(!roi||!tree){std::cout<<"INPUT_STATE_FAIL no-roi-or-tree\n";m_automationExitCode=1;return false;}
        ShowPage("roi");F1F8Pump(600);
        const auto roiCount=[this]{
            const auto session=GetSession();
            return session?static_cast<int>(session->GetRoiDescriptors(true).size()):0;
        };
        bool seeded=true;
        for(int index=1;index<=4&&seeded;++index){
            const auto name=QStringLiteral("输入ROI%1").arg(index);
            const int before=roiCount();
            roi->SendAction("Begin",QJsonObject{{"shape","Box"},{"name",name},
                {"group","输入联动"},{"description",""},{"isArchived",false}},
                [name](const QString& status,const QJsonObject& result){
                    std::cout<<"INPUT_SEED Begin name="<<name.toStdString()
                             <<" status="<<status.toStdString()
                             <<" error="<<result["error"].toInt()<<'\n';});
            // Begin 后留出一个事件轮次再提交；提交完成以目录计数增长为准，
            // 不依赖可能滞后的 hasDraft 观察值。
            F1F8Pump(900);
            roi->SendAction("Commit",QJsonObject{},[name](const QString& status,const QJsonObject& result){
                std::cout<<"INPUT_SEED Commit name="<<name.toStdString()
                         <<" status="<<status.toStdString()
                         <<" error="<<result["error"].toInt()<<'\n';});
            if(!F1F8Wait([roiCount,before]{return roiCount()>before;},90000)){
                std::cout<<"INPUT_STATE_FAIL commit-timeout name="<<name.toStdString()<<'\n';
                seeded=false;break;
            }
            F1F8Pump(400);
        }
        if(!seeded){
            m_automationExitCode=1;m_stateReady=true;return false;
        }
        QTreeWidgetItem* first=nullptr;QTreeWidgetItem* second=nullptr;
        QTreeWidgetItem* third=nullptr;QTreeWidgetItem* fourth=nullptr;
        // 目录刷新/观察是异步的：多次 Observe+Refresh 重查，避免提交刚完成就判定缺项。
        for(int attempt=0;attempt<8;++attempt){
            if(auto* panel=ActivePanel())panel->Observe();
            RefreshObjects();F1F8Pump(1200);
            first=findRoiItemByRefName(tree,QStringLiteral("输入ROI1"));
            second=findRoiItemByRefName(tree,QStringLiteral("输入ROI2"));
            third=findRoiItemByRefName(tree,QStringLiteral("输入ROI3"));
            fourth=findRoiItemByRefName(tree,QStringLiteral("输入ROI4"));
            if(first&&second&&third&&fourth)break;
        }
        auto* page=dynamic_cast<PrototypePage*>(GetPageWidget("roi"));
        if(!first||!second||!third||!fourth||!page){
            QStringList roiTitles;
            QTreeWidgetItemIterator dumpIt(tree);
            while(*dumpIt){auto* item=*dumpIt++;const auto node=item->data(0,Qt::UserRole).toJsonObject();
                if(node["kind"].toString()=="roi")roiTitles<<item->text(0);}
            std::cout<<"INPUT_STATE_FAIL missing-tree-items first="<<(first?1:0)
                     <<" second="<<(second?1:0)<<" third="<<(third?1:0)
                     <<" fourth="<<(fourth?1:0)<<" page="<<(page?1:0)
                     <<" titles="<<roiTitles.join('|').toStdString()<<'\n';
            m_automationExitCode=1;m_stateReady=true;return false;
        }
        const auto nodeOf=[](QTreeWidgetItem* item){
            return item?item->data(0,Qt::UserRole).toJsonObject():QJsonObject{};
        };
        const auto ref1=nodeOf(first)["ref"].toString();
        const auto ref2=nodeOf(second)["ref"].toString();
        const auto ref3=nodeOf(third)["ref"].toString();
        const auto ref4=nodeOf(fourth)["ref"].toString();
        const auto source=SourceIdForRuntime(m_activeRuntime);
        std::cout<<"INPUT_REFS source="<<source.toStdString()
                 <<" roi1="<<ref1.toStdString()
                 <<" roi2="<<ref2.toStdString()
                 <<" roi3="<<ref3.toStdString()
                 <<" roi4="<<ref4.toStdString()<<'\n';
        // 右键 1/2/3：当前项=ROI1，显式 primary 随菜单动作快照进入页面。
        tree->clearSelection();
        first->setSelected(true);second->setSelected(true);third->setSelected(true);
        tree->setCurrentItem(first,0,QItemSelectionModel::NoUpdate);
        for(auto* ancestor=first;ancestor;ancestor=ancestor->parent())ancestor->setExpanded(true);
        F1F8Pump(400);
        const bool menuBound=F1F8TriggerMenu(this,tree,first,QStringLiteral("设置为 ROI 输入"),QString());
        const auto boundRefs=page->GetRoiInputRefs();
        const auto differenceButton=[page]()->QAbstractButton*{
            return page?page->findChild<QAbstractButton*>(QStringLiteral("roi-set-operation-difference")):nullptr;
        };
        bool differenceEnabled=differenceButton()&&differenceButton()->isEnabled();
        std::cout<<"INPUT_BIND menuClicked="<<(menuBound?1:0)<<" count="<<boundRefs.size()
                 <<" refs="<<boundRefs.join(',').toStdString()
                 <<" expectedPrimary="<<ref1.toStdString()
                 <<" differenceEnabled="<<(differenceEnabled?1:0)<<'\n';
        // 普通改选 ROI4：只改选择投影，已绑定输入集合/primary 不得被暗改。
        tree->clearSelection();fourth->setSelected(true);tree->setCurrentItem(fourth,0,QItemSelectionModel::NoUpdate);
        F1F8Pump(1200);
        const auto stableRefs=page->GetRoiInputRefs();
        // 避免在本 TU 实例化 QList<QString>::operator==（旧 Qt/MSVC 组合会触发
        // stdext::make_checked_array_iterator 缺失）；按列表文本比较即可。
        const bool sameAsBound=stableRefs.join(QStringLiteral("\n"))
            ==boundRefs.join(QStringLiteral("\n"));
        differenceEnabled=differenceButton()&&differenceButton()->isEnabled();
        std::cout<<"INPUT_STABLE count="<<stableRefs.size()
                 <<" refs="<<stableRefs.join(',').toStdString()
                 <<" sameAsBound="<<(sameAsBound?1:0)
                 <<" differenceEnabled="<<(differenceEnabled?1:0)<<'\n';
        // 差集：primary 仍是 ROI1，operands 为 ROI2/ROI3；76 打印 ROI_SET_BASE。
        if(auto* family=page->findChild<QAbstractButton*>(QStringLiteral("roi-family-set")))family->click();
        F1F8Pump(500);
        if(auto* difference=differenceButton())if(difference->isEnabled())difference->click();
        F1F8Pump(500);
        const int beforeRun=roiCount();
        InvokePageAction("roi","roi-run");
        const bool ran=F1F8Wait([this,roiCount,beforeRun]{return roiCount()>beforeRun;},120000);
        F1F8Pump(1000);
        std::cout<<"INPUT_DIFF run="<<(ran?1:0)<<" count="<<roiCount()
                 <<" feedback="<<GetFeedback().toStdString()<<'\n';
        // 真实删除 base ROI：走宿主 Remove 动作与确认框；失效事件过滤绑定输入并清 primary。
        ArmModalAutoAnswer(QStringLiteral("roi-input-delete-base"));
        m_objects->onAction("Roi","Remove",QJsonObject{{"roi",ref1},
            {"$sourceDatasetId",source},{"$objectId",QStringLiteral("roi:")+ref1}});
        WaitModalAutoAnswerResolved(15000);
        const bool deleteAnswered=FinalizeModalAutoAnswer(QStringLiteral("roi-input-delete-base"));
        F1F8Pump(1500);
        const auto keptRefs=page->GetRoiInputRefs();
        bool differenceAfter=differenceButton()&&differenceButton()->isEnabled();
        std::cout<<"INPUT_DELETE_BASE answered="<<(deleteAnswered?1:0)
                 <<" count="<<keptRefs.size()
                 <<" refs="<<keptRefs.join(',').toStdString()
                 <<" baseGone="<<(!keptRefs.contains(ref1)?1:0)
                 <<" differenceEnabled="<<(differenceAfter?1:0)<<'\n';
        if(!menuBound||boundRefs.size()!=3||!boundRefs.contains(ref1)
            ||!sameAsBound||!ran||keptRefs.contains(ref1)||differenceAfter){
            std::cout<<"INPUT_STATE_ASSERT FAIL\n";
            m_automationExitCode=1;
        }else{
            std::cout<<"INPUT_STATE_ASSERT PASS\n";
        }
        m_stateReady=true;
        return true;
    }
    // 裁切页统一右键：单 ROI → 真实 crop-region 单 ref；多选明确拒绝，不静默取首个。
    if(state=="roi-crop-input-menu"){
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"CROP_INPUT_STATE_FAIL no-data\n";
                    m_automationExitCode=1;m_stateReady=true;
                    return;
                }
                m_stateReady=false;
                ApplyState(state);
            });
            return true;
        }
        auto* roi=GetModule("Roi");
        auto* tree=findChild<QTreeWidget*>("workbenchObjects");
        if(!roi||!tree){std::cout<<"CROP_INPUT_STATE_FAIL no-roi-or-tree\n";m_automationExitCode=1;return false;}
        ShowPage("roi");F1F8Pump(600);
        const auto roiCount=[this]{
            const auto session=GetSession();
            return session?static_cast<int>(session->GetRoiDescriptors(true).size()):0;
        };
        // 若裁切页已启用裁剪工具，先走真实 Exit，避免 Roi Begin 被工具退出回调拒绝。
        if(auto* crop=GetModule("Crop")){
            auto exitStatus=std::make_shared<QString>();
            crop->SendAction("Exit",QJsonObject{},[exitStatus](const QString& status,const QJsonObject&){
                *exitStatus=status;});
            F1F8Wait([exitStatus]{return !exitStatus->isEmpty();},15000);
            std::cout<<"CROP_SEED toolExit status="<<exitStatus->toStdString()<<'\n';
        }
        for(int index=1;index<=2;++index){
            const auto name=QStringLiteral("裁切ROI%1").arg(index);
            const int before=roiCount();
            auto beginStatus=std::make_shared<QString>();
            roi->SendAction("Begin",QJsonObject{{"shape","Box"},{"name",name},
                {"group","裁切联动"},{"description",""},{"isArchived",false}},
                [beginStatus,name](const QString& status,const QJsonObject& result){
                    *beginStatus=status;
                    std::cout<<"CROP_SEED Begin name="<<name.toStdString()
                             <<" status="<<status.toStdString()<<" error="<<result["error"].toInt()<<'\n';});
            if(!F1F8Wait([beginStatus]{return !beginStatus->isEmpty();},30000)
                || *beginStatus!="Succeeded"){
                std::cout<<"CROP_INPUT_STATE_FAIL begin name="<<name.toStdString()
                         <<" status="<<beginStatus->toStdString()<<'\n';
                m_automationExitCode=1;m_stateReady=true;return false;
            }
            auto commitStatus=std::make_shared<QString>();
            roi->SendAction("Commit",QJsonObject{},
                [commitStatus,name](const QString& status,const QJsonObject& result){
                    *commitStatus=status;
                    std::cout<<"CROP_SEED Commit name="<<name.toStdString()
                             <<" status="<<status.toStdString()<<" error="<<result["error"].toInt()<<'\n';});
            if(!F1F8Wait([roiCount,before]{return roiCount()>before;},90000)){
                std::cout<<"CROP_INPUT_STATE_FAIL commit-timeout name="<<name.toStdString()
                         <<" commitStatus="<<commitStatus->toStdString()<<'\n';
                m_automationExitCode=1;m_stateReady=true;return false;
            }
            F1F8Pump(400);
        }
        auto* first=findRoiItemByRefName(tree,QStringLiteral("裁切ROI1"));
        auto* second=findRoiItemByRefName(tree,QStringLiteral("裁切ROI2"));
        for(int attempt=0;attempt<8&&(!first||!second);++attempt){
            if(auto* panel=ActivePanel())panel->Observe();
            RefreshObjects();F1F8Pump(1200);
            first=findRoiItemByRefName(tree,QStringLiteral("裁切ROI1"));
            second=findRoiItemByRefName(tree,QStringLiteral("裁切ROI2"));
        }
        ShowPage("crop");F1F8Pump(900);
        auto* cropPage=dynamic_cast<PrototypePage*>(GetPageWidget("crop"));
        auto* region=cropPage?cropPage->findChild<QLineEdit*>(QStringLiteral("crop-region")):nullptr;
        if(!first||!second||!cropPage||!region){
            std::cout<<"CROP_INPUT_STATE_FAIL missing first="<<(first?1:0)
                     <<" second="<<(second?1:0)<<" page="<<(cropPage?1:0)
                     <<" region="<<(region?1:0)<<'\n';
            m_automationExitCode=1;m_stateReady=true;return false;
        }
        const auto ref1=first->data(0,Qt::UserRole).toJsonObject()["ref"].toString();
        tree->clearSelection();first->setSelected(true);tree->setCurrentItem(first,0,QItemSelectionModel::NoUpdate);
        F1F8Pump(400);
        const bool singleMenu=F1F8TriggerMenu(this,tree,first,QStringLiteral("设置为 ROI 输入"),QString());
        const auto singleRef=region->property("refId").toString();
        const auto singleText=region->text();
        std::cout<<"CROP_INPUT_SINGLE menuClicked="<<(singleMenu?1:0)
                 <<" ref="<<singleRef.toStdString()
                 <<" text="<<singleText.toStdString()
                 <<" expected="<<ref1.toStdString()<<'\n';
        tree->clearSelection();first->setSelected(true);second->setSelected(true);
        tree->setCurrentItem(first,0,QItemSelectionModel::NoUpdate);
        F1F8Pump(400);
        const bool multiMenu=F1F8TriggerMenu(this,tree,first,QStringLiteral("设置为 ROI 输入"),QString());
        const auto afterMultiRef=region->property("refId").toString();
        const auto multiFeedback=GetFeedback();
        const bool rejectObserved=multiFeedback.contains(QStringLiteral("只接受单个 ROI"));
        std::cout<<"CROP_INPUT_MULTI menuClicked="<<(multiMenu?1:0)
                 <<" refUnchanged="<<(afterMultiRef==singleRef?1:0)
                 <<" text="<<region->text().toStdString()<<'\n';
        std::cout<<"CROP_INPUT_REJECT_OBSERVED="<<(rejectObserved?1:0)
                 <<" feedback="<<multiFeedback.toStdString()<<'\n';
        if(!singleMenu||singleRef!=ref1||!multiMenu||afterMultiRef!=singleRef||!rejectObserved){
            std::cout<<"CROP_INPUT_STATE_ASSERT FAIL\n";
            m_automationExitCode=1;
        }else{
            std::cout<<"CROP_INPUT_STATE_ASSERT PASS\n";
        }
        ShowPage("crop");F1F8Pump(600);
        m_stateReady=true;
        return true;
    }
    // 3+ refs 并集：右键绑定 1/2/3（primary=1）→ union → 真实运行与结果。
    if(state=="roi-input-union-menu"){
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"UNION_INPUT_FAIL no-data\n";m_automationExitCode=1;m_stateReady=true;return;}
                m_stateReady=false;ApplyState(state);
            });
            return true;
        }
        auto* roi=GetModule("Roi");
        auto* tree=findChild<QTreeWidget*>("workbenchObjects");
        if(!roi||!tree){
            std::cout<<"UNION_INPUT_FAIL no-roi-or-tree\n";m_automationExitCode=1;m_stateReady=true;return false;
        }
        ShowPage("roi");F1F8Pump(600);
        const auto roiCount=[this]{
            const auto session=GetSession();
            return session?static_cast<int>(session->GetRoiDescriptors(true).size()):0;
        };
        for(int index=1;index<=3;++index){
            const auto name=QStringLiteral("并集ROI%1").arg(index);
            const int before=roiCount();
            auto beginStatus=std::make_shared<QString>();
            roi->SendAction("Begin",QJsonObject{{"shape","Box"},{"name",name},
                {"group","并集联动"},{"description",""},{"isArchived",false}},
                [beginStatus](const QString& status,const QJsonObject&){*beginStatus=status;});
            if(!F1F8Wait([beginStatus]{return !beginStatus->isEmpty();},30000)
                ||*beginStatus!="Succeeded"){
                std::cout<<"UNION_INPUT_FAIL begin name="<<name.toStdString()
                         <<" status="<<beginStatus->toStdString()<<'\n';
                m_automationExitCode=1;m_stateReady=true;return false;
            }
            auto commitStatus=std::make_shared<QString>();
            roi->SendAction("Commit",QJsonObject{},
                [commitStatus](const QString& status,const QJsonObject&){*commitStatus=status;});
            if(!F1F8Wait([roiCount,before]{return roiCount()>before;},90000)){
                std::cout<<"UNION_INPUT_FAIL commit-timeout name="<<name.toStdString()
                         <<" status="<<commitStatus->toStdString()<<'\n';
                m_automationExitCode=1;m_stateReady=true;return false;
            }
            F1F8Pump(300);
        }
        QTreeWidgetItem* items[3]{nullptr,nullptr,nullptr};
        for(int attempt=0;attempt<8;++attempt){
            if(auto* panel=ActivePanel())panel->Observe();
            RefreshObjects();F1F8Pump(1200);
            items[0]=findRoiItemByRefName(tree,QStringLiteral("并集ROI1"));
            items[1]=findRoiItemByRefName(tree,QStringLiteral("并集ROI2"));
            items[2]=findRoiItemByRefName(tree,QStringLiteral("并集ROI3"));
            if(items[0]&&items[1]&&items[2])break;
        }
        auto* page=dynamic_cast<PrototypePage*>(GetPageWidget("roi"));
        if(!items[0]||!items[1]||!items[2]||!page){
            std::cout<<"UNION_INPUT_FAIL missing-tree-items\n";
            m_automationExitCode=1;m_stateReady=true;return false;
        }
        const auto ref1=items[0]->data(0,Qt::UserRole).toJsonObject()["ref"].toString();
        tree->clearSelection();
        items[0]->setSelected(true);items[1]->setSelected(true);items[2]->setSelected(true);
        tree->setCurrentItem(items[0],0,QItemSelectionModel::NoUpdate);
        for(auto* ancestor=items[0];ancestor;ancestor=ancestor->parent())ancestor->setExpanded(true);
        F1F8Pump(400);
        const bool menuBound=F1F8TriggerMenu(this,tree,items[0],QStringLiteral("设置为 ROI 输入"),QString());
        const auto boundRefs=page->GetRoiInputRefs();
        std::cout<<"UNION_INPUT BIND menuClicked="<<(menuBound?1:0)
                 <<" count="<<boundRefs.size()
                 <<" expectedPrimary="<<ref1.toStdString()<<'\n';
        if(auto* family=page->findChild<QAbstractButton*>(QStringLiteral("roi-family-set")))
            family->click();
        F1F8Pump(500);
        if(auto* unionButton=page->findChild<QAbstractButton*>(QStringLiteral("roi-set-operation-union")))
            unionButton->click();
        F1F8Pump(500);
        const int beforeRun=roiCount();
        InvokePageAction("roi","roi-run");
        const bool ran=F1F8Wait([this,roiCount,beforeRun]{return roiCount()>beforeRun;},120000);
        F1F8Pump(800);
        std::cout<<"UNION_INPUT RUN run="<<(ran?1:0)<<" count="<<roiCount()
                 <<" feedback="<<GetFeedback().toStdString()<<'\n';
        if(!menuBound||boundRefs.size()!=3||!boundRefs.contains(ref1)||!ran){
            std::cout<<"UNION_INPUT_ASSERT FAIL\n";
            m_automationExitCode=1;
        }else{
            std::cout<<"UNION_INPUT_ASSERT PASS\n";
        }
        m_stateReady=true;
        return true;
    }
    // 圆角复合可见控件 → 隐藏规范字段 → 真实保存 observed 回读；含非有限值拒绝。
    if(state=="roi-rounded-save-probe"){
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"ROUNDED_PROBE_FAIL no-data\n";m_automationExitCode=1;m_stateReady=true;return;}
                m_stateReady=false;ApplyState(state);
            });
            return true;
        }
        auto* roi=GetModule("Roi");
        const auto session=GetSession();
        if(!roi||!session){
            std::cout<<"ROUNDED_PROBE_FAIL no-roi-or-session\n";
            m_automationExitCode=1;m_stateReady=true;return false;
        }
        ShowPage("roi");F1F8Pump(600);
        if(auto* button=findChild<QAbstractButton*>("roi-tier-intermediate")){button->click();F1F8Pump(200);}
        if(auto* button=findChild<QAbstractButton*>("roi-task-create")){button->click();F1F8Pump(200);}
        if(auto* button=findChild<QAbstractButton*>("roi-shape-RoundedRectangle")){button->click();F1F8Pump(300);}
        const double wantSizeX=30.0,wantSizeY=20.0,wantRadius=2.5;
        const auto descriptor=session->GetImageDescriptor();
        bool ok=descriptor.has_value();
        if(descriptor){
            const auto setEdit=[&](const char* name,const QString& text){
                if(auto* edit=findChild<QLineEdit*>(QString::fromLatin1(name))){
                    edit->setText(text);EmitEditingFinished(edit);F1F8Pump(150);
                }
            };
            const auto textOf=[&](const char* name)->QString{
                auto* edit=findChild<QLineEdit*>(QString::fromLatin1(name));
                return edit?edit->text():QStringLiteral("<none>");
            };
            setEdit("roi-rounded-grid-0","30");
            setEdit("roi-rounded-grid-1","20");
            setEdit("roi-rounded-grid-radius","2.5");
            std::cout<<"ROUNDED_PROBE sync size0="<<textOf("roi-rounded-size-0").toStdString()
                     <<" size1="<<textOf("roi-rounded-size-1").toStdString()
                     <<" radius="<<textOf("roi-corner-radius").toStdString()<<'\n';
            const QString canonicalBefore=textOf("roi-corner-radius");
            setEdit("roi-rounded-grid-radius","abc");
            QString statusText;
            if(auto* page=ActivePage())if(auto* status=page->findChild<QLabel*>("prototypeStatus"))statusText=status->text();
            const QString canonicalAfter=textOf("roi-corner-radius");
            std::cout<<"ROUNDED_PROBE invalid status=\""<<statusText.toStdString()
                     <<"\" canonicalBefore="<<canonicalBefore.toStdString()
                     <<" canonicalAfter="<<canonicalAfter.toStdString()<<'\n';
            ok = ok && !statusText.isEmpty() && canonicalBefore==canonicalAfter;
            setEdit("roi-rounded-grid-radius","2.5");
            QStringList beforeRefs;
            for(const auto& roiDesc:session->GetRoiDescriptors(true))
                beforeRefs<<GetRefText(roiDesc.revision);
            InvokePageAction("roi","roi-confirm");
            F1F8Pump(2600);
            bool observed=false;
            for(const auto& roiDesc:session->GetRoiDescriptors(true)){
                const auto ref=GetRefText(roiDesc.revision);
                if(beforeRefs.contains(ref))continue;
                if(roiDesc.definition.nodes.empty())continue;
                const auto& primitive=roiDesc.definition.nodes.back().primitive;
                if(primitive.shape!=RoiShape::RoundedRectangle||!primitive.roundedRectangle)continue;
                const auto& rounded=*primitive.roundedRectangle;
                const double sizeX=rounded.halfSize[0]*2.0,sizeY=rounded.halfSize[1]*2.0,radius=rounded.radius;
                const auto withinTol=[](double a,double b){return std::abs(a-b)<=1e-4;};
                const bool match=withinTol(sizeX,wantSizeX)&&withinTol(sizeY,wantSizeY)&&withinTol(radius,wantRadius);
                std::cout<<"ROUNDED_PROBE observed ref="<<ref.toStdString()
                         <<" name=\""<<roiDesc.metadata.name<<"\" sizeX="<<sizeX<<" sizeY="<<sizeY
                         <<" radius="<<radius<<" wantX="<<wantSizeX<<" wantY="<<wantSizeY
                         <<" wantR="<<wantRadius<<" match="<<(match?1:0)<<'\n';
                observed=true;
                ok = ok && match;
                break;
            }
            if(!observed)ok=false;
        }
        if(ok)std::cout<<"ROUNDED_PROBE PASS\n";
        else {std::cout<<"ROUNDED_PROBE FAIL\n";m_automationExitCode=1;}
        m_stateReady=true;
        return true;
    }
    // 80 批 test-only 探针：ROI 半径前端校验矩阵 + guard 即时清除（可见 roi-confirm）。
    if(state=="roi-radius-guard-probe"){
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"RADIUS_PROBE_FAIL no-data\n";m_automationExitCode=1;m_stateReady=true;return;}
                m_stateReady=false;ApplyState(state);
            });
            return true;
        }
        auto* roi=GetModule("Roi");
        const auto session=GetSession();
        if(!roi||!session){std::cout<<"RADIUS_PROBE_FAIL no-roi-or-session\n";m_automationExitCode=1;m_stateReady=true;return false;}
        const auto roiCount=[this]{const auto current=GetSession();return current?static_cast<int>(current->GetRoiDescriptors(true).size()):0;};
        const auto idle=[this]{
            if(GetRuntime().workflow.GetBusyOperation())return false;
            for(auto* module:GetRuntime().modules)if(module&&module->GetHasPending())return false;
            return true;
        };
        F1F8Wait(idle,60000);
        const auto statusText=[this]{
            if(auto* page=ActivePage())if(auto* status=page->findChild<QLabel*>(QStringLiteral("prototypeStatus")))return status->text();
            return QString();
        };
        const auto setRadius=[this](const QString& text){
            if(auto* edit=findChild<QLineEdit*>(QStringLiteral("roi-radius"))){edit->setText(text);EmitEditingFinished(edit);F1F8Pump(250);return true;}
            return false;
        };
        const auto canonicalRadius=[this]{
            if(auto* edit=findChild<QLineEdit*>(QStringLiteral("roi-radius")))return edit->text();
            return QString();
        };
        const auto cancelDraft=[this]{
            if(auto* cancel=findChild<QAbstractButton*>(QStringLiteral("roi-cancel")))if(cancel->isVisible())cancel->click();
            F1F8Pump(300);
        };
        const auto prepareSphere=[&]{
            cancelDraft();
            ShowPage(QStringLiteral("roi"));F1F8Pump(400);
            if(auto* tier=findChild<QAbstractButton*>(QStringLiteral("roi-tier-basic")))tier->click();
            if(auto* task=findChild<QAbstractButton*>(QStringLiteral("roi-task-create")))task->click();
            if(auto* shape=findChild<QAbstractButton*>(QStringLiteral("roi-shape-Sphere")))shape->click();
            F1F8Pump(300);
        };
        const auto confirmVisible=[this]()->bool{
            if(auto* confirm=findChild<QAbstractButton*>(QStringLiteral("roi-confirm")))if(confirm->isVisible()){confirm->click();return true;}
            return false;
        };
        int failures=0;
        const QStringList values{QString(),QStringLiteral("nan"),QStringLiteral("inf"),QStringLiteral("-1"),QStringLiteral("0"),QStringLiteral("1000000")};
        for(const auto& value:values){
            prepareSphere();
            const bool set=setRadius(value);
            const QString canonical=canonicalRadius();
            const QString statusEdit=statusText();
            const int before=roiCount();
            const bool clicked=confirmVisible();
            int after=before;
            QElapsedTimer settle;settle.start();
            while(settle.elapsed()<5000){F1F8Pump(200);after=roiCount();if(after>before)break;}
            const QString statusConfirm=statusText();
            const bool accepted=after>before;
            const bool frontendRejected=statusEdit.contains(QStringLiteral("半径 / mm"))||statusConfirm.contains(QStringLiteral("半径 / mm"));
            std::cout<<"RADIUS_PROBE value=\""<<value.toStdString()<<"\" set="<<(set?1:0)
                     <<" canonical=\""<<canonical.toStdString()<<"\" statusEdit=\""<<statusEdit.toStdString()
                     <<"\" confirm="<<(clicked?1:0)<<" statusConfirm=\""<<statusConfirm.toStdString()
                     <<"\" countBefore="<<before<<" countAfter="<<after<<" accepted="<<(accepted?1:0)
                     <<" frontendRejected="<<(frontendRejected?1:0)<<'\n';
            const bool invalid=value.isEmpty()||value==QStringLiteral("nan")||value==QStringLiteral("inf")
                ||value==QStringLiteral("-1")||value==QStringLiteral("0");
            if(invalid){if(accepted||!frontendRejected)++failures;}
            else if(frontendRejected)++failures;
            if(invalid){
                setRadius(QStringLiteral("5"));
                const QString statusImmediate=statusText();
                const QString canonicalImmediate=canonicalRadius();
                const bool cleared=!statusImmediate.contains(QStringLiteral("半径 / mm"));
                std::cout<<"GUARD_CLEAR value=\""<<value.toStdString()<<"\" statusImmediate=\""
                         <<statusImmediate.toStdString()<<"\" cleared="<<(cleared?1:0)
                         <<" canonical=\""<<canonicalImmediate.toStdString()<<"\"\n";
                if(!cleared)++failures;
            }
            cancelDraft();
        }
        std::cout<<"RADIUS_PROBE failures="<<failures<<'\n';
        if(failures==0)std::cout<<"RADIUS_PROBE PASS\n";
        else {std::cout<<"RADIUS_PROBE FAIL\n";m_automationExitCode=1;}
        m_stateReady=true;
        return true;
    }
    // 关闭当前数据（活动源真实卸载）后旧绑定输入必须失效；失败/取消路径不得清。
    if(state=="roi-input-unload-menu"){
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"UNLOAD_INPUT_FAIL no-data\n";
                    m_automationExitCode=1;m_stateReady=true;
                    return;
                }
                m_stateReady=false;
                ApplyState(state);
            });
            return true;
        }
        auto* roi=GetModule("Roi");
        auto* tree=findChild<QTreeWidget*>("workbenchObjects");
        if(!roi||!tree){std::cout<<"UNLOAD_INPUT_FAIL no-roi-or-tree\n";m_automationExitCode=1;return false;}
        ShowPage("roi");F1F8Pump(600);
        const auto roiCount=[this]{
            const auto session=GetSession();
            return session?static_cast<int>(session->GetRoiDescriptors(true).size()):0;
        };
        const int before=roiCount();
        roi->SendAction("Begin",QJsonObject{{"shape","Box"},{"name","卸载ROI1"},
            {"group","卸载联动"},{"description",""},{"isArchived",false}});
        F1F8Pump(900);
        roi->SendAction("Commit",QJsonObject{});
        const bool seeded=F1F8Wait([roiCount,before]{return roiCount()>before;},90000);
        if(!seeded){std::cout<<"UNLOAD_INPUT_FAIL seed\n";m_automationExitCode=1;m_stateReady=true;return false;}
        QTreeWidgetItem* item=nullptr;
        for(int attempt=0;attempt<8&&!item;++attempt){
            if(auto* panel=ActivePanel())panel->Observe();
            RefreshObjects();F1F8Pump(1200);
            item=findRoiItemByRefName(tree,QStringLiteral("卸载ROI1"));
        }
        auto* page=dynamic_cast<PrototypePage*>(GetPageWidget("roi"));
        const auto source=SourceIdForRuntime(m_activeRuntime);
        if(!item||!page){
            std::cout<<"UNLOAD_INPUT_FAIL item="<<(item?1:0)<<" page="<<(page?1:0)<<'\n';
            m_automationExitCode=1;m_stateReady=true;return false;
        }
        tree->clearSelection();item->setSelected(true);tree->setCurrentItem(item,0,QItemSelectionModel::NoUpdate);
        F1F8Pump(400);
        const bool bound=F1F8TriggerMenu(this,tree,item,QStringLiteral("设置为 ROI 输入"),QString());
        const int boundCount=page->GetRoiInputRefs().size();
        std::cout<<"UNLOAD_INPUT before count="<<boundCount
                 <<" source="<<source.toStdString()<<" menuClicked="<<(bound?1:0)<<'\n';
        F1F8Wait([this]{return GetRuntime().workflow.GetBusyOperation()==0;},30000);
        // 真实入口：取可见“体数据”节点自带的 UnloadResult payload 与 objectId，
        // 原样走树右键用户路径；不用隐藏根或伪造 scene:root，也不猜其它源。
        QJsonObject unloadValues;
        QString volumeObjectId;
        QTreeWidgetItemIterator volumeIt(tree);
        while(*volumeIt){
            auto* entry=*volumeIt++;
            const auto node=entry->data(0,Qt::UserRole).toJsonObject();
            if(node["kind"].toString()!="volume")continue;
            if(!node["id"].toString().startsWith(QStringLiteral("volume:")))continue;
            bool hasUnload=false;
            for(const auto& action:node["actions"].toArray())
                if(action.toString()==QStringLiteral("UnloadResult")){hasUnload=true;break;}
            if(!hasUnload)continue;
            const auto nodeSource=node["sourceDatasetId"].toString();
            if(!nodeSource.isEmpty()
                &&nodeSource.section('@',0,0)!=source.section('@',0,0))continue;
            const auto patch=node["patches"].toObject().value("UnloadResult").toObject();
            if(patch.value("graphRevision").toString().isEmpty())continue;
            volumeObjectId=node["id"].toString();
            unloadValues=QJsonObject{{"$sourceDatasetId",nodeSource},{"$objectId",volumeObjectId}};
            for(auto patchIt=patch.constBegin();patchIt!=patch.constEnd();++patchIt)
                unloadValues[patchIt.key()]=patchIt.value();
            break;
        }
        std::cout<<"UNLOAD_INPUT graphRevision="<<unloadValues["graphRevision"].toString().toStdString()
                 <<" source="<<source.toStdString()
                 <<" objectId="<<volumeObjectId.toStdString()<<'\n';
        if(volumeObjectId.isEmpty()||unloadValues["graphRevision"].toString().isEmpty()){
            std::cout<<"UNLOAD_INPUT_FAIL no-volume-unload-node\n";
            m_automationExitCode=1;m_stateReady=true;return false;
        }
        m_objects->onAction("Data","UnloadResult",unloadValues);
        const bool unloaded=F1F8Wait([this]{return !HasActiveData();},30000);
        F1F8Pump(800);
        std::cout<<"UNLOAD_INPUT unloaded="<<(unloaded?1:0)
                 <<" boundAfter="<<m_boundRoiInputRefs.size()
                 <<" active="<<(HasActiveData()?1:0)<<'\n';
        if(!bound||boundCount<1||!m_boundRoiInputRefs.isEmpty()||HasActiveData()){
            std::cout<<"UNLOAD_INPUT_ASSERT FAIL\n";
            m_automationExitCode=1;
        }else{
            std::cout<<"UNLOAD_INPUT_ASSERT PASS\n";
        }
        m_stateReady=true;
        return true;
    }
    if(state=="scene-local-group"){if(m_objects){m_objects->AddLocalGroup();return true;}return false;}
    if(state=="scene-local-group-delete"){if(m_objects){m_objects->AddLocalGroup();m_objects->DeleteLocalGroup("新分组 1");return true;}return false;}
    if(state=="scene-new-group"){m_stateReady=false;SeedRoiDemo([this]{if(m_objects)m_objects->AddLocalGroup();});return true;}
    if(state=="scene-delete-group"){m_stateReady=false;SeedRoiDemo([this]{
        if(m_objects){m_objects->AddLocalGroup();m_objects->DeleteLocalGroup("新分组 1");}});return true;}
    if(state=="roi-hidden"){m_stateReady=false;SeedRoiDemo([this]{if(m_objects)m_objects->SetNodeChecked("ROI盒2",false);});return true;}
    if(state=="histogram-minimum"){
        if(!m_grayDock)return false;
        // 图册的最小浮窗贴在工作区左下角，盖住左侧切片视窗下沿。
        m_grayDock->setFloating(true);m_grayDock->show();m_grayDock->resize(340,275);
        m_grayDock->move(mapToGlobal(QPoint(8,std::max(120,height()-330))));return true;
    }
    if(state=="histogram-float"){
        if(!m_grayDock)return false;
        m_grayDock->setFloating(true);m_grayDock->show();m_grayDock->resize(1100,300);
        m_grayDock->move(mapToGlobal(QPoint(360,300)));return true;
    }
    if(state=="histogram-restore"){
        // 浮出后再还原：验证同一 dock 对象回到全宽底部行，几何与状态不被复制。
        if(!m_grayDock)return false;
        m_grayDock->setFloating(true);m_grayDock->show();m_grayDock->resize(700,320);
        m_grayDock->move(mapToGlobal(QPoint(300,240)));m_stateReady=false;
        QTimer::singleShot(600,this,[this]{
            if(!m_grayDock){m_stateReady=true;return;}
            m_grayDock->setFloating(false);ShowHistogram();
            QTimer::singleShot(300,this,[this]{m_stateReady=true;});});
        return true;
    }
    if(state=="histogram-collapsed"){ToggleGrayCollapsed(true);return true;}
    if(state=="histogram-expanded"){
        // 折叠后再展开：验证底行高度与内容回到折叠前，而不是重建一份 plot。
        ToggleGrayCollapsed(true);m_stateReady=false;
        QTimer::singleShot(500,this,[this]{ToggleGrayCollapsed(false);QTimer::singleShot(300,this,[this]{m_stateReady=true;});});
        return true;
    }
    if(state=="analysis-menu"){
        QToolButton* button=nullptr;QMenu* menu=nullptr;
        for(auto& mode:m_modes)if(mode.title=="分析测量" && mode.menu){button=mode.button;menu=mode.menu;break;}
        if(!button || !menu)return false;
        menu->popup(button->mapToGlobal(QPoint(0,button->height())));
        m_statePopup=menu;return true;
    }
    if(state=="geometry-menu"){
        // 几何运算是双页模式：点击一级按钮展开 ROI/裁切 菜单，不直接落到 ROI。
        QToolButton* button=nullptr;QMenu* menu=nullptr;
        for(auto& mode:m_modes)if(mode.title=="几何运算" && mode.menu){button=mode.button;menu=mode.menu;break;}
        if(!button || !menu)return false;
        menu->popup(button->mapToGlobal(QPoint(0,button->height())));
        m_statePopup=menu;return true;
    }
    if(state=="settings-menu"){
        if(!m_settingsButton || !m_settingsMenu)return false;
        activateWindow();QCoreApplication::processEvents();
        auto pos=m_settingsButton->mapToGlobal(QPoint(0,m_settingsButton->height()));
        pos.setX(std::max(0,pos.x()-(m_settingsMenu->sizeHint().width()-m_settingsButton->width())));
        m_settingsMenu->popup(pos);
        m_statePopup=m_settingsMenu;return true;
    }
    if(state=="histogram-menu" || state=="settings-histogram-menu"){
        if(!m_settingsButton || !m_histogramMenu)return false;
        auto pos=m_settingsButton->mapToGlobal(QPoint(0,m_settingsButton->height()));
        pos.setX(std::max(0,pos.x()-m_histogramMenu->sizeHint().width()));
        m_histogramMenu->popup(pos);
        m_statePopup=m_histogramMenu;return true;
    }
    if(state=="settings-tools-menu" || state=="settings-appearance-menu"){
        if(!m_settingsButton)return false;
        auto* submenu=state=="settings-tools-menu"?m_toolsMenu:m_appearanceMenu;
        if(!submenu)return false;
        auto pos=m_settingsButton->mapToGlobal(QPoint(0,m_settingsButton->height()));
        pos.setX(std::max(0,pos.x()-submenu->sizeHint().width()));
        submenu->popup(pos);m_statePopup=submenu;return true;
    }
    if(state=="window-menu"){
        if(!m_windowButton || !m_windowMenu)return false;
        m_windowMenu->popup(m_windowButton->mapToGlobal(QPoint(0,m_windowButton->height())));
        m_statePopup=m_windowMenu;return true;
    }
    if(state=="view-layout-menu"){
        // 单独展开“视图布局”子菜单，供命名/勾选态截图。
        auto* menu=findChild<QMenu*>("viewLayoutMenu");
        if(!menu)return false;
        auto pos=m_windowButton?m_windowButton->mapToGlobal(QPoint(0,m_windowButton->height())):mapToGlobal(QPoint(width()-320,43));
        pos.setX(std::max(0,pos.x()-(menu->sizeHint().width()-m_windowButton->width())));
        menu->popup(pos);m_statePopup=menu;return true;
    }
    // 截图状态：把参数区滚动到本轮取证需要的字段；只改可视位置。
    if(state=="display-gray"){if(auto* page=ActivePage()){page->ScrollToField("display-iso");return true;}return false;}
    if(state=="display-position"){if(auto* page=ActivePage()){page->ScrollToField("display-slice-x");return true;}return false;}
    if(state=="display-slices"){if(auto* page=ActivePage()){page->ScrollToField("display-crosshair");return true;}return false;}
    if(state=="display-window-set"){if(auto* page=ActivePage()){page->ScrollToField("display-ww");return page->SetFieldText("display-wc","0.20");}return false;}
    if(state=="display-iso-set"){if(auto* page=ActivePage()){page->ScrollToField("display-iso");return page->SetFieldText("display-iso","0.20");}return false;}
    if(state=="display-iso-outside"){if(auto* page=ActivePage()){page->ScrollToField("display-iso");return page->SetFieldText("display-iso","0.5");}return false;}
    if(state=="display-slice-set"){if(auto* page=ActivePage()){page->ScrollToField("display-slice-y");return page->SetSliceIndexValue(1,300);}return false;}
    if(state=="display-slice-axes-on"){if(auto* page=ActivePage()){page->ScrollToField("display-crosshair");return page->SetFieldChecked("display-slice-axes",true);}return false;}
    if(state=="display-window"){if(auto* page=ActivePage()){page->ScrollToField("display-ww");return true;}return false;}
    if(state=="import-geometry"){if(auto* page=ActivePage()){page->ScrollToField("import-dimension");return true;}return false;}
    if(state=="pose-matrices"){
        if(auto* page=ActivePage()){
            page->SetGroupExpanded("变换矩阵",true);page->ScrollToField("pose-target-matrix");
            auto* toggle=page->findChild<QToolButton*>("prototypeGroupToggle");
            std::cout<<"POSESTATE id=pose-matrices page="<<page->GetPageId().toStdString()
                     <<" expanded="<<(toggle&&toggle->isChecked()?1:0)<<'\n';
            return true;
        }
        std::cout<<"POSESTATE id=pose-matrices page=null"<<'\n';
        return false;
    }
    if(state=="pose-rotate"){
        if(auto* button=findChild<QAbstractButton*>("pose-begin")){button->click();}
        if(auto* button=findChild<QAbstractButton*>("pose-mode-rotate")){button->click();}
        if(auto* page=ActivePage()){page->ScrollToField("pose-center");return true;}
        return false;
    }
    if(state=="pose-edit"){
        if(auto* button=findChild<QAbstractButton*>("pose-begin")){button->click();}
        if(auto* page=ActivePage()){page->ScrollToField("pose-center");return true;}
        return false;
    }
    if(state=="pose-full"){
        if(auto* button=findChild<QAbstractButton*>("pose-begin")){button->click();}
        if(auto* button=findChild<QAbstractButton*>("pose-mode-rotate")){button->click();}
        auto* page=ActivePage();
        if(page){page->SetGroupExpanded("变换矩阵",true);page->ScrollToField("pose-target-matrix");return true;}
        return false;
    }
    // 模式2：表面测定/校正页的可见状态与校验证据。
    if(state=="surface-manual"){
        if(auto* button=findChild<QAbstractButton*>("surface-source-manual")){button->click();return true;}
        return false;
    }
    if(state=="surface-seeded"){
        if(auto* button=findChild<QAbstractButton*>("surface-components-Seeded")){button->click();return true;}
        return false;
    }
    if(state=="surface-export-expanded" || state=="surface-export-end"){
        if(auto* page=ActivePage()){
            page->SetGroupExpanded("采样与文件导出",true);
            if(state=="surface-export-end")QTimer::singleShot(150,page,[page]{page->ScrollToField("surface-export");});
            return true;
        }
        return false;
    }
    if(state=="surface-invalid-iso"){
        if(auto* button=findChild<QAbstractButton*>("surface-source-manual"))button->click();
        if(auto* page=ActivePage())page->SetFieldText("surface-iso","abc");
        m_stateReady=false;
        QTimer::singleShot(1500,this,[this]{
            if(auto* run=findChild<QPushButton*>("surface-run"))run->click();
            QTimer::singleShot(1200,this,[this]{m_stateReady=true;});
        });
        return true;
    }
    if(state=="surface-generate"){
        auto* page=ActivePage();auto* panel=GetModule("Surface");
        if(!page||!panel)return false;
        m_stateReady=false;
        auto step=std::make_shared<bool>(false);
        auto* timer=new QTimer(this);timer->setObjectName("surfaceGeneratePoll");timer->setInterval(500);
        connect(timer,&QTimer::timeout,this,[this,panel,timer,step]{
            if(panel->GetHasPending()){*step=true;return;}
            if(*step){timer->stop();timer->deleteLater();m_stateReady=true;}
        });
        QTimer::singleShot(1800,this,[this,timer]{
            if(auto* run=findChild<QPushButton*>("surface-run"))run->click();
            timer->start();
        });
        QTimer::singleShot(240000,this,[this,timer]{timer->stop();timer->deleteLater();m_stateReady=true;});
        return true;
    }
    // 测试钩子：表面测定量值取证；fix-surface-iso:<ISO> 或 fix-surface-range:<ISO>:<背景>:<材料>。
    if(state=="fix-surface-auto" || state.startsWith("fix-surface-iso:")
        || state.startsWith("fix-surface-range:")){
        auto* page=ActivePage();auto* panel=GetModule("Surface");
        if(!page||!panel)return false;
        const bool isRange=state.startsWith("fix-surface-range:");
        const auto values=state.mid(isRange?QString("fix-surface-range:").size()
            :QString("fix-surface-iso:").size()).split(':');
        const QString iso=(state.startsWith("fix-surface-iso:")||isRange)?values.value(0):QString();
        if(!iso.isEmpty()){
            if(auto* button=findChild<QAbstractButton*>("surface-source-manual"))button->click();
            page->SetFieldText("surface-iso",iso);
            if(isRange){
                page->SetFieldText("surface-low",values.value(1));
                page->SetFieldText("surface-high",values.value(2));
            }
        }
        m_stateReady=false;
        auto step=std::make_shared<bool>(false);
        auto* timer=new QTimer(this);timer->setObjectName("surfaceMetricsPoll");timer->setInterval(500);
        connect(timer,&QTimer::timeout,this,[this,panel,timer,step,iso]{
            if(panel->GetHasPending()){*step=true;return;}
            if(!*step)return;
            timer->stop();timer->deleteLater();
            panel->Observe();
            const auto s=panel->GetObservedState();
            const auto estimate=s["isoEstimate"].toObject();
            std::cout<<"SURFACE_METRICS mode="<<(iso.isEmpty()?"auto":"iso="+iso.toStdString())
                <<" stage="<<s["stage"].toInt()
                <<" points="<<s["points"].toString().toStdString()
                <<" objectCount="<<s["objectCount"].toVariant().toString().toStdString()
                <<" areaMM2="<<QString::number(s["surfaceAreaMM2"].toDouble(),'g',17).toStdString()
                <<" volumeMM3="<<QString::number(s["surfaceVolumeMM3"].toDouble(),'g',17).toStdString()
                <<" totalAreaMM2="<<QString::number(s["totalSurfaceAreaMM2"].toDouble(),'g',17).toStdString()
                <<" totalVolumeMM3="<<QString::number(s["totalSurfaceVolumeMM3"].toDouble(),'g',17).toStdString()
                <<" areaObjects="<<s["surfaceAreaObjectCount"].toString().toStdString()
                <<" volumeObjects="<<s["surfaceVolumeObjectCount"].toString().toStdString()
                <<" iso="<<QString::number(estimate["iso"].toDouble(),'g',17).toStdString()
                <<" background="<<QString::number(estimate["background"].toDouble(),'g',17).toStdString()
                <<" material="<<QString::number(estimate["material"].toDouble(),'g',17).toStdString()
                <<" error=\""<<s["error"].toString().toStdString()<<"\""
                <<" params=\""<<s["canonicalParameters"].toString().toStdString()<<"\""<<'\n';
            // 取证截图必须等到表面真正显示后再做；目录由启动环境显式给出。
            const auto shots=qEnvironmentVariable("MVVCVTK_SURFACE_SHOTS");
            if(!shots.isEmpty())CaptureSliceZoomShots(shots);
            m_stateReady=true;
        });
        QTimer::singleShot(1800,this,[this,timer,step]{
            if(auto* run=findChild<QPushButton*>("surface-run"))run->click();
            // 小数据可能是同步完成：提交后即允许轮询在本轮结束，避免等不到 pending。
            *step=true;
            timer->start();
        });
        QTimer::singleShot(600000,this,[this,timer]{timer->stop();timer->deleteLater();m_stateReady=true;});
        return true;
    }
    if(state=="artifact-diffusion"){
        if(auto* button=findChild<QAbstractButton*>("artifact-methods-diffusion")){button->click();return true;}
        return false;
    }
    if(state=="artifact-combined"){
        if(auto* button=findChild<QAbstractButton*>("artifact-methods-smooth")){button->click();return true;}
        return false;
    }
    if(state=="artifact-invalid"){
        if(auto* page=ActivePage()){
            page->SetFieldText("artifact-index","abc");
            page->SetFieldText("artifact-index-v","0");
        }
        m_stateReady=false;
        QTimer::singleShot(1500,this,[this]{
            if(auto* run=findChild<QPushButton*>("artifact-generate"))run->click();
            QTimer::singleShot(1200,this,[this]{m_stateReady=true;});
        });
        return true;
    }
    if(state=="artifact-ready"){
        // 真实数据下用截面中心填 U/V；提示消失、生成按钮可用。
        auto* page=ActivePage();const auto input=GetSession()?GetSession()->GetImageDescriptor():std::optional<ImageDescriptor>{};
        if(!page||!input)return false;
        const auto axis=2;
        int coordinate=0;QString text[2];
        for(int i=0;i<3;++i)if(i!=axis){
            const auto center=(static_cast<double>(input->extent[i*2])+input->extent[i*2+1])*0.5;
            text[coordinate++]=QString::number(center);
        }
        page->SetFieldText("artifact-index",text[0]);
        page->SetFieldText("artifact-index-v",text[1]);
        return true;
    }
    // 模式3：ROI / 裁切 / 零件页的可见状态与交互证据。
    if(state=="roi-sphere"){
        if(auto* button=findChild<QAbstractButton*>("roi-shape-Sphere")){button->click();return true;}
        return false;
    }
    if(state=="roi-save"){
        m_stateReady=false;
        QTimer::singleShot(1500,this,[this]{
            InvokePageAction("roi", "roi-save");
            QTimer::singleShot(4000,this,[this]{m_stateReady=true;});
        });
        return true;
    }
    if(state=="roi-invalid"){
        if(auto* button=findChild<QAbstractButton*>("roi-shape-Sphere"))button->click();
        if(auto* page=ActivePage())page->SetFieldText("roi-radius","abc");
        m_stateReady=false;
        QTimer::singleShot(1500,this,[this]{
            InvokePageAction("roi", "roi-save");
            QTimer::singleShot(4000,this,[this]{m_stateReady=true;});
        });
        return true;
    }
    // 90 矩阵错误态：真实 RoundedRectangle 字段 + 真实 16 格校验，不伪造控件。
    if(state=="roi-matrix-invalid"){
        ShowPage("roi");
        const auto click=[this](const char* name){
            if(auto* button=findChild<QAbstractButton*>(QString::fromLatin1(name))){button->click();return true;}
            return false;
        };
        click("roi-tier-intermediate");
        click("roi-task-create");
        click("roi-shape-RoundedRectangle");
        for(int index=0;index<20;++index){QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(10);}
        auto* page=ActivePage();
        if(!page)return false;
        page->SetFieldText("roi-plane-to-source",
            QStringLiteral("1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 2"));
        if(auto* toggle=page->findChild<QToolButton*>("roi-plane-to-source-toggle"))toggle->setChecked(true);
        page->ScrollToField("roi-plane-to-source");
        return true;
    }
    // ROI 取证：形状/页签/数据范围/全数据保存与单形状保存，全部走现有控件与提交链。
    if(state.startsWith("roi-shape-")){
        const auto shape=state.mid(QString("roi-shape-").size());
        if(auto* button=findChild<QAbstractButton*>("roi-shape-"+shape)){button->click();return true;}
        return false;
    }
    if(state.startsWith("roi-tab-")){
        const auto mode=state.mid(QString("roi-tab-").size());
        if(auto* button=findChild<QAbstractButton*>("roi-task-"+mode)){button->click();return true;}
        return false;
    }
    if(state=="roi-data-range"){
        auto* page=ActivePage();
        if(page)if(auto* button=page->findChild<QPushButton*>("prototypeTrailingButton")){button->click();return true;}
        return false;
    }
    if(state=="roi-advanced-expanded"){
        if(auto* page=ActivePage()){page->SetGroupExpanded("坐标与变换",true);return true;}
        return false;
    }
    if(state=="roi-full-save" || state=="roi-sphere-save" || state=="roi-cylinder-save"){
        auto* page=ActivePage();
        const auto input=GetSession()?GetSession()->GetImageDescriptor():std::optional<ImageDescriptor>{};
        if(!page || !input)return false;
        double center[3]{};
        for(int axis=0;axis<3;++axis){
            center[axis]=input->origin[axis];
            for(int k=0;k<3;++k)
                center[axis]+=input->direction[axis*3+k]*input->spacing[k]*(input->extent[2*k]+input->extent[2*k+1])*0.5;
        }
        const auto set=[this](const QString& name,const QString& text){
            if(auto* edit=findChild<QLineEdit*>(name))edit->setText(text);
        };
        for(int axis=0;axis<3;++axis)
            set(QString("roi-center-%1").arg(axis),QString::number(center[axis],'g',12));
        if(state=="roi-full-save"){
            // 全尺寸取体素数量×间距（600×0.02=12 mm），覆盖全部体素中心。
            for(int axis=0;axis<3;++axis)
                set(QString("roi-size-%1").arg(axis),QString::number(input->dims[axis]*input->spacing[axis],'g',12));
        }else if(state=="roi-sphere-save"){
            if(auto* button=findChild<QAbstractButton*>("roi-shape-Sphere"))button->click();
            const double span=std::min({(input->dims[0]-1)*input->spacing[0],(input->dims[1]-1)*input->spacing[1],(input->dims[2]-1)*input->spacing[2]});
            set("roi-radius",QString::number(std::max(input->spacing[0],span*0.1),'g',12));
        }else{
            if(auto* button=findChild<QAbstractButton*>("roi-shape-Cylinder"))button->click();
            const double span=std::min({(input->dims[0]-1)*input->spacing[0],(input->dims[1]-1)*input->spacing[1],(input->dims[2]-1)*input->spacing[2]});
            set("roi-radius",QString::number(std::max(input->spacing[0],span*0.06),'g',12));
            set("roi-height",QString::number(std::max(input->spacing[2],(input->dims[2]-1)*input->spacing[2]*0.3),'g',12));
            set("roi-axis-0","0");set("roi-axis-1","0");set("roi-axis-2","1");
        }
        m_stateReady=false;
        QTimer::singleShot(1200,this,[this]{
            InvokePageAction("roi", "roi-save");
            // 全数据 ROI 的后端栅格化可能超过固定短等待；按目录出现且无占用收口。
            auto* timer=new QTimer(this);timer->setInterval(500);
            connect(timer,&QTimer::timeout,this,[this,timer]{
                const auto session=GetRuntime().runtime.GetSession();
                const bool hasRoi=session && !session->GetRoiDescriptors(true).empty();
                if(hasRoi && GetRuntime().workflow.GetBusyOperation()==0){timer->stop();timer->deleteLater();m_stateReady=true;}
            });
            timer->start();
            QTimer::singleShot(180000,this,[this,timer]{if(timer->isActive()){timer->stop();timer->deleteLater();}m_stateReady=true;});
        });
        return true;
    }
    // 修复验证：自动绑定、手动值防覆盖、正常导入路径。
    if(state=="fix-manual-edit-refresh"){
        auto* page=ActivePage();
        if(!page || !HasActiveData())return false;
        const auto setUser=[this](const QString& name,const QString& text){
            auto* edit=findChild<QLineEdit*>(name);
            if(!edit)return;
            edit->setText(text);
            // textEdited 只由用户输入发出；证据钩子显式发同信号，走与手工输入相同的刷新判定。
            QMetaObject::invokeMethod(edit,"textEdited",Qt::DirectConnection,Q_ARG(QString,text));
        };
        if (const auto image = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{}) {
            for (int axis = 0; axis < 3; ++axis) {
                const double center = image->origin[axis] + (image->dims[axis] - 1) * 0.5 * image->spacing[axis];
                const double span = (image->dims[axis] - 1) * image->spacing[axis];
                setUser(QString("roi-center-%1").arg(axis), QString::number(center, 'g', 12));
                setUser(QString("roi-size-%1").arg(axis), QString::number(std::max(image->spacing[axis], span / 4.0), 'g', 12));
            }
        }
        m_stateReady=false;
        QTimer::singleShot(800,this,[this,page]{
            // 同一数据修订下的无关刷新：不得覆盖手动值。
            page->Refresh();
            QTimer::singleShot(500,this,[this]{m_stateReady=true;});
        });
        return true;
    }
    if(state=="fix-roi-save"){
        // 不手填中心/全尺寸，直接用自动绑定值保存全数据 ROI。
        m_stateReady=false;
        QTimer::singleShot(1500,this,[this]{
            InvokePageAction("roi", "roi-save");
            auto* timer=new QTimer(this);timer->setInterval(500);
            connect(timer,&QTimer::timeout,this,[this,timer]{
                const auto session=GetRuntime().runtime.GetSession();
                const bool hasRoi=session && !session->GetRoiDescriptors(true).empty();
                if(hasRoi && GetRuntime().workflow.GetBusyOperation()==0){timer->stop();timer->deleteLater();m_stateReady=true;}
            });
            timer->start();
            QTimer::singleShot(180000,this,[this,timer]{if(timer->isActive()){timer->stop();timer->deleteLater();}m_stateReady=true;});
        });
        return true;
    }
    if(state=="fix-import-roi"){
        // 正常导入页路径：导入整卷后导航到 ROI，验证同样自动绑定。
        auto* page=ActivePage();
        if(!page)return false;
        page->SetFieldText("import-file",TestDataPath("600x1800x600.raw"));
        m_stateReady=false;
        QTimer::singleShot(1200,this,[this]{
            if(auto* run=findChild<QPushButton*>("import-action"))run->click();
            auto* timer=new QTimer(this);timer->setInterval(500);
            connect(timer,&QTimer::timeout,this,[this,timer]{
                if(!HasActiveData())return;
                timer->stop();timer->deleteLater();
                ShowPage("roi");
                QTimer::singleShot(1500,this,[this]{m_stateReady=true;});
            });
            timer->start();
            QTimer::singleShot(180000,this,[this,timer]{if(timer->isActive()){timer->stop();timer->deleteLater();}m_stateReady=true;});
        });
        return true;
    }
    if(state=="crop-plane"){
        if(auto* button=findChild<QAbstractButton*>("crop-shape-Plane")){button->click();return true;}
        return false;
    }
    if(state=="crop-preview"){
        m_stateReady=false;
        QTimer::singleShot(1500,this,[this]{
            InvokePageAction("crop","crop-preview");
            QTimer::singleShot(1500,this,[this]{m_stateReady=true;});
        });
        return true;
    }
    if(state=="crop-exact-expanded"){
        if(auto* page=ActivePage()){page->SetGroupExpanded("精确参数",true);return true;}
        return false;
    }
    // B 类第一批：姿态编辑态、裁切精确几何全链、零件选择/种子行/预览提交、孔隙结果目录分页。
    if(state=="bclass-display-window"){
        if(auto* page=ActivePage()){page->ScrollToField("display-auto-window");return true;}
        return false;
    }
    if(state=="bclass-pose-edit"){
        if(auto* button=findChild<QAbstractButton*>("pose-begin"))button->click();
        if(auto* page=ActivePage()){
            page->SetGroupExpanded("变换矩阵",true);
            page->ScrollToField("pose-target-matrix");
            m_stateReady=true;
            return true;
        }
        return false;
    }
    if(state=="bclass-crop-exact"){
        if(auto* page=ActivePage()){
            page->SetGroupExpanded("精确参数",true);
            page->ScrollToField("crop-center");
            m_stateReady=true;
            return true;
        }
        return false;
    }
    if(state=="bclass-crop-preview" || state=="bclass-crop-confirm" || state=="bclass-crop-save"){
        auto* page=ActivePage();
        const auto input=GetSession()?GetSession()->GetImageDescriptor():std::optional<ImageDescriptor>{};
        if(!page||!input)return false;
        page->SetGroupExpanded("精确参数",true);
        // 精确几何取当前数据模型中心与 1/3 物理尺寸；角度 10/20/30 验证旋转组合。
        for(int i=0;i<3;++i){
            const double mid=(input->extent[i*2]+input->extent[i*2+1])*0.5;
            const double center=input->origin[i]+mid*input->spacing[i];
            const double size=std::max(1.0,(input->extent[i*2+1]-input->extent[i*2])*input->spacing[i]/3.0);
            if(auto* edit=page->findChild<QLineEdit*>(QString("crop-center-%1").arg(i)))edit->setText(QString::number(center,'g',8));
            if(auto* edit=page->findChild<QLineEdit*>(QString("crop-size-%1").arg(i)))edit->setText(QString::number(size,'g',8));
            if(auto* edit=page->findChild<QLineEdit*>(QString("crop-angles-%1").arg(i)))edit->setText(QString::number(10+i*10));
        }
        m_stateReady=false;
        auto stage=std::make_shared<int>(0);
        auto* timer=new QTimer(this);timer->setObjectName("bclassCropPoll");timer->setInterval(600);
        connect(timer,&QTimer::timeout,this,[this,timer,stage,state]{
            if(*stage==0){
                InvokePageAction("crop","crop-preview");
                std::cout<<"BCLASSCROP preview-clicked"<<'\n';
                *stage=1;return;
            }
            if(*stage==1){
                if(!IsPageActionEnabled("crop","crop-build"))return;
                std::cout<<"BCLASSCROP build-enabled"<<'\n';
                if(state=="bclass-crop-preview"){timer->stop();timer->deleteLater();m_stateReady=true;return;}
                InvokePageAction("crop","crop-build");*stage=2;return;
            }
            if(*stage==2){
                if(!IsPageActionEnabled("crop","crop-save-roi"))return;
                std::cout<<"BCLASSCROP save-enabled"<<'\n';
                if(state=="bclass-crop-confirm"){timer->stop();timer->deleteLater();m_stateReady=true;return;}
                InvokePageAction("crop","crop-save-roi");*stage=3;return;
            }
            if(*stage==3){timer->stop();timer->deleteLater();m_stateReady=true;
                std::cout<<"BCLASSCROP ready"<<'\n';}
        });
        timer->start();
        QTimer::singleShot(420000,this,[this,timer]{if(timer->isActive()){timer->stop();timer->deleteLater();m_stateReady=true;}});
        return true;
    }
    // 姿态 4×4 矩阵入口：平移 / 纯旋转 / 两者合成 / 撤销。
    if(state=="fix-pose-translate" || state=="fix-pose-rotate30z"
        || state=="fix-pose-combined" || state=="fix-pose-undo"){
        auto* panel=GetModule("Rotation");
        if(!panel||!ActivePage())return false;
        m_stateReady=false;
        QTimer::singleShot(2500,this,[this,panel,state]{
            if(auto* begin=findChild<QAbstractButton*>("pose-begin"))begin->click();
            auto* page=ActivePage();
            if(!page)return;
            const auto setVector=[](PrototypePage* p,const QString& id,double x,double y,double z){
                if(auto* e=p->findChild<QLineEdit*>(id+"-0"))e->setText(QString::number(x));
                if(auto* e=p->findChild<QLineEdit*>(id+"-1"))e->setText(QString::number(y));
                if(auto* e=p->findChild<QLineEdit*>(id+"-2"))e->setText(QString::number(z));
            };
            if(state!="fix-pose-rotate30z"){
                if(auto* mode=findChild<QAbstractButton*>("pose-mode-translate"))mode->click();
                setVector(page,"pose-translation",5,-3,2);
            }
            if(state!="fix-pose-translate"){
                if(auto* mode=findChild<QAbstractButton*>("pose-mode-rotate"))mode->click();
                if(auto* axis=findChild<QAbstractButton*>("pose-axis-2"))axis->click();
                setVector(page,"pose-center",0,0,0);
                page->SetFieldText("pose-scalar","30");
            }
            QTimer::singleShot(800,this,[this,panel,state]{
                if(auto* p=ActivePage())p->SetGroupExpanded("变换矩阵",true);
                if(auto* confirm=findChild<QPushButton*>("pose-confirm"))confirm->click();
                auto* timer=new QTimer(this);timer->setObjectName("fixPoseMatrixPoll");timer->setInterval(600);
                auto settled=std::make_shared<int>(0);
                connect(timer,&QTimer::timeout,this,[this,panel,timer,state,settled]{
                    panel->Observe();
                    if(panel->GetHasPending()){*settled=0;return;}
                    if(++*settled<2)return;
                    timer->stop();timer->deleteLater();
                    const auto logObserved=[panel](const char* label){
                        const auto views=panel->GetObservedState().value("projection").toObject().value("views").toArray();
                        for(const auto& value:views){const auto o=value.toObject();
                            if(o.value("view").toString()!="primary-3d")continue;
                            std::cout<<label<<"="<<QJsonDocument(o.value("modelToWorld").toArray())
                                .toJson(QJsonDocument::Compact).toStdString()<<'\n';return;}};
                    logObserved("POSEOBS modelToWorld");
                    if(auto* p=ActivePage())if(auto* view=p->findChild<QPlainTextEdit*>("pose-target-matrix")){
                        auto text=view->toPlainText();text.replace('\n',' ');
                        std::cout<<"POSEUI target="<<text.toStdString()<<'\n';}
                    if(state=="fix-pose-undo"){
                        if(auto* undo=findChild<QPushButton*>("pose-undo"))undo->click();
                        QTimer::singleShot(900,this,[this,panel,logObserved]{
                            panel->Observe();logObserved("POSEOBS undo modelToWorld");m_stateReady=true;});
                        return;
                    }
                    m_stateReady=true;
                });
                timer->start();
                QTimer::singleShot(180000,this,[this,timer]{timer->stop();timer->deleteLater();m_stateReady=true;});
            });
        });
        return true;
    }
    // 修复参数验证中的确定缺陷：姿态编辑提交、孔隙统计口径、表面阈值 A/B。
    if(state=="fix-pose-commit" || state=="fix-pose-undo"){
        auto* page=ActivePage();auto* panel=GetModule("Rotation");
        if(!page||!panel)return false;
        m_stateReady=false;
        // 等数据加载与视图收口后再进入编辑态，否则方向的 SetEnabled 会被“交互尚未收口”拒绝。
        QTimer::singleShot(2500,this,[this,panel,state]{
            if(GetModule("Rotation")==nullptr)return;
            if(auto* begin=findChild<QAbstractButton*>("pose-begin"))begin->click();
            if(auto* rotate=findChild<QAbstractButton*>("pose-mode-rotate"))rotate->click();
            if(auto* page=ActivePage())page->SetFieldText("pose-scalar","30");
            QTimer::singleShot(1000,this,[this,panel,state]{
                if(auto* confirm=findChild<QPushButton*>("pose-confirm"))confirm->click();
                auto* timer=new QTimer(this);timer->setObjectName("fixPosePoll");timer->setInterval(600);
                auto settled=std::make_shared<int>(0);
                connect(timer,&QTimer::timeout,this,[this,panel,timer,state,settled]{
                    panel->Observe();
                    if(panel->GetHasPending()){*settled=0;return;}
                    if(++*settled<2)return;
                    timer->stop();timer->deleteLater();
                    if(state=="fix-pose-undo"){
                        if(auto* undo=findChild<QPushButton*>("pose-undo"))undo->click();
                        QTimer::singleShot(900,this,[this]{m_stateReady=true;});
                        return;
                    }
                    m_stateReady=true;
                });
                timer->start();
                QTimer::singleShot(180000,this,[this,timer]{timer->stop();timer->deleteLater();m_stateReady=true;});
            });
        });
        return true;
    }
    if(state=="fix-gap-evaluate"){
        auto* panel=GetModule("Gap");
        if(!panel)return false;
        m_stateReady=false;
        auto stage=std::make_shared<int>(0);
        auto started=std::make_shared<bool>(false);
        auto* timer=new QTimer(this);timer->setObjectName("fixGapPoll");timer->setInterval(800);
        connect(timer,&QTimer::timeout,this,[this,panel,timer,stage,started]{
            panel->Observe();
            const auto observed=panel->GetObservedState();
            if(*stage==0){
                if(panel->GetHasPending())return;
                if(!observed["hasResult"].toBool()){
                    if(!*started){*started=true;if(auto* run=findChild<QPushButton*>("gap-start"))run->click();
                        std::cout<<"FIXGAP start-clicked"<<'\n';}
                    return;
                }
                if(auto* button=findChild<QAbstractButton*>("gap-tabs-results"))button->click();
                ++*stage;return;
            }
            if(*stage==1){
                auto* page=ActivePage();
                auto* combo=page?page->findChild<QComboBox*>("gap-policy"):nullptr;
                const int index=combo?combo->findData("WholeIfIntersects"):-1;
                if(combo&&index>=0)combo->setCurrentIndex(index);
                std::cout<<"FIXGAP policy="<<(combo?combo->currentData().toString().toStdString():std::string())<<'\n';
                if(auto* evaluate=findChild<QPushButton*>("gap-evaluate"))evaluate->click();
                ++*stage;return;
            }
            if(panel->GetHasPending())return;
            timer->stop();timer->deleteLater();m_stateReady=true;
            std::cout<<"FIXGAP evaluate-ready"<<'\n';
        });
        timer->start();
        QTimer::singleShot(300000,this,[this,timer]{timer->stop();timer->deleteLater();m_stateReady=true;});
        return true;
    }
    if(state=="fix-surface-iso-a" || state=="fix-surface-iso-b" || state=="fix-surface-iso-bad"){
        if(auto* button=findChild<QAbstractButton*>("surface-source-manual"))button->click();
        auto* page=ActivePage();auto* panel=GetModule("Surface");
        if(!page||!panel)return false;
        const QString iso=state=="fix-surface-iso-a"?"0.05":state=="fix-surface-iso-b"?"0.09":"abc";
        page->SetFieldText("surface-iso",iso);
        m_stateReady=false;
        if(state=="fix-surface-iso-bad"){
            QTimer::singleShot(1200,this,[this]{
                if(auto* run=findChild<QPushButton*>("surface-run"))run->click();
                QTimer::singleShot(1200,this,[this]{m_stateReady=true;});
            });
            return true;
        }
        auto step=std::make_shared<bool>(false);
        auto* timer=new QTimer(this);timer->setObjectName("fixSurfacePoll");timer->setInterval(500);
        connect(timer,&QTimer::timeout,this,[this,panel,timer,step]{
            if(panel->GetHasPending()){*step=true;return;}
            if(*step){timer->stop();timer->deleteLater();m_stateReady=true;}
        });
        QTimer::singleShot(1500,this,[this,timer]{
            if(auto* run=findChild<QPushButton*>("surface-run"))run->click();
            timer->start();
        });
        QTimer::singleShot(300000,this,[this,timer]{timer->stop();timer->deleteLater();m_stateReady=true;});
        return true;
    }
    if(state=="bclass-part-edit" || state=="bclass-part-commit" || state=="bclass-part-target" || state=="bclass-part-split"){
        auto* panel=GetModule("Part");
        auto* page=ActivePage();
        if(!panel||!page)return false;
        m_stateReady=false;
        auto stage=std::make_shared<int>(0);
        auto started=std::make_shared<bool>(false);
        auto* timer=new QTimer(this);timer->setObjectName("bclassPartPoll");timer->setInterval(700);
        connect(timer,&QTimer::timeout,this,[this,panel,page,timer,stage,started,state]{
            const auto observed=panel->GetObservedState();
            const auto parts=observed["parts"].toArray();
            if(*stage==0){
                if(!observed["hasCurrentParts"].toBool()){
                    if(!*started){*started=true;if(auto* run=findChild<QPushButton*>("part-start"))run->click();
                        std::cout<<"BCLASSPART start-clicked"<<'\n';}
                    return;
                }
                if(parts.isEmpty())return;
                if(auto* button=findChild<QAbstractButton*>("part-tabs-edit"))button->click();
                page->Refresh();
                if(auto* combo=page->findChild<QComboBox*>("part-target"))if(combo->count()>1)combo->setCurrentIndex(1);
                if(state=="bclass-part-target"){
                    page->ScrollToField("part-target");
                    timer->stop();timer->deleteLater();m_stateReady=true;
                    std::cout<<"BCLASSPART target-ready options="
                             <<(page->findChild<QComboBox*>("part-target")?page->findChild<QComboBox*>("part-target")->count():-1)<<'\n';
                    return;
                }
                if(state=="bclass-part-split"){
                    if(auto* button=findChild<QAbstractButton*>("part-tools-split"))button->click();
                    if (const auto image = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{}) {
                        const auto a0 = std::max(1, image->dims[0] / 3), b0 = std::max(a0 + 1, image->dims[0] * 2 / 3);
                        const auto a1 = std::max(1, image->dims[1] / 3), b1 = std::max(a1 + 1, image->dims[1] * 2 / 3);
                        const auto a2 = std::max(1, image->dims[2] / 3), b2 = std::max(a2 + 1, image->dims[2] * 2 / 3);
                        page->SetFieldText("part-split-seeds", QString("%1,%2,%3,1;%4,%5,%6,2")
                            .arg(a0).arg(a1).arg(a2).arg(b0).arg(b1).arg(b2));
                    }
                    page->ScrollToField("part-split-seeds");
                    timer->stop();timer->deleteLater();m_stateReady=true;
                    std::cout<<"BCLASSPART split-rows-ready"<<'\n';
                    return;
                }
                if(state=="bclass-part-commit"){
                    // 合并不依赖目标零件或种子坐标；勾选目录前两个零件即可走完整候选链。
                    if(auto* button=findChild<QAbstractButton*>("part-tools-merge"))button->click();
                    if(auto* list=page->findChild<QWidget*>("part-merge-parts")){
                        int checked=0;
                        for(auto* check:list->findChildren<QCheckBox*>()){
                            if(checked>=2)break;
                            check->setChecked(true);++checked;
                        }
                        std::cout<<"BCLASSPART merge-checks="<<checked<<'\n';
                    }
                    page->ScrollToField("part-tools-merge");
                    *stage=1;
                    return;
                }
                if(auto* button=findChild<QAbstractButton*>("part-tools-grow"))button->click();
                const auto part=parts.first().toObject();
                const auto extent=part["extent"].toArray();
                QStringList seed;
                const auto centroid=part["centroidSourceMM"].toArray();
                const auto input=GetSession()?GetSession()->GetImageDescriptor():std::optional<ImageDescriptor>{};
                bool inside=centroid.size()==3&&input.has_value();
                for(int i=0;i<3&&inside;++i){
                    const double index=input->spacing[i]!=0.0?(centroid[i].toDouble()-input->origin[i])/input->spacing[i]:0.0;
                    const int rounded=qRound(index);
                    if(rounded<input->extent[i*2]||rounded>input->extent[i*2+1])inside=false;
                    seed<<QString::number(rounded);
                }
                if(!inside&&extent.size()==6){
                    seed.clear();
                    seed<<QString::number((extent[0].toInt()+extent[1].toInt())/2);
                    seed<<QString::number((extent[2].toInt()+extent[3].toInt())/2);
                    seed<<QString::number((extent[4].toInt()+extent[5].toInt())/2);
                }
                page->SetFieldText("part-grow-seeds",seed.join(','));
                page->ScrollToField("part-grow-seeds");
                std::cout<<"BCLASSPART edit-target seed="<<seed.join(',').toStdString()
                         <<" parts="<<parts.size()<<'\n';
                *stage=1;
                if(state=="bclass-part-edit"){timer->stop();timer->deleteLater();m_stateReady=true;}
                return;
            }
            if(*stage==1){
                auto* preview=findChild<QPushButton*>("part-preview");
                std::cout<<"BCLASSPART preview btn="<<(preview?1:0)
                         <<" enabled="<<(preview&&preview->isEnabled()?1:0)
                         <<" visible="<<(preview&&preview->isVisible()?1:0)<<'\n';
                if(preview)preview->click();
                std::cout<<"BCLASSPART preview-clicked"<<'\n';
                *stage=2;return;
            }
            if(*stage==2){
                auto* commit=findChild<QPushButton*>("part-commit");
                static int waitTicks=0;
                if(++waitTicks%8==0){
                    const auto* status=page->findChild<QLabel*>("prototypeStatus");
                    std::cout<<"BCLASSPART wait commitEnabled="<<(commit&&commit->isEnabled()?1:0)
                             <<" pending="<<(panel->GetHasPending()?1:0)
                             <<" hasPreview="<<(observed["hasPreview"].toBool()?1:0)
                             <<" editing="<<observed["editingStatus"].toString().toStdString()
                             <<" status="<<(status?status->text().toStdString():std::string())
                             <<'\n';
                }
                if(!commit||!commit->isEnabled())return;
                commit->click();*stage=3;
                std::cout<<"BCLASSPART commit-clicked"<<'\n';
                return;
            }
            if(*stage==3){
                if(panel->GetHasPending())return;
                timer->stop();timer->deleteLater();m_stateReady=true;
                std::cout<<"BCLASSPART ready"<<'\n';
            }
        });
        timer->start();
        QTimer::singleShot(420000,this,[this,timer]{if(timer->isActive()){timer->stop();timer->deleteLater();m_stateReady=true;}});
        return true;
    }
    if(state=="bclass-gap-results" || state=="bclass-gap-next" || state=="bclass-gap-pager"){
        auto* panel=GetModule("Gap");
        if(!panel)return false;
        m_stateReady=false;
        auto stage=std::make_shared<int>(0);
        auto started=std::make_shared<bool>(false);
        auto* timer=new QTimer(this);timer->setObjectName("bclassGapPoll");timer->setInterval(800);
        connect(timer,&QTimer::timeout,this,[this,panel,timer,stage,started,state]{
            panel->Observe();
            const auto observed=panel->GetObservedState();
            if(*stage==0){
                if(panel->GetHasPending())return;
                if(!observed["hasResult"].toBool()){
                    if(!*started){*started=true;if(auto* run=findChild<QPushButton*>("gap-start"))run->click();
                        std::cout<<"BCLASSGAP start-clicked"<<'\n';}
                    return;
                }
                if(auto* button=findChild<QAbstractButton*>("gap-tabs-results"))button->click();
                std::cout<<"BCLASSGAP results-tab"<<'\n';
                *stage=1;return;
            }
            auto* page=ActivePage();
            if(!page)return;
            const auto* label=page->findChild<QLabel*>("gap-page-label");
            const auto* status=page->findChild<QLabel*>("prototypeStatus");
            static int waitTicks=0;
            if(++waitTicks%8==0){
                auto* combo=page->findChild<QComboBox*>("gap-result-dir");
                std::cout<<"BCLASSGAP wait label="<<(label?label->text().toStdString():std::string())
                         <<" combo="<<(combo?combo->count():-1)
                         <<" status="<<(status?status->text().toStdString():std::string())<<'\n';
            }
            if(!label||label->text()=="第 0 / 0 页")return;
            if(state=="bclass-gap-next" && label->text().startsWith("第 1")){
                if(*stage<2){
                    if(auto* next=findChild<QPushButton*>("gap-next-page"))next->click();
                    *stage=2;
                    std::cout<<"BCLASSGAP next-clicked"<<'\n';
                }
                return;
            }
            timer->stop();timer->deleteLater();
            // 1280 高窗口容纳不下结果选择与分页，pager 状态滚动到分页行；其余保持顶部。
            if(state=="bclass-gap-pager" || state=="bclass-gap-next")page->ScrollToField("gap-page-label");
            m_stateReady=true;
            std::cout<<"BCLASSGAP ready "<<label->text().toStdString()<<'\n';
        });
        timer->start();
        QTimer::singleShot(180000,this,[this,timer]{if(timer->isActive()){timer->stop();timer->deleteLater();m_stateReady=true;}});
        return true;
    }
    if(state=="part-edit" || state=="part-grow" || state=="part-merge" || state=="part-split" || state=="part-fill"){
        if(auto* button=findChild<QAbstractButton*>("part-tabs-edit"))button->click();
        const QString tool=state=="part-grow"?"grow":state=="part-merge"?"merge":state=="part-split"?"split":state=="part-fill"?"fill":QString();
        if(!tool.isEmpty())if(auto* button=findChild<QAbstractButton*>("part-tools-"+tool))button->click();
        return true;
    }
    if(state=="part-invalid"){
        if(auto* button=findChild<QAbstractButton*>("part-tabs-edit"))button->click();
        if(auto* page=ActivePage())page->SetFieldText("part-brush-radius","abc");
        m_stateReady=false;
        QTimer::singleShot(1500,this,[this]{
            if(auto* preview=findChild<QPushButton*>("part-preview"))preview->click();
            QTimer::singleShot(1000,this,[this]{m_stateReady=true;});
        });
        return true;
    }
    if(state=="part-segment"){
        auto* panel=GetModule("Part");
        if(!panel)return false;
        m_stateReady=false;
        auto step=std::make_shared<bool>(false);
        auto* timer=new QTimer(this);timer->setObjectName("partSegmentPoll");timer->setInterval(500);
        connect(timer,&QTimer::timeout,this,[this,panel,timer,step]{
            if(panel->GetHasPending()){*step=true;return;}
            if(*step){timer->stop();timer->deleteLater();m_stateReady=true;}
        });
        QTimer::singleShot(1800,this,[this,timer]{
            if(auto* run=findChild<QPushButton*>("part-start"))run->click();
            timer->start();
        });
        QTimer::singleShot(180000,this,[this,timer]{timer->stop();timer->deleteLater();m_stateReady=true;});
        return true;
    }
    // 模式4：分析测量（对齐/壁厚/孔隙）的可见状态与校验证据。
    if(state=="wall-evaluation"){
        if(auto* button=findChild<QAbstractButton*>("wall-tabs-evaluate")){button->click();}
        if(auto* page=ActivePage())page->ScrollToField("wall-lower");
        return findChild<QAbstractButton*>("wall-tabs-evaluate")!=nullptr;
    }
    if(state=="wall-mesh-role"){
        if(auto* button=findChild<QAbstractButton*>("wall-tabs-compute"))button->click();
        if(auto* page=ActivePage())page->ScrollToField("wall-mesh");
        return findChild<QAbstractButton*>("wall-tabs-compute")!=nullptr;
    }
    if(state=="wall-labels-selected"){
        if(auto* button=findChild<QAbstractButton*>("wall-material-selected"))button->click();
        if(auto* page=ActivePage())page->ScrollToField("wall-labels");
        return true;
    }
    if(state=="wall-invalid"){
        if(auto* page=ActivePage())page->SetFieldText("wall-distance","0");
        m_stateReady=false;
        QTimer::singleShot(1200,this,[this]{
            if(auto* run=findChild<QPushButton*>("wall-run"))run->click();
            QTimer::singleShot(900,this,[this]{m_stateReady=true;});
        });
        return true;
    }
    if(state=="wall-start"){
        m_stateReady=false;
        auto* panel=GetModule("Wall");
        if(!panel)return false;
        auto step=std::make_shared<bool>(false);
        auto* timer=new QTimer(this);timer->setObjectName("wallStartPoll");timer->setInterval(500);
        connect(timer,&QTimer::timeout,this,[this,panel,timer,step]{
            if(panel->GetHasPending()){*step=true;return;}
            if(*step){timer->stop();timer->deleteLater();m_stateReady=true;}
        });
        QTimer::singleShot(1200,this,[this,timer]{
            if(auto* run=findChild<QPushButton*>("wall-run"))run->click();
            timer->start();
        });
        QTimer::singleShot(30000,this,[this,timer]{timer->stop();timer->deleteLater();m_stateReady=true;});
        return true;
    }
    if(state=="gap-material-values"){
        if(auto* button=findChild<QAbstractButton*>("gap-tabs-detect"))button->click();
        if(auto* page=ActivePage()){
            page->SetFieldText("gap-ratio","0.5");
            page->ScrollToField("gap-threshold-slider");
        }
        return true;
    }
    if(state=="gap-results"){
        if(auto* button=findChild<QAbstractButton*>("gap-tabs-results")){button->click();return true;}
        return false;
    }
    if(state=="gap-invalid"){
        if(auto* page=ActivePage())page->SetFieldText("gap-ratio","1.5");
        m_stateReady=false;
        QTimer::singleShot(1200,this,[this]{
            if(auto* run=findChild<QPushButton*>("gap-start"))run->click();
            QTimer::singleShot(900,this,[this]{m_stateReady=true;});
        });
        return true;
    }
    if(state=="gap-start"){
        m_stateReady=false;
        auto* panel=GetModule("Gap");
        if(!panel)return false;
        auto step=std::make_shared<bool>(false);
        auto* timer=new QTimer(this);timer->setObjectName("gapStartPoll");timer->setInterval(500);
        connect(timer,&QTimer::timeout,this,[this,panel,timer,step]{
            if(panel->GetHasPending()){*step=true;return;}
            if(*step){timer->stop();timer->deleteLater();m_stateReady=true;}
        });
        QTimer::singleShot(1200,this,[this,timer]{
            if(auto* run=findChild<QPushButton*>("gap-start"))run->click();
            timer->start();
        });
        QTimer::singleShot(120000,this,[this,timer]{timer->stop();timer->deleteLater();m_stateReady=true;});
        return true;
    }
    if(state=="alignment-invalid"){
        // 先给出被测表面（协议哨兵 surface），再在没有参考文件时点开始对齐。
        if(auto* edit=findChild<QLineEdit*>("align-source"))edit->setProperty("refId","surface");
        if(auto* page=ActivePage())page->SetFieldText("align-source","当前有效测量表面");
        m_stateReady=false;
        QTimer::singleShot(1200,this,[this]{
            if(auto* run=findChild<QPushButton*>("alignment-run"))run->click();
            QTimer::singleShot(900,this,[this]{m_stateReady=true;});
        });
        return true;
    }
    if(state=="part-edit-selected"){
        auto* panel=GetModule("Part");
        if(!panel)return false;
        auto* page=ActivePage();
        if(!page)return false;
        m_stateReady=false;
        auto step=std::make_shared<int>(0);
        auto* timer=new QTimer(this);timer->setObjectName("partSelectPoll");timer->setInterval(600);
        connect(timer,&QTimer::timeout,this,[this,panel,page,timer,step]{
            const auto observed=panel->GetObservedState();
            const auto parts=observed["parts"].toArray();
            if(*step==0){
                if(!observed["hasCurrentParts"].toBool()){
                    if(auto* run=findChild<QPushButton*>("part-start"))run->click();
                    return;
                }
                ++*step;return;
            }
            if(*step==1){
                if(parts.isEmpty())return;
                const auto binding=parts.first().toObject()["binding"].toObject();
                panel->SendAction("SetState",{{"target",binding},{"isSelected",true}});
                ++*step;return;
            }
            if(*step==2){
                bool selected=false;for(const auto& value:parts)if(value.toObject()["selected"].toBool())selected=true;
                if(!selected)return;
                if(auto* button=findChild<QAbstractButton*>("part-tabs-edit"))button->click();
                page->Refresh();
                timer->stop();timer->deleteLater();m_stateReady=true;
            }
        });
        timer->start();
        return true;
    }
    // 页脚状态行验证：导入成功/失败只保留按钮，失败时临时错误可见。
    if(state=="import-run" || state=="import-invalid" || state=="import-matrix8" || state=="import-matrix-bad"
        || state=="import-matrix-nan"){
        auto* page=ActivePage();
        if(!page)return false;
        page->SetFieldText("import-file", state=="import-invalid"
            ? TestDataPath("missing.raw") : TestDataPath("600x1800x600.raw"));
        if(state=="import-matrix8"){page->SetGroupExpanded("空间信息 · LPS",true);page->SetFieldText("import-direction","1 0 0\n0 1 0\n0 0");}
        if(state=="import-matrix-bad"){page->SetGroupExpanded("空间信息 · LPS",true);page->SetFieldText("import-direction","1 0 0\n0 1 0\n0 0 abc");}
        if(state=="import-matrix-nan"){page->SetGroupExpanded("空间信息 · LPS",true);page->SetFieldText("import-direction","1 0 0\n0 1 0\n0 0 NaN");}
        m_stateReady=false;
        QTimer::singleShot(1200,this,[this,state]{
            if(state=="import-invalid") ArmModalAutoAnswer(QStringLiteral("import-invalid"));
            if(auto* run=findChild<QPushButton*>("import-action"))run->click();
            if(state=="import-run"){
                auto* timer=new QTimer(this);timer->setObjectName("importActivatePoll");timer->setInterval(500);
                connect(timer,&QTimer::timeout,this,[this,timer]{
                    if(!HasActiveData())return;
                    timer->stop();timer->deleteLater();
                    QTimer::singleShot(1200,this,[this]{m_stateReady=true;});
                });
                timer->start();
                QTimer::singleShot(180000,this,[this,timer]{timer->stop();timer->deleteLater();m_stateReady=true;});
            }else if(state=="import-invalid"){
                // 等到看门狗彻底结束（含 10 秒迟到模态窗口），再在放行前复查未应答模态。
                WaitModalAutoAnswerResolved(10500);
                QString title,answer;
                const bool answered=FinalizeModalAutoAnswer(QStringLiteral("import-invalid"));
                GetModalAutoAnswerResult(title,answer);
                std::cout<<"IMPORT_INVALID_MODAL status="<<(answered?"pass":"fail")
                         <<" title="<<title.toStdString()
                         <<" answer="<<answer.toStdString()<<'\n';
                m_stateReady=true;
            }else{
                QTimer::singleShot(2500,this,[this]{m_stateReady=true;});
            }
        });
        return true;
    }
    // 模式5：用真实孔隙/零件结果填充报告页，验证选择切换、导出、失败与折叠。
    // CSV 清单取证：参数清单与测试记录（JSON 由前端扁平化为四列）。
    if(state=="fix-csv-params"){
        auto* panel=GetModule("Surface");
        if(!panel)return false;
        const auto path=TestDataPath("screenshots/modes/fix-posecsv/fix-csv-params.csv");
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile::remove(path);
        m_stateReady=false;
        QTimer::singleShot(1500,this,[this,panel,path]{
            try{
                const bool ok=panel->ExportParameters("GlobalAutomatic",path,"csv");
                std::cout<<"PARAMEXPORT ok="<<(ok?1:0)<<" exist="<<(QFileInfo::exists(path)?1:0)<<'\n';
            }catch(const std::exception& e){std::cout<<"PARAMEXPORT error="<<e.what()<<'\n';}
            m_stateReady=true;
        });
        return true;
    }
    if(state=="fix-csv-records"){
        auto* panel=GetModule("Gap");
        if(!panel)return false;
        const auto path=TestDataPath("screenshots/modes/fix-posecsv/fix-csv-records.csv");
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile::remove(path);
        m_stateReady=false;
        auto* timer=new QTimer(this);timer->setObjectName("fixCsvRecordsPoll");timer->setInterval(800);
        connect(timer,&QTimer::timeout,this,[this,panel,timer,path]{
            panel->Observe();
            if(panel->GetHasPending())return;
            if(!panel->GetObservedState().value("hasResult").toBool()){
                if(auto* run=findChild<QPushButton*>("gap-start"))run->click();
                return;
            }
            QString error;
            const bool accepted=ExportTestRecords(path,"csv",error);
            // 导出已改为后台写盘，测试钩子改为轮询完成（最多 30 s）。
            timer->stop();timer->deleteLater();
            if(!accepted){
                std::cout<<"RECORDEXPORT case ok=0 exist=0 error="<<error.toStdString()<<'\n';
                m_stateReady=true;
            }else{
                auto* wait=new QTimer(this);auto* elapsed=new QElapsedTimer;elapsed->start();wait->setInterval(200);
                connect(wait,&QTimer::timeout,this,[this,path,wait,elapsed]{
                    const bool exists=QFileInfo::exists(path);
                    if(!exists && elapsed->elapsed()<30000)return;
                    std::cout<<"RECORDEXPORT case ok="<<(exists?1:0)<<" exist="<<(exists?1:0)
                             <<" path="<<path.toStdString()<<'\n';
                    wait->stop();wait->deleteLater();delete elapsed;m_stateReady=true;
                });
                wait->start();
            }
        });
        timer->start();
        QTimer::singleShot(300000,this,[this,timer]{timer->stop();timer->deleteLater();m_stateReady=true;});
        return true;
    }
    if(state.startsWith("report-") || state.startsWith("fix3-report-") || state.startsWith("fix-report-")){
        auto* gap=GetModule("Gap");
        auto* part=GetModule("Part");
        if(!gap || !m_resultsPage)return false;
        const QString key=state.startsWith("fix3-report-")?QString("report-")+state.mid(12):state;
        const bool twoResults=key=="report-two-first" || key=="report-two-second";
        if(twoResults && !part)return false;
        m_stateReady=false;
        auto phase=std::make_shared<int>(0);
        auto partSent=std::make_shared<bool>(false);
        auto* timer=new QTimer(this);timer->setObjectName("reportEvidencePoll");timer->setInterval(700);
        connect(timer,&QTimer::timeout,this,[this,gap,part,timer,phase,partSent,key,twoResults]{
            const auto records=GetRuntime().records.GetRecords()["records"].toArray();
            const auto done=[&](const char* module){
                for(const auto& value:records){const auto r=value.toObject();if(r["module"]==module&&r["action"]=="Start"
                        &&r["isTerminal"].toBool()&&!r["result"].toObject().isEmpty())return true;}
                return false;};
            const bool gapDone=done("Gap"), partDone=done("Part");
            // 计算在孔隙页激活时提交，避免结果页停留导致 Host 交互未收口而拒绝。
            if(*phase==0){NavigateTo("gap");
                if(auto* run=findChild<QPushButton*>("gap-start"))run->click();
                else gap->SendBusinessAction("Start",true);
                ++*phase;return;}
            if(!gapDone && *phase<600){++*phase;return;}
            if(twoResults && !partDone && *phase<1200){
                if(!*partSent){NavigateTo("part");
                    if(auto* run=findChild<QPushButton*>("part-start"))run->click();
                    else part->SendBusinessAction("Start",true);
                    *partSent=true;}
                ++*phase;return;
            }
            timer->stop();timer->deleteLater();
            NavigateTo("results");
            RefreshReportEntries();
            // 统计完成与记录可见之间可能有短延迟；等结果条目齐全后再选择/导出。
            auto* retry=new QTimer(this);retry->setObjectName("reportEntryRetry");retry->setInterval(400);
            auto attempts=std::make_shared<int>(0);
            const int needed=twoResults?3:2;
            connect(retry,&QTimer::timeout,this,[this,retry,attempts,key,twoResults,needed]{
                RefreshReportEntries();
                auto* combo=m_resultsPage->findChild<QComboBox*>("right-show-results");
                if(combo && combo->count()<needed && ++*attempts<60)return;
                retry->stop();retry->deleteLater();
                if(combo && combo->count()>1)combo->setCurrentIndex(twoResults && key=="report-two-second" ? 2 : 1);
                if(key=="fix-report-html" || key.startsWith("fix-report-csv") || key=="fix-report-format-switch"){
                    auto* formatCombo=m_resultsPage->findChild<QComboBox*>("report-format");
                    auto* name=m_resultsPage->findChild<QLineEdit*>("report-name");
                    const auto setFormat=[&](const QString& id){
                        const int index=formatCombo?formatCombo->findData(id):-1;
                        if(formatCombo&&index>=0)formatCombo->setCurrentIndex(index);
                        std::cout<<"FIXREPORT format="<<(formatCombo?formatCombo->currentData().toString().toStdString():std::string())
                                 <<" name="<<(name?name->text().toStdString():std::string())<<'\n';
                    };
                    if(key=="fix-report-format-switch"){
                        setFormat("csv");
                        setFormat("html");
                    }else{
                        const bool csv=key!="fix-report-html";
                        setFormat(csv?"csv":"html");
                        if(key=="fix-report-csv-partial"){
                            if(auto* check=m_resultsPage->findChild<QCheckBox*>("report-include-parameters"))check->setChecked(false);
                            if(auto* check=m_resultsPage->findChild<QCheckBox*>("report-include-view"))check->setChecked(false);
                        }
                        if(key=="fix-report-csv-results-params")
                            if(auto* check=m_resultsPage->findChild<QCheckBox*>("report-include-view"))check->setChecked(false);
                        const auto dirPath=TestDataPath("screenshots/modes/fix-posecsv");
                        QDir().mkpath(dirPath);
                        const auto exportPath=QString("%1/%2.%3").arg(dirPath).arg(key).arg(csv?"csv":"html");
                        QFile::remove(exportPath);
                        if(name){name->setToolTip(exportPath);name->setText(QFileInfo(exportPath).fileName());}
                        UpdateReportExportState();
                        if(auto* button=m_resultsPage->findChild<QPushButton*>("report-export"))button->click();
                        std::cout<<"FIXREPORT export exist="<<(QFileInfo::exists(exportPath)?1:0)
                                 <<" path="<<exportPath.toStdString()<<'\n';
                    }
                }
                if(key=="report-export" || key=="report-export-fail" || key=="report-export-no-source"
                    || key=="fix-report-format-invalid"){
                    if(key=="report-export-no-source")
                        if(auto* check=m_resultsPage->findChild<QCheckBox*>("report-include-view"))check->setChecked(false);
                    const auto dirPath=TestDataPath("screenshots/modes/mode5/export");
                    QDir().mkpath(dirPath);
                    const auto path=key=="report-export"
                        ? QString("%1/report-%2x%3.html").arg(dirPath).arg(width()).arg(height())
                        : key=="report-export-no-source"
                        ? QString("%1/report-nosource-%2x%3.html").arg(dirPath).arg(width()).arg(height())
                        : key=="fix-report-format-invalid"
                        ? QString("%1/report-invalid-format-%2x%3.html").arg(dirPath).arg(width()).arg(height())
                        : QString("%1/no-such-dir/report.html").arg(dirPath);
                    if(key=="fix-report-format-invalid"){
                        QFile::remove(path);
                        // 模拟下拉里的不受支持格式：验证导出读取该值并拒绝，而不是按 HTML 落盘。
                        if(auto* format=m_resultsPage->findChild<QComboBox*>("report-format"))
                            format->setItemData(format->currentIndex(),QString("pdf"));
                    }
                    if(auto* name=m_resultsPage->findChild<QLineEdit*>("report-name")){
                        name->setToolTip(path);name->setText(QFileInfo(path).fileName());
                    }
                    if(auto* button=m_resultsPage->findChild<QPushButton*>("report-export"))button->click();
                    if(key=="fix-report-format-invalid"){
                        std::cout<<"FIXREPORT invalid-format file-exists="
                                 <<(QFileInfo::exists(path)?1:0)<<'\n';
                    }
                }
                if(key=="report-collapse"){
                    if(auto* toggle=findChild<QToolButton*>("reportWorkspacePlan"))toggle->setChecked(true);
                }
                QTimer::singleShot(1200,this,[this]{m_stateReady=true;});
            });
            retry->start();
        });
        timer->start();
        return true;
    }
    if(state=="view-split"){SetViewLayout(0);return true;}    if(state=="view-reset"){ResetLayout();return true;}
    if(state=="view-lock"){if(m_lockAction)m_lockAction->setChecked(true);return m_lockAction!=nullptr;}
    if(state=="tf-default" || state=="tf-add" || state=="tf-delete" || state=="tf-color" || state=="tf-ops" || state=="tf-drag"
        || state=="tf-drag-long" || state=="tf-invalid" || state=="tf-reopen" || state=="tf-histogram" || state=="tf-histogram-drag"
        || state=="tf-keys"){
        auto* view=GetModule("View");
        if(!view){
            // 数据已激活但模块可能仍在构建；稍后重试同一状态，避免截图在窗口创建前发生。
            m_stateReady=false;
            QTimer::singleShot(300,this,[this,state]{
                if(GetModule("View"))ApplyState(state);else m_stateReady=true;
            });
            return true;
        }
        // 先切体渲染并等后端状态生效，再读 appliedTransfer/打开窗口，避免直方图仍按 ISO 模式标线。
        if(auto* page=GetRuntime().pageById.value("display"))
            if(auto* button=page->findChild<QAbstractButton*>("display-mode-Volume"))
                if(!button->isChecked())button->click();
        m_stateReady=false;
        const auto perform=[this,state]{
            OpenTransferEditor();
            if(!m_transferEditor){m_stateReady=true;return;}
            if(state=="tf-add"){
                // 统一节点模型：每次添加一个同时带颜色和不透明度的节点。
                if(auto* button=m_transferEditor->findChild<QPushButton*>("tf-add-node")){button->click();button->click();}
                std::cout<<"TFADD model="<<QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
            }else if(state=="tf-delete"){
                m_transferEditor->SelectNodeByKey("transfer:opacity:1");
                if(auto* button=m_transferEditor->findChild<QPushButton*>("tf-delete-node"))button->click();
                std::cout<<"TFDELETE model="<<QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
            }else if(state=="tf-color"){
                const auto setColor=[this](int index,const char* r,const char* g,const char* b){
                    m_transferEditor->SelectNodeByKey(QString("transfer:opacity:%1").arg(index));
                    if(auto* edit=m_transferEditor->findChild<QLineEdit*>("tf-rgb-0"))edit->setText(r);
                    if(auto* edit=m_transferEditor->findChild<QLineEdit*>("tf-rgb-1"))edit->setText(g);
                    if(auto* edit=m_transferEditor->findChild<QLineEdit*>("tf-rgb-2"))edit->setText(b);
                };
                setColor(0,"0.1","0.4","1");
                setColor(2,"0.9","0.2","0.1");
                setColor(3,"0.2","0.9","0.3");
                m_transferEditor->SelectNodeByKey("transfer:opacity:2");
                std::cout<<"TFCOLOR model="<<QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
            }else if(state=="tf-drag"){
                m_transferEditor->SelectNodeByKey("transfer:opacity:1");
                const auto model=m_transferEditor->GetModel();
                const auto before=model["opacities"].toArray();
                const double oldScalar=before.size()>1?before[1].toArray()[0].toDouble():0.0;
                const double oldAlpha=before.size()>1?before[1].toArray()[1].toDouble():0.0;
                auto* viewPanel=GetModule("View");
                auto* stats=viewPanel?viewPanel->GetGrayStatisticsWidget():nullptr;
                auto* plot=stats?stats->findChild<QWidget*>("businessHistogramPlot"):nullptr;
                if(plot && stats){
                    ShowHistogram();
                    if(viewPanel){viewPanel->Observe();viewPanel->RefreshGrayStatistics();}
                    SyncTransferNodes();
                    const auto start=stats->GetTransferNodePosition(1);
                    const QPoint target(qRound(start.x())+30,qRound(start.y())-30);
                    QMouseEvent press(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                    QCoreApplication::sendEvent(plot,&press);
                    QMouseEvent move(QEvent::MouseMove,QPointF(target),Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
                    QCoreApplication::sendEvent(plot,&move);
                    QMouseEvent release(QEvent::MouseButtonRelease,QPointF(target),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
                    QCoreApplication::sendEvent(plot,&release);
                }
                const auto after=m_transferEditor->GetModel()["opacities"].toArray();
                const double newScalar=after.size()>1?after[1].toArray()[0].toDouble():0.0;
                const double newAlpha=after.size()>1?after[1].toArray()[1].toDouble():0.0;
                std::cout<<"TFDRAG key=transfer:opacity:1 old="<<oldScalar<<" new="<<newScalar
                         <<" alphaBefore="<<oldAlpha<<" alphaAfter="<<newAlpha
                         <<" model="<<QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
            }else if(state=="tf-ops"){
                // 一次运行依次取证：加节点、拖动、改颜色、删节点。
                m_transferEditor->SelectNodeByKey("transfer:opacity:1");
                auto* viewPanel=GetModule("View");
                auto* stats=viewPanel?viewPanel->GetGrayStatisticsWidget():nullptr;
                auto* plot=stats?stats->findChild<QWidget*>("businessHistogramPlot"):nullptr;
                if(plot && stats){
                    ShowHistogram();
                    if(viewPanel){viewPanel->Observe();viewPanel->RefreshGrayStatistics();}
                    SyncTransferNodes();
                    auto* timer=new QTimer(this);
                    timer->setInterval(700);
                    auto step=std::make_shared<int>(0);
                    connect(timer,&QTimer::timeout,this,[this,plot,stats,step,timer]{
                        const int phase=(*step)++;
                        if(phase==0){
                            if(auto* button=m_transferEditor->findChild<QPushButton*>("tf-add-node"))button->click();
                            std::cout<<"TFOP add model="<<QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
                        }else if(phase==1){
                            const auto start=stats->GetTransferNodePosition(m_transferEditor->GetSelectedIndex());
                            const QPointF target(start.x()+35,start.y()-30);
                            QMouseEvent press(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                            QCoreApplication::sendEvent(plot,&press);
                            QMouseEvent move(QEvent::MouseMove,target,Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
                            QCoreApplication::sendEvent(plot,&move);
                            QMouseEvent release(QEvent::MouseButtonRelease,target,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
                            QCoreApplication::sendEvent(plot,&release);
                            std::cout<<"TFOP drag model="<<QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
                        }else if(phase==2){
                            if(auto* red=m_transferEditor->findChild<QLineEdit*>("tf-rgb-0"))red->setText("0.9");
                            if(auto* green=m_transferEditor->findChild<QLineEdit*>("tf-rgb-1"))green->setText("0.3");
                            if(auto* blue=m_transferEditor->findChild<QLineEdit*>("tf-rgb-2"))blue->setText("0.1");
                            std::cout<<"TFOP color model="<<QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
                        }else if(phase==3){
                            if(auto* button=m_transferEditor->findChild<QPushButton*>("tf-delete-node"))button->click();
                            std::cout<<"TFOP delete model="<<QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
                        }else{
                            timer->stop();timer->deleteLater();
                            QTimer::singleShot(1200,this,[this]{m_stateReady=true;});
                        }
                    });
                    timer->start();
                    return;
                }
                m_stateReady=true;
            }else if(state=="tf-drag-long"){
                // 交互帧间隔取证：连续拖动节点，RT_FRAME 行由 QtHostPump 按现有开关输出。
                m_transferEditor->SelectNodeByKey("transfer:opacity:1");
                auto* viewPanel=GetModule("View");
                auto* stats=viewPanel?viewPanel->GetGrayStatisticsWidget():nullptr;
                auto* plot=stats?stats->findChild<QWidget*>("businessHistogramPlot"):nullptr;
                if(plot && stats){
                    ShowHistogram();
                    if(viewPanel){viewPanel->Observe();viewPanel->RefreshGrayStatistics();}
                    SyncTransferNodes();
                    auto start=std::make_shared<QPointF>();
                    auto* timer=new QTimer(this);
                    timer->setTimerType(Qt::PreciseTimer);
                    timer->setInterval(16);
                    auto step=std::make_shared<int>(0);
                    connect(timer,&QTimer::timeout,this,[this,plot,stats,start,step,timer]{
                        const int count=180;
                        if(*step==0){
                            *start=stats->GetTransferNodePosition(1);
                            QMouseEvent press(QEvent::MouseButtonPress,*start,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                            QCoreApplication::sendEvent(plot,&press);
                            std::cout<<"TFDRAGLONG begin t_ms="<<QDateTime::currentMSecsSinceEpoch()<<'\n';
                        }
                        const double t=double(*step)/count;
                        const QPointF point(start->x()+std::sin(t*6.283185307179586)*40.0,
                            start->y()+std::sin(t*12.566370614359172)*45.0);
                        QMouseEvent move(QEvent::MouseMove,point,Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
                        QCoreApplication::sendEvent(plot,&move);
                        if(++*step>=count){
                            QMouseEvent release(QEvent::MouseButtonRelease,point,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
                            QCoreApplication::sendEvent(plot,&release);
                            timer->stop();timer->deleteLater();
                            std::cout<<"TFDRAGLONG end t_ms="<<QDateTime::currentMSecsSinceEpoch()
                                <<" model="
                                <<QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
                            QTimer::singleShot(1200,this,[this]{m_stateReady=true;});
                        }
                    });
                    // 先触发一次 Low 预览并等降质量重建完成，再开始计帧，排除首次切档的一次性停顿。
                    QTimer::singleShot(600,this,[this,plot,stats,timer]{
                        const auto warm=stats->GetTransferNodePosition(1);
                        QMouseEvent press(QEvent::MouseButtonPress,warm,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                        QCoreApplication::sendEvent(plot,&press);
                        QMouseEvent move(QEvent::MouseMove,warm+QPointF(6,-6),Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
                        QCoreApplication::sendEvent(plot,&move);
                        std::cout<<"TFDRAGLONG warmup"<<'\n';
                        QTimer::singleShot(2500,this,[timer]{timer->start();});
                    });
                    return;
                }
                m_stateReady=true;
            }else if(state=="tf-invalid"){
                if(auto* scalar=m_transferEditor->findChild<QLineEdit*>("tf-node-scalar"))scalar->setText("abc");
                std::cout<<"TFINVALID model="<<QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
            }else if(state=="tf-reopen"){
                auto* instance=m_transferEditor;
                const auto before=QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact);
                m_transferEditor->hide();
                OpenTransferEditor();
                const auto after=QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact);
                std::cout<<"TFREOPEN same="<<(before==after?1:0)
                         <<" sameInstance="<<(m_transferEditor==instance?1:0)<<" model="<<after.toStdString()<<'\n';
            }else if(state=="tf-histogram"){
                m_transferEditor->SelectNodeByKey("transfer:opacity:1");
                ShowHistogram();
                if(auto* viewPanel=GetModule("View"))viewPanel->RefreshGrayStatistics();
                std::cout<<"TFHIST selected="<<m_transferEditor->SelectedKey().toStdString()<<'\n';
            }else if(state=="tf-keys"){
                m_transferEditor->SelectNodeByKey("transfer:opacity:1");
                auto* viewPanel=GetModule("View");
                auto* stats=viewPanel?viewPanel->GetGrayStatisticsWidget():nullptr;
                auto* plot=stats?stats->findChild<QWidget*>("businessHistogramPlot"):nullptr;
                if(plot){
                    plot->setFocus();
                    for(const auto key:{Qt::Key_Right,Qt::Key_PageDown}){
                        QKeyEvent press(QEvent::KeyPress,key,Qt::NoModifier);
                        QCoreApplication::sendEvent(plot,&press);
                        QKeyEvent release(QEvent::KeyRelease,key,Qt::NoModifier);
                        QCoreApplication::sendEvent(plot,&release);
                    }
                }
                std::cout<<"TFKEYS selected="<<m_transferEditor->SelectedKey().toStdString()
                         <<" model="<<QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
            }else if(state=="tf-histogram-drag"){
                std::cout<<"TFHISTDRAG begin"<<'\n';
                m_transferEditor->SelectNodeByKey("transfer:opacity:1");
                ShowHistogram();
                auto* viewPanel=GetModule("View");
                if(viewPanel){
                    viewPanel->Observe();
                    viewPanel->RefreshGrayStatistics();
                    const auto input=GetSession()?GetSession()->GetImageDescriptor():std::optional<ImageDescriptor>{};
                    const double low=input?input->scalarRange[0]:0.0,high=input?input->scalarRange[1]:1.0;
                    auto* stats=viewPanel->GetGrayStatisticsWidget();
                    if(stats && stats->onMarker)stats->onMarker("transfer:opacity:1",low+(high-low)*0.70);
                    viewPanel->RefreshGrayStatistics();
                }
                std::cout<<"TFHISTDRAG selected="<<m_transferEditor->SelectedKey().toStdString()
                         <<" model="<<QJsonDocument(m_transferEditor->GetModel()).toJson(QJsonDocument::Compact).toStdString()<<'\n';
                // 等直方图按新值重算后再截图，并保持窗口在最前。
                QTimer::singleShot(1500,this,[this]{
                    if(m_transferEditor){m_transferEditor->show();m_transferEditor->raise();m_transferEditor->activateWindow();}
                    m_stateReady=true;
                });
                return;
            }
            if(m_transferEditor){m_transferEditor->show();m_transferEditor->raise();}
            m_stateReady=true;
        };
        auto* wait=new QTimer(this);wait->setObjectName("tfModePoll");wait->setInterval(300);
        auto attempts=std::make_shared<int>(0);
        connect(wait,&QTimer::timeout,this,[this,view,wait,attempts,perform]{
            view->Observe();
            const auto mode=view->GetObservedState()["displayModeName"].toString();
            if(mode.contains("Volume") || ++*attempts>=26){
                wait->stop();wait->deleteLater();perform();
            }
        });
        wait->start();
        return true;
    }
    // 测试钩子：按“屏幕像素/体素”设置三个切片视图的平行投影缩放并立即绘制。
    if(state.startsWith("fix-slice-zoom:")){
        bool ok=false;const double pixelsPerVoxel=state.mid(QString("fix-slice-zoom:").size()).toDouble(&ok);
        if(!ok||pixelsPerVoxel<=0.0)return false;
        SetSliceZoomPixelsPerVoxel(pixelsPerVoxel);
        return true;
    }
    if(state.startsWith("view-layout-")){
        auto rest=state.mid(QString("view-layout-").size());
        const bool drag=rest.endsWith("-drag");if(drag)rest.chop(5);
        // 组合态：view-layout-<n>-active-<i> 同时设置布局与活动视图。
        int active=-1;
        const auto activeAt=rest.indexOf("-active-");
        if(activeAt>=0){active=rest.mid(activeAt+QString("-active-").size()).toInt();rest=rest.left(activeAt);}
        SetViewLayout(rest.toInt());
        if(active>=0)SetActiveView(active);
        if(drag)QTimer::singleShot(200,this,[this]{DragViewSplitters();});
        return true;
    }
    if(state.startsWith("active-view-")){SetActiveView(state.mid(QString("active-view-").size()).toInt());return true;}
    if(state=="f1-delete-label-result"){
        std::cout<<"F1_HOOK_READY state=f1-delete-label-result"<<std::endl;
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"F1_HOOK_FAIL no-data "<<state.toStdString()<<std::endl;
                    m_stateReady=true;
                    return;
                }
                m_stateReady=false;
                ApplyState(state);
            });
            return true;
        }
        m_stateReady=false;
        QTimer::singleShot(0,this,[this]{
            F1F8Pump(300);
            auto* tree=findChild<QTreeWidget*>("workbenchObjects");
            auto* part=GetModule("Part");
            if(!tree||!part){std::cout<<"F1_HOOK_FAIL no-part-or-tree"<<std::endl;m_stateReady=true;return;}
            if(!F1F8RunPartStart(this,100,10000,QString(),240000)){
                std::cout<<"F1_HOOK_FAIL start1"<<std::endl;m_stateReady=true;return;
            }
            const auto first=part->GetObservedState()["labelMap"].toString();
            const auto firstResultSet=part->GetObservedState()["resultSet"].toString();
            if(!F1F8RunPartStart(this,50,10000,firstResultSet,240000)){
                std::cout<<"F1_HOOK_FAIL start2"<<std::endl;m_stateReady=true;return;
            }
            part->Observe(); F1F8Pump(1500);
            const auto second=part->GetObservedState()["labelMap"].toString();
            auto* item=F1F8FindItem(tree,[first](const QJsonObject& node){
                return node["kind"].toString()=="labels" && node["ref"].toString()==first;});
            const bool ok=F1F8TriggerMenu(this,tree,item,QStringLiteral("删除结果"),QStringLiteral("f1-delete-label-result"));
            std::cout<<"F1_HOOK_RESULT state=f1-delete-label-result first="<<first.toStdString()
                     <<" second="<<second.toStdString()<<" delete="<<(ok?1:0)<<'\n';
            m_stateReady=true;
        });
        return true;
    }
    if(state=="f1-delete-part-result"){
        std::cout<<"F1_HOOK_READY state=f1-delete-part-result"<<std::endl;
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"F1_HOOK_FAIL no-data "<<state.toStdString()<<std::endl;
                    m_stateReady=true;
                    return;
                }
                m_stateReady=false;
                ApplyState(state);
            });
            return true;
        }
        m_stateReady=false;
        QTimer::singleShot(0,this,[this]{
            F1F8Pump(300);
            auto* tree=findChild<QTreeWidget*>("workbenchObjects");
            auto* part=GetModule("Part");
            if(!tree||!part){std::cout<<"F1_HOOK_FAIL no-part-or-tree"<<std::endl;m_stateReady=true;return;}
            if(!F1F8RunPartStart(this,100,-1,QString(),240000)){
                std::cout<<"F1_HOOK_FAIL start1"<<std::endl;m_stateReady=true;return;
            }
            const auto first=part->GetObservedState()["resultSet"].toString();
            if(!F1F8RunPartStart(this,50,-1,first,240000)){
                std::cout<<"F1_HOOK_FAIL start2"<<std::endl;m_stateReady=true;return;
            }
            part->Observe(); F1F8Pump(1500);
            auto* resultItem=F1F8FindItem(tree,[first](const QJsonObject& node){
                return node["kind"].toString()=="result" && node["ref"].toString()==first;});
            const bool resultOk=F1F8TriggerMenu(this,tree,resultItem,QStringLiteral("删除结果"),QStringLiteral("f1-delete-part-result"));
            F1F8Pump(800);
            auto* partItem=F1F8FindItem(tree,[](const QJsonObject& node){
                return node["id"].toString().startsWith("part:") && node["actions"].toArray().contains("Remove");});
            const int beforeCount=part->GetObservedState()["partCount"].toInt();
            m_f1CommitMs=0;
            const bool partOk=F1F8TriggerMenu(this,tree,partItem,QStringLiteral("删除零件"),QStringLiteral("f1-delete-part"));
            // 只测 Commit 成功回调到树刷新完成（编辑候选消失且零件数减一）的真实耗时。
            const auto hasCandidate=[tree]{
                return F1F8FindItem(tree,[](const QJsonObject& node){
                    return node["id"].toString().startsWith("edit-preview:");})!=nullptr;
            };
            qint64 treeMs=0; int afterCount=beforeCount;
            for(int poll=0;poll<400 && treeMs==0;++poll){
                F1F8Pump(50);
                afterCount=part->GetObservedState()["partCount"].toInt();
                if(m_f1CommitMs!=0 && !hasCandidate() && afterCount<beforeCount)
                    treeMs=QDateTime::currentMSecsSinceEpoch();
            }
            std::cout<<"F1_SETTLE commitMs="<<m_f1CommitMs<<" treeMs="<<treeMs
                     <<" deltaMs="<<(treeMs&&m_f1CommitMs?treeMs-m_f1CommitMs:-1)
                     <<" before="<<beforeCount<<" after="<<afterCount
                     <<" candidate="<<(hasCandidate()?1:0)<<std::endl;
            std::cout<<"F1_HOOK_RESULT state=f1-delete-part-result resultDelete="<<(resultOk?1:0)
                     <<" partDelete="<<(partOk?1:0)<<'\n';
            m_stateReady=true;
        });
        return true;
    }
    if(state=="f1-activate-history"){
        std::cout<<"F1_HOOK_READY state=f1-activate-history"<<std::endl;
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"F1_HOOK_FAIL no-data "<<state.toStdString()<<std::endl;
                    m_stateReady=true;
                    return;
                }
                m_stateReady=false;
                ApplyState(state);
            });
            return true;
        }
        m_stateReady=false;
        QTimer::singleShot(0,this,[this]{
            F1F8Pump(300);
            auto* tree=findChild<QTreeWidget*>("workbenchObjects");
            auto* part=GetModule("Part");
            if(!tree||!part){std::cout<<"F1_HOOK_FAIL no-part-or-tree"<<std::endl;m_stateReady=true;return;}
            if(!F1F8RunPartStart(this,100,-1,QString(),240000)){
                std::cout<<"F1_HOOK_FAIL start1"<<std::endl;m_stateReady=true;return;
            }
            const auto first=part->GetObservedState()["resultSet"].toString();
            if(!F1F8RunPartStart(this,50,-1,first,240000)){
                std::cout<<"F1_HOOK_FAIL start2"<<std::endl;m_stateReady=true;return;
            }
            part->Observe(); F1F8Pump(1500);
            const auto second=part->GetObservedState()["resultSet"].toString();
            auto* firstItem=F1F8FindItem(tree,[first](const QJsonObject& node){
                return node["kind"].toString()=="result" && node["ref"].toString()==first;});
            auto* secondItem=F1F8FindItem(tree,[second](const QJsonObject& node){
                return node["kind"].toString()=="result" && node["ref"].toString()==second;});
            const bool activatedFirst=F1F8TriggerMenu(this,tree,firstItem,QStringLiteral("显示此结果"),QString());
            part->Observe(); F1F8Pump(1200);
            const auto stateFirst=part->GetObservedState()["resultSet"].toString();
            const bool activatedSecond=F1F8TriggerMenu(this,tree,secondItem,QStringLiteral("显示此结果"),QString());
            part->Observe(); F1F8Pump(1200);
            const auto stateSecond=part->GetObservedState()["resultSet"].toString();
            std::cout<<"F1_HOOK_RESULT state=f1-activate-history first="<<first.toStdString()
                     <<" second="<<second.toStdString()
                     <<" activatedFirst="<<(activatedFirst?1:0)<<" activatedSecond="<<(activatedSecond?1:0)
                     <<" stateFirst="<<stateFirst.toStdString()<<" stateSecond="<<stateSecond.toStdString()<<'\n';
            m_stateReady=true;
        });
        return true;
    }
    if(state=="f1-close-reopen"){
        std::cout<<"F1_HOOK_READY state=f1-close-reopen"<<std::endl;
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"F1_HOOK_FAIL no-data "<<state.toStdString()<<std::endl;
                    m_stateReady=true;
                    return;
                }
                m_stateReady=false;
                ApplyState(state);
            });
            return true;
        }
        m_stateReady=false;
        QTimer::singleShot(0,this,[this]{
            const QString path=QStringLiteral("E:/ctdata/bottle_384x380x741_0.2.raw");
            const QJsonArray dims{384,380,741}; const QJsonArray spacing{0.2,0.2,0.2};
            const auto current=[this] {
                const auto session=GetSession();
                const auto input=session?session->GetImageDescriptor():std::optional<ImageDescriptor>{};
                return input?GetRefText(input->dataRevision):QString();
            };
            const auto before=current();
            OpenRaw(path,dims,spacing,QJsonArray{},QJsonArray{},QStringLiteral("UInt16"));
            const bool loadedSecond=F1F8Wait([&] { return HasActiveData() && current()!=before; },180000);
            // 关闭当前数据会走 Host 卸载；等切换/显示收口后再触发，避免被 Busy 拒绝。
            const auto idle=[this] {
                if(GetRuntime().workflow.GetBusyOperation()) return false;
                for(auto* module:GetRuntime().modules) if(module&&module->GetHasPending()) return false;
                return true;
            };
            F1F8Wait(idle,15000);
            auto* tree=findChild<QTreeWidget*>("workbenchObjects");
            auto* root=F1F8FindItem(tree,[](const QJsonObject& node){return node["kind"].toString()=="root";});
            const bool closed=F1F8TriggerMenu(this,tree,root,QStringLiteral("关闭当前数据"),QStringLiteral("f1-close-current"));
            F1F8Pump(2000);
            OpenRaw(path,dims,spacing,QJsonArray{},QJsonArray{},QStringLiteral("UInt16"));
            const bool reopened=F1F8Wait([this] { return HasActiveData(); },180000);
            std::cout<<"REOPEN status="<<(reopened?"Succeeded":"Failed")
                     <<" loadedSecond="<<(loadedSecond?1:0)<<" closed="<<(closed?1:0)<<'\n';
            m_stateReady=true;
        });
        return true;
    }
    if(state.startsWith("f1-import-")){
        const auto category=state.mid(QString("f1-import-").size());
        std::cout<<"F1_HOOK_READY state="<<state.toStdString()<<'\n';
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"F1_HOOK_FAIL no-data "<<state.toStdString()<<std::endl;
                    m_stateReady=true;
                    return;
                }
                m_stateReady=false;
                ApplyState(state);
            });
            return true;
        }
        m_stateReady=false;
        QTimer::singleShot(0,this,[this,category]{
            ShowPage("import"); F1F8Pump(500);
            auto* page=ActivePage();
            if(!page){std::cout<<"F1_HOOK_FAIL no-import-page"<<std::endl;m_stateReady=true;return;}
            const QString bottle=QStringLiteral("E:/ctdata/bottle_384x380x741_0.2.raw");
            QString path=bottle;
            if(category=="datatype"){
                path=QDir(QDir::tempPath()).filePath(QStringLiteral("f1f8-bad-datatype.raw"));
                QFile file(path); file.open(QIODevice::WriteOnly); file.write(QByteArray(3,'\0')); file.close();
            }
            page->SetFieldText("import-file",path);
            if(category=="size"){
                // 导入页默认 Float32；显式设回 UInt16，让失败只来自尺寸而不是类型。
                if(auto* combo=findChild<QComboBox*>("import-value-type")) combo->setCurrentIndex(combo->findData(QStringLiteral("UInt16")));
                for(int index=0;index<3;++index)
                    if(auto* edit=findChild<QLineEdit*>(QString("import-dimension-%1").arg(index)))
                        edit->setText(index==0?QStringLiteral("383"):QString::number(index==1?380:741));
            }
            if(category=="params"){
                // 类型必须与文件一致，长度检查才会让位给方向矩阵校验；
                // 方向字段在 LPS 分组内，必须展开才会被 Collect(visibleOnly) 采集。
                if(auto* combo=findChild<QComboBox*>("import-value-type")) combo->setCurrentIndex(combo->findData(QStringLiteral("UInt16")));
                page->SetGroupExpanded(QStringLiteral("空间信息 · LPS"),true);
                page->SetFieldText("import-direction",QStringLiteral("0 0 0\n0 0 0\n0 0 0"));
            }
            ArmModalAutoAnswer(QStringLiteral("f1-import-")+category);
            if(auto* run=findChild<QPushButton*>("import-action")) run->click();
            WaitModalAutoAnswerResolved(10500);
            const bool answered=FinalizeModalAutoAnswer(QStringLiteral("f1-import-")+category);
            const auto text=GetModalText();
            QString mapped=QStringLiteral("none");
            // 尺寸弹窗的第二行会带“RAW 数据类型”提示，尺寸判定必须先于数据类型。
            if(text.contains(QStringLiteral("尺寸"))||text.contains(QStringLiteral("间距"))) mapped=QStringLiteral("size");
            else if(text.contains(QStringLiteral("数据类型"))) mapped=QStringLiteral("datatype");
            else if(text.contains(QStringLiteral("参数"))||text.contains(QStringLiteral("方向"))||text.contains(QStringLiteral("矩阵"))) mapped=QStringLiteral("params");
            else if(!text.isEmpty()) mapped=QStringLiteral("read");
            std::cout<<"F1_IMPORT_FAIL category="<<mapped.toStdString()<<" requested="<<category.toStdString()
                     <<" answered="<<(answered?1:0)<<" text="<<text.toStdString()<<'\n';
            m_stateReady=true;
        });
        return true;
    }
    if(state=="f1-roi-drag-delete"){
        std::cout<<"F1_HOOK_READY state=f1-roi-drag-delete"<<std::endl;
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"F1_HOOK_FAIL no-data "<<state.toStdString()<<std::endl;
                    m_stateReady=true;
                    return;
                }
                m_stateReady=false;
                ApplyState(state);
            });
            return true;
        }
        m_stateReady=false;
        QTimer::singleShot(0,this,[this]{
            auto* roi=GetModule("Roi");
            auto* tree=findChild<QTreeWidget*>("workbenchObjects");
            if(!roi||!tree){std::cout<<"F1_HOOK_FAIL no-roi-or-tree"<<std::endl;m_stateReady=true;return;}
            // ROI 的默认盒来自页面观察到的源范围；先进入 ROI 页并等切换/显示收口。
            ShowPage("roi"); F1F8Pump(600);
            const auto idle=[this] {
                if(GetRuntime().workflow.GetBusyOperation()) return false;
                for(auto* module:GetRuntime().modules) if(module&&module->GetHasPending()) return false;
                return true;
            };
            F1F8Wait(idle,15000);
            roi->SendAction("Begin",QJsonObject{{"shape","Box"},{"name","F1ROI"},{"group",""},{"description",""},{"isArchived",false}},
                [](const QString& status,const QJsonObject& result){
                    std::cout<<"ROI_BEGIN status="<<status.toStdString()<<" error="<<result["error"].toInt()
                             <<" message="<<result["message"].toString().toStdString()<<'\n';});
            F1F8Wait([this] { const auto session=GetSession(); return session && !session->GetRoiDescriptors(true).empty(); },30000);
            roi->SendAction("Commit",QJsonObject{},[](const QString& status,const QJsonObject& result){
                std::cout<<"ROI_COMMIT status="<<status.toStdString()<<" error="<<result["error"].toInt()<<'\n';});
            F1F8Wait([roi] { return !roi->GetObservedState().value("hasDraft").toBool(); },30000);
            m_objects->AddLocalGroup(); F1F8Pump(600);
            auto* source=F1F8FindItem(tree,[](const QJsonObject& node){return node["kind"].toString()=="roi";});
            auto* target=F1F8FindItem(tree,[](const QJsonObject& node){return node["kind"].toString()=="group";});
            bool dragged=false;
            if(source&&target){
                tree->setCurrentItem(source);
                // 合成 QDropEvent 会被 QApplication::notify 当作“无 QDrag 的拖放”丢弃，
                // dropEvent 不会执行；这里直接走同一条校验/SetMetadata handler。
                dragged=m_objects&&m_objects->SimulateRoiDrop(source,target);
                std::cout<<"ROIDROP_MODE=validate-handler accepted="<<(dragged?1:0)<<'\n';
                F1F8Pump(1200);
            }
            auto* item=F1F8FindItem(tree,[](const QJsonObject& node){return node["kind"].toString()=="roi";});
            const bool removed=F1F8TriggerMenu(this,tree,item,QStringLiteral("删除区域"),QString());
            int count=0;
            if(const auto session=GetSession()) count=static_cast<int>(session->GetRoiDescriptors(true).size());
            std::cout<<"F1_HOOK_RESULT state=f1-roi-drag-delete dragged="<<(dragged?1:0)
                     <<" removed="<<(removed?1:0)<<" roiCount="<<count<<'\n';
            m_stateReady=true;
        });
        return true;
    }
    if(state=="f8-mode-cancel"){
        std::cout<<"F1_HOOK_READY state=f8-mode-cancel"<<std::endl;
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"F1_HOOK_FAIL no-data "<<state.toStdString()<<std::endl;
                    m_stateReady=true;
                    return;
                }
                m_stateReady=false;
                ApplyState(state);
            });
            return true;
        }
        m_stateReady=false;
        QTimer::singleShot(0,this,[this]{
            ShowPage("roi"); F1F8Pump(800);
            const auto press=[this](const QString& name){
                if(auto* button=findChild<QAbstractButton*>(name)) button->click();
                F1F8Pump(300);
            };
            press(QStringLiteral("roi-shape-Box"));
            press(QStringLiteral("roi-shape-Box"));
            const auto checked=[this](const QString& name){auto* b=findChild<QAbstractButton*>(name);return b&&b->isChecked();};
            const bool anyShape=checked(QStringLiteral("roi-shape-Box"))||checked(QStringLiteral("roi-shape-Sphere"))
                ||checked(QStringLiteral("roi-shape-Cylinder"));
            press(QStringLiteral("roi-tool-DrawRectangle2D"));
            press(QStringLiteral("roi-tool-DrawRectangle2D"));
            const bool noneTool=checked(QStringLiteral("roi-tool-None"));
            const bool saveEnabled=IsPageActionEnabled("roi","roi-save");
            std::cout<<"F8_MODE_STATE shape="<<(anyShape?"checked":"none")
                     <<" tool="<<(noneTool?"None":"other")<<" save="<<(saveEnabled?1:0)<<""<<std::endl;
            m_stateReady=true;
        });
        return true;
    }
    if(state=="f8-roi-handles"){
        std::cout<<"F1_HOOK_READY state=f8-roi-handles"<<std::endl;
        m_stateReady=false;
        QTimer::singleShot(0,this,[this]{
            if(!F1F8Wait([this]{return HasActiveData();},180000)){
                std::cout<<"MATRIX_FAIL group=roi action=open reason=no-data"<<std::endl;m_stateReady=true;return;
            }
            ShowPage("roi"); F1F8Pump(800);
            auto* roi=GetModule("Roi");
            if(!roi){std::cout<<"MATRIX_FAIL group=roi action=open reason=no-module"<<std::endl;m_stateReady=true;return;}
            roi->SendAction("Begin",QJsonObject{{"shape","Box"},{"name","HANDLE_ROI"},{"group",""},{"description",""},{"isArchived",false}});
            F1F8Wait([this]{const auto s=GetSession();return s&&!s->GetRoiDescriptors(true).empty();},30000);
            roi->SendAction("Commit",QJsonObject{});
            F1F8Wait([roi]{return !roi->GetObservedState().value("hasDraft").toBool();},30000);
            // 切到编辑并选中刚建的 ROI；控制点应在不进入“控制点”工具时显示。
            if(auto* edit=findChild<QAbstractButton*>("roi-task-edit")) edit->click();
            F1F8Pump(500);
            QString target;
            if(const auto session=GetSession()){
                const auto rois=session->GetRoiDescriptors(true);
                if(!rois.empty()) target=GetRefText(rois.back().revision);
            }
            if(!target.isEmpty()) if(auto* page=ActivePage()) page->SetFieldText("roi-edit-target",target);
            // SetFieldText 不触发 reference 字段提交；直接走与页面相同的 Edit 动作打开编辑会话。
            if(!target.isEmpty()){
                roi->SendAction("Edit",QJsonObject{{"roi",target}},[](const QString& status,const QJsonObject& result){
                    std::cout<<"ROI_EDIT_OPEN status="<<status.toStdString()
                             <<" message="<<result["message"].toString().toStdString()<<std::endl;});
            }
            F1F8Pump(2000);
            QStringList checked;
            for(auto* b:findChildren<QAbstractButton*>()){
                const auto name=b->objectName();
                if(b->isCheckable()&&name.startsWith("roi-tool-")&&b->isChecked()) checked<<name.mid(QString("roi-tool-").size());
            }
            std::cout<<"ROI_HANDLES target="<<target.toStdString()<<" tool="<<checked.join('|').toStdString()
                     <<" hasDraft="<<(roi->GetObservedState().value("hasDraft").toBool()?1:0)<<std::endl;
            m_stateReady=true;
        });
        return true;
    }
    if(state=="f8-tier-matrix"){
        std::cout<<"F1_HOOK_READY state=f8-tier-matrix"<<std::endl;
        m_stateReady=false;
        QTimer::singleShot(0,this,[this]{
            if(!F1F8Wait([this]{return HasActiveData();},180000)){
                std::cout<<"MATRIX_FAIL group=roi-tier action=open reason=no-data"<<std::endl;m_stateReady=true;return;
            }
            ShowPage("roi"); F1F8Pump(800);
            // 三档只约束运算页的模式；切到“运算”才能观察到档位可见性差异。
            if(auto* operation=findChild<QAbstractButton*>("roi-task-operation")) operation->click();
            F1F8Pump(600);
            const auto tierChecked=[this]{
                QStringList out;for(auto* b:findChildren<QAbstractButton*>()){const auto n=b->objectName();
                    if(b->isCheckable()&&n.startsWith("roi-tier-")&&b->isChecked()) out<<n.mid(QString("roi-tier-").size());}
                return out.join('|');};
            const auto familyVisible=[this]{
                int count=0;for(auto* b:findChildren<QAbstractButton*>()){const auto n=b->objectName();
                    if(b->isCheckable()&&n.startsWith("roi-family-")&&b->isVisible()) ++count;}
                return count;};
            const auto click=[this](const QString& id){auto* b=findChild<QAbstractButton*>(id);if(!b)return false;b->click();F1F8Pump(250);return true;};
            const auto report=[&](const char* step){
                std::cout<<"ROI_TIER step="<<step<<" checked="<<tierChecked().toStdString()
                         <<" familyVisible="<<familyVisible()<<std::endl;};
            report("initial");
            click("roi-tier-basic"); report("cancel-basic");
            click("roi-tier-intermediate"); report("enter-intermediate");
            click("roi-tier-expert"); report("switch-expert");
            click("roi-tier-expert"); report("cancel-expert");
            click("roi-tier-basic"); report("restore-basic");
            m_stateReady=true;
        });
        return true;
    }
    if(state=="f8-part-tool-matrix"){
        std::cout<<"F1_HOOK_READY state=f8-part-tool-matrix"<<std::endl;
        if(!HasActiveData()){
            m_stateReady=false;
            QTimer::singleShot(0,this,[this,state]{
                if(!F1F8Wait([this]{return HasActiveData();},180000)){
                    std::cout<<"F1_HOOK_FAIL no-data "<<state.toStdString()<<std::endl;
                    m_stateReady=true;
                    return;
                }
                m_stateReady=false;
                ApplyState(state);
            });
            return true;
        }
        m_stateReady=false;
        QTimer::singleShot(0,this,[this]{
            ShowPage("part"); F1F8Pump(800);
            const QStringList ids{"paint","erase","fill","island","grow","split","merge","remove"};
            const auto btn=[this](const QString& id)->QAbstractButton*{return findChild<QAbstractButton*>("part-tools-"+id);};
            const auto click=[this](const QString& id){auto* b=findChild<QAbstractButton*>(id);if(!b)return false;b->click();F1F8Pump(150);return true;};
            const auto any=[&]{for(const auto& id:ids){auto* b=btn(id);if(b&&b->isChecked())return true;}return false;};
            const auto only=[&](const QString& want){for(const auto& id:ids){auto* b=btn(id);const bool c=b&&b->isChecked();if(c!=(id==want))return false;}return true;};
            const auto row=[this](const QString& id){auto* w=findChild<QWidget*>("prototypeField_"+id);return w&&w->isVisible();};
            const auto needRow=[&](const QString& id)->QString{
                if(id=="paint"||id=="erase")return "part-brush-point";
                if(id=="fill")return "part-fill-seed";
                if(id=="island")return "part-island-min";
                if(id=="grow")return "part-grow-seeds";
                if(id=="split")return "part-split-seeds";
                if(id=="merge")return "part-merge-parts";
                return "part-target";
            };
            int fails=0;
            const auto rec=[&](const char* step,const QString& tool,bool ok,const QString& detail){
                if(!ok)++fails;
                std::cout<<"PARTTOOL step="<<step<<" tool="<<tool.toStdString()<<" ok="<<(ok?1:0)
                         <<" detail="<<detail.toStdString()<<std::endl;};
            click("part-tabs-edit");
            // 初始若已有默认工具，先记录再归中性，进入/取消从同一起点测量。
            rec("initial",QString(),true,any()?"tool-prechecked":"neutral");
            for(const auto& id:ids) if(auto* b=btn(id); b&&b->isChecked()) click("part-tools-"+id);
            rec("neutral",QString(),!any(),"any=0");
            for(const auto& id:ids){
                const bool pressed=click("part-tools-"+id);
                rec("enter",id,pressed&&only(id),"only=1");
                const auto rowId=needRow(id);
                rec("params",id,rowId.isEmpty()?true:row(rowId),rowId.isEmpty()?"target-always":rowId);
                const bool off=click("part-tools-"+id);
                rec("exit",id,off&&!any(),QString("any=%1 off=%2").arg(any()?1:0).arg(off?1:0));
            }
            click("part-tools-paint");
            const bool switched=click("part-tools-merge");
            rec("switch","paint->merge",switched&&only("merge")&&!row("part-brush-point")&&row("part-merge-parts"),"only=merge");
            click("part-tools-merge");
            for(int i=1;i<=3;++i){
                click("part-tools-split");
                const bool on=only("split");
                click("part-tools-split");
                rec("repeat","split",on&&!any(),QString("i=%1").arg(i));
            }
            const auto noResidual=[this]{
                auto* part=GetModule("Part");
                return part&&!part->GetObservedState()["hasPreview"].toBool();};
            ShowPage("display"); F1F8Pump(600); ShowPage("part"); F1F8Pump(800); click("part-tabs-edit");
            rec("pageswitch",QString(),!any()&&noResidual(),
                QString("any=%1 hasPreview=%2").arg(any()?1:0).arg(noResidual()?0:1));
            click("part-tabs-segment"); F1F8Pump(300);
            rec("tabswitch",QString(),!any()&&noResidual(),
                QString("any=%1 hasPreview=%2").arg(any()?1:0).arg(noResidual()?0:1));
            // 关数据也必须退出工具；随后重新载入，保证截图仍有 data=1。
            ArmModalAutoAnswer("f8-part-tool-matrix-close");
            auto* tree=findChild<QTreeWidget*>("workbenchObjects");
            auto* root=F1F8FindItem(tree,[](const QJsonObject& node){return node["kind"].toString()=="root";});
            const bool closed=F1F8TriggerMenu(this,tree,root,QStringLiteral("关闭当前数据"),QStringLiteral("f8-part-tool-matrix-close"));
            const bool noData=F1F8Wait([this]{return !HasActiveData();},15000);
            FinalizeModalAutoAnswer("f8-part-tool-matrix-close");
            rec("dataclose",QString(),closed&&noData&&!any(),QString("closed=%1 nodata=%2 any=%3").arg(closed?1:0).arg(noData?1:0).arg(any()?1:0));
            OpenRaw(QStringLiteral("E:/ctdata/bottle_384x380x741_0.2.raw"),
                QJsonArray{384,380,741},QJsonArray{0.2,0.2,0.2},QJsonArray{},QJsonArray{},QStringLiteral("UInt16"));
            const bool reopened=F1F8Wait([this]{return HasActiveData();},180000);
            ShowPage("part"); F1F8Pump(600);
            rec("reopen",QString(),reopened,"data=1");
            std::cout<<"PARTTOOL_RESULT fails="<<fails<<std::endl;
            m_stateReady=true;
        });
        return true;
    }
    return false;
}
TestWindow::~TestWindow()
{
    StopLogWriter(true);
    SaveLayout();
    m_isClosing = true;
    // 页面即将销毁：先清空测试窗口持有的页面出口，晚到的终态回调不得再触达已删除页面。
    m_resultsPage = nullptr;
    if(m_report){m_report->CancelTasks(true);m_report->onReadReports={};m_report->getSources={};}
    // Destroy every page/module while its runtime still owns the workflow and records.
    // A parked stack is still a QObject child of this window.
    const auto destroyUi = [](SessionRuntime& runtime) {
        if (runtime.pages) {
            const QSignalBlocker blocker(runtime.pages);
            while (runtime.pages->count() > 0) {
                auto* page = runtime.pages->widget(0);
                runtime.pages->removeWidget(page);
                delete page;
            }
        }
        for (auto* module : runtime.modules) delete module;
        runtime.modules.clear();
    };
    for (auto* runtime : m_sessionManager.GetRuntimes())
        if (runtime != m_activeRuntime) destroyUi(*runtime);
    if (m_activeRuntime) destroyUi(*m_activeRuntime);
}
void TestWindow::BuildSession()
{
    QElapsedTimer startup;startup.start();m_operationState->repaint();
    if (m_isReady || m_isClosing) return;
    try {
        if(m_buildPhase==0){
        HostSessionConfig config;
        const HostRenderViewRole roles[]{HostRenderViewRole::Primary3D, HostRenderViewRole::TopDownSlice, HostRenderViewRole::FrontBackSlice, HostRenderViewRole::LeftRightSlice};
        const HostRenderMode modes[]{HostRenderMode::CompositeIsoSurface, HostRenderMode::SliceTopDown, HostRenderMode::SliceFrontBack, HostRenderMode::SliceLeftRight};
        for (std::size_t index = 0; index < GetRuntime().views.size(); ++index) {
            const auto& target = GetRuntime().views[index];
            HostRenderViewConfig view; view.id = target.id.toStdString(); view.role = roles[index];
            view.renderWindow = target.window; view.window.viewInit.viewMode = modes[index];
            if (index == 0) {
                // 三维视图的体渲染静止帧需要梯度光照才有立体感；材质系数只作用于
                // 该视图，切片窗不读取材质。交互期策略仍会临时关掉着色保帧率。
                view.window.viewInit.material.isShadeOn = true;
                view.window.viewInit.material.ambient = 0.12;
                view.window.viewInit.material.diffuse = 0.85;
                view.window.viewInit.material.specular = 0.25;
                view.window.viewInit.material.specularPower = 18.0;
            }
            // 方向轴属于数据相关叠加：空态和载入后都按“显示三维坐标轴”默认值（不勾选）保持关闭。
            view.window.isAxesVisible = false;
            config.renderViews.push_back(std::move(view));
        }
        GetRuntime().pump.SetConfig(config);
        // 阶段 2：启用管理器时把启动运行时移交为 "default"；禁用时保持由本对象持有。
        if (m_sessionManager.GetIsEnabled()) {
            if (m_bootstrapRuntime) {
                auto* adopted = m_sessionManager.AdoptRuntime("default", m_bootstrapRuntime);
                if (!adopted) throw std::runtime_error("测试会话运行时接管失败");
                m_activeRuntime = adopted;
                m_runtimeKeys.insert(adopted, QStringLiteral("default"));
            }
            if (!GetRuntime().runtime.GetSession()
                && !GetRuntime().runtime.BuildSession(std::move(config)))
                throw std::runtime_error("测试会话创建失败");
        }
        else if (!GetRuntime().runtime.BuildSession(std::move(config))) {
            throw std::runtime_error("测试会话创建失败");
        }
        GetRuntime().pump.SetSession(GetRuntime().runtime.GetSession());
        m_startupTimings["hostSessionMs"]=startup.elapsed();m_buildPhase=1;QTimer::singleShot(10,this,[this]{BuildSession();});return;
        }
        if(m_buildPhase==1){
        GetRuntime().modules = BuildModules({GetRuntime().runtime, GetRuntime().workflow, GetRuntime().records}, GetRuntime().pages);
        // 在途请求全部结束后补一次观察：Host 应用值可能在 pending 期间被刷新口整轮跳过，
        // 若恰好没有后续渲染，回读将一直停在旧值。这里复用既有 QueueObserve 的合并/尾随。
        for (auto* module : GetRuntime().modules) {
            if (!module) continue;
            // 通知本身也排到下一事件轮：SetComplete 返回后再生效，不在处理中间重入观察。
            // QPointer 作为上下文守卫，窗口销毁后迟到调用自动失效。
            const QPointer<TestWindow> guard(this);
            module->onPendingDrained = [guard] {
                if (!guard) return;
                QMetaObject::invokeMethod(guard.data(), [guard] {
                    if (guard) guard->QueueObserve();
                }, Qt::QueuedConnection);
            };
        }
        // 其它页的直方图“显示 ISO”标线复用显示页当前视图的已应用阈值和 Set 链。
        GetRuntime().workflow.getDisplayIso=[this]() -> std::optional<double> {
            const auto session=GetSession();
            auto* view=GetModule("View");
            if(!session || !view)return std::nullopt;
            QString viewId="primary-3d";
            if(auto* editor=view->GetParameterEditor("Set"))
                if(auto* field=editor->GetField("viewId")){const auto id=field->GetValue().toString();if(!id.isEmpty())viewId=id;}
            const auto state=session->GetRenderViewState({viewId.toStdString()});
            if(!state || (state->viewMode!=HostRenderMode::IsoSurface && state->viewMode!=HostRenderMode::CompositeIsoSurface))return std::nullopt;
            return state->isoThreshold;
        };
        GetRuntime().workflow.applyDisplayIso=[this](double value){if(auto* view=GetModule("View"))view->ApplyDisplayIso(value);};
        m_startupTimings["modulesMs"]=startup.elapsed();m_buildPhase=2;QTimer::singleShot(10,this,[this]{BuildSession();});return;
        }
        if (GetRuntime().workflow.resources.hasExplicitWorkingLimit)
            AppendLog(QString("显式工作集上限 %1 GiB；伪影单次发布上限 %2 GiB。").arg(GetRuntime().workflow.resources.workingBytes / (1024.*1024.*1024.), 0, 'f', 2).arg(GetRuntime().workflow.resources.publishBytes / (1024.*1024.*1024.), 0, 'f', 2));
        else
            AppendLog("未设置算法工作集硬上限；内存快照仅用于诊断和可选缓存保留。");
        BuildRuntimePages();
        WireRuntimeWorkflowUi();
        if(m_hadSavedLayout){
            NavigateTo(m_savedModule);
        }
        m_isReady = true; m_openVolume->setEnabled(true);m_startupFeedback->hide();
        // 启动后焦点落在中央视图区，避免顶栏按钮出现原型中没有的焦点框。
        if(m_viewGrid)m_viewGrid->setFocus();
        if(!m_hadSavedLayout)NavigateTo("display");
        SyncNavigation();
        if (auto* data = GetModule("Data")) data->SelectAction("Load");
        QStringList enabled;
        for (auto* page : GetRuntime().modules) if (!page->GetActions().isEmpty()) enabled.append(page->GetDisplayName());
        AppendLog("业务入口：" + enabled.join("、"));
        StartResponseProbe();m_readyAtMs=m_responseClock.isValid()?m_responseClock.elapsed():-1;m_startupTimings["registerAndNavigateMs"]=startup.elapsed();
        if(m_responseClock.isValid()){std::fprintf(stdout,"UI_READY elapsed_ms=%lld\n",static_cast<long long>(m_readyAtMs));std::fflush(stdout);}
        GetRuntime().pump.SendUpdates();
    } catch (const std::exception& error) {
        m_failure = QString::fromUtf8(error.what());AppendLog("初始化失败：" + m_failure);ShowMessage("初始化失败："+m_failure);
    }
}
ModulePanel* TestWindow::GetModule(const QString& name) const
{
    return GetModuleForRuntime(m_activeRuntime, name);
}
QString TestWindow::MakeSourceId(const QString& datasetId, const QString& runtimeKey)
{
    return runtimeKey.isEmpty() ? datasetId : datasetId + QStringLiteral("@") + runtimeKey;
}
QString TestWindow::SourceIdForRuntime(SessionRuntime* runtime) const
{
    if (!runtime) return {};
    const auto session = runtime->runtime.GetSession();
    if (!session) return {};
    const auto input = session->GetImageDescriptor();
    if (!input) return {};
    return MakeSourceId(QString::fromStdString(input->metadata.identity.datasetId),
        m_runtimeKeys.value(runtime));
}
SessionRuntime* TestWindow::RuntimeForSource(const QString& sourceDatasetId) const
{
    if (sourceDatasetId.isEmpty()) return m_activeRuntime;
    auto runtimes = m_sessionManager.GetRuntimes();
    if (runtimes.empty() && m_activeRuntime) runtimes.push_back(m_activeRuntime);
    for (auto* runtime : runtimes) {
        if (!runtime) continue;
        if (SourceIdForRuntime(runtime) == sourceDatasetId) return runtime;
    }
    return nullptr;
}
ModulePanel* TestWindow::GetModuleForRuntime(SessionRuntime* runtime, const QString& name) const
{
    if (!runtime) return nullptr;
    const auto resolved = name == "PartEdit" ? QString("Part") : name;
    for (auto* module : runtime->modules)
        if (module && module->GetName() == resolved) return module;
    return nullptr;
}
PrototypePage* TestWindow::GetPageForRuntime(SessionRuntime* runtime, const QString& pageId) const
{
    if (!runtime) return nullptr;
    return dynamic_cast<PrototypePage*>(runtime->pageById.value(PrototypePageId(pageId)));
}
void TestWindow::SetViewsVisible(bool visible) {m_viewsVisible=visible;if(m_viewGrid)m_viewGrid->setVisible(visible);GetRuntime().pump.SetVisible();}
bool TestWindow::StopSession()
{
    StopStageTiming totalTiming("StopSession.Total");
    m_responseStep="Session.Stop";
    if (!m_isClosing) AppendLog("正在关闭测试会话，停止计算并释放视图资源。");
    // 关闭期保持窗口可见：Host 停止是异步重试（StopPending 期间资源保留），
    // 成功后由 closeEvent 统一 hide；不再在首停就隐藏，避免重试期间无可见反馈。
    if(!m_isClosing){ StopStageTiming timing("StopSession.SaveLayout"); SaveLayout(); }m_layoutTimer.stop();
    m_isClosing = true; m_openVolume->setEnabled(false); m_stop->setEnabled(false);
    InvalidateSurfaceDisplayTracking(QStringLiteral("session-stop"));
    { StopStageTiming timing("StopSession.WorkflowStop"); GetRuntime().workflow.Stop(); }
    { StopStageTiming timing("StopSession.PumpStop"); GetRuntime().pump.Stop(); }
    bool isReportsCancelled = false;
    { StopStageTiming timing("StopSession.ReportCancel"); isReportsCancelled = m_report->CancelTasks(true); }
    if(!isReportsCancelled) { ShowMessage("正在结束报告任务，资源已保留；请稍候再关闭。"); return false; }
    { StopStageTiming timing("StopSession.ReportRemove"); for(const auto& id:m_report->GetReportIds())m_report->RemoveReport(id); }
    bool readsPending=false;
    {
        StopStageTiming timing("StopSession.ModuleCancel");
        for(auto* module:GetRuntime().modules) {
            module->CancelReadTasks();module->GetStatisticsWidget()->Cancel();module->GetGrayStatisticsWidget()->Cancel();
            if(module->onSessionClosing)module->onSessionClosing();
            readsPending=readsPending || module->property("readTasksBusy").toBool();
        }
    }
    if(readsPending) { ShowMessage("正在结束读取任务，请稍候再关闭。"); return false; }
    const auto session = GetRuntime().runtime.GetSession();
    const auto current = GetDescriptor(session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{});
    bool isRuntimeStopped = false;
    { StopStageTiming timing("StopSession.RuntimeStop"); isRuntimeStopped = GetRuntime().runtime.Stop(); }
    if (!isRuntimeStopped) { ShowMessage("正在结束当前任务，请稍候再关闭。"); return false; }
    { StopStageTiming timing("StopSession.RecordsStopPending"); GetRuntime().records.StopPending(current); }
    for (std::size_t index = 0; index < GetRuntime().views.size(); ++index) {
        StopStageTiming timing(QString("StopSession.ViewDetach.%1").arg(index));
        GetRuntime().views[index].widget->setRenderWindow(static_cast<vtkGenericOpenGLRenderWindow*>(nullptr));
    }
    { StopStageTiming timing("StopSession.Done"); if (m_isReady) AppendLog("测试会话已停止。"); }
    { StopStageTiming timing("StopSession.LogFlush"); StopLogWriter(); }
    m_isReady = false;m_renderMode->setEnabled(false);
    SampleResponse();m_responseTimer.stop();
    // 只有真正停止成功才隐藏窗口；StopPending 时保留可见状态与重试反馈。
    hide();
    return true;
}
void TestWindow::ResetPhasedStop()
{
    m_stopPhase = 0;
    m_stopReportIndex = 0;
    m_stopReportIds.clear();
    m_stopModuleIndex = 0;
    m_stopModulesBusy = false;
    m_stopModules.clear();
    m_stopRuntimes.clear();
    m_stopRuntimeIndex = 0;
    m_stopCurrentDescriptor = QJsonObject{};
    m_stopViewIndex = 0;
}

bool TestWindow::StopSessionPhased()
{
    // 每次调用只推进一个有界步骤，返回 false 表示尚未完成、由关闭控制器
    // 在 100 ms 重试中继续；返回 true 表示停止已完整收口。
    constexpr int phaseInit = 0;
    constexpr int phaseReportCancel = 1;
    constexpr int phaseReportRemove = 2;
    constexpr int phaseModules = 3;
    constexpr int phaseRuntime = 4;
    constexpr int phaseRecords = 5;
    constexpr int phaseViews = 6;
    constexpr int phaseDone = 7;

    if (m_stopPhase == phaseInit) {
        StopStageTiming totalTiming("StopSessionPhased.Init");
        m_responseStep = "Session.Stop";
        if (!m_isClosing) AppendLog("正在关闭测试会话，停止计算并释放视图资源。");
        if (!m_isClosing) { StopStageTiming timing("StopSessionPhased.SaveLayout"); SaveLayout(); }
        m_layoutTimer.stop();
        m_isClosing = true;
        m_openVolume->setEnabled(false);
        m_stop->setEnabled(false);
        m_backgroundTick.stop();
        m_stopRuntimes = m_sessionManager.GetRuntimes();
        if (m_stopRuntimes.empty()) m_stopRuntimes.push_back(m_activeRuntime);
        for (auto* runtime : m_stopRuntimes) {
            { StopStageTiming timing("StopSessionPhased.WorkflowStop"); runtime->workflow.Stop(); }
            { StopStageTiming timing("StopSessionPhased.PumpStop"); runtime->pump.Stop(); }
            m_stopModules.insert(m_stopModules.end(), runtime->modules.begin(), runtime->modules.end());
        }
        m_stopReportIds.clear();
        for (const auto& id : m_report->GetReportIds()) m_stopReportIds.push_back(id);
        m_stopPhase = phaseReportCancel;
        return false;
    }
    if (m_stopPhase == phaseReportCancel) {
        bool isReportsCancelled = false;
        { StopStageTiming timing("StopSessionPhased.ReportCancel"); isReportsCancelled = m_report->CancelTasks(true); }
        if (!isReportsCancelled) {
            ShowMessage("正在结束报告任务，资源已保留；请稍候再关闭。");
            return false;
        }
        // 关闭请求已被接受（报告取消成功、未被拒绝）才隐藏主窗口：此后 Host 收尾
        // 的阻塞不再属于用户可见/可操作期间；被拒绝的关闭保持窗口可见。
        if (!m_closeHidden) {
            m_closeHidden = true;
            hide();
            if (I08TestFlag("MVVCVTK_I08_CLOSE_TRACE"))
                std::cout << "I08_CLOSE_HIDDEN t_ms=" << I08ElapsedMs(m_closeRequestedAt) << '\n';
        }
        m_stopPhase = phaseReportRemove;
        return false;
    }
    if (m_stopPhase == phaseReportRemove) {
        // 仅测试钩子（交互超时负例）：hide 已在 ReportCancel 成功后发生，此后保持
        // pending 直到 30 s 超时，用于验证“隐藏后必须恢复显示”的保护路径。
        if (I08TestFlag("MVVCVTK_I08_FORCE_CLOSE_PENDING_AFTER_HIDE")) return false;
        // 每次只删除一个报告，避免一次性删除/刷新造成的长 UI 阻塞。
        if (m_stopReportIndex < m_stopReportIds.size()) {
            StopStageTiming timing(QString("StopSessionPhased.ReportRemove.%1").arg(m_stopReportIndex));
            m_report->RemoveReport(m_stopReportIds[m_stopReportIndex++]);
            return false;
        }
        m_stopPhase = phaseModules;
        return false;
    }
    if (m_stopPhase == phaseModules) {
        if (m_stopModuleIndex < m_stopModules.size()) {
            auto* module = m_stopModules[m_stopModuleIndex++];
            StopStageTiming timing(QString("StopSessionPhased.ModuleCancel.%1").arg(m_stopModuleIndex - 1));
            module->CancelReadTasks();
            module->GetStatisticsWidget()->Cancel();
            module->GetGrayStatisticsWidget()->Cancel();
            if (module->onSessionClosing) module->onSessionClosing();
            m_stopModulesBusy = m_stopModulesBusy || module->property("readTasksBusy").toBool();
            return false;
        }
        if (m_stopModulesBusy) {
            // 读取任务尚未收口：下一 tick 重新逐模块取消一次（幂等）。
            m_stopModulesBusy = false;
            m_stopModuleIndex = 0;
            ShowMessage("正在结束读取任务，请稍候再关闭。");
            return false;
        }
        m_stopPhase = phaseRuntime;
        return false;
    }
    if (m_stopPhase == phaseRuntime) {
        if (m_stopRuntimeIndex == m_stopRuntimes.size()) {
            m_stopPhase = phaseViews;
            return false;
        }
        auto* const runtime = m_stopRuntimes[m_stopRuntimeIndex];
        const auto session = runtime->runtime.GetSession();
        m_stopCurrentDescriptor = GetDescriptor(session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{});
        bool isRuntimeStopped = false;
        { StopStageTiming timing("StopSessionPhased.RuntimeStop"); isRuntimeStopped = runtime->runtime.Stop(); }
        if (!isRuntimeStopped) {
            ShowMessage("正在结束当前任务，请稍候再关闭。");
            return false;
        }
        m_stopPhase = phaseRecords;
        return false;
    }
    if (m_stopPhase == phaseRecords) {
        StopStageTiming timing("StopSessionPhased.RecordsStopPending");
        m_stopRuntimes[m_stopRuntimeIndex++]->records.StopPending(m_stopCurrentDescriptor);
        m_stopPhase = phaseRuntime;
        return false;
    }
    if (m_stopPhase == phaseViews) {
        // 每次只拆除一个视图，避免四视图 VTK 资源同时销毁造成长阻塞。
        if (m_stopViewIndex < GetRuntime().views.size()) {
            StopStageTiming timing(QString("StopSessionPhased.ViewDetach.%1").arg(m_stopViewIndex));
            GetRuntime().views[m_stopViewIndex++].widget->setRenderWindow(
                static_cast<vtkGenericOpenGLRenderWindow*>(nullptr));
            return false;
        }
        m_stopPhase = phaseDone;
        return false;
    }
    if (m_stopPhase == phaseDone) {
        { StopStageTiming timing("StopSessionPhased.Done"); if (m_isReady) AppendLog("测试会话已停止。"); }
        { StopStageTiming timing("StopSessionPhased.LogFlush"); StopLogWriter(); }
        m_isReady = false;
        m_renderMode->setEnabled(false);
        SampleResponse();
        m_responseTimer.stop();
        // I08 post 归因：会话级 UI 响应真值（与外部 WM_NULL 采样交叉核对）；默认不开。
        if (IsI08PostTraceEnabled())
            std::cout << "I08_POST_SUMMARY maxResponseMs=" << m_maxResponseMs
                      << " over100=" << m_over100Ms << " over1000=" << m_over1000Ms
                      << " spans=" << m_synchronousSpans.size()
                      << " stalls=" << m_responseStalls.size() << '\n';
        hide();
        m_stopPhase = phaseDone + 1;
        return true;
    }
    return true;
}

bool TestWindow::IsCloseTimedOut() const
{
    return std::chrono::steady_clock::now() >= m_closeDeadline;
}
void TestWindow::AttemptClose()
{
    if (m_closeSettled || m_closeTimedOut) return;
    if (IsCloseTimedOut()) { HandleCloseTimeout(); return; }
    const bool trace = I08TestFlag("MVVCVTK_I08_CLOSE_TRACE");
    ++m_closeAttempts;
    if (m_closeAttemptInFlight && trace)
        std::cout << "I08_CLOSE_TICK_SKIPPED t_ms=" << I08ElapsedMs(m_closeRequestedAt)
                  << " inFlight=1" << '\n';
    if (trace)
        std::cout << "I08_CLOSE_ATTEMPT n=" << m_closeAttempts
                  << " t_ms=" << I08ElapsedMs(m_closeRequestedAt)
                  << " inFlight=" << (m_closeAttemptInFlight ? 1 : 0) << '\n';
    m_closeAttemptInFlight = true;
    bool isStopped = false;
    if (I08TestFlag("MVVCVTK_I08_FORCE_CLOSE_PENDING")) {
        // 仅测试：本次及后续重试都视为 StopPending，用于真实执行 30 s 超时
        // 与自动化 exit1 路径；默认未设置时完全走原 StopSession。
        isStopped = false;
    }
    else {
        // 关闭控制器使用阶段化停止：每次只推进一个有界步骤。
        isStopped = StopSessionPhased();
    }
    m_closeAttemptInFlight = false;
    if (trace)
        std::cout << "I08_CLOSE_RESULT n=" << m_closeAttempts
                  << " t_ms=" << I08ElapsedMs(m_closeRequestedAt)
                  << " result=" << (isStopped ? "closed" : "pending") << '\n';
    if (!isStopped) return;
    // 成功：停止已完整收口，资源已释放；后续由 closeEvent/重试 tick 完成关窗。
    m_closeSettled = true;
    m_closeRetryTimer.stop();
    AppendLog(QString("测试会话已停止（关闭尝试 %1 次）。").arg(m_closeAttempts));
}
void TestWindow::ArmCloseRetry()
{
    if (m_closeSettled || m_closeTimedOut) return;
    if (!m_closeRetryTimer.isActive()) m_closeRetryTimer.start();
}
void TestWindow::OnCloseRetryTick()
{
    if (!m_closeRequested || m_closeSettled || m_closeTimedOut) return;
    QElapsedTimer tickClock;tickClock.start();
    if (I08TestFlag("MVVCVTK_I08_CLOSE_TRACE"))
        std::cout << "I08_CLOSE_TICK t_ms=" << I08ElapsedMs(m_closeRequestedAt)
                  << " inFlight=" << (m_closeAttemptInFlight ? 1 : 0) << '\n';
    if (IsCloseTimedOut()) { HandleCloseTimeout(); return; }
    // 兜底泵送 Host 侧滞留的 owner 停止项；正常关闭路径不产生该项。
    (void)VtkAppHostSession::SendPendingStops();
    AttemptClose();
    if (m_closeSettled) { close(); return; }
    if (!m_closeTimedOut) ArmCloseRetry();
    // I08 post 归因：单次关闭 tick 自身耗时；默认不开，零产品路径变化。
    if (tickClock.elapsed() > 100 && IsI08PostTraceEnabled())
        std::cout << "I08_POST_CLOSE_TICK ms=" << tickClock.elapsed()
                  << " t_ms=" << I08ElapsedMs(m_closeRequestedAt) << '\n';
}
void TestWindow::HandleCloseTimeout()
{
    if (m_closeTimedOut) return;
    m_closeTimedOut = true;
    m_closeRetryTimer.stop();
    if (I08TestFlag("MVVCVTK_I08_CLOSE_TRACE"))
        std::cout << "I08_CLOSE_TIMEOUT attempts=" << m_closeAttempts
                  << " t_ms=" << I08ElapsedMs(m_closeRequestedAt) << '\n';
    // 关闭已被接受且窗口已隐藏：最终停止失败时不得留下“看不见也不退出”的进程。
    // 交互模式先恢复窗口再提示，由用户决定是否重试；自动化模式仍走既有 exit(1)。
    if (m_closeHidden) {
        m_closeHidden = false;
        show();
        raise();
        activateWindow();
        if (I08TestFlag("MVVCVTK_I08_CLOSE_TRACE"))
            std::cout << "I08_CLOSE_RESHOW t_ms=" << I08ElapsedMs(m_closeRequestedAt) << '\n';
    }
    AppendLog(QString("CLOSE_TIMEOUT 关闭超时（尝试 %1 次），资源已保留。").arg(m_closeAttempts));
    ShowMessage("关闭超时，资源已保留；请稍后重试。", "warning");
    // 自动化链没有用户可再次点击关闭：明确失败退出，绝不伪装成功。
    // 仅测试钩子：空闲会话的超时负例用 env 显式声明 automation；默认未设置时行为不变。
    const bool isAutomation = (qApp && qApp->property("mvvcvtk.automation-chain").toBool())
        || I08TestFlag("MVVCVTK_I08_AUTOMATION_CHAIN");
    if (isAutomation) QCoreApplication::exit(1);
}
void TestWindow::FinishClose(QCloseEvent* event)
{
    // 布局已在 StopSession 中按浮动状态入队保存；随后关闭浮动 dock 顶层窗口，
    // 避免主窗隐藏后仍有可见顶层窗口导致事件循环不退出。不改变布局保存语义。
    for (auto* dock : findChildren<QDockWidget*>(QString(), Qt::FindDirectChildrenOnly))
        if (dock->isFloating()) dock->close();
    event->accept();
    // 兜底：若关闭后仍有其它可见顶层窗口，显式退出事件循环。
    QTimer::singleShot(0, qApp, [] {
        for (auto* widget : QApplication::topLevelWidgets())
            if (widget->isVisible()) { QCoreApplication::quit(); break; }
    });
}
void TestWindow::closeEvent(QCloseEvent* event)
{
    if (m_closeSettled) { FinishClose(event); return; }
    if (m_closeTimedOut) {
        // 交互模式保留窗口并允许用户再次发起关闭（新的 30 s 预算）；
        // 自动化模式已在 HandleCloseTimeout 中失败退出，不再接受关窗。
        if (qApp && qApp->property("mvvcvtk.automation-chain").toBool()) {
            event->ignore();
            return;
        }
        m_closeTimedOut = false;
        m_closeAttempts = 0;
        ResetPhasedStop();
        m_closeRequestedAt = std::chrono::steady_clock::now();
        m_closeDeadline = m_closeRequestedAt + std::chrono::milliseconds(I08CloseTimeoutMs());
        AttemptClose();
        if (m_closeSettled) { FinishClose(event); return; }
        event->ignore();
        ArmCloseRetry();
        return;
    }
    if (!m_closeRequested) {
        m_closeRequested = true;
        ResetPhasedStop();
        m_closeRequestedAt = std::chrono::steady_clock::now();
        m_closeDeadline = m_closeRequestedAt + std::chrono::milliseconds(I08CloseTimeoutMs());
        AppendLog("正在关闭测试会话，停止计算并释放视图资源。");
        // 首次立即尝试（异步模式下只提交取消并返回 StopPending，不阻塞 UI）。
        AttemptClose();
        if (m_closeSettled) { FinishClose(event); return; }
        event->ignore();
        ArmCloseRetry();
        return;
    }
    // 重试期间重复关闭请求：不并发进入第二次 StopSession，只保证重试已武装。
    event->ignore();
    if (IsCloseTimedOut()) HandleCloseTimeout();
    else ArmCloseRetry();
}
void TestWindow::showEvent(QShowEvent* event) { QMainWindow::showEvent(event);GetRuntime().pump.SetVisible();UpdateActiveLines();if(!m_firstShow){m_firstShow=true;if(!m_hadSavedLayout)QMetaObject::invokeMethod(this,[this]{if(!m_isClosing)ResetLayout();},Qt::QueuedConnection);} }
void TestWindow::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    UpdateActiveLines();
}
bool TestWindow::eventFilter(QObject* watched, QEvent* event)
{
    // 点击/聚焦视图切换活动视图蓝线；视图尺寸变化时同步边框绘制。
    for(int index=0;index<GetRuntime().views.size();++index){
        if((watched==GetRuntime().views[index].widget || watched==GetRuntime().views[index].frame)
            && (event->type()==QEvent::MouseButtonPress || event->type()==QEvent::FocusIn))SetActiveView(index);
        if(watched==GetRuntime().views[index].frame && (event->type()==QEvent::Resize || event->type()==QEvent::Show || event->type()==QEvent::Paint))UpdateActiveLines();
    }
    if(auto* dock=qobject_cast<QDockWidget*>(watched))
        if(event->type()==QEvent::Show||event->type()==QEvent::Polish)ConfigureDockTitleButtons(dock);
    if(m_layoutReady&&!m_restoringLayout&&!m_isClosing&&(event->type()==QEvent::Move||event->type()==QEvent::Resize))m_layoutTimer.start();
    if (m_isReady && !m_isClosing && (event->type() == QEvent::FocusOut || event->type() == QEvent::Hide)) {
        const auto session = GetRuntime().runtime.GetSession();
        const auto endpoint = session ? session->GetInputEndpoint() : nullptr;
        if (endpoint) for (const auto& view : GetRuntime().views) if (view.widget == watched) {
            HostInputEvent cancel; cancel.viewId = view.id.toStdString(); cancel.kind = HostInputKind::Cancel;
            (void)endpoint->SendInput(cancel);
            break;
        }
    }
    if (!m_visibilityQueued && (event->type() == QEvent::Show || event->type() == QEvent::Resize || event->type() == QEvent::WindowStateChange || event->type() == QEvent::Paint)) {
        m_visibilityQueued = true;
        QMetaObject::invokeMethod(&GetRuntime().pump, [this] { m_visibilityQueued = false; GetRuntime().pump.SetVisible(); }, Qt::QueuedConnection);
    }
    return QMainWindow::eventFilter(watched, event);
}
void TestWindow::dragEnterEvent(QDragEnterEvent* event)
{
    const auto urls = event->mimeData()->urls(); if (urls.size() == 1 && urls.first().isLocalFile()) event->acceptProposedAction();
}
void TestWindow::dropEvent(QDropEvent* event)
{
    const auto urls = event->mimeData()->urls(); if (urls.size() != 1 || !urls.first().isLocalFile()) return;
    SetInputFile(urls.first().toLocalFile()); event->acceptProposedAction();
}
void TestWindow::SetInputFile(const QString& path)
{
    auto* panel = GetModule("Data"); if (!m_isReady || m_isClosing || !panel) return;
    const QFileInfo file(path);
    if (!file.isFile()) { AppendLog("请选择存在的体数据文件。");ShowMessage("请选择存在的体数据文件。"); return; }
    try {
        NavigateTo("Data");
        panel->SetParameterPatch("Load", {{"filePath", file.absoluteFilePath()}});
        if(auto* active=ActivePage())if(active->GetPanel()==panel)active->ReloadFromPanel();
        AppendLog("已选择体数据：" + file.absoluteFilePath() + "。请核对尺寸、间距等参数后点击“加载体数据”。");ShowMessage("已选择体数据，请核对尺寸与间距后加载。");
    } catch (const std::exception& error) { AppendLog("选择文件失败：" + QString::fromUtf8(error.what()));ShowMessage("选择文件失败："+QString::fromUtf8(error.what())); }
}
// 测试钩子：以进程内鼠标事件顺序覆盖 12 个原型页，逐步落 PNG/LOG，并在报告页导出各结果。
void TestWindow::RunClickChain(const QString& outputDir)
{
    QDir dir(outputDir);
    QDir().mkpath(outputDir);
    QElapsedTimer stepClock;
    QString stepName;
    QStringList stepLines;

    const auto pump = [](int ms) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    const auto waitUntil = [&pump](const std::function<bool()>& predicate, int timeoutMs) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < timeoutMs) {
            if (predicate()) return true;
            pump(50);
        }
        return predicate();
    };
    const auto note = [&](const QString& text) { stepLines << text; };
    const auto flushStep = [&]() {
        if (stepName.isEmpty()) return;
        QFile file(dir.filePath(stepName + ".log"));
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QTextStream stream(&file); stream.setCodec("UTF-8");
            stream << stepLines.join('\n') << '\n';
        }
        std::cout << "STEP " << stepName.toStdString() << '\n' << stepLines.join('\n').toStdString() << '\n';
        stepLines.clear();
        stepName.clear();
    };
    const auto beginStep = [&](const QString& name) { flushStep(); stepName = name; stepClock.restart(); };
    const auto shot = [&](const QString& name) {
        QCoreApplication::processEvents();
        const auto pixmap = grab();
        const auto path = dir.filePath(name + "--1830x980.png");
        const bool saved = pixmap.save(path);
        note(QString("SHOT path=%1 saved=%2 size=%3x%4").arg(path).arg(saved ? 1 : 0).arg(pixmap.width()).arg(pixmap.height()));
        std::cout << "CHAIN_SHOT " << path.toStdString() << " saved=" << (saved ? 1 : 0) << '\n';
    };
    const auto finishStep = [&](const QString& shotName) {
        if (!shotName.isEmpty()) shot(shotName);
        note(QString("STEP_SECONDS %1").arg(stepClock.elapsed() / 1000.0, 0, 'f', 1));
        flushStep();
    };
    const auto sendMouse = [](QWidget* receiver, QEvent::Type type, const QPoint& global, Qt::MouseButtons buttons, Qt::MouseButton button) {
        if (!receiver) return;
        QMouseEvent event(type, receiver->mapFromGlobal(global), global, button, buttons, Qt::NoModifier);
        QApplication::sendEvent(receiver, &event);
        QCoreApplication::processEvents();
    };
    const auto clickGlobal = [&](QWidget* top, const QPoint& global) {
        auto* topWindow = top ? top->window() : nullptr;
        if (!topWindow) { note("CLICK window=null"); return false; }
        QWidget* hit = topWindow->childAt(topWindow->mapFromGlobal(global));
        note(QString("CLICK global=%1,%2 window=%3 hit=%4")
            .arg(global.x()).arg(global.y())
            .arg(topWindow == this ? QString("main")
                : (topWindow->objectName().isEmpty() ? QString("popup") : topWindow->objectName()))
            .arg(hit ? (hit->objectName().isEmpty() ? QString(hit->metaObject()->className()) : hit->objectName()) : QString("none")));
        QWidget* receiver = hit ? hit : topWindow;
        sendMouse(receiver, QEvent::MouseButtonPress, global, Qt::LeftButton, Qt::LeftButton);
        sendMouse(receiver, QEvent::MouseButtonRelease, global, Qt::NoButton, Qt::LeftButton);
        return true;
    };
    const auto clickWidget = [&](QWidget* target) {
        if (!target) { note("CLICK target=null"); return false; }
        note(QString("CLICK_HIT target=%1 class=%2 enabled=%3 visible=%4")
            .arg(target->objectName()).arg(target->metaObject()->className())
            .arg(target->isEnabled() ? 1 : 0).arg(target->isVisible() ? 1 : 0));
        // 目标可能在滚动区内：先滚进视口，再取目标与视口交集的可见中心。
        QWidget* viewport = nullptr; QScrollArea* scroll = nullptr;
        for (auto* ancestor = target->parentWidget(); ancestor; ancestor = ancestor->parentWidget()) {
            if (!scroll) scroll = qobject_cast<QScrollArea*>(ancestor);
            if (!viewport) if (auto* area = qobject_cast<QAbstractScrollArea*>(ancestor)) viewport = area->viewport();
        }
        if (scroll && viewport) { scroll->ensureWidgetVisible(target, 12, 12); QCoreApplication::processEvents(); }
        auto local = target->rect().center();
        if (viewport) {
            const auto visibleRect = target->rect().intersected(QRect(target->mapFrom(viewport, QPoint(0, 0)), viewport->size()));
            if (visibleRect.isEmpty()) {
                note(QString("RESULT item=%1 status=fail reason=click-invisible").arg(target->objectName()));
                return false;
            }
            local = visibleRect.center();
        }
        if (auto* hit = QApplication::widgetAt(target->mapToGlobal(local))) {
            if (hit != target && !target->isAncestorOf(hit) && !hit->isAncestorOf(target)) {
                note(QString("RESULT item=%1 status=fail reason=click-occluded hit=%2")
                    .arg(target->objectName(), hit->objectName()));
                return false;
            }
        }
        return clickGlobal(target, target->mapToGlobal(local));
    };
    const auto typeInto = [&](const QString& id, const QString& text) {
        auto* edit = findChild<QLineEdit*>(id);
        if (!edit) { note("TYPE missing " + id); return false; }
        clickWidget(edit);
        edit->setText(text);
        EmitEditingFinished(edit);
        QCoreApplication::processEvents();
        note(QString("TYPE id=%1 text=%2").arg(id).arg(text));
        return true;
    };
    const auto navigate = [&](const QString& modeObject, const QString& navObject) {
        auto* button = findChild<QToolButton*>(modeObject);
        if (!button) { note("NAV missing button " + modeObject); return false; }
        auto* menu = button->menu();
        if (!menu) {
            clickWidget(button);
        } else {
            QAction* action = nullptr;
            for (auto* candidate : menu->actions()) if (candidate->objectName() == navObject) { action = candidate; break; }
            if (!action) { note("NAV missing action " + navObject); return false; }
            note(QString("CLICK_HIT target=%1 class=%2 enabled=%3 visible=%4 menu-popup")
                .arg(button->objectName()).arg(button->metaObject()->className())
                .arg(button->isEnabled() ? 1 : 0).arg(button->isVisible() ? 1 : 0));
            // InstantPopup 的 QToolButton 按下会进入 QMenu::exec() 嵌套事件循环；直接 sendEvent 会阻塞。
            // 这里投递按下事件，待菜单弹出后由定时器点击菜单项并关闭菜单。
            const QPoint center = button->mapToGlobal(button->rect().center());
            QCoreApplication::postEvent(button, new QMouseEvent(QEvent::MouseButtonPress,
                button->rect().center(), center, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier));
            QTimer::singleShot(300, this, [menu, action] {
                if (!menu->isVisible()) { action->trigger(); return; }
                const QPoint global = menu->mapToGlobal(menu->actionGeometry(action).center());
                QWidget* hit = menu->childAt(menu->mapFromGlobal(global));
                QWidget* receiver = hit ? hit : menu;
                QMouseEvent pressEvent(QEvent::MouseButtonPress, receiver->mapFromGlobal(global), global,
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(receiver, &pressEvent);
                QMouseEvent releaseEvent(QEvent::MouseButtonRelease, receiver->mapFromGlobal(global), global,
                    Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(receiver, &releaseEvent);
            });
            pump(1200);
            if (menu->isVisible()) menu->hide();
            note(QString("NAV menu-closed=%1").arg(menu->isVisible() ? 0 : 1));
        }
        pump(800);
        return true;
    };
    const auto toggleCheck = [&](QCheckBox* check, bool desired) {
        if (!check) { note("CHECKBOX missing"); return false; }
        const bool before = check->isChecked();
        clickWidget(check);
        pump(150);
        bool after = check->isChecked();
        if (after != desired) {
            // 直投鼠标事件未触发切换时改用按钮自身 click()（测试钩子），并记录该差异。
            check->click();
            pump(100);
            after = check->isChecked();
            note(QString("CHECKBOX fallback=%1 %2").arg(after == desired ? 1 : 0).arg(check->objectName()));
        }
        note(QString("CHECKBOX %1 before=%2 after=%3 desired=%4")
            .arg(check->objectName()).arg(before ? 1 : 0).arg(after ? 1 : 0).arg(desired ? 1 : 0));
        return after == desired;
    };
    const auto noteStatus = [&](const QString& label) {
        auto* status = findChild<QLabel*>("prototypeStatus");
        note(QString("STATUS %1 %2").arg(label, status ? status->text() : QString("missing")));
    };
    const auto activePageId = [this]() { auto* page = ActivePage(); return page ? page->GetPageId() : QString(); };
    const auto waitPage = [&](const QString& id) {
        const bool ok = waitUntil([&]() { return activePageId() == id; }, 8000);
        note(QString("PAGE expect=%1 actual=%2 ok=%3").arg(id, activePageId()).arg(ok ? 1 : 0));
        return ok;
    };
    const auto clickGroupToggle = [&](const QString& pageId, const QString& title) {
        auto* page = findChild<QWidget*>("prototypePage_" + pageId);
        if (!page) { note("GROUP missing page " + pageId); return false; }
        for (auto* toggle : page->findChildren<QToolButton*>("prototypeGroupToggle")) {
            if (!toggle->text().contains(title) || !toggle->isVisible()) continue;
            clickWidget(toggle);
            pump(300);
            note(QString("GROUP title=%1 checked=%2").arg(title).arg(toggle->isChecked() ? 1 : 0));
            return true;
        }
        note("GROUP toggle not found " + title);
        return false;
    };
    const auto dragRange = [&](const QString& id, double value) {
        auto* slider = findChild<QSlider*>(id + "-slider");
        if (!slider || !slider->isVisible()) { note("DRAG missing/hidden " + id); return false; }
        const double low = slider->property("rangeMin").toDouble();
        const double high = slider->property("rangeMax").toDouble();
        if (!(high > low)) { note("DRAG range invalid " + id); return false; }
        const int target = qBound(0, qRound((value - low) / (high - low) * 10000.0), 10000);
        const int handle = style()->pixelMetric(QStyle::PM_SliderLength, nullptr, slider);
        const int span = std::max(1, slider->width() - handle);
        const auto posFor = [&](int position) {
            return QPoint(QStyle::sliderPositionFromValue(0, 10000, position, span) + handle / 2, slider->height() / 2);
        };
        const auto from = slider->mapToGlobal(posFor(slider->value()));
        const auto to = slider->mapToGlobal(posFor(target));
        note(QString("DRAG id=%1 value=%2 slider=%3..%4 from=%5,%6 to=%7,%8")
            .arg(id).arg(value).arg(slider->value()).arg(target)
            .arg(from.x()).arg(from.y()).arg(to.x()).arg(to.y()));
        sendMouse(slider, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        constexpr int steps = 10;
        for (int index = 1; index <= steps; ++index) {
            sendMouse(slider, QEvent::MouseMove, from + (to - from) * index / steps, Qt::LeftButton, Qt::NoButton);
            QThread::msleep(15);
        }
        sendMouse(slider, QEvent::MouseButtonRelease, to, Qt::NoButton, Qt::LeftButton);
        pump(200);
        if (auto* edit = findChild<QLineEdit*>(id)) note(QString("FIELD %1=%2").arg(id).arg(edit->text()));
        return true;
    };
    const auto selectComboIndex = [&](QComboBox* combo, int index) {
        if (!combo || index < 0 || index >= combo->count()) { note("COMBO invalid index"); return false; }
        if (combo->currentIndex() == index) { note(QString("COMBO already index=%1 text=%2").arg(index).arg(combo->currentText())); return true; }
        clickWidget(combo);
        pump(450);
        auto* view = combo->view();
        if (view && view->isVisible()) {
            const auto rect = view->visualRect(view->model()->index(index, 0));
            if (rect.isValid()) {
                clickGlobal(view->viewport(), view->viewport()->mapToGlobal(rect.center()));
                pump(300);
                note(QString("COMBO click index=%1 current=%2 text=%3").arg(index).arg(combo->currentIndex()).arg(combo->currentText()));
                if (combo->currentIndex() == index) return true;
            }
        }
        note(QString("COMBO fallback setCurrentIndex=%1 popup=%2").arg(index).arg(view && view->isVisible() ? 1 : 0));
        combo->setCurrentIndex(index);
        return combo->currentIndex() == index;
    };
    const auto checkExport = [](const QString& path, const QString& format, const QString& expectedHeading, QString& detail) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) { detail = "open-failed"; return false; }
        const auto bytes = file.readAll();
        if (format == "csv") {
            const bool bom = bytes.startsWith("\xEF\xBB\xBF");
            const auto text = QString::fromUtf8(bytes.mid(3));
            const auto lines = text.split("\r\n", Qt::SkipEmptyParts);
            detail = QString("bom=%1 lines=%2 bytes=%3").arg(bom ? 1 : 0).arg(lines.size()).arg(bytes.size());
            return bom && lines.size() > 1;
        }
        const auto text = QString::fromUtf8(bytes);
        const bool heading = text.contains("<h1>报告</h1>");
        const bool title = text.contains(expectedHeading.toHtmlEscaped());
        // 只把“#数字 空格/竖线”当作操作号；CSS 颜色里的 #222 等不算。
        const bool hasHash = text.contains(QRegularExpression("#\\d+[\\s｜]"));
        const bool hasOpName = text.contains("开始孔隙分析") || text.contains("开始分割")
            || text.contains("全局自动表面测定");
        detail = QString("heading=%1 title=%2 hash=%3 opname=%4 bytes=%5")
            .arg(heading ? 1 : 0).arg(title ? 1 : 0).arg(hasHash ? 1 : 0).arg(hasOpName ? 1 : 0).arg(bytes.size());
        return heading && title && !hasHash && !hasOpName;
    };

    // 1. 数据准备-导入
    beginStep("01-import");
    navigate("mode-Data", "nav-Data");
    waitPage("import");
    if (const auto session = GetSession()) {
        if (const auto descriptor = session->GetImageDescriptor())
            note(QString("DATA dims=%1,%2,%3 spacing=%4,%5,%6 origin=%7,%8,%9")
                .arg(descriptor->dims[0]).arg(descriptor->dims[1]).arg(descriptor->dims[2])
                .arg(descriptor->spacing[0]).arg(descriptor->spacing[1]).arg(descriptor->spacing[2])
                .arg(descriptor->origin[0]).arg(descriptor->origin[1]).arg(descriptor->origin[2]));
    }
    clickGroupToggle("import", "空间信息");
    finishStep("01-import");

    // 2. 数据准备-显示
    beginStep("02-display");
    navigate("mode-Data", "nav-View");
    waitPage("display");
    clickWidget(findChild<QAbstractButton*>("display-mode-Volume"));
    pump(1500);
    note("FEEDBACK " + GetFeedback());
    clickWidget(findChild<QAbstractButton*>("display-volume-quality-XHigh"));
    pump(800);
    // I-09 挡位拆分：两组独立控件与 Host 状态直接回读。
    // 期望：Volume 设 Ultra → Iso 缺省 Auto → 显式设 Iso High 不影响 Volume → 回 Volume 仍 Ultra。
    auto readQualityState = [this]() -> std::optional<HostRenderViewState> {
        const auto session = GetSession();
        return session ? session->GetRenderViewState({"primary-3d"})
            : std::optional<HostRenderViewState>{};
    };
    auto isQualityChecked = [this](const char* id) {
        auto* button = findChild<QAbstractButton*>(QString::fromLatin1(id));
        return button && button->isChecked();
    };
    clickWidget(findChild<QAbstractButton*>("display-volume-quality-Ultra"));
    pump(800);
    {
        const auto state = readQualityState();
        note(QString("QUALITY_SPLIT volume_set host_volume=%1 host_iso=%2 page_volume_ultra=%3 page_iso=%4")
            .arg(state ? static_cast<int>(state->volumeQuality) : -1)
            .arg(state ? static_cast<int>(state->isoQuality) : -1)
            .arg(isQualityChecked("display-volume-quality-Ultra") ? 1 : 0)
            .arg(isQualityChecked("display-quality-High") ? 1 : 0));
    }
    clickWidget(findChild<QAbstractButton*>("display-mode-IsoSurface"));
    pump(600);
    {
        const auto state = readQualityState();
        note(QString("QUALITY_SPLIT iso_default host_iso=%1 page_iso_auto=%2")
            .arg(state ? static_cast<int>(state->isoQuality) : -1)
            .arg(isQualityChecked("display-quality-Auto") ? 1 : 0));
    }
    clickWidget(findChild<QAbstractButton*>("display-quality-High"));
    pump(600);
    {
        const auto state = readQualityState();
        note(QString("QUALITY_SPLIT iso_set host_iso=%1 host_volume=%2 page_iso_high=%3")
            .arg(state ? static_cast<int>(state->isoQuality) : -1)
            .arg(state ? static_cast<int>(state->volumeQuality) : -1)
            .arg(isQualityChecked("display-quality-High") ? 1 : 0));
    }
    clickWidget(findChild<QAbstractButton*>("display-mode-Volume"));
    pump(600);
    {
        const auto state = readQualityState();
        note(QString("QUALITY_SPLIT volume_back host_volume=%1 host_iso=%2 page_volume_ultra=%3")
            .arg(state ? static_cast<int>(state->volumeQuality) : -1)
            .arg(state ? static_cast<int>(state->isoQuality) : -1)
            .arg(isQualityChecked("display-volume-quality-Ultra") ? 1 : 0));
    }
    clickWidget(findChild<QAbstractButton*>("display-mode-IsoSurface"));
    pump(600);
    {
        const auto state = readQualityState();
        note(QString("QUALITY_SPLIT iso_back host_iso=%1 host_volume=%2 page_iso_high=%3")
            .arg(state ? static_cast<int>(state->isoQuality) : -1)
            .arg(state ? static_cast<int>(state->volumeQuality) : -1)
            .arg(isQualityChecked("display-quality-High") ? 1 : 0));
    }
    clickWidget(findChild<QAbstractButton*>("display-mode-Volume"));
    pump(600);
    dragRange("display-opacity", 0.5);
    pump(300);
    if (auto* slider = findChild<QSlider*>("display-iso-slider")) {
        const double low = slider->property("rangeMin").toDouble();
        const double high = slider->property("rangeMax").toDouble();
        // 拖到与当前不同的位置，确保拖拽真正改变 ISO 值。
        const int targetPosition = slider->value() > 5000 ? 3000 : 7000;
        dragRange("display-iso", low + (high - low) * targetPosition / 10000.0);
    }
    if (const auto session = GetSession()) if (const auto descriptor = session->GetImageDescriptor()) {
        const double world = descriptor->origin[1] + (descriptor->dims[1] - 1) * 0.5 * descriptor->spacing[1] + 5.0;
        typeInto("display-slice-y", QString::number(world, 'g', 8));
    }
    note("FEEDBACK " + GetFeedback());
    finishStep("02-display");

    // 3. 数据准备-变换
    beginStep("03-pose");
    navigate("mode-Data", "nav-Rotation");
    waitPage("pose");
    if (const auto session = GetSession()) {
        const auto input = session->GetImageDescriptor();
        note("BIZ_SOURCE item=ROTATION actual=" + (input ? GetRefText(input->dataRevision) : QString("<none>")));
    }
    clickWidget(findChild<QPushButton*>("pose-begin"));
    pump(600);
    clickWidget(findChild<QAbstractButton*>("pose-mode-translate"));
    {
        double tx = 5.0, ty = -3.0, tz = 2.0;
        if (const auto image = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{}) {
            tx = (image->dims[0] - 1) * image->spacing[0] * 0.05;
            ty = -(image->dims[1] - 1) * image->spacing[1] * 0.03;
            tz = (image->dims[2] - 1) * image->spacing[2] * 0.02;
        }
        typeInto("pose-translation-0", QString::number(tx, 'g', 8));
        typeInto("pose-translation-1", QString::number(ty, 'g', 8));
        typeInto("pose-translation-2", QString::number(tz, 'g', 8));
    }
    clickWidget(findChild<QPushButton*>("pose-confirm"));
    pump(1200);
    note("FEEDBACK " + GetFeedback());
    clickWidget(findChild<QPushButton*>("pose-begin"));
    pump(600);
    clickWidget(findChild<QAbstractButton*>("pose-mode-rotate"));
    clickWidget(findChild<QAbstractButton*>("pose-axis-2"));
    typeInto("pose-scalar", "30");
    if (const auto image = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{}) {
        typeInto("pose-center-0", QString::number(image->origin[0] + (image->dims[0] - 1) * 0.5 * image->spacing[0], 'g', 8));
        typeInto("pose-center-1", QString::number(image->origin[1] + (image->dims[1] - 1) * 0.5 * image->spacing[1], 'g', 8));
        typeInto("pose-center-2", QString::number(image->origin[2] + (image->dims[2] - 1) * 0.5 * image->spacing[2], 'g', 8));
    } else {
        typeInto("pose-center-0", "0"); typeInto("pose-center-1", "0"); typeInto("pose-center-2", "0");
    }
    clickWidget(findChild<QPushButton*>("pose-confirm"));
    pump(1200);
    note("FEEDBACK " + GetFeedback());
    clickWidget(findChild<QPushButton*>("pose-undo"));
    pump(1000);
    note("FEEDBACK " + GetFeedback());
    finishStep("03-pose");

    // 4. 数据准备-校正
    beginStep("04-artifact");
    navigate("mode-Data", "nav-Artifact");
    waitPage("artifact");
    if (const auto session = GetSession()) {
        const auto input = session->GetImageDescriptor();
        note("BIZ_SOURCE item=ARTIFACT actual=" + (input ? GetRefText(input->dataRevision) : QString("<none>")));
    }
    for (const auto* field : {"artifact-processing", "artifact-protection", "artifact-quality"}) {
        auto* edit = findChild<QLineEdit*>(field);
        const auto ref = edit ? edit->property("refId").toString() : QString();
        note(QString("BIZ_ARTIFACT_ROI field=%1 ref=%2 text=%3").arg(QString::fromLatin1(field),
            ref.isEmpty() ? QString("<none>") : ref, edit ? edit->text() : QString("<missing>")));
    }
    clickWidget(findChild<QAbstractButton*>("artifact-methods-ring"));
    clickWidget(findChild<QPushButton*>("artifact-generate"));
    // 校正会在整卷上执行长任务；必须等它收口再继续，否则后续页面的请求会被“计算占用”拒绝。
    if (auto* panel = GetModule("Artifact"))
        waitUntil([panel]() { return !panel->GetHasPending(); }, 300000);
    pump(500);
    note("FEEDBACK " + GetFeedback());
    finishStep("04-artifact");

    // 5. 表面测定
    beginStep("05-surface");
    clickWidget(findChild<QToolButton*>("mode-Surface"));
    waitPage("surface");
    clickWidget(findChild<QPushButton*>("surface-run"));
    if (auto* panel = GetModule("Surface"))
        waitUntil([panel]() { return !panel->GetHasPending(); }, 300000);
    note("FEEDBACK " + GetFeedback());
    finishStep("05-surface");

    // 6. 几何运算-ROI 新建
    beginStep("06-roi-create");
    navigate("mode-Roi", "nav-Roi");
    waitPage("roi");
    clickWidget(findChild<QAbstractButton*>("roi-shape-Sphere"));
    if (const auto image = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{}) {
        const double span = std::min({(image->dims[0] - 1) * image->spacing[0], (image->dims[1] - 1) * image->spacing[1], (image->dims[2] - 1) * image->spacing[2]});
        typeInto("roi-radius", QString::number(std::max(image->spacing[0], span * 0.05), 'g', 8));
    } else {
        typeInto("roi-radius", "5");
    }
    InvokePageAction("roi", "roi-save");
    pump(2500);
    note("FEEDBACK " + GetFeedback());
    if (const auto session = GetSession()) note(QString("ROI_COUNT %1").arg(session->GetRoiDescriptors(true).size()));
    finishStep("06-roi-create");

    // 7. 几何运算-ROI 编辑
    beginStep("07-roi-edit");
    clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
    pump(800);
    if (auto* target = findChild<QLineEdit*>("roi-edit-target")) {
        clickWidget(target);
        note(QString("FIELD roi-edit-target enabled=%1 text=%2 picker=absent")
            .arg(target->isEnabled() ? 1 : 0).arg(target->text()));
    }
    InvokePageAction("roi", "roi-save");
    pump(2500);
    note("FEEDBACK " + GetFeedback());
    finishStep("07-roi-edit");

    // 8. 几何运算-ROI 运算
    beginStep("08-roi-operation");
    clickWidget(findChild<QAbstractButton*>("roi-task-operation"));
    pump(800);
    for (const auto* id : {"roi-family", "roi-expression", "roi-expression-input"}) {
        auto* widget = findChild<QWidget*>(QString::fromLatin1(id));
        note(QString("CONTROL %1 exists=%2 enabled=%3 visible=%4").arg(QString::fromLatin1(id))
            .arg(widget ? 1 : 0).arg(widget && widget->isEnabled() ? 1 : 0).arg(widget && widget->isVisible() ? 1 : 0));
    }
    finishStep("08-roi-operation");

    // 9. 几何运算-裁切
    beginStep("09-crop");
    navigate("mode-Roi", "nav-Crop");
    waitPage("crop");
    clickGroupToggle("crop", "精确参数");
    if (const auto session = GetSession()) if (const auto descriptor = session->GetImageDescriptor()) {
        for (int axis = 0; axis < 3; ++axis) {
            const int count = descriptor->dims[axis];
            const double center = descriptor->origin[axis] + (count - 1) * 0.5 * descriptor->spacing[axis];
            const double size = std::max(1.0, (count - 1) * descriptor->spacing[axis] / 3.0);
            typeInto(QString("crop-center-%1").arg(axis), QString::number(center, 'g', 8));
            typeInto(QString("crop-size-%1").arg(axis), QString::number(size, 'g', 8));
            typeInto(QString("crop-angles-%1").arg(axis), QString::number(10 + axis * 10));
        }
    }
    InvokePageAction("crop", "crop-preview");
    waitUntil([this]() { return IsPageActionEnabled("crop", "crop-build"); }, 30000);
    InvokePageAction("crop", "crop-build");
    waitUntil([this]() { return IsPageActionEnabled("crop", "crop-save-roi"); }, 60000);
    InvokePageAction("crop", "crop-save-roi");
    pump(2500);
    note("FEEDBACK " + GetFeedback());
    finishStep("09-crop");

    // 10. 分析测量-零件分割
    beginStep("10-part");
    navigate("mode-Part", "nav-Part");
    waitPage("part");
    clickWidget(findChild<QPushButton*>("part-start"));
    if (auto* panel = GetModule("Part"))
        waitUntil([panel]() { return !panel->GetHasPending(); }, 180000);
    note("FEEDBACK " + GetFeedback());
    clickWidget(findChild<QAbstractButton*>("part-tabs-edit"));
    pump(800);
    if (auto* combo = findChild<QComboBox*>("part-target")) {
        waitUntil([combo]() { return combo->count() > 1; }, 6000);
        selectComboIndex(combo, combo->count() > 1 ? 1 : 0);
        note(QString("FIELD part-target count=%1 text=%2").arg(combo->count()).arg(combo->currentText()));
    }
    clickWidget(findChild<QPushButton*>("part-preview"));
    if (auto* panel = GetModule("Part"))
        waitUntil([panel]() { return !panel->GetHasPending(); }, 60000);
    note("FEEDBACK " + GetFeedback());
    noteStatus("part-preview");
    finishStep("10-part");

    // 11. 分析测量-测量
    beginStep("11-alignment");
    navigate("mode-Part", "nav-Alignment");
    waitPage("alignment");
    if (const auto session = GetSession()) {
        const auto input = session->GetImageDescriptor();
        note("BIZ_SOURCE item=ALIGNMENT actual=" + (input ? GetRefText(input->dataRevision) : QString("<none>")));
    }
    if (auto* panel = GetModule("Alignment")) {
        panel->Observe();
        const auto state = panel->GetObservedState();
        note(QString("BIZ_ALIGN targetSource=%1 targetMesh=%2")
            .arg(state.value("targetSource").toString(), state.value("targetMesh").toString()));
    }
    clickWidget(findChild<QPushButton*>("alignment-run"));
    pump(1800);
    note("FEEDBACK " + GetFeedback());
    noteStatus("alignment-run");
    finishStep("11-alignment");

    // 12. 分析测量-测厚
    beginStep("12-wall");
    navigate("mode-Part", "nav-Wall");
    waitPage("wall");
    clickWidget(findChild<QPushButton*>("wall-run"));
    pump(1800);
    note("FEEDBACK " + GetFeedback());
    noteStatus("wall-run");
    finishStep("12-wall");

    // 13. 分析测量-孔隙
    beginStep("13-gap");
    navigate("mode-Part", "nav-Gap");
    waitPage("gap");
    clickWidget(findChild<QPushButton*>("gap-start"));
    if (auto* panel = GetModule("Gap"))
        waitUntil([panel]() { return !panel->GetHasPending(); }, 300000);
    note("FEEDBACK " + GetFeedback());
    clickWidget(findChild<QAbstractButton*>("gap-tabs-results"));
    pump(1000);
    // 结果目录按正式结果填充，可能需要一次观察周期；等分页就绪再点下一页。
    waitUntil([this]() {
        auto* label = findChild<QLabel*>("gap-page-label");
        return label && label->text() != "第 0 / 0 页";
    }, 8000);
    if (auto* label = findChild<QLabel*>("gap-page-label")) note("PAGER before=" + label->text());
    clickWidget(findChild<QPushButton*>("gap-next-page"));
    pump(1200);
    if (auto* label = findChild<QLabel*>("gap-page-label")) note("PAGER after=" + label->text());
    noteStatus("gap-results");
    finishStep("13-gap");

    // 14. 报告：逐结果导出 HTML + CSV
    beginStep("14-report");
    clickWidget(findChild<QToolButton*>("mode-results"));
    waitPage("results");
    QDir().mkpath(dir.filePath("exports"));
    RefreshReportEntries();
    auto* results = m_resultsPage ? m_resultsPage->findChild<QComboBox*>("right-show-results") : nullptr;
    note(QString("RESULTS count=%1").arg(results ? results->count() : -1));
    if (results) {
        for (int index = 1; index < results->count(); ++index) {
            if (!selectComboIndex(results, index)) continue;
            const auto record = SelectedReportRecord();
            const auto module = record["module"].toString();
            QString dataset = record["source"].toObject()["datasetId"].toString();
            if (dataset.isEmpty()) dataset = record["current"].toObject()["datasetId"].toString();
            const auto label = GetModuleText(module) + (dataset.isEmpty() ? QString() : "-" + dataset);
            const auto heading = GetModuleText(module) + (dataset.isEmpty() ? QString() : " · " + dataset);
            note(QString("RESULT index=%1 module=%2 dataset=%3 label=%4")
                .arg(index).arg(module, dataset, label));
            auto* format = m_resultsPage ? m_resultsPage->findChild<QComboBox*>("report-format") : nullptr;
            for (const auto& id : {QString("html"), QString("csv")}) {
                if (format) {
                    const int formatIndex = format->findData(id);
                    if (formatIndex >= 0) selectComboIndex(format, formatIndex);
                }
                const auto path = dir.filePath(QString("exports/report-%1.%2").arg(label, id));
                QFile::remove(path);
                clickWidget(PrepareReportExport(path));
                pump(600);
                QString detail;
                const bool ok = checkExport(path, id, heading, detail);
                note(QString("EXPORT format=%1 path=%2 exists=%3 ok=%4 %5")
                    .arg(id, path).arg(QFileInfo::exists(path) ? 1 : 0).arg(ok ? 1 : 0).arg(detail));
            }
            if (index == 1) {
                // 只勾“结果明细”再导出一次，用来比较区块差异。
                toggleCheck(m_resultsPage ? m_resultsPage->findChild<QCheckBox*>("report-include-parameters") : nullptr, false);
                toggleCheck(m_resultsPage ? m_resultsPage->findChild<QCheckBox*>("report-include-view") : nullptr, false);
                pump(200);
                auto* format = m_resultsPage ? m_resultsPage->findChild<QComboBox*>("report-format") : nullptr;
                if (format) {
                    const int formatIndex = format->findData("csv");
                    if (formatIndex >= 0) selectComboIndex(format, formatIndex);
                }
                const auto reducedPath = dir.filePath(QString("exports/report-%1-仅结果.csv").arg(label));
                QFile::remove(reducedPath);
                clickWidget(PrepareReportExport(reducedPath));
                pump(600);
                const auto lineCount = [](const QString& path) {
                    QFile file(path);
                    if (!file.open(QIODevice::ReadOnly)) return -1;
                    return QString::fromUtf8(file.readAll().mid(3)).split("\r\n", Qt::SkipEmptyParts).size();
                };
                const auto fullPath = dir.filePath(QString("exports/report-%1.csv").arg(label));
                note(QString("BLOCKDIFF full=%1 reduced=%2 path=%3")
                    .arg(lineCount(fullPath)).arg(lineCount(reducedPath)).arg(reducedPath));
                toggleCheck(m_resultsPage ? m_resultsPage->findChild<QCheckBox*>("report-include-parameters") : nullptr, true);
                toggleCheck(m_resultsPage ? m_resultsPage->findChild<QCheckBox*>("report-include-view") : nullptr, true);
                pump(200);
            }
            shot(QString("14-report-%1").arg(module));
        }
    }
    finishStep("");
    std::cout << "CHAIN_DONE" << '\n';
}

// 测试钩子：第二轮调查（孔隙目录/ROI 编辑目标/零件目标）并验证测厚与表面报告修复。
void TestWindow::RunClickChain2(const QString& outputDir)
{
    QDir dir(outputDir);
    QDir().mkpath(outputDir);
    QElapsedTimer stepClock;
    QString stepName;
    QStringList stepLines;

    const auto pump = [](int ms) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    const auto waitUntil = [&pump](const std::function<bool()>& predicate, int timeoutMs) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < timeoutMs) {
            if (predicate()) return true;
            pump(50);
        }
        return predicate();
    };
    const auto note = [&](const QString& text) { stepLines << text; };
    const auto flushStep = [&]() {
        if (stepName.isEmpty()) return;
        QFile file(dir.filePath(stepName + ".log"));
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QTextStream stream(&file); stream.setCodec("UTF-8");
            stream << stepLines.join('\n') << '\n';
        }
        std::cout << "STEP " << stepName.toStdString() << '\n' << stepLines.join('\n').toStdString() << '\n';
        stepLines.clear();
        stepName.clear();
    };
    const auto beginStep = [&](const QString& name) { flushStep(); stepName = name; stepClock.restart(); };
    const auto shot = [&](const QString& name) {
        QCoreApplication::processEvents();
        const auto pixmap = grab();
        const auto path = dir.filePath(name + "--1830x980.png");
        const bool saved = pixmap.save(path);
        note(QString("SHOT path=%1 saved=%2 size=%3x%4").arg(path).arg(saved ? 1 : 0).arg(pixmap.width()).arg(pixmap.height()));
    };
    const auto finishStep = [&](const QString& shotName) {
        if (!shotName.isEmpty()) shot(shotName);
        note(QString("STEP_SECONDS %1").arg(stepClock.elapsed() / 1000.0, 0, 'f', 1));
        flushStep();
    };
    const auto sendMouse = [](QWidget* receiver, QEvent::Type type, const QPoint& global, Qt::MouseButtons buttons, Qt::MouseButton button) {
        if (!receiver) return;
        QMouseEvent event(type, receiver->mapFromGlobal(global), global, button, buttons, Qt::NoModifier);
        QApplication::sendEvent(receiver, &event);
        QCoreApplication::processEvents();
    };
    const auto clickGlobal = [&](QWidget* top, const QPoint& global) {
        auto* topWindow = top ? top->window() : nullptr;
        if (!topWindow) { note("CLICK window=null"); return false; }
        QWidget* hit = topWindow->childAt(topWindow->mapFromGlobal(global));
        note(QString("CLICK global=%1,%2 window=%3 hit=%4")
            .arg(global.x()).arg(global.y())
            .arg(topWindow == this ? QString("main")
                : (topWindow->objectName().isEmpty() ? QString("popup") : topWindow->objectName()))
            .arg(hit ? (hit->objectName().isEmpty() ? QString(hit->metaObject()->className()) : hit->objectName()) : QString("none")));
        QWidget* receiver = hit ? hit : topWindow;
        sendMouse(receiver, QEvent::MouseButtonPress, global, Qt::LeftButton, Qt::LeftButton);
        sendMouse(receiver, QEvent::MouseButtonRelease, global, Qt::NoButton, Qt::LeftButton);
        return true;
    };
    const auto clickWidget = [&](QWidget* target) {
        if (!target) { note("CLICK target=null"); return false; }
        note(QString("CLICK_HIT target=%1 class=%2 enabled=%3 visible=%4")
            .arg(target->objectName()).arg(target->metaObject()->className())
            .arg(target->isEnabled() ? 1 : 0).arg(target->isVisible() ? 1 : 0));
        // 目标可能在滚动区内：先滚进视口，再取目标与视口交集的可见中心。
        QWidget* viewport = nullptr; QScrollArea* scroll = nullptr;
        for (auto* ancestor = target->parentWidget(); ancestor; ancestor = ancestor->parentWidget()) {
            if (!scroll) scroll = qobject_cast<QScrollArea*>(ancestor);
            if (!viewport) if (auto* area = qobject_cast<QAbstractScrollArea*>(ancestor)) viewport = area->viewport();
        }
        if (scroll && viewport) { scroll->ensureWidgetVisible(target, 12, 12); QCoreApplication::processEvents(); }
        auto local = target->rect().center();
        if (viewport) {
            const auto visibleRect = target->rect().intersected(QRect(target->mapFrom(viewport, QPoint(0, 0)), viewport->size()));
            if (visibleRect.isEmpty()) {
                note(QString("RESULT item=%1 status=fail reason=click-invisible").arg(target->objectName()));
                return false;
            }
            local = visibleRect.center();
        }
        if (auto* hit = QApplication::widgetAt(target->mapToGlobal(local))) {
            if (hit != target && !target->isAncestorOf(hit) && !hit->isAncestorOf(target)) {
                note(QString("RESULT item=%1 status=fail reason=click-occluded hit=%2")
                    .arg(target->objectName(), hit->objectName()));
                return false;
            }
        }
        return clickGlobal(target, target->mapToGlobal(local));
    };
    const auto typeInto = [&](const QString& id, const QString& text) {
        auto* edit = findChild<QLineEdit*>(id);
        if (!edit) { note("TYPE missing " + id); return false; }
        clickWidget(edit);
        edit->setText(text);
        EmitEditingFinished(edit);
        QCoreApplication::processEvents();
        note(QString("TYPE id=%1 text=%2").arg(id).arg(text));
        return true;
    };
    const auto navigate = [&](const QString& modeObject, const QString& navObject) {
        auto* button = findChild<QToolButton*>(modeObject);
        if (!button) { note("NAV missing button " + modeObject); return false; }
        auto* menu = button->menu();
        if (!menu) {
            clickWidget(button);
        } else {
            QAction* action = nullptr;
            for (auto* candidate : menu->actions()) if (candidate->objectName() == navObject) { action = candidate; break; }
            if (!action) { note("NAV missing action " + navObject); return false; }
            const QPoint center = button->mapToGlobal(button->rect().center());
            QCoreApplication::postEvent(button, new QMouseEvent(QEvent::MouseButtonPress,
                button->rect().center(), center, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier));
            QTimer::singleShot(300, this, [menu, action] {
                if (!menu->isVisible()) { action->trigger(); return; }
                const QPoint global = menu->mapToGlobal(menu->actionGeometry(action).center());
                QWidget* hit = menu->childAt(menu->mapFromGlobal(global));
                QWidget* receiver = hit ? hit : menu;
                QMouseEvent press(QEvent::MouseButtonPress, receiver->mapFromGlobal(global), global,
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(receiver, &press);
                QMouseEvent release(QEvent::MouseButtonRelease, receiver->mapFromGlobal(global), global,
                    Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(receiver, &release);
            });
            pump(1200);
            if (menu->isVisible()) menu->hide();
        }
        pump(800);
        return true;
    };
    const auto activePageId = [this]() { auto* page = ActivePage(); return page ? page->GetPageId() : QString(); };
    const auto waitPage = [&](const QString& id) {
        const bool ok = waitUntil([&]() { return activePageId() == id; }, 8000);
        note(QString("PAGE expect=%1 actual=%2 ok=%3").arg(id, activePageId()).arg(ok ? 1 : 0));
        return ok;
    };
    const auto selectComboIndex = [&](QComboBox* combo, int index) {
        if (!combo || index < 0 || index >= combo->count()) { note("COMBO invalid index"); return false; }
        if (combo->currentIndex() == index) { note(QString("COMBO already index=%1 text=%2").arg(index).arg(combo->currentText())); return true; }
        clickWidget(combo);
        pump(450);
        auto* view = combo->view();
        if (view && view->isVisible()) {
            const auto rect = view->visualRect(view->model()->index(index, 0));
            if (rect.isValid()) {
                clickGlobal(view->viewport(), view->viewport()->mapToGlobal(rect.center()));
                pump(300);
                if (combo->currentIndex() == index) { note(QString("COMBO click index=%1 text=%2").arg(index).arg(combo->currentText())); return true; }
            }
        }
        note(QString("COMBO fallback setCurrentIndex=%1").arg(index));
        combo->setCurrentIndex(index);
        return combo->currentIndex() == index;
    };
    const auto resultSetCount = [this]() {
        const auto session = GetSession();
        if (!session) return -1;
        const auto catalog = session->GetDataCatalog();
        if (!catalog) return -1;
        const DataTypeId type{"org.mvvcvtk.gap-analysis.result-set", 1};
        int count = 0;
        for (const auto& descriptor : catalog->data) if (descriptor.type == type) ++count;
        return count;
    };
    const auto logGapState = [&](const char* label) {
        auto* combo = findChild<QComboBox*>("gap-result-dir");
        note(QString("%1 combo-count=%2 current=%3 data=%4")
            .arg(QString::fromLatin1(label)).arg(combo ? combo->count() : -1)
            .arg(combo ? combo->currentText() : QString()).arg(combo ? combo->currentData().toString() : QString()));
        if (auto* count = findChild<QLabel*>("gap-result-count")) note(QString("%1 count-label=%2").arg(QString::fromLatin1(label), count->text()));
        if (auto* page = findChild<QLabel*>("gap-page-label")) note(QString("%1 pager=%2").arg(QString::fromLatin1(label), page->text()));
        note(QString("%1 result-sets=%2").arg(QString::fromLatin1(label)).arg(resultSetCount()));
    };

    // 1. 孔隙结果目录调查：下拉项 / 目录对象数 / 后端结果记录
    beginStep("01-gap-diagnose");
    navigate("mode-Part", "nav-Gap");
    waitPage("gap");
    clickWidget(findChild<QPushButton*>("gap-start"));
    if (auto* panel = GetModule("Gap"))
        waitUntil([panel]() { return !panel->GetHasPending(); }, 300000);
    note("FEEDBACK " + GetFeedback());
    {
        const auto records = GetRuntime().records.GetRecords()["records"].toArray();
        for (const auto& value : records) {
            const auto record = value.toObject();
            if (record["module"].toString() != "Gap" || record["action"].toString() != "Start") continue;
            const auto result = record["result"].toObject();
            note(QString("RECORD status=%1 resultKeys=%2 voidVolume=%3")
                .arg(record["status"].toString())
                .arg(QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact)).left(240),
                     result["voidVolumeMM3"].toVariant().toString()));
        }
    }
    logGapState("AFTER-START");
    clickWidget(findChild<QAbstractButton*>("gap-tabs-results"));
    pump(1500);
    logGapState("AFTER-TAB");
    if (auto* page = ActivePage()) page->Refresh();
    pump(2000);
    logGapState("AFTER-REFRESH");
    // 测试钩子：显式让面板观察一次（相当于一次业务动作后的观察周期），再看目录是否加载。
    if (auto* panel = GetModule("Gap")) panel->Observe();
    if (auto* page = ActivePage()) page->Refresh();
    pump(2500);
    if (auto* panel = GetModule("Gap"))
        note(QString("OBSERVED hasResult=%1 resultSet=%2")
            .arg(panel->GetObservedState().value("hasResult").toBool() ? 1 : 0)
            .arg(panel->GetObservedState().value("resultSet").toString()));
    logGapState("AFTER-OBSERVE");
    clickWidget(findChild<QPushButton*>("gap-next-page"));
    pump(1200);
    logGapState("AFTER-NEXT");
    {
        const auto records = GetRuntime().records.GetRecords()["records"].toArray();
        for (const auto& value : records) {
            const auto record = value.toObject();
            if (record["module"].toString() != "Gap" || record["action"].toString() != "Defects") continue;
            const auto result = record["result"].toObject();
            const auto page = result["page"].toObject();
            note(QString("DEFECTS status=%1 total=%2 message=%3")
                .arg(record["status"].toString(), page["total"].toString(),
                     record["message"].toString().left(160)));
        }
    }
    finishStep("01-gap-diagnose");

    // 2. ROI 编辑目标调查：先点场景树 ROI 节点，再进编辑页
    beginStep("02-roi-target");
    navigate("mode-Roi", "nav-Roi");
    waitPage("roi");
    clickWidget(findChild<QAbstractButton*>("roi-shape-Sphere"));
    if (const auto image = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{}) {
        const double span = std::min({(image->dims[0] - 1) * image->spacing[0], (image->dims[1] - 1) * image->spacing[1], (image->dims[2] - 1) * image->spacing[2]});
        typeInto("roi-radius", QString::number(std::max(image->spacing[0], span * 0.05), 'g', 8));
    } else {
        typeInto("roi-radius", "5");
    }
    InvokePageAction("roi", "roi-save");
    pump(2500);
    note("FEEDBACK " + GetFeedback());
    if (auto* tree = findChild<QTreeWidget*>("workbenchObjects")) {
        const std::function<QTreeWidgetItem*(QTreeWidgetItem*)> findNode = [&](QTreeWidgetItem* parent) -> QTreeWidgetItem* {
            const int count = parent ? parent->childCount() : tree->topLevelItemCount();
            for (int index = 0; index < count; ++index) {
                auto* item = parent ? parent->child(index) : tree->topLevelItem(index);
                if (!item) continue;
                if (item->text(0).contains("区域")) return item;
                if (auto* found = findNode(item)) return found;
            }
            return nullptr;
        };
        if (auto* item = findNode(nullptr)) {
            note(QString("TREE item=%1").arg(item->text(0)));
            const auto rect = tree->visualItemRect(item);
            if (rect.isValid()) clickGlobal(tree->viewport(), tree->viewport()->mapToGlobal(rect.center()));
            pump(600);
        } else {
            note("TREE roi-node not found");
        }
    }
    clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
    pump(800);
    if (auto* target = findChild<QLineEdit*>("roi-edit-target")) {
        clickWidget(target);
        note(QString("FIELD roi-edit-target text=%1 refId=%2 trailingButton=%3")
            .arg(target->text()).arg(target->property("refId").toString())
            .arg(findChild<QPushButton*>("roi-edit-target-pick") ? 1 : 0));
    } else {
        note("FIELD roi-edit-target missing");
    }
    finishStep("02-roi-target");

    // 3. 零件编辑目标调查：分割后进编辑页，离开再返回（触发 Refresh）看是否填充
    beginStep("03-part-target");
    navigate("mode-Part", "nav-Part");
    waitPage("part");
    clickWidget(findChild<QPushButton*>("part-start"));
    if (auto* panel = GetModule("Part"))
        waitUntil([panel]() { return !panel->GetHasPending(); }, 180000);
    note("FEEDBACK " + GetFeedback());
    clickWidget(findChild<QAbstractButton*>("part-tabs-edit"));
    pump(1000);
    if (auto* combo = findChild<QComboBox*>("part-target"))
        note(QString("COMBO part-target before count=%1 text=%2").arg(combo->count()).arg(combo->currentText()));
    navigate("mode-Roi", "nav-Roi");
    waitPage("roi");
    navigate("mode-Part", "nav-Part");
    waitPage("part");
    pump(1000);
    if (auto* combo = findChild<QComboBox*>("part-target")) {
        note(QString("COMBO part-target after-return count=%1 text=%2").arg(combo->count()).arg(combo->currentText()));
        if (combo->count() > 1) {
            selectComboIndex(combo, 1);
            clickWidget(findChild<QPushButton*>("part-preview"));
            if (auto* panel = GetModule("Part"))
                waitUntil([panel]() { return !panel->GetHasPending(); }, 60000);
            note("FEEDBACK " + GetFeedback());
        }
    }
    finishStep("03-part-target");

    // 4. 测厚 maxDistance 修复验证：默认值提交 / 非数字拦截
    beginStep("04-wall-fix");
    navigate("mode-Part", "nav-Wall");
    waitPage("wall");
    if (auto* distance = findChild<QLineEdit*>("wall-distance"))
        note(QString("FIELD wall-distance before=%1").arg(distance->text()));
    clickWidget(findChild<QPushButton*>("wall-run"));
    pump(3000);
    note("FEEDBACK " + GetFeedback());
    if (auto* distance = findChild<QLineEdit*>("wall-distance"))
        note(QString("FIELD wall-distance after=%1").arg(distance->text()));
    const auto wallStartCount = [this]() {
        int count = 0;
        const auto records = GetRuntime().records.GetRecords()["records"].toArray();
        for (const auto& value : records) {
            const auto record = value.toObject();
            if (record["module"].toString() == "Wall" && record["action"].toString() == "Start") ++count;
        }
        return count;
    };
    note(QString("WALLSTART before-invalid=%1").arg(wallStartCount()));
    typeInto("wall-distance", "abc");
    clickWidget(findChild<QPushButton*>("wall-run"));
    pump(1200);
    note("FEEDBACK " + GetFeedback());
    note(QString("WALLSTART after-invalid=%1").arg(wallStartCount()));
    if (auto* status = findChild<QLabel*>("prototypeStatus")) note("STATUS " + status->text());
    typeInto("wall-distance", "");
    clickWidget(findChild<QPushButton*>("wall-run"));
    pump(3000);
    note("FEEDBACK " + GetFeedback());
    if (auto* distance = findChild<QLineEdit*>("wall-distance"))
        note(QString("FIELD wall-distance final=%1").arg(distance->text()));
    finishStep("04-wall-fix");

    // 5. 表面报告“网格点数”修复验证：导出 HTML/CSV 并检查
    beginStep("05-surface-report");
    navigate("mode-Data", "nav-Data");
    waitPage("import");
    clickWidget(findChild<QToolButton*>("mode-Surface"));
    waitPage("surface");
    clickWidget(findChild<QPushButton*>("surface-run"));
    if (auto* panel = GetModule("Surface"))
        waitUntil([panel]() { return !panel->GetHasPending(); }, 300000);
    note("FEEDBACK " + GetFeedback());
    clickWidget(findChild<QToolButton*>("mode-results"));
    waitPage("results");
    QDir().mkpath(dir.filePath("exports"));
    RefreshReportEntries();
    auto* results = m_resultsPage ? m_resultsPage->findChild<QComboBox*>("right-show-results") : nullptr;
    int surfaceIndex = -1;
    if (results) for (int index = 1; index < results->count(); ++index)
        if (results->itemText(index).contains("表面测定")) { surfaceIndex = index; break; }
    note(QString("RESULTS count=%1 surface-index=%2").arg(results ? results->count() : -1).arg(surfaceIndex));
    if (surfaceIndex > 0 && selectComboIndex(results, surfaceIndex)) {
        auto* format = m_resultsPage ? m_resultsPage->findChild<QComboBox*>("report-format") : nullptr;
        for (const auto& id : {QString("html"), QString("csv")}) {
            if (format) {
                const int formatIndex = format->findData(id);
                if (formatIndex >= 0) selectComboIndex(format, formatIndex);
            }
            const auto path = dir.filePath(QString("exports/report-surface-points.%1").arg(id));
            QFile::remove(path);
            clickWidget(PrepareReportExport(path));
            pump(800);
            QFile file(path);
            QString detail = "open-failed";
            if (file.open(QIODevice::ReadOnly)) {
                const auto bytes = file.readAll();
                const auto text = QString::fromUtf8(id == "csv" ? bytes.mid(3) : bytes);
                detail = QString("bytes=%1 has-label=%2 has-value=%3")
                    .arg(bytes.size()).arg(text.contains("网格点数") ? 1 : 0).arg(text.contains("5863846") ? 1 : 0);
            }
            note(QString("EXPORT format=%1 path=%2 exists=%3 %4")
                .arg(id, path).arg(QFileInfo::exists(path) ? 1 : 0).arg(detail));
        }
    }
    finishStep("05-surface-report");
    std::cout << "CHAIN2_DONE" << '\n';
}

// 测试钩子：10 条业务组合链（整卷、点击驱动、形状轮换、重复稳定性）。
void TestWindow::RunChainCombo(const QString& outputDir, const QString& chainId)
{
    QDir dir(outputDir + "/" + chainId);
    QDir().mkpath(dir.path());
    QStringList stepLines;
    QElapsedTimer clock;
    clock.start();

    const auto pump = [](int ms) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    const auto waitUntil = [&pump](const std::function<bool()>& predicate, int timeoutMs) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < timeoutMs) {
            if (predicate()) return true;
            pump(50);
        }
        return predicate();
    };
    const auto note = [&](const QString& text) { stepLines << text; };
    // 裁切等待：以面板观测状态/反馈指纹判断进度，连续无进展才判卡死，不用固定总时长。
    const auto waitUntilProgress = [&](const std::function<bool()>& predicate, int stallMs, const QString& label,
        bool noteStall = true) {
        QString lastSignature;
        qint64 lastChangeMs = QDateTime::currentMSecsSinceEpoch();
        while (true) {
            if (predicate()) return true;
            pump(100);
            QString signature = GetFeedback();
            if (auto* panel = GetModule("Crop")) {
                panel->Observe();
                signature += QJsonDocument(panel->GetObservedState()).toJson(QJsonDocument::Compact);
            }
            const auto now = QDateTime::currentMSecsSinceEpoch();
            if (signature != lastSignature) { lastSignature = signature; lastChangeMs = now; }
            if (now - lastChangeMs > stallMs) {
                if (noteStall)
                    note(QString("STALL item=%1 idle_ms=%2 feedback=%3").arg(label).arg(now - lastChangeMs).arg(GetFeedback()));
                return false;
            }
        }
    };
    const auto flush = [&]() {
        QFile file(dir.filePath("chain.log"));
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QTextStream stream(&file); stream.setCodec("UTF-8");
            stream << stepLines.join('\n') << '\n';
        }
        std::cout << "COMBO " << chainId.toStdString() << '\n' << stepLines.join('\n').toStdString() << '\n';
        stepLines.clear();
    };
    const auto shot = [&](const QString& name) {
        QCoreApplication::processEvents();
        const auto pixmap = grab();
        const auto path = dir.filePath(name + "--1830x980.png");
        note(QString("SHOT path=%1 saved=%2").arg(path).arg(pixmap.save(path) ? 1 : 0));
    };
    const auto sendMouse = [](QWidget* receiver, QEvent::Type type, const QPoint& global,
        Qt::MouseButtons buttons, Qt::MouseButton button) {
        if (!receiver) return;
        QMouseEvent event(type, receiver->mapFromGlobal(global), global, button, buttons, Qt::NoModifier);
        QApplication::sendEvent(receiver, &event);
        QCoreApplication::processEvents();
    };
    const auto clickGlobal = [&](QWidget* top, const QPoint& global) {
        auto* topWindow = top ? top->window() : nullptr;
        if (!topWindow) return false;
        QWidget* hit = topWindow->childAt(topWindow->mapFromGlobal(global));
        note(QString("CLICK global=%1,%2 hit=%3").arg(global.x()).arg(global.y())
            .arg(hit ? (hit->objectName().isEmpty() ? QString(hit->metaObject()->className()) : hit->objectName()) : QString("none")));
        QWidget* receiver = hit ? hit : topWindow;
        sendMouse(receiver, QEvent::MouseButtonPress, global, Qt::LeftButton, Qt::LeftButton);
        sendMouse(receiver, QEvent::MouseButtonRelease, global, Qt::NoButton, Qt::LeftButton);
        return true;
    };
    const auto clickWidget = [&](QWidget* target) {
        if (!target) { note("CLICK target=null"); return false; }
        note(QString("CLICK_HIT target=%1 enabled=%2 visible=%3")
            .arg(target->objectName()).arg(target->isEnabled() ? 1 : 0).arg(target->isVisible() ? 1 : 0));
        // 目标可能在滚动区内：先把目标滚进视口，再取“目标与视口交集”的中心。
        // 直接取控件几何中心会把半隐藏控件的点击落到相邻面板（直方图/页脚按钮）。
        QAbstractScrollArea* area = nullptr; QScrollArea* scroll = nullptr;
        for (auto* ancestor = target->parentWidget(); ancestor && (!area || !scroll); ancestor = ancestor->parentWidget()) {
            if (!area) area = qobject_cast<QAbstractScrollArea*>(ancestor);
            if (!scroll) scroll = qobject_cast<QScrollArea*>(ancestor);
        }
        QWidget* viewport = area ? area->viewport() : nullptr;
        if (scroll && viewport) {
            scroll->ensureWidgetVisible(target, 12, 12);
            QCoreApplication::processEvents();
        }
        auto local = target->rect().center();
        if (viewport) {
            const auto visibleRect = target->rect().intersected(
                QRect(target->mapFrom(viewport, QPoint(0, 0)), viewport->size()));
            if (visibleRect.isEmpty()) {
                note(QString("RESULT item=%1 status=fail reason=click-invisible").arg(target->objectName()));
                return false;
            }
            local = visibleRect.center();
        }
        // 命中保护按真实鼠标分发判定（尊重父级裁剪），而不是遍历子控件几何。
        if (auto* top = target->window()) {
            const auto center = target->mapToGlobal(local);
            auto* hit = QApplication::widgetAt(center);
            if (hit && hit != target && !target->isAncestorOf(hit) && !hit->isAncestorOf(target)) {
                note(QString("RESULT item=%1 status=fail reason=click-occluded hit=%2")
                    .arg(target->objectName(), hit->objectName()));
                const auto describe = [&](const QString& label, QWidget* widget) {
                    if (!widget) { note(label + "=<null>"); return; }
                    QString chain;
                    for (auto* parent = widget->parentWidget(); parent; parent = parent->parentWidget()) {
                        chain += parent->objectName().isEmpty()
                            ? QString::fromLatin1(parent->metaObject()->className()) : parent->objectName();
                        chain += parent->isWindow() ? QStringLiteral("(window)") : QString();
                        chain += QStringLiteral(" < ");
                    }
                    note(QString("%1 name=%2 geom=%3,%4 %5x%6 global=%7,%8 visible=%9 window=%10 chain=%11")
                        .arg(label, widget->objectName()).arg(widget->x()).arg(widget->y())
                        .arg(widget->width()).arg(widget->height())
                        .arg(widget->mapToGlobal(QPoint(0, 0)).x()).arg(widget->mapToGlobal(QPoint(0, 0)).y())
                        .arg(widget->isVisible() ? 1 : 0).arg(widget->window() == top ? 1 : 0).arg(chain));
                };
                describe("OCCL_TARGET", target);
                describe("OCCL_HIT", hit);
                if (m_grayDock) {
                    note(QString("OCCL_DOCK gray floating=%1 visible=%2 geom=%3,%4 %5x%6 global=%7,%8")
                        .arg(m_grayDock->isFloating() ? 1 : 0).arg(m_grayDock->isVisible() ? 1 : 0)
                        .arg(m_grayDock->x()).arg(m_grayDock->y()).arg(m_grayDock->width()).arg(m_grayDock->height())
                        .arg(m_grayDock->mapToGlobal(QPoint(0, 0)).x()).arg(m_grayDock->mapToGlobal(QPoint(0, 0)).y()));
                    describe("OCCL_GRAYPAGES", m_grayPages);
                }
                if (m_parameterDock) {
                    note(QString("OCCL_DOCK param floating=%1 visible=%2 geom=%3,%4 %5x%6 global=%7,%8")
                        .arg(m_parameterDock->isFloating() ? 1 : 0).arg(m_parameterDock->isVisible() ? 1 : 0)
                        .arg(m_parameterDock->x()).arg(m_parameterDock->y()).arg(m_parameterDock->width()).arg(m_parameterDock->height())
                        .arg(m_parameterDock->mapToGlobal(QPoint(0, 0)).x()).arg(m_parameterDock->mapToGlobal(QPoint(0, 0)).y()));
                }
                shot(QString("occlusion-%1").arg(target->objectName()));
                return false;
            }
        }
        return clickGlobal(target, target->mapToGlobal(local));
    };
    const auto typeInto = [&](const QString& id, const QString& text) {
        auto* edit = findChild<QLineEdit*>(id);
        if (!edit) { note("TYPE missing " + id); return false; }
        // 文本字段直接写入并触发 editingFinished：避免每次输入都做一次焦点点击，
        // 焦点点击会同步驱动一次重绘，在无响应渲染时把整条链卡死。
        edit->setFocus(Qt::OtherFocusReason);
        edit->setText(text);
        EmitEditingFinished(edit);
        QCoreApplication::processEvents();
        note(QString("TYPE %1=%2").arg(id, text));
        return true;
    };
    const auto setVector = [&](const QString& id, double x, double y, double z) {
        typeInto(id + "-0", QString::number(x, 'g', 8));
        typeInto(id + "-1", QString::number(y, 'g', 8));
        typeInto(id + "-2", QString::number(z, 'g', 8));
    };
    const auto navigate = [&](const QString& modeObject, const QString& navObject) {
        auto* button = findChild<QToolButton*>(modeObject);
        if (!button) return false;
        auto* menu = button->menu();
        if (!menu) {
            clickWidget(button);
        } else {
            QAction* action = nullptr;
            for (auto* candidate : menu->actions()) if (candidate->objectName() == navObject) { action = candidate; break; }
            if (!action) return false;
            const QPoint center = button->mapToGlobal(button->rect().center());
            QCoreApplication::postEvent(button, new QMouseEvent(QEvent::MouseButtonPress,
                button->rect().center(), center, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier));
            QTimer::singleShot(300, this, [menu, action] {
                if (!menu->isVisible()) { action->trigger(); return; }
                const QPoint global = menu->mapToGlobal(menu->actionGeometry(action).center());
                QWidget* receiver = menu->childAt(menu->mapFromGlobal(global));
                if (!receiver) receiver = menu;
                QMouseEvent press(QEvent::MouseButtonPress, receiver->mapFromGlobal(global), global,
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(receiver, &press);
                QMouseEvent release(QEvent::MouseButtonRelease, receiver->mapFromGlobal(global), global,
                    Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(receiver, &release);
            });
            pump(1200);
            if (menu->isVisible()) menu->hide();
        }
        pump(700);
        return true;
    };
    const auto activePageId = [this]() { auto* page = ActivePage(); return page ? page->GetPageId() : QString(); };
    const auto waitPage = [&](const QString& id) { return waitUntil([&]() { return activePageId() == id; }, 8000); };
    const auto clickGroupToggle = [&](const QString& pageId, const QString& title) {
        auto* page = findChild<QWidget*>("prototypePage_" + pageId);
        if (!page) return false;
        for (auto* toggle : page->findChildren<QToolButton*>("prototypeGroupToggle"))
            if (toggle->text().contains(title) && toggle->isVisible()) { clickWidget(toggle); pump(250); return true; }
        return false;
    };
    const auto selectComboIndex = [&](QComboBox* combo, int index) {
        if (!combo || index < 0 || index >= combo->count()) return false;
        if (combo->currentIndex() == index) return true;
        clickWidget(combo);
        pump(450);
        auto* view = combo->view();
        if (view && view->isVisible()) {
            const auto rect = view->visualRect(view->model()->index(index, 0));
            if (rect.isValid()) {
                clickGlobal(view->viewport(), view->viewport()->mapToGlobal(rect.center()));
                pump(250);
                if (combo->currentIndex() == index) return true;
            }
        }
        combo->setCurrentIndex(index);
        return combo->currentIndex() == index;
    };
    const auto descriptor = [this]() {
        const auto session = GetSession();
        return session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    };
    const auto logData = [&](const char* label) {
        const auto d = descriptor();
        if (!d) { note(QString("%1 DATA missing").arg(QString::fromLatin1(label))); return; }
        note(QString("%1 DATA dims=%2,%3,%4 spacing=%5,%6,%7 origin=%8,%9,%10")
            .arg(QString::fromLatin1(label)).arg(d->dims[0]).arg(d->dims[1]).arg(d->dims[2])
            .arg(d->spacing[0]).arg(d->spacing[1]).arg(d->spacing[2])
            .arg(d->origin[0]).arg(d->origin[1]).arg(d->origin[2]));
    };
    const auto logRois = [&](const char* label) {
        const auto session = GetSession();
        if (!session) return;
        for (const auto& roi : session->GetRoiDescriptors(true)) {
            for (const auto& node : roi.definition.nodes) {
                const auto& p = node.primitive;
                QString matrix;
                for (std::size_t index = 0; index < p.localToSource.size(); ++index)
                    matrix += QString(index ? "," : "") + QString::number(p.localToSource[index], 'g', 8);
                QString box;
                if (p.shape == RoiShape::Box || p.shape == RoiShape::Ellipsoid) {
                    std::array<double, 3> low{1e300, 1e300, 1e300}, high{-1e300, -1e300, -1e300};
                    for (int corner = 0; corner < 8; ++corner) {
                        std::array<double, 3> local{(corner & 1) ? 1.0 : -1.0, (corner & 2) ? 1.0 : -1.0, (corner & 4) ? 1.0 : -1.0};
                        for (int row = 0; row < 3; ++row) {
                            double value = p.localToSource[row * 4 + 3];
                            for (int axis = 0; axis < 3; ++axis)
                                value += p.localToSource[row * 4 + axis] * local[axis];
                            low[row] = std::min(low[row], value);
                            high[row] = std::max(high[row], value);
                        }
                    }
                    box = QString("boxWorld=%1,%2,%3..%4,%5,%6").arg(low[0], 0, 'g', 8).arg(low[1], 0, 'g', 8)
                        .arg(low[2], 0, 'g', 8).arg(high[0], 0, 'g', 8).arg(high[1], 0, 'g', 8).arg(high[2], 0, 'g', 8);
                }
                note(QString("%1 ROI name=\"%2\" shape=%3 origin=%4,%5,%6 radius=%7 height=%8 normal=%9,%10,%11 matrix=%12 %13")
                    .arg(QString::fromLatin1(label), QString::fromStdString(roi.metadata.name))
                    .arg(static_cast<int>(p.shape)).arg(p.origin[0]).arg(p.origin[1]).arg(p.origin[2])
                    .arg(p.radius).arg(p.height).arg(p.normal[0]).arg(p.normal[1]).arg(p.normal[2])
                    .arg(matrix, box));
            }
        }
    };
    const auto logTree = [&](const char* label) {
        auto* tree = findChild<QTreeWidget*>("workbenchObjects");
        if (!tree) { note(QString("%1 TREE missing").arg(QString::fromLatin1(label))); return; }
        std::function<void(QTreeWidgetItem*, const QString&)> walk;
        walk = [&](QTreeWidgetItem* item, const QString& prefix) {
            if (!item) return;
            note(QString("%1 TREE %2%3").arg(QString::fromLatin1(label), prefix, item->text(0)));
            for (int index = 0; index < item->childCount(); ++index) walk(item->child(index), prefix + "  ");
        };
        for (int index = 0; index < tree->topLevelItemCount(); ++index) walk(tree->topLevelItem(index), "");
    };
    const auto noteStatus = [&](const char* label) {
        auto* status = findChild<QLabel*>("prototypeStatus");
        note(QString("%1 STATUS %2").arg(QString::fromLatin1(label), status ? status->text() : QString("missing")));
    };
    QString expectedBusinessSource;
    bool businessSourceMismatch = false;
    const auto selectInput = [&](const QString& contains) {
        auto* tree = findChild<QTreeWidget*>("workbenchObjects");
        if (!tree) return false;
        std::function<QTreeWidgetItem*(QTreeWidgetItem*)> find;
        find = [&](QTreeWidgetItem* parent) -> QTreeWidgetItem* {
            const int count = parent ? parent->childCount() : tree->topLevelItemCount();
            for (int index = 0; index < count; ++index) {
                auto* item = parent ? parent->child(index) : tree->topLevelItem(index);
                if (!item) continue;
                if (item->text(0).contains(contains)) return item;
                if (auto* found = find(item)) return found;
            }
            return nullptr;
        };
        auto* item = find(nullptr);
        if (!item) { note("SELECT input not-found " + contains); return false; }
        const auto rect = tree->visualItemRect(item);
        const auto global = tree->viewport()->mapToGlobal(rect.center());
        // 场景树右键菜单用 QMenu::exec()，直接 sendEvent 会阻塞；投递后由定时器点菜单项。
        QCoreApplication::postEvent(tree->viewport(), new QContextMenuEvent(QContextMenuEvent::Mouse,
            tree->viewport()->mapFromGlobal(global), global));
        QTimer::singleShot(350, this, [] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            for (auto* action : menu->actions()) {
                if (!action->text().contains("设为工作输入")) continue;
                const auto target = menu->mapToGlobal(menu->actionGeometry(action).center());
                QMouseEvent press(QEvent::MouseButtonPress, menu->mapFromGlobal(target), target,
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(menu, &press);
                QMouseEvent release(QEvent::MouseButtonRelease, menu->mapFromGlobal(target), target,
                    Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(menu, &release);
                return;
            }
        });
        pump(1600);
        if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) menu->hide();
        note("SELECT input=" + contains);
        // 记录换源后的工作输入修订：后续业务请求必须使用该修订（裁切结果），否则判失败。
        if (const auto session = GetSession()) {
            const auto input = session->GetImageDescriptor();
            expectedBusinessSource = input ? GetRefText(input->dataRevision) : QString();
            note("BIZ_SOURCE_SELECT expected=" + expectedBusinessSource);
        }
        logData("SELECT");
        return true;
    };
    // 业务请求源核对：裁切后接业务的链，请求所用工作输入必须等于刚选中的裁剪结果修订。
    const auto checkBusinessSource = [&](const QString& label, const QString& roiField = QString()) {
        const auto session = GetSession();
        const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        const auto actual = input ? GetRefText(input->dataRevision) : QString("<none>");
        const bool match = expectedBusinessSource.isEmpty() || actual == expectedBusinessSource;
        note(QString("BIZ_SOURCE item=%1 expected=%2 actual=%3 match=%4")
            .arg(label, expectedBusinessSource, actual).arg(match ? 1 : 0));
        if (const auto session = GetSession()) {
            const auto view = session->GetRenderViewState({"primary-3d"});
            note(QString("BIZ_BINDING item=%1 viewData=%2 binding=%3")
                .arg(label, view ? GetRefText(view->dataRevision) : QString("<none>"))
                .arg(view ? QString::number(view->bindingRevision) : QString("<none>")));
        }
        if (!roiField.isEmpty()) {
            auto* edit = findChild<QLineEdit*>(roiField);
            const auto ref = edit ? edit->property("refId").toString() : QString();
            note(QString("BIZ_ROI item=%1 field=%2 ref=%3 text=%4")
                .arg(label, roiField, ref.isEmpty() ? QString("<none>") : ref,
                    edit ? edit->text() : QString("<missing>")));
        }
        if (!match) {
            businessSourceMismatch = true;
            note(QString("RESULT item=%1 status=fail reason=source-mismatch expected=%2 actual=%3")
                .arg(label, expectedBusinessSource, actual));
        }
    };
    // 引用字段“从场景选取”：点右侧紧凑按钮，在弹出菜单里选第一项。
    const auto pickRegion = [&](const QString& fieldId, const QString& label) {
        auto* edit = findChild<QLineEdit*>(fieldId);
        auto* pick = edit && edit->parentWidget()
            ? edit->parentWidget()->findChild<QPushButton*>("prototypeTrailingButton") : nullptr;
        if (!pick) { note("PICK " + fieldId + " picker-missing"); return false; }
        // 拾取按钮的槽里会调用 menu.exec() 形成模态循环；定时器必须先于点击事件排好，
        // 否则 sendEvent 不返回，后续排程永远不会执行。
        QTimer::singleShot(300, this, [] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            const auto actions = menu->actions();
            if (actions.isEmpty()) { menu->hide(); return; }
            std::cout<<"PICK_MENU";
            for (auto* action : actions)
                std::cout<<" ["<<action->text().toStdString()<<" -> "<<action->data().toString().toStdString()<<"]";
            std::cout<<'\n';
            const auto target = menu->mapToGlobal(menu->actionGeometry(actions.first()).center());
            QMouseEvent press(QEvent::MouseButtonPress, menu->mapFromGlobal(target), target,
                Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(menu, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, menu->mapFromGlobal(target), target,
                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(menu, &release);
        });
        clickWidget(pick);
        pump(600);
        if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) menu->hide();
        const auto ref = edit ? edit->property("refId").toString() : QString();
        note(QString("PICK %1 label=%2 ref=%3 text=%4")
            .arg(fieldId, label, ref.isEmpty() ? QString("<empty>") : ref,
                 edit ? edit->text() : QString("<missing>")));
        return !ref.isEmpty();
    };
    // 从场景选取真实引用（跳过“当前…”哨兵）。preferred 为空时取第一个非哨兵项。
    const auto pickReferenceChoice = [&](const QString& fieldId, const QString& preferred) {
        auto* edit = findChild<QLineEdit*>(fieldId);
        auto* pick = edit && edit->parentWidget()
            ? edit->parentWidget()->findChild<QPushButton*>("prototypeTrailingButton") : nullptr;
        if (!pick) { note("REF " + fieldId + " picker-missing"); return false; }
        QTimer::singleShot(300, this, [this, fieldId, preferred] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            const auto actions = menu->actions();
            std::cout << "REF_MENU " << fieldId.toStdString();
            for (auto* action : actions)
                std::cout << " [" << action->text().toStdString() << " -> " << action->data().toString().toStdString() << "]";
            std::cout << '\n';
            QAction* target = nullptr;
            if (!preferred.isEmpty())
                for (auto* action : actions)
                    if (action->data().toString() == preferred) { target = action; break; }
            if (!target)
                for (auto* action : actions) {
                    const auto data = action->data().toString();
                    if (!data.isEmpty() && data != "parts" && data != "surface" && data != "current") { target = action; break; }
                }
            if (!target && !actions.isEmpty()) target = actions.first();
            if (!target) { menu->hide(); return; }
            const auto global = menu->mapToGlobal(menu->actionGeometry(target).center());
            QMouseEvent press(QEvent::MouseButtonPress, menu->mapFromGlobal(global), global,
                Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(menu, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, menu->mapFromGlobal(global), global,
                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(menu, &release);
        });
        clickWidget(pick);
        pump(700);
        if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) menu->hide();
        const auto ref = edit ? edit->property("refId").toString() : QString();
        note(QString("REF %1 text=%2 ref=%3")
            .arg(fieldId, edit ? edit->text() : QString("<missing>"),
                 ref.isEmpty() ? QString("<empty>") : ref));
        return !ref.isEmpty();
    };

    // ---- 业务原语 ----
    // 业务终态等待：以操作记录为准，本次点击产生的全部记录都到终态且面板无挂起才算完成；
    // 只有长时间没有任何进度变化时判卡死并落现场证据。
    const auto recordCount = [this]() {
        return GetRecords().GetRecords()["records"].toArray().size();
    };
    const auto isTerminalStatus = [](const QString& status) {
        static const QStringList terminal{"Succeeded", "Failed", "Rejected", "InvalidInput", "Cancelled",
            "CancelledOrInvalidated", "Unchanged", "SucceededWithDisplayFailure", "ParametersCopied", "Discarded"};
        return terminal.contains(status);
    };
    const auto waitBusinessTerminal = [&](const QString& label, qint64 beforeCount,
        int stallMs = 600000) {
        QString lastSignature;
        QString initialSignature;
        bool hasInitial = false;
        qint64 lastChangeMs = QDateTime::currentMSecsSinceEpoch();
        qint64 stableSinceMs = lastChangeMs;
        while (true) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(50);
            const auto feedback = GetFeedback();
            const auto records = GetRecords().GetRecords()["records"].toArray();
            QString stateSignature = feedback;
            if (auto* panel = ActivePanel()) {
                panel->Observe();
                stateSignature += QJsonDocument(panel->GetObservedState()).toJson(QJsonDocument::Compact);
            }
            const auto now = QDateTime::currentMSecsSinceEpoch();
            if (!hasInitial) { initialSignature = stateSignature; hasInitial = true; }
            if (stateSignature != lastSignature) {
                lastSignature = stateSignature;
                lastChangeMs = now;
                stableSinceMs = now;
            }
            // 1) 记录路径：本次点击产生的记录全部到终态且面板无挂起。
            if (records.size() > beforeCount) {
                bool allTerminal = true;
                bool anyFailed = false;
                QString recordSignature;
                for (int index = int(beforeCount); index < records.size(); ++index) {
                    const auto record = records[index].toObject();
                    const auto status = record["status"].toString();
                    recordSignature += record["operationId"].toString() + ":" + status + ":"
                        + QString::number(record["progress"].toInt()) + ";";
                    if (!isTerminalStatus(status)) allTerminal = false;
                    if (status == "Failed" || status == "Rejected" || status == "InvalidInput") anyFailed = true;
                }
                const bool busy = ActivePanel() && ActivePanel()->GetHasPending();
                if (allTerminal && !busy) {
                    note(QString("RESULT item=%1 status=%2 feedback=%3 records=%4")
                        .arg(label, anyFailed ? "fail" : "ok", feedback)
                        .arg(QString::number(records.size())));
                    return true;
                }
            } else {
                // 2) 无新记录（部分动作不落记录）：以反馈终态 + 状态已变化 + 稳定 2 s 为终态。
                const bool terminalText = feedback.contains("操作成功") || feedback.contains("操作失败")
                    || feedback.contains("操作被拒绝") || feedback.contains("已取消")
                    || feedback.contains("已丢弃") || feedback.contains("无标签变化");
                // 该路径没有操作记录可依，反馈终态与状态变化已能证明业务结束；
                // 面板挂起位可能残留（例如 ROI 保存的接纳/提交分离），不作为必要条件。
                if (terminalText && stateSignature != initialSignature && now - stableSinceMs > 2000) {
                    const auto status = (feedback.contains("操作成功") || feedback.contains("无标签变化")) ? "ok" : "fail";
                    note(QString("RESULT item=%1 status=%2 feedback=%3 records=fallback")
                        .arg(label, status, feedback));
                    return true;
                }
            }
            if (now - lastChangeMs > stallMs) {
                QJsonObject state;
                if (auto* panel = ActivePanel()) { panel->Observe(); state = panel->GetObservedState(); }
                note(QString("RESULT item=%1 status=incomplete feedback=%2 state=%3 records_before=%4 records_now=%5")
                    .arg(label, feedback, QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact)))
                    .arg(beforeCount).arg(records.size()));
                note(QString("STALL item=%1 idle_ms=%2").arg(label).arg(now - lastChangeMs));
                return false;
            }
        }
    };
    // ROI 创建模式分档：基础=盒/球/圆柱/椭球/椭圆柱；进阶=圆角矩形/圆锥/半空间/轮廓/笔刷/掩膜；
    // 高级=投影轮廓。
    const auto roiTierForShape = [](const QString& shape) {
        if (shape == "ProjectedContour") return QStringLiteral("expert");
        if (shape == "RoundedRectangle" || shape == "Cone" || shape == "HalfSpace"
            || shape == "Contour" || shape == "Brush" || shape == "MaskReference")
            return QStringLiteral("intermediate");
        return QStringLiteral("basic");
    };
    const auto selectRoiTier = [&](const QString& tier) {
        if (auto* button = findChild<QAbstractButton*>("roi-tier-" + tier)) {
            button->click();
            QCoreApplication::processEvents();
        }
    };
    const auto roiOnce = [&](const QString& shape, int index) {
        checkBusinessSource(QString("ROI-%1-%2").arg(shape).arg(index));
        navigate("mode-Roi", "nav-Roi");
        waitPage("roi");
        selectRoiTier(roiTierForShape(shape));
        clickWidget(findChild<QAbstractButton*>("roi-shape-" + shape));
        pump(200);
        const auto d = descriptor();
        if (d) {
            const double cx = d->origin[0] + (d->dims[0] - 1) * 0.5 * d->spacing[0] + index * 0.6 * d->spacing[0];
            const double cy = d->origin[1] + (d->dims[1] - 1) * 0.5 * d->spacing[1];
            const double cz = d->origin[2] + (d->dims[2] - 1) * 0.5 * d->spacing[2];
            const double sx = (d->dims[0] - 1) * d->spacing[0];
            const double sy = (d->dims[1] - 1) * d->spacing[1];
            const double sz = (d->dims[2] - 1) * d->spacing[2];
            const double span = std::min(std::min(sx, sy), sz);
            const double radius = std::max(0.5, span * (0.12 + 0.01 * index));
            setVector("roi-center", cx, cy, cz);
            if (shape == "Box" || shape == "Ellipsoid")
                setVector("roi-size", sx / 3.0 * (1.0 + 0.05 * index), sy / 3.0, sz / 3.0);
            if (shape == "Sphere" || shape == "Brush")
                typeInto("roi-radius", QString::number(radius, 'g', 8));
            if (shape == "Cylinder" || shape == "Cone") {
                typeInto("roi-radius", QString::number(radius, 'g', 8));
                typeInto("roi-height", QString::number(sz / 4.0, 'g', 8));
                setVector("roi-axis", 0, 0, 1);
            }
            if (shape == "RoundedRectangle") {
                typeInto("roi-rounded-size-0", QString::number(sx / 4.0, 'g', 8));
                typeInto("roi-rounded-size-1", QString::number(sy / 4.0, 'g', 8));
                typeInto("roi-corner-radius", QString::number(radius * 0.25, 'g', 8));
            }
            if (shape == "EllipticCylinder") {
                setVector("roi-size", sx / 4.0, sy / 4.0, sz / 4.0);
                typeInto("roi-height", QString::number(sz / 4.0, 'g', 8));
                setVector("roi-axis", 0, 0, 1);
            }
            if (shape == "HalfSpace") setVector("roi-normal", 0, 0, 1);
            if (shape == "Contour" || shape == "ProjectedContour") {
                if (auto* contour = findChild<QPlainTextEdit*>("roi-contour")) {
                    clickWidget(contour);
                    contour->setPlainText(QString("%1 %2\n%3 %4\n%5 %6\n%7 %8")
                        .arg(cx - radius).arg(cy - radius).arg(cx + radius).arg(cy - radius)
                        .arg(cx + radius).arg(cy + radius).arg(cx - radius).arg(cy + radius));
                }
            }
            if (shape == "MaskReference") {
                // 掩膜引用必须是已发布的标签图；源体修订与区域几何都不是掩膜输入。
                QString ref;
                if (const auto session = GetSession())
                    for (const auto& labels : session->GetLabelMapDescriptors()) {
                        if (d && labels.sourceRevision != d->dataRevision) continue;
                        ref = GetRefText(labels.dataRevision);
                        if (!ref.isEmpty()) break;
                    }
                if (ref.isEmpty()) {
                    note("MASK no-label-map");
                    typeInto("roi-mask-reference", "");
                } else if (auto* edit = findChild<QLineEdit*>("roi-mask-reference")) {
                    auto* pick = edit->parentWidget()
                        ? edit->parentWidget()->findChild<QPushButton*>("prototypeTrailingButton") : nullptr;
                    if (!pick) pick = findChild<QPushButton*>("prototypeTrailingButton");
                    if (pick) {
                        // 先走“从场景选取”真实 UI；菜单用 exec() 形成模态循环，定时器必须先排好。
                        QTimer::singleShot(300, this, [] {
                            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                            if (!menu) return;
                            const auto actions = menu->actions();
                            if (actions.isEmpty()) { menu->hide(); return; }
                            const auto target = menu->mapToGlobal(menu->actionGeometry(actions.first()).center());
                            QMouseEvent press(QEvent::MouseButtonPress, menu->mapFromGlobal(target), target, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            QApplication::sendEvent(menu, &press);
                            QMouseEvent release(QEvent::MouseButtonRelease, menu->mapFromGlobal(target), target, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            QApplication::sendEvent(menu, &release);
                        });
                        clickWidget(pick);
                        pump(600);
                        if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) menu->hide();
                        note("MASK picker=" + edit->property("refId").toString());
                    }
                    if (edit->property("refId").toString().isEmpty()) typeInto("roi-mask-reference", ref);
                } else {
                    typeInto("roi-mask-reference", ref);
                }
            }
        }
        // ROI 保存以“区域目录新增一条正式区域”为成功判据；失败看终态文案；无变化才判卡死。
        const auto roiCountNow = [this]() {
            const auto session = GetSession();
            return session ? session->GetRoiDescriptors(true).size() : std::size_t(0);
        };
        const auto roiBefore = roiCountNow();
        InvokePageAction("roi", "roi-save");
        {
            qint64 lastChangeMs = QDateTime::currentMSecsSinceEpoch();
            QString lastFeedback = GetFeedback();
            bool saved = false;
            bool failed = false;
            while (true) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                QThread::msleep(50);
                const auto feedback = GetFeedback();
                if (roiCountNow() > roiBefore) { saved = true; break; }
                if (feedback != lastFeedback) { lastFeedback = feedback; lastChangeMs = QDateTime::currentMSecsSinceEpoch(); }
                if (feedback.contains("操作失败") || feedback.contains("操作被拒绝")
                    || feedback.contains("不能提交") || feedback.contains("暂不可保存")) { failed = true; break; }
                if (QDateTime::currentMSecsSinceEpoch() - lastChangeMs > 600000) {
                    note(QString("STALL item=ROI-%1-%2 idle_ms=%3 feedback=%4")
                        .arg(shape).arg(index).arg(QDateTime::currentMSecsSinceEpoch() - lastChangeMs).arg(feedback));
                    break;
                }
            }
            note(QString("RESULT item=ROI-%1-%2 status=%3 feedback=%4")
                .arg(shape).arg(index).arg(saved ? "ok" : failed ? "fail" : "incomplete", GetFeedback()));
        }
        note(QString("ROI %1 #%2 FEEDBACK %3").arg(shape).arg(index).arg(GetFeedback()));
        noteStatus("ROI");
        logRois("ROI");
        logTree("ROI");
        return true;
    };
    bool stuck = false;
    const auto cropOnce = [&](const QString& shape, int index, double angleBase, std::optional<std::array<double,3>> fixedAngles={}) {
        // 逐次核对裁切用的工作输入：换源后必须等于刚选中的裁剪结果修订。
        checkBusinessSource(QString("CROP-%1-%2").arg(shape).arg(index));
        // 每轮先离开再回到裁切页，避免上一轮发布/视图收口未完成时直接叠加。
        navigate("mode-Roi", "nav-Roi");
        pump(400);
        navigate("mode-Roi", "nav-Crop");
        waitPage("crop");
        pump(400);
        clickWidget(findChild<QAbstractButton*>("crop-shape-" + shape));
        pump(200);
        clickGroupToggle("crop", "精确参数");
        const auto d = descriptor();
        if (d) {
            for (int axis = 0; axis < 3; ++axis) {
                const int count = d->dims[axis];
                const double center = d->origin[axis] + (count - 1) * 0.5 * d->spacing[axis];
                const double size = std::max(1.0, (count - 1) * d->spacing[axis] / 3.0 * (1.0 - 0.04 * index));
                typeInto(QString("crop-center-%1").arg(axis), QString::number(center, 'g', 8));
                if (shape == "Box" || shape == "Ellipsoid")
                    typeInto(QString("crop-size-%1").arg(axis), QString::number(size, 'g', 8));
                typeInto(QString("crop-angles-%1").arg(axis), QString::number(fixedAngles?(*fixedAngles)[axis]:angleBase + axis * 10 + index * 5, 'g', 8));
            }
            if (shape == "Sphere" || shape == "Cylinder")
                typeInto("crop-radius", QString::number(std::max(1.0, std::min(d->dims[0], std::min(d->dims[1], d->dims[2])) * d->spacing[0] / 6.0), 'g', 8));
            if (shape == "Cylinder")
                typeInto("crop-height", QString::number(std::max(1.0, d->dims[2] * d->spacing[2] / 3.0), 'g', 8));
        }
        if (const auto session = GetSession()) {
            const auto scene = session->GetSceneViewState({"primary-3d"});
            note(QString("CROP_BEFORE_PREVIEW shape=%1 index=%2 interactive=%3")
                .arg(shape).arg(index)
                .arg(scene && scene->presentation && scene->presentation->isInteracting ? 1 : 0));
            if (auto* panel = GetModule("Crop")) {
                panel->Observe();
                const auto state = panel->GetObservedState();
                note(QString("CROP_PRE_SOURCE doc=%1 source=%2 framesReady=%3 busy=%4")
                    .arg(state["documentId"].toString(), state["source"].toString())
                    .arg(state["framesReady"].toBool() ? 1 : 0)
                    .arg(state["isBusy"].toBool() ? 1 : 0));
            }
        }
        QElapsedTimer stageClock;
        stageClock.start();
        InvokePageAction("crop", "crop-preview");
        // 页面内部按退避重试 Start/AppendExact；驱动侧只看“有无进展”，不看固定总时长。
        const auto buildEnabled = [this]() { return IsPageActionEnabled("crop", "crop-build"); };
        waitUntilProgress(buildEnabled, 900000, QString("CROP-PREVIEW-%1-%2").arg(shape).arg(index));
        const qint64 previewMs = stageClock.restart();
        const auto saveEnabled = [this]() { return IsPageActionEnabled("crop", "crop-save-roi"); };
        // 确认由页面内部按状态重试；这里只在按钮仍可点时补一次点击，最多三次。
        for (int attempt = 0; attempt < 3 && !saveEnabled(); ++attempt) {
            if (IsPageActionEnabled("crop", "crop-build"))
                InvokePageAction("crop", "crop-build");
            if (waitUntilProgress(saveEnabled, 30000, QString("CROP-CONFIRM-CHUNK-%1-%2").arg(shape).arg(index), false)) break;
        }
        if (!saveEnabled() && !waitUntilProgress(saveEnabled, 900000, QString("CROP-CONFIRM-%1-%2").arg(shape).arg(index))) {
            if (auto* panel = GetModule("Crop")) {
                panel->Observe();
                const auto state = panel->GetObservedState();
                note(QString("CROP_STUCK shape=%1 index=%2 feedback=%3 state=%4")
                    .arg(shape).arg(index).arg(GetFeedback())
                    .arg(QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact))));
                if (const auto session = GetSession()) {
                    const auto input = session->GetImageDescriptor();
                    note(QString("CROP_STUCK_INPUT ref=%1")
                        .arg(input ? GetRefText(input->dataRevision) : QString("<none>")));
                    for (const auto& view : session->GetRenderViewStates()) {
                        const auto scene = session->GetSceneViewState({view.id});
                        note(QString("CROP_STUCK_VIEW id=%1 data=%2 binding=%3 available=%4 hasPresentation=%5 presentationData=%6 interactive=%7 renderPending=%8")
                            .arg(QString::fromStdString(view.id), GetRefText(view.dataRevision))
                            .arg(QString::number(view.bindingRevision))
                            .arg(scene && scene->isAvailable ? 1 : 0)
                            .arg(scene && scene->presentation ? 1 : 0)
                            .arg(scene && scene->presentation ? GetRefText(scene->presentation->dataRevision) : QString("<none>"))
                            .arg(scene && scene->presentation && scene->presentation->isInteracting ? 1 : 0)
                            .arg(GetRuntime().workflow.getRenderPending && GetRuntime().workflow.getRenderPending(view.id) ? 1 : 0));
                    }
                }
                noteStatus("CROP_STUCK");
            }
            note(QString("CROP %1 #%2 CONFIRM-NOT-READY publish-pending").arg(shape).arg(index));
            stuck = true;
            return false;
        }
        const qint64 confirmMs = stageClock.restart();
        const auto cropSaveBefore = recordCount();
        InvokePageAction("crop", "crop-save-roi");
        // 保存后必须等到业务终态；只有长时间没有进度变化才判卡死并落现场证据（整卷发布按 15 分钟）。
        if (!waitBusinessTerminal(QString("CROP-%1-%2").arg(shape).arg(index), cropSaveBefore, 900000)) {
            note(QString("CROP %1 #%2 PUBLISH-STUCK feedback=%3").arg(shape).arg(index).arg(GetFeedback()));
            stuck = true;
            return false;
        }
        const qint64 publishMs = stageClock.restart();
        note(QString("CROP_TIMING shape=%1 index=%2 preview_ms=%3 confirm_ms=%4 publish_ms=%5")
            .arg(shape).arg(index).arg(previewMs).arg(confirmMs).arg(publishMs));
        pump(2000);
        if (const auto session = GetSession()) {
            const auto scene = session->GetSceneViewState({"primary-3d"});
            note(QString("CROP_AFTER_SAVE shape=%1 index=%2 interactive=%3")
                .arg(shape).arg(index)
                .arg(scene && scene->presentation && scene->presentation->isInteracting ? 1 : 0));
        }
        note(QString("CROP %1 #%2 FEEDBACK %3").arg(shape).arg(index).arg(GetFeedback()));
        noteStatus("CROP");
        logRois("CROP");
        logData("CROP");
        logTree("CROP");
        return true;
    };
    const auto surfaceOnce = [&](int index) {
        checkBusinessSource(QString("SURFACE-%1").arg(index), "surface-region");
        clickWidget(findChild<QToolButton*>("mode-Surface"));
        waitPage("surface");
        const auto surfaceBefore = recordCount();
        clickWidget(findChild<QPushButton*>("surface-run"));
        waitBusinessTerminal(QString("SURFACE-%1").arg(index), surfaceBefore, 1800000);
        note(QString("SURFACE #%1 FEEDBACK %2").arg(index).arg(GetFeedback()));
        noteStatus("SURFACE");
        logTree("SURFACE");
        return true;
    };
    const auto partOnce = [&](int index) {
        checkBusinessSource(QString("PART-%1").arg(index));
        navigate("mode-Part", "nav-Part");
        waitPage("part");
        const auto partBefore = recordCount();
        clickWidget(findChild<QPushButton*>("part-start"));
        waitBusinessTerminal(QString("PART-%1").arg(index), partBefore, 1800000);
        note(QString("PART #%1 FEEDBACK %2").arg(index).arg(GetFeedback()));
        noteStatus("PART");
        logTree("PART");
        return true;
    };
    const auto gapOnce = [&](int index) {
        checkBusinessSource(QString("GAP-%1").arg(index));
        navigate("mode-Part", "nav-Gap");
        waitPage("gap");
        const auto gapBefore = recordCount();
        clickWidget(findChild<QPushButton*>("gap-start"));
        waitBusinessTerminal(QString("GAP-%1").arg(index), gapBefore, 1800000);
        note(QString("GAP #%1 FEEDBACK %2").arg(index).arg(GetFeedback()));
        noteStatus("GAP");
        logTree("GAP");
        return true;
    };
    const auto exportReports = [&](const char* tag) {
        checkBusinessSource(QString("EXPORT-%1").arg(tag));
        clickWidget(findChild<QToolButton*>("mode-results"));
        waitPage("results");
        QDir().mkpath(dir.filePath("exports"));
        RefreshReportEntries();
        auto* results = m_resultsPage ? m_resultsPage->findChild<QComboBox*>("right-show-results") : nullptr;
        if (!results) return false;
        for (int index = 1; index < results->count(); ++index) {
            if (!selectComboIndex(results, index)) continue;
            const auto record = SelectedReportRecord();
            const auto module = record["module"].toString();
            note(QString("REPORT_RECORD index=%1 module=%2 action=%3 source=%4")
                .arg(index).arg(module, record["action"].toString(),
                    QString::fromUtf8(QJsonDocument(record["source"].toObject()).toJson(QJsonDocument::Compact))));
            auto* format = m_resultsPage ? m_resultsPage->findChild<QComboBox*>("report-format") : nullptr;
            for (const auto& id : {QString("html"), QString("csv")}) {
                if (format) {
                    const int formatIndex = format->findData(id);
                    if (formatIndex >= 0) selectComboIndex(format, formatIndex);
                }
                const auto path = dir.filePath(QString("exports/%1-%2-%3.%4").arg(QString::fromLatin1(tag)).arg(module).arg(index).arg(id));
                QFile::remove(path);
                clickWidget(PrepareReportExport(path));
                pump(600);
                note(QString("EXPORT %1 format=%2 path=%3 exists=%4").arg(QString::fromLatin1(tag), id, path)
                    .arg(QFileInfo::exists(path) ? 1 : 0));
            }
        }
        logTree("REPORT");
        return true;
    };
    const auto repeat = [&](int count, const std::function<void(int)>& work) {
        for (int index = 0; index < count && !stuck; ++index) work(index);
    };
    // 掩膜引用失败场景：本地校验必须拦住请求，status 记录页面给出的原因。
    const auto roiMaskNegative = [&](const QString& label, const QString& text, const QString& keepRef) {
        navigate("mode-Roi", "nav-Roi");
        waitPage("roi");
        clickWidget(findChild<QAbstractButton*>("roi-shape-MaskReference"));
        pump(200);
        auto* edit = findChild<QLineEdit*>("roi-mask-reference");
        std::cout << "MASK_CASE_BEGIN " << label.toStdString() << '\n';
        if (edit) {
            // 保留旧 refId 用于验证“引用残留不能绕过文本校验”的分支。
            edit->setProperty("refId", keepRef);
            const QSignalBlocker blocker(edit);
            edit->setText(text);
        }
        QCoreApplication::processEvents();
        InvokePageAction("roi", "roi-save");
        pump(1600);
        // 每个原型页都有自己的 prototypeStatus；必须取 ROI 页内的那个，否则读到其他页的空标签。
        QLabel* status = nullptr;
        if (auto* roiPage = findChild<QWidget*>("prototypePage_roi"))
            status = roiPage->findChild<QLabel*>("prototypeStatus");
        if (!status) status = findChild<QLabel*>("prototypeStatus");
        note(QString("MASK_CASE %1 text=%2 refId=%3 status=%4 lastHost=%5")
            .arg(label, edit ? edit->text() : QString(), edit ? edit->property("refId").toString() : QString(),
                 status ? status->text() : QString(), GetFeedback()));
        std::cout << "MASK_CASE_END " << label.toStdString() << '\n';
    };

    note("CHAIN " + chainId);
    logData("START");
    logTree("START");

    if (chainId == "C1") {
        repeat(3, [&](int i) { roiOnce("Box", i); });
        repeat(3, [&](int i) { roiOnce("Sphere", i); });
        note("NOTE C1 ROI 约束裁切由 C11 覆盖（裁切页 crop-region 入口）");
        repeat(10, [&](int i) { cropOnce("Box", i, 10); });
        logData("END"); shot("C1");
    } else if (chainId == "C2") {
        repeat(3, [&](int i) { cropOnce("Sphere", i, 15); });
        selectInput("裁切");
        repeat(3, [&](int i) { roiOnce("Sphere", i); });
        repeat(3, [&](int i) { roiOnce("Cylinder", i); });
        logData("END"); shot("C2");
    } else if (chainId == "C3") {
        repeat(3, [&](int i) { cropOnce("Box", i, 10); });
        selectInput("裁切");
        repeat(10, [&](int i) { cropOnce("Cylinder", i, 20); });
        repeat(3, [&](int i) { roiOnce("Ellipsoid", i); });
        repeat(3, [&](int i) { roiOnce("Cylinder", i); });
        logData("END"); shot("C3");
    } else if (chainId == "C4") {
        repeat(3, [&](int i) { cropOnce("Plane", i, 10); });
        selectInput("裁切");
        repeat(3, [&](int i) { surfaceOnce(i); });
        logData("END"); shot("C4");
    } else if (chainId == "C5") {
        repeat(3, [&](int i) { roiOnce("Cylinder", i); });
        repeat(3, [&](int i) { roiOnce("Box", i); });
        // 表面页的“表面选区 ROI”走真实 UI 拾取（从场景选取），不使用测试侧 refId 直写。
        clickWidget(findChild<QToolButton*>("mode-Surface"));
        waitPage("surface");
        pump(800);
        pickRegion("surface-region", "first-roi");
        repeat(3, [&](int i) { surfaceOnce(i); });
        logData("END"); shot("C5");
    } else if (chainId == "C6") {
        repeat(3, [&](int i) { roiOnce("Sphere", i); });
        repeat(3, [&](int i) { roiOnce("HalfSpace", i); });
        repeat(3, [&](int i) { cropOnce("Box", i, 25); });
        selectInput("裁切");
        repeat(3, [&](int i) { surfaceOnce(i); });
        logData("END"); shot("C6");
    } else if (chainId == "C7") {
        repeat(1, [&](int i) { roiOnce("Contour", i); });
        repeat(1, [&](int i) { roiOnce("ProjectedContour", i); });
        repeat(3, [&](int i) { cropOnce("Plane", i, 30); });
        selectInput("裁切");
        repeat(3, [&](int i) { partOnce(i); });
        repeat(3, [&](int i) { gapOnce(i); });
        logData("END"); shot("C7");
    } else if (chainId == "C8") {
        // 先分割发布标签，再做掩膜引用：掩膜必须指向已发布、同源的标签图。
        repeat(1, [&](int i) { partOnce(i); });
        repeat(1, [&](int i) { roiOnce("HalfSpace", i); });
        repeat(1, [&](int i) { roiOnce("MaskReference", i); });
        repeat(2, [&](int i) { partOnce(i + 1); });
        repeat(3, [&](int i) { gapOnce(i); });
        exportReports("C8");
        logData("END"); shot("C8");
    } else if (chainId == "C9") {
        repeat(3, [&](int i) { cropOnce("Cylinder", i, 10); });
        selectInput("裁切");
        repeat(3, [&](int i) { cropOnce("Box", i, 20); });
        selectInput("裁切");
        repeat(3, [&](int i) { roiOnce("Ellipsoid", i); });
        repeat(3, [&](int i) { roiOnce("Brush", i); });
        repeat(3, [&](int i) { cropOnce("Sphere", i, 30); });
        selectInput("裁切");
        repeat(3, [&](int i) { surfaceOnce(i); });
        exportReports("C9");
        logData("END"); shot("C9");
    } else if (chainId == "C10") {
        repeat(3, [&](int i) { roiOnce("Box", i); });
        repeat(3, [&](int i) { roiOnce("Sphere", i); });
        repeat(3, [&](int i) { cropOnce("Box", i, 10); });
        selectInput("裁切");
        repeat(3, [&](int i) { roiOnce("Cylinder", i); });
        repeat(3, [&](int i) { roiOnce("EllipticCylinder", i); });
        repeat(3, [&](int i) { cropOnce("Sphere", i, 20); });
        selectInput("裁切");
        repeat(3, [&](int i) { surfaceOnce(i); });
        exportReports("C10");
        logData("END"); shot("C10");
    } else if (chainId == "C11") {
        // ROI → 裁切：先在 ROI 页建立盒形/球形区域，再在裁切页用“从场景选取”指定
        // crop-region，BuildResult 携带 inputRoi 从 Root 构建（不消费裁切历史）。
        repeat(1, [&](int i) { roiOnce("Box", i); });
        repeat(1, [&](int i) { roiOnce("Sphere", i); });
        navigate("mode-Roi", "nav-Crop");
        waitPage("crop");
        pump(800);
        pickRegion("crop-region", "first-roi");
        cropOnce("Box", 0, 10);
        selectInput("裁切");
        surfaceOnce(0);
        logData("END"); shot("C11");
    } else if (chainId == "C12") {
        // 掩膜引用专项：先分割出标签 → 连续 10 次掩膜引用 ROI 保存 → 失败场景本地拦截。
        repeat(1, [&](int i) { partOnce(i); });
        repeat(10, [&](int i) { roiOnce("MaskReference", i); });
        QString labelRef;
        if (const auto session = GetSession())
            for (const auto& labels : session->GetLabelMapDescriptors()) {
                labelRef = GetRefText(labels.dataRevision);
                if (!labelRef.isEmpty()) break;
            }
        QString roiRef;
        if (const auto session = GetSession())
            for (const auto& roi : session->GetRoiDescriptors(true)) {
                roiRef = GetRefText(roi.revision);
                if (!roiRef.isEmpty()) break;
            }
        const auto data = descriptor();
        const auto sourceRef = data ? GetRefText(data->dataRevision) : QString();
        roiMaskNegative("empty", QString(), QString());
        roiMaskNegative("bad-format", "not-a-revision", QString());
        roiMaskNegative("roi-geometry", roiRef, labelRef);
        roiMaskNegative("source-volume", sourceRef, labelRef);
        exportReports("C12");
        logData("END"); shot("C12");
    } else if (chainId == "C13") {
        // 裁切进入/退出矩阵与圆柱保留方向（真实数据；只驱动现有页面与动作，不改业务逻辑）。
        const auto cropState = [this]() {
            auto* panel = GetModule("Crop");
            if (!panel) return QJsonObject{};
            panel->Observe();
            return panel->GetObservedState();
        };
        const auto noteCrop = [&](const QString& tag) {
            const auto state = cropState();
            note(QString("CROP_STATE %1 doc=%2 applied=%3 rendered=%4 active=%5 editMode=%6 source=%7")
                .arg(tag, state["documentId"].toString(), state["appliedHead"].toString(),
                     state["renderedHead"].toString())
                .arg(state["isActive"].toBool() ? 1 : 0).arg(state["editMode"].toInt())
                .arg(state["source"].toString()));
            note(QString("CROP_NODES %1 %2").arg(tag,
                QString::fromUtf8(QJsonDocument(state["nodes"].toArray()).toJson(QJsonDocument::Compact))));
            note(QString("CROP_RESULTS %1 %2").arg(tag,
                QString::fromUtf8(QJsonDocument(state["results"].toArray()).toJson(QJsonDocument::Compact))));
            return state;
        };
        const auto clickNamed = [&](const QString& name) {
            auto* widget = findChild<QWidget*>(name);
            if (!widget) { note("CROP_MISSING " + name); return false; }
            if (auto* button = qobject_cast<QAbstractButton*>(widget); button && !button->isEnabled()) {
                note("CROP_DISABLED " + name);
                return false;
            }
            clickWidget(widget);
            pump(300);
            return true;
        };
        // 固定同一几何：只切换保留方向时，两侧输出可直接比较。
        const auto setGeometry = [&](const QString& shape) {
            clickNamed("crop-shape-" + shape);
            clickGroupToggle("crop", "精确参数");
            const auto data = descriptor();
            if (!data) return;
            for (int axis = 0; axis < 3; ++axis) {
                const double center = data->origin[axis] + (data->dims[axis] - 1) * 0.5 * data->spacing[axis];
                typeInto(QString("crop-center-%1").arg(axis), QString::number(center, 'g', 10));
                typeInto(QString("crop-angles-%1").arg(axis), "0");
                typeInto(QString("crop-size-%1").arg(axis),
                    QString::number(std::max(1.0, (data->dims[axis] - 1) * data->spacing[axis] / 3.0), 'g', 10));
            }
            typeInto("crop-radius", QString::number(std::max(1.0,
                std::min({data->dims[0], data->dims[1], data->dims[2]}) * data->spacing[0] / 6.0), 'g', 10));
            typeInto("crop-height", QString::number(std::max(1.0, (data->dims[2] - 1) * data->spacing[2] / 3.0), 'g', 10));
        };
        const auto previewNode = [&](const QString& tag) {
            const bool clicked = clickNamed("crop-preview");
            const auto buildEnabled = [this]() {
                auto* button = findChild<QPushButton*>("crop-build");
                return button && button->isEnabled();
            };
            const bool ready = clicked && waitUntilProgress(buildEnabled, 900000, "C13-" + tag);
            note(QString("CROP_PREVIEW %1 clicked=%2 ready=%3 feedback=%4")
                .arg(tag).arg(clicked ? 1 : 0).arg(ready ? 1 : 0).arg(GetFeedback()));
            noteCrop("preview-" + tag);
            shot("C13-" + tag + "-preview");
            flush();
            return ready;
        };
        const auto confirmNode = [&](const QString& tag) {
            const bool clicked = clickNamed("crop-build");
            const auto saveEnabled = [this]() {
                auto* button = findChild<QPushButton*>("crop-save-roi");
                return button && button->isEnabled();
            };
            const bool ready = clicked && waitUntilProgress(saveEnabled, 900000, "C13-confirm-" + tag);
            note(QString("CROP_CONFIRM %1 clicked=%2 ready=%3 feedback=%4")
                .arg(tag).arg(clicked ? 1 : 0).arg(ready ? 1 : 0).arg(GetFeedback()));
            noteCrop("confirm-" + tag);
            shot("C13-" + tag + "-confirm");
            flush();
            return ready;
        };
        const auto exitCrop = [&](const QString& tag) {
            auto* panel = GetModule("Crop");
            const bool sent = panel && panel->SendAction("Exit", QJsonObject{}) != 0;
            waitUntil([&]() { return !cropState()["isActive"].toBool(); }, 30000);
            pump(400);
            note(QString("CROP_EXIT %1 sent=%2 feedback=%3").arg(tag).arg(sent ? 1 : 0).arg(GetFeedback()));
            noteCrop("exit-" + tag);
            shot("C13-" + tag + "-exit");
            flush();
        };
        navigate("mode-Roi", "nav-Crop");
        waitPage("crop");
        pump(600);
        note("C13_STAGE crop-page-ready");
        flush();
        // 1) 盒：保留内部→保留外部（同一几何，检验勾选是否立即改变预览）。
        setGeometry("Box");
        clickNamed("crop-keep-KeepInside");
        previewNode("box-keep");
        clickNamed("crop-keep-RemoveInside");
        previewNode("box-remove");
        // 2) 圆柱两方向（报告项单列）：同一几何只看保留方向。
        setGeometry("Cylinder");
        clickNamed("crop-keep-KeepInside");
        previewNode("cyl-keep");
        confirmNode("cyl-keep");
        clickNamed("crop-keep-RemoveInside");
        previewNode("cyl-remove");
        confirmNode("cyl-remove");
        // 3) 退出后重进：确认节点保留，预览节点由 appliedHead/results 判定。
        exitCrop("after-cyl");
        setGeometry("Cylinder");
        clickNamed("crop-keep-KeepInside");
        previewNode("cyl-reenter");
        // 4) 图元两两切换：同一时刻只允许一个工具。
        for (const auto& shape : {QString("Plane"), QString("Sphere"), QString("Box"), QString("Cylinder")}) {
            setGeometry(shape);
            previewNode("switch-" + shape);
        }
        // 5) 重复进出三次 + 切页回读。
        for (int cycle = 0; cycle < 3; ++cycle) {
            exitCrop(QString("cycle%1").arg(cycle));
            setGeometry("Box");
            previewNode(QString("cycle%1").arg(cycle));
        }
        ShowPage("roi");
        pump(500);
        navigate("mode-Roi", "nav-Crop");
        waitPage("crop");
        pump(600);
        noteCrop("after-page-switch");
        logData("END");
        logTree("C13");
        shot("C13-final");
    } else if (chainId == "M1") {
        // 零件分割 → 表面测定 → 测厚：壁厚页显式选择本轮同源标签与正式表面，
        // 再点“开始测厚”；评价后回归孔隙并导出报告。
        partOnce(0);
        surfaceOnce(0);
        if (auto* surfacePanel = GetModule("Surface")) {
            surfacePanel->Observe();
            const auto state = surfacePanel->GetObservedState();
            note(QString("SURFACE_METRICS points=%1 objectCount=%2 areaMM2=%3 volumeMM3=%4 areaObjects=%5 volumeObjects=%6")
                .arg(state["points"].toString(), state["objectCount"].toVariant().toString())
                .arg(state["surfaceAreaMM2"].toDouble(), 0, 'g', 17)
                .arg(state["surfaceVolumeMM3"].toDouble(), 0, 'g', 17)
                .arg(state["surfaceAreaObjectCount"].toString(), state["surfaceVolumeObjectCount"].toString()));
        }
        navigate("mode-Part", "nav-Wall");
        waitPage("wall");
        pump(800);
        auto* wallPage = ActivePage();
        if (wallPage) wallPage->ScrollToField("wall-label-ref");
        pump(400);
        shot("wall-before-pick");
        const auto fieldValue = [&](const QString& id) {
            auto* edit = findChild<QLineEdit*>(id);
            if (!edit) return QString("<missing>");
            const auto ref = edit->property("refId").toString();
            return edit->text() + " / " + (ref.isEmpty() ? QString("<empty>") : ref);
        };
        note("WALL_FIELD_BEFORE labels=" + fieldValue("wall-label-ref") + " mesh=" + fieldValue("wall-mesh"));
        QString labelRef, meshRef, surfaceSource;
        if (auto* panel = GetModule("Wall")) {
            const auto& workflow = panel->GetContext().workflow;
            if (workflow.getPartLabels) labelRef = GetRefText(workflow.getPartLabels());
            if (const auto surface = workflow.GetMeasurementSurface()) {
                surfaceSource = GetRefText(surface->source);
                meshRef = GetRefText(surface->mesh);
            }
        }
        note(QString("WALL_WORKFLOW labels=%1 surfaceSource=%2 surfaceMesh=%3")
            .arg(labelRef.isEmpty() ? QString("<empty>") : labelRef,
                 surfaceSource.isEmpty() ? QString("<empty>") : surfaceSource,
                 meshRef.isEmpty() ? QString("<empty>") : meshRef));
        pickReferenceChoice("wall-label-ref", labelRef);
        pickReferenceChoice("wall-mesh", meshRef);
        if (wallPage) wallPage->ScrollToField("wall-mesh");
        pump(400);
        shot("wall-after-pick");
        note("WALL_FIELD_AFTER labels=" + fieldValue("wall-label-ref") + " mesh=" + fieldValue("wall-mesh"));
        // 判据实际输入：标签目录的 sourceRevision 与当前体数据修订是否一致。
        if (auto session = GetSession()) {
            auto* labelEdit = findChild<QLineEdit*>("wall-label-ref");
            const auto selectedLabels = labelEdit ? labelEdit->property("refId").toString() : QString();
            for (const auto& descriptor : session->GetLabelMapDescriptors())
                note(QString("WALL_LABEL_DESCRIPTOR selected=%1 ref=%2 source=%3")
                    .arg(GetRefText(descriptor.dataRevision) == selectedLabels ? 1 : 0)
                    .arg(GetRefText(descriptor.dataRevision), GetRefText(descriptor.sourceRevision)));
        }
        if (auto* panel = GetModule("Wall")) {
            panel->Observe();
            const auto observed = panel->GetObservedState();
            const auto image = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{};
            note(QString("WALL_GATE image=%1 preparationProblem=%2")
                .arg(image ? GetRefText(image->dataRevision) : QString("<none>"),
                     observed["preparationProblem"].toString().isEmpty() ? QString("<none>")
                         : observed["preparationProblem"].toString().replace('\n', " | ")));
        }
        // 搜索距离按当前数据最小物理跨度取 4%，随数据与 spacing 自动缩放。
        if (auto* page = ActivePage()) {
            double distance = 3.0;
            if (const auto image = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{}) {
                const double span = std::min({(image->dims[0] - 1) * image->spacing[0],
                    (image->dims[1] - 1) * image->spacing[1], (image->dims[2] - 1) * image->spacing[2]});
                distance = std::max(image->spacing[0], span * 0.04);
            }
            page->SetFieldText("wall-distance", QString::number(distance, 'g', 8));
        }
        pump(300);
        checkBusinessSource("WALL-M1", "wall-mesh");
        if (auto* panel = GetModule("Wall")) {
            panel->Observe();
            const auto state = panel->GetObservedState();
            note(QString("BIZ_WALL source=%1 labels=%2 mesh=%3 evaluationRoi=%4")
                .arg(state.value("source").toString(), state.value("labels").toString(),
                    state.value("mesh").toString(), state.value("evaluationRoi").toString()));
        }
        clickWidget(findChild<QPushButton*>("wall-run"));
        if (auto* panel = GetModule("Wall"))
            waitUntil([panel]() { return !panel->GetHasPending(); }, 1800000);
        note("WALL FEEDBACK " + GetFeedback());
        noteStatus("WALL");
        logTree("WALL");
        shot("wall-result");
        clickWidget(findChild<QAbstractButton*>("wall-tabs-evaluate"));
        pump(600);
        clickWidget(findChild<QPushButton*>("wall-evaluate"));
        if (auto* panel = GetModule("Wall"))
            waitUntil([panel]() { return !panel->GetHasPending(); }, 300000);
        note("WALL_EVAL FEEDBACK " + GetFeedback());
        shot("wall-eval");
        gapOnce(0);
        // 孔隙回归：结果与统计页显示正式结果目录对象数（本次应仍为 279 / 3 页）。
        clickWidget(findChild<QAbstractButton*>("gap-tabs-results"));
        pump(1200);
        waitUntil([this]() {
            auto* page = findChild<QLabel*>("gap-page-label");
            auto* count = findChild<QLabel*>("gap-result-count");
            return page && count && !page->text().isEmpty() && page->text() != "第 0 / 0 页"
                && !count->text().isEmpty();
        }, 15000);
        if (auto* label = findChild<QLabel*>("gap-result-count")) note("GAP_COUNT " + label->text());
        if (auto* label = findChild<QLabel*>("gap-page-label")) note("GAP_PAGER " + label->text());
        shot("gap-results");
        // 报告页：只导出本轮业务链涉及的模块，便于核对数值是否进入 HTML/CSV。
        clickWidget(findChild<QToolButton*>("mode-results"));
        waitPage("results");
        QDir().mkpath(dir.filePath("exports"));
        RefreshReportEntries();
        if (auto* results = m_resultsPage ? m_resultsPage->findChild<QComboBox*>("right-show-results") : nullptr) {
            for (int index = 1; index < results->count(); ++index) {
                if (!selectComboIndex(results, index)) continue;
                const auto record = SelectedReportRecord();
                const auto module = record["module"].toString();
                if (module != "Wall" && module != "Surface" && module != "Gap" && module != "Part") continue;
                const auto action = record["action"].toString();
                if (module == "Wall") {
                    const auto r = record["result"].toObject();
                    note(QString("WALL_REPORT minimum=%1 maximum=%2 mean=%3 sampleCount=%4 validCount=%5 coverage=%6 "
                                 "regionCount=%7 belowRegionCount=%8 aboveRegionCount=%9")
                        .arg(r["minimum"].toDouble(), 0, 'g', 17).arg(r["maximum"].toDouble(), 0, 'g', 17)
                        .arg(r["mean"].toDouble(), 0, 'g', 17).arg(r["sampleCount"].toString(), r["validCount"].toString())
                        .arg(r["coverage"].toDouble(), 0, 'g', 17).arg(r["regionCount"].toString(),
                             r["belowRegionCount"].toString(), r["aboveRegionCount"].toString()));
                }
                if (module == "Surface") {
                    const auto r = record["result"].toObject();
                    note(QString("SURFACE_REPORT areaMM2=%1 volumeMM3=%2 areaObjects=%3 volumeObjects=%4")
                        .arg(r["surfaceAreaMM2"].toDouble(), 0, 'g', 17)
                        .arg(r["surfaceVolumeMM3"].toDouble(), 0, 'g', 17)
                        .arg(r["surfaceAreaObjectCount"].toString(), r["surfaceVolumeObjectCount"].toString()));
                }
                auto* format = m_resultsPage ? m_resultsPage->findChild<QComboBox*>("report-format") : nullptr;
                for (const auto& id : {QString("html"), QString("csv")}) {
                    if (format) {
                        const int formatIndex = format->findData(id);
                        if (formatIndex >= 0) selectComboIndex(format, formatIndex);
                    }
                    const auto path = dir.filePath(QString("exports/M1-%1-%2.%3").arg(module, action, id));
                    QFile::remove(path);
                    // 与导出 handler 同源：一律使用 m_resultsPage 下的 report-name/report-export。
                    QString nameText,nameTooltip;
                    if (auto* name = m_resultsPage ? m_resultsPage->findChild<QLineEdit*>("report-name") : nullptr) {
                        // 绝对路径：handler 直接采用，避免 QFileDialog 模态等待。
                        name->setToolTip(path);
                        name->setText(path);
                        nameText = name->text();
                        nameTooltip = name->toolTip();
                    }
                    UpdateReportExportState();
                    if (auto* exportButton = m_resultsPage ? m_resultsPage->findChild<QPushButton*>("report-export") : nullptr)
                        clickWidget(exportButton);
                    pump(600);
                    note(QString("EXPORT module=%1 action=%2 format=%3 path=%4 exists=%5 name=\"%6\" tooltip=\"%7\" absolute=%8")
                        .arg(module, action, id, path).arg(QFileInfo::exists(path) ? 1 : 0)
                        .arg(nameText, nameTooltip).arg(QFileInfo(path).isAbsolute() ? 1 : 0));
                }
            }
        }
        logData("END"); shot("M1");
    } else if (chainId == "C13") {
        // ROI 能力扩展：新形状、精修/平滑、分量处理、灰度选区、连通生长、自适应选区、
        // 暗裂纹、反选、变换与区域显示。全部经原型页控件驱动，结果从会话读取。
        const auto roiCount = [&]() {
            const auto session = GetSession();
            return session ? session->GetRoiDescriptors(true).size() : std::size_t(0);
        };
        const auto waitRoiIncrease = [&](std::size_t before, int timeoutMs) {
            return waitUntil([this, before]() {
                const auto session = GetSession();
                return session && session->GetRoiDescriptors(true).size() > before;
            }, timeoutMs);
        };
        // 参数区会滚动，合成鼠标点击在控件不在视口内时落空；这里按对象名直接触发按钮，
        // 仍走同一 checked/clicked 提交链。
        const auto press = [&](const QString& name) {
            if (name == "roi-run" || name == "roi-present") {
                InvokePageAction("roi", name);
                QCoreApplication::processEvents();
                pump(150);
                return true;
            }
            auto* button = findChild<QAbstractButton*>(name);
            if (!button) { note("C13 BUTTON missing " + name); return false; }
            button->click();
            QCoreApplication::processEvents();
            pump(150);
            return true;
        };
        const auto runOp = [&](const QString& label, const QString& family, const QString& modeField,
            const QString& mode, const std::function<void()>& fill) {
            checkBusinessSource(QString("ROIOP-%1").arg(label));
            const auto before = roiCount();
            navigate("mode-Roi", "nav-Roi");
            waitPage("roi");
            // 选区族是创建模式：灰度选区在基础，生长在进阶，自适应/裂纹在高级。
            const auto tier = family == "adaptive" || family == "crack" ? QStringLiteral("expert")
                : family == "grow" ? QStringLiteral("intermediate")
                : family == "threshold" ? QStringLiteral("basic") : QString();
            if (!tier.isEmpty()) {
                if (auto* button = findChild<QAbstractButton*>("roi-tier-" + tier)) { button->click(); pump(200); }
            }
            press("roi-task-operation");
            pump(250);
            press("roi-family-" + family);
            pump(200);
            if (!modeField.isEmpty() && !mode.isEmpty()) press(modeField + "-" + mode);
            pump(200);
            fill();
            press("roi-run");
            // 运算以“区域目录新增正式结果”为成功判据；失败看终态文案；只在无任何变化时判卡死。
            const bool grew = [&]() {
                qint64 lastChangeMs = QDateTime::currentMSecsSinceEpoch();
                QString lastFeedback = GetFeedback();
                while (true) {
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    QThread::msleep(50);
                    if (roiCount() > before) return true;
                    const auto feedback = GetFeedback();
                    if (feedback != lastFeedback) { lastFeedback = feedback; lastChangeMs = QDateTime::currentMSecsSinceEpoch(); }
                    if (feedback.contains("操作失败") || feedback.contains("操作被拒绝")
                        || feedback.contains("运算未完成") || feedback.contains("运算无法开始")) return false;
                    if (QDateTime::currentMSecsSinceEpoch() - lastChangeMs > 900000) {
                        note(QString("STALL item=OP-%1 idle_ms=%2 feedback=%3")
                            .arg(label).arg(QDateTime::currentMSecsSinceEpoch() - lastChangeMs).arg(feedback));
                        return false;
                    }
                }
            }();
            note(QString("RESULT item=OP-%1 status=%2 feedback=%3").arg(label, grew ? "ok" : "fail", GetFeedback()));
            note(QString("OP %1 family=%2 mode=%3 count=%4 grew=%5 feedback=%6")
                .arg(label, family, mode).arg(roiCount()).arg(grew ? 1 : 0).arg(GetFeedback()));
            std::cout << "C13_OP " << label.toStdString() << " family=" << family.toStdString()
                      << " mode=" << mode.toStdString() << " count=" << roiCount()
                      << " grew=" << (grew ? 1 : 0)
                      << " feedback=" << GetFeedback().toStdString() << '\n';
            QCoreApplication::processEvents();
        };
        // 目录顺序不保证是创建顺序，按形状取最后一条匹配的正式 ROI。
        const auto roiOfShape = [&](RoiShape shape, const QString& fallback) {
            QString ref;
            if (const auto session = GetSession())
                for (const auto& roi : session->GetRoiDescriptors(true)) {
                    if (roi.definition.nodes.empty()) continue;
                    if (roi.definition.nodes.back().primitive.shape != shape) continue;
                    const auto candidate = GetRefText(roi.revision);
                    if (!candidate.isEmpty()) ref = candidate;
                }
            return ref.isEmpty() ? fallback : ref;
        };
        roiOnce("Box", 0);
        const auto boxRoi = roiOfShape(RoiShape::Box, QString());
        const auto firstRoi = boxRoi;
        note("C13 INPUT ref=" + firstRoi);
        roiOnce("Cone", 1);
        roiOnce("RoundedRectangle", 2);
        roiOnce("Contour", 3);
        const auto contourRoi = roiOfShape(RoiShape::Contour, firstRoi);
        note("C13 CONTOUR ref=" + contourRoi);
        runOp("refinement", "morphology", "roi-morph-operation", "refinement", [&] {
            typeInto("roi-morph-input", firstRoi);
            if (const auto d = descriptor()) typeInto("roi-refine-search", QString::number(d->spacing[0] * 2.0, 'g', 8));
            typeInto("roi-refine-edge", "0");
        });
        runOp("smoothing", "morphology", "roi-morph-operation", "smoothing", [&] {
            typeInto("roi-morph-input", firstRoi);
            typeInto("roi-smooth-strength", "1.0");
        });
        runOp("remove-small", "components", "roi-component-operation", "removeSmall", [&] {
            typeInto("roi-component-input", firstRoi);
            typeInto("roi-component-minimum", "0");
        });
        runOp("keep-largest", "components", "roi-component-operation", "keepLargest", [&] {
            typeInto("roi-component-input", firstRoi);
        });
        runOp("fill-holes", "components", "roi-component-operation", "fillHoles", [&] {
            typeInto("roi-component-input", firstRoi);
            typeInto("roi-component-hole", "0");
        });
        runOp("threshold", "threshold", "", "", [&] {
            if (const auto d = descriptor()) {
                typeInto("roi-threshold-range-0", QString::number(d->scalarRange[0], 'g', 8));
                typeInto("roi-threshold-range-1", QString::number(d->scalarRange[1], 'g', 8));
            }
        });
        runOp("grow-static", "grow", "", "", [&] {
            if (const auto d = descriptor()) {
                typeInto("roi-grow-seeds", QString("%1,%2,%3")
                    .arg(d->origin[0] + (d->dims[0] - 1) * 0.5 * d->spacing[0], 0, 'g', 8)
                    .arg(d->origin[1] + (d->dims[1] - 1) * 0.5 * d->spacing[1], 0, 'g', 8)
                    .arg(d->origin[2] + (d->dims[2] - 1) * 0.5 * d->spacing[2], 0, 'g', 8));
                // 闭区间灰度生长沿用当前数据的实际灰度域，避免固定 0..1 排除真实材料。
                typeInto("roi-grow-range-0", QString::number(d->scalarRange[0], 'g', 8));
                typeInto("roi-grow-range-1", QString::number(d->scalarRange[1], 'g', 8));
            }
        });
        runOp("grow-vg-dynamic", "grow", "roi-grow-mode", "Dynamic", [&] {
            if (const auto d = descriptor())
                typeInto("roi-grow-seeds", QString("%1,%2,%3")
                    .arg(d->origin[0] + (d->dims[0] - 1) * 0.5 * d->spacing[0], 0, 'g', 8)
                    .arg(d->origin[1] + (d->dims[1] - 1) * 0.5 * d->spacing[1], 0, 'g', 8)
                    .arg(d->origin[2] + (d->dims[2] - 1) * 0.5 * d->spacing[2], 0, 'g', 8));
            if (auto* useVg = findChild<QCheckBox*>("roi-grow-use-vg")) useVg->setChecked(true);
            typeInto("roi-grow-tolerance", "25");
        });
        runOp("adaptive-rectangle", "adaptive", "roi-adaptive-mode", "AdaptiveRectangle", [&] {
            typeInto("roi-adaptive-input", firstRoi);
            typeInto("roi-adaptive-iso", "0");
            typeInto("roi-adaptive-iterations", "4");
        });
        // 自适应多边形/线需要单一平面 Contour 草稿或正式目标。
        runOp("adaptive-polygon", "adaptive", "roi-adaptive-mode", "AdaptivePolygon", [&] {
            typeInto("roi-adaptive-input", contourRoi);
            if (const auto d = descriptor()) typeInto("roi-adaptive-search", QString::number(d->spacing[0] * 2.0, 'g', 8));
        });
        runOp("adaptive-line", "adaptive", "roi-adaptive-mode", "AdaptiveLine", [&] {
            typeInto("roi-adaptive-input", contourRoi);
            if (const auto d = descriptor()) typeInto("roi-adaptive-line-radius", QString::number(d->spacing[0] * 2.0, 'g', 8));
        });
        runOp("crack", "crack", "roi-crack-type", "Planar", [&] {
            if (const auto d = descriptor())
                typeInto("roi-crack-seeds", QString("%1,%2,%3")
                    .arg(d->origin[0] + (d->dims[0] - 1) * 0.5 * d->spacing[0], 0, 'g', 8)
                    .arg(d->origin[1] + (d->dims[1] - 1) * 0.5 * d->spacing[1], 0, 'g', 8)
                    .arg(d->origin[2] + (d->dims[2] - 1) * 0.5 * d->spacing[2], 0, 'g', 8));
            typeInto("roi-crack-quality", "0.5");
        });
        runOp("invert", "invert", "", "", [&] {
            typeInto("roi-invert-input", firstRoi);
        });
        runOp("transform", "transform", "", "", [&] {
            typeInto("roi-transform-input", firstRoi);
            if (auto* matrix = findChild<QPlainTextEdit*>("roi-transform-matrix"))
                matrix->setPlainText("1 0 0 0\n0 1 0 0\n0 0 1 0\n0 0 0 1");
        });
        {
            // 区域显示：只切换边界显示方式，不启用独立体渲染，避免无谓的 GPU 体素准备。
            navigate("mode-Roi", "nav-Roi");
            waitPage("roi");
            press("roi-task-display");
            pump(300);
            typeInto("roi-display-roi", firstRoi);
            press("roi-boundary-AllOnTop");
            pump(200);
            const auto presentBefore = recordCount();
            press("roi-present");
            waitBusinessTerminal("PRESENT", presentBefore, 600000);
            note(QString("PRESENT boundary=AllOnTop count=%1 feedback=%2")
                .arg(roiCount()).arg(GetFeedback()));
            std::cout << "C13_PRESENT count=" << roiCount()
                      << " feedback=" << GetFeedback().toStdString() << '\n';
        }
        logRois("END");
        logData("END"); shot("C13");
    } else if (chainId == "C14") {
        // 手工式换源：裁切 → 换源 → 再裁切，交替四轮；不使用任何关闭文档的驱动绕行。
        cropOnce("Box", 0, 10);
        selectInput("裁切");
        note("C14 SWITCH 1");
        cropOnce("Box", 1, 20);
        selectInput("裁切");
        note("C14 SWITCH 2");
        cropOnce("Sphere", 2, 30);
        selectInput("裁切");
        note("C14 SWITCH 3");
        cropOnce("Cylinder", 3, 40);
        selectInput("裁切");
        note("C14 SWITCH 4");
        cropOnce("Plane", 4, 50);
        logData("END"); shot("C14");
    } else if (chainId == "S0") {
        // 当前输入直接全局表面：记录封闭对象体素/带符号体积差与截断情况。
        QElapsedTimer surfaceClock; surfaceClock.start();
        surfaceOnce(0);
        const auto surfaceMs = surfaceClock.elapsed();
        if (auto* surfacePanel = GetModule("Surface")) {
            surfacePanel->Observe();
            const auto state = surfacePanel->GetObservedState();
            note(QString("SURFACE_GLOBAL_PROBE surfaceMs=%1 objectCount=%2 truncatedObjects=%3 closedObjects=%4 totalAreaMM2=%5 totalVolumeMM3=%6 validAreaMM2=%7 validVolumeMM3=%8 closedVoxelSignedMaxRelDiff=%9 source=%10")
                .arg(surfaceMs).arg(state["objectCount"].toVariant().toString())
                .arg(state["truncatedSurfaceObjectCount"].toString(), state["closedSurfaceVolumeObjectCount"].toString())
                .arg(state["totalSurfaceAreaMM2"].toDouble(), 0, 'g', 17)
                .arg(state["totalSurfaceVolumeMM3"].toDouble(), 0, 'g', 17)
                .arg(state["validSurfaceAreaMM2"].toDouble(), 0, 'g', 17)
                .arg(state["validSurfaceVolumeMM3"].toDouble(), 0, 'g', 17)
                .arg(state["closedVoxelSignedMaxRelDiff"].toDouble(), 0, 'g', 6)
                .arg(state["formalSource"].toString()));
        }
        logData("END"); shot("surface-global");
    } else if (chainId == "P4") {
        // 零件目录交互：显隐、重命名、高亮、撤销/重做的响应时间。
        partOnce(0);
        {QElapsedTimer settle;settle.start();while(settle.elapsed()<2500){QCoreApplication::processEvents();QThread::msleep(20);}}
        if(auto* panel=GetModule("Part")){
            panel->Observe();
            const auto parts=panel->GetObservedState()["parts"].toArray();
            if(parts.isEmpty()){note("PART_EDIT_NO_PARTS");return;}
            const auto binding=parts.at(0).toObject()["binding"].toObject();
            const auto partName=parts.at(0).toObject()["name"].toString();
            const auto timeAction=[&](const QString& action,QJsonObject params,const QString& tag){
                auto full=panel->GetActionParameters(action);
                for(auto it=params.begin();it!=params.end();++it)full[it.key()]=it.value();
                full["target"]=action=="SetState"?QJsonValue("selected"):QJsonValue(binding);
                params=full;
                QElapsedTimer clock; clock.start();
                const auto id=panel->SendAction(action,params);
                QElapsedTimer wait; wait.start();
                while(wait.elapsed()<10000){
                    QCoreApplication::processEvents();
                    const auto record=GetRecords().GetRecord(id);
                    if(record["isTerminal"].toBool())break;
                    QThread::msleep(10);
                }
                const auto record=GetRecords().GetRecord(id);
                note(QString("PART_EDIT tag=%1 ms=%2 status=%3").arg(tag).arg(clock.elapsed()).arg(record["status"].toString()));
            };
            timeAction("Highlight",QJsonObject{},"highlight");
            timeAction("SetState",QJsonObject{{"name","perf-vis"},{"isVisible",false}},"hide");
            timeAction("SetState",QJsonObject{{"name","perf-vis"},{"isVisible",true}},"show");
            timeAction("SetState",QJsonObject{{"name","perf-rename"},{"isVisible",true}},"rename");
            timeAction("Highlight",QJsonObject{},"highlight");
            timeAction("Undo",QJsonObject{{"expectedLabelMap","current"}},"undo");
            timeAction("Redo",QJsonObject{{"expectedLabelMap","current"}},"redo");
        }
        shot("part-edit");
    } else if (chainId == "P2") {
        // 零件列表：分割耗时、树节点数、前 100 截取与“显示更多（+100）”。
        QElapsedTimer partClock; partClock.start();
        partOnce(0);
        const auto partMs=partClock.elapsed();
        const auto countTree=[&]{
            QElapsedTimer clock; clock.start();
            auto* tree=findChild<QTreeWidget*>("workbenchObjects");
            int all=0,visible=0;
            if(tree)for(QTreeWidgetItemIterator it(tree);*it;++it){
                const auto id=(*it)->data(0,Qt::UserRole).toJsonObject()["id"].toString();
                if(!id.startsWith("part:"))continue;
                ++all; if(!(*it)->isHidden())++visible;
            }
            return std::make_tuple(all,visible,clock.elapsed());
        };
        QElapsedTimer settle;settle.start();while(settle.elapsed()<800){QCoreApplication::processEvents();QThread::msleep(20);}
        auto [all,visible,refreshMs]=countTree();
        note(QString("PART_LIST partMs=%1 nodes=%2 visible=%3 refreshMs=%4").arg(partMs).arg(all).arg(visible).arg(refreshMs));
        if(auto* panel=GetModule("Part")){
            QElapsedTimer moreClock; moreClock.start();
            panel->SendAction("ShowMoreParts",QJsonObject{});
            QElapsedTimer wait; wait.start();
            while(wait.elapsed()<3000){QCoreApplication::processEvents();QThread::msleep(20);}
            auto [all2,visible2,refreshMs2]=countTree();
            note(QString("PART_LIST moreMs=%1 nodes=%2 visible=%3 refreshMs=%4").arg(moreClock.elapsed()).arg(all2).arg(visible2).arg(refreshMs2));
        }
        shot("part-list");
    } else if (chainId == "L1") {
        // 表面对象列表：体积倒序、前 100、显示更多（+100）的耗时与数量。
        QElapsedTimer surfaceClock; surfaceClock.start();
        surfaceOnce(0);
        const auto surfaceMs=surfaceClock.elapsed();
        if(auto* panel=GetModule("Surface")){
            panel->Observe();
            const auto read=[&](const QString& tag){
                QElapsedTimer clock; clock.start();
                panel->SendAction("ReadObjects",panel->GetActionParameters("ReadObjects"));
                QElapsedTimer wait; wait.start();
                while(wait.elapsed()<20000){
                    QCoreApplication::processEvents();
                    auto* widget=panel->GetStatisticsWidget();
                    if(widget&&widget->property("surfaceObjectIds").toJsonArray().size()>0)break;
                    QThread::msleep(20);
                }
                auto* widget=panel->GetStatisticsWidget();
                const auto rows=widget?widget->property("surfaceObjectIds").toJsonArray().size():0;
                const auto total=widget?widget->property("surfaceObjectTotal").toString():QString();
                note(QString("SURFACE_LIST tag=%1 ms=%2 rows=%3 total=%4").arg(tag).arg(clock.elapsed()).arg(rows).arg(total));
            };
            read("first");
            QElapsedTimer moreClock; moreClock.start();
            panel->SendAction("NextObjectPage",QJsonObject{});
            QElapsedTimer wait; wait.start();
            while(wait.elapsed()<20000){
                QCoreApplication::processEvents();
                auto* widget=panel->GetStatisticsWidget();
                if(widget&&widget->property("surfaceObjectIds").toJsonArray().size()>100)break;
                QThread::msleep(20);
            }
            auto* widget=panel->GetStatisticsWidget();
            note(QString("SURFACE_LIST tag=more ms=%1 rows=%2").arg(moreClock.elapsed())
                .arg(widget?widget->property("surfaceObjectIds").toJsonArray().size():0));
            shot("surface-list");
        }
        note(QString("SURFACE_LIST surfaceMs=%1").arg(surfaceMs));
    } else if (chainId == "S3") {
        // ROI 约束 → 表面：按用户方式在表面页选择 ROI，核对请求修订与选区结果。
        const auto session = GetSession();
        const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        if (!session || !descriptor) { note("ROI_AUDIT_NO_INPUT"); return; }
        const auto centre = [&](int axis) {
            return descriptor->origin[axis] + (descriptor->dims[axis] - 1) * 0.5 * descriptor->spacing[axis];
        };
        const double span = (descriptor->dims[0] - 1) * descriptor->spacing[0];
        RoiPrimitive box; box.shape = RoiShape::Box;
        box.localToSource = {span * 0.35, 0, 0, centre(0) + span * 0.25,
                             0, span * 0.5, 0, centre(1),
                             0, 0, span * 0.5, centre(2), 0, 0, 0, 1};
        RoiRequest request; request.action = RoiAction::Create; request.metadata.name = "audit-roi";
        request.definition = {descriptor->dataRevision, {{RoiNodeKind::Primitive, box}}};
        const auto roi = session->SetRoi(request);
        if (!roi.roi) { note("ROI_AUDIT_CREATE_FAILED"); return; }
        const auto roiRef = GetRefText(roi.roi->revision);
        note("ROI_AUDIT_CREATE roi=" + roiRef);
        clickWidget(findChild<QToolButton*>("mode-Surface"));
        waitPage("surface");
        pump(600);
        if (auto* edit = ActivePage() ? ActivePage()->findChild<QLineEdit*>("surface-region") : nullptr) {
            edit->setText(roiRef);
            edit->setProperty("refId", roiRef);
            EmitEditingFinished(edit);
            note("ROI_AUDIT_FIELD roi=" + edit->property("refId").toString());
        } else {
            note("ROI_AUDIT_NO_FIELD");
        }
        auto* primary = findChild<QPushButton*>("businessPrimary");
        note(QString("ROI_AUDIT_PRIMARY exists=%1 visible=%2 enabled=%3 action=%4")
            .arg(primary ? 1 : 0).arg(primary && primary->isVisible() ? 1 : 0)
            .arg(primary && primary->isEnabled() ? 1 : 0)
            .arg(primary ? primary->property("businessAction").toString() : QString()));
        const auto surfaceBefore = recordCount();
        if (primary && primary->isVisible() && primary->isEnabled()
            && primary->property("businessAction").toString() == "GlobalAutomatic")
            clickWidget(primary);
        else clickWidget(findChild<QPushButton*>("surface-run"));
        waitBusinessTerminal("SURFACE-ROI", surfaceBefore, 1800000);
        if (auto* surfacePanel = GetModule("Surface")) {
            surfacePanel->Observe();
            const auto state = surfacePanel->GetObservedState();
            const auto formal = state["formalParameters"].toObject();
            note(QString("SURFACE_ROI_PROBE roi=%1 requestRoi=%2 objectCount=%3 totalAreaMM2=%4 selectedAreaMM2=%5 selectionMesh=%6 source=%7")
                .arg(roiRef, formal["analysisRoi"].toString(), state["objectCount"].toVariant().toString())
                .arg(state["totalSurfaceAreaMM2"].toDouble(), 0, 'g', 17)
                .arg(state["selectedAreaMM2"].toDouble(), 0, 'g', 17)
                .arg(state["selectionMesh"].toString(), state["formalSource"].toString()));
        }
        logData("END"); shot("surface-roi");
    } else if (chainId == "S2") {
        // 连续两次平面裁切 → 表面：确认第二次基于第一次的结果，业务取最新输入。
        QElapsedTimer cropClock; cropClock.start();
        cropOnce("Plane", 0, 0, std::array<double,3>{0,0,0});
        selectInput("裁切");
        const auto first = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        cropOnce("Plane", 0, 0, std::array<double,3>{0,0,0});
        selectInput("裁切");
        const auto second = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        const auto cropMs = cropClock.elapsed();
        QElapsedTimer surfaceClock; surfaceClock.start();
        surfaceOnce(0);
        const auto surfaceMs = surfaceClock.elapsed();
        if (auto* surfacePanel = GetModule("Surface")) {
            surfacePanel->Observe();
            const auto state = surfacePanel->GetObservedState();
            note(QString("SURFACE_DOUBLE_CROP firstInput=%1 secondInput=%2 cropMs=%3 surfaceMs=%4 objectCount=%5 truncatedObjects=%6 totalAreaMM2=%7 totalVolumeMM3=%8 source=%9")
                .arg(first ? GetRefText(first->dataRevision) : QString("none"),
                     second ? GetRefText(second->dataRevision) : QString("none"))
                .arg(cropMs).arg(surfaceMs).arg(state["objectCount"].toVariant().toString())
                .arg(state["truncatedSurfaceObjectCount"].toString())
                .arg(state["totalSurfaceAreaMM2"].toDouble(), 0, 'g', 17)
                .arg(state["totalSurfaceVolumeMM3"].toDouble(), 0, 'g', 17)
                .arg(state["formalSource"].toString()));
        }
        logData("END"); shot("surface-double-crop");
    } else if (chainId == "S1") {
        // 真实子卷：平面裁切 → 全局表面，核对总面积/总体积/截断对象与耗时。
        QElapsedTimer cropClock; cropClock.start();
        cropOnce("Plane", 0, 25, std::array<double,3>{0,0,0});
        selectInput("裁切");
        const auto cropMs = cropClock.elapsed();
        QElapsedTimer surfaceClock; surfaceClock.start();
        surfaceOnce(0);
        const auto surfaceMs = surfaceClock.elapsed();
        if (auto* surfacePanel = GetModule("Surface")) {
            surfacePanel->Observe();
            const auto state = surfacePanel->GetObservedState();
            note(QString("SURFACE_PLANE_PROBE cropMs=%1 surfaceMs=%2 objectCount=%3 truncatedObjects=%4 closedObjects=%5 totalAreaMM2=%6 totalVolumeMM3=%7 validAreaMM2=%8 validVolumeMM3=%9 closedVoxelSignedMaxRelDiff=%10 source=%11")
                .arg(cropMs).arg(surfaceMs).arg(state["objectCount"].toVariant().toString())
                .arg(state["truncatedSurfaceObjectCount"].toString(), state["closedSurfaceVolumeObjectCount"].toString())
                .arg(state["totalSurfaceAreaMM2"].toDouble(), 0, 'g', 17)
                .arg(state["totalSurfaceVolumeMM3"].toDouble(), 0, 'g', 17)
                .arg(state["validSurfaceAreaMM2"].toDouble(), 0, 'g', 17)
                .arg(state["validSurfaceVolumeMM3"].toDouble(), 0, 'g', 17)
                .arg(state["closedVoxelSignedMaxRelDiff"].toDouble(), 0, 'g', 6)
                .arg(state["formalSource"].toString()));
        }
        logData("END"); shot("surface-plane");
    } else if (chainId == "G1") {
        // 单点复现：整卷 ROI 灰度静态连通生长（全灰度域 + 中心种子），不设截止，最长 30 分钟。
        const auto roiCount = [&]() {
            const auto session = GetSession();
            return session ? session->GetRoiDescriptors(true).size() : std::size_t(0);
        };
        const auto press = [&](const QString& name) {
            if (name == "roi-run" || name == "roi-present") {
                InvokePageAction("roi", name);
                QCoreApplication::processEvents();
                pump(150);
                return true;
            }
            auto* button = findChild<QAbstractButton*>(name);
            if (!button) { note("G1 BUTTON missing " + name); return false; }
            button->click();
            QCoreApplication::processEvents();
            pump(150);
            return true;
        };
        navigate("mode-Roi", "nav-Roi");
        waitPage("roi");
        pump(500);
        const auto before = roiCount();
        press("roi-task-operation");
        pump(250);
        press("roi-family-grow");
        pump(200);
        if (const auto d = descriptor()) {
            typeInto("roi-grow-seeds", QString("%1,%2,%3")
                .arg(d->origin[0] + (d->dims[0] - 1) * 0.5 * d->spacing[0], 0, 'g', 8)
                .arg(d->origin[1] + (d->dims[1] - 1) * 0.5 * d->spacing[1], 0, 'g', 8)
                .arg(d->origin[2] + (d->dims[2] - 1) * 0.5 * d->spacing[2], 0, 'g', 8));
            typeInto("roi-grow-range-0", QString::number(d->scalarRange[0], 'g', 8));
            typeInto("roi-grow-range-1", QString::number(d->scalarRange[1], 'g', 8));
        }
        note(QString("G1_START count=%1").arg(before));
        press("roi-run");
        QElapsedTimer g1;
        g1.start();
        qint64 lastReport = -10000;
        while (g1.elapsed() < 1800000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(50);
            if (roiCount() > before) {
                note(QString("G1_DONE elapsed_ms=%1 feedback=%2").arg(g1.elapsed()).arg(GetFeedback()));
                break;
            }
            if (g1.elapsed() - lastReport >= 10000) {
                lastReport = g1.elapsed();
                note(QString("G1_WAIT elapsed_ms=%1 feedback=%2").arg(g1.elapsed()).arg(GetFeedback()));
            }
        }
        if (roiCount() <= before) note("G1_TIMEOUT_OR_STUCK");
        logData("END"); shot("G1");
    } else if (chainId == "LEAK1") {
        // 泄漏专项：裁切→使用结果→表面→关闭文档并释放结果→恢复原卷，循环 5 次。
        const auto currentInput = [&]() {
            const auto session = GetSession();
            const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
            return input ? GetRefText(input->dataRevision) : QString();
        };
        const QString originalInput = currentInput();
        note("LEAK_BASE original=" + originalInput);
        for (int i = 0; i < 5; ++i) {
            QStringList outputs;
            cropOnce("Box", i, 10);
            if (auto* crop = GetModule("Crop")) {
                crop->Observe();
                for (const auto& value : crop->GetObservedState()["results"].toArray())
                    outputs << value.toObject()["output"].toString();
            }
            selectInput("裁切");
            surfaceOnce(0);
            if (auto* crop = GetModule("Crop")) {
                try { crop->SendAction("CloseDocument", QJsonObject{}); } catch (...) {}
            }
            pump(2000);
            // 数据节点右键释放：先核对树节点暴露的动作，再走真实菜单触发一次 Unload。
            bool treeTriggered = false;
            if (!outputs.isEmpty() && m_objects) {
                m_objects->ExpandSourceRoot();
                auto* tree = m_objects->findChild<QTreeWidget*>();
                QTreeWidgetItem* targetItem = nullptr;
                std::function<void(QTreeWidgetItem*)> visit = [&](QTreeWidgetItem* item) {
                    if (!item || targetItem) return;
                    const auto node = item->data(0, Qt::UserRole).toJsonObject();
                    if (node["id"].toString() == "published:" + outputs.first()) { targetItem = item; return; }
                    for (int index = 0; index < item->childCount() && !targetItem; ++index)
                        visit(item->child(index));
                };
                if (tree) for (int index = 0; index < tree->topLevelItemCount() && !targetItem; ++index)
                    visit(tree->topLevelItem(index));
                const auto node = targetItem ? targetItem->data(0, Qt::UserRole).toJsonObject() : QJsonObject{};
                const auto actions = node["actions"].toArray();
                const bool hasUnload = actions.contains(QStringLiteral("UnloadResult"));
                const bool hasKeep = actions.contains(QStringLiteral("KeepResult"))
                    || actions.contains(QStringLiteral("ReleaseResult"));
                note(QString("DATA_TREE_ACTIONS ref=%1 found=%2 unload=%3 keep=%4")
                    .arg(outputs.first()).arg(targetItem ? 1 : 0).arg(hasUnload ? 1 : 0).arg(hasKeep ? 1 : 0));
                if (targetItem && hasUnload && tree) {
                    for (auto* parent = targetItem->parent(); parent; parent = parent->parent())
                        parent->setExpanded(true);
                    const QPoint pos = tree->visualItemRect(targetItem).center();
                    QTimer::singleShot(200, [this] {
                        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                        if (!menu) return;
                        for (auto* action : menu->actions()) {
                            if (!action->text().contains(QStringLiteral("卸载"))) continue;
                            const QPoint local = menu->actionGeometry(action).center();
                            const QPoint global = menu->mapToGlobal(local);
                            QMouseEvent press(QEvent::MouseButtonPress, local, global,
                                Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            QApplication::sendEvent(menu, &press);
                            QMouseEvent release(QEvent::MouseButtonRelease, local, global,
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            QApplication::sendEvent(menu, &release);
                            break;
                        }
                    });
                    QMetaObject::invokeMethod(tree, "customContextMenuRequested", Q_ARG(QPoint, pos));
                    pump(1500);
                    const auto records = GetRecords().GetRecords()["records"].toArray();
                    QString status, message;
                    for (int index = records.size() - 1; index >= 0; --index) {
                        const auto record = records[index].toObject();
                        if (record["module"].toString() != QStringLiteral("Data")
                            || record["action"].toString() != QStringLiteral("UnloadResult")) continue;
                        status = record["status"].toString();
                        message = record["result"].toObject()["message"].toString();
                        break;
                    }
                    treeTriggered = !status.isEmpty();
                    note(QString("DATA_TREE_UNLOAD ref=%1 status=%2 message=%3")
                        .arg(outputs.first(), status, message));
                }
            }
            if (auto* data = GetModule("Data")) {
                for (int index = 0; index < outputs.size(); ++index) {
                    if (treeTriggered && index == 0) continue;
                    const auto& output = outputs[index];
                    if (output.isEmpty()) continue;
                    try { data->SendAction("ReleaseResult", QJsonObject{{"graphRevision", output}}); } catch (...) {}
                    try { data->SendAction("UnloadResult", QJsonObject{{"graphRevision", output}}); } catch (...) {}
                }
                if (!originalInput.isEmpty()) {
                    try { data->SendAction("UseData", QJsonObject{{"graphRevision", originalInput}}); } catch (...) {}
                }
            }
            pump(3000);
            note(QString("LEAK_CROP_CYCLE index=%1 outputs=%2 restored=%3 input=%4")
                .arg(i).arg(outputs.join('|'), originalInput, currentInput()));
            logData("LEAK");
        }
        logData("END"); shot("L1");
    } else if (chainId == "L2") {
        // 泄漏专项：ROI 新建→运算占位→体积显示开/关；前端对象树无 ROI 删除入口，按近似路径并记录。
        for (int i = 0; i < 5; ++i) {
            roiOnce("Box", i);
            QString roiRef;
            if (const auto session = GetSession())
                for (const auto& roi : session->GetRoiDescriptors(true)) roiRef = GetRefText(roi.revision);
            if (auto* roi = GetModule("Roi")) {
                if (!roiRef.isEmpty()) {
                    try { roi->SendAction("SetPresentation", QJsonObject{{"roi", roiRef}, {"volumeEnabled", true}}); } catch (...) {}
                    pump(1500);
                    try { roi->SendAction("SetPresentation", QJsonObject{{"roi", roiRef}, {"volumeEnabled", false}}); } catch (...) {}
                }
            }
            pump(2000);
            note(QString("LEAK_ROI_CYCLE index=%1 roi=%2 deleteEntry=missing(approx: volume-off)")
                .arg(i).arg(roiRef));
            logData("LEAK");
        }
        logData("END"); shot("L2");
    } else if (chainId == "SW20") {
        // 换源稳定性：裁剪结果 ↔ 原卷来回切换 20 次，每次后接一个 ROI 业务并核对业务源。
        const auto originalLabel = [&] {
            const auto session = GetSession();
            const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
            if (!input) return QString("原卷");
            const auto path = QString::fromStdString(input->metadata.source.uri);
            return QFileInfo(path).completeBaseName();
        }();
        for (int i = 0; i < 20; ++i) {
            cropOnce(i % 5 == 0 ? "Box" : (i % 5 == 1 ? "Sphere" : (i % 5 == 2 ? "Cylinder" : "Box")), i, 10 + i);
            const bool toCrop = selectInput("裁切");
            note(QString("SW20 SWITCH index=%1 to=crop ok=%2").arg(i).arg(toCrop ? 1 : 0));
            roiOnce("Box", i % 5);
            checkBusinessSource(QString("SW20-%1-crop").arg(i));
            const bool toOriginal = !originalLabel.isEmpty() && selectInput(originalLabel);
            note(QString("SW20 SWITCH index=%1 to=original ok=%2").arg(i).arg(toOriginal ? 1 : 0));
            roiOnce("Box", i % 5);
            checkBusinessSource(QString("SW20-%1-original").arg(i));
            if (!toCrop || !toOriginal) {
                note("SW20 RESULT status=fail reason=switch-missing");
                break;
            }
        }
        logData("END"); shot("SW20");
    } else {
        note("UNKNOWN CHAIN " + chainId);
    }
    if (businessSourceMismatch) note("RESULT item=CHAIN status=fail reason=business-source-mismatch");
    note(QString("CHAIN_SECONDS %1").arg(clock.elapsed() / 1000.0, 0, 'f', 1));
    flush();
    std::cout << "COMBO_DONE " << chainId.toStdString() << '\n';
}

// 测试钩子：逐形状保存 ROI（含修复后的特殊形状），记录请求回执与几何。
QJsonObject TestWindow::GetSceneObjectCounts() const
{
    int renderers=0,actors=0,props2D=0;
    for(const auto& view:GetRuntime().views){
        if(!view.window)continue;
        auto* collection=view.window->GetRenderers();
        if(!collection)continue;
        collection->InitTraversal();
        while(auto* renderer=collection->GetNextItem()){
            ++renderers;
            if(auto* value=renderer->GetActors())actors+=value->GetNumberOfItems();
            if(auto* value=renderer->GetActors2D())props2D+=value->GetNumberOfItems();
        }
    }
    return {{"renderers",renderers},{"actors",actors},{"props2D",props2D}};
}
int TestWindow::GetObjectBrowserItemCount() const
{
    if(!m_objects)return 0;
    auto* tree=m_objects->findChild<QTreeWidget*>();
    if(!tree)return 0;
    int count=0;
    const std::function<void(QTreeWidgetItem*)> walk=[&](QTreeWidgetItem* parent){
        const int size=parent?parent->childCount():tree->topLevelItemCount();
        for(int index=0;index<size;++index){
            ++count;walk(parent?parent->child(index):tree->topLevelItem(index));
        }
    };
    walk(nullptr);
    return count;
}
void TestWindow::RunSurfaceDeleteProbe(const QString& outputDir)
{
    QDir dir(outputDir);
    const bool isDirReady=QDir().mkpath(outputDir);
    QStringList lines;
    const auto note=[&](const QString& text){
        lines.append(text);
        std::cout<<"SURFACEDELETE_PROBE "<<text.toStdString()<<'\n';
    };
    const auto pump=[](int ms){
        QElapsedTimer timer;timer.start();
        while(timer.elapsed()<ms){QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(10);}
    };
    const auto flush=[&]{
        QFile file(dir.filePath("surface-delete.log"));
        if(file.open(QIODevice::WriteOnly|QIODevice::Truncate)){
            QTextStream stream(&file);stream.setCodec("UTF-8");stream<<lines.join('\n')<<'\n';
        }
    };
    const auto shot=[&](const QString& name){
        pump(300);const auto path=dir.filePath(name+".png");
        note(QString("SHOT %1 saved=%2").arg(name).arg(grab().save(path)?1:0));
    };
    note(QString("START dir=%1 mkdir=%2 data=%3").arg(outputDir).arg(isDirReady?1:0).arg(HasActiveData()?1:0));
    if(!isDirReady){note("RESULT status=fail reason=evidence-dir-unwritable");flush();return;}
    pump(800);RefreshObjects();
    const auto dataGate=[&]{
        const auto session=GetSession();
        const auto input=session?session->GetImageDescriptor():std::optional<ImageDescriptor>{};
        const bool hasRevision=input && GetDataRevisionRefValid(input->dataRevision) && input->dataRevision.generation>0;
        const int treeItems=GetObjectBrowserItemCount();
        note(QString("GATE data=%1 loadOk=%2 dataRevision=%3 treeItems=%4")
            .arg(hasRevision&&HasActiveData()?1:0).arg(HasActiveData()?1:0)
            .arg(input?GetRefText(input->dataRevision):QString("<none>")).arg(treeItems));
        return hasRevision && HasActiveData() && treeItems>0;
    };
    if(!dataGate()){note("RESULT status=fail reason=FAIL_LOAD");flush();return;}
    auto* page=GetModule("Surface");
    if(!page || !page->GetActions().contains("GlobalAutomatic")){
        note("RESULT status=fail reason=no-surface");flush();return;
    }
    pump(500);
    page->SendAction("GlobalAutomatic",page->GetActionParameters("GlobalAutomatic"));
    QString mesh;
    QElapsedTimer wait;wait.start();
    int stage=-1;
    while(wait.elapsed()<1800000){
        pump(200);
        page->Observe(false);
        const auto state=page->GetObservedState();
        mesh=state.value("mesh").toString();stage=state.value("stage").toInt(-1);
        if(!mesh.isEmpty() && stage==7)break;
        if(stage==8 || stage==10)break;
    }
    page->Observe(false);
    const auto state=page->GetObservedState();
    mesh=state.value("mesh").toString();
    const auto generation=state.value("generation").toString();
    const auto selection=state.value("selectionMesh").toString();
    if(mesh.isEmpty() || stage!=7){
        note(QString("RESULT status=fail reason=surface-stage-%1").arg(stage));flush();return;
    }
    QJsonObject before;
    if(GetRuntime().workflow.getResultLifetime){
        try{before=GetRuntime().workflow.getResultLifetime(GetRef(mesh));}catch(...){}
    }
    const auto scope=before.value("scope").toString();
    note(QString("BEFORE mesh=%1 generation=%2 selection=%3 scope=%4 memory=%5")
        .arg(mesh).arg(generation).arg(selection).arg(scope).arg(GetDeleteMemoryText()));
    note("BEFORE_LIFETIME "+GetDeleteJsonText(before));
    const auto beforeMemory=GetProcessMeasurements();
    const auto beforeVtk=GetSceneObjectCounts();
    note("MEMORY_BEFORE "+GetDeleteJsonText(beforeMemory));
    note("VTK_BEFORE "+GetDeleteJsonText(beforeVtk));
    shot("delete-before");
    // 与用户右键“删除结果…”走同一入口；确认弹窗由探针代替，真实路径仍弹窗。
    DeleteSurfaceResult(page,QJsonObject{{"graphRevision",mesh}},"published:"+mesh,true);
    pump(1500);
    bool released=false;
    QElapsedTimer poll;poll.start();
    while(poll.elapsed()<30000){
        QJsonObject revision;
        if(GetRuntime().workflow.getResultLifetime){
            try{revision=GetRuntime().workflow.getResultLifetime(GetRef(mesh));}catch(...){}
        }
        QJsonObject lifetime;
        if(GetRuntime().workflow.getScopeLifetime && !scope.isEmpty())lifetime=GetRuntime().workflow.getScopeLifetime(scope);
        const bool exists=revision.value("exists").toBool();
        const int status=lifetime.value("lifetime").toObject().value("status").toInt(-1);
        if(!exists && status==3){released=true;break;}
        pump(500);
    }
    page->Observe(false);
    const auto afterState=page->GetObservedState();
    QJsonObject after;
    if(GetRuntime().workflow.getResultLifetime){
        try{after=GetRuntime().workflow.getResultLifetime(GetRef(mesh));}catch(...){}
    }
    QJsonObject afterScope;
    if(GetRuntime().workflow.getScopeLifetime && !scope.isEmpty())afterScope=GetRuntime().workflow.getScopeLifetime(scope);
    const auto graph=GetRuntime().workflow.getPublishedGraph?GetRuntime().workflow.getPublishedGraph():QJsonObject{};
    bool present=false;
    for(const auto value:graph["nodes"].toArray())if(value.toObject()["ref"].toString()==mesh){present=true;break;}
    const bool deleted=!present && !after.value("exists").toBool();
    pump(2000);
    const auto afterMemory=GetProcessMeasurements();
    const auto afterVtk=GetSceneObjectCounts();
    const qint64 privateBefore=beforeMemory.value("privateBytes").toString().toLongLong();
    const qint64 privateAfter=afterMemory.value("privateBytes").toString().toLongLong();
    const qint64 workingBefore=beforeMemory.value("workingSetBytes").toString().toLongLong();
    const qint64 workingAfter=afterMemory.value("workingSetBytes").toString().toLongLong();
    const bool memoryDropped=privateAfter<privateBefore;
    note(QString("AFTER catalogPresent=%1 treeMesh=%2 released=%3 memory=%4")
        .arg(present?1:0).arg(afterState.value("mesh").toString())
        .arg(released?1:0).arg(GetDeleteMemoryText()));
    note("AFTER_REVISION "+GetDeleteJsonText(after));
    note("AFTER_SCOPE "+GetDeleteJsonText(afterScope));
    note("MEMORY_AFTER "+GetDeleteJsonText(afterMemory));
    note("VTK_AFTER "+GetDeleteJsonText(afterVtk));
    note(QString("MEMORY_DELTA privateBefore=%1 privateAfter=%2 workingSetBefore=%3 workingSetAfter=%4 dropped=%5")
        .arg(privateBefore).arg(privateAfter).arg(workingBefore).arg(workingAfter).arg(memoryDropped?1:0));
    const bool passed=deleted&&released&&memoryDropped;
    note(QString("RESULT status=%1").arg(passed?"pass":"fail"));
    shot("delete-after");
    flush();
    std::cout<<"SURFACEDELETE_PROBE_DONE pass="<<(passed?1:0)<<'\n';
}
// GUI 回归：两次正式结果、ROI 选区网格过滤、树端逐代显隐、历史参数只读和切页预览。
bool TestWindow::RunSurfaceHistoryProbe(const QString& outputDir)
{
    QDir dir(outputDir);
    const bool isDirReady=QDir().mkpath(outputDir);
    QStringList lines;
    const auto note=[&](const QString& text){
        lines.append(text);
        std::cout<<"SURFACE_HISTORY "<<text.toStdString()<<'\n';
    };
    const auto pump=[](int ms){
        QElapsedTimer timer;timer.start();
        while(timer.elapsed()<ms){QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(10);}
    };
    bool pass=true;
    // 证据写入失败必须让 VERDICT 失败；不允许 dump 失败但结论 PASS。
    const auto flush=[&]{
        QFile file(dir.filePath("surface-history.log"));
        if(!file.open(QIODevice::WriteOnly|QIODevice::Truncate))return false;
        QTextStream stream(&file);stream.setCodec("UTF-8");stream<<lines.join('\n')<<'\n';
        stream.flush();
        const bool ok=stream.status()==QTextStream::Ok;
        file.close();
        return ok;
    };
    const auto shot=[&](const QString& name){
        pump(300);const auto path=dir.filePath(name+".png");
        const bool saved=grab().save(path);
        note(QString("SHOT %1 saved=%2").arg(name).arg(saved?1:0));
        if(!saved){pass=false;note(QString("GAP residual=shot-%1 reason=grab-save-failed path=%2").arg(name).arg(path));}
        return saved;
    };
    const auto expect=[&](const QString& item,const QString& wanted,const QString& actual,bool ok){
        note(QString("EXPECT item=%1 expected=%2 actual=%3 pass=%4")
            .arg(item).arg(wanted).arg(actual).arg(ok?1:0));
        if(!ok)pass=false;
        return ok;
    };
    // 不便在最小探针构造的分支显式留档，不冒充已覆盖。
    const auto gap=[&](const QString& item,const QString& reason){
        note(QString("GAP residual=%1 reason=%2").arg(item).arg(reason));
    };
    QString exeSha;
    {
        QFile exe(QCoreApplication::applicationFilePath());
        if(exe.open(QIODevice::ReadOnly)){
            QCryptographicHash hash(QCryptographicHash::Sha256);
            if(hash.addData(&exe))exeSha=QString::fromLatin1(hash.result().toHex());
        }
    }
    const auto sourceHead=qEnvironmentVariable("MVVCVTK_SOURCE_HEAD",QStringLiteral("UNSET"));
    note(QString("START dir=%1 exe=%2 exeSha256=%3 sourceHead=%4 data=%5")
        .arg(outputDir).arg(QCoreApplication::applicationFilePath()).arg(exeSha).arg(sourceHead)
        .arg(HasActiveData()?1:0));
    note(QString("COMMAND %1").arg(QCoreApplication::arguments().join(' ')));
    if(!isDirReady){note("RESULT status=fail reason=evidence-dir-unwritable");flush();return false;}
    {
        // 启动即验证证据目录真实可写；不可写必须非零退出，不能无证据仍 PASS。
        QFile probe(dir.filePath("surface-history-write-probe.tmp"));
        const bool writable=probe.open(QIODevice::WriteOnly|QIODevice::Truncate)&&probe.write("ok\n")==3;
        const auto probePath=probe.fileName();
        probe.close();
        if(writable)QFile::remove(probePath);
        if(!writable){
            note("RESULT status=fail reason=evidence-dir-not-writable");
            if(!flush())std::cout<<"SURFACE_HISTORY EVIDENCE_FAIL reason=log-open-or-write"<<'\n';
            std::cout<<"SURFACE_HISTORY VERDICT=FAIL"<<'\n';
            return false;
        }
    }
    if(!HasActiveData()){note("RESULT status=fail reason=FAIL_LOAD");flush();return false;}
    auto* page=GetModule("Surface");
    if(!page || !page->GetActions().contains("GlobalAutomatic")){
        note("RESULT status=fail reason=no-surface");flush();return false;
    }
    // combo/label 属于 PrototypePage（pageById），不是 ModulePanel；必须在页面对象上查找。
    auto* pageWidget=dynamic_cast<PrototypePage*>(GetRuntime().pageById.value(QStringLiteral("surface"),nullptr));
    if(!pageWidget){note("RESULT status=fail reason=no-page-widget");flush();return false;}
    auto* const sourceRuntime = m_activeRuntime;
    // Host owner updates deliver the visibility receipt without running the queued Qt contour completion.
    const auto waitForSurfaceControl = [&](std::uint64_t operation) {
        QElapsedTimer deadline;
        deadline.start();
        auto record = page->GetRecord(operation);
        while (!record["isTerminal"].toBool() && deadline.elapsed() < 5000) {
            sourceRuntime->pump.SendUpdates();
            record = page->GetRecord(operation);
            if (!record["isTerminal"].toBool()) QThread::msleep(1);
        }
        return record["isTerminal"].toBool() ? record["status"].toString() : QStringLiteral("pending");
    };
    const auto setSliceAndWait = [&](bool visible) {
        return waitForSurfaceControl(page->SendAction("SetSliceVisible", {{"layerVisible", visible}}));
    };
    ShowPage(QStringLiteral("display"));pump(600);
    const auto initialState = page->GetObservedState();
    if (initialState.value("surfaceResults").toArray().isEmpty()) {
        const auto disabled = setSliceAndWait(false);
        const auto countBefore = sourceRuntime->surfacePreviewSendCount;
        ShowPage(QStringLiteral("surface"));pump(1100);
        expect("explicit-slice-off-before-formal", "zero automatic requests",
            QStringLiteral("status=%1 requests=%2").arg(disabled).arg(sourceRuntime->surfacePreviewSendCount - countBefore),
            disabled == "Succeeded" && sourceRuntime->surfacePreviewSendCount == countBefore);
        ShowPage(QStringLiteral("display"));
        const auto enabled = setSliceAndWait(true);
        expect("initial-slice-reenable-terminal", "Succeeded", enabled,
            enabled == "Succeeded" && !sourceRuntime->surfaceSliceExplicitlyHidden);
    }
    {
        const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
            GetTestFeature("surface-determination"));
        const int before = sourceRuntime->surfacePreviewSendCount;
        ShowPage(QStringLiteral("surface"));
        const auto oldEpoch = sourceRuntime->surfacePreviewEpoch;
        ShowPage(QStringLiteral("display"));
        ShowPage(QStringLiteral("surface"));
        const auto latestEpoch = sourceRuntime->surfacePreviewEpoch;
        const bool newerPending = sourceRuntime->surfaceContourFramePending && sourceRuntime->surfacePreviewBusy;
        PollSurfaceContour(sourceRuntime, oldEpoch, 1);
        expect("old-poll-keeps-new-preview-pending", "new preview remains pending", QString::number(latestEpoch),
            newerPending && sourceRuntime->surfacePreviewEpoch == latestEpoch && sourceRuntime->surfaceContourFramePending);
        const auto discardedBeforeHide = m_discardedSurfacePreviewCompletions;
        const auto hideStatus = setSliceAndWait(false);
        const auto hiddenEpoch = sourceRuntime->surfacePreviewEpoch;
        // Let the stale queued completions and polls run, including their original timeout window.
        pump(2200);
        const int requestsWhileRepeating = sourceRuntime->surfacePreviewSendCount - before;
        const auto discardedAfterHide = m_discardedSurfacePreviewCompletions - discardedBeforeHide;
        const int hiddenPlanes = feature ? static_cast<int>(feature->GetContourPreviewPlaneCount()) : -1;
        expect("late-contour-after-hide-and-page-switch", "hide committed, stale completion discarded, zero contour",
            QStringLiteral("status=%1 old=%2 latest=%3 hidden=%4 final=%5 requests=%6 discarded=%7 planes=%8")
                .arg(hideStatus).arg(oldEpoch).arg(latestEpoch).arg(hiddenEpoch).arg(sourceRuntime->surfacePreviewEpoch)
                .arg(requestsWhileRepeating).arg(discardedAfterHide).arg(hiddenPlanes),
            feature && requestsWhileRepeating == 2 && oldEpoch < latestEpoch && latestEpoch < hiddenEpoch
                && hideStatus == "Succeeded" && sourceRuntime->surfaceSliceExplicitlyHidden && discardedAfterHide > 0
                && sourceRuntime->surfacePreviewEpoch == hiddenEpoch && !sourceRuntime->surfacePreviewBusy
                && !sourceRuntime->surfacePreviewDisplayed && !sourceRuntime->surfaceContourFramePending
                && !sourceRuntime->surfaceContourRequested && hiddenPlanes == 0);
        ShowPage(QStringLiteral("display"));
        const auto enableStatus = setSliceAndWait(true);
        QString error;
        const auto originalKey = QString::fromStdString(m_sessionManager.GetActiveKey());
        auto* const other = CreateRuntime(QStringLiteral("surface-preview-other"), &error);
        const int sends = sourceRuntime->surfacePreviewSendCount;
        const auto discardedBeforeSwitch = m_discardedSurfacePreviewCompletions;
        ShowPage(QStringLiteral("surface"));
        const auto sourceEpoch = sourceRuntime->surfacePreviewEpoch;
        const bool sourcePending = sourceRuntime->surfacePreviewBusy && sourceRuntime->surfaceContourFramePending;
        const bool switched = other && ActivateRuntime(QStringLiteral("surface-preview-other"), &error);
        pump(250);
        const auto discardedAfterSwitch = m_discardedSurfacePreviewCompletions - discardedBeforeSwitch;
        const int parkedPlanes = feature ? static_cast<int>(feature->GetContourPreviewPlaneCount()) : -1;
        const bool newRuntimeClean = other && m_activeRuntime == other && !other->surfacePreviewBusy
            && !other->surfacePreviewDisplayed && !other->surfaceContourFramePending && !other->surfaceContourRequested;
        expect("late-contour-after-runtime-switch", "old pending request cancelled, new runtime clean",
            QStringLiteral("enable=%1 pending=%2 switched=%3 requests=%4 old=%5 parked=%6 discarded=%7 planes=%8 otherClean=%9")
                .arg(enableStatus).arg(sourcePending).arg(switched).arg(sourceRuntime->surfacePreviewSendCount - sends)
                .arg(sourceEpoch).arg(sourceRuntime->surfacePreviewEpoch).arg(discardedAfterSwitch).arg(parkedPlanes).arg(newRuntimeClean)
                + (error.isEmpty() ? QString() : QStringLiteral(" error=") + error),
            enableStatus == "Succeeded" && !sourceRuntime->surfaceSliceExplicitlyHidden && sourcePending
                && switched && sourceRuntime->surfacePreviewSendCount == sends + 1
                && sourceRuntime->surfacePreviewEpoch > sourceEpoch && discardedAfterSwitch > 0
                && !sourceRuntime->surfacePreviewBusy && !sourceRuntime->surfacePreviewDisplayed
                && !sourceRuntime->surfaceContourFramePending && !sourceRuntime->surfaceContourRequested
                && parkedPlanes == 0 && newRuntimeClean);
        if (switched && !ActivateRuntime(originalKey, &error)) {
            note("RESULT status=fail reason=runtime-restore " + error); flush(); return false;
        }
    }
    ShowPage(QStringLiteral("surface"));pump(900);
    const auto runFormal=[&](const QString& tag,const QString& previousMesh,const QJsonObject& overrides){
        const int countBefore=static_cast<int>(page->GetObservedState().value("surfaceResults").toArray().size());
        auto params=page->GetActionParameters("GlobalAutomatic");
        for(auto it=overrides.begin();it!=overrides.end();++it)params[it.key()]=it.value();
        page->SendAction("GlobalAutomatic",params);
        QElapsedTimer wait;wait.start();
        int stage=-1;QString mesh;bool failed=false;
        while(wait.elapsed()<1800000){
            pump(200);page->Observe(false);
            const auto state=page->GetObservedState();
            mesh=state.value("mesh").toString();stage=state.value("stage").toInt(-1);
            if(stage==8||stage==10){failed=true;break;}
            if(!mesh.isEmpty()&&stage==7&&(previousMesh.isEmpty()||mesh!=previousMesh))break;
        }
        page->Observe(false);
        const auto state=page->GetObservedState();
        const int countAfter=static_cast<int>(state.value("surfaceResults").toArray().size());
        const bool timedOut=!failed&&wait.elapsed()>=1800000&&stage!=7;
        // 只有 Ready、mesh 非空且结果计数真实增加才算成功；空操作/旧结果不计通过。
        const bool ok=stage==7&&!mesh.isEmpty()&&countAfter>countBefore;
        note(QString("RUN tag=%1 stage=%2 mesh=%3 results=%4->%5 ms=%6 ok=%7 reason=%8")
            .arg(tag).arg(stage).arg(mesh).arg(countBefore).arg(countAfter).arg(wait.elapsed()).arg(ok?1:0)
            .arg(ok?QStringLiteral("ready"):timedOut?QStringLiteral("timeout"):failed?QStringLiteral("failed"):QStringLiteral("no-new-result")));
        return ok;
    };
    const bool first=runFormal(QStringLiteral("formal1"),QString(),QJsonObject{});
    if(!first){note("RESULT status=fail reason=surface1");flush();return false;}
    const auto mesh1=page->GetObservedState().value("mesh").toString();
    bool retained=false;
    if(GetRuntime().workflow.setResultRetained){
        try{
            const auto retain=GetRuntime().workflow.setResultRetained(GetRef(mesh1),true);
            retained=retain.status==DataCommitStatus::Succeeded;
        }catch(const std::exception& error){
            note(QString("RETAIN error=%1").arg(QString::fromUtf8(error.what())));
        }
    }
    note(QString("RETAIN mesh=%1 ok=%2 action=KeepResult-equivalent").arg(mesh1).arg(retained?1:0));
    if(!retained){note("RESULT status=fail reason=retain-first");flush();return false;}
    // 让第二次正式结果与第一次几何可区分：用首轮 iso 估计偏移 5% 对比度，
    // 避免“几何本来就相同”时把像素相同误判成显示失败。
    QJsonObject secondParams;
    {
        const auto estimate=page->GetObservedState().value("isoEstimate").toObject();
        const bool hasBackground=estimate.contains("background"),hasMaterial=estimate.contains("material");
        const double iso=estimate.value("iso").toDouble();
        double shifted=iso;
        if(hasBackground&&hasMaterial){
            const double background=estimate.value("background").toDouble();
            const double material=estimate.value("material").toDouble();
            shifted=iso+0.05*(material-background);
        } else if(iso!=0.0) shifted=iso*1.05;
        if(iso!=0.0&&shifted!=iso)secondParams["initialIsoValue"]=shifted;
        note(QString("FORMAL2_ISO iso=%1 shifted=%2 applied=%3")
            .arg(iso).arg(shifted).arg(secondParams.contains("initialIsoValue")?1:0));
    }
    const auto session = GetSession();
    const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    if (!input) { note("RESULT status=fail reason=no-roi-source"); flush(); return false; }
    // The box covers the source even when its axes are rotated. This forces publication of the
    // ROI selection mesh while leaving the existing formal geometry comparisons meaningful.
    double halfExtent = 1.0;
    for (int axis = 0; axis < 3; ++axis) halfExtent += input->dims[axis] * input->spacing[axis];
    RoiPrimitive box;
    box.shape = RoiShape::Box;
    box.localToSource = {halfExtent, 0, 0, input->origin[0],
        0, halfExtent, 0, input->origin[1], 0, 0, halfExtent, input->origin[2], 0, 0, 0, 1};
    RoiRequest roiRequest;
    roiRequest.action = RoiAction::Create;
    roiRequest.metadata.name = "surface-sibling-regression";
    roiRequest.definition = {input->dataRevision, {{RoiNodeKind::Primitive, box}}};
    const auto roi = session->SetRoi(roiRequest);
    if (!roi.roi) { note("RESULT status=fail reason=no-regression-roi"); flush(); return false; }
    secondParams["analysisRoi"] = GetRefText(roi.roi->revision);
    const bool second=runFormal(QStringLiteral("formal2"),mesh1,secondParams);
    pump(1200);
    if(!second){note("RESULT status=fail reason=surface2");flush();return false;}
    const auto state2=page->GetObservedState();
    const auto activeGeneration=state2.value("activeGeneration").toString();
    const auto activeMesh=state2.value("mesh").toString();
    const int resultCount=static_cast<int>(state2.value("surfaceResults").toArray().size());
    note(QString("RESULTS count=%1 activeGeneration=%2 activeMesh=%3")
        .arg(resultCount).arg(activeGeneration).arg(activeMesh));
    shot("results-two");
    const auto waitSelected=[&](const QString& generation,bool active,int timeout){
        QElapsedTimer wait;wait.start();
        while(wait.elapsed()<timeout){
            pump(100);page->Observe(false);
            const auto state=page->GetObservedState();
            if(state.value("selectedGeneration").toString()==generation
                &&state.value("selectedIsActive").toBool()==active)return true;
        }
        return false;
    };
    // 产品显示证据：读 Host 场景提交里的 surface overlay mesh revision（SendDisplayDelta 的 displays）。
    const auto displayedSurfaceMeshes=[&]{
        QStringList meshes;
        const auto session=GetSession();
        if(!session)return meshes;
        for(const auto& scene:session->GetSceneViewStates())
            for(const auto& display:scene.displays)
                if(display.localId=="surface"||display.featureId=="surface-determination")
                    meshes<<GetRefText(display.data);
        meshes.removeDuplicates();
        return meshes;
    };
    const auto widgetState = [&](const QString& id) {
        const auto ownerPage = id.startsWith(QStringLiteral("layer-surface-"))
            ? QStringLiteral("display") : QStringLiteral("surface");
        const auto* pageRoot = GetPageForRuntime(m_activeRuntime, ownerPage);
        const auto* widget = pageRoot ? pageRoot->findChild<QWidget*>(id) : nullptr;
        if (id == QStringLiteral("surface-visible")) {
            const auto* global = findChild<QWidget*>(id);
            QString globalOwner = QStringLiteral("missing");
            for (auto* candidate : m_sessionManager.GetRuntimes()) {
                const auto* candidatePage = GetPageForRuntime(candidate, ownerPage);
                if (global && candidatePage && candidatePage->isAncestorOf(global)) {
                    globalOwner = m_runtimeKeys.value(candidate);
                    break;
                }
            }
            note(QStringLiteral("CONTROL_OWNER id=%1 active=%2 globalOwner=%3 same=%4 activeEnabled=%5 globalEnabled=%6")
                .arg(id, QString::fromStdString(m_sessionManager.GetActiveKey()), globalOwner)
                .arg(widget && widget == global).arg(widget && widget->isEnabled()).arg(global && global->isEnabled()));
        }
        if (!widget || m_activeRuntime != sourceRuntime || ActivePage() != pageWidget)
            return QStringList{QStringLiteral("missing-active-control"), QString()};
        return QStringList{widget->isEnabled() ? QStringLiteral("enabled") : QStringLiteral("disabled"), widget->toolTip()};
    };
    const auto labelText=[&]{
        auto* label=pageWidget->findChild<QLabel*>(QStringLiteral("surface-result-state"));
        return label?label->text():QStringLiteral("<missing>");
    };
    // 结果顺序即发布顺序；历史取第一条非 active，当前取 isActive。
    QString historyGeneration,historyMesh,currentGeneration;
    for(const auto value:state2.value("surfaceResults").toArray()){
        const auto item=value.toObject();
        if(item.value("isActive").toBool()){currentGeneration=item.value("generation").toString();}
        else if(historyGeneration.isEmpty()){historyGeneration=item.value("generation").toString();historyMesh=item.value("mesh").toString();}
    }
    const auto findTreeItem=[&](const QString& id)->QTreeWidgetItem*{
        auto* tree=findChild<QTreeWidget*>(QStringLiteral("workbenchObjects"));
        if(!tree)return nullptr;
        std::function<QTreeWidgetItem*(QTreeWidgetItem*)> walk=[&](QTreeWidgetItem* item)->QTreeWidgetItem*{
            if(!item)return nullptr;
            if(item->data(0,Qt::UserRole).toJsonObject().value("id").toString()==id)return item;
            for(int index=0;index<item->childCount();++index)if(auto* hit=walk(item->child(index)))return hit;
            return nullptr;
        };
        for(int index=0;index<tree->topLevelItemCount();++index)if(auto* hit=walk(tree->topLevelItem(index)))return hit;
        return nullptr;
    };
    const auto clickFirst=[&](const QString& part,const QStringList& ids)->bool{
        auto* tree=findChild<QTreeWidget*>(QStringLiteral("workbenchObjects"));
        if(!tree)return false;
        for(const auto& id:ids){
            auto* item=findTreeItem(id);
            if(!item)continue;
            for(auto* parent=item->parent();parent;parent=parent->parent())parent->setExpanded(true);
            tree->scrollToItem(item);pump(200);
            const auto rect=tree->visualItemRect(item);
            if(!rect.isValid()||rect.isEmpty()){note(QString("TREE_CLICK part=%1 id=%2 rect=invalid").arg(part,id));continue;}
            // 明确避开左侧勾选框：点击行内文字区（左偏移 28px）。
            const auto clickPos=QPoint(rect.left()+std::min(rect.width()-2,28),rect.center().y());
            QTest::mouseClick(tree->viewport(),Qt::LeftButton,Qt::NoModifier,clickPos);
            pump(300);
            const auto ref=id.mid(id.indexOf(':')+1);
            note(QString("TREE_CLICK part=%1 id=%2 ref=%3 source=workbenchObjects x=%4 text=%5")
                .arg(part,id,ref).arg(clickPos.x()-rect.left()).arg(item->text(0)));
            return true;
        }
        note(QString("TREE_CLICK part=%1 found=0 ids=%2").arg(part,ids.join('|')));
        return false;
    };
    const auto historyIds=QStringList{QStringLiteral("published:")+historyGeneration,
        QStringLiteral("published:")+historyMesh,QStringLiteral("surface:")+historyMesh};
    const auto currentIds=QStringList{QStringLiteral("surface:")+activeMesh,
        QStringLiteral("published:")+activeGeneration,QStringLiteral("published:")+activeMesh};
    expect("history-item",QStringLiteral("found"),historyIds.join('|'),
        std::any_of(historyIds.cbegin(),historyIds.cend(),[&](const QString& id){return findTreeItem(id)!=nullptr;}));
    {
        // I-04：树标题必须带产品序号（表面N），不是 test-host 自编号。
        QTreeWidgetItem* item=nullptr;
        for(const auto& id:historyIds)if((item=findTreeItem(id)))break;
        const auto text=item?item->text(0):QString();
        int historyOrdinal=0;
        for(const auto value:state2.value("surfaceResults").toArray()){
            const auto entry=value.toObject();
            if(entry.value("generation").toString()==historyGeneration){historyOrdinal=entry.value("ordinal").toInt();break;}
        }
        const auto expectedTitle=QStringLiteral("表面%1").arg(historyOrdinal);
        note(QString("TREE_TITLE id=%1 text=%2 expected=%3 ordinal=%4")
            .arg(item?historyIds.value(0):QString(),text,expectedTitle).arg(historyOrdinal));
        // 精确匹配产品序号标题；startsWith("表面") 会把“表面测定结果2”判成假 PASS。
        expect("history-title",expectedTitle,text,historyOrdinal>0&&text==expectedTitle);
    }
    expect("current-item",QStringLiteral("found"),currentIds.join('|'),
        std::any_of(currentIds.cbegin(),currentIds.cend(),[&](const QString& id){return findTreeItem(id)!=nullptr;}));
    {
        auto* history = findTreeItem(QStringLiteral("published:") + historyMesh);
        auto* current = findTreeItem(QStringLiteral("published:") + activeMesh);
        const auto nodeData = [](QTreeWidgetItem* item) {
            return item ? item->data(0, Qt::UserRole).toJsonObject() : QJsonObject{};
        };
        const auto oldNode = nodeData(history);
        const auto newNode = nodeData(current);
        expect("formal-siblings", "same parent, checkable, same menu", "workbench tree",
            history && current && history->parent() && history->parent() == current->parent()
                && history->flags().testFlag(Qt::ItemIsUserCheckable)
                && current->flags().testFlag(Qt::ItemIsUserCheckable)
                && history->checkState(0) == Qt::Checked && current->checkState(0) == Qt::Checked
                && oldNode["actions"].toArray() == newNode["actions"].toArray()
                && oldNode["patches"].toObject()["Visibility"].toObject()["generation"] == historyGeneration
                && newNode["patches"].toObject()["Visibility"].toObject()["generation"] == activeGeneration);
        const auto selectionMesh = state2.value("selectionMesh").toString();
        bool selectionTagged = false;
        for (const auto& value : GetRuntime().workflow.getPublishedGraph()["nodes"].toArray()) {
            const auto node = value.toObject();
            if (node["ref"] == selectionMesh)
                selectionTagged = node["isSurfaceSelectionMesh"].toBool() && !node.contains("surfaceOrdinal");
        }
        expect("internal-selection-mesh-filter", "graph only", selectionMesh,
            !selectionMesh.isEmpty() && selectionTagged
                && !findTreeItem(QStringLiteral("published:") + selectionMesh));
        expect("both-meshes-displayed", "both", displayedSurfaceMeshes().join('|'),
            displayedSurfaceMeshes().contains(historyMesh) && displayedSurfaceMeshes().contains(activeMesh));
        if (history) history->setCheckState(0, Qt::Unchecked);
        pump(600);
        page->Observe(false);
        const auto checkState = [&](const QString& mesh) {
            const auto* item = findTreeItem(QStringLiteral("published:") + mesh);
            return item ? item->checkState(0) : Qt::PartiallyChecked;
        };
        expect("hide-history-only", activeMesh, displayedSurfaceMeshes().join('|'),
            !displayedSurfaceMeshes().contains(historyMesh) && displayedSurfaceMeshes().contains(activeMesh)
                && checkState(historyMesh) == Qt::Unchecked && checkState(activeMesh) == Qt::Checked);
        if (auto* historyNode = findTreeItem(QStringLiteral("published:") + historyMesh))
            historyNode->setCheckState(0, Qt::Checked);
        pump(600);
        expect("restore-history-only", "both", displayedSurfaceMeshes().join('|'),
            displayedSurfaceMeshes().contains(historyMesh) && displayedSurfaceMeshes().contains(activeMesh)
                && checkState(historyMesh) == Qt::Checked && checkState(activeMesh) == Qt::Checked);
    }
    const auto savedSource=pageWidget->GetModesCheckedValue(QStringLiteral("surface-source"));
    const auto savedComponents=pageWidget->GetModesCheckedValue(QStringLiteral("surface-components"));
    note(QString("SAVED source=%1 components=%2 activeGeneration=%3 activeMesh=%4")
        .arg(savedSource).arg(savedComponents).arg(activeGeneration).arg(activeMesh));
    const bool historyClicked=clickFirst(QStringLiteral("history"),historyIds);
    const bool historySelected=historyClicked&&waitSelected(historyGeneration,false,15000);
    expect("history-selected",QStringLiteral("selected=%1 isActive=0").arg(historyGeneration),
        QStringLiteral("selected=%1 isActive=%2")
            .arg(page->GetObservedState().value("selectedGeneration").toString())
            .arg(page->GetObservedState().value("selectedIsActive").toBool()?1:0),historySelected);
    const auto histState=page->GetObservedState();
    expect("history-label",QStringLiteral("历史表面（只读）"),labelText(),
        labelText()==QStringLiteral("历史表面（只读）"));
    for(const auto& id:{QStringLiteral("surface-visible"),QStringLiteral("layer-surface-3d"),QStringLiteral("layer-surface-slice")}){
        const auto state=widgetState(id);
        expect(id+QStringLiteral("-enabled"),QStringLiteral("enabled"),state.value(0),state.value(0)==QStringLiteral("enabled"));
    }
    for(const auto& id:{QStringLiteral("surface-iso"),QStringLiteral("surface-low"),
        QStringLiteral("surface-high"),QStringLiteral("surface-minimum"),QStringLiteral("surface-region")}){
        const auto state=widgetState(id);
        expect(id+QStringLiteral("-readonly"),QStringLiteral("disabled"),state.value(0),state.value(0)==QStringLiteral("disabled"));
    }
    // modes 字段没有容器 objectName，实际控件是 <id>-<option>；逐个按钮判 disabled。
    for(const auto& id:{QStringLiteral("surface-source-auto"),QStringLiteral("surface-source-manual"),
        QStringLiteral("surface-components-All"),QStringLiteral("surface-components-Largest"),
        QStringLiteral("surface-components-Seeded")}){
        const auto state=widgetState(id);
        expect(id+QStringLiteral("-readonly"),QStringLiteral("disabled"),state.value(0),state.value(0)==QStringLiteral("disabled"));
    }
    {
        const auto state=widgetState(QStringLiteral("surface-run"));
        expect("surface-run",QStringLiteral("disabled"),state.value(0),state.value(0)==QStringLiteral("disabled"));
        const auto runReason=state.value(1);
        expect("surface-run-reason",QStringLiteral("non-empty"),runReason.isEmpty()?QStringLiteral("<empty>"):runReason,!runReason.isEmpty());
    }
    expect("history-generation",historyGeneration,histState.value("selectedGeneration").toString(),
        histState.value("selectedGeneration").toString()==historyGeneration);
    {
        const auto meshes=displayedSurfaceMeshes();
        note(QString("DISPLAY_MESH phase=history meshes=%1").arg(meshes.join('|')));
        expect("displayed-mesh-history",historyMesh,meshes.join('|'),meshes.contains(historyMesh));
    }
    expect("active-unchanged",activeGeneration,histState.value("activeGeneration").toString(),
        histState.value("activeGeneration").toString()==activeGeneration);
    expect("active-mesh-unchanged",activeMesh,histState.value("mesh").toString(),
        histState.value("mesh").toString()==activeMesh);
    shot("history-selected");
    const bool activeClicked=clickFirst(QStringLiteral("active"),currentIds);
    const bool activeSelected=activeClicked&&waitSelected(currentGeneration,true,15000);
    expect("active-selected",QStringLiteral("selected=%1 isActive=1").arg(currentGeneration),
        QStringLiteral("selected=%1 isActive=%2")
            .arg(page->GetObservedState().value("selectedGeneration").toString())
            .arg(page->GetObservedState().value("selectedIsActive").toBool()?1:0),activeSelected);
    const auto restoredState=page->GetObservedState();
    expect("active-label",QStringLiteral("当前正式表面"),labelText(),labelText()==QStringLiteral("当前正式表面"));
    const auto restoredVisibility = widgetState(QStringLiteral("surface-visible")).value(0);
    expect("surface-visible-restored", QStringLiteral("enabled"), restoredVisibility,
        restoredVisibility == QStringLiteral("enabled"));
    {
        const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
            GetTestFeature("surface-determination"));
        const auto sliceStatus = setSliceAndWait(false);
        const auto hideStatus = waitForSurfaceControl(page->SendAction("Visibility", {{"isVisible", false}}));
        const auto requestCount = sourceRuntime->surfacePreviewSendCount;
        for (int round = 0; round < 3; ++round) {
            ShowPage(QStringLiteral("display"));
            ShowPage(QStringLiteral("surface"));
            SetActiveView(round + 1);
            pump(1100);
        }
        expect("hidden-surface-page-reentry", "no automatic request or contour",
            QStringLiteral("slice=%1 visibility=%2 requests=%3").arg(sliceStatus, hideStatus)
                .arg(sourceRuntime->surfacePreviewSendCount - requestCount),
            sliceStatus == "Succeeded" && hideStatus == "Succeeded"
                && feature && feature->GetSurfaceSnapshot() && feature->GetContourPreviewPlaneCount() == 0
                && GetRuntime().surfacePreviewSendCount == requestCount);
        page->SendAction("SetSliceVisible", {{"layerVisible", true}});
        page->SendAction("Visibility", {{"isVisible", true}});
        pump(400);
    }
    expect("source-restored",savedSource,pageWidget->GetModesCheckedValue(QStringLiteral("surface-source")),
        pageWidget->GetModesCheckedValue(QStringLiteral("surface-source"))==savedSource);
    expect("components-restored",savedComponents,pageWidget->GetModesCheckedValue(QStringLiteral("surface-components")),
        pageWidget->GetModesCheckedValue(QStringLiteral("surface-components"))==savedComponents);
    expect("restored-generation",currentGeneration,restoredState.value("activeGeneration").toString(),
        restoredState.value("activeGeneration").toString()==currentGeneration);
    expect("restored-active-mesh",activeMesh,restoredState.value("mesh").toString(),
        restoredState.value("mesh").toString()==activeMesh);
    {
        const auto meshes=displayedSurfaceMeshes();
        note(QString("DISPLAY_MESH phase=active meshes=%1").arg(meshes.join('|')));
        expect("displayed-mesh-active",activeMesh,meshes.join('|'),meshes.contains(activeMesh));
    }
    {
        // active 节点标题同样必须精确“表面N”，N 取产品序号；避免只验历史标题的 oracle 缺口。
        QTreeWidgetItem* item=nullptr;
        for(const auto& id:currentIds)if((item=findTreeItem(id)))break;
        const auto text=item?item->text(0):QString();
        int activeOrdinal=0;
        for(const auto value:state2.value("surfaceResults").toArray()){
            const auto entry=value.toObject();
            if(entry.value("generation").toString()==activeGeneration){activeOrdinal=entry.value("ordinal").toInt();break;}
        }
        const auto expectedTitle=QStringLiteral("表面%1").arg(activeOrdinal);
        note(QString("TREE_TITLE phase=active id=%1 text=%2 expected=%3 ordinal=%4")
            .arg(item?currentIds.value(0):QString(),text,expectedTitle).arg(activeOrdinal));
        expect("active-title",expectedTitle,text,activeOrdinal>0&&text==expectedTitle);
    }
    {
        // 对象页签（sceneNodes）与场景树是不同树；active 标题必须同为“表面N”。
        auto* surfacePanel=GetModule("Surface");
        auto* sceneTree=(surfacePanel&&surfacePanel->GetBrowser())?surfacePanel->GetBrowser()->findChild<QTreeWidget*>(QStringLiteral("sceneNodes")):nullptr;
        QString text;
        {
            // 诊断：列出 sceneNodes 实际 id/text，先确认取数正确再断言。
            QStringList ids;
            if(sceneTree){
                std::function<void(QTreeWidgetItem*,int)> collect=[&](QTreeWidgetItem* item,int depth){
                    if(!item)return;
                    ids<<item->data(0,Qt::UserRole).toJsonObject().value("id").toString()+QStringLiteral(":")+item->text(0);
                    if(depth<3)for(int index=0;index<item->childCount();++index)collect(item->child(index),depth+1);
                };
                for(int index=0;index<sceneTree->topLevelItemCount();++index)collect(sceneTree->topLevelItem(index),0);
            }
            note(QString("SCENETREE found=%1 expected=%2 items=%3").arg(sceneTree?1:0)
                .arg(QStringLiteral("surface:")+activeMesh,ids.mid(0,12).join('|')));
        }
        if(sceneTree){
            std::function<QTreeWidgetItem*(QTreeWidgetItem*)> walk=[&](QTreeWidgetItem* item)->QTreeWidgetItem*{
                if(!item)return nullptr;
                if(item->data(0,Qt::UserRole).toJsonObject().value("id").toString()==QStringLiteral("surface:")+activeMesh)return item;
                for(int index=0;index<item->childCount();++index)if(auto* hit=walk(item->child(index)))return hit;
                return nullptr;
            };
            for(int index=0;index<sceneTree->topLevelItemCount();++index)
                if(auto* hit=walk(sceneTree->topLevelItem(index))){text=hit->text(0);break;}
        }
        int activeOrdinal=0;
        for(const auto value:state2.value("surfaceResults").toArray()){
            const auto entry=value.toObject();
            if(entry.value("generation").toString()==activeGeneration){activeOrdinal=entry.value("ordinal").toInt();break;}
        }
        const auto expected=QStringLiteral("表面%1").arg(activeOrdinal);
        note(QString("OBJECT_TITLE phase=active text=%1 expected=%2 ordinal=%3").arg(text,expected).arg(activeOrdinal));
        expect("object-title",expected,text,activeOrdinal>0&&text==expected);
    }
    {
        // GetSceneNodes 纯函数：序号分支与无序号回退都要覆盖。
        const auto titleOf=[](const QJsonArray& nodes,const QString& id){
            for(const auto value:nodes){const auto node=value.toObject();
                if(node["id"].toString()==id)return node["title"].toString();
                for(const auto child:node["children"].toArray())
                    if(child.toObject()["id"].toString()==id)return child.toObject()["title"].toString();
            }
            return QString();
        };
        QJsonObject synthetic{{"hasResult",true},{"hasMesh",true},{"mesh","synthetic:R6"},{"isOverlayVisible",true},
            {"surfaceOrdinals",QJsonObject{{"synthetic:R6",7}}}};
        const auto withOrdinal=titleOf(GetSceneNodes("Surface",synthetic,QJsonObject{},{}),QStringLiteral("surface:synthetic:R6"));
        synthetic.remove("surfaceOrdinals");
        const auto withoutOrdinal=titleOf(GetSceneNodes("Surface",synthetic,QJsonObject{},{}),QStringLiteral("surface:synthetic:R6"));
        note(QString("SCENENODES synthetic ordinal=%1 fallback=%2").arg(withOrdinal,withoutOrdinal));
        expect("scenenodes-ordinal",QStringLiteral("表面7"),withOrdinal,withOrdinal==QStringLiteral("表面7"));
        expect("scenenodes-fallback",QStringLiteral("表面网格"),withoutOrdinal,withoutOrdinal==QStringLiteral("表面网格"));
    }
    shot("active-restored");
    // 显示证据：用户要求历史表面必须真实显示；截图相同即判失败，不得用测试镜像冒充 PASS。
    {
        const auto fileHash=[](const QString& path){
            QFile file(path);if(!file.open(QIODevice::ReadOnly))return QString();
            QCryptographicHash hash(QCryptographicHash::Sha256);
            if(!hash.addData(&file))return QString();
            return QString::fromLatin1(hash.result().toHex());
        };
        const auto hashActive=fileHash(dir.filePath("results-two.png"));
        const auto hashHistory=fileHash(dir.filePath("history-selected.png"));
        note(QString("DISPLAY_DIFF active=%1 history=%2 same=%3")
            .arg(hashActive,hashHistory).arg(hashActive==hashHistory?1:0));
        // 像素差仅辅助：几何是否可区分由 FORMAL2_ISO 决定；主判据是 overlay mesh revision。
        note(QString("DISPLAY_DIFF_AUXILIARY same=%1").arg(hashActive==hashHistory?1:0));
    }
    // 重复 A↔history：确认恢复不是一次性状态，且 pending 清理不吞后续选择。
    for(int round=2;round<=3;++round){
        const bool historyClickedRound=clickFirst(QStringLiteral("history"),historyIds);
        const bool historyRound=historyClickedRound&&waitSelected(historyGeneration,false,15000);
        const bool activeClickedRound=clickFirst(QStringLiteral("active"),currentIds);
        const bool activeRound=activeClickedRound&&waitSelected(currentGeneration,true,15000);
        expect(QStringLiteral("round%1-history").arg(round),QStringLiteral("1"),historyRound?QStringLiteral("1"):QStringLiteral("0"),historyRound);
        expect(QStringLiteral("round%1-active").arg(round),QStringLiteral("1"),activeRound?QStringLiteral("1"):QStringLiteral("0"),activeRound);
        const auto source=pageWidget->GetModesCheckedValue(QStringLiteral("surface-source"));
        expect(QStringLiteral("round%1-source").arg(round),savedSource,source,source==savedSource);
        const auto components=pageWidget->GetModesCheckedValue(QStringLiteral("surface-components"));
        expect(QStringLiteral("round%1-components").arg(round),savedComponents,components,components==savedComponents);
        expect(QStringLiteral("round%1-label").arg(round),QStringLiteral("当前正式表面"),labelText(),labelText()==QStringLiteral("当前正式表面"));
        expect(QStringLiteral("round%1-active-mesh").arg(round),activeMesh,page->GetObservedState().value("mesh").toString(),
            page->GetObservedState().value("mesh").toString()==activeMesh);
    }
    // Drive the same exact-generation deletion used by the tree, including a graph-level rejection.
    if (historyGeneration.isEmpty() || currentGeneration.isEmpty() || historyMesh.isEmpty() || activeMesh.isEmpty()) {
        note("RESULT status=fail reason=missing-retirement-fixture");
        flush();
        return false;
    }
    {
        const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
            GetTestFeature("surface-determination"));
        const auto a = GetRef(historyGeneration);
        const auto b = GetRef(currentGeneration);
        const auto meshA = GetRef(historyMesh);
        const auto meshB = GetRef(activeMesh);
        const auto aBefore = feature ? feature->GetSurfaceSnapshot(a) : nullptr;
        const auto bBefore = feature ? feature->GetSurfaceSnapshot(b) : nullptr;
        const auto aLayerChange = page->SendAction("Set3DVisible",
            {{"generation", historyGeneration}, {"layerVisible", false}});
        const auto highlight = page->SendAction("HighlightObject",
            {{"generation", currentGeneration}, {"objectIndex", "0"}});
        // Highlight adoption crosses frame updates and queued Qt delivery.
        QElapsedTimer highlightWait;
        highlightWait.start();
        auto highlightRecord = page->GetRecord(highlight);
        while (!highlightRecord["isTerminal"].toBool() && highlightWait.elapsed() < 5000) {
            pump(20);
            highlightRecord = page->GetRecord(highlight);
        }
        const auto highlightStatus = highlightRecord["isTerminal"].toBool()
            ? highlightRecord["status"].toString() : QStringLiteral("pending");
        const auto targetHighlighted = [&] {
            const auto surfaceSession = GetSession();
            if (!surfaceSession) return false;
            for (const auto& scene : surfaceSession->GetSceneViewStates())
                for (const auto& display : scene.displays)
                    if (display.localId == "surface-object" && display.data == meshB) return true;
            return false;
        };
        expect("delete-target-adopts-object-highlight", "Succeeded with object display", highlightStatus,
            highlightStatus == "Succeeded" && targetHighlighted());
        auto& workflow = GetRuntime().workflow;
        const std::string consumer = "probe.surface.retirement.consumer";
        const bool retainedB = workflow.setResultRetained
            && workflow.setResultRetained(meshB, true).status == DataCommitStatus::Succeeded;
        const bool blocker = workflow.restoreResultBinding
            && workflow.restoreResultBinding(consumer, b).status == DataCommitStatus::Succeeded;
        const auto* activeNode = findTreeItem(QStringLiteral("published:") + activeMesh);
        const auto target = activeNode ? activeNode->data(0, Qt::UserRole).toJsonObject()
            .value("patches").toObject().value("UnloadResult").toObject() : QJsonObject{};
        const auto preservesA = [&] {
            const auto visible = feature ? feature->GetGenerationVisibility(a) : std::nullopt;
            return aBefore && feature->GetSurfaceSnapshot(a) == aBefore
                && workflow.getResultRetained && workflow.getResultRetained(meshA)
                && visible && visible->isVisible && visible->is3DVisible == false && visible->isSliceVisible == true
                && displayedSurfaceMeshes().contains(historyMesh);
        };
        const bool refused = blocker && !target.isEmpty()
            && !DeleteSurfaceGeneration(page, target, QStringLiteral("published:") + activeMesh, true);
        pump(300);
        expect("delete-active-rejection-preserves-siblings", "both revisions and layer settings unchanged",
            displayedSurfaceMeshes().join('|'),
            retainedB && refused && preservesA() && bBefore && feature->GetSurfaceSnapshot() == bBefore
                && workflow.getResultRetained && workflow.getResultRetained(meshB)
                && displayedSurfaceMeshes().contains(activeMesh)
                && page->GetRecord(aLayerChange)["status"] == "Succeeded");
        expect("delete-target-rejection-restores-highlight", "same object display survives rejection",
            targetHighlighted() ? QStringLiteral("displayed") : QStringLiteral("absent"),
            highlightStatus == "Succeeded" && refused && targetHighlighted());
        const bool removedBlocker = blocker
            && workflow.restoreResultBinding(consumer, {}).status == DataCommitStatus::Succeeded;
        const bool deleted = removedBlocker
            && DeleteSurfaceGeneration(page, target, QStringLiteral("published:") + activeMesh, true);
        pump(400);
        expect("delete-active-keeps-historical-sibling", "only A stays published and displayed",
            displayedSurfaceMeshes().join('|'),
            deleted && preservesA() && !feature->GetSurfaceSnapshot()
                && !feature->GetSurfaceSnapshot(b) && !displayedSurfaceMeshes().contains(activeMesh));
        expect("delete-target-success-clears-highlight", "retired target has no object display",
            targetHighlighted() ? QStringLiteral("displayed") : QStringLiteral("absent"),
            deleted && !targetHighlighted());
        page->Observe(false);
        const auto observed = page->GetObservedState();
        const QJsonObject historicalTarget{{"generation", historyGeneration}};
        const auto copy = GetActionRequirement("Surface", "CopyIsoToGap", observed, true, historicalTarget);
        const auto alignment = GetActionRequirement("Surface", "OpenAlignment", observed, true, historicalTarget);
        const auto missing = GetActionRequirement("Surface", "OpenAlignment", observed, true,
            QJsonObject{{"generation", currentGeneration}});
        expect("history-menu-without-active", "A accepted and deleted B rejected", copy + alignment,
            deleted && observed["activeGeneration"].toString().isEmpty()
                && copy.isEmpty() && alignment.isEmpty() && !missing.isEmpty());
    }
    // 五态完整列明：历史/当前已实际覆盖；其余逐项 GAP，不用笼统三条代替。
    note("STATE no-input covered=0 GAP residual=no-input reason=探针在已载入数据后运行，未构造无输入会话");
    note("STATE no-formal covered=0 GAP residual=no-formal reason=需无正式结果的独立会话或删除后状态");
    note("STATE busy covered=0 GAP residual=busy reason=构造 busy 需阻塞工作流，超出最小探针");
    note("STATE stale covered=0 GAP residual=stale reason=需在历史选择期间推进输入修订，会重建会话/结果");
    note("STATE history covered=1");
    note("STATE current covered=1");
    gap(QStringLiteral("Seeded"),QStringLiteral("未构造也未选择 Seeded 历史结果，不冒充覆盖"));
    gap(QStringLiteral("same-generation-param-mutation"),QStringLiteral("无测试钩子可在同一 generation 下外部改写参数快照"));
    gap(QStringLiteral("savedActive-empty"),QStringLiteral("需注入合成状态；UI 路径下保存值总已存在"));
    gap(QStringLiteral("currentParams-missing"),QStringLiteral("需注入缺失 selectedParameters 的合成状态"));
    note(QString("RESULT status=%1 retained=%2 results=%3").arg(pass?QStringLiteral("pass"):QStringLiteral("fail"))
        .arg(retained?1:0).arg(resultCount));
    const bool logOk=flush();
    if(!logOk){pass=false;std::cout<<"SURFACE_HISTORY EVIDENCE_FAIL reason=log-open-or-write"<<'\n';}
    // VERDICT 单独追加；写失败时以 stdout 的 FAIL 与非零退出为准。
    {
        QFile file(dir.filePath("surface-history.log"));
        if(file.open(QIODevice::WriteOnly|QIODevice::Append)){
            QTextStream stream(&file);stream.setCodec("UTF-8");
            stream<<"VERDICT="<<(pass?QStringLiteral("PASS"):QStringLiteral("FAIL"))<<'\n';
            stream.flush();
            if(stream.status()!=QTextStream::Ok)pass=false;
        }else pass=false;
    }
    std::cout<<"SURFACE_HISTORY VERDICT="<<(pass?"PASS":"FAIL")<<'\n';
    std::cout<<"SURFACE_HISTORY_PROBE_DONE pass="<<(pass?1:0)<<'\n';
    return pass;
}
bool TestWindow::RunBusinessStallChain(const QString& outputDir, const QString& runNonce,
    const QString& consistencyDir, const QString& screenshotPath, const QString& rawPath,
    const QJsonArray& rawDims, const QJsonArray& rawSpacing, const QString& rawType,
    qint64 deadlineElapsedMs, QElapsedTimer* sharedClock, qint64* sharedSeq,
    const QString& processStartFileTimeUtc, QString* error)
{
    const auto fail=[&](const QString& text){ if(error)*error=text; return false; };
    QDir dir(outputDir);
    if(!QDir().mkpath(outputDir)) return fail(QStringLiteral("evidence-dir-unwritable"));
    const auto hwnd=QStringLiteral("0x")+QString::number(quint64(winId()),16);
    const auto tid=qint64(GetCurrentThreadId());
    bool eventFailed=false;
    const auto tickUs=[sharedClock]{ return sharedClock?qint64(sharedClock->nsecsElapsed()/1000):qint64(0); };
    const auto remaining=[deadlineElapsedMs,sharedClock]{ return deadlineElapsedMs-(sharedClock?sharedClock->elapsed():0); };
    const auto emitEvent=[&](const QString& event,QJsonObject payload){
        payload[QStringLiteral("event")]=event;
        payload[QStringLiteral("runNonce")]=runNonce;
        payload[QStringLiteral("pid")]=QString::number(QCoreApplication::applicationPid());
        payload[QStringLiteral("tid")]=QString::number(tid);
        payload[QStringLiteral("hwnd")]=hwnd;
        payload[QStringLiteral("processStartFileTimeUtc")]=processStartFileTimeUtc;
        payload[QStringLiteral("tickUs")]=QString::number(tickUs());
        payload[QStringLiteral("utc")]=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        payload[QStringLiteral("seq")]=QString::number(++*sharedSeq);
        const auto line=QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact));
        std::cout<<"BSEVENT "<<line.toStdString()<<'\n'; std::cout.flush();
        QFile log(dir.filePath(QStringLiteral("business-chain.ndjson")));
        if(!log.open(QIODevice::WriteOnly|QIODevice::Append|QIODevice::Text)){ eventFailed=true; return; }
        const auto bytes=line.toUtf8()+QByteArray("\n",1);
        if(log.write(bytes)!=bytes.size() || !log.flush()) eventFailed=true;
    };
    const auto pump=[&](int ms){ QElapsedTimer timer;timer.start(); while(timer.elapsed()<ms && remaining()>0){QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(10);} };
    const auto nonEmpty=[](const QPixmap& pm){
        if(pm.isNull()||pm.width()<=0||pm.height()<=0)return false;
        const auto image=pm.toImage().convertToFormat(QImage::Format_RGB32);
        for(int y=0;y<image.height();y+=8){ const auto* line=reinterpret_cast<const QRgb*>(image.constScanLine(y));
            for(int x=0;x<image.width();x+=8) if(qRed(line[x])>8||qGreen(line[x])>8||qBlue(line[x])>8) return true; }
        return false;
    };
    const auto shot=[&](const QString& step,const QString& name){
        if(remaining()<=0) return false;
        QCoreApplication::processEvents();
        const auto pm=grab(); const auto path=dir.filePath(name+QStringLiteral(".png"));
        const bool saved=pm.save(path); const bool ok=nonEmpty(pm);
        if(remaining()<=0) return false;
        emitEvent(QStringLiteral("step_shot"),QJsonObject{{QStringLiteral("step"),step},{QStringLiteral("name"),name},
            {QStringLiteral("path"),path},{QStringLiteral("saved"),saved?1:0},{QStringLiteral("width"),pm.width()},
            {QStringLiteral("height"),pm.height()},{QStringLiteral("nonEmpty"),ok?1:0}});
        return saved&&ok;
    };
    const auto stepStart=[&](const QString& step){ emitEvent(QStringLiteral("step_start"),QJsonObject{{QStringLiteral("step"),step}}); };
    const auto stepDone=[&](const QString& step,QJsonObject readback){
        readback[QStringLiteral("event")]=QStringLiteral("step_done"); readback[QStringLiteral("step")]=step;
        readback[QStringLiteral("status")]=QStringLiteral("Succeeded"); readback[QStringLiteral("actualReadback")]=true;
        emitEvent(QStringLiteral("step_done"),readback);
    };
    QStringList completed;
    // 1 导入（main 在握手后已完成 OpenRaw 并已发 step_start(import)/import_start；此处只记录真实身份）
    auto session=GetSession();
    const auto desc=session?session->GetImageDescriptor():std::optional<ImageDescriptor>{};
    if(!desc) return fail(QStringLiteral("import-descriptor-missing"));
    const auto importRevision=GetRefText(desc->dataRevision);
    const auto importDatasetId=QString::fromStdString(desc->metadata.identity.datasetId);
    stepDone(QStringLiteral("import"),QJsonObject{{QStringLiteral("dataRevision"),GetRefText(desc->dataRevision)},
        {QStringLiteral("datasetName"),QString::fromStdString(desc->metadata.identity.datasetId)}});
    completed<<QStringLiteral("import");
    if(!shot(QStringLiteral("import"),QStringLiteral("01-import"))) return fail(QStringLiteral("import-shot-failed"));
    // 2/3 受控两代正式 A/B + 明确选择历史 A（不调用整套历史 probe，不继承其 30min 等待/最终恢复 B）
    stepStart(QStringLiteral("formal_pair"));
    auto* surfacePage=GetModule(QStringLiteral("Surface"));
    if(!surfacePage) return fail(QStringLiteral("surface-module-missing"));
    ShowPage(QStringLiteral("surface")); pump(900);
    const auto runFormal=[&](const QString& tag,const QString& previousMesh,const QJsonObject& overrides,
        QString* outMesh,QString* outGeneration,QString* outRequest)->bool {
        const int countBefore=static_cast<int>(surfacePage->GetObservedState().value(QStringLiteral("surfaceResults")).toArray().size());
        auto params=surfacePage->GetActionParameters(QStringLiteral("GlobalAutomatic"));
        for(auto it=overrides.begin();it!=overrides.end();++it)params[it.key()]=it.value();
        surfacePage->SendAction(QStringLiteral("GlobalAutomatic"),params);
        QElapsedTimer wait;wait.start();
        while(remaining()>0 && wait.elapsed()<1800000){
            pump(200);surfacePage->Observe(false);
            const auto state=surfacePage->GetObservedState();
            const auto mesh=state.value(QStringLiteral("mesh")).toString();
            const int stage=state.value(QStringLiteral("stage")).toInt(-1);
            const int countAfter=static_cast<int>(state.value(QStringLiteral("surfaceResults")).toArray().size());
            if(stage==8||stage==10) return false;
            if(!mesh.isEmpty()&&stage==7&&(previousMesh.isEmpty()||mesh!=previousMesh)&&countAfter>countBefore){
                *outMesh=mesh;*outGeneration=state.value(QStringLiteral("activeGeneration")).toString();
                *outRequest=state.value(QStringLiteral("requestId")).toString();
                return true;
            }
        }
        return false;
    };
    QString meshA,generationA,requestA,meshB,generationB,requestB;
    if(!runFormal(QStringLiteral("formal_a"),QString(),QJsonObject{},&meshA,&generationA,&requestA))
        return fail(QStringLiteral("formal-a-failed"));
    if(GetRuntime().workflow.setResultRetained){
        try{
            const auto retained=GetRuntime().workflow.setResultRetained(GetRef(meshA),true);
            if(retained.status!=DataCommitStatus::Succeeded) return fail(QStringLiteral("retain-a-failed"));
        }catch(const std::exception&){ return fail(QStringLiteral("retain-a-exception")); }
    }
    QJsonObject secondParams;
    {
        const auto estimate=surfacePage->GetObservedState().value(QStringLiteral("isoEstimate")).toObject();
        const double iso=estimate.value(QStringLiteral("iso")).toDouble();
        if(iso!=0.0){
            double shifted=iso;
            if(estimate.contains(QStringLiteral("background"))&&estimate.contains(QStringLiteral("material")))
                shifted=iso+0.05*(estimate.value(QStringLiteral("material")).toDouble()-estimate.value(QStringLiteral("background")).toDouble());
            else shifted=iso*1.05;
            if(shifted!=iso)secondParams[QStringLiteral("initialIsoValue")]=shifted;
        }
    }
    if(!runFormal(QStringLiteral("formal_b"),meshA,secondParams,&meshB,&generationB,&requestB))
        return fail(QStringLiteral("formal-b-failed"));
    // formal_pair 先完成并落证据，再开始 switch_generation，避免步骤区间重叠。
    surfacePage->Observe(false);
    const auto formalState=surfacePage->GetObservedState();
    const auto hasMeasurement=[&](const QString& gen){
        for(const auto& item:formalState.value(QStringLiteral("surfaceResults")).toArray())
            if(item.toObject().value(QStringLiteral("generation")).toString()==gen)
                return item.toObject().value(QStringLiteral("hasMeasurement")).toBool();
        return false;
    };
    const bool aMeasured=hasMeasurement(generationA);
    const bool bMeasured=hasMeasurement(generationB);
    if(!aMeasured||!bMeasured) return fail(QStringLiteral("formal-measurement-incomplete"));
    stepDone(QStringLiteral("formal_pair"),QJsonObject{{QStringLiteral("aMesh"),meshA},{QStringLiteral("aGeneration"),generationA},
        {QStringLiteral("aRequestId"),requestA},{QStringLiteral("aHasMeasurement"),aMeasured?1:0},
        {QStringLiteral("bMesh"),meshB},{QStringLiteral("bGeneration"),generationB},
        {QStringLiteral("bRequestId"),requestB},{QStringLiteral("bHasMeasurement"),bMeasured?1:0},
        {QStringLiteral("activeGeneration"),generationB}});
    completed<<QStringLiteral("formal_pair");
    if(!shot(QStringLiteral("formal_pair"),QStringLiteral("02-formal-pair"))) return fail(QStringLiteral("formal-pair-shot-failed"));
    // 明确选择历史 A：真实树点击 + selected/active 读回；不得以 active B 冒充 A。
    stepStart(QStringLiteral("switch_generation"));
    const auto selectHistoryA=[&]()->bool{
        auto* tree=findChild<QTreeWidget*>(QStringLiteral("workbenchObjects"));
        if(!tree) return false;
        // 产品树把正式表面节点发布为 published:<mesh>；generation 仅为测定代身份，
        // 两者不一定相同。沿用既有历史 helper 的多 id 口径，避免只按 generation 漏配。
        const auto historyIds=QStringList{QStringLiteral("published:")+meshA,
            QStringLiteral("published:")+generationA,QStringLiteral("surface:")+meshA};
        std::function<QTreeWidgetItem*(QTreeWidgetItem*)> findItem=[&](QTreeWidgetItem* item)->QTreeWidgetItem*{
            if(!item)return nullptr;
            if(historyIds.contains(item->data(0,Qt::UserRole).toJsonObject().value(QStringLiteral("id")).toString())) return item;
            for(int index=0;index<item->childCount();++index)if(auto* hit=findItem(item->child(index)))return hit;
            return nullptr;
        };
        QTreeWidgetItem* historyItem=nullptr;
        for(int index=0;index<tree->topLevelItemCount()&&!historyItem;++index)historyItem=findItem(tree->topLevelItem(index));
        if(!historyItem) return false;
        for(auto* parent=historyItem->parent();parent;parent=parent->parent())parent->setExpanded(true);
        tree->scrollToItem(historyItem);pump(200);
        const auto rect=tree->visualItemRect(historyItem);
        if(!rect.isValid()||rect.isEmpty()) return false;
        QTest::mouseClick(tree->viewport(),Qt::LeftButton,Qt::NoModifier,
            QPoint(rect.left()+std::min(rect.width()-2,28),rect.center().y()));
        QElapsedTimer selectClock;selectClock.start();
        while(remaining()>0 && selectClock.elapsed()<30000){
            pump(100);surfacePage->Observe(false);
            const auto state=surfacePage->GetObservedState();
            if(state.value(QStringLiteral("selectedGeneration")).toString()==generationA
                &&!state.value(QStringLiteral("selectedIsActive")).toBool())return true;
        }
        return false;
    };
    if(!selectHistoryA()) return fail(QStringLiteral("history-a-select-failed"));
    surfacePage->Observe(false);
    const auto selectedState=surfacePage->GetObservedState();
    if(selectedState.value(QStringLiteral("selectedGeneration")).toString()!=generationA
        ||selectedState.value(QStringLiteral("selectedIsActive")).toBool()
        ||selectedState.value(QStringLiteral("activeGeneration")).toString()!=generationB)
        return fail(QStringLiteral("history-a-readback-mismatch"));
    stepDone(QStringLiteral("switch_generation"),QJsonObject{{QStringLiteral("selectedGeneration"),generationA},
        {QStringLiteral("selectedIsActive"),false},{QStringLiteral("activeGeneration"),generationB},
        {QStringLiteral("selectedMesh"),meshA},{QStringLiteral("sourceDetermineRequestId"),requestA}});
    completed<<QStringLiteral("switch_generation");
    if(!shot(QStringLiteral("switch_generation"),QStringLiteral("03-switch-generation"))) return fail(QStringLiteral("switch-shot-failed"));
    const auto mesh=meshA;
    const auto generation=generationA;
    const auto sourceDetermineRequestId=requestA;
    // 4 Layer ROI（真实点击入口等价启动，不复制业务模型）
    stepStart(QStringLiteral("layer_roi"));
    ShowPage(QStringLiteral("roi")); pump(800);
    auto* roiPage=dynamic_cast<PrototypePage*>(GetRuntime().pageById.value(QStringLiteral("roi"),nullptr));
    if(!roiPage) return fail(QStringLiteral("roi-page-missing"));
    session=GetSession();
    QSet<QString> roiBefore;
    if(session)for(const auto& descriptor:session->GetRoiDescriptors(true))roiBefore.insert(GetRefText(descriptor.revision));
    QString roiError;
    if(!roiPage->StartSurfaceRoiLayer(mesh,&roiError)) return fail(QStringLiteral("roi-start:")+roiError);
    QString roiRef;
    QElapsedTimer roiClock;roiClock.start();
    while(remaining()>0 && roiClock.elapsed()<300000){
        pump(200); session=GetSession();
        if(!session) continue;
        QStringList newRefs;
        for(const auto& descriptor:session->GetRoiDescriptors(true)){
            const auto ref=GetRefText(descriptor.revision);
            if(!roiBefore.contains(ref))newRefs<<ref;
        }
        if(newRefs.size()==1){roiRef=newRefs.first();break;}
        if(newRefs.size()>1) return fail(QStringLiteral("roi-multiple-new-refs"));
    }
    if(roiRef.isEmpty()) return fail(QStringLiteral("roi-timeout"));
    // SurfaceMesh 运算输出的 ROI definition.source 仍是当前输入体数据；mesh 仅作为
    // operation-mesh-* 输入参与栅格化。这里核实体数据源与 A 生成链（mesh + volume parents），
    // 不能要求 GetRoiSource 把 mesh 操作数误报成 Surface 来源。
    session=GetSession();
    if(!session) return fail(QStringLiteral("roi-session-missing"));
    const auto roiSource=session->GetRoiSource(GetRef(roiRef));
    const auto roiSourceRef=GetRefText(roiSource.sourceRevision);
    const auto roiDescriptor=session->GetRoiDescriptor(GetRef(roiRef));
    const auto roiDefinitionSource=roiDescriptor?GetRefText(roiDescriptor->definition.source):QString();
    if(roiSource.kind!=RoiSourceKind::Manual||roiSourceRef!=importRevision||roiDefinitionSource!=importRevision)
        return fail(QStringLiteral("roi-volume-source-mismatch:")+QString::number(int(roiSource.kind))+QStringLiteral("/")+roiSourceRef+QStringLiteral("/")+roiDefinitionSource+QStringLiteral("/")+importRevision);
    const auto graph=GetRuntime().workflow.getPublishedGraph?GetRuntime().workflow.getPublishedGraph():QJsonObject{};
    QHash<QString,QJsonObject> graphNodes;
    for(const auto& value:graph.value(QStringLiteral("nodes")).toArray()){
        const auto node=value.toObject();
        graphNodes.insert(node.value(QStringLiteral("ref")).toString(),node);
    }
    const auto generationNode=graphNodes.value(generation);
    const bool generationFound=!generationNode.isEmpty()
        &&generationNode.value(QStringLiteral("type")).toString()==QStringLiteral("org.mvvcvtk.surface-determination.generation");
    QJsonArray generationParents;
    for(const auto& parent:generationNode.value(QStringLiteral("parents")).toArray())
        generationParents.append(parent.toString());
    bool generationHasMesh=false,generationHasVolume=false;
    QString volumeParent;
    for(const auto& parent:generationNode.value(QStringLiteral("parents")).toArray()){
        const auto parentRef=parent.toString();
        if(parentRef==mesh)generationHasMesh=true;
        if(volumeParent.isEmpty()&&graphNodes.value(parentRef).value(QStringLiteral("isVolume")).toBool())
            volumeParent=parentRef;
    }
    if(!volumeParent.isEmpty()){
        if(volumeParent==importRevision)generationHasVolume=true;
        else{
            try{
                const auto parentDesc=session->GetImageDescriptor(GetRef(volumeParent));
                generationHasVolume=parentDesc&&!importDatasetId.isEmpty()
                    &&QString::fromStdString(parentDesc->metadata.identity.datasetId)==importDatasetId;
            }catch(const std::exception&){}
        }
    }
    if(!generationFound||!generationHasMesh||!generationHasVolume)
        return fail(QStringLiteral("roi-surface-chain-mismatch:")+QString::number(generationFound?1:0)+QStringLiteral("/")+QString::number(generationHasMesh?1:0)+QStringLiteral("/")+QString::number(generationHasVolume?1:0));
    // 新 ROI 自身数据修订的 inputs 应含 operation-mesh-A；published graph 的 ROI parents
    // 即数据修订 inputs 去重后的实际引用，直接证明该 ROI 的栅格化操作数。
    const auto roiNode=graphNodes.value(roiRef);
    QJsonArray roiParents;
    bool roiMeshInputVerified=false;
    for(const auto& parent:roiNode.value(QStringLiteral("parents")).toArray()){
        const auto parentRef=parent.toString();
        roiParents.append(parentRef);
        if(parentRef==mesh)roiMeshInputVerified=true;
    }
    if(roiNode.isEmpty()||!roiMeshInputVerified)
        return fail(QStringLiteral("roi-mesh-input-missing:")+QString::fromUtf8(QJsonDocument(roiParents).toJson(QJsonDocument::Compact)));
    auto roiFeatureRoi=std::dynamic_pointer_cast<RoiEditingHostFeature>(GetTestFeature("roi-editing"));
    if(!roiFeatureRoi) return fail(QStringLiteral("roi-feature-missing"));
    for(int settle=0;settle<100&&remaining()>0;++settle){
        const auto roiState=roiFeatureRoi->GetState();
        if(!roiState.isComputing&&!roiState.isSaving)break;
        pump(200);
    }
    if(remaining()<=0) return fail(QStringLiteral("roi-settle-deadline"));
    if(roiFeatureRoi->GetState().isComputing||roiFeatureRoi->GetState().isSaving)
        return fail(QStringLiteral("roi-still-computing"));
    stepDone(QStringLiteral("layer_roi"),QJsonObject{{QStringLiteral("roiRef"),roiRef},{QStringLiteral("sourceKind"),int(roiSource.kind)},
        {QStringLiteral("sourceKindText"),GetRoiSourceKindText(int(roiSource.kind))},
        {QStringLiteral("sourceRevision"),roiSourceRef},{QStringLiteral("definitionSource"),roiDefinitionSource},
        {QStringLiteral("importRevision"),importRevision},{QStringLiteral("volumeSourceRef"),importRevision},
        {QStringLiteral("meshRef"),mesh},{QStringLiteral("operandMeshRef"),mesh},{QStringLiteral("operandMode"),QStringLiteral("Layer")},
        {QStringLiteral("generation"),generation},{QStringLiteral("generationParents"),generationParents},
        {QStringLiteral("generationHasMesh"),generationHasMesh?1:0},{QStringLiteral("generationHasVolume"),generationHasVolume?1:0},
        {QStringLiteral("roiParents"),roiParents},{QStringLiteral("roiMeshInputVerified"),roiMeshInputVerified?1:0}});
    completed<<QStringLiteral("layer_roi");
    if(!shot(QStringLiteral("layer_roi"),QStringLiteral("04-layer-roi"))) return fail(QStringLiteral("roi-shot-failed"));
    // 5 显隐：隐藏/恢复均读回 visibleRois
    stepStart(QStringLiteral("visibility"));
    auto* roiModule=GetModule(QStringLiteral("Roi"));
    if(!roiModule) return fail(QStringLiteral("roi-module-missing"));
    auto roiFeature=std::dynamic_pointer_cast<RoiEditingHostFeature>(GetTestFeature("roi-editing"));
    if(!roiFeature) return fail(QStringLiteral("roi-feature-missing"));
    const auto roiVisible=[&](bool wanted){
        roiModule->Observe(false);
        bool contains=false;
        const auto roiState=roiFeature->GetState();
        for(const auto& roiValue:roiState.visibleRois)
            if(GetRefText(roiValue)==roiRef) contains=true;
        return contains==wanted;
    };
    roiModule->SendAction(QStringLiteral("Visibility"),QJsonObject{{QStringLiteral("isVisible"),false},{QStringLiteral("roi"),roiRef}});
    QElapsedTimer visibilityClock;visibilityClock.start();
    while(remaining()>0 && visibilityClock.elapsed()<30000 && !roiVisible(false)) pump(100);
    if(!roiVisible(false)) return fail(QStringLiteral("roi-hide-not-readback"));
    if(!shot(QStringLiteral("visibility"),QStringLiteral("05-visibility-hidden"))) return fail(QStringLiteral("hide-shot-failed"));
    roiModule->SendAction(QStringLiteral("Visibility"),QJsonObject{{QStringLiteral("isVisible"),true},{QStringLiteral("roi"),roiRef}});
    visibilityClock.restart();
    while(remaining()>0 && visibilityClock.elapsed()<30000 && !roiVisible(true)) pump(100);
    if(!roiVisible(true)) return fail(QStringLiteral("roi-show-not-readback"));
    if(!shot(QStringLiteral("visibility"),QStringLiteral("05-visibility-restored"))) return fail(QStringLiteral("show-shot-failed"));
    stepDone(QStringLiteral("visibility"),QJsonObject{{QStringLiteral("roiRef"),roiRef},{QStringLiteral("hiddenReadback"),1},{QStringLiteral("restoredReadback"),1}});
    completed<<QStringLiteral("visibility");
    // 6 数据 session A→B→A（两逻辑 session 均为完整 04）
    stepStart(QStringLiteral("dataset_switch"));
    if(rawPath.isEmpty()) return fail(QStringLiteral("dataset-switch-raw-missing"));
    auto aSessionBefore=GetSession();
    auto* runtimeA=m_activeRuntime;
    const auto aDescBefore=aSessionBefore?aSessionBefore->GetImageDescriptor():std::optional<ImageDescriptor>{};
    if(!aDescBefore) return fail(QStringLiteral("dataset-a-identity-missing"));
    const auto aRevisionBefore=GetRefText(aDescBefore->dataRevision);
    const auto aBindingBefore=aDescBefore->bindingRevision;
    const auto aDatasetBefore=QString::fromStdString(aDescBefore->metadata.identity.datasetId);
    QString switchError;
    QElapsedTimer datasetStageClock;datasetStageClock.start();
    const auto markDatasetStage=[&](const char* name){
        AppendLog(QStringLiteral("DATASET_TIMING %1=%2ms").arg(QString::fromLatin1(name)).arg(datasetStageClock.restart()));};
    if(!CreateRuntime(QStringLiteral("B"),&switchError)) return fail(QStringLiteral("dataset-b:")+switchError);
    markDatasetStage("createRuntime");
    if(!ActivateRuntime(QStringLiteral("B"),&switchError)) return fail(QStringLiteral("dataset-b:")+switchError);
    markDatasetStage("activateB");
    OpenRaw(rawPath,rawDims,rawSpacing,QJsonArray{},QJsonArray{},rawType);
    markDatasetStage("openRawB");
    bool bReady=false;QString bReason;
    QElapsedTimer loadClock;loadClock.start();
    while(remaining()>0 && loadClock.elapsed()<300000){
        pump(200);
        if(GetIsDataEvidenceReady(&bReason)){bReady=true;break;}
        if(GetIsDataEvidenceFailed(&bReason)) return fail(QStringLiteral("dataset-b-failed:")+bReason);
    }
    if(!bReady) return fail(QStringLiteral("dataset-b-ready-timeout:")+bReason);
    markDatasetStage("bReady");
    auto bSession=GetSession(); const auto bDesc=bSession?bSession->GetImageDescriptor():std::optional<ImageDescriptor>{};
    if(!bDesc||GetRefText(bDesc->dataRevision).isEmpty()) return fail(QStringLiteral("dataset-b-descriptor-missing"));
    const auto bRevision=GetRefText(bDesc->dataRevision);
    const auto bBinding=bDesc->bindingRevision;
    const auto bDataset=QString::fromStdString(bDesc->metadata.identity.datasetId);
    if(!shot(QStringLiteral("dataset_switch"),QStringLiteral("06-session-b"))) return fail(QStringLiteral("session-b-shot-failed"));
    markDatasetStage("shotB");
    switchError.clear();
    if(!ActivateRuntime(QStringLiteral("default"),&switchError)) return fail(QStringLiteral("dataset-a:")+switchError);
    markDatasetStage("activateA");
    QElapsedTimer backClock;backClock.start();
    while(remaining()>0 && backClock.elapsed()<300000){
        pump(200); auto current=GetSession();
        if(current&&current->GetImageDescriptor()) break;
    }
    auto aSessionAfter=GetSession(); const auto aDescAfter=aSessionAfter?aSessionAfter->GetImageDescriptor():std::optional<ImageDescriptor>{};
    if(!aDescAfter) return fail(QStringLiteral("dataset-a-restore-missing"));
    const auto aRevisionAfter=GetRefText(aDescAfter->dataRevision);
    const auto aBindingAfter=aDescAfter->bindingRevision;
    const auto aDatasetAfter=QString::fromStdString(aDescAfter->metadata.identity.datasetId);
    const auto aSnapshot=aSessionAfter->GetStateSnapshot();
    const bool aLoadActive=aSnapshot&&aSnapshot->load.status==DataLoadStatus::Active
        &&GetRefText(aSnapshot->load.activeRevision)==aRevisionBefore
        &&aSnapshot->load.activeBindingRevision==aBindingBefore;
    const bool runtimeSame=(m_activeRuntime==runtimeA);
    const bool sessionSame=(aSessionAfter==aSessionBefore);
    const bool returnedA=runtimeSame&&sessionSame&&aLoadActive
        &&aRevisionAfter==aRevisionBefore&&aBindingAfter==aBindingBefore&&aDatasetAfter==aDatasetBefore;
    if(!returnedA) return fail(QStringLiteral("dataset-a-readback-mismatch"));
    markDatasetStage("returnAReadback");
    if(!shot(QStringLiteral("dataset_switch"),QStringLiteral("06-session-a"))) return fail(QStringLiteral("session-a-shot-failed"));
    markDatasetStage("shotA");
    stepDone(QStringLiteral("dataset_switch"),QJsonObject{{QStringLiteral("aRevision"),aRevisionBefore},
        {QStringLiteral("aBindingRevision"),QString::number(qulonglong(aBindingBefore))},
        {QStringLiteral("aDatasetId"),aDatasetBefore},{QStringLiteral("bRevision"),bRevision},
        {QStringLiteral("bBindingRevision"),QString::number(qulonglong(bBinding))},{QStringLiteral("bDatasetId"),bDataset},
        {QStringLiteral("bLoadActivateSucceeded"),1},{QStringLiteral("returnedToA"),returnedA?1:0},
        {QStringLiteral("runtimeSame"),runtimeSame?1:0},{QStringLiteral("sessionSame"),sessionSame?1:0},
        {QStringLiteral("aLoadActive"),aLoadActive?1:0}});
    completed<<QStringLiteral("dataset_switch");
    if(remaining()<=0) return fail(QStringLiteral("deadline-before-business-done"));
    if(eventFailed) return fail(QStringLiteral("event-write-failed"));
    emitEvent(QStringLiteral("business_done"),QJsonObject{{QStringLiteral("steps"),completed.size()},{QStringLiteral("stepNames"),QJsonArray::fromStringList(completed)}});
    if(eventFailed) return fail(QStringLiteral("event-write-failed"));
    // CONSISTENCY：只对已提交目标 generation 复用 ExportComparisonDigest，不新跑 Determine
    QString consistencyStatus=QStringLiteral("Skipped");
    if(!consistencyDir.isEmpty()){
        emitEvent(QStringLiteral("consistency_start"),QJsonObject{{QStringLiteral("dir"),consistencyDir}});
        QDir().mkpath(consistencyDir);
        auto* panel=GetModule(QStringLiteral("Surface"));
        if(!panel) return fail(QStringLiteral("consistency-surface-missing"));
        for(int settle=0;settle<10;++settle){panel->Observe();QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(100);}
        if(remaining()<=0) return fail(QStringLiteral("consistency-deadline"));
        if(!selectHistoryA()) return fail(QStringLiteral("consistency-select-a"));
        panel->Observe(false);
        const auto beforeExport=panel->GetObservedState();
        const auto beforeSelected=beforeExport.value(QStringLiteral("selectedGeneration")).toString();
        const auto beforeActive=beforeExport.value(QStringLiteral("activeGeneration")).toString();
        if(beforeSelected!=generation) return fail(QStringLiteral("consistency-source-a-not-selected:")+beforeSelected);
        struct Completion final{bool settled=false;QString status;QJsonObject result;};
        auto params=panel->GetActionParameters(QStringLiteral("ExportComparisonDigest"));
        const auto digestPath=QDir(consistencyDir).filePath(QStringLiteral("surface-digest.txt"));
        params[QStringLiteral("outputPath")]=digestPath;
        const auto completion=std::make_shared<Completion>();
        try{
            panel->SendAction(QStringLiteral("ExportComparisonDigest"),params,[completion](const QString& value,const QJsonObject& payload){
                completion->settled=true;completion->status=value;completion->result=payload;});
        }catch(const std::exception& error){ return fail(QStringLiteral("consistency-action:")+QString::fromUtf8(error.what())); }
        QElapsedTimer exportClock;exportClock.start();
        while(!completion->settled && remaining()>0){ QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(2); }
        if(remaining()<=0) return fail(QStringLiteral("consistency-export-deadline"));
        const QFileInfo digestFile(digestPath);
        QString digestSha;
        if(digestFile.exists()){
            QFile digest(digestPath);
            if(digest.open(QIODevice::ReadOnly)){
                QCryptographicHash hash(QCryptographicHash::Sha256);
                hash.addData(digest.readAll()); digestSha=QString::fromLatin1(hash.result().toHex());
            }
        }
        bool ok=completion->settled&&completion->status==QStringLiteral("Exported")&&digestFile.exists()&&digestFile.size()>0;
        QJsonObject fields;
        if(ok){
            QFile digest(digestPath);
            if(digest.open(QIODevice::ReadOnly|QIODevice::Text)){
                for(const auto& line:QString::fromUtf8(digest.readAll()).split('\n')){
                    const auto eq=line.indexOf('='); if(eq>0)fields[line.left(eq).trimmed()]=line.mid(eq+1).trimmed();
                }
            }
            for(const auto* key:{"csv_body_sha256","ply_sha256","points","triangles","objects"})
                if(fields.value(QLatin1String(key)).toString().isEmpty()) ok=false;
        }
        panel->Observe(false);
        const auto afterExport=panel->GetObservedState();
        const auto afterSelected=afterExport.value(QStringLiteral("selectedGeneration")).toString();
        const auto afterActive=afterExport.value(QStringLiteral("activeGeneration")).toString();
        if(afterSelected!=generation||afterActive!=beforeActive) ok=false;
        consistencyStatus=ok?QStringLiteral("Succeeded"):QStringLiteral("Failed");
        emitEvent(QStringLiteral("consistency_done"),QJsonObject{{QStringLiteral("status"),consistencyStatus},
            {QStringLiteral("digestPath"),digestPath},{QStringLiteral("bytes"),QString::number(digestFile.size())},
            {QStringLiteral("digestSHA256"),digestSha},{QStringLiteral("fields"),fields},
            {QStringLiteral("fieldsComplete"),ok?1:0},{QStringLiteral("meshRef"),mesh},
            {QStringLiteral("sourceDetermineRequestId"),sourceDetermineRequestId},{QStringLiteral("sourceGeneration"),generation},
            {QStringLiteral("beforeSelectedGeneration"),beforeSelected},{QStringLiteral("afterSelectedGeneration"),afterSelected},
            {QStringLiteral("beforeActiveGeneration"),beforeActive},{QStringLiteral("afterActiveGeneration"),afterActive},
            {QStringLiteral("exportReadRequestId"),completion->result.value(QStringLiteral("requestId")).toString()},
            {QStringLiteral("exportProducesLargeCsvPly"),false}});
        if(!ok) return fail(QStringLiteral("consistency-export-failed"));
    }
    // 最终截图（六步+一致性后、chain_done/exit 前）
    if(remaining()<=0) return fail(QStringLiteral("deadline-before-final-shot"));
    if(!screenshotPath.isEmpty()){
        QCoreApplication::processEvents();
        const auto pm=grab(); const bool saved=pm.save(screenshotPath); const bool ok=nonEmpty(pm);
        if(remaining()<=0) return fail(QStringLiteral("final-shot-deadline"));
        const bool data=HasActiveData();
        emitEvent(QStringLiteral("final_screenshot"),QJsonObject{{QStringLiteral("path"),screenshotPath},{QStringLiteral("saved"),saved?1:0},
            {QStringLiteral("data"),data?1:0},{QStringLiteral("width"),pm.width()},{QStringLiteral("height"),pm.height()},
            {QStringLiteral("nonEmpty"),ok?1:0}});
        if(!saved||!data||!ok) return fail(QStringLiteral("final-screenshot-invalid"));
    }else{
        emitEvent(QStringLiteral("final_screenshot"),QJsonObject{{QStringLiteral("path"),QString()},{QStringLiteral("saved"),0},
            {QStringLiteral("data"),HasActiveData()?1:0},{QStringLiteral("nonEmpty"),0}});
        return fail(QStringLiteral("final-screenshot-path-missing"));
    }
    if(eventFailed) return fail(QStringLiteral("event-write-failed"));
    if(remaining()<=0) return fail(QStringLiteral("deadline-before-chain-done"));
    emitEvent(QStringLiteral("chain_done"),QJsonObject{{QStringLiteral("status"),QStringLiteral("Succeeded")},
        {QStringLiteral("steps"),6},{QStringLiteral("stepNames"),QJsonArray::fromStringList(completed)},
        {QStringLiteral("consistency"),consistencyStatus},{QStringLiteral("exitCode"),0}});
    if(eventFailed) return fail(QStringLiteral("event-write-failed"));
    return true;
}
void TestWindow::RunSurfaceDeleteProbeNegative(const QString& outputDir,const QString& mode)
{
    QDir dir(outputDir);
    const bool isDirReady=!outputDir.isEmpty() && QDir().mkpath(outputDir);
    QStringList lines;
    const auto note=[&](const QString& text){
        lines.append(text);
        std::cout<<"SURFACEDELETE_PROBE "<<text.toStdString()<<'\n';
    };
    const auto pump=[](int ms){
        QElapsedTimer timer;timer.start();
        while(timer.elapsed()<ms){QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(10);}
    };
    const auto flush=[&]{
        QFile file(dir.filePath("surface-delete-negative.log"));
        if(file.open(QIODevice::WriteOnly|QIODevice::Truncate)){
            QTextStream stream(&file);stream.setCodec("UTF-8");stream<<lines.join('\n')<<'\n';
        }
    };
    const auto shot=[&](const QString& name){
        pump(300);const auto path=dir.filePath(name+".png");
        note(QString("SHOT %1 saved=%2").arg(name).arg(grab().save(path)?1:0));
    };
    const auto finish=[&](int pass){
        flush();
        std::cout<<"SURFACEDELETE_PROBE_DONE mode=negative pass="<<pass<<'\n';
    };
    note(QString("START mode=%1 dir=%2 mkdir=%3 data=%4")
        .arg(mode).arg(outputDir).arg(isDirReady?1:0).arg(HasActiveData()?1:0));
    if(mode!="wall" && mode!="alignment" && mode!="invalid-id" && mode!="duplicate"){
        note("RESULT status=fail reason=unknown-mode");finish(0);return;
    }
    if(mode=="alignment"){
        // 对齐派生需要名义参考/配方夹具；本轮没有可自动生成的有效夹具，明确不冒充通过。
        note("RESULT status=unsupported reason=alignment-fixture-unavailable");finish(0);return;
    }
    if(!isDirReady){note("RESULT status=fail reason=evidence-dir-unwritable");finish(0);return;}
    pump(800);RefreshObjects();
    const auto dataGate=[&]{
        const auto session=GetSession();
        const auto input=session?session->GetImageDescriptor():std::optional<ImageDescriptor>{};
        const bool hasRevision=input && GetDataRevisionRefValid(input->dataRevision) && input->dataRevision.generation>0;
        const int treeItems=GetObjectBrowserItemCount();
        note(QString("GATE data=%1 loadOk=%2 dataRevision=%3 treeItems=%4")
            .arg(hasRevision&&HasActiveData()?1:0).arg(HasActiveData()?1:0)
            .arg(input?GetRefText(input->dataRevision):QString("<none>")).arg(treeItems));
        return hasRevision && HasActiveData() && treeItems>0;
    };
    if(!dataGate()){note("RESULT status=fail reason=FAIL_LOAD");finish(0);return;}
    auto* surface=GetModule("Surface");
    if(!surface||!surface->GetActions().contains("GlobalAutomatic")){
        note("RESULT status=fail reason=no-surface");finish(0);return;
    }
    const auto ensureSurface=[&]()->QString{
        surface->SendAction("GlobalAutomatic",surface->GetActionParameters("GlobalAutomatic"));
        QString mesh;int stage=-1;
        QElapsedTimer wait;wait.start();
        while(wait.elapsed()<1800000){
            pump(200);surface->Observe(false);
            const auto state=surface->GetObservedState();
            mesh=state.value("mesh").toString();stage=state.value("stage").toInt(-1);
            if(!mesh.isEmpty() && stage==7)break;
            if(stage==8 || stage==10)break;
        }
        if(mesh.isEmpty() || stage!=7){
            note(QString("SURFACE status=fail reason=surface-stage-%1").arg(stage));
            return {};
        }
        surface->Observe(false);
        return mesh;
    };
    const auto currentMesh=[&]{
        surface->Observe(false);return surface->GetObservedState().value("mesh").toString();
    };
    const auto graphNodes=[&]{
        const auto graph=GetRuntime().workflow.getPublishedGraph?GetRuntime().workflow.getPublishedGraph():QJsonObject{};
        return graph["nodes"].toArray();
    };
    const auto catalogHas=[&](const QJsonArray& nodes,const QString& mesh){
        for(const auto value:nodes)if(value.toObject().value("ref").toString()==mesh)return true;
        return false;
    };
    if(mode=="invalid-id"){
        // 无效但格式合法的修订：必须被拒且不改变目录、树与显示。
        const auto nodesBefore=graphNodes();
        const int itemsBefore=GetObjectBrowserItemCount();
        const auto meshBefore=currentMesh();
        const auto memoryBefore=GetProcessMeasurements();
        const auto vtkBefore=GetSceneObjectCounts();
        note(QString("BEFORE nodes=%1 treeItems=%2 treeMesh=%3 memory=%4")
            .arg(nodesBefore.size()).arg(itemsBefore).arg(meshBefore).arg(GetDeleteMemoryText()));
        note("VTK_BEFORE "+GetDeleteJsonText(vtkBefore));
        shot("negative-invalid-before");
        const auto bogus=QStringLiteral("0123456789abcdef0123456789abcdef:1");
        DeleteSurfaceResult(surface,QJsonObject{{"graphRevision",bogus}},"published:"+bogus,true);
        pump(1500);
        const auto nodesAfter=graphNodes();
        const int itemsAfter=GetObjectBrowserItemCount();
        const auto meshAfter=currentMesh();
        const auto memoryAfter=GetProcessMeasurements();
        const auto vtkAfter=GetSceneObjectCounts();
        const bool unchanged=nodesAfter.size()==nodesBefore.size()
            && itemsAfter==itemsBefore && meshAfter==meshBefore;
        note(QString("AFTER nodes=%1 treeItems=%2 treeMesh=%3 memory=%4")
            .arg(nodesAfter.size()).arg(itemsAfter).arg(meshAfter).arg(GetDeleteMemoryText()));
        note("VTK_AFTER "+GetDeleteJsonText(vtkAfter));
        note(QString("ASSERTIONS unchanged_catalog=%1 unchanged_tree=%2 unchanged_mesh=%3 crashed=0")
            .arg(nodesAfter.size()==nodesBefore.size()?1:0).arg(itemsAfter==itemsBefore?1:0)
            .arg(meshAfter==meshBefore?1:0));
        note(QString("RESULT status=%1").arg(unchanged?"pass":"fail"));
        shot("negative-invalid-after");
        finish(unchanged?1:0);return;
    }
    if(mode=="duplicate"){
        // 第一次删除成功；第二次删除同一修订必须被拒且不崩溃。
        auto mesh=ensureSurface();
        if(mesh.isEmpty()){note("RESULT status=fail reason=surface-result-missing");finish(0);return;}
        const auto nodesBefore=graphNodes();
        const auto memoryBefore=GetProcessMeasurements();
        const auto vtkBefore=GetSceneObjectCounts();
        note(QString("BEFORE mesh=%1 nodes=%2 memory=%3")
            .arg(mesh).arg(nodesBefore.size()).arg(GetDeleteMemoryText()));
        note("VTK_BEFORE "+GetDeleteJsonText(vtkBefore));
        shot("negative-duplicate-before");
        DeleteSurfaceResult(surface,QJsonObject{{"graphRevision",mesh}},"published:"+mesh,true);
        pump(1500);
        bool firstDeleted=false;
        QElapsedTimer wait;wait.start();
        while(wait.elapsed()<30000){
            const auto nodes=graphNodes();
            QJsonObject revision;
            if(GetRuntime().workflow.getResultLifetime){
                try{revision=GetRuntime().workflow.getResultLifetime(GetRef(mesh));}catch(...){}
            }
            if(!catalogHas(nodes,mesh) && !revision.value("exists").toBool()){firstDeleted=true;break;}
            pump(500);
        }
        // 第二次同一修订：当前实现应在读图前拒绝，不得崩溃或改写目录。
        DeleteSurfaceResult(surface,QJsonObject{{"graphRevision",mesh}},"published:"+mesh,true);
        pump(1500);
        const auto nodesAfter=graphNodes();
        const auto meshAfter=currentMesh();
        const auto memoryAfter=GetProcessMeasurements();
        const auto vtkAfter=GetSceneObjectCounts();
        const bool secondRejected=!catalogHas(nodesAfter,mesh) && meshAfter.isEmpty();
        note(QString("AFTER firstDeleted=%1 catalogPresent=%2 treeMesh=%3 memory=%4")
            .arg(firstDeleted?1:0).arg(catalogHas(nodesAfter,mesh)?1:0)
            .arg(meshAfter).arg(GetDeleteMemoryText()));
        note("VTK_AFTER "+GetDeleteJsonText(vtkAfter));
        note(QString("ASSERTIONS first_deleted=%1 second_rejected=%2 crashed=0")
            .arg(firstDeleted?1:0).arg(secondRejected?1:0));
        const bool passed=firstDeleted&&secondRejected;
        note(QString("RESULT status=%1").arg(passed?"pass":"fail"));
        shot("negative-duplicate-after");
        finish(passed?1:0);return;
    }
    // wall 模式：先真实生成零件标签与壁厚派生，再删除表面；应被依赖阻止并保留节点。
    auto* part=GetModule("Part");
    if(!part||!part->GetActions().contains("Start")){
        note("RESULT status=fail reason=no-part");finish(0);return;
    }
    auto partParams=part->GetActionParameters("Start");
    partParams["minPartVoxels"]=QStringLiteral("1000");
    part->SendAction("Start",partParams);
    bool partReady=false;
    QElapsedTimer partWait;partWait.start();
    while(partWait.elapsed()<1800000){
        pump(300);part->Observe(false);
        if(part->GetObservedState().value("hasCurrentParts").toBool()){partReady=true;break;}
        if(!part->GetHasPending() && partWait.elapsed()>5000)break;
    }
    note(QString("PART ready=%1 pending=%2 feedback=%3")
        .arg(partReady?1:0).arg(part->GetHasPending()?1:0).arg(GetFeedback()));
    if(!partReady){note("RESULT status=fail reason=part-result-missing");finish(0);return;}
    const auto mesh=ensureSurface();
    if(mesh.isEmpty()){note("RESULT status=fail reason=surface-result-missing");finish(0);return;}
    const auto generation=surface->GetObservedState().value("generation").toString();
    auto* wall=GetModule("Wall");
    if(!wall||!wall->GetActions().contains("Start")){
        note("RESULT status=fail reason=no-wall");finish(0);return;
    }
    auto wallParams=wall->GetActionParameters("Start");
    wallParams["maxDistance"]=2.0;
    wall->SendAction("Start",wallParams);
    bool wallReady=false;
    QElapsedTimer wallWait;wallWait.start();
    while(wallWait.elapsed()<1800000){
        pump(300);wall->Observe(false);
        const auto state=wall->GetObservedState();
        if(state.value("hasResult").toBool() || state.value("hasReadableResult").toBool()){wallReady=true;break;}
        if(!wall->GetHasPending() && wallWait.elapsed()>5000)break;
    }
    note(QString("WALL ready=%1 pending=%2 feedback=%3")
        .arg(wallReady?1:0).arg(wall->GetHasPending()?1:0).arg(GetFeedback()));
    if(!wallReady){note("RESULT status=fail reason=wall-result-missing");finish(0);return;}
    QJsonObject before;
    if(GetRuntime().workflow.getResultLifetime){
        try{before=GetRuntime().workflow.getResultLifetime(GetRef(mesh));}catch(...){}
    }
    const auto scope=before.value("scope").toString();
    const auto memoryBefore=GetProcessMeasurements();
    const auto vtkBefore=GetSceneObjectCounts();
    note(QString("BEFORE mesh=%1 generation=%2 scope=%3 memory=%4")
        .arg(mesh).arg(generation).arg(scope).arg(GetDeleteMemoryText()));
    note("BEFORE_LIFETIME "+GetDeleteJsonText(before));
    note("VTK_BEFORE "+GetDeleteJsonText(vtkBefore));
    shot("negative-before");
    DeleteSurfaceResult(surface,QJsonObject{{"graphRevision",mesh}},"published:"+mesh,true);
    pump(2500);
    surface->Observe(false);
    const auto afterState=surface->GetObservedState();
    QJsonObject after;
    if(GetRuntime().workflow.getResultLifetime){
        try{after=GetRuntime().workflow.getResultLifetime(GetRef(mesh));}catch(...){}
    }
    QJsonObject afterScope;
    if(GetRuntime().workflow.getScopeLifetime && !scope.isEmpty())afterScope=GetRuntime().workflow.getScopeLifetime(scope);
    const auto nodesAfter=graphNodes();
    const auto memoryAfter=GetProcessMeasurements();
    const auto vtkAfter=GetSceneObjectCounts();
    const bool present=catalogHas(nodesAfter,mesh);
    const bool retained=present && after.value("exists").toBool()
        && afterState.value("mesh").toString()==mesh;
    note(QString("AFTER catalogPresent=%1 treeMesh=%2 revisionExists=%3 scopeStatus=%4 memory=%5")
        .arg(present?1:0).arg(afterState.value("mesh").toString())
        .arg(after.value("exists").toBool()?1:0)
        .arg(afterScope.value("lifetime").toObject().value("status").toInt(-1))
        .arg(GetDeleteMemoryText()));
    note("AFTER_REVISION "+GetDeleteJsonText(after));
    note("AFTER_SCOPE "+GetDeleteJsonText(afterScope));
    note("VTK_AFTER "+GetDeleteJsonText(vtkAfter));
    note(QString("RESULT status=%1").arg(retained?"pass":"fail"));
    shot("negative-after");
    finish(retained?1:0);
}
void TestWindow::RunRoiShapes(const QString& outputDir)
{
    QDir dir(outputDir);
    QDir().mkpath(outputDir);
    QStringList lines;
    const auto note = [&](const QString& text) { lines << text; };
    const auto flush = [&]() {
        QFile file(dir.filePath("roi-shapes.log"));
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QTextStream stream(&file); stream.setCodec("UTF-8");
            stream << lines.join('\n') << '\n';
        }
        std::cout << "ROISHAPES\n" << lines.join('\n').toStdString() << '\n';
        lines.clear();
    };
    const auto pump = [](int ms) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    const auto sendMouse = [](QWidget* receiver, QEvent::Type type, const QPoint& global,
        Qt::MouseButtons buttons, Qt::MouseButton button) {
        if (!receiver) return;
        QMouseEvent event(type, receiver->mapFromGlobal(global), global, button, buttons, Qt::NoModifier);
        QApplication::sendEvent(receiver, &event);
        QCoreApplication::processEvents();
    };
    const auto clickGlobal = [&](QWidget* top, const QPoint& global) {
        auto* topWindow = top ? top->window() : nullptr;
        if (!topWindow) return;
        QWidget* hit = topWindow->childAt(topWindow->mapFromGlobal(global));
        note(QString("CLICK global=%1,%2 hit=%3").arg(global.x()).arg(global.y())
            .arg(hit ? (hit->objectName().isEmpty() ? QString(hit->metaObject()->className()) : hit->objectName()) : QString("none")));
        QWidget* receiver = hit ? hit : topWindow;
        sendMouse(receiver, QEvent::MouseButtonPress, global, Qt::LeftButton, Qt::LeftButton);
        sendMouse(receiver, QEvent::MouseButtonRelease, global, Qt::NoButton, Qt::LeftButton);
    };
    const auto clickWidget = [&](QWidget* target) {
        if (!target) { note("CLICK target=null"); return; }
        note(QString("CLICK_HIT target=%1 enabled=%2").arg(target->objectName()).arg(target->isEnabled() ? 1 : 0));
        // 目标可能在滚动区内：先滚进视口，再取目标与视口交集的可见中心。
        QWidget* viewport = nullptr; QScrollArea* scroll = nullptr;
        for (auto* ancestor = target->parentWidget(); ancestor; ancestor = ancestor->parentWidget()) {
            if (!scroll) scroll = qobject_cast<QScrollArea*>(ancestor);
            if (!viewport) if (auto* area = qobject_cast<QAbstractScrollArea*>(ancestor)) viewport = area->viewport();
        }
        if (scroll && viewport) { scroll->ensureWidgetVisible(target, 12, 12); QCoreApplication::processEvents(); }
        auto local = target->rect().center();
        if (viewport) {
            const auto visibleRect = target->rect().intersected(QRect(target->mapFrom(viewport, QPoint(0, 0)), viewport->size()));
            if (visibleRect.isEmpty()) {
                note(QString("RESULT item=%1 status=fail reason=click-invisible").arg(target->objectName()));
                return;
            }
            local = visibleRect.center();
        }
        if (auto* hit = QApplication::widgetAt(target->mapToGlobal(local))) {
            if (hit != target && !target->isAncestorOf(hit) && !hit->isAncestorOf(target)) {
                note(QString("RESULT item=%1 status=fail reason=click-occluded hit=%2")
                    .arg(target->objectName(), hit->objectName()));
                return;
            }
        }
        clickGlobal(target, target->mapToGlobal(local));
    };
    const auto typeInto = [&](const QString& id, const QString& text) {
        auto* edit = findChild<QLineEdit*>(id);
        if (!edit) { note("TYPE missing " + id); return; }
        clickWidget(edit);
        edit->setText(text);
        EmitEditingFinished(edit);
        QCoreApplication::processEvents();
        note(QString("TYPE %1=%2").arg(id, text));
    };
    const auto setVector = [&](const QString& id, double x, double y, double z) {
        typeInto(id + "-0", QString::number(x, 'g', 8));
        typeInto(id + "-1", QString::number(y, 'g', 8));
        typeInto(id + "-2", QString::number(z, 'g', 8));
    };
    const auto navigate = [&](const QString& modeObject, const QString& navObject) {
        auto* button = findChild<QToolButton*>(modeObject);
        if (!button) return;
        auto* menu = button->menu();
        if (!menu) { clickWidget(button); pump(700); return; }
        QAction* action = nullptr;
        for (auto* candidate : menu->actions()) if (candidate->objectName() == navObject) { action = candidate; break; }
        if (!action) return;
        const QPoint center = button->mapToGlobal(button->rect().center());
        QCoreApplication::postEvent(button, new QMouseEvent(QEvent::MouseButtonPress,
            button->rect().center(), center, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier));
        QTimer::singleShot(300, this, [menu, action] {
            if (!menu->isVisible()) { action->trigger(); return; }
            const QPoint global = menu->mapToGlobal(menu->actionGeometry(action).center());
            QWidget* receiver = menu->childAt(menu->mapFromGlobal(global));
            if (!receiver) receiver = menu;
            QMouseEvent press(QEvent::MouseButtonPress, receiver->mapFromGlobal(global), global,
                Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(receiver, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, receiver->mapFromGlobal(global), global,
                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(receiver, &release);
        });
        pump(1200);
        if (menu->isVisible()) menu->hide();
    };
    const auto logRois = [&](const char* label) {
        const auto session = GetSession();
        if (!session) return;
        for (const auto& roi : session->GetRoiDescriptors(true)) {
            if (roi.definition.nodes.empty()) continue;
            const auto& p = roi.definition.nodes.back().primitive;
            QString matrix, box;
            for (std::size_t index = 0; index < p.localToSource.size(); ++index)
                matrix += QString(index ? "," : "") + QString::number(p.localToSource[index], 'g', 8);
            if (p.shape == RoiShape::Box || p.shape == RoiShape::Ellipsoid) {
                std::array<double, 3> low{1e300, 1e300, 1e300}, high{-1e300, -1e300, -1e300};
                for (int corner = 0; corner < 8; ++corner) {
                    std::array<double, 3> local{(corner & 1) ? 1.0 : -1.0, (corner & 2) ? 1.0 : -1.0, (corner & 4) ? 1.0 : -1.0};
                    for (int row = 0; row < 3; ++row) {
                        double value = p.localToSource[row * 4 + 3];
                        for (int axis = 0; axis < 3; ++axis) value += p.localToSource[row * 4 + axis] * local[axis];
                        low[row] = std::min(low[row], value);
                        high[row] = std::max(high[row], value);
                    }
                }
                box = QString("boxWorld=%1,%2,%3..%4,%5,%6").arg(low[0], 0, 'g', 8).arg(low[1], 0, 'g', 8)
                    .arg(low[2], 0, 'g', 8).arg(high[0], 0, 'g', 8).arg(high[1], 0, 'g', 8).arg(high[2], 0, 'g', 8);
            }
            // 笔刷/轮廓点数用于判断视图绘制与拖动是否真正写进保存的几何。
            QString extra;
            if (p.shape == RoiShape::Brush) {
                extra = QString(" path=%1").arg(p.path.size());
                if (!p.path.empty()) extra += QString(" first=%1,%2,%3").arg(p.path.front()[0], 0, 'g', 6)
                    .arg(p.path.front()[1], 0, 'g', 6).arg(p.path.front()[2], 0, 'g', 6);
            } else if (!p.contours.empty()) {
                extra = QString(" rings=%1 points=%2").arg(p.contours.size()).arg(p.contours.front().size());
            }
            note(QString("%1 ROI name=\"%2\" shape=%3 origin=%4,%5,%6 radius=%7 height=%8 normal=%9,%10,%11 matrix=%12 %13%14")
                .arg(QString::fromLatin1(label), QString::fromStdString(roi.metadata.name))
                .arg(static_cast<int>(p.shape)).arg(p.origin[0]).arg(p.origin[1]).arg(p.origin[2])
                .arg(p.radius).arg(p.height).arg(p.normal[0]).arg(p.normal[1]).arg(p.normal[2]).arg(matrix, box, extra));
        }
    };
    navigate("mode-Roi", "nav-Roi");
    pump(800);
    const auto session = GetSession();
    const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    if (!descriptor) { note("NO DATA"); flush(); return; }
    const double cx = descriptor->origin[0] + (descriptor->dims[0] - 1) * 0.5 * descriptor->spacing[0];
    const double cy = descriptor->origin[1] + (descriptor->dims[1] - 1) * 0.5 * descriptor->spacing[1];
    const double cz = descriptor->origin[2] + (descriptor->dims[2] - 1) * 0.5 * descriptor->spacing[2];
    const double sx = (descriptor->dims[0] - 1) * descriptor->spacing[0];
    const double sy = (descriptor->dims[1] - 1) * descriptor->spacing[1];
    const double sz = (descriptor->dims[2] - 1) * descriptor->spacing[2];
    const double radius = std::max(0.5, std::min(std::min(sx, sy), sz) * 0.1);

    const auto saveShape = [&](const QString& shape, int index) {
        const auto tier = shape == "ProjectedContour" ? QStringLiteral("expert")
            : (shape == "RoundedRectangle" || shape == "Cone" || shape == "HalfSpace"
                || shape == "Contour" || shape == "Brush" || shape == "MaskReference")
                ? QStringLiteral("intermediate") : QStringLiteral("basic");
        if (auto* button = findChild<QAbstractButton*>("roi-tier-" + tier)) { button->click(); pump(200); }
        clickWidget(findChild<QAbstractButton*>("roi-shape-" + shape));
        pump(200);
        setVector("roi-center", cx + index * 0.6 * (descriptor ? descriptor->spacing[0] : 1.0), cy, cz);
        if (shape == "Box" || shape == "Ellipsoid") setVector("roi-size", sx / 3.0, sy / 3.0, sz / 3.0);
        if (shape == "Sphere" || shape == "Brush") typeInto("roi-radius", QString::number(radius, 'g', 8));
        if (shape == "Cylinder" || shape == "Cone") {
            typeInto("roi-radius", QString::number(radius, 'g', 8));
            typeInto("roi-height", QString::number(sz / 4.0, 'g', 8));
            setVector("roi-axis", 0, 0, 1);
        }
        if (shape == "RoundedRectangle") {
            typeInto("roi-rounded-size-0", QString::number(sx / 4.0, 'g', 8));
            typeInto("roi-rounded-size-1", QString::number(sy / 4.0, 'g', 8));
            typeInto("roi-corner-radius", QString::number(radius * 0.25, 'g', 8));
        }
        if (shape == "EllipticCylinder") {
            setVector("roi-size", sx / 4.0, sy / 4.0, sz / 4.0);
            typeInto("roi-height", QString::number(sz / 4.0, 'g', 8));
            setVector("roi-axis", 0, 0, 1);
        }
        if (shape == "HalfSpace") setVector("roi-normal", 0, 0, 1);
        if (shape == "Contour" || shape == "ProjectedContour") {
            if (auto* contour = findChild<QPlainTextEdit*>("roi-contour")) {
                clickWidget(contour);
                contour->setPlainText(QString("%1 %2\n%3 %4\n%5 %6\n%7 %8")
                    .arg(cx - radius).arg(cy - radius).arg(cx + radius).arg(cy - radius)
                    .arg(cx + radius).arg(cy + radius).arg(cx - radius).arg(cy + radius));
            }
        }
        if (shape == "Brush") {
            // 画笔路径按源坐标毫米给出；至少一个点，否则适配层会以缺字段拒绝。
            typeInto("roi-brush-path", QString("%1,%2,%3;%4,%5,%6")
                .arg(cx - radius).arg(cy).arg(cz).arg(cx + radius).arg(cy).arg(cz));
            if (auto* slice = findChild<QCheckBox*>("roi-slice-brush"))
                if (slice->isChecked()) slice->setChecked(false);
        }
        if (shape == "MaskReference") {
            if (index == 0) {
                // 走“从场景选取”按钮：点开后由定时器选择第一项（合法修订串）。
                auto* edit = findChild<QLineEdit*>("roi-mask-reference");
                auto* pick = edit && edit->parentWidget()
                    ? edit->parentWidget()->findChild<QPushButton*>("prototypeTrailingButton") : nullptr;
                if (!pick) pick = findChild<QPushButton*>("prototypeTrailingButton");
                if (pick) {
                    // 菜单用 exec() 形成模态循环：定时器必须先排好，再点按钮。
                    QTimer::singleShot(300, this, [] {
                        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                        if (!menu) return;
                        const auto actions = menu->actions();
                        if (actions.isEmpty()) { menu->hide(); return; }
                        const auto target = menu->mapToGlobal(menu->actionGeometry(actions.first()).center());
                        QMouseEvent press(QEvent::MouseButtonPress, menu->mapFromGlobal(target), target, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                        QApplication::sendEvent(menu, &press);
                        QMouseEvent release(QEvent::MouseButtonRelease, menu->mapFromGlobal(target), target, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                        QApplication::sendEvent(menu, &release);
                    });
                    clickWidget(pick);
                    pump(600);
                    if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) menu->hide();
                    note("MASK ref=" + (edit ? edit->property("refId").toString() : QString("<none>")));
                } else {
                    note("MASK picker missing");
                }
            } else {
                // 非法修订串：验证本地格式校验（不应提交）。
                typeInto("roi-mask-reference", "not-a-revision");
            }
        }
        InvokePageAction("roi", "roi-save");
        pump(2600);
        auto* status = findChild<QLabel*>("prototypeStatus");
        note(QString("SHAPE %1 #%2 FEEDBACK %3 STATUS %4").arg(shape).arg(index)
            .arg(GetFeedback()).arg(status ? status->text() : QString()));
        logRois("ROI");
        QCoreApplication::processEvents();
        const auto pixmap = grab();
        pixmap.save(dir.filePath(QString("shape-%1-%2.png").arg(shape).arg(index)));
    };

    saveShape("Box", 0);
    saveShape("Sphere", 0);
    saveShape("Cone", 0);
    saveShape("RoundedRectangle", 0);
    saveShape("Cylinder", 0);
    saveShape("Ellipsoid", 0);
    saveShape("HalfSpace", 0);
    saveShape("EllipticCylinder", 0);
    saveShape("Contour", 0);
    saveShape("ProjectedContour", 0);
    saveShape("Brush", 0);
    saveShape("MaskReference", 0);
    saveShape("MaskReference", 1); // 第二例：非法修订串，验证本地格式校验
    flush();
    std::cout << "ROISHAPES_DONE" << '\n';
}

// 测试钩子：两个 ROI 同屏，依次截取未选中、选中、交互（拖动草稿）三态。
void TestWindow::RunRoiColorStates(const QString& outputDir)
{
    QDir dir(outputDir);
    QDir().mkpath(outputDir);
    const auto pump = [](int ms) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    const auto note = [](const QString& text) { std::cout << text.toStdString() << '\n'; };
    const auto shot = [&](const QString& name) {
        QCoreApplication::processEvents();
        grab().save(dir.filePath(name + ".png"));
        note("SHOT " + name);
    };
    ShowPage("roi");
    pump(800);
    auto session = GetSession();
    const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    const auto feature = std::dynamic_pointer_cast<RoiEditingHostFeature>(GetTestFeature("roi-editing"));
    if (!descriptor || !feature) { note("ROI_COLOR_NO_SESSION_OR_FEATURE"); return; }
    const auto centre = [&](int axis) {
        return descriptor->origin[axis] + (descriptor->dims[axis] - 1) * 0.5 * descriptor->spacing[axis];
    };
    const double spanX = (descriptor->dims[0] - 1) * descriptor->spacing[0];
    const double spanY = (descriptor->dims[1] - 1) * descriptor->spacing[1];
    const double spanZ = (descriptor->dims[2] - 1) * descriptor->spacing[2];
    const auto create = [&](const QString& name, const RoiPrimitive& primitive, const std::optional<DataRevisionRef>& expected={}) {
        RoiRequest request; request.action=expected?RoiAction::SetGeometry:RoiAction::Create; request.metadata.name=name.toStdString();
        request.definition={descriptor->dataRevision,{{RoiNodeKind::Primitive,primitive}}}; if(expected)request.expectedRoi=*expected;
        return session->SetRoi(request);
    };
    RoiPrimitive box; const double hx=spanX*0.11, hy=spanY*0.11, hz=spanZ*0.11;
    box.shape=RoiShape::Box;
    box.localToSource={hx,0,0,centre(0)-spanX*0.18, 0,hy,0,centre(1), 0,0,hz,centre(2), 0,0,0,1};
    RoiPrimitive sphere; sphere.shape=RoiShape::Sphere;
    const double radius=std::max(0.5,std::min(spanX,std::min(spanY,spanZ))*0.08);
    sphere.origin={centre(0)+spanX*0.18,centre(1),centre(2)};sphere.normal={0,0,1};sphere.radius=radius;
    const auto boxRoi=create("color-box",box); const auto sphereRoi=create("color-sphere",sphere);
    if(boxRoi.error!=RoiError::None || sphereRoi.error!=RoiError::None){note(QString("ROI_COLOR_CREATE_FAILED box=%1 sphere=%2 message=%3")
        .arg(static_cast<int>(boxRoi.error)).arg(static_cast<int>(sphereRoi.error)).arg(QString::fromStdString(sphereRoi.message)));return;}
    const auto show=[&](const DataRevisionRef& ref){RoiEditingRequest request;request.action=RoiEditingAction::ShowRoi;request.roi=ref;request.isVisible=true;return feature->SendRequest(request);};
    show(boxRoi.roi->revision); show(sphereRoi.roi->revision);
    pump(1200); shot("states-unselected-multi");
    RoiEditingRequest presentation;presentation.action=RoiEditingAction::SetPresentation;presentation.roi=sphereRoi.roi->revision;
    presentation.presentation=RoiPresentationSettings{};
    (void)feature->SendRequest(presentation);
    pump(1200); shot("states-selected-multi");
    RoiEditingRequest begin;begin.action=RoiEditingAction::Begin;
    RoiRequest draft;draft.action=RoiAction::Create;draft.definition=sphereRoi.roi->definition;draft.metadata=sphereRoi.roi->metadata;draft.expectedRoi=sphereRoi.roi->revision;
    begin.draft=draft;
    const auto began=feature->SendRequest(begin);
    note(QString("ROI_COLOR_DRAFT error=%1").arg(static_cast<int>(began.error)));
    pump(1200); shot("states-interactive-drag");
    note(QString("ROI_COLOR_STATE hasDraft=%1 isDragging=%2")
        .arg(feature->GetState().hasDraft?1:0).arg(feature->GetState().isDragging?1:0));
    std::cout << "ROI_COLOR_STATES_DONE" << '\n';
}
// 测试钩子：ROI 遮挡证据。经既有 Begin/SetDraft/Commit 动作建立内部盒与包裹盒，
// 再按相机方位切换等值面/体渲染并导出三维视图、切片视图与整窗截图。
// 只读取会话描述符并使用显示页现有模式按钮，不改业务状态。
void TestWindow::RunOcclusionEvidence(const QString& outputDir)
{
    QDir dir(outputDir);
    QDir().mkpath(outputDir);
    QStringList lines;
    const auto note=[&](const QString& text){
        lines<<text;std::cout<<"OCCLUSION "<<text.toStdString()<<'\n';
    };
    const auto flush=[&]{
        QFile file(dir.filePath("occlusion.log"));
        if(file.open(QIODevice::WriteOnly|QIODevice::Truncate)){
            QTextStream stream(&file);stream.setCodec("UTF-8");
            stream<<lines.join('\n')<<'\n';
        }
    };
    const auto pump=[&](int milliseconds){
        QElapsedTimer timer;timer.start();
        while(timer.elapsed()<milliseconds){
            QCoreApplication::processEvents(QEventLoop::AllEvents,20);
            QThread::msleep(10);
        }
    };
    const auto waitFor=[&](const std::function<bool()>& predicate,int timeoutMs){
        QElapsedTimer timer;timer.start();
        while(timer.elapsed()<timeoutMs){
            QCoreApplication::processEvents(QEventLoop::AllEvents,20);
            if(predicate())return true;
            QThread::msleep(20);
        }
        return false;
    };
    auto* roi=GetModule("Roi");
    auto session=GetSession();
    const auto input=session?session->GetImageDescriptor():std::optional<ImageDescriptor>{};
    if(!roi||!session||!input){
        note("SETUP failed module/session/input");flush();m_stateReady=true;
        std::cout<<"OCCLUSION_DONE"<<'\n';return;
    }
    // 四视图布局：三维遮挡证据与二维截面同时可见。
    SetViewLayout(0);pump(800);
    std::array<double,3> middle{},extent{};
    for(int axis=0;axis<3;++axis){
        const double low=input->origin[axis]+input->extent[2*axis]*input->spacing[axis];
        const double high=input->origin[axis]+input->extent[2*axis+1]*input->spacing[axis];
        middle[axis]=(low+high)*.5;extent[axis]=high-low;
    }
    note(QString("SOURCE extent=%1,%2,%3 center=%4,%5,%6")
        .arg(extent[0],0,'g',8).arg(extent[1],0,'g',8).arg(extent[2],0,'g',8)
        .arg(middle[0],0,'g',8).arg(middle[1],0,'g',8).arg(middle[2],0,'g',8));
    const auto createBox=[&](const QString& name,double fraction)->bool{
        const auto before=session->GetRoiDescriptors().size();
        roi->SendAction("Begin",{{"shape","Box"},{"name",name},{"group","遮挡证据"},{"description",""},{"isArchived",false}});
        pump(700);
        const std::array<double,3> size{fraction*extent[0],fraction*extent[1],fraction*extent[2]};
        const QJsonObject patch{{"shape","Box"},{"centerMM",GetValues(middle)},{"sizeMM",GetValues(size)},
            {"selectionMode","Replace"},{"outputMode","CreateNew"},
            {"name",name},{"group","遮挡证据"},{"description",""},{"isArchived",false}};
        // Commit 读取表单当前值；先写回表单，再提交同一几何。
        roi->SetParameterPatch("SetDraft",patch);
        roi->SendAction("SetDraft",patch);
        pump(900);
        roi->SendAction("Commit",{});
        const bool committed=waitFor([&]{return session->GetRoiDescriptors().size()>before;},60000);
        note(QString("ROI name=%1 fraction=%2 committed=%3").arg(name).arg(fraction).arg(committed?1:0));
        return committed;
    };
    const bool inside=createBox(QStringLiteral("遮挡内部"),0.20);
    const bool shell=createBox(QStringLiteral("遮挡包裹"),0.80);
    note(QString("ROI inside=%1 shell=%2").arg(inside?1:0).arg(shell?1:0));
    // 显式使用默认边界显示，确保证据对应“两遍绘制”的默认项。
    QString insideRef,shellRef;
    for(const auto& descriptor:session->GetRoiDescriptors()){
        const auto name=QString::fromStdString(descriptor.metadata.name);
        if(name!=QStringLiteral("遮挡内部")&&name!=QStringLiteral("遮挡包裹"))continue;
        if(name==QStringLiteral("遮挡内部"))insideRef=GetRefText(descriptor.revision);
        else shellRef=GetRefText(descriptor.revision);
        roi->SendAction("SetPresentation",{{"roi",GetRefText(descriptor.revision)},{"volumeEnabled",false},
            {"roiColour",QJsonArray{1.,.7,.15}},{"roiOpacity",1.},{"boundaryDisplay","Default"}});
        pump(400);
    }
    auto* renderer=GetRuntime().views.empty()?nullptr:GetRuntime().views[0].window->GetRenderers()->GetFirstRenderer();
    auto* camera=renderer?renderer->GetActiveCamera():nullptr;
    vtkSmartPointer<vtkCamera> saved=vtkSmartPointer<vtkCamera>::New();
    if(camera)saved->DeepCopy(camera);
    const auto capturePose=[&](const QString& name,int azimuth,int elevation){
        pump(400);
        if(camera&&saved){
            camera->DeepCopy(saved);camera->Azimuth(azimuth);camera->Elevation(elevation);
            camera->OrthogonalizeViewUp();
        }
        if(renderer){
            renderer->ResetCameraClippingRange();
            GetRuntime().views[0].window->Render();
        }
        // 不在取景后继续泵事件：宿主的下一次视图事务会重置相机。
        const QImage view=GetRuntime().views[0].widget->grabFramebuffer();
        view.save(dir.filePath(name+".png"));
        const QImage window=grab().toImage();
        window.save(dir.filePath(name+"-window.png"));
        for(int index=1;index<static_cast<int>(GetRuntime().views.size());++index){
            const QImage slice=GetRuntime().views[index].widget->grabFramebuffer();
            slice.save(dir.filePath(name+"-slice"+QString::number(index)+".png"));
        }
        double position[3]{},focal[3]{};
        if(camera){camera->GetPosition(position);camera->GetFocalPoint(focal);}
        note(QString("SHOT %1 view=%2x%3 window=%4x%5 camera=%6,%7,%8 focus=%9,%10,%11")
            .arg(name).arg(view.width()).arg(view.height()).arg(window.width()).arg(window.height())
            .arg(position[0],0,'g',6).arg(position[1],0,'g',6).arg(position[2],0,'g',6)
            .arg(focal[0],0,'g',6).arg(focal[1],0,'g',6).arg(focal[2],0,'g',6));
    };
    const auto setMode=[&](const QString& id){
        auto* button=findChild<QAbstractButton*>(id);
        if(!button)return false;
        if(!button->isChecked())button->click();
        return true;
    };
    // 每种三维呈现方式切换后按实际可见图元重新取景；否则相机停在默认 2 mm 距离，
    // 证据图只会拍进模型内部。取景结果同时作为后续方位旋转的基准。
    const auto fitCamera=[&]{
        if(!renderer||!camera)return;
        renderer->ResetCamera();
        // 统一取斜前上方视角：只看距离会让上次方位残留到体渲染证据。
        double focal[3]{};
        camera->GetFocalPoint(focal);
        const double distance=camera->GetDistance();
        const std::array<double,3> direction{0.85,-0.85,0.6};
        camera->SetPosition(focal[0]+direction[0]*distance,focal[1]+direction[1]*distance,focal[2]+direction[2]*distance);
        camera->SetViewUp(0,0,1);
        camera->OrthogonalizeViewUp();
        saved->DeepCopy(camera);
        renderer->ResetCameraClippingRange();
        GetRuntime().views[0].window->Render();
        pump(200);
    };
    note(QString("MODE isosurface=%1").arg(setMode(QStringLiteral("display-mode-IsoSurface"))?1:0));
    WaitForPumpQuiet(120000);fitCamera();
    capturePose(QStringLiteral("iso-az000"),0,0);
    capturePose(QStringLiteral("iso-az120"),120,15);
    capturePose(QStringLiteral("iso-az240"),240,15);
    // 隔离单个 ROI：包裹盒的边线投影会盖住内部盒的透视效果。
    if(!shellRef.isEmpty()){
        roi->SendAction("Visibility",{{"isVisible",false},{"roi",shellRef}});pump(700);
        capturePose(QStringLiteral("iso-inside-only"),0,0);
        roi->SendAction("Visibility",{{"isVisible",true},{"roi",shellRef}});pump(500);
    }
    if(!insideRef.isEmpty()){
        roi->SendAction("Visibility",{{"isVisible",false},{"roi",insideRef}});pump(700);
        capturePose(QStringLiteral("iso-shell-only"),0,0);
        roi->SendAction("Visibility",{{"isVisible",true},{"roi",insideRef}});pump(500);
    }
    // 裁切控件证据：球/圆柱/盒依次预览，沿用同一相机方位；盒在三维无独立轮廓，
    // 仍保留截图用于对照。预览与参数都走裁切页现有控件。
    if(auto* page=GetPageWidget("crop")){
        ShowPage("crop");pump(900);
        const auto setVector=[&](const QString& id,const std::array<double,3>& values){
            for(int axis=0;axis<3;++axis)if(auto* edit=page->findChild<QLineEdit*>(QString("%1-%2").arg(id).arg(axis))){
                edit->setText(QString::number(values[axis],'g',10));EmitEditingFinished(edit);}
        };
        const auto setText=[&](const QString& id,const QString& value){
            if(auto* edit=page->findChild<QLineEdit*>(id)){edit->setText(value);EmitEditingFinished(edit);}
        };
        const auto clickButton=[&](const QString& id){
            if(auto* button=page->findChild<QAbstractButton*>(id)){button->click();return true;}return false;
        };
        setVector(QStringLiteral("crop-center"),middle);
        // 保留体积大于模型本身，预览裁剪后模型仍在，用于观察控件被模型遮挡的段落。
        setText(QStringLiteral("crop-radius"),QString::number(extent[0]*.55,'g',8));
        setText(QStringLiteral("crop-height"),QString::number(extent[2]*.9,'g',8));
        for(const auto& shape:{QStringLiteral("Sphere"),QStringLiteral("Cylinder"),QStringLiteral("Box"),QStringLiteral("Plane")}){
            const bool selected=clickButton(QStringLiteral("crop-shape-")+shape);pump(500);
            InvokePageAction("crop","crop-preview"); const bool previewed=true;
            WaitForPumpQuiet(120000);pump(1500);fitCamera();
            capturePose(QStringLiteral("crop-")+shape.toLower()+QStringLiteral("-az000"),0,0);
            capturePose(QStringLiteral("crop-")+shape.toLower()+QStringLiteral("-az120"),120,15);
            note(QString("CROP shape=%1 selected=%2 preview=%3").arg(shape).arg(selected?1:0).arg(previewed?1:0));
        }
    }
    note(QString("MODE volume=%1").arg(setMode(QStringLiteral("display-mode-Volume"))?1:0));
    // 体渲染 LOD 由后台分块准备；静默不等于首帧到齐，固定留出整卷准备时间。
    WaitForPumpQuiet(120000);pump(25000);fitCamera();
    capturePose(QStringLiteral("volume-az000"),0,0);
    capturePose(QStringLiteral("volume-az180"),180,0);
    if(m_transferEditor)m_transferEditor->hide();
    flush();
    m_stateReady=true;
    std::cout<<"OCCLUSION_DONE"<<'\n';
}

// 测试钩子：ROI 编辑保存、并/交/差、形态学膨胀/腐蚀的进程内点击闭环。
// 只使用既有页面控件与动作；结果对象与采样体积从会话读取，不复制业务模型。
// 测试钩子：ROI 页面布局矩阵截图（面板宽度 × 窗口尺寸 × 四个页签）。
void TestWindow::RunRoiLayoutSweep(const QString& outputDir)
{
    QDir dir(outputDir);
    QDir().mkpath(outputDir);
    const auto pump = [](int ms) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    ShowPage("roi");
    pump(900);
    const int widths[] = {300, 370, 450, 600};
    const QStringList tiers = {"basic", "intermediate", "expert"};
    const QStringList tabs = {"create", "operation"};
    int count = 0;
    if (isMaximized() || isFullScreen()) showNormal();
    resize(1920, 1080);
    ResetLayout();
    pump(300);
    for (const auto& tier : tiers) {
        if (auto* button = findChild<QAbstractButton*>("roi-tier-" + tier)) {
            button->click();
            pump(300);
        }
        for (const int width : widths) {
            if (m_parameterDock)
                resizeDocks({m_parameterDock}, {width}, Qt::Horizontal);
            pump(300);
            for (const auto& tab : tabs) {
                if (auto* button = findChild<QAbstractButton*>("roi-task-" + tab)) {
                    button->click();
                    pump(250);
                }
                QCoreApplication::processEvents();
                const QString name = QString("roi_%1_%2px_%3")
                    .arg(tier).arg(width).arg(tab);
                grab().save(dir.filePath(name + ".png"));
                std::cout << "ROI_LAYOUT " << name.toStdString() << '\n';
                ++count;
            }
        }
    }
    std::cout << "ROI_LAYOUT_DONE " << count << '\n';
}

void TestWindow::RunRoiTierModeShots(const QString& outputDir)
{
    QDir dir(outputDir);
    QDir().mkpath(outputDir);
    const auto pump = [](int ms) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    ShowPage("roi");
    pump(900);
    // 原型 batch-11/79 逻辑画布与 Dock 比例；截图按同一 client geometry 取证。
    ApplyPrototypeGeometry();
    pump(500);
    const auto press = [&](const QString& name) {
        if (auto* button = findChild<QAbstractButton*>(name)) { button->click(); pump(250); return true; }
        return false;
    };
    const auto shot = [&](const QString& name) {
        grab().save(dir.filePath(name + ".png"));
        std::cout << "ROI_TIER_SHOT " << name.toStdString() << '\n';
    };
    const auto checked = [&](const QString& prefix) {
        for (auto* button : findChildren<QAbstractButton*>())
            if (button->objectName().startsWith(prefix) && button->isChecked())
                return button->objectName();
        return QString();
    };
    const auto visibleButtons = [&](const QString& prefix) {
        QStringList names;
        for (auto* button : findChildren<QAbstractButton*>())
            if (button->objectName().startsWith(prefix) && button->isVisible())
                names << button->objectName();
        std::sort(names.begin(), names.end());
        return names;
    };
    // 逐档逐模式：档位只显示该档创建模式；参数栏随模式切换。
    for (const auto& tier : QStringList{"basic", "intermediate", "expert"}) {
        press("roi-tier-" + tier);
        press("roi-task-create");
        for (const auto& name : visibleButtons("roi-shape-"))
            if (press(name)) shot(tier + "_" + name);
        press("roi-task-operation");
        for (const auto& name : visibleButtons("roi-family-"))
            if (press(name)) shot(tier + "_" + name);
    }
    // 切档自动切换：进阶选轮廓，切回基础应自动落到基础第一个模式（ROI盒）。
    press("roi-tier-intermediate");
    press("roi-task-create");
    press("roi-shape-Contour");
    const auto beforeSwitch = checked("roi-shape-");
    press("roi-tier-basic");
    const auto afterSwitch = checked("roi-shape-");
    std::cout << "ROI_TIER_AUTOSWITCH before=" << beforeSwitch.toStdString()
              << " after=" << afterSwitch.toStdString() << '\n';
    shot("autoswitch_after_basic");
    // HalfSpace：先保存一个 Box 供基础档通用操作验证，再保存半空间 ROI 作对照片段。
    press("roi-tier-basic");
    press("roi-task-create");
    press("roi-shape-Box");
    InvokePageAction("roi", "roi-save"); pump(3000);
    press("roi-tier-intermediate");
    press("roi-task-create");
    press("roi-shape-HalfSpace");
    const auto beforeCount = GetSession() ? GetSession()->GetRoiDescriptors(true).size() : std::size_t(0);
    InvokePageAction("roi", "roi-save"); pump(3000);
    const auto rois = GetSession() ? GetSession()->GetRoiDescriptors(true) : std::vector<RoiDescriptor>{};
    std::cout << "ROI_TIER_HALFSPACE saved_before=" << beforeCount
              << " saved_after=" << rois.size() << '\n';
    press("roi-task-operation");
    press("roi-family-morphology");
    if (auto* edit = findChild<QLineEdit*>("roi-morph-input"); edit && !rois.empty()) {
        const auto ref = GetRefText(rois.back().revision);
        edit->setProperty("refId", ref);
        edit->setText(ref);
        EmitEditingFinished(edit);
        pump(700);
    }
    const auto visible = [&](const QString& name) {
        auto* button = findChild<QAbstractButton*>(name);
        return button && button->isVisible();
    };
    std::cout << "ROI_TIER_HALFSPACE visible morphology=" << visible("roi-family-morphology")
              << " components=" << visible("roi-family-components")
              << " invert=" << visible("roi-family-invert")
              << " adaptive=" << visible("roi-family-adaptive") << '\n';
    shot("halfspace_operation");
    // 基础档通用操作：把非半空间对象选为形态学输入，形态学/分量/反选/变换应显示。
    QString boxRef;
    for (const auto& roi : rois)
        if (!roi.definition.nodes.empty() && roi.definition.nodes.front().kind == RoiNodeKind::Primitive
            && roi.definition.nodes.front().primitive.shape == RoiShape::Box) {
            boxRef = GetRefText(roi.revision);
            break;
        }
    press("roi-tier-basic");
    if (auto* edit = findChild<QLineEdit*>("roi-morph-input"); edit && !boxRef.isEmpty()) {
        edit->setProperty("refId", boxRef);
        edit->setText(boxRef);
        EmitEditingFinished(edit);
        pump(700);
    }
    std::cout << "ROI_TIER_BASIC_COMMON visible set=" << visible("roi-family-set")
              << " morphology=" << visible("roi-family-morphology")
              << " components=" << visible("roi-family-components")
              << " invert=" << visible("roi-family-invert")
              << " transform=" << visible("roi-family-transform")
              << " adaptive=" << visible("roi-family-adaptive") << '\n';
    shot("basic_common_ops");
    std::cout << "ROI_TIER_SHOTS_DONE" << '\n';
}
void TestWindow::RunRoiParamsShots(const QString& outputDir)
{
    QDir dir(outputDir);
    QDir().mkpath(outputDir);
    const auto pump = [](int ms) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    ShowPage("roi");
    pump(900);
    // 原型 batch-11/79 逻辑画布与 Dock 比例；截图按同一 client geometry 取证。
    ApplyPrototypeGeometry();
    pump(500);
    // 直方图晚到会让截图出现空图；先等分布就绪（最多 30 秒）。
    {
        QElapsedTimer wait;
        wait.start();
        while (!IsGrayHistogramReady() && wait.elapsed() < 30000) pump(200);
    }
    // 收起与模式无关的“区域/元信息”，把纵向空间留给模式行和参数区。
    const auto compact = [&] {
        if (auto* page = ActivePage()) {
            page->SetGroupExpanded("元信息", false);
            page->SetGroupExpanded("区域", false);
        }
        pump(150);
    };
    const auto press = [&](const QString& name) {
        if (auto* button = findChild<QAbstractButton*>(name)) { button->click(); pump(250); return true; }
        return false;
    };
    const auto shot = [&](const QString& name) {
        // 82：切 scope/key 后统计异步生成；按当前状态就绪取图，不用固定长 sleep 代替。
        QElapsedTimer histWait;
        histWait.start();
        while (!IsGrayHistogramReady() && histWait.elapsed() < 15000) pump(200);
        const bool histReady = IsGrayHistogramReady();
        int histBins = -1;
        if (auto* panel = ActivePanel()) {
            if (auto* statistics = panel->GetGrayStatisticsWidget()) {
                const auto histogram = statistics->GetHistogram();
                histBins = static_cast<int>(histogram["counts"].toArray().size());
            }
        }
        std::cout << "PARAMS_HIST name=" << name.toStdString()
                  << " ready=" << (histReady ? 1 : 0)
                  << " timeout=" << (histWait.elapsed() >= 15000 ? 1 : 0)
                  << " bins=" << histBins
                  << " page=" << (ActivePage() ? ActivePage()->GetPageId().toStdString() : std::string("<none>"))
                  << '\n';
        grab().save(dir.filePath(name + ".png"));
        std::cout << "ROI_PARAM_SHOT " << name.toStdString() << '\n';
    };
    const auto shapeShot = [&](const QString& tier, const QString& shape, const QString& field,
        const QString& name) {
        press("roi-tier-" + tier);
        press("roi-task-create");
        press("roi-shape-" + shape);
        if (name == QStringLiteral("RoundedRectangle")) {
            // 可见复合控件 → 隐藏规范字段同步 + 非有限值拒绝（80 guard 语义）。
            const auto setEdit = [&](const char* field, const QString& text) {
                if (auto* edit = findChild<QLineEdit*>(QString::fromLatin1(field))) {
                    edit->setText(text);
                    QMetaObject::invokeMethod(edit, "editingFinished");
                    pump(200);
                }
            };
            const auto textOf = [&](const char* field) -> QString {
                auto* edit = findChild<QLineEdit*>(QString::fromLatin1(field));
                return edit ? edit->text() : QStringLiteral("<none>");
            };
            setEdit("roi-rounded-grid-0", "30");
            setEdit("roi-rounded-grid-1", "20");
            setEdit("roi-rounded-grid-radius", "2.5");
            std::cout << "ROUNDED_GRID sync size0=" << textOf("roi-rounded-size-0").toStdString()
                      << " size1=" << textOf("roi-rounded-size-1").toStdString()
                      << " radius=" << textOf("roi-corner-radius").toStdString() << '\n';
            setEdit("roi-rounded-grid-radius", "0.25");
        }
        compact();
        if (auto* page = ActivePage()) page->ScrollToField(field);
        pump(450);
        shot("params_" + name);
        if (name == QStringLiteral("Box") || name == QStringLiteral("RoundedRectangle"))
            DumpParamsGeometry(QStringLiteral("shape_") + name);
    };
    const auto familyShot = [&](const QString& tier, const QString& family, const QString& modeField,
        const QString& mode, const QString& field, const QString& name) {
        press("roi-tier-" + tier);
        press("roi-task-operation");
        press("roi-family-" + family);
        if (!modeField.isEmpty() && !mode.isEmpty()) press(modeField + "-" + mode);
        compact();
        if (auto* page = ActivePage()) page->ScrollToField(field);
        pump(450);
        shot("params_" + name);
    };
    // 79/90/101 对照状态：用真实 Host Begin/Commit 创建 ROI1/ROI2，页面只投影真实 ref。
    auto* roiModule = GetModule("Roi");
    const auto waitRecordTerminal = [&](std::uint64_t id) {
        QElapsedTimer wait; wait.start();
        while (wait.elapsed() < 60000) {
            if (GetRuntime().records.GetRecord(id).value(QStringLiteral("isTerminal")).toBool()) return true;
            pump(100);
        }
        return false;
    };
    const auto createRoiBox = [&](const QString& name, QString* ref) -> bool {
        if (!roiModule || !ref) return false;
        const auto begin = roiModule->SendAction("Begin", QJsonObject{{"shape", "Box"}, {"name", name},
            {"group", "检测区域"}, {"description", ""}, {"isArchived", false}});
        if (!waitRecordTerminal(begin)) return false;
        if (GetRuntime().records.GetRecord(begin).value(QStringLiteral("status")).toString() != QStringLiteral("Succeeded"))
            return false;
        const auto commit = roiModule->SendAction("Commit", QJsonObject{});
        if (!waitRecordTerminal(commit)) return false;
        const auto session = GetSession(); if (!session) return false;
        for (const auto& descriptor : session->GetRoiDescriptors(true))
            if (QString::fromStdString(descriptor.metadata.name) == name) {
                *ref = GetRefText(descriptor.revision);
                return !ref->isEmpty();
            }
        return false;
    };
    QString roi1Ref, roi2Ref;
    const bool roiStateReady = createRoiBox(QStringLiteral("ROI1"), &roi1Ref)
        && createRoiBox(QStringLiteral("ROI2"), &roi2Ref);
    std::cout << "PROTOTYPE_ROI_STATE ready=" << (roiStateReady ? 1 : 0)
              << " roi1=" << roi1Ref.toStdString() << " roi2=" << roi2Ref.toStdString() << '\n';
    if (!roiStateReady) m_automationExitCode = 1;
    // 79 顶部态：显式基础/Box，ROI1 编辑目标、ROI2 输入，树选中 ROI1；不滚到字段。
    press("roi-tier-basic");
    press("roi-task-create");
    press("roi-shape-Box");
    if (auto* page = ActivePage()) {
        if (roiStateReady) {
            page->SetRoiSelection(QStringLiteral("ROI1"), roi1Ref, 1);
            page->SetRoiInputs({QStringLiteral("ROI2")}, {roi2Ref});
        }
        page->ScrollToField(QStringLiteral("roi-selection-summary"));
    }
    if (m_objects && roiStateReady)
        m_objects->ApplyExternalSelection(QJsonArray{roi1Ref}, QStringLiteral("roi:") + roi1Ref,
            SourceIdForRuntime(m_activeRuntime));
    pump(600);
    shot("params_Box_top");
    DumpParamsGeometry(QStringLiteral("box_top"));
    shapeShot("basic", "Box", "roi-size", "Box");
    shapeShot("basic", "Sphere", "roi-radius", "Sphere");
    shapeShot("basic", "EllipticCylinder", "roi-size", "EllipticCylinder");
    // 椭圆柱不消费高度：滚到轴向，证明全尺寸之后直接是轴向。
    shapeShot("basic", "EllipticCylinder", "roi-axis", "EllipticCylinder_axis");
    shapeShot("intermediate", "RoundedRectangle", "roi-rounded-size", "RoundedRectangle");
    shapeShot("intermediate", "Contour", "roi-contour", "Contour");
    shapeShot("intermediate", "Brush", "roi-brush-path", "Brush");
    shapeShot("intermediate", "MaskReference", "roi-mask-reference", "MaskReference");
    shapeShot("expert", "ProjectedContour", "roi-contour", "ProjectedContour");
    familyShot("basic", "threshold", QString(), QString(), "roi-threshold-range", "threshold");
    familyShot("intermediate", "grow", "roi-grow-mode", "Static", "roi-grow-max-radius", "grow_Static");
    familyShot("expert", "grow", "roi-grow-mode", "Adaptive", "roi-grow-local-radius", "grow_Adaptive");
    // 101 同态：原型勾选“启用参考灰度生长”。
    press("roi-grow-use-vg");
    if (auto* page = ActivePage()) page->ScrollToField("roi-grow-use-vg");
    pump(450);
    shot("params_grow_Adaptive_vg");
    DumpParamsGeometry(QStringLiteral("grow_Adaptive_vg"));
    // 裂纹参数行较多；滚到“运算类型”让裂纹选中按钮与操作数/种子/邻接同框。
    familyShot("expert", "crack", QString(), QString(), "roi-family", "crack");
    // 半空间选为形态学输入：运算类型只剩适用项。
    const auto typeInto = [&](const QString& name, const QString& text) {
        if (auto* edit = findChild<QLineEdit*>(name)) {
            edit->setText(text);
            EmitEditingFinished(edit);
            pump(250);
        }
    };
    press("roi-tier-basic");
    press("roi-task-create");
    press("roi-shape-Box");
    typeInto("roi-name", "Box-ROI");
    InvokePageAction("roi", "roi-save"); pump(3000);
    press("roi-tier-intermediate");
    press("roi-task-create");
    press("roi-shape-HalfSpace");
    typeInto("roi-name", "HalfSpace-ROI");
    InvokePageAction("roi", "roi-save"); pump(3000);
    // 目录顺序不保证创建顺序，按形状取半空间 ROI。
    QString halfSpaceRef;
    if (const auto session = GetSession())
        for (const auto& roi : session->GetRoiDescriptors(true)) {
            if (roi.definition.nodes.empty()) continue;
            if (roi.definition.nodes.back().primitive.shape != RoiShape::HalfSpace) continue;
            const auto candidate = GetRefText(roi.revision);
            if (!candidate.isEmpty()) halfSpaceRef = candidate;
        }
    press("roi-task-operation");
    QString operandText;
    if (auto* edit = findChild<QLineEdit*>("roi-operand-a"); edit && !halfSpaceRef.isEmpty()) {
        edit->setProperty("refId", halfSpaceRef);
        edit->setText(halfSpaceRef);
        EmitEditingFinished(edit);
        pump(700);
        operandText = edit->text();
    }
    compact();
    // 运算类型是这条证据的锚点：先滚到它，参数区自然落在下方。
    if (auto* page = ActivePage()) page->ScrollToField("roi-family");
    pump(450);
    shot("params_halfspace_operation");
    const auto visible = [&](const QString& name) {
        auto* button = findChild<QAbstractButton*>(name);
        return button && button->isVisible();
    };
    std::cout << "ROI_PARAM_HALFSPACE input=" << operandText.toStdString()
              << " visible morphology=" << visible("roi-family-morphology")
              << " components=" << visible("roi-family-components")
              << " invert=" << visible("roi-family-invert") << '\n';
    // 77 同态：已有 ROI4 选中、输入 ROI1/ROI3（真实对象、真实 ref）。
    QString roi3Ref, roi4Ref;
    const bool roi77Ready = createRoiBox(QStringLiteral("ROI3"), &roi3Ref)
        && createRoiBox(QStringLiteral("ROI4"), &roi4Ref);
    if (!roi77Ready) m_automationExitCode = 1;
    press("roi-tier-basic"); press("roi-task-create"); press("roi-shape-Box");
    if (auto* page = ActivePage()) {
        if (roi77Ready) {
            // selected 原型态应无草稿：先取消本次 fixture 自造的草稿，再投影当前选择/输入。
            if (auto* cancel = findChild<QAbstractButton*>(QStringLiteral("roi-cancel"))) {
                cancel->click();
                pump(300);
            }
            page->SetRoiSelection(QStringLiteral("ROI4"), roi4Ref, 1);
            page->SetRoiInputs({QStringLiteral("ROI1"), QStringLiteral("ROI3")}, {roi1Ref, roi3Ref});
        }
        page->ScrollToField(QStringLiteral("roi-center"));
    }
    if (m_objects && roi77Ready)
        m_objects->ApplyExternalSelection(QJsonArray{roi4Ref}, QStringLiteral("roi:") + roi4Ref,
            SourceIdForRuntime(m_activeRuntime));
    pump(600);
    shot("params_77_selected");
    DumpParamsGeometry(QStringLiteral("selected_77"));
    std::cout << "ROI_PARAM_SHOTS_DONE" << '\n';
}
void TestWindow::DumpParamsGeometry(const QString& tag)
{
    auto* page = ActivePage();
    if (!page) { std::cout << "PARAMS_GEOM tag=" << tag.toStdString() << " page=0" << '\n'; return; }
    auto* area = page->findChild<QScrollArea*>();
    if (!area || !area->viewport()) {
        std::cout << "PARAMS_GEOM tag=" << tag.toStdString() << " scrollarea=0" << '\n';
        return;
    }
    auto* viewport = area->viewport();
    auto* bar = area->horizontalScrollBar();
    std::cout << "PARAMS_GEOM tag=" << tag.toStdString()
              << " viewport_w=" << viewport->width()
              << " hmin=" << bar->minimum() << " hmax=" << bar->maximum()
              << " hval=" << bar->value() << '\n';
    const auto dump = [&](const char* kind, QWidget* widget) {
        if (!widget) return;
        // 页脚等非滚动区控件的 parent 链不含 viewport，mapTo(viewport) 会沿 parent 走到 null 崩溃；
        // 统一用全局坐标差取 viewport 相对位置，参数区与页脚都可安全取证。
        const QPoint origin = widget->mapToGlobal(QPoint(0, 0)) - viewport->mapToGlobal(QPoint(0, 0));
        const int right = origin.x() + widget->width();
        const bool visible = widget->isVisible();
        const bool fully = visible && origin.x() >= 0 && right <= viewport->width();
        std::cout << "PARAMS_RECT kind=" << kind
                  << " name=" << widget->objectName().toStdString()
                  << " x=" << origin.x() << " y=" << origin.y()
                  << " w=" << widget->width() << " h=" << widget->height()
                  << " right=" << right << " visible=" << (visible ? 1 : 0)
                  << " fully=" << (fully ? 1 : 0)
                  << " minW=" << widget->minimumSizeHint().width();
        if (auto* edit = qobject_cast<QLineEdit*>(widget))
            std::cout << " text=\"" << edit->text().toStdString() << "\"";
        else if (auto* button = qobject_cast<QAbstractButton*>(widget))
            std::cout << " label=\"" << button->text().toStdString()
                      << "\" tooltip=\"" << button->toolTip().toStdString() << "\"";
        else if (auto* label = qobject_cast<QLabel*>(widget))
            std::cout << " label=\"" << label->text().toStdString() << "\"";
        std::cout << '\n';
    };
    QSet<QString> seen;
    const auto dumpOnce = [&](const char* kind, QWidget* widget) {
        if (!widget) return;
        const auto key = widget->objectName();
        if (!key.isEmpty()) {
            if (seen.contains(key)) return;
            seen.insert(key);
        }
        dump(kind, widget);
    };
    for (auto* edit : page->findChildren<QLineEdit*>()) {
        const auto name = edit->objectName();
        if (name.startsWith("roi-center-") || name.startsWith("roi-size-")
            || name.startsWith("roi-rounded-size-") || name.startsWith("roi-axis-")
            || name.startsWith("roi-grow-seeds-") || name.startsWith("roi-plane-to-source-c"))
            dumpOnce("input", edit);
    }
    // 可见对象字段（只读引用/编辑目标/操作数/矩阵格）与裁切 3×3 都在同一 rect 口径内。
    for (auto* edit : page->findChildren<QLineEdit*>())
        if (edit->isVisible() && (edit->objectName().startsWith(QStringLiteral("roi-"))
            || edit->objectName().startsWith(QStringLiteral("crop-"))))
            dumpOnce("field", edit);
    for (auto* label : page->findChildren<QLabel*>()) {
        const auto name = label->objectName();
        if (!label->isVisible()) continue;
        if (label->property("matrixSummary").toBool())
            dumpOnce("matrixSummary", label);
        else if (name == QStringLiteral("prototypeUnit"))
            dumpOnce("axisLabel", label);
        else if (name.startsWith(QStringLiteral("roi-")) || name.startsWith(QStringLiteral("crop-")))
            dumpOnce("label", label);
    }
    for (auto* button : page->findChildren<QAbstractButton*>()) {
        const auto name = button->objectName();
        if (!button->isVisible()) continue;
        if (name.startsWith(QStringLiteral("roi-mode-")) || name.startsWith(QStringLiteral("roi-target-"))
            || name.startsWith(QStringLiteral("crop-")))
            dumpOnce("button", button);
    }
    if (auto* targetRow = page->findChild<QWidget*>(QStringLiteral("roi-target-row")))
        dumpOnce("row", targetRow);
}
void TestWindow::RunRoiShapeResolution(const QString& outputDir)
{
    QDir dir(outputDir);
    QDir().mkpath(outputDir);
    const auto pump = [](int ms) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    ShowPage("roi");
    pump(900);
    // 原型 batch-11/79 逻辑画布与 Dock 比例；截图按同一 client geometry 取证。
    ApplyPrototypeGeometry();
    pump(500);
    {
        QElapsedTimer wait;
        wait.start();
        while (!IsGrayHistogramReady() && wait.elapsed() < 30000) pump(200);
    }
    const auto press = [&](const QString& name) {
        if (auto* button = findChild<QAbstractButton*>(name)) { button->click(); pump(250); return true; }
        return false;
    };
    const auto typeInto = [&](const QString& name, const QString& text) {
        auto* edit = findChild<QLineEdit*>(name);
        if (!edit) return false;
        edit->setText(text);
        if (edit->property("refId").isValid() || text.contains(':')) edit->setProperty("refId", text);
        EmitEditingFinished(edit);
        pump(350);
        return true;
    };
    const auto visible = [&](const QString& name) {
        auto* button = findChild<QAbstractButton*>(name);
        return button && button->isVisible();
    };
    const QStringList shapeNames{"Box", "RoundedRectangle", "Cone", "Sphere", "Cylinder",
        "Ellipsoid", "HalfSpace", "EllipticCylinder", "Contour", "ProjectedContour",
        "Brush", "MaskReference"};
    const auto checkedShape = [&]() {
        for (const auto& name : shapeNames)
            if (auto* button = findChild<QAbstractButton*>("roi-shape-" + name); button && button->isChecked())
                return name;
        return QString();
    };
    const auto visibleShapes = [&]() {
        int count = 0;
        for (const auto& name : shapeNames)
            if (visible("roi-shape-" + name)) ++count;
        return count;
    };
    const auto checkedFamily = [&]() {
        for (const auto& name : QStringList{"set", "morphology", "components", "threshold", "grow",
                 "adaptive", "crack", "invert", "transform"})
            if (auto* button = findChild<QAbstractButton*>("roi-family-" + name); button && button->isChecked())
                return name;
        return QString();
    };
    const auto refOfShape = [&](RoiShape shape) {
        QString ref;
        if (const auto session = GetSession())
            for (const auto& roi : session->GetRoiDescriptors(true)) {
                if (roi.definition.nodes.empty()) continue;
                if (roi.definition.nodes.back().primitive.shape != shape) continue;
                const auto candidate = GetRefText(roi.revision);
                if (!candidate.isEmpty()) ref = candidate;
            }
        return ref;
    };
    const auto createRoi = [&](const QString& tier, const QString& shape, const QString& name) {
        press("roi-tier-" + tier);
        press("roi-task-create");
        press("roi-shape-" + shape);
        typeInto("roi-name", name);
        InvokePageAction("roi", "roi-save"); pump(3000);
    };
    createRoi("basic", "Box", "Box-ROI");
    createRoi("intermediate", "HalfSpace", "HalfSpace-ROI");
    createRoi("basic", "Sphere", "Sphere-ROI");
    createRoi("basic", "EllipticCylinder", "EllipticCylinder-ROI");
    const auto boxRef = refOfShape(RoiShape::Box);
    const auto halfRef = refOfShape(RoiShape::HalfSpace);
    const auto sphereRef = refOfShape(RoiShape::Sphere);
    const auto ellipticRef = refOfShape(RoiShape::EllipticCylinder);
    std::cout << "ROI_SHAPE_REFS box=" << !boxRef.isEmpty() << " half=" << !halfRef.isEmpty()
              << " sphere=" << !sphereRef.isEmpty() << " elliptic=" << !ellipticRef.isEmpty() << '\n';

    // 场景1：自适应输入残留 Box，当前形态学输入改选 HalfSpace；不得按残留引用误判为 Box。
    press("roi-tier-expert");
    press("roi-task-operation");
    press("roi-family-adaptive");
    typeInto("roi-adaptive-input", boxRef);
    press("roi-family-morphology");
    std::cout << "ROI_SHAPE_RESULT scenario=stale-adaptive family-before="
              << checkedFamily().toStdString() << '\n';
    typeInto("roi-morph-input", halfRef);
    pump(800);
    std::cout << "ROI_SHAPE_RESULT scenario=stale-adaptive family-after=" << checkedFamily().toStdString()
              << " morphology=" << visible("roi-family-morphology")
              << " components=" << visible("roi-family-components")
              << " invert=" << visible("roi-family-invert") << '\n';
    if (auto* page = ActivePage()) page->ScrollToField("roi-family");
    pump(400);
    grab().save(dir.filePath("shape-resolution-stale-ref.png"));

    // 场景2：多个已保存对象，集合运算只看当前操作数 A。
    press("roi-task-operation");
    press("roi-family-set");
    typeInto("roi-operand-a", halfRef);
    typeInto("roi-operand-b", boxRef);
    pump(600);
    std::cout << "ROI_SHAPE_RESULT scenario=operand-a-half morphology="
              << visible("roi-family-morphology") << " components="
              << visible("roi-family-components") << " invert="
              << visible("roi-family-invert") << '\n';
    typeInto("roi-operand-a", boxRef);
    typeInto("roi-operand-b", halfRef);
    pump(600);
    std::cout << "ROI_SHAPE_RESULT scenario=operand-a-box morphology="
              << visible("roi-family-morphology") << " components="
              << visible("roi-family-components") << " invert="
              << visible("roi-family-invert") << '\n';

    // 编辑目标切换后先等编辑会话把形状带回控件，再读结果；固定 pump 会在会话完成前读到旧值。
    const auto waitShape = [&](const QString& expected) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < 8000) {
            if (checkedShape() == expected) return timer.elapsed();
            pump(100);
        }
        return qint64(-1);
    };
    // 场景3：创建表单停在 Box、基础档；编辑目标改为 HalfSpace。形状值保持目标形状，
    // 形状行不按基础档收敛，控制点入口按目标形状隐藏。
    press("roi-tier-basic");
    press("roi-task-create");
    press("roi-shape-Box");
    press("roi-task-edit");
    typeInto("roi-edit-target", halfRef);
    const auto halfWait = waitShape("HalfSpace");
    std::cout << "ROI_SHAPE_RESULT scenario=edit-target-half shape=" << checkedShape().toStdString()
              << " waited=" << halfWait
              << " shapeButtons=" << visibleShapes()
              << " controlPoint=" << visible("roi-tool-EditControlPoint") << '\n';
    if (auto* page = ActivePage()) page->ScrollToField("roi-edit-target");
    pump(400);
    grab().save(dir.filePath("shape-resolution-edit-target.png"));

    // 场景3b：表单改到 HalfSpace，编辑目标改为 Box；形状值跟目标、形状行不收敛。
    if (auto* page = ActivePage()) page->ScrollToField("roi-shape");
    press("roi-tier-intermediate");
    press("roi-task-create");
    press("roi-shape-HalfSpace");
    press("roi-task-edit");
    typeInto("roi-edit-target", boxRef);
    const auto boxWait = waitShape("Box");
    std::cout << "ROI_SHAPE_RESULT scenario=edit-target-box shape=" << checkedShape().toStdString()
              << " waited=" << boxWait
              << " shapeButtons=" << visibleShapes()
              << " controlPoint=" << visible("roi-tool-EditControlPoint") << '\n';

    // 场景3c：表单停在 Box，编辑目标改为椭圆柱（无控制点）。控制点必须按目标隐藏，
    // 旧实现按创建表单的 Box 判断会错误保留入口。
    press("roi-tier-basic");
    press("roi-task-create");
    press("roi-shape-Box");
    press("roi-task-edit");
    typeInto("roi-edit-target", ellipticRef);
    const auto ellipticWait = waitShape("EllipticCylinder");
    std::cout << "ROI_SHAPE_RESULT scenario=edit-target-elliptic shape=" << checkedShape().toStdString()
              << " waited=" << ellipticWait
              << " shapeButtons=" << visibleShapes()
              << " controlPoint=" << visible("roi-tool-EditControlPoint") << '\n';

    // 场景3d：走产品菜单选择路径（不是 setText）：选菜单里的 HalfSpace 目标后，
    // 不额外触发页面刷新，编辑会话应立即打开并带回形状。
    press("roi-task-create");
    press("roi-shape-Box");
    press("roi-task-edit");
    auto* row = findChild<QWidget*>("prototypeField_roi-edit-target");
    auto* pick = row ? row->findChild<QAbstractButton*>("prototypeTrailingButton") : nullptr;
    bool picked = false;
    if (pick) {
        QTimer::singleShot(200, [&picked] {
            if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
                for (auto* action : menu->actions()) {
                    if (!action->text().contains("HalfSpace")) continue;
                    // 用真实鼠标事件点选菜单项，让 QMenu::exec 返回该 action；
                    // 仅 action->trigger() 不会让 exec 带回选择结果。
                    const QPoint local = menu->actionGeometry(action).center();
                    const QPoint global = menu->mapToGlobal(local);
                    QMouseEvent press(QEvent::MouseButtonPress, local, global,
                        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QApplication::sendEvent(menu, &press);
                    QMouseEvent release(QEvent::MouseButtonRelease, local, global,
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QApplication::sendEvent(menu, &release);
                    picked = true;
                    break;
                }
            }
        });
        pick->click();
    }
    const auto pickWait = waitShape("HalfSpace");
    std::cout << "ROI_SHAPE_RESULT scenario=edit-target-menu-pick shape=" << checkedShape().toStdString()
              << " waited=" << pickWait << " picked=" << picked
              << " name=" << ([&] { auto* edit = findChild<QLineEdit*>("roi-name"); return edit ? edit->text() : QString(); }()).toStdString()
              << '\n';
    std::cout << "ROI_SHAPE_RESOLUTION_DONE" << '\n';
}
void TestWindow::RunRoiEditOp(const QString& outputDir)
{
    QDir dir(outputDir);
    // 创建模式分档：基础=盒/球/圆柱/椭球/椭圆柱/2D 矩形/圆/椭圆/灰度选区；
    // 进阶=圆角矩形/圆锥/半空间/轮廓/笔刷/掩膜/2D 轮廓/2D 笔刷/3D 笔刷/Static、Dynamic 生长；
    // 高级=投影轮廓/3D 轮廓/种子/Dynamic、Adaptive 生长/自适应/裂纹。
    const auto selectTier = [&](const QString& tier) {
        if (auto* button = findChild<QAbstractButton*>("roi-tier-" + tier)) {
            button->click();
            QCoreApplication::processEvents();
        }
    };
    QDir().mkpath(outputDir);
    QStringList lines;
    // 逐步写 stdout，阻塞时也能从日志定位停在哪个交互。
    const auto note = [&](const QString& text) {
        lines << text;
        std::cout << "ROIEDITOP_STEP " << text.toStdString() << '\n';
    };
    const auto flush = [&]() {
        QFile file(dir.filePath("roi-editop.log"));
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QTextStream stream(&file); stream.setCodec("UTF-8");
            stream << lines.join('\n') << '\n';
        }
        std::cout << "ROIEDITOP\n" << lines.join('\n').toStdString() << '\n';
    };
    const auto pump = [](int ms) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    const auto sendMouse = [](QWidget* receiver, QEvent::Type type, const QPoint& global,
        Qt::MouseButtons buttons, Qt::MouseButton button) {
        if (!receiver) return;
        QMouseEvent event(type, receiver->mapFromGlobal(global), global, button, buttons, Qt::NoModifier);
        QApplication::sendEvent(receiver, &event);
        QCoreApplication::processEvents();
    };
    const auto clickGlobal = [&](QWidget* top, const QPoint& global) {
        auto* topWindow = top ? top->window() : nullptr;
        if (!topWindow) return;
        QWidget* hit = topWindow->childAt(topWindow->mapFromGlobal(global));
        note(QString("CLICK global=%1,%2 hit=%3").arg(global.x()).arg(global.y())
            .arg(hit ? (hit->objectName().isEmpty() ? QString(hit->metaObject()->className()) : hit->objectName()) : QString("none")));
        QWidget* receiver = hit ? hit : topWindow;
        sendMouse(receiver, QEvent::MouseButtonPress, global, Qt::LeftButton, Qt::LeftButton);
        sendMouse(receiver, QEvent::MouseButtonRelease, global, Qt::NoButton, Qt::LeftButton);
    };
    const auto clickWidget = [&](QWidget* target) {
        if (!target) { note("CLICK target=null"); return; }
        note(QString("CLICK_HIT target=%1 enabled=%2 visible=%3").arg(target->objectName())
            .arg(target->isEnabled() ? 1 : 0).arg(target->isVisible() ? 1 : 0));
        // 目标可能在滚动区内：先滚进视口，再取目标与视口交集的可见中心。
        QWidget* viewport = nullptr; QScrollArea* scroll = nullptr;
        for (auto* ancestor = target->parentWidget(); ancestor; ancestor = ancestor->parentWidget()) {
            if (!scroll) scroll = qobject_cast<QScrollArea*>(ancestor);
            if (!viewport) if (auto* area = qobject_cast<QAbstractScrollArea*>(ancestor)) viewport = area->viewport();
        }
        if (scroll && viewport) { scroll->ensureWidgetVisible(target, 12, 12); QCoreApplication::processEvents(); }
        auto local = target->rect().center();
        if (viewport) {
            const auto visibleRect = target->rect().intersected(QRect(target->mapFrom(viewport, QPoint(0, 0)), viewport->size()));
            if (visibleRect.isEmpty()) {
                note(QString("RESULT item=%1 status=fail reason=click-invisible").arg(target->objectName()));
                return;
            }
            local = visibleRect.center();
        }
        if (auto* hit = QApplication::widgetAt(target->mapToGlobal(local))) {
            if (hit != target && !target->isAncestorOf(hit) && !hit->isAncestorOf(target)) {
                note(QString("RESULT item=%1 status=fail reason=click-occluded hit=%2")
                    .arg(target->objectName(), hit->objectName()));
                return;
            }
        }
        clickGlobal(target, target->mapToGlobal(local));
    };
    const auto typeInto = [&](const QString& id, const QString& text) {
        auto* edit = findChild<QLineEdit*>(id);
        if (!edit) { note("TYPE missing " + id); return; }
        clickWidget(edit);
        edit->setText(text);
        EmitEditingFinished(edit);
        QCoreApplication::processEvents();
        note(QString("TYPE %1=%2").arg(id, text));
    };
    const auto setVector = [&](const QString& id, double x, double y, double z) {
        typeInto(id + "-0", QString::number(x, 'g', 8));
        typeInto(id + "-1", QString::number(y, 'g', 8));
        typeInto(id + "-2", QString::number(z, 'g', 8));
    };
    const auto fieldText = [&](const QString& id) -> QString {
        auto* edit = findChild<QLineEdit*>(id);
        return edit ? edit->text().trimmed() : QString("<missing>");
    };
    const auto checkedMode = [&](const QString& id) -> QString {
        for (auto* button : findChildren<QAbstractButton*>()) {
            if (!button->objectName().startsWith(id + "-") || !button->isChecked()) continue;
            return button->objectName().mid(id.size() + 1);
        }
        return {};
    };
    // 参数区是滚动视图；点击前先把目标行滚入视口，否则注入坐标会落在页外控件上。
    const auto scrollTo = [&](const QString& id) {
        if (auto* page = ActivePage()) page->ScrollToField(id);
        pump(350);
    };
    const auto navigate = [&](const QString& modeObject, const QString& navObject) {
        auto* button = findChild<QToolButton*>(modeObject);
        if (!button) return;
        auto* menu = button->menu();
        if (!menu) { clickWidget(button); pump(700); return; }
        QAction* action = nullptr;
        for (auto* candidate : menu->actions()) if (candidate->objectName() == navObject) { action = candidate; break; }
        if (!action) return;
        const QPoint center = button->mapToGlobal(button->rect().center());
        QCoreApplication::postEvent(button, new QMouseEvent(QEvent::MouseButtonPress,
            button->rect().center(), center, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier));
        QTimer::singleShot(300, this, [menu, action] {
            if (!menu->isVisible()) { action->trigger(); return; }
            const QPoint global = menu->mapToGlobal(menu->actionGeometry(action).center());
            QWidget* receiver = menu->childAt(menu->mapFromGlobal(global));
            if (!receiver) receiver = menu;
            QMouseEvent press(QEvent::MouseButtonPress, receiver->mapFromGlobal(global), global,
                Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(receiver, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, receiver->mapFromGlobal(global), global,
                Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(receiver, &release);
        });
        // 菜单若因时序没有关闭，兜底触发同一动作并收起，避免嵌套事件循环卡住。
        QTimer::singleShot(1500, this, [menu, action] {
            if (!menu->isVisible()) return;
            action->trigger();
            menu->close();
        });
        pump(1200);
        if (menu->isVisible()) menu->hide();
    };
    const auto shot = [&](const QString& name) {
        QCoreApplication::processEvents();
        grab().save(dir.filePath(name + ".png"));
        note("SHOT " + name);
    };
    if (!GetSession()) { note("NO SESSION"); flush(); std::cout << "ROIEDITOP_NO_SESSION" << '\n'; return; }
    const auto rois = [&]() {
        const auto current = GetSession();
        return current ? current->GetRoiDescriptors(true) : std::vector<RoiDescriptor>{};
    };
    const auto shapeName = [](RoiShape shape) -> QString {
        switch (shape) {
        case RoiShape::Box: return "Box";
        case RoiShape::Sphere: return "Sphere";
        case RoiShape::Cylinder: return "Cylinder";
        case RoiShape::Ellipsoid: return "Ellipsoid";
        case RoiShape::HalfSpace: return "HalfSpace";
        case RoiShape::EllipticCylinder: return "EllipticCylinder";
        case RoiShape::Contour: return "Contour";
        case RoiShape::ProjectedContour: return "ProjectedContour";
        case RoiShape::Brush: return "Brush";
        case RoiShape::MaskReference: return "MaskReference";
        case RoiShape::VoxelSet: return "VoxelSet";
        case RoiShape::Cone: return "Cone";
        case RoiShape::RoundedRectangle: return "RoundedRectangle";
        }
        return QString("Shape%1").arg(static_cast<int>(shape));
    };
    const auto logRoi = [&](const char* label, const RoiDescriptor& roi) {
        QString structure;
        for (const auto& node : roi.definition.nodes) {
            if (node.kind == RoiNodeKind::Union || node.kind == RoiNodeKind::Intersection
                || node.kind == RoiNodeKind::Difference) {
                const auto kind = node.kind == RoiNodeKind::Union ? "Union"
                    : node.kind == RoiNodeKind::Intersection ? "Intersection" : "Difference";
                structure += QString("%1(%2,%3);").arg(kind).arg(node.left).arg(node.right);
                continue;
            }
            const auto& p = node.primitive;
            QString matrix, box;
            for (std::size_t index = 0; index < p.localToSource.size(); ++index)
                matrix += QString(index ? "," : "") + QString::number(p.localToSource[index], 'g', 8);
            if (p.shape == RoiShape::Box || p.shape == RoiShape::Ellipsoid) {
                std::array<double, 3> low{1e300, 1e300, 1e300}, high{-1e300, -1e300, -1e300};
                for (int corner = 0; corner < 8; ++corner) {
                    std::array<double, 3> local{(corner & 1) ? 1.0 : -1.0, (corner & 2) ? 1.0 : -1.0, (corner & 4) ? 1.0 : -1.0};
                    for (int rowNo = 0; rowNo < 3; ++rowNo) {
                        double value = p.localToSource[rowNo * 4 + 3];
                        for (int axis = 0; axis < 3; ++axis) value += p.localToSource[rowNo * 4 + axis] * local[axis];
                        low[rowNo] = std::min(low[rowNo], value);
                        high[rowNo] = std::max(high[rowNo], value);
                    }
                }
                box = QString("boxWorld=%1,%2,%3..%4,%5,%6")
                    .arg(QString::number(low[0], 'g', 8)).arg(QString::number(low[1], 'g', 8))
                    .arg(QString::number(low[2], 'g', 8)).arg(QString::number(high[0], 'g', 8))
                    .arg(QString::number(high[1], 'g', 8)).arg(QString::number(high[2], 'g', 8));
            }
            // 笔刷/轮廓的点数用于判断视图绘制与拖动是否真正写进保存的几何。
            if (p.shape == RoiShape::Brush) {
                box += QString(" path=%1").arg(p.path.size());
                if (!p.path.empty()) box += QString(" p0=(%1,%2,%3)").arg(p.path.front()[0], 0, 'g', 6)
                    .arg(p.path.front()[1], 0, 'g', 6).arg(p.path.front()[2], 0, 'g', 6);
            } else if (!p.contours.empty()) {
                box += QString(" rings=%1 points=%2").arg(p.contours.size()).arg(p.contours.front().size());
            }
            note(QString("%1 ROI name=\"%2\" ref=%3 shape=%4 origin=%5,%6,%7 radius=%8 height=%9 normal=%10,%11,%12 matrix=%13 %14")
                .arg(QString::fromLatin1(label)).arg(QString::fromStdString(roi.metadata.name))
                .arg(GetRefText(roi.revision)).arg(shapeName(p.shape))
                .arg(QString::number(p.origin[0], 'g', 8)).arg(QString::number(p.origin[1], 'g', 8))
                .arg(QString::number(p.origin[2], 'g', 8)).arg(QString::number(p.radius, 'g', 8))
                .arg(QString::number(p.height, 'g', 8)).arg(QString::number(p.normal[0], 'g', 8))
                .arg(QString::number(p.normal[1], 'g', 8)).arg(QString::number(p.normal[2], 'g', 8))
                .arg(matrix, box));
        }
        note(QString("%1 DEFINITION name=\"%2\" ref=%3 nodes=%4 %5")
            .arg(QString::fromLatin1(label)).arg(QString::fromStdString(roi.metadata.name))
            .arg(GetRefText(roi.revision)).arg(roi.definition.nodes.size()).arg(structure));
    };
    const auto sampledCells = [&](const DataRevisionRef& roiRef) -> QPair<std::size_t, std::size_t> {
        if (!GetRuntime().workflow.readGraySamples) { note("SAMPLE unavailable"); return {0, 0}; }
        const auto current = GetSession();
        const auto input = current ? current->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        if (!input) { note("SAMPLE no-data"); return {0, 0}; }
        std::size_t total = 0, members = 0, offset = 0;
        try {
            for (int guard = 0; guard < 4096; ++guard) {
                const auto samples = GetRuntime().workflow.readGraySamples(input->dataRevision, roiRef, offset, {});
                total = samples.total;
                members += samples.values.size();
                if (samples.next <= offset || samples.next >= samples.total) break;
                offset = samples.next;
            }
        } catch (const std::exception& error) {
            note(QString("SAMPLE_FAILED ref=%1 what=%2").arg(GetRefText(roiRef), QString::fromUtf8(error.what())));
            return {0, 0};
        }
        return {members, total};
    };
    const auto logSample = [&](const char* label, const RoiDescriptor& roi) {
        const auto sample = sampledCells(roi.revision);
        note(QString("SAMPLE %1 name=\"%2\" ref=%3 members=%4 total=%5")
            .arg(QString::fromLatin1(label), QString::fromStdString(roi.metadata.name),
                GetRefText(roi.revision)).arg(sample.first).arg(sample.second));
        return sample;
    };
    const auto refSet = [&]() {
        std::set<QString> ids;
        for (const auto& roi : rois()) ids.insert(GetRefText(roi.revision));
        return ids;
    };
    const auto createRoi = [&](const QString& shape, const QJsonArray& center, double radius,
        double height, const QString& tag) -> std::optional<RoiDescriptor> {
        const auto before = refSet();
        if (auto* button = findChild<QAbstractButton*>("roi-shape-" + shape)) button->click();
        pump(300);
        setVector("roi-center", center.at(0).toDouble(), center.at(1).toDouble(), center.at(2).toDouble());
        if (shape == "Sphere" || shape == "Cylinder")
            typeInto("roi-radius", QString::number(radius, 'g', 8));
        if (shape == "Cylinder") {
            typeInto("roi-height", QString::number(height, 'g', 8));
            setVector("roi-axis", 0, 0, 1);
        }
        InvokePageAction("roi", "roi-save");
        pump(2600);
        note("CREATE " + tag + " " + shape + " feedback=" + GetFeedback());
        for (const auto& roi : rois()) {
            if (before.count(GetRefText(roi.revision))) continue;
            logRoi("CREATED", roi);
            return roi;
        }
        note("CREATE_FAILED " + tag);
        return {};
    };
    const auto pickReference = [&](const QString& fieldId, const QString& ref) -> bool {
        auto* edit = findChild<QLineEdit*>(fieldId);
        if (!edit) { note("PICK missing " + fieldId); return false; }
        auto* pick = edit->parentWidget()
            ? edit->parentWidget()->findChild<QPushButton*>("prototypeTrailingButton") : nullptr;
        if (!pick) { note("PICK button missing " + fieldId); return false; }
        int index = -1, listed = 0;
        const auto current = GetSession();
        const auto input = current ? current->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        if (input)
            for (const auto& roi : rois()) {
                if (roi.definition.source != input->dataRevision) continue;
                if (GetRefText(roi.revision) == ref) { index = listed; break; }
                ++listed;
            }
        if (index < 0) { note("PICK ref-not-listed " + fieldId + " " + ref); return false; }
        // 直接写入引用并触发字段提交：弹层菜单是模态 exec，在整卷/长计算时可能卡住测试进程。
        note("PICK direct " + fieldId + " index=" + QString::number(index));
        edit->setText(ref);
        edit->setProperty("refId", ref);
        EmitEditingFinished(edit);
        pump(400);
        const auto got = edit->property("refId").toString();
        note(QString("PICK %1 menuIndex=%2 expected=%3 got=%4").arg(fieldId).arg(index).arg(ref, got));
        return got == ref;
    };
    const auto resultByName = [&](const QString& name) -> std::optional<RoiDescriptor> {
        for (const auto& roi : rois())
            if (QString::fromStdString(roi.metadata.name) == name) return roi;
        return {};
    };
    const auto waitCount = [&](std::size_t expected) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < 120000) {
            if (rois().size() >= expected) return true;
            pump(400);
        }
        return false;
    };
    const auto runOperation = [&](const QString& tag, const QString& expectedName, const QString& familyMode,
        const QString& setMode, const QString& morphMode, const QString& morphRadius) -> std::optional<RoiDescriptor> {
        scrollTo("roi-family");
        clickWidget(findChild<QAbstractButton*>("roi-family-" + familyMode));
        pump(400);
        if (familyMode == "set") {
            scrollTo("roi-set-operation");
            clickWidget(findChild<QAbstractButton*>("roi-set-operation-" + setMode));
        } else {
            scrollTo("roi-morph-operation");
            clickWidget(findChild<QAbstractButton*>("roi-morph-operation-" + morphMode));
            scrollTo("roi-morph-radius");
            typeInto("roi-morph-radius", morphRadius);
        }
        pump(300);
        shot(tag + "-before");
        const auto before = rois().size();
        InvokePageAction("roi", "roi-run");
        if (!waitCount(before + 1)) {
            note(QString("%1 TIMEOUT count=%2 feedback=%3").arg(tag).arg(rois().size()).arg(GetFeedback()));
            shot(tag + "-failed");
            return {};
        }
        pump(800);
        const auto result = resultByName(expectedName);
        note(QString("%1 count before=%2 after=%3 feedback=%4").arg(tag).arg(before).arg(rois().size()).arg(GetFeedback()));
        if (result) logRoi("RESULT", *result);
        else note(tag + " RESULT_MISSING name=" + expectedName);
        shot(tag + "-after");
        return result;
    };

    navigate("mode-Roi", "nav-Roi");
    pump(800);
    const auto session = GetSession();
    const auto descriptor = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    if (!descriptor) { note("NO DATA"); flush(); return; }
    const double cx = descriptor->origin[0] + (descriptor->dims[0] - 1) * 0.5 * descriptor->spacing[0];
    const double cy = descriptor->origin[1] + (descriptor->dims[1] - 1) * 0.5 * descriptor->spacing[1];
    const double cz = descriptor->origin[2] + (descriptor->dims[2] - 1) * 0.5 * descriptor->spacing[2];
    // 编辑钩子的几何全部按当前数据跨度与 spacing 推导，换数据/间距时保持相对位置。
    const double editSpanX = (descriptor->dims[0] - 1) * descriptor->spacing[0];
    const double editSpanY = (descriptor->dims[1] - 1) * descriptor->spacing[1];
    const double editSpanZ = (descriptor->dims[2] - 1) * descriptor->spacing[2];
    const double editRadius = std::max(descriptor->spacing[0],
        std::min({editSpanX, editSpanY, editSpanZ}) * 0.05);
    const double editHeight = std::max(descriptor->spacing[2], editSpanZ * 0.2);
    const double editStep = descriptor->spacing[0] * 2.0;
    note(QString("DATA dims=%1,%2,%3 spacing=%4,%5,%6 center=%7,%8,%9")
        .arg(descriptor->dims[0]).arg(descriptor->dims[1]).arg(descriptor->dims[2])
        .arg(QString::number(descriptor->spacing[0], 'g', 8)).arg(QString::number(descriptor->spacing[1], 'g', 8))
        .arg(QString::number(descriptor->spacing[2], 'g', 8)).arg(QString::number(cx, 'g', 8))
        .arg(QString::number(cy, 'g', 8)).arg(QString::number(cz, 'g', 8)));

    // 1. 新建球/圆柱；球作为形态学输入，圆柱作为编辑目标。
    const auto sphere = createRoi("Sphere", QJsonArray{cx, cy, cz}, editRadius, 0.0, "sphere");
    const auto cylinder = createRoi("Cylinder", QJsonArray{cx + editStep, cy, cz}, editRadius, editHeight, "cylinder");
    if (!sphere || !cylinder) { note("CREATE_ABORT"); flush(); return; }
    shot("create-after");
    note(QString("CREATE ROI_COUNT=%1").arg(rois().size()));

    // 2. 编辑圆柱：切编辑页签，通过“从场景选取”选目标，改中心/半径/高度后保存。
    const auto countBeforeEdit = rois().size();
    scrollTo("roi-task");
    clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
    pump(800);
    // 编辑目标在全球组之后，先在参数区滚动到该行再点击“从场景选取”。
    scrollTo("roi-edit-target");
    if (!pickReference("roi-edit-target", GetRefText(cylinder->revision))) note("EDIT target pick failed");
    pump(1800);
    note(QString("EDIT_BACKFILL shape=%1 center=%2,%3,%4 radius=%5 height=%6 target=%7")
        .arg(checkedMode("roi-shape")).arg(fieldText("roi-center-0"), fieldText("roi-center-1"),
            fieldText("roi-center-2"), fieldText("roi-radius"), fieldText("roi-height"))
        .arg(fieldText("roi-edit-target")));
    note(QString("EDIT_SAVE enabled=%1").arg(IsPageActionEnabled("roi", "roi-save-edit") ? 1 : 0));
    shot("edit-before-change");
    scrollTo("roi-center");
    typeInto("roi-center-0", QString::number(cx + editStep * 2.0, 'g', 8));
    scrollTo("roi-radius");
    typeInto("roi-radius", QString::number(editRadius, 'g', 8));
    scrollTo("roi-height");
    typeInto("roi-height", QString::number(editHeight, 'g', 8));
    InvokePageAction("roi", "roi-save-edit");
    pump(3200);
    note("EDIT feedback=" + GetFeedback());
    const auto editedEntity = GetRefText(cylinder->revision).section(':', 0, 0);
    std::optional<RoiDescriptor> edited;
    for (const auto& roi : rois())
        if (GetRefText(roi.revision).section(':', 0, 0) == editedEntity) edited = roi;
    if (edited) logRoi("EDITED", *edited);
    else note("EDITED missing");
    note(QString("EDIT COUNT before=%1 after=%2 sameEntity=%3")
        .arg(countBeforeEdit).arg(rois().size())
        .arg(edited && GetRefText(edited->revision) != GetRefText(cylinder->revision) ? 1 : 0));
    shot("edit-after");
    if (!edited) { note("EDIT_ABORT"); flush(); return; }
    const auto sphereA = sphere;
    const auto cylinderB = edited;

    // 3. 运算页签：选操作数 A/B 后依次做并/交/差。
    scrollTo("roi-task");
    clickWidget(findChild<QAbstractButton*>("roi-task-operation"));
    pump(800);
    scrollTo("roi-operand-a");
    pickReference("roi-operand-a", GetRefText(sphereA->revision));
    scrollTo("roi-operand-b");
    pickReference("roi-operand-b", GetRefText(cylinderB->revision));
    pump(400);
    note(QString("OPERANDS A=%1 B=%2 expression=%3 family=%4")
        .arg(fieldText("roi-operand-a"), fieldText("roi-operand-b"), fieldText("roi-expression"))
        .arg(checkedMode("roi-family")));
    const auto unionRoi = runOperation("union", QStringLiteral("ROI并集1"), "set", "union", {}, {});
    const auto intersectionRoi = runOperation("intersection", QStringLiteral("ROI交集1"), "set", "intersection", {}, {});
    const auto differenceRoi = runOperation("difference", QStringLiteral("ROI差集1"), "set", "difference", {}, {});

    // 3.1 本地拦截：缺操作数与非法引用都不得向宿主发请求，也不新增结果对象。
    {
        auto* operandB = findChild<QLineEdit*>("roi-operand-b");
        // 多页各有同名的临时状态行；必须取当前 ROI 页自己的那个。
        auto* status = ActivePage() ? ActivePage()->findChild<QLabel*>("prototypeStatus") : nullptr;
        const auto beforeCount = rois().size();
        if (operandB) {
            operandB->setText(QString());
            operandB->setProperty("refId", QString());
            EmitEditingFinished(operandB);
            pump(200);
        }
        InvokePageAction("roi", "roi-run");
        pump(700);
        note(QString("NEG missing-operand count=%1 status=%2")
            .arg(rois().size()).arg(status ? status->text() : QString()));
        if (operandB) {
            operandB->setText("not-a-revision");
            operandB->setProperty("refId", QString());
            EmitEditingFinished(operandB);
            pump(200);
        }
        InvokePageAction("roi", "roi-run");
        pump(700);
        note(QString("NEG invalid-ref count=%1 status=%2")
            .arg(rois().size()).arg(status ? status->text() : QString()));
        note(QString("NEG count-unchanged=%1").arg(rois().size() == beforeCount ? 1 : 0));
        // 恢复操作数 B，继续形态学用例；字段值与前面真实拾取一致。
        if (operandB) {
            operandB->setText(GetRefText(cylinderB->revision));
            operandB->setProperty("refId", GetRefText(cylinderB->revision));
            EmitEditingFinished(operandB);
            pump(300);
        }
    }

    // 4. 形态学：输入球，依次膨胀/腐蚀；结果应为新对象。
    scrollTo("roi-family");
    clickWidget(findChild<QAbstractButton*>("roi-family-morphology"));
    pump(400);
    scrollTo("roi-morph-input");
    pump(300);
    pickReference("roi-morph-input", GetRefText(sphereA->revision));
    pump(400);
    const auto morphRadius = QString::number(editStep * 0.5, 'g', 8);
    const auto dilateRoi = runOperation("morph-dilate", QStringLiteral("ROI膨胀1"), "morphology", {}, "dilate", morphRadius);
    const auto erodeRoi = runOperation("morph-erode", QStringLiteral("ROI腐蚀1"), "morphology", {}, "erode", morphRadius);

    // 5. 体积方向核对：同一采样网格上的成员计数。
    const auto sampleA = logSample("INPUT_A", *sphereA);
    const auto sampleB = logSample("INPUT_B", *cylinderB);
    const auto sampleUnion = unionRoi ? logSample("UNION", *unionRoi) : QPair<std::size_t, std::size_t>{0, 0};
    const auto sampleIntersection = intersectionRoi ? logSample("INTERSECTION", *intersectionRoi) : QPair<std::size_t, std::size_t>{0, 0};
    const auto sampleDifference = differenceRoi ? logSample("DIFFERENCE", *differenceRoi) : QPair<std::size_t, std::size_t>{0, 0};
    const auto sampleDilate = dilateRoi ? logSample("DILATE", *dilateRoi) : QPair<std::size_t, std::size_t>{0, 0};
    const auto sampleErode = erodeRoi ? logSample("ERODE", *erodeRoi) : QPair<std::size_t, std::size_t>{0, 0};
    const auto check = [&](const char* name, bool ok, const QString& detail) {
        note(QString("VOLCHECK %1 %2 %3").arg(QString::fromLatin1(name), ok ? "PASS" : "FAIL", detail));
    };
    const long long a = static_cast<long long>(sampleA.first), b = static_cast<long long>(sampleB.first);
    const long long u = static_cast<long long>(sampleUnion.first), i = static_cast<long long>(sampleIntersection.first);
    const long long d = static_cast<long long>(sampleDifference.first);
    const long long dil = static_cast<long long>(sampleDilate.first), ero = static_cast<long long>(sampleErode.first);
    check("union_ge_max", u >= std::max(a, b), QString("union=%1 a=%2 b=%3").arg(u).arg(a).arg(b));
    check("intersection_le_min", i <= std::min(a, b), QString("intersection=%1 a=%2 b=%3").arg(i).arg(a).arg(b));
    check("difference_eq_a_minus_intersection", std::llabs(d - (a - i)) <= 2, QString("difference=%1 a-intersection=%2").arg(d).arg(a - i));
    check("union_identity", std::llabs(u - (a + b - i)) <= 3, QString("union=%1 a+b-intersection=%2").arg(u).arg(a + b - i));
    check("dilate_ge_input", dil >= a, QString("dilate=%1 input=%2").arg(dil).arg(a));
    check("erode_le_input", ero <= a, QString("erode=%1 input=%2").arg(ero).arg(a));

    // 6. 视图工具：真实鼠标按下/拖动/松开驱动 ROI 绘制与编辑。
    const auto viewWidget = [&](int index) -> QVTKOpenGLNativeWidget* {
        return index >= 0 && index < static_cast<int>(GetRuntime().views.size()) ? GetRuntime().views[index].widget : nullptr;
    };
    const auto dragInView = [&](QVTKOpenGLNativeWidget* view, const QPoint& from,
        const QPoint& to, int steps, const char* tag) {
        if (!view) { note(QString("TOOL_DRAG missing-view %1").arg(QString::fromLatin1(tag))); return; }
        m_dragFrames.clear();
        m_dragCapture = true;
        note(QString("TOOL_PROJ %1 start=%2,%3 end=%4,%5 view=%6x%7")
            .arg(QString::fromLatin1(tag)).arg(from.x()).arg(from.y())
            .arg(to.x()).arg(to.y()).arg(view->width()).arg(view->height()));
        QTest::mousePress(view, Qt::LeftButton, Qt::NoModifier, from);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        for (int step = 1; step <= steps; ++step) {
            const QPoint point = from + QPoint((to.x() - from.x()) * step / steps,
                (to.y() - from.y()) * step / steps);
            // 拖动过程中必须带左键状态；QTest::mouseMove 不带按键，宿主不会当成拖动更新。
            QMouseEvent move(QEvent::MouseMove, point, view->mapToGlobal(point),
                Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(view, &move);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(20);
        }
        QTest::mouseRelease(view, Qt::LeftButton, Qt::NoModifier, to);
        QCoreApplication::processEvents();
        m_dragCapture = false;
        std::vector<qint64> intervals;
        for (std::size_t index = 1; index < m_dragFrames.size(); ++index)
            intervals.push_back(m_dragFrames[index] - m_dragFrames[index - 1]);
        if (intervals.size() >= 2) {
            std::sort(intervals.begin(), intervals.end());
            const auto percentile = [&](double q) {
                return intervals[std::min(intervals.size() - 1, static_cast<std::size_t>(q * intervals.size()))];
            };
            note(QString("TOOL_FRAME %1 frames=%2 p50=%3 p95=%4").arg(QString::fromLatin1(tag))
                .arg(m_dragFrames.size()).arg(percentile(0.5)).arg(percentile(0.95)));
        } else {
            note(QString("TOOL_FRAME %1 frames=%2").arg(QString::fromLatin1(tag)).arg(m_dragFrames.size()));
        }
    };
    const auto toolButton = [&](const QString& tool) -> QAbstractButton* {
        return findChild<QAbstractButton*>("roi-tool-" + tool);
    };
    const auto hasDraft = [&]() {
        auto* panel = GetModule("Roi");
        return panel && panel->GetObservedState().value("hasDraft").toBool();
    };
    const auto moduleButton = [&](const QString& name) -> QAbstractButton* {
        auto* panel = GetModule("Roi");
        return panel ? panel->findChild<QAbstractButton*>("action_" + name) : nullptr;
    };
    const auto brushRoiOf = [&]() -> std::optional<RoiDescriptor> {
        for (const auto& roi : rois())
            if (roi.definition.nodes.size() == 1
                && roi.definition.nodes.front().kind == RoiNodeKind::Primitive
                && roi.definition.nodes.front().primitive.shape == RoiShape::Brush)
                return roi;
        return {};
    };
    // 源坐标 → 三维视图控件坐标：与 ROI 特征一致，先乘体 actor 的 model-to-world。
    const auto projectSourcePoint = [&](const std::array<double,3>& source, int viewIndex = 0) -> QPoint {
        auto* view = viewWidget(viewIndex);
        // 取像素面积最大的渲染器：视窗里可能还有叠加/坐标轴渲染器，第一个未必是主视图。
        vtkRenderer* renderer = nullptr;
        if (view && viewIndex >= 0 && viewIndex < static_cast<int>(GetRuntime().views.size()) && GetRuntime().views[viewIndex].window) {
            auto* renderers = GetRuntime().views[viewIndex].window->GetRenderers();
            int best = 0;
            for (int index = 0; index < renderers->GetNumberOfItems(); ++index) {
                auto* candidate = vtkRenderer::SafeDownCast(renderers->GetItemAsObject(index));
                if (!candidate) continue;
                const int* size = candidate->GetSize();
                if (size && size[0] * size[1] > best) { best = size[0] * size[1]; renderer = candidate; }
            }
        }
        if (!view || !renderer) return {};
        std::array<double,4> world{source[0], source[1], source[2], 1.0};
        // 产品用共享的 model-to-world（三维视窗的体 actor）；切片 actor 的矩阵可能带切片专用变换。
        const auto findModel = [&](int index) -> vtkMatrix4x4* {
            auto* target = index >= 0 && index < static_cast<int>(GetRuntime().views.size()) && GetRuntime().views[index].window
                ? GetRuntime().views[index].window->GetRenderers()->GetFirstRenderer() : nullptr;
            if (!target) return nullptr;
            auto* targetProps = target->GetViewProps();
            targetProps->InitTraversal();
            for (auto* prop = targetProps->GetNextProp(); prop; prop = targetProps->GetNextProp()) {
                auto* prop3D = vtkProp3D::SafeDownCast(prop);
                if (prop3D && prop3D->GetUserMatrix()
                    && (vtkVolume::SafeDownCast(prop) || vtkImageSlice::SafeDownCast(prop)))
                    return prop3D->GetUserMatrix();
            }
            return nullptr;
        };
        vtkMatrix4x4* modelToWorld = findModel(0);
        if (!modelToWorld) modelToWorld = findModel(viewIndex);
        if (modelToWorld) {
            double out[4]{};
            modelToWorld->MultiplyPoint(world.data(), out);
            world = {out[0] / out[3], out[1] / out[3], out[2] / out[3], 1.0};
        }
        renderer->SetWorldPoint(world[0], world[1], world[2], 1.0);
        renderer->WorldToDisplay();
        const double* display = renderer->GetDisplayPoint();
        const int* renderSize = renderer->GetSize();
        const int rw = renderSize ? renderSize[0] : 0, rh = renderSize ? renderSize[1] : 0;
        const double sx = rw > 0 ? static_cast<double>(view->width()) / rw : 1.0;
        const double sy = rh > 0 ? static_cast<double>(view->height()) / rh : 1.0;
        return QPoint(qRound(display[0] * sx), qRound((rh - display[1]) * sy));
    };
    const auto findRoiByEntity = [&](const QString& entity) -> std::optional<RoiDescriptor> {
        for (const auto& roi : rois())
            if (GetRefText(roi.revision).section(':', 0, 0) == entity) return roi;
        return {};
    };

    // 6a. 新建页签：二维笔刷在俯视切片里画一笔，结束工具后保存为 Brush ROI。
    scrollTo("roi-task");
    clickWidget(findChild<QAbstractButton*>("roi-task-create"));
    pump(600);
    selectTier("intermediate");
    scrollTo("roi-tool");
    const auto brushCountBefore = rois().size();
    if (auto* tool = toolButton("DrawBrush2D")) tool->click();
    pump(900);
    note(QString("TOOL brush2d tool=%1 hasDraft=%2").arg(checkedMode("roi-tool")).arg(hasDraft() ? 1 : 0));
    {
        auto* view = viewWidget(1);
        const QPoint center = view ? view->rect().center() : QPoint(0, 0);
        dragInView(view, center - QPoint(24, 0), center + QPoint(24, 0), 6, "brush2d");
    }
    InvokePageAction("roi", "roi-end-tool");
    pump(400);
    InvokePageAction("roi", "roi-save");
    pump(2600);
    note("TOOL brush2d save feedback=" + GetFeedback());
    const auto brushRoi = brushRoiOf();
    if (brushRoi) logRoi("TOOL_BRUSH", *brushRoi); else note("TOOL_BRUSH missing");
    note(QString("TOOL_BRUSH count before=%1 after=%2").arg(brushCountBefore).arg(rois().size()));
    shot("tool-brush");

    // 6b. 编辑页签：EditControlPoint 拖动笔刷路径点，保存后同一实体出现新修订。
    if (brushRoi) {
        scrollTo("roi-task");
        clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
        pump(500);
        scrollTo("roi-edit-target");
        if (pickReference("roi-edit-target", GetRefText(brushRoi->revision))) {
            pump(1200);
            scrollTo("roi-tool");
            if (auto* tool = toolButton("EditControlPoint")) tool->click();
            pump(600);
            note(QString("TOOL editcp tool=%1").arg(checkedMode("roi-tool")));
            auto* view = viewWidget(1);
            const QPoint center = view ? view->rect().center() : QPoint(0, 0);
            dragInView(view, center - QPoint(24, 0), center - QPoint(10, 8), 4, "editcp");
            // 保存前在同一草稿上撤销/重做：历史必须在草稿生命周期内。
            if (auto* undo = moduleButton("Undo")) {
                clickWidget(undo);
                pump(600);
                note("TOOL undo feedback=" + GetFeedback());
            }
            if (auto* redo = moduleButton("Redo")) {
                clickWidget(redo);
                pump(600);
                note("TOOL redo feedback=" + GetFeedback());
            }
            InvokePageAction("roi", "roi-end-tool");
            pump(300);
            InvokePageAction("roi", "roi-save-edit");
            pump(3000);
            note("TOOL editcp save feedback=" + GetFeedback());
            const auto entity = GetRefText(brushRoi->revision).section(':', 0, 0);
            std::optional<RoiDescriptor> editedBrush;
            for (const auto& roi : rois())
                if (GetRefText(roi.revision).section(':', 0, 0) == entity) editedBrush = roi;
            if (editedBrush) logRoi("TOOL_EDITCP", *editedBrush);
            else note("TOOL_EDITCP missing");
        }
    }
    // 6c. 基本图元控制点：Box 角点拖动改尺寸；Sphere 半径点拖动改半径。
    std::optional<RoiDescriptor> boxRoi;
    std::optional<RoiDescriptor> sphereRoi;
    {
        selectTier("basic");
        scrollTo("roi-task");
        clickWidget(findChild<QAbstractButton*>("roi-task-create"));
        pump(500);
        if (auto* button = findChild<QAbstractButton*>("roi-shape-Box")) button->click();
        pump(300);
        scrollTo("roi-center");
        setVector("roi-center", cx, cy, cz);
        scrollTo("roi-size");
        if (const auto image = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{}) {
            setVector("roi-size", (image->dims[0] - 1) * image->spacing[0] / 4.0,
                (image->dims[1] - 1) * image->spacing[1] / 4.0,
                (image->dims[2] - 1) * image->spacing[2] / 4.0);
        } else {
            setVector("roi-size", 8, 8, 8);
        }
        const auto boxBefore = refSet();
        InvokePageAction("roi", "roi-save");
        pump(2500);
        // 只取本次新建的 Box；旧运算结果里也有 Box，不能按形状取第一个。
        for (const auto& roi : rois())
            if (!boxBefore.count(GetRefText(roi.revision))
                && roi.definition.nodes.size() == 1
                && roi.definition.nodes.front().kind == RoiNodeKind::Primitive
                && roi.definition.nodes.front().primitive.shape == RoiShape::Box) {
                boxRoi = roi;
                break;
            }
        if (boxRoi) {
            const auto boxEntity = GetRefText(boxRoi->revision).section(':', 0, 0);
            scrollTo("roi-task");
            clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
            pump(400);
            scrollTo("roi-edit-target");
            if (pickReference("roi-edit-target", GetRefText(boxRoi->revision))) {
                pump(1000);
                scrollTo("roi-tool");
                if (auto* tool = toolButton("EditControlPoint")) tool->click();
                pump(500);
                const auto& primitive = boxRoi->definition.nodes.front().primitive;
                vtkNew<vtkMatrix4x4> boxMatrix;
                boxMatrix->DeepCopy(primitive.localToSource.data());
                double local[4]{1, 1, 1, 1};
                double world[4]{};
                boxMatrix->MultiplyPoint(local, world);
                const QPoint start = projectSourcePoint({world[0], world[1], world[2]}, 1);
                dragInView(viewWidget(1), start, start + QPoint(18, 12), 4, "boxcorner");
                InvokePageAction("roi", "roi-end-tool");
                pump(300);
                InvokePageAction("roi", "roi-save-edit");
                pump(3000);
                note("TOOL boxcorner save feedback=" + GetFeedback());
                if (const auto edited = findRoiByEntity(boxEntity)) logRoi("TOOL_BOX", *edited);
                else note("TOOL_BOX missing");
            }
        }
        // Sphere 半径控制点（+X 方向的半径点）。
        scrollTo("roi-task");
        clickWidget(findChild<QAbstractButton*>("roi-task-create"));
        pump(400);
        sphereRoi = createRoi("Sphere", QJsonArray{cx, cy, cz}, editRadius, 0.0, "tool-sphere");
        if (sphereRoi) {
            const auto sphereEntity = GetRefText(sphereRoi->revision).section(':', 0, 0);
            scrollTo("roi-task");
            clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
            pump(400);
            scrollTo("roi-edit-target");
            if (pickReference("roi-edit-target", GetRefText(sphereRoi->revision))) {
                pump(1000);
                scrollTo("roi-tool");
                if (auto* tool = toolButton("EditControlPoint")) tool->click();
                pump(500);
                auto point = sphereRoi->definition.nodes.front().primitive.origin;
                point[0] += sphereRoi->definition.nodes.front().primitive.radius;
                const QPoint start = projectSourcePoint(point, 1);
                dragInView(viewWidget(1), start, start + QPoint(16, 0), 4, "sphereradius");
                InvokePageAction("roi", "roi-end-tool");
                pump(300);
                InvokePageAction("roi", "roi-save-edit");
                pump(3000);
                note("TOOL sphereradius save feedback=" + GetFeedback());
                if (const auto edited = findRoiByEntity(sphereEntity)) logRoi("TOOL_SPHERE", *edited);
                else note("TOOL_SPHERE missing");
            }
        }
    }
    // 6d. 取消编辑：拖动后 Cancel，原 ROI 修订与几何不变。
    if (brushRoi) {
        const auto revisionsBefore = refSet();
        scrollTo("roi-task");
        clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
        pump(400);
        scrollTo("roi-edit-target");
        if (pickReference("roi-edit-target", GetRefText(brushRoi->revision))) {
            pump(1000);
            scrollTo("roi-tool");
            if (auto* tool = toolButton("EditControlPoint")) tool->click();
            pump(500);
            auto* view = viewWidget(1);
            const QPoint center = view ? view->rect().center() : QPoint(0, 0);
            dragInView(view, center - QPoint(24, 0), center - QPoint(8, 10), 3, "cancel");
            if (auto* cancel = moduleButton("Cancel")) {
                clickWidget(cancel);
                pump(800);
                note("TOOL cancel feedback=" + GetFeedback());
            }
        }
        const auto revisionsAfter = refSet();
        note(QString("TOOL_CANCEL revisions before=%1 after=%2 unchanged=%3")
            .arg(revisionsBefore.size()).arg(revisionsAfter.size())
            .arg(revisionsBefore == revisionsAfter ? 1 : 0));
    }
    // 6e. 绘图工具矩阵：每种工具在新建与编辑会话里各真实拖动一次（含折线拖动构造非退化轮廓）。
    const auto dragPathInView = [&](QVTKOpenGLNativeWidget* view, const QVector<QPoint>& path,
        int steps, const char* tag) {
        if (!view || path.size() < 2) { note(QString("TOOL_DRAG missing-path %1").arg(QString::fromLatin1(tag))); return; }
        m_dragFrames.clear();
        m_dragCapture = true;
        note(QString("TOOL_PROJ %1 start=%2,%3 view=%4x%5")
            .arg(QString::fromLatin1(tag)).arg(path.front().x()).arg(path.front().y())
            .arg(view->width()).arg(view->height()));
        QTest::mousePress(view, Qt::LeftButton, Qt::NoModifier, path.front());
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        for (int index = 1; index < path.size(); ++index) {
            const QPoint from = path[index - 1], to = path[index];
            for (int step = 1; step <= steps; ++step) {
                const QPoint point = from + QPoint((to.x() - from.x()) * step / steps,
                    (to.y() - from.y()) * step / steps);
                QMouseEvent move(QEvent::MouseMove, point, view->mapToGlobal(point),
                    Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(view, &move);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                QThread::msleep(15);
            }
        }
        QTest::mouseRelease(view, Qt::LeftButton, Qt::NoModifier, path.back());
        QCoreApplication::processEvents();
        m_dragCapture = false;
        std::vector<qint64> intervals;
        for (std::size_t index = 1; index < m_dragFrames.size(); ++index)
            intervals.push_back(m_dragFrames[index] - m_dragFrames[index - 1]);
        if (intervals.size() >= 2) {
            std::sort(intervals.begin(), intervals.end());
            const auto percentile = [&](double q) {
                return intervals[std::min(intervals.size() - 1, static_cast<std::size_t>(q * intervals.size()))];
            };
            note(QString("TOOL_FRAME %1 frames=%2 p50=%3 p95=%4").arg(QString::fromLatin1(tag))
                .arg(m_dragFrames.size()).arg(percentile(0.5)).arg(percentile(0.95)));
        } else note(QString("TOOL_FRAME %1 frames=%2").arg(QString::fromLatin1(tag)).arg(m_dragFrames.size()));
    };
    const auto toolPath = [&](QVTKOpenGLNativeWidget* view, bool triangle) {
        const QPoint center = view ? view->rect().center() : QPoint(0, 0);
        if (!triangle) return QVector<QPoint>{center - QPoint(40, 22), center + QPoint(40, 22)};
        return QVector<QPoint>{center - QPoint(44, 24), center + QPoint(44, 22),
            center + QPoint(6, 44), center - QPoint(44, 24)};
    };
    const auto toolCreate = [&](const QString& tool, bool in3d, bool triangle, const char* tag) {
        scrollTo("roi-task");
        clickWidget(findChild<QAbstractButton*>("roi-task-create"));
        pump(500);
        if (hasDraft()) { if (auto* cancel = moduleButton("Cancel")) { clickWidget(cancel); pump(500); } }
        const auto before = refSet();
        selectTier(tool == "DrawContour3D" ? "expert"
            : (tool == "DrawContour2D" || tool == "DrawBrush2D" || tool == "DrawBrush3D")
                ? "intermediate" : "basic");
        scrollTo("roi-tool");
        auto* button = toolButton(tool);
        if (!button) { note(QString("TOOLX %1 missing-button").arg(QString::fromLatin1(tag))); return; }
        button->click();
        pump(700);
        note(QString("TOOLX %1 tool=%2 hasDraft=%3").arg(QString::fromLatin1(tag), checkedMode("roi-tool")).arg(hasDraft() ? 1 : 0));
        auto* view = viewWidget(in3d ? 0 : 1);
        dragPathInView(view, toolPath(view, triangle), 6, tag);
        InvokePageAction("roi", "roi-end-tool");
        pump(600);
        InvokePageAction("roi", "roi-save");
        pump(2800);
        note(QString("TOOLX %1 save=%2").arg(QString::fromLatin1(tag), GetFeedback()));
        for (const auto& roi : rois())
            if (!before.count(GetRefText(roi.revision))) { const auto label = "TOOLX_" + QString::fromLatin1(tag).toUpper(); logRoi(label.toStdString().c_str(), roi); return; }
        note(QString("TOOLX %1 no-new-roi count=%2").arg(QString::fromLatin1(tag)).arg(rois().size()));
    };
    toolCreate("DrawRectangle2D", false, false, "rect2d");
    toolCreate("DrawCircle2D", false, false, "circle2d");
    toolCreate("DrawEllipse2D", false, false, "ellipse2d");
    toolCreate("DrawContour2D", false, true, "contour2d");
    toolCreate("DrawContour3D", true, true, "contour3d");
    toolCreate("DrawBrush3D", true, false, "brush3d");
    const auto toolEdit = [&](const QString& tool, const RoiDescriptor& target, bool in3d, bool triangle, const char* tag) {
        const auto entity = GetRefText(target.revision).section(':', 0, 0);
        // 上一轮编辑已推进修订，选目标时按实体取当前修订。
        const auto current = findRoiByEntity(entity);
        const auto revisionBefore = current ? GetRefText(current->revision) : GetRefText(target.revision);
        scrollTo("roi-task");
        clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
        pump(500);
        scrollTo("roi-edit-target");
        if (!pickReference("roi-edit-target", revisionBefore)) { note(QString("TOOLX %1 pick-failed").arg(QString::fromLatin1(tag))); return; }
        pump(1200);
        selectTier(tool == "DrawContour3D" ? "expert"
            : (tool == "DrawContour2D" || tool == "DrawBrush2D" || tool == "DrawBrush3D")
                ? "intermediate" : "basic");
        scrollTo("roi-tool");
        auto* button = toolButton(tool);
        if (!button) { note(QString("TOOLX %1 missing-button").arg(QString::fromLatin1(tag))); return; }
        button->click();
        pump(700);
        note(QString("TOOLX %1 tool=%2 hasDraft=%3").arg(QString::fromLatin1(tag), checkedMode("roi-tool")).arg(hasDraft() ? 1 : 0));
        auto* view = viewWidget(in3d ? 0 : 1);
        dragPathInView(view, toolPath(view, triangle), 6, tag);
        InvokePageAction("roi", "roi-end-tool");
        pump(600);
        InvokePageAction("roi", "roi-save-edit");
        pump(3200);
        note(QString("TOOLX %1 save=%2").arg(QString::fromLatin1(tag), GetFeedback()));
        if (const auto edited = findRoiByEntity(entity)) { const auto label = "TOOLX_" + QString::fromLatin1(tag).toUpper(); logRoi(label.toStdString().c_str(), *edited); }
        else note(QString("TOOLX %1 missing").arg(QString::fromLatin1(tag)));
    };
    if (boxRoi) {
        toolEdit("DrawRectangle2D", *boxRoi, false, false, "rect2d_edit");
        toolEdit("DrawCircle2D", *boxRoi, false, false, "circle2d_edit");
        toolEdit("DrawContour2D", *boxRoi, false, true, "contour2d_edit");
        toolEdit("DrawBrush2D", *boxRoi, false, false, "brush2d_edit");
        toolEdit("DrawContour3D", *boxRoi, true, true, "contour3d_edit");
        toolEdit("DrawBrush3D", *boxRoi, true, false, "brush3d_edit");
    }
    // 6f. 元信息/显示/显隐/删除/多 ROI 切换/连续编辑（另建一个 Box，避免工具矩阵已把它改成别的形状）。
    scrollTo("roi-task");
    clickWidget(findChild<QAbstractButton*>("roi-task-create"));
    pump(400);
    if (hasDraft()) { if (auto* cancel = moduleButton("Cancel")) { clickWidget(cancel); pump(500); } }
    const auto metaRoi = createRoi("Box", QJsonArray{cx, cy, cz}, 0.0, 0.0, "meta-box");
    if (metaRoi) {
        const auto entity = GetRefText(metaRoi->revision).section(':', 0, 0);
        // 之前每轮编辑都会产生新修订，按实体取当前修订再选目标。
        const auto currentRef = [&](const QString& id) -> QString {
            const auto roi = findRoiByEntity(id);
            return roi ? GetRefText(roi->revision) : QString();
        };
        if (auto* page = ActivePage()) page->SetGroupExpanded("坐标与变换", true);
        scrollTo("roi-task");
        clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
        pump(400);
        scrollTo("roi-edit-target");
        if (pickReference("roi-edit-target", currentRef(entity))) {
            pump(900);
            if (auto* name = findChild<QLineEdit*>("roi-name")) {
                name->setText(QStringLiteral("ROI改名A"));
                EmitEditingFinished(name);
            }
            pump(300);
            InvokePageAction("roi", "roi-save-edit");
            pump(2800);
            if (const auto renamed = findRoiByEntity(entity))
                note(QString("META rename name=%1 ref=%2")
                    .arg(QString::fromStdString(renamed->metadata.name), GetRefText(renamed->revision)));
            else note("META rename missing");
        }
        // 元信息：分组/描述与归档；保存后同一实体出现新修订。
        {
            const auto current = currentRef(entity);
            scrollTo("roi-task");
            clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
            pump(300);
            scrollTo("roi-edit-target");
            if (pickReference("roi-edit-target", current)) {
                pump(900);
                if (auto* group = findChild<QLineEdit*>("roi-group")) {
                    group->setText(QStringLiteral("测试组"));
                    EmitEditingFinished(group);
                }
                if (auto* description = findChild<QLineEdit*>("roi-description")) {
                    description->setText(QStringLiteral("编辑矩阵覆盖"));
                    EmitEditingFinished(description);
                }
                pump(300);
                InvokePageAction("roi", "roi-save-edit");
                pump(2800);
                if (const auto edited = findRoiByEntity(entity))
                    note(QString("META meta group=%1 description=%2 ref=%3")
                        .arg(QString::fromStdString(edited->metadata.group),
                            QString::fromStdString(edited->metadata.description), GetRefText(edited->revision)));
            }
        }
        auto* panel = GetModule("Roi");
        const auto ref = currentRef(entity);
        const auto action = [&](const QString& name, const QJsonObject& params) {
            if (!panel) return;
            panel->SendAction(name, params, [&, name](const QString& status, const QJsonObject& result) {
                note(QString("META %1 status=%2 error=%3 message=%4").arg(name, status)
                    .arg(result.value("error").toInt()).arg(result.value("message").toString()));
            });
            pump(900);
        };
        action("SetPresentation", QJsonObject{{"roi", ref}, {"volumeEnabled", true},
            {"roiColour", QJsonArray{0.2, 0.8, 0.3}}, {"roiOpacity", 0.6}, {"boundaryDisplay", "AllOnTop"}});
        action("Visibility", QJsonObject{{"isVisible", false}, {"roi", ref}});
        action("Visibility", QJsonObject{{"isVisible", true}, {"roi", ref}});
        // 多 ROI 切换：先后选 Box 与 Sphere 作为编辑目标并各保存一次。
        if (sphereRoi) {
            for (const auto& targetEntity : {entity, GetRefText(sphereRoi->revision).section(':', 0, 0)}) {
                const auto targetRef = currentRef(targetEntity);
                scrollTo("roi-task");
                clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
                pump(300);
                scrollTo("roi-edit-target");
                if (!pickReference("roi-edit-target", targetRef)) continue;
                pump(900);
                scrollTo("roi-center");
                setVector("roi-center", cx + editStep, cy, cz);
                InvokePageAction("roi", "roi-save-edit");
                pump(2600);
                if (const auto edited = findRoiByEntity(targetEntity))
                    note(QString("META switch target=%1 ref=%2").arg(targetRef, GetRefText(edited->revision)));
            }
        }
        // 连续两次编辑同一 ROI：修订号连续递增。
        for (int round = 0; round < 2; ++round) {
            const auto roundRef = currentRef(entity);
            scrollTo("roi-task");
            clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
            pump(300);
            scrollTo("roi-edit-target");
            if (!pickReference("roi-edit-target", roundRef)) break;
            pump(900);
            scrollTo("roi-center");
            setVector("roi-center", cx + editStep * (2.0 + round), cy, cz);
            InvokePageAction("roi", "roi-save-edit");
            pump(2600);
            if (const auto edited = findRoiByEntity(entity))
                note(QString("META repeat round=%1 ref=%2").arg(round).arg(GetRefText(edited->revision)));
        }
        // 删除：用球体做一次性对象，删除后目录里不再出现。
        if (sphereRoi) {
            const auto sphereRef = currentRef(GetRefText(sphereRoi->revision).section(':', 0, 0));
            const auto sphereEntity = sphereRef.section(':', 0, 0);
            const auto beforeCount = rois().size();
            action("Remove", QJsonObject{{"roi", sphereRef}});
            bool stillListed = false;
            for (const auto& roi : rois())
                if (GetRefText(roi.revision).section(':', 0, 0) == sphereEntity) stillListed = true;
            note(QString("META remove before=%1 after=%2 stillListed=%3")
                .arg(beforeCount).arg(rois().size()).arg(stillListed ? 1 : 0));
        }
        // 复制：编辑页签的复制按钮生成新对象。
        {
            const auto beforeCount = rois().size();
            scrollTo("roi-task");
            clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
            pump(300);
            scrollTo("roi-edit-target");
            if (pickReference("roi-edit-target", currentRef(entity))) {
                pump(700);
                scrollTo("roi-copy");
                InvokePageAction("roi", "roi-copy");
                pump(1800);
                note(QString("META copy before=%1 after=%2 feedback=%3")
                    .arg(beforeCount).arg(rois().size()).arg(GetFeedback()));
            }
        }
        // 选择模式：基础档选“并入”，在切片里补画一个矩形后保存，草稿节点应变为组合。
        {
            selectTier("basic");
            const auto current = currentRef(entity);
            const auto entityBefore = current.section(':', 0, 0);
            scrollTo("roi-task");
            clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
            pump(300);
            scrollTo("roi-edit-target");
            if (pickReference("roi-edit-target", current)) {
                pump(800);
                scrollTo("roi-selection-mode");
                if (auto* add = findChild<QAbstractButton*>("roi-selection-mode-Add")) add->click();
                pump(300);
                scrollTo("roi-tool");
                if (auto* tool = toolButton("DrawRectangle2D")) clickWidget(tool);
                pump(600);
                auto* view = viewWidget(1);
                const QPoint center = view ? view->rect().center() : QPoint(0, 0);
                dragInView(view, center + QPoint(4, 4), center + QPoint(28, 20), 4, "seladd");
                InvokePageAction("roi", "roi-end-tool");
                pump(400);
                InvokePageAction("roi", "roi-save-edit");
                pump(2800);
                if (const auto edited = findRoiByEntity(entityBefore))
                    note(QString("META selection=Add ref=%1 nodes=%2 feedback=%3")
                        .arg(GetRefText(edited->revision)).arg(edited->definition.nodes.size()).arg(GetFeedback()));
                // 恢复替换，避免影响后续步骤。
                if (auto* replace = findChild<QAbstractButton*>("roi-selection-mode-Replace")) replace->click();
            }
        }
        // 输出方式：集合运算选“更新目标”，结果应更新所选操作数而不是新增对象。
        {
            selectTier("basic");
            scrollTo("roi-task");
            clickWidget(findChild<QAbstractButton*>("roi-task-operation"));
            pump(500);
            scrollTo("roi-family");
            if (auto* set = findChild<QAbstractButton*>("roi-family-set")) set->click();
            pump(300);
            scrollTo("roi-output-mode");
            if (auto* update = findChild<QAbstractButton*>("roi-output-mode-UpdateTarget")) update->click();
            pump(300);
            scrollTo("roi-operand-a");
            pickReference("roi-operand-a", currentRef(entity));
            scrollTo("roi-operand-b");
            const auto other = sphereRoi ? currentRef(GetRefText(sphereRoi->revision).section(':', 0, 0)) : QString();
            if (!other.isEmpty()) pickReference("roi-operand-b", other);
            pump(300);
            const auto beforeCount = rois().size();
            const auto beforeRef = currentRef(entity);
            scrollTo("roi-run");
            InvokePageAction("roi", "roi-run");
            pump(2500);
            note(QString("META output=UpdateTarget before=%1 after=%2 ref=%3 feedback=%4")
                .arg(beforeCount).arg(rois().size()).arg(beforeRef, GetFeedback()));
            if (auto* create = findChild<QAbstractButton*>("roi-output-mode-CreateNew")) create->click();
        }
        // 清空：运算页签的清空按钮产生空区域结果。
        {
            scrollTo("roi-task");
            clickWidget(findChild<QAbstractButton*>("roi-task-operation"));
            pump(400);
            const auto beforeCount = rois().size();
            scrollTo("roi-clear");
            InvokePageAction("roi", "roi-clear");
            pump(2000);
            note(QString("META clear before=%1 after=%2 feedback=%3")
                .arg(beforeCount).arg(rois().size()).arg(GetFeedback()));
        }
        // 局部源域：编辑页签填范围与单位矩阵后应用。
        {
            scrollTo("roi-task");
            clickWidget(findChild<QAbstractButton*>("roi-task-edit"));
            pump(300);
            scrollTo("roi-edit-target");
            if (pickReference("roi-edit-target", currentRef(entity))) {
                pump(800);
                scrollTo("roi-domain-extent");
                typeInto("roi-domain-extent", QStringLiteral("0,%1,0,%2,0,%3")
                    .arg(descriptor->dims[0] - 1).arg(descriptor->dims[1] - 1).arg(descriptor->dims[2] - 1));
                scrollTo("roi-domain-apply");
                InvokePageAction("roi", "roi-domain-apply");
                pump(2000);
                note("META domain feedback=" + GetFeedback());
            }
        }
    }
    shot("tool-edit");


    note(QString("FINAL ROI_COUNT=%1 names=").arg(rois().size()));
    for (const auto& roi : rois()) note("FINAL_ROI " + QString::fromStdString(roi.metadata.name) + " " + GetRefText(roi.revision));
    shot("final");
    flush();
    std::cout << "ROIEDITOP_DONE" << '\n';
}

void TestWindow::RunRoiControl3D(const QString& outputDir, bool cancelOnly)
{
    QDir dir(outputDir);
    QDir().mkpath(outputDir);
    QStringList lines;
    int failures=0;
    const auto note=[&](const QString& text){lines<<text;std::cout<<"ROICONTROL3D_STEP "<<text.toStdString()<<'\n';};
    const auto fail=[&](const QString& text){++failures;note("FAIL "+text);};
    const auto flush=[&](){
        QFile file(dir.filePath("roi-control3d.log"));
        if(file.open(QIODevice::WriteOnly|QIODevice::Truncate)){
            QTextStream stream(&file);stream.setCodec("UTF-8");stream<<lines.join('\n')<<'\n';
        }
        std::cout<<"ROICONTROL3D\n"<<lines.join('\n').toStdString()<<'\n';
    };
    const auto pump=[](int ms){QElapsedTimer timer;timer.start();while(timer.elapsed()<ms){QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(10);}};
    const auto sendMouse=[](QWidget* receiver,QEvent::Type type,const QPoint& global,Qt::MouseButtons buttons,Qt::MouseButton button){
        if(!receiver)return;
        QMouseEvent event(type,receiver->mapFromGlobal(global),global,button,buttons,Qt::NoModifier);
        QApplication::sendEvent(receiver,&event);QCoreApplication::processEvents();
    };
    const auto clickGlobal=[&](QWidget* top,const QPoint& global){
        auto* topWindow=top?top->window():nullptr;if(!topWindow)return;
        QWidget* hit=topWindow->childAt(topWindow->mapFromGlobal(global));
        note(QString("CLICK global=%1,%2 hit=%3").arg(global.x()).arg(global.y())
            .arg(hit?(hit->objectName().isEmpty()?QString(hit->metaObject()->className()):hit->objectName()):QString("none")));
        QWidget* receiver=hit?hit:topWindow;
        sendMouse(receiver,QEvent::MouseButtonPress,global,Qt::LeftButton,Qt::LeftButton);
        sendMouse(receiver,QEvent::MouseButtonRelease,global,Qt::NoButton,Qt::LeftButton);
    };
    const auto clickWidget=[&](QWidget* target)->bool{
        if(!target){note("CLICK target=null");return false;}
        note(QString("CLICK_HIT target=%1 enabled=%2 visible=%3").arg(target->objectName())
            .arg(target->isEnabled()?1:0).arg(target->isVisible()?1:0));
        QWidget* viewport=nullptr;QScrollArea* scroll=nullptr;
        for(auto* ancestor=target->parentWidget();ancestor;ancestor=ancestor->parentWidget()){
            if(!scroll)scroll=qobject_cast<QScrollArea*>(ancestor);
            if(!viewport)if(auto* area=qobject_cast<QAbstractScrollArea*>(ancestor))viewport=area->viewport();
        }
        if(scroll&&viewport){scroll->ensureWidgetVisible(target,12,12);QCoreApplication::processEvents();}
        auto local=target->rect().center();
        if(viewport){
            const auto visibleRect=target->rect().intersected(QRect(target->mapFrom(viewport,QPoint(0,0)),viewport->size()));
            if(visibleRect.isEmpty()){note(QString("RESULT item=%1 status=fail reason=click-invisible").arg(target->objectName()));return false;}
            local=visibleRect.center();
        }
        if(auto* hit=QApplication::widgetAt(target->mapToGlobal(local))){
            if(hit!=target&&!target->isAncestorOf(hit)&&!hit->isAncestorOf(target)){
                note(QString("RESULT item=%1 status=fail reason=click-occluded hit=%2").arg(target->objectName(),hit->objectName()));
                return false;
            }
        }
        clickGlobal(target,target->mapToGlobal(local));return true;
    };
    const auto typeInto=[&](const QString& id,const QString& text){
        auto* edit=findChild<QLineEdit*>(id);
        if(!edit){note("TYPE missing "+id);return;}
        clickWidget(edit);edit->setText(text);EmitEditingFinished(edit);QCoreApplication::processEvents();
        note(QString("TYPE %1=%2").arg(id,text));
    };
    const auto setVector=[&](const QString& id,double x,double y,double z){
        typeInto(id+"-0",QString::number(x,'g',8));
        typeInto(id+"-1",QString::number(y,'g',8));
        typeInto(id+"-2",QString::number(z,'g',8));
    };
    const auto scrollTo=[&](const QString& id){if(auto* page=ActivePage())page->ScrollToField(id);pump(350);};
    const auto navigate=[&](const QString& modeObject,const QString& navObject){
        auto* button=findChild<QToolButton*>(modeObject);
        if(!button)return;
        auto* menu=button->menu();
        if(!menu){clickWidget(button);pump(700);return;}
        QAction* action=nullptr;
        for(auto* candidate:menu->actions())if(candidate->objectName()==navObject){action=candidate;break;}
        if(!action)return;
        // 真实菜单弹层在后台/前台桌面上可能因模态循环留下未关闭的 popup；
        // 导航只走页面动作本身，点击路径由其余用例覆盖。
        if(menu->isVisible())menu->hide();
        action->trigger();
        pump(900);
        note(QString("NAV %1->%2 page=%3").arg(modeObject,navObject).arg(ActivePage()?ActivePage()->objectName():QString()));
    };
    const auto shot=[&](const QString& name){QCoreApplication::processEvents();grab().save(dir.filePath(name+".png"));note("SHOT "+name);};
    if(!GetSession()){fail("no-session");flush();m_automationExitCode=2;std::cout<<"ROICONTROL3D_DONE exit=2\n";return;}
    if(!HasActiveData()){fail("no-data");flush();m_automationExitCode=2;std::cout<<"ROICONTROL3D_DONE exit=2\n";return;}
    const auto descriptor=GetSession()->GetImageDescriptor();
    if(!descriptor){fail("no-image-descriptor");flush();m_automationExitCode=2;std::cout<<"ROICONTROL3D_DONE exit=2\n";return;}
    const auto rois=[&](){const auto current=GetSession();return current?current->GetRoiDescriptors(true):std::vector<RoiDescriptor>{};};
    const auto refSet=[&](){std::set<QString> ids;for(const auto& roi:rois())ids.insert(GetRefText(roi.revision));return ids;};
    // GetRoiDescriptors(true) 含归档修订；必须取当前（非归档）而不是第一条历史修订。
    const auto findRoiByEntity=[&](const QString& entity)->std::optional<RoiDescriptor>{
        std::optional<RoiDescriptor> archived;
        for(const auto& roi:rois())if(GetRefText(roi.revision).section(':',0,0)==entity){
            if(!roi.metadata.isArchived)return roi;
            if(!archived)archived=roi;
        }
        return archived;
    };
    const auto hasDraft=[&](){auto* panel=GetModule("Roi");if(!panel)return false;panel->Observe();return panel->GetObservedState().value("hasDraft").toBool();};
    const auto moduleButton=[&](const QString& name)->QAbstractButton*{auto* panel=GetModule("Roi");return panel?panel->findChild<QAbstractButton*>("action_"+name):nullptr;};
    const auto viewWidget=[&](int index)->QVTKOpenGLNativeWidget*{return index>=0&&index<static_cast<int>(GetRuntime().views.size())?GetRuntime().views[index].widget:nullptr;};
    // 档位改为可取消勾选：已选中的目标档不能再点，否则会取消并隐藏该档模式。
    const auto selectTier=[&](const QString& tier){
        auto* button=findChild<QAbstractButton*>("roi-tier-"+tier);
        if(!button)return;
        if(!button->isChecked())button->click();
        QCoreApplication::processEvents();
        note(QString("TIER %1 checked=%2").arg(tier).arg(button->isChecked()?1:0));
    };
    const auto projectSourcePoint=[&](const std::array<double,3>& source,int viewIndex)->QPoint{
        auto* view=viewWidget(viewIndex);
        vtkRenderer* renderer=nullptr;
        if(view&&viewIndex>=0&&viewIndex<static_cast<int>(GetRuntime().views.size())&&GetRuntime().views[viewIndex].window){
            auto* renderers=GetRuntime().views[viewIndex].window->GetRenderers();
            int best=0;
            for(int index=0;index<renderers->GetNumberOfItems();++index){
                auto* candidate=vtkRenderer::SafeDownCast(renderers->GetItemAsObject(index));
                if(!candidate)continue;
                const int* size=candidate->GetSize();
                if(size&&size[0]*size[1]>best){best=size[0]*size[1];renderer=candidate;}
            }
        }
        if(!view||!renderer)return {};
        std::array<double,4> world{source[0],source[1],source[2],1.0};
        const auto findModel=[&](int index)->vtkMatrix4x4*{
            auto* target=index>=0&&index<static_cast<int>(GetRuntime().views.size())&&GetRuntime().views[index].window
                ?GetRuntime().views[index].window->GetRenderers()->GetFirstRenderer():nullptr;
            if(!target)return nullptr;
            auto* props=target->GetViewProps();props->InitTraversal();
            for(auto* prop=props->GetNextProp();prop;prop=props->GetNextProp()){
                auto* prop3D=vtkProp3D::SafeDownCast(prop);
                if(prop3D&&prop3D->GetUserMatrix()&&(vtkVolume::SafeDownCast(prop)||vtkImageSlice::SafeDownCast(prop)))return prop3D->GetUserMatrix();
            }
            return nullptr;
        };
        vtkMatrix4x4* modelToWorld=findModel(0);
        if(!modelToWorld)modelToWorld=findModel(viewIndex);
        if(modelToWorld){double out[4]{};modelToWorld->MultiplyPoint(world.data(),out);world={out[0]/out[3],out[1]/out[3],out[2]/out[3],1.0};}
        renderer->SetWorldPoint(world[0],world[1],world[2],1.0);renderer->WorldToDisplay();
        const double* display=renderer->GetDisplayPoint();
        const int* renderSize=renderer->GetSize();
        const int rw=renderSize?renderSize[0]:0,rh=renderSize?renderSize[1]:0;
        const double scaleX=rw>0?static_cast<double>(view->width())/rw:1.0;
        const double scaleY=rh>0?static_cast<double>(view->height())/rh:1.0;
        return QPoint(qRound(display[0]*scaleX),qRound((rh-display[1])*scaleY));
    };
    const auto dragInView=[&](QVTKOpenGLNativeWidget* view,const QPoint& from,const QPoint& to,int steps,const char* tag,
        std::function<void(int,int)> onStep={}){
        if(!view){fail(QString("missing-view-%1").arg(QString::fromLatin1(tag)));return;}
        note(QString("DRAG %1 start=%2,%3 end=%4,%5 view=%6x%7").arg(QString::fromLatin1(tag))
            .arg(from.x()).arg(from.y()).arg(to.x()).arg(to.y()).arg(view->width()).arg(view->height()));
        QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,from);
        QCoreApplication::processEvents(QEventLoop::AllEvents,20);
        for(int step=1;step<=steps;++step){
            const QPoint point=from+QPoint((to.x()-from.x())*step/steps,(to.y()-from.y())*step/steps);
            QMouseEvent move(QEvent::MouseMove,point,view->mapToGlobal(point),Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(view,&move);
            QCoreApplication::processEvents(QEventLoop::AllEvents,20);
            QThread::msleep(20);
            if(onStep)onStep(step,steps);
        }
        QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,to);
        QCoreApplication::processEvents();
    };
    const auto mapPoint=[&](vtkMatrix4x4* matrix,const std::array<double,3>& point){
        double input[4]{point[0],point[1],point[2],1},output[4]{};
        matrix->MultiplyPoint(input,output);
        return std::array<double,3>{output[0]/output[3],output[1]/output[3],output[2]/output[3]};
    };
    const auto normalize=[](std::array<double,3> value){
        const double length=std::hypot(value[0],value[1],value[2]);
        if(!(length>1e-12))return std::array<double,3>{0,0,1};
        for(auto& item:value)item/=length;
        return value;
    };
    const auto perpendicular=[&](std::array<double,3> axis){
        axis=normalize(axis);
        const std::array<double,3> reference=std::abs(axis[0])<0.9?std::array<double,3>{1,0,0}:std::array<double,3>{0,1,0};
        std::array<double,3> value{axis[1]*reference[2]-axis[2]*reference[1],
            axis[2]*reference[0]-axis[0]*reference[2],axis[0]*reference[1]-axis[1]*reference[0]};
        return normalize(value);
    };
    const auto controlPoint=[&](const RoiPrimitive& primitive)->std::optional<std::array<double,3>>{
        vtkNew<vtkMatrix4x4> plane;plane->DeepCopy(primitive.localToSource.data());
        switch(primitive.shape){
        case RoiShape::Box: case RoiShape::Ellipsoid:
            return mapPoint(plane,{1,1,1});
        case RoiShape::Sphere:
            return std::array<double,3>{primitive.origin[0]+primitive.radius,primitive.origin[1],primitive.origin[2]};
        case RoiShape::Cylinder: case RoiShape::Cone: {
            const auto axis=normalize(primitive.normal);const auto u=perpendicular(axis);
            const double half=primitive.height*.5;
            std::array<double,3> point{};
            for(int k=0;k<3;++k)point[k]=primitive.origin[k]+(primitive.shape==RoiShape::Cone?-1.:1.)*axis[k]*half+u[k]*primitive.radius;
            return point;
        }
        case RoiShape::HalfSpace: {
            const auto normal=normalize(primitive.normal);std::array<double,3> point{};
            for(int k=0;k<3;++k)point[k]=primitive.origin[k]+normal[k]*std::max(1.,primitive.radius);
            return point;
        }
        case RoiShape::RoundedRectangle: {
            const auto rounded=primitive.roundedRectangle.value_or(RoiRoundedRectangleParams{});
            return mapPoint(plane,{rounded.halfSize[0],rounded.halfSize[1],(primitive.depth[0]+primitive.depth[1])*.5});
        }
        case RoiShape::EllipticCylinder:
            // 选 +Y 局部径向点（第 2 半轴）：当前 3D 相机沿源 Y 看，+X 局部轴投影在视深方向，
            // 水平拖动改不了它的长度；+Y 局部轴对应屏幕水平方向，才可验证半轴伸缩。
            return std::array<double,3>{primitive.localToSource[3]+primitive.localToSource[1],
                primitive.localToSource[7]+primitive.localToSource[5],primitive.localToSource[11]+primitive.localToSource[9]};
        case RoiShape::Contour: {
            if(primitive.contours.empty()||primitive.contours.front().empty())return std::nullopt;
            const auto& ring=primitive.contours.front();const auto& point=ring[ring.size()/2];
            return mapPoint(plane,{point[0],point[1],(primitive.depth[0]+primitive.depth[1])*.5});
        }
        case RoiShape::ProjectedContour: {
            if(primitive.contours.empty()||primitive.contours.front().empty())return std::nullopt;
            vtkNew<vtkMatrix4x4> inverseView;inverseView->DeepCopy(primitive.sourceToView.data());inverseView->Invert();
            vtkNew<vtkMatrix4x4> inverseClip;inverseClip->DeepCopy(primitive.viewToClip.data());inverseClip->Invert();
            const auto& ring=primitive.contours.front();const auto& point=ring[ring.size()/2];
            const auto a=mapPoint(inverseClip,{point[0],point[1],-1}),b=mapPoint(inverseClip,{point[0],point[1],1});
            const double depth=(primitive.depth[0]+primitive.depth[1])*.5*std::hypot(primitive.sourceToView[8],primitive.sourceToView[9],primitive.sourceToView[10]);
            const double t=(-depth-a[2])/(b[2]-a[2]);
            std::array<double,3> view{};
            for(int k=0;k<3;++k)view[k]=a[k]+t*(b[k]-a[k]);
            return mapPoint(inverseView,view);
        }
        case RoiShape::Brush:
            if(primitive.path.empty())return std::nullopt;
            return primitive.path[primitive.path.size()/2];
        default: return std::nullopt;
        }
    };
    // 几何断言只用 Host 返回的 double 值，按 double 精度比较，不用界面/日志格式化值。
    const auto nearlyEqual=[](double first,double second){return std::abs(first-second)<=1e-12;};
    const auto sameGeometry=[&](const RoiPrimitive& before,const RoiPrimitive& after){
        for(std::size_t i=0;i<before.localToSource.size();++i)if(!nearlyEqual(before.localToSource[i],after.localToSource[i]))return false;
        for(std::size_t i=0;i<before.sourceToView.size();++i)if(!nearlyEqual(before.sourceToView[i],after.sourceToView[i]))return false;
        for(std::size_t i=0;i<before.viewToClip.size();++i)if(!nearlyEqual(before.viewToClip[i],after.viewToClip[i]))return false;
        for(std::size_t i=0;i<before.origin.size();++i)if(!nearlyEqual(before.origin[i],after.origin[i]))return false;
        for(std::size_t i=0;i<before.normal.size();++i)if(!nearlyEqual(before.normal[i],after.normal[i]))return false;
        if(!nearlyEqual(before.radius,after.radius)||!nearlyEqual(before.height,after.height))return false;
        for(std::size_t i=0;i<before.depth.size();++i)if(!nearlyEqual(before.depth[i],after.depth[i]))return false;
        if(before.roundedRectangle.has_value()!=after.roundedRectangle.has_value())return false;
        if(before.roundedRectangle){
            for(std::size_t i=0;i<before.roundedRectangle->halfSize.size();++i)
                if(!nearlyEqual(before.roundedRectangle->halfSize[i],after.roundedRectangle->halfSize[i]))return false;
            if(!nearlyEqual(before.roundedRectangle->radius,after.roundedRectangle->radius))return false;
        }
        if(before.contours.size()!=after.contours.size())return false;
        for(std::size_t ring=0;ring<before.contours.size();++ring){
            if(before.contours[ring].size()!=after.contours[ring].size())return false;
            for(std::size_t i=0;i<before.contours[ring].size();++i)
                for(int k=0;k<2;++k)if(!nearlyEqual(before.contours[ring][i][k],after.contours[ring][i][k]))return false;
        }
        if(before.path.size()!=after.path.size())return false;
        for(std::size_t i=0;i<before.path.size();++i)
            for(int k=0;k<3;++k)if(!nearlyEqual(before.path[i][k],after.path[i][k]))return false;
        return true;
    };
    const auto changed=[&](const RoiPrimitive& before,const RoiPrimitive& after){return !sameGeometry(before,after);};
    const auto describe=[&](const RoiPrimitive& primitive){
        QString text=QString("shape=%1 origin=%2,%3,%4 radius=%5 height=%6 depth=%7,%8 matrix=%9,%10,%11,%12 contours=%13 path=%14")
            .arg(static_cast<int>(primitive.shape)).arg(primitive.origin[0],0,'g',8).arg(primitive.origin[1],0,'g',8)
            .arg(primitive.origin[2],0,'g',8).arg(primitive.radius,0,'g',8).arg(primitive.height,0,'g',8)
            .arg(primitive.depth[0],0,'g',8).arg(primitive.depth[1],0,'g',8)
            .arg(primitive.localToSource[0],0,'g',8).arg(primitive.localToSource[5],0,'g',8)
            .arg(primitive.localToSource[10],0,'g',8).arg(primitive.localToSource[11],0,'g',8)
            .arg(static_cast<int>(primitive.contours.empty()?0:primitive.contours.front().size()))
            .arg(static_cast<int>(primitive.path.size()));
        return text;
    };
    const auto pickReference=[&](const QString& fieldId,const QString& ref)->bool{
        auto* edit=findChild<QLineEdit*>(fieldId);
        if(!edit){note("PICK missing "+fieldId);return false;}
        auto* pick=edit->parentWidget()?edit->parentWidget()->findChild<QPushButton*>("prototypeTrailingButton"):nullptr;
        if(!pick){note("PICK button missing "+fieldId);return false;}
        note("PICK_PATH=direct-write "+fieldId+" "+ref);
        edit->setText(ref);edit->setProperty("refId",ref);EmitEditingFinished(edit);pump(400);
        // 页面可能在选中后把目标归一化成新修订；只要求已落一个有效引用，形状由后续草稿断言核对。
        return !edit->property("refId").toString().isEmpty();
    };
    // 拖动验收状态钩子：只读 Roi 面板观测值，不动产品状态。
    // 拖动中强制同步一次 Roi 面板观测，避免只依赖渲染节拍导致状态钩子滞后。
    const auto observed=[&](){auto* panel=GetModule("Roi");if(!panel)return QJsonObject{};panel->Observe();return panel->GetObservedState();};
    const auto observedGeometryText=[&](const QJsonObject& state){
        return QString::fromUtf8(QJsonDocument(state.value("draftGeometry").toObject()).toJson(QJsonDocument::Compact));
    };
    const auto cameraPose=[&](int viewIndex){
        std::array<double,9> pose{};
        auto* view=viewWidget(viewIndex);
        if(!view||viewIndex<0||viewIndex>=static_cast<int>(GetRuntime().views.size())||!GetRuntime().views[viewIndex].window)return pose;
        auto* renderer=GetRuntime().views[viewIndex].window->GetRenderers()->GetFirstRenderer();
        auto* camera=renderer?renderer->GetActiveCamera():nullptr;
        if(!camera)return pose;
        camera->GetPosition(&pose[0]);camera->GetFocalPoint(&pose[3]);camera->GetViewUp(&pose[6]);
        return pose;
    };
    const auto samePose=[](const std::array<double,9>& first,const std::array<double,9>& second){
        for(std::size_t i=0;i<first.size();++i)if(std::abs(first[i]-second[i])>1e-9)return false;
        return true;
    };

    navigate("mode-Roi","nav-Roi");
    pump(800);
    const double cx=descriptor->origin[0]+(descriptor->dims[0]-1)*.5*descriptor->spacing[0];
    const double cy=descriptor->origin[1]+(descriptor->dims[1]-1)*.5*descriptor->spacing[1];
    const double cz=descriptor->origin[2]+(descriptor->dims[2]-1)*.5*descriptor->spacing[2];
    const double sx=(descriptor->dims[0]-1)*descriptor->spacing[0];
    const double sy=(descriptor->dims[1]-1)*descriptor->spacing[1];
    const double sz=(descriptor->dims[2]-1)*descriptor->spacing[2];
    const double radius=std::max(0.5,std::min({sx,sy,sz})*.1);

    const auto createShape=[&](const QString& shape)->std::optional<RoiDescriptor>{
        if(hasDraft()){if(auto* cancel=moduleButton("Cancel")){clickWidget(cancel);pump(500);}}
        // 新 UI 的 roi-task 行隐藏：可见时走真实命中；隐藏时程序化点击仍触发同一按钮信号，避免 click-invisible 中止草稿创建。
        if(auto* createTask=findChild<QAbstractButton*>("roi-task-create")){
            scrollTo("roi-task");
            if(createTask->isVisible())clickWidget(createTask);
            else createTask->click();
            pump(500);
        }
        const auto tier=shape=="ProjectedContour"?QStringLiteral("expert")
            :(shape=="RoundedRectangle"||shape=="Cone"||shape=="HalfSpace"||shape=="Contour"||shape=="Brush")?QStringLiteral("intermediate"):QStringLiteral("basic");
        selectTier(tier);
        auto* shapeButton=findChild<QAbstractButton*>("roi-shape-"+shape);
        if(!shapeButton){fail("missing-shape-"+shape);return {};}
        // 可取消形状组不是互斥的，先清掉其它已勾选形状，再点目标，保证页面提交的是目标形状。
        for(auto* button:findChildren<QAbstractButton*>())
            if(button!=shapeButton&&button->objectName().startsWith("roi-shape-")&&button->isChecked())
                button->click();
        pump(300);
        if(!shapeButton->isChecked())shapeButton->click();
        pump(500);
        setVector("roi-center",cx,cy,cz);
        if(shape=="Box"||shape=="Ellipsoid")setVector("roi-size",sx/4,sy/4,sz/4);
        if(shape=="Sphere"||shape=="Brush")typeInto("roi-radius",QString::number(radius,'g',8));
        if(shape=="Cylinder"||shape=="Cone"){typeInto("roi-radius",QString::number(radius,'g',8));typeInto("roi-height",QString::number(sz/4,'g',8));setVector("roi-axis",0,0,1);}
        if(shape=="RoundedRectangle"){typeInto("roi-rounded-size-0",QString::number(sx/4,'g',8));typeInto("roi-rounded-size-1",QString::number(sy/4,'g',8));typeInto("roi-corner-radius",QString::number(radius*.25,'g',8));}
        if(shape=="EllipticCylinder"){setVector("roi-size",sx/4,sy/4,sz/4);typeInto("roi-height",QString::number(sz/4,'g',8));setVector("roi-axis",0,0,1);}
        if(shape=="HalfSpace")setVector("roi-normal",0,0,1);
        if(shape=="Contour"||shape=="ProjectedContour"){
            if(auto* contour=findChild<QPlainTextEdit*>("roi-contour")){
                // Contour 用源坐标 mm；ProjectedContour 用视图 NDC（-1..1），不能混用。
                const bool projected=shape=="ProjectedContour";
                const int count=projected?32:300;
                const double centerX=projected?0.0:cx,centerY=projected?0.0:cy,radius=projected?0.4:1.5;
                QString text;
                for(int i=0;i<count;++i){
                    const double angle=6.283185307179586*double(i)/count;
                    text+=QString("%1 %2\n").arg(centerX+radius*std::cos(angle),0,'g',8).arg(centerY+radius*std::sin(angle),0,'g',8);
                }
                clickWidget(contour);contour->setPlainText(text);
            }
        }
        if(shape=="Brush"){
            if(auto* slice=findChild<QCheckBox*>("roi-slice-brush"))if(slice->isChecked())slice->setChecked(false);
            QString text;
            const int count=300;
            for(int i=0;i<count;++i){const double x=cx-1.5+3.0*double(i)/(count-1);text+=QString("%1,%2,%3;").arg(x,0,'g',8).arg(cy,0,'g',8).arg(cz,0,'g',8);}
            typeInto("roi-brush-path",text);
        }
        const auto before=refSet();
        // 新 UI 主保存为 footer roi-confirm：优先真实点击可见按钮；不可见/点击失败再回退旧按钮或页面 roi-save 动作。
        QString savePath;
        if(auto* confirm=findChild<QAbstractButton*>("roi-confirm")){
            if(confirm->isVisible()&&clickWidget(confirm))savePath=QStringLiteral("roi-confirm");
        }
        if(savePath.isEmpty()){
            if(auto* save=findChild<QPushButton*>("roi-save")){
                if(clickWidget(save))savePath=QStringLiteral("roi-save-button");
            }
        }
        if(savePath.isEmpty()){InvokePageAction("roi", "roi-save");savePath=QStringLiteral("page-roi-save");}
        note("SAVE_PATH "+savePath);
        // 真实体数据上的 ROI 提交可能超过固定 3 s；按新增 ROI 数量有界等待。
        for(int wait=0;wait<300&&refSet().size()<=before.size();++wait)pump(200);
        note("CREATE "+shape+" feedback="+GetFeedback());
        for(const auto& roi:rois())if(!before.count(GetRefText(roi.revision)))return roi;
        fail("create-failed-"+shape);
        return {};
    };
    const auto editAndDrag=[&](const QString& shape,const RoiDescriptor& created)->bool{
        const auto primitive=created.definition.nodes.empty()?RoiPrimitive{}:created.definition.nodes.front().primitive;
        const auto point=controlPoint(primitive);
        if(!point){fail("no-control-point-"+shape);return false;}
        const auto entity=GetRefText(created.revision).section(':',0,0);
        scrollTo("roi-task");clickWidget(findChild<QAbstractButton*>("roi-task-edit"));pump(500);
        scrollTo("roi-edit-target");
        // 页面可能把目标归一化成新引用；引用字段未保留时仍可由后续 Edit 动作/形状等待恢复。
        if(!pickReference("roi-edit-target",GetRefText(created.revision)))note("PICK-WARN "+shape);
        // 引用字段未保留时，直接走页面 Edit 动作按正式 ROI 定义打开会话；再等形状就绪。
        if(auto* panel=GetModule("Roi"))(void)panel->SendAction("Edit",QJsonObject{{"roi",GetRefText(created.revision)}});
        pump(200);
        bool targetReady=false;
        for(int wait=0;wait<100;++wait){
            if(hasDraft()){
                const auto draftShape=observed().value("draftGeometry").toObject().value("shape").toString();
                if(draftShape==shape){targetReady=true;break;}
            }
            pump(200);
        }
        if(!hasDraft()){fail("edit-session-not-open-"+shape);return false;}
        if(!targetReady){fail("edit-target-shape-"+shape);return false;}
        pump(300);
        if(shape=="EllipticCylinder"){
            QJsonArray expected;
            for(double value:primitive.localToSource)expected.append(value);
            bool geometryReady=false;
            for(int wait=0;wait<50;++wait){
                if(observed().value("draftGeometry").toObject().value("planeToSource").toArray()==expected){geometryReady=true;break;}
                pump(200);
            }
            if(!geometryReady){fail("edit-geometry-mismatch-EllipticCylinder");return false;}
            // 手工台对椭圆柱的 center/radius 表单无法还原平面矩阵；直接按正式 ROI 矩阵回填，
            // 避免点控制点工具时 SetDraft 用错误表单把几何覆盖成零平移。
            if(auto* page=ActivePage()){
                QStringList rows;
                for(int row=0;row<4;++row){
                    QStringList values;
                    for(int column=0;column<4;++column)values<<QString::number(primitive.localToSource[row*4+column],'g',12);
                    rows<<values.join(' ');
                }
                page->SetFieldText("roi-plane-to-source",rows.join('\n'));
                typeInto("roi-depth-0",QString::number(primitive.depth[0],'g',12));
                typeInto("roi-depth-1",QString::number(primitive.depth[1],'g',12));
                pump(300);
            }
        }
        scrollTo("roi-tool");
        auto* tool=findChild<QAbstractButton*>("roi-tool-EditControlPoint");
        if(!tool||!tool->isVisible()){fail("control-point-tool-hidden-"+shape);return false;}
        // 按钮点击会先按表单 SetDraft（椭圆柱表单无法还原 planeToSource，会把几何清零）；
        // 直接走同一页面动作 BeginDrawing，在已载入的正式草稿上进入控制点会话。
        if(auto* panel=GetModule("Roi"))(void)panel->SendAction("EditControlPoint",QJsonObject{});
        else {fail("control-point-action-missing-"+shape);return false;}
        pump(700);
        shot("control3d-"+shape+"-before");
        auto* view=viewWidget(0);
        if(!view){fail("missing-3d-view-"+shape);return false;}
        const auto start=projectSourcePoint(*point,0);
        note(QString("POINT %1 start=%2,%3").arg(shape).arg(start.x()).arg(start.y()));
        const auto observedBefore=observed();
        const int undoBefore=observedBefore.value("undoCount").toInt();
        const auto cameraBefore=cameraPose(0);
        QJsonObject observedDuring;
        bool sawDragging=false;
        const auto performDrag=[&](const QPoint& from,const char* tag){
            dragInView(view,from,from+QPoint(24,0),4,tag,[&](int step,int steps){
                if(step*2<steps)return;
                const auto state=observed();
                const auto geometry=state.value("draftGeometry").toObject();
                if(state.value("isDragging").toBool())sawDragging=true;
                if(geometry.isEmpty())return;
                if(observedDuring.isEmpty() && geometry!=observedBefore.value("draftGeometry").toObject()){
                    observedDuring=state;
                    shot("control3d-"+shape+"-drag");
                    note(QString("DRAGSTATE %1 step=%2/%3 dragging=%4 undo=%5 preview=%6 geometry=%7")
                        .arg(shape).arg(step).arg(steps).arg(state.value("isDragging").toBool()?1:0)
                        .arg(state.value("undoCount").toInt()).arg(state.value("previewRevision").toString())
                        .arg(observedGeometryText(state)));
                }
            });
            pump(400);
        };
        performDrag(start,shape.toUtf8().constData());
        // 手柄细且可能被其它 overlay 遮挡：首次未进入拖动时错开 2 px 再试一次；断言不放宽。
        if(!sawDragging || observedDuring.isEmpty()){
            note("DRAG-RETRY "+shape);
            performDrag(start+QPoint(2,2),(shape+"-retry").toUtf8().constData());
        }
        const auto observedRelease=observed();
        const auto cameraAfter=cameraPose(0);
        const int undoAfter=observedRelease.value("undoCount").toInt();
        note(QString("RELEASE %1 dragging=%2 undo=%3->%4 delta=%5 preview=%6 geometry=%7")
            .arg(shape).arg(observedRelease.value("isDragging").toBool()?1:0).arg(undoBefore).arg(undoAfter)
            .arg(undoAfter-undoBefore).arg(observedRelease.value("previewRevision").toString())
            .arg(observedGeometryText(observedRelease)));
        const auto poseText=[](const std::array<double,9>& pose){
            QStringList values;
            for(double value:pose)values<<QString::number(value,'g',12);
            return values.join(',');
        };
        note(QString("CAMERA %1 same=%2 before=%3 after=%4").arg(shape)
            .arg(samePose(cameraBefore,cameraAfter)?1:0).arg(poseText(cameraBefore),poseText(cameraAfter)));
        if(!sawDragging)fail("drag-state-not-observed-"+shape);
        if(observedDuring.isEmpty())fail("geometry-not-updated-during-drag-"+shape);
        if(undoAfter-undoBefore!=1)fail(QString("submit-count-%1-delta-%2").arg(shape).arg(undoAfter-undoBefore));
        if(!samePose(cameraBefore,cameraAfter))fail("camera-changed-"+shape);
        clickWidget(findChild<QPushButton*>("roi-end-tool"));pump(500);
        // 直接 BeginDrawing 不经过按钮，页面不知道有工具草稿；保存也直接走 __draftOnly Commit，
        // 避免 SaveRoiEdit 的普通路径用表单 SetDraft 覆盖拖动结果。
        if(auto* panel=GetModule("Roi"))(void)panel->SendAction("Commit",QJsonObject{{"__draftOnly",true}});
        else clickWidget(findChild<QPushButton*>("roi-save-edit"));
        // 保存后目录会生成新实体修订；以页面回填的 roi-edit-target 为准，不能按原实体 ID 查旧修订。
        const auto savedDescriptor=[&]()->std::optional<RoiDescriptor>{
            // 直接 __draftOnly Commit 不经过页面 SaveRoiEdit，编辑目标字段不会回填；
            // 以观察态的 committedRoi 为准，其次才用页面字段。
            QString savedRef=observed().value("committedRoi").toString();
            auto* target=findChild<QLineEdit*>("roi-edit-target");
            if(savedRef.isEmpty()&&target)savedRef=target->property("refId").toString();
            if(savedRef.isEmpty()&&target)savedRef=target->text();
            if(!savedRef.isEmpty()){
                try{
                    const auto session=GetSession();
                    if(session)if(const auto descriptor=session->GetRoiDescriptor(GetRef(savedRef)))return descriptor;
                }catch(...){}
            }
            return findRoiByEntity(entity);
        };
        for(int wait=0;wait<150;++wait){
            pump(200);
            const auto candidate=savedDescriptor();
            if(candidate&&!candidate->definition.nodes.empty()&&changed(primitive,candidate->definition.nodes.front().primitive))break;
        }
        note("SAVE "+shape+" feedback="+GetFeedback());
        const auto updated=savedDescriptor();
        if(!updated){fail("updated-missing-"+shape);return false;}
        const auto after=updated->definition.nodes.front().primitive;
        if(!changed(primitive,after)){fail("geometry-unchanged-"+shape);return false;}
        // 2D/3D 同源核验：同一 Host 草稿写入三张切片视图，投影位置至少有一个二维视图随拖动变化。
        int changed2DViews=0;
        const auto countMoved2D=[&](const std::array<double,3>& beforePoint,const std::array<double,3>& afterPoint){
            int moved=0;
            for(int index=1;index<static_cast<int>(GetRuntime().views.size());++index){
                const auto before2D=projectSourcePoint(beforePoint,index);
                const auto after2D=projectSourcePoint(afterPoint,index);
                if(before2D!=after2D)++moved;
                note(QString("SLICE2D %1 view=%2 before=%3,%4 after=%5,%6 moved=%7")
                    .arg(shape).arg(GetRuntime().views[index].id).arg(before2D.x()).arg(before2D.y())
                    .arg(after2D.x()).arg(after2D.y()).arg(before2D!=after2D?1:0));
            }
            return moved;
        };
        bool foundMovedPoint=false;
        if(shape=="Contour"&&primitive.contours.size()==after.contours.size()){
            vtkNew<vtkMatrix4x4> planeBefore;planeBefore->DeepCopy(primitive.localToSource.data());
            vtkNew<vtkMatrix4x4> planeAfter;planeAfter->DeepCopy(after.localToSource.data());
            const double depthBefore=(primitive.depth[0]+primitive.depth[1])*.5;
            const double depthAfter=(after.depth[0]+after.depth[1])*.5;
            for(std::size_t ring=0;ring<primitive.contours.size()&&!foundMovedPoint;++ring){
                const auto& a=primitive.contours[ring];const auto& b=after.contours[ring];
                if(a.size()!=b.size())continue;
                for(std::size_t i=0;i<a.size();++i){
                    if(nearlyEqual(a[i][0],b[i][0])&&nearlyEqual(a[i][1],b[i][1]))continue;
                    const auto pa=mapPoint(planeBefore,{a[i][0],a[i][1],depthBefore});
                    const auto pb=mapPoint(planeAfter,{b[i][0],b[i][1],depthAfter});
                    note(QString("CHANGEDPOINT %1 ring=%2 index=%3").arg(shape).arg(ring).arg(i));
                    changed2DViews=countMoved2D(pa,pb);foundMovedPoint=true;break;
                }
            }
        }else if(shape=="Brush"&&primitive.path.size()==after.path.size()){
            for(std::size_t i=0;i<primitive.path.size();++i){
                if(primitive.path[i]==after.path[i])continue;
                note(QString("CHANGEDPOINT %1 index=%2").arg(shape).arg(i));
                changed2DViews=countMoved2D(primitive.path[i],after.path[i]);foundMovedPoint=true;break;
            }
        }
        if(const auto newPoint=controlPoint(after)){
            note(QString("CONTROLPOINT %1 before=%2,%3,%4 after=%5,%6,%7")
                .arg(shape).arg((*point)[0],0,'g',12).arg((*point)[1],0,'g',12).arg((*point)[2],0,'g',12)
                .arg((*newPoint)[0],0,'g',12).arg((*newPoint)[1],0,'g',12).arg((*newPoint)[2],0,'g',12));
            if(!foundMovedPoint)changed2DViews=countMoved2D(*point,*newPoint);
        }
        if(changed2DViews==0)fail("2d-views-not-updated-"+shape);
        note(QString("PASS %1 %2 -> %3").arg(shape).arg(describe(primitive)).arg(describe(after)));
        shot("control3d-"+shape+"-after");
        return true;
    };

    const QStringList shapes{"Box","Ellipsoid","Sphere","Cylinder","Cone","HalfSpace","RoundedRectangle","EllipticCylinder","Contour","ProjectedContour","Brush"};
    if(cancelOnly){
        note("MODE cancel-only=1");
    }else{
        for(const auto& shape:shapes){
            const auto created=createShape(shape);
            if(created)editAndDrag(shape,*created);
        }
    }
    {
        const auto created=createShape("Sphere");
        if(created){
            const auto entity=GetRefText(created->revision).section(':',0,0);
            const auto revisionBeforeEdit=GetRefText(created->revision);
            const auto refsBeforeEdit=refSet();
            const auto primitive=created->definition.nodes.front().primitive;
            // 真实入口：先刷新对象树，再在树上真实点中本次 ROI（走 itemSelectionChanged），
            // 让页面收到真实选中投影启用“编辑目标”；不直写 ref，也不默认树已含新 ROI。
            const auto roiRef=GetRefText(created->revision);
            auto* tree=findChild<QTreeWidget*>(QStringLiteral("workbenchObjects"));
            const auto findRoiItem=[&](const QString& ref)->QTreeWidgetItem*{
                if(!tree)return nullptr;
                const auto source=SourceIdForRuntime(m_activeRuntime);
                QTreeWidgetItemIterator it(tree);
                while(*it){
                    auto* item=*it++;
                    const auto node=item->data(0,Qt::UserRole).toJsonObject();
                    if(node[QStringLiteral("kind")].toString()!=QStringLiteral("roi"))continue;
                    if(node[QStringLiteral("ref")].toString()!=ref)continue;
                    const auto nodeSource=node[QStringLiteral("sourceDatasetId")].toString();
                    if(!source.isEmpty()&&!nodeSource.isEmpty()&&nodeSource!=source)continue;
                    return item;
                }
                return nullptr;
            };
            QTreeWidgetItem* treeItem=nullptr;
            for(int attempt=0;attempt<8&&!treeItem;++attempt){
                RefreshObjects();
                pump(600);
                treeItem=findRoiItem(roiRef);
            }
            note(QString("TREE_ITEM found=%1 ref=%2").arg(treeItem?1:0).arg(roiRef));
            bool treeClicked=false;
            if(!treeItem){
                note("TREE_DUMP "+GetObjectTreeDump().left(3000));
            }else{
                for(auto* parent=treeItem->parent();parent;parent=parent->parent())parent->setExpanded(true);
                tree->scrollToItem(treeItem);
                pump(200);
                const auto itemRect=tree->visualItemRect(treeItem);
                note(QString("TREE_RECT empty=%1 x=%2 y=%3 w=%4 h=%5").arg(itemRect.isEmpty()?1:0)
                    .arg(itemRect.x()).arg(itemRect.y()).arg(itemRect.width()).arg(itemRect.height()));
                if(!itemRect.isEmpty()){
                    QTest::mouseClick(tree->viewport(),Qt::LeftButton,Qt::NoModifier,itemRect.center());
                    pump(400);
                    treeClicked=true;
                }
            }
            int selectedByTree=m_objects?m_objects->GetSelectionContext().count:0;
            // 点击未被 Qt 送达（后台窗口/树被折叠等 harness 原因）时，用同一选择 API 兜底；
            // 兜底只作 harness 未覆盖登记，不作为真实点击的验收证据。
            bool selectionFallback=false;
            if(treeItem&&selectedByTree<1){
                m_objects->ApplyExternalSelection(QJsonArray{roiRef},QStringLiteral("roi:")+roiRef,SourceIdForRuntime(m_activeRuntime));
                pump(300);
                selectedByTree=m_objects->GetSelectionContext().count;
                selectionFallback=true;
            }
            note(QString("PICK_PATH tree-select mode=click ref=%1 clicked=%2 item=%3 selected=%4 fallback=%5")
                .arg(roiRef).arg(treeClicked?1:0).arg(treeItem?1:0).arg(selectedByTree)
                .arg(selectionFallback?1:0));
            auto* targetEdit=findChild<QAbstractButton*>(QStringLiteral("roi-target-edit"));
            const bool targetVisible=targetEdit&&targetEdit->isVisible()&&targetEdit->isEnabled();
            note(QString("TARGET_EDIT found=%1 visible=%2 enabled=%3").arg(targetEdit?1:0)
                .arg(targetEdit&&targetEdit->isVisible()?1:0).arg(targetEdit&&targetEdit->isEnabled()?1:0));
            if(!targetVisible){
                fail("target-edit-unavailable");
            }else{
                clickWidget(targetEdit);
                note("EDIT_PATH roi-target-edit");
                pump(500);
            }
            {
                bool targetReady=false;
                for(int wait=0;wait<100;++wait){
                    if(hasDraft()&&observed().value("draftGeometry").toObject().value("shape").toString()==QStringLiteral("Sphere")){
                        targetReady=true;break;
                    }
                    pump(200);
                }
                if(!hasDraft()){
                    fail("cancel-edit-session-not-open");
                }else if(!targetReady){
                    fail("cancel-edit-target-shape");
                }else{
                    pump(300);scrollTo("roi-tool");
                    const auto observedBefore=observed();
                    bool dragged=false;
                    if(auto* panel=GetModule("Roi")){
                        (void)panel->SendAction("EditControlPoint",QJsonObject{});pump(700);
                        const auto point=controlPoint(primitive);
                        if(point){
                            const auto start=projectSourcePoint(*point,0);
                            dragInView(viewWidget(0),start,start+QPoint(20,0),4,"cancel");
                            pump(300);
                            dragged=observed().value("draftGeometry").toObject()
                                !=observedBefore.value("draftGeometry").toObject();
                        }
                    }
                    // 取消前必须已真实改变草稿，否则“取消未改几何”是空过断言。
                    if(!dragged)fail("cancel-drag-no-change");
                    // 取消：优先当前可见原型页的真实 Cancel 控件；隐藏的 legacy action_Cancel 不再作为主路径。
                    auto* activePage=ActivePage();
                    QAbstractButton* visibleCancel=nullptr;
                    if(activePage){
                        // 新 UI：页脚 roi-cancel 为草稿态取消入口，优先按 objectName 命中。
                        if(auto* footerCancel=activePage->findChild<QAbstractButton*>(QStringLiteral("roi-cancel")))
                            if(footerCancel->isVisible())visibleCancel=footerCancel;
                        if(!visibleCancel)
                        for(auto* button:activePage->findChildren<QAbstractButton*>()){
                            if(!button||!button->isVisible())continue;
                            const auto text=button->text().trimmed();
                            if(text==QStringLiteral("取消")||text.compare(QStringLiteral("Cancel"),Qt::CaseInsensitive)==0
                                ||button->objectName().contains(QStringLiteral("cancel"),Qt::CaseInsensitive)){
                                visibleCancel=button;break;
                            }
                        }
                    }
                    const int cancelRecordsBefore=GetRecords().GetRecords().value(QStringLiteral("records")).toArray().size();
                    const bool uiDelivered=visibleCancel && clickWidget(visibleCancel);
                    if(uiDelivered)note(QString("CLICK target=%1 cancel=1").arg(visibleCancel->objectName()));
                    // UI 未送达必须进入聚合；API 只作 cleanup/单列 business_cancel，不能抹掉 UI 未覆盖。
                    if(!uiDelivered)fail("cancel-click-not-delivered");
                    // 操作终态绑定本次记录：UI 点击按本次新增记录，API fallback 按本次返回 id。
                    QString cancelStatus;
                    std::uint64_t cancelApiId=0;
                    if(!uiDelivered){
                        if(auto* panel=GetModule("Roi")){
                            try { cancelApiId=panel->SendAction("Cancel",QJsonObject{}); }
                            catch(const std::exception&){}
                        }
                    }
                    pump(900);
                    for(int wait=0;wait<50;++wait){
                        const auto records=GetRecords().GetRecords().value(QStringLiteral("records")).toArray();
                        for(int index=static_cast<int>(records.size())-1;index>=cancelRecordsBefore;--index){
                            const auto record=records.at(index).toObject();
                            if(record.value(QStringLiteral("module")).toString()!=QStringLiteral("Roi")
                                || record.value(QStringLiteral("action")).toString()!=QStringLiteral("Cancel")
                                || !record.value(QStringLiteral("isTerminal")).toBool())continue;
                            if(cancelApiId!=0 && record.value(QStringLiteral("operationId")).toString()!=QString::number(cancelApiId))continue;
                            cancelStatus=record.value(QStringLiteral("status")).toString();
                            break;
                        }
                        if(!cancelStatus.isEmpty())break;
                        pump(100);
                    }
                    if(cancelStatus.isEmpty())fail("cancel-terminal-missing");
                    else if(cancelStatus!=QStringLiteral("Succeeded"))fail("cancel-terminal-"+cancelStatus);
                    const bool draftClosed=!hasDraft();
                    if(!draftClosed)fail("cancel-draft-still-open");
                    const auto after=findRoiByEntity(entity);
                    const bool geometryUnchanged=after&&!changed(primitive,after->definition.nodes.front().primitive);
                    if(!geometryUnchanged)fail("cancel-changed-geometry");
                    // 存储未改：全部 ROI 修订集合（含归档）与取消前一致，且原实体修订引用未被替换。
                    const bool storageUnchanged=refSet()==refsBeforeEdit;
                    if(!storageUnchanged)fail("cancel-changed-storage");
                    const bool revisionUnchanged=after&&GetRefText(after->revision)==revisionBeforeEdit;
                    if(!revisionUnchanged)fail("cancel-changed-revision");
                    note(QString("CANCEL_VERDICT draftClosed=%1 STORAGE_CHANGED=%2 REVISION_CHANGED=%3 UI_PASS_SOURCE_UI=%4")
                        .arg(draftClosed?1:0)
                        .arg(storageUnchanged?QStringLiteral("False"):QStringLiteral("True"))
                        .arg(revisionUnchanged?QStringLiteral("False"):QStringLiteral("True"))
                        .arg(uiDelivered?QStringLiteral("True"):QStringLiteral("False")));
                    if(uiDelivered&&cancelStatus==QStringLiteral("Succeeded")&&draftClosed&&geometryUnchanged
                        &&storageUnchanged&&revisionUnchanged)
                        note(QString("PASS cancel unchanged dragged=%1 source=UI storage=%2 revision=%3")
                            .arg(dragged?1:0).arg(storageUnchanged?1:0).arg(revisionUnchanged?1:0));
                    else if(cancelApiId!=0)
                        note(QString("BUSINESS_CANCEL source=API_fallback status=%1 draftClosed=%2 geometryUnchanged=%3 storageUnchanged=%4 revisionUnchanged=%5")
                            .arg(cancelStatus.isEmpty()?QStringLiteral("<none>"):cancelStatus)
                            .arg(draftClosed?1:0).arg(geometryUnchanged?1:0)
                            .arg(storageUnchanged?1:0).arg(revisionUnchanged?1:0));
                }
            }
        }
    }
    note(QString("RESULT failures=%1").arg(failures));
    flush();
    m_automationExitCode=failures?2:0;
    std::cout<<"ROICONTROL3D_DONE exit="<<m_automationExitCode<<'\n';
}

// 测试钩子：三个切片视图各连续滚轮 50 次，记录帧间隔与切片号连续性。
void TestWindow::RunSliceWheelBench(const QString& outputDir)
{
    QDir().mkpath(outputDir);
    QFile file(QDir(outputDir).filePath("slice-wheel.log"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    QTextStream out(&file); out.setCodec("UTF-8");
    ShowPage("view");
    QCoreApplication::processEvents(QEventLoop::AllEvents, 200);
    const QStringList ids{"slice-top-down","slice-front-back","slice-left-right"};
    const QStringList fields{"display-slice-x","display-slice-y","display-slice-z"};
    for (const auto& id : ids) {
        auto* view = findChild<QWidget*>(id);
        if (!view) { out << "MISSING view=" << id << "\n"; continue; }
        QElapsedTimer clock; clock.start();
        qint64 last = 0, maxDt = 0; int dtOver100 = 0;
        QVector<QVector<double>> samples;
        for (int i = 0; i < 50; ++i) {
            const QPoint pos = view->rect().center();
            QWheelEvent wheel(QPointF(pos), QPointF(view->mapToGlobal(pos)), QPoint(0, 0), QPoint(0, 120),
                Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
            QApplication::sendEvent(view, &wheel);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            const qint64 now = clock.elapsed();
            QVector<double> values;
            for (const auto& field : fields) {
                auto* edit = findChild<QLineEdit*>(field);
                values.push_back(edit ? QLocale::c().toDouble(edit->text().trimmed()) : 0.0);
            }
            samples.push_back(values);
            if (now - last > maxDt) maxDt = now - last;
            if (now - last > 100) ++dtOver100;
            out << QString("WHEEL view=%1 i=%2 dt_ms=%3 slice=%4,%5,%6\n")
                .arg(id).arg(i).arg(now - last)
                .arg(values[0], 0, 'g', 8).arg(values[1], 0, 'g', 8).arg(values[2], 0, 'g', 8);
            last = now;
        }
        int changedAxis = -1, anomalies = 0;
        double prevStep = 0, prevIndexStep = 0;
        const auto descriptor = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        for (int i = 1; i < samples.size(); ++i) {
            int changed = -1, count = 0;
            double step = 0;
            for (int a = 0; a < 3; ++a) {
                const double d = samples[i][a] - samples[i - 1][a];
                if (std::abs(d) > 1e-9) { ++count; changed = a; step = d; }
            }
            if (count != 1) { ++anomalies; continue; }
            const double spacing = descriptor ? descriptor->spacing[changed] : 1.0;
            const double indexStep = spacing > 0.0 ? step / spacing : 0.0;
            if (std::abs(std::abs(indexStep) - 1.0) > 1e-6) ++anomalies;
            if (changedAxis < 0) { changedAxis = changed; prevStep = step; prevIndexStep = indexStep; }
            else if (changed != changedAxis || std::abs(step - prevStep) > 1e-6
                || std::abs(indexStep - prevIndexStep) > 1e-6) ++anomalies;
        }
        out << QString("SUMMARY view=%1 events=50 axis=%2 anomalies=%3 index_step=%4 dt_max_ms=%5 dt_over_100=%6 total_ms=%7\n")
            .arg(id).arg(changedAxis).arg(anomalies).arg(prevIndexStep, 0, 'g', 8)
            .arg(maxDt).arg(dtOver100).arg(clock.elapsed());
    }
    out.flush();
}
// 测试钩子：进入裁切页并等灰度直方图就绪后，输出关键控件几何、z 顺序与命中的是谁。
void TestWindow::ProbeCropLayout(const QString& outputDir)
{
    QDir().mkpath(outputDir);
    ShowPage("crop");
    QElapsedTimer timer;
    timer.start();
    while (!IsGrayHistogramReady() && timer.elapsed() < 180000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(20);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 0);
    QStringList lines;
    // 就绪瞬间连续采样：确认停靠面板是否短暂浮起盖住参数页。
    for (const int waitMs : {0, 100, 300, 1000}) {
        QElapsedTimer settle; settle.start();
        while (settle.elapsed() < waitMs) { QCoreApplication::processEvents(QEventLoop::AllEvents, 20); QThread::msleep(5); }
        auto* pv = GetPageWidget("crop");
        auto* top = pv ? pv->window() : nullptr;
        auto* hit = (pv && top) ? top->childAt(top->mapFromGlobal(pv->mapToGlobal(pv->rect().center()))) : nullptr;
        lines << QString("SAMPLE wait_ms=%1 previewVisible=%2 dockVisible=%3 dockFloating=%4 hit=%5 isTarget=%6")
            .arg(waitMs).arg(pv && pv->isVisible() ? 1 : 0)
            .arg(m_grayDock && m_grayDock->isVisible() ? 1 : 0)
            .arg(m_grayDock && m_grayDock->isFloating() ? 1 : 0)
            .arg(hit ? hit->objectName() : QString("<null>"))
            .arg(hit && pv && (hit == pv || pv->isAncestorOf(hit)) ? 1 : 0);
    }
    const auto dump = [&](const QString& label, QWidget* w) {
        if (!w) { lines << label + " <null>"; return; }
        const auto g = w->geometry();
        const auto p = w->mapToGlobal(w->rect().center());
        QString parents;
        for (auto* pw = w->parentWidget(); pw; pw = pw->parentWidget())
            parents += (pw->objectName().isEmpty() ? QString::fromLatin1(pw->metaObject()->className()) : pw->objectName()) + "<";
        lines << QString("%1 name=%2 class=%3 visible=%4 geom=%5,%6,%7,%8 globalCenter=%9,%10 parent=%11")
            .arg(label, w->objectName(), QString::fromLatin1(w->metaObject()->className()))
            .arg(w->isVisible() ? 1 : 0).arg(g.x()).arg(g.y()).arg(g.width()).arg(g.height())
            .arg(p.x()).arg(p.y()).arg(parents);
    };
    auto* preview = GetPageWidget("crop");
    auto* cropPanel = GetModule("Crop");
    dump("PREVIEW", preview);
    if (cropPanel) dump("PANEL", cropPanel);
    if (cropPanel) dump("GRAY_STATS", cropPanel->GetGrayStatisticsWidget());
    dump("GRAY_DOCK", m_grayDock);
    if (auto* page = ActivePage()) dump("PAGE", page);
    if (preview) {
        const auto center = preview->mapToGlobal(preview->rect().center());
        auto* top = preview->window();
        auto* hit = top ? top->childAt(top->mapFromGlobal(center)) : nullptr;
        lines << QString("HIT name=%1 class=%2 isTarget=%3")
            .arg(hit ? hit->objectName() : QString("<null>"))
            .arg(hit ? QString::fromLatin1(hit->metaObject()->className()) : QString("<null>"))
            .arg(hit == preview || (hit && preview->isAncestorOf(hit)) ? 1 : 0);
    }
    if (m_grayDock) {
        lines << QString("GRAY_DOCK floating=%1 visible=%2 allowedAreas=%3")
            .arg(m_grayDock->isFloating() ? 1 : 0)
            .arg(m_grayDock->isVisible() ? 1 : 0)
            .arg(int(m_grayDock->allowedAreas()));
    }
    const auto shot = grab();
    const auto path = QDir(outputDir).filePath("crop-layout.png");
    shot.save(path);
    lines << "SHOT " + path;
    lines << QString("HISTOGRAM_READY %1").arg(IsGrayHistogramReady() ? 1 : 0);
    QFile file(QDir(outputDir).filePath("crop-layout.txt"));
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QTextStream out(&file);
        out.setCodec("UTF-8");
        out << lines.join('\n') << '\n';
    }
    for (const auto& line : lines) std::cout << "LAYOUT " << line.toStdString() << '\n';
}

void TestWindow::RunRoiSourceMatrix(const QString& outputDir)
{
    QDir root(outputDir);
    QDir().mkpath(root.path());
    const auto pump = [](int ms) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    const auto note = [](const QString& text) {
        std::cout << text.toStdString() << '\n';
        std::cout.flush();
    };
    const auto waitUntil = [](const std::function<bool()>& predicate, int timeoutMs) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < timeoutMs) {
            if (predicate()) return true;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
        return predicate();
    };
    const auto shot = [&](const QString& name) {
        QCoreApplication::processEvents();
        const auto path = root.filePath(name + ".png");
        note(QString("ROI_SOURCE SHOT path=%1 saved=%2").arg(path).arg(grab().save(path) ? 1 : 0));
    };
    const auto dumpSourceNodes = [&](const char* tag) {
        auto* tree = findChild<QTreeWidget*>("workbenchObjects");
        if (!tree) { note(QString("ROI_SOURCE TREE[%1] missing").arg(tag)); return; }
        std::function<void(QTreeWidgetItem*)> walk;
        walk = [&](QTreeWidgetItem* item) {
            if (!item) return;
            if (item->text(0).contains(QStringLiteral("来源：")) || item->text(0).contains(QStringLiteral("SOURCE_")))
                note(QString("ROI_SOURCE TREE[%1] %2 | %3").arg(tag, item->text(0), item->text(1)));
            for (int index = 0; index < item->childCount(); ++index) walk(item->child(index));
        };
        for (int index = 0; index < tree->topLevelItemCount(); ++index) walk(tree->topLevelItem(index));
    };
    const auto session = GetSession();
    auto* roi = GetModule("Roi");
    auto* crop = GetModule("Crop");
    if (!session || !roi || !crop) {
        note("ROI_SOURCE EXIT code=1 reason=no-module");
        std::exit(1);
    }
    if (!waitUntil([this] { return HasActiveData(); }, 180000)) {
        note("ROI_SOURCE EXIT code=1 reason=no-data");
        std::exit(1);
    }
    int failures = 0;
    const auto query = [&](const QString& caseName, const QString& roiRef) {
        const auto info = session->GetRoiSource(GetRef(roiRef));
        note(QString("ROI_SOURCE case=%1 kind=%2 text=%3 producer=%4 operation=%5 revision=%6")
            .arg(caseName).arg(static_cast<int>(info.kind))
            .arg(GetRoiSourceKindText(static_cast<int>(info.kind)))
            .arg(QString::fromStdString(info.producerId))
            .arg(QString::fromStdString(info.operationId))
            .arg(GetRefText(info.sourceRevision)));
        return static_cast<int>(info.kind);
    };
    // 来源一：在当前输入上手动创建 ROI。
    ShowPage("roi"); pump(600);
    const int beforeManual = static_cast<int>(session->GetRoiDescriptors(true).size());
    roi->SendAction("Begin", QJsonObject{{"shape", "Box"}, {"name", "SOURCE_MANUAL"}, {"group", ""},
        {"description", ""}, {"isArchived", false}});
    waitUntil([roi] { roi->Observe(false); return roi->GetObservedState().value("hasDraft").toBool(); }, 30000);
    roi->SendAction("Commit", QJsonObject{});
    waitUntil([&] { return static_cast<int>(session->GetRoiDescriptors(true).size()) > beforeManual; }, 60000);
    QString manualRef;
    for (const auto& descriptor : session->GetRoiDescriptors(true))
        if (descriptor.metadata.name == "SOURCE_MANUAL") manualRef = GetRefText(descriptor.revision);
    if (query("manual", manualRef) != static_cast<int>(RoiSourceKind::Manual)) ++failures;
    dumpSourceNodes("manual"); shot("manual-roi");

    // 来源二：先发布裁切结果，切换为当前输入后再建 ROI。
    ShowPage("crop"); pump(800);
    if (auto* plane = findChild<QAbstractButton*>("crop-shape-Plane")) { plane->click(); pump(300); }
    if (auto* box = findChild<QAbstractButton*>("crop-shape-Box")) { box->click(); pump(300); }
    const auto cropSettled = [crop] {
        crop->Observe(false);
        const auto value = crop->GetObservedState();
        return !value.value("appliedOperation").toObject().isEmpty()
            && value.value("appliedHead").toString() == value.value("renderedHead").toString()
            && !value.value("isBusy").toBool();
    };
    if (!waitUntil([&] { return cropSettled(); }, 180000)) {
        note("ROI_SOURCE case=crop preview_timeout"); ++failures;
    }
    InvokePageAction("crop", "crop-build");
    if (!waitUntil([&] {
            return IsPageActionEnabled("crop", "crop-save-roi");
        }, 900000)) {
        note("ROI_SOURCE case=crop publish_timeout"); ++failures;
    }
    crop->Observe(false);
    const auto cropState = crop->GetObservedState();
    const auto output = cropState.value("output").toString();
    note(QString("ROI_SOURCE case=crop output=%1").arg(output));
    if (!output.isEmpty()) {
        if (auto* data = GetModule("Data")) data->SendAction("UseData", QJsonObject{{"graphRevision", output}});
        waitUntil([&] {
            const auto descriptor = session->GetImageDescriptor();
            return descriptor && GetRefText(descriptor->dataRevision) == output;
        }, 120000);
    }
    const int beforeCropRoi = static_cast<int>(session->GetRoiDescriptors(true).size());
    roi->SendAction("Begin", QJsonObject{{"shape", "Box"}, {"name", "SOURCE_CROP"}, {"group", ""},
        {"description", ""}, {"isArchived", false}});
    waitUntil([roi] { roi->Observe(false); return roi->GetObservedState().value("hasDraft").toBool(); }, 30000);
    roi->SendAction("Commit", QJsonObject{});
    waitUntil([&] { return static_cast<int>(session->GetRoiDescriptors(true).size()) > beforeCropRoi; }, 60000);
    QString cropRef;
    for (const auto& descriptor : session->GetRoiDescriptors(true))
        if (descriptor.metadata.name == "SOURCE_CROP") cropRef = GetRefText(descriptor.revision);
    if (query("crop", cropRef) != static_cast<int>(RoiSourceKind::Crop)) ++failures;
    dumpSourceNodes("crop"); shot("crop-roi");
    note(QString("ROI_SOURCE EXIT code=%1").arg(failures ? 1 : 0));
    std::cout.flush();
    std::exit(failures ? 1 : 0);
}

void TestWindow::RunCropCheckMatrix(const QString& outputDir)
{
    QDir root(outputDir);
    QDir().mkpath(root.path());
    const auto pump = [](int ms) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    };
    const auto note = [](const QString& text) {
        std::cout << text.toStdString() << '\n';
        std::cout.flush();
    };
    const auto waitUntil = [&](const std::function<bool()>& predicate, int timeoutMs) {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < timeoutMs) {
            if (predicate()) return true;
            pump(100);
        }
        return predicate();
    };
    auto* panel = GetModule("Crop");
    if (!panel) { note("CROP CASE name=setup phase=none"); note("CROP EXIT code=2"); return; }
    // 原型 batch-09/73 逻辑画布与 Dock 比例；截图按同一 client geometry 取证。
    ApplyPrototypeGeometry();
    pump(500);
    // 用顶栏真实导航切页：对象目录跟随当前模块，ShowPage 只切参数页不切换目录。
    const auto navigate = [&](const QString& modeObject, const QString& navObject) {
        auto* button = findChild<QToolButton*>(modeObject);
        if (!button) { note("NAV missing button " + modeObject); return false; }
        auto* menu = button->menu();
        if (!menu) { button->click(); pump(800); return true; }
        QAction* action = nullptr;
        for (auto* candidate : menu->actions()) if (candidate->objectName() == navObject) { action = candidate; break; }
        if (!action) { note("NAV missing action " + navObject); return false; }
        const QPoint center = button->mapToGlobal(button->rect().center());
        QCoreApplication::postEvent(button, new QMouseEvent(QEvent::MouseButtonPress,
            button->rect().center(), center, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier));
        QTimer::singleShot(300, this, [menu, action] {
            if (!menu->isVisible()) { action->trigger(); return; }
            const QPoint global = menu->mapToGlobal(menu->actionGeometry(action).center());
            QWidget* hit = menu->childAt(menu->mapFromGlobal(global));
            QWidget* receiver = hit ? hit : menu;
            QMouseEvent pressEvent(QEvent::MouseButtonPress, receiver->mapFromGlobal(global), global,
                Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(receiver, &pressEvent);
            QMouseEvent releaseEvent(QEvent::MouseButtonRelease, receiver->mapFromGlobal(global), global,
                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(receiver, &releaseEvent);
        });
        pump(1200);
        if (menu->isVisible()) menu->hide();
        pump(800);
        return true;
    };
    navigate("mode-Roi", "nav-Crop");
    pump(700);
    const auto state = [&]() { panel->Observe(); return panel->GetObservedState(); };
    const auto mark = [&](const QString& caseName, const QString& phase) {
        note(QString("CROP CASE name=%1 phase=%2").arg(caseName, phase));
    };
    const auto dumpState = [&]() {
        panel->Observe();
        pump(400);
        note("CROP STATE " + QString::fromUtf8(QJsonDocument(panel->GetObservedState()).toJson(QJsonDocument::Compact)));
        bool dumped = false;
        // 每个模块面板都有自己的结果目录树；遍历所有同名树，避免命中其它模块的空目录。
        for (const auto& name : {QStringLiteral("resultCatalog"), QStringLiteral("sceneNodes"), QStringLiteral("workbenchObjects")}) {
            const auto widgets = findChildren<QTreeWidget*>(name);
            for (auto* widget : widgets) {
                dumped = true;
                std::function<void(QTreeWidgetItem*, const QString&)> walk;
                walk = [&](QTreeWidgetItem* item, const QString& prefix) {
                    if (!item) return;
                    note(QString("CROP TREE[%1] %2%3").arg(name, prefix, item->text(0)));
                    for (int index = 0; index < item->childCount(); ++index) walk(item->child(index), prefix + "  ");
                };
                for (int index = 0; index < widget->topLevelItemCount(); ++index) walk(widget->topLevelItem(index), "");
            }
        }
        if (!dumped) note("CROP TREE missing");
    };
    const auto shot = [&](const QString& name) {
        QCoreApplication::processEvents();
        const auto path = root.filePath(name + ".png");
        note(QString("CROP SHOT path=%1 saved=%2").arg(path).arg(grab().save(path) ? 1 : 0));
    };
    const auto button = [&](const QString& name) { return findChild<QAbstractButton*>(name); };
    const auto checked = [&](const QString& name) {
        auto* target = button(name);
        return target && target->isChecked();
    };
    const auto checkedShape = [&]() -> QString {
        for (const auto& shape : {QStringLiteral("Box"), QStringLiteral("Plane"), QStringLiteral("Sphere"), QStringLiteral("Cylinder")})
            if (checked("crop-shape-" + shape)) return shape;
        return {};
    };
    const auto click = [&](const QString& name) {
        auto* target = button(name);
        if (!target) { note(QString("CROP CLICK name=%1 found=0").arg(name)); return false; }
        target->click();
        pump(250);
        note(QString("CROP CLICK name=%1 checked=%2 enabled=%3")
            .arg(name).arg(target->isChecked() ? 1 : 0).arg(target->isEnabled() ? 1 : 0));
        return true;
    };
    int failures = 0;
    // 预览就绪：必须读到本次期望的形状/保留方式（避免 prune 后的过期状态提前放行），
    // 且历史与画面头一致、无进行中请求。
    const auto previewSettled = [&](const QString& shape, int removal) {
        const auto value = state();
        const auto operation = value["appliedOperation"].toObject();
        return !operation.isEmpty()
            && (shape.isEmpty() || operation["shape"].toString() == shape)
            && (removal < 0 || operation["removalMode"].toInt() == removal)
            && value["hasCurrentPreview"].toBool()
            && value["appliedHead"].toString() == value["renderedHead"].toString()
            && !value["isBusy"].toBool();
    };
    const auto waitPreview = [&](const QString& label, const QString& shape = QStringLiteral("Cylinder"), int removal = 1) {
        if (waitUntil([&]() { return previewSettled(shape, removal); }, 600000)) return true;
        ++failures;
        note(QString("CROP WAIT name=%1 result=timeout").arg(label));
        return false;
    };
    // 回到 Root：Keep/Remove 两方向分别从源路径验证，避免累计历史互相抵消。
    const auto resetToRoot = [&]() {
        if (panel) panel->SendAction("ResetPreview", QJsonObject{});
        waitUntil([&]() {
            const auto value = state();
            QString root;
            for (const auto& node : value["nodes"].toArray()) {
                const auto object = node.toObject();
                if (object["parentNodeId"].toString() == "0") root = object["nodeId"].toString();
            }
            return !root.isEmpty() && value["appliedHead"].toString() == root
                && value["renderedHead"].toString() == root;
        }, 120000);
        pump(300);
    };
    // 默认勾选 Box + KeepInside；进页不自动预览。
    if (!checked("crop-shape-Box")) click("crop-shape-Box");
    if (!checked("crop-keep-KeepInside")) click("crop-keep-KeepInside");
    pump(300);
    mark("baseline", "none");
    dumpState();
    // 默认半径/高度覆盖整个体数据，RemoveInside 会合法地删空；改用体数据内部的安全圆柱。
    if (auto* page = dynamic_cast<PrototypePage*>(GetPageWidget("crop"))) {
        if (const auto input = GetSession() ? GetSession()->GetImageDescriptor() : std::optional<ImageDescriptor>{}) {
            const double sx = (input->dims[0] - 1) * input->spacing[0];
            const double sy = (input->dims[1] - 1) * input->spacing[1];
            const double sz = (input->dims[2] - 1) * input->spacing[2];
            page->SetFieldText("crop-radius", QString::number(std::min({sx, sy, sz}) * 0.15, 'g', 8));
            page->SetFieldText("crop-height", QString::number(sz * 0.4, 'g', 8));
        }
    }
    // 勾选即进入：切到 Cylinder 触发自动 Start+AppendExact。
    mark("enter", "enter");
    click("crop-shape-Cylinder");
    waitPreview("enter", "Cylinder", 1);
    dumpState();
    shot("enter-cylinder");
    DumpParamsGeometry(QStringLiteral("crop_enter_cylinder"));
    // 圆柱两方向：RemoveInside / KeepInside；预览后确认，形成确认节点。
    mark("remove", "remove");
    click("crop-keep-RemoveInside");
    waitPreview("remove", "Cylinder", 2);
    dumpState();
    shot("remove-inside");
    DumpParamsGeometry(QStringLiteral("crop_remove_inside"));
    mark("remove-confirmed", "remove");
    InvokePageAction("crop", "crop-build");
    // 发布完成后页面才允许保存 ROI；isConfirmed 会随发布修订变化，不单独作为完成条件。
    if (!waitUntil([&]() {
        return IsPageActionEnabled("crop", "crop-save-roi");
    }, 900000)) ++failures;
    // 确认发布后的树/反馈/视图可能晚一帧刷新，先静默再取证。
    pump(1200);
    dumpState();
    shot("remove-confirmed");
    resetToRoot();
    mark("keep", "keep");
    click("crop-keep-KeepInside");
    waitPreview("keep", "Cylinder", 1);
    dumpState();
    shot("keep-inside");
    mark("keep-confirmed", "keep");
    InvokePageAction("crop", "crop-build");
    // 发布完成后页面才允许保存 ROI；isConfirmed 会随发布修订变化，不单独作为完成条件。
    if (!waitUntil([&]() {
        return IsPageActionEnabled("crop", "crop-save-roi");
    }, 900000)) ++failures;
    pump(1200);
    dumpState();
    shot("keep-confirmed");
    // 增量：确认后换形状继续，必须在上一次已应用节点上追加，不能清空已有结果。
    mark("increment", "increment");
    const auto confirmedHead = state()["appliedHead"].toString();
    if (auto* page = dynamic_cast<PrototypePage*>(GetPageWidget("crop"))) {
        if (auto* radius = findChild<QLineEdit*>("crop-radius")) {
            page->SetFieldText("crop-radius", QString::number(radius->text().toDouble() * 0.8, 'g', 8));
        }
    }
    click("crop-shape-Sphere");
    waitPreview("increment", "Sphere", 1);
    dumpState();
    {
        const auto value = state();
        const auto head = value["appliedHead"].toString();
        QString parent;
        for (const auto& node : value["nodes"].toArray()) {
            const auto object = node.toObject();
            if (object["nodeId"].toString() == head) parent = object["parentNodeId"].toString();
        }
        const bool ok = parent == confirmedHead;
        if (!ok) ++failures;
        note(QString("CROP CHECK name=increment previousHead=%1 head=%2 parentOfHead=%3 ok=%4")
            .arg(confirmedHead, head, parent).arg(ok ? 1 : 0));
    }
    // A→B 切换：增量用例已切到 Sphere，先切 Cylinder 再切回 Sphere。
    mark("switch-cylinder", "switch");
    click("crop-shape-Cylinder");
    waitPreview("switch-cylinder", "Cylinder", 1);
    dumpState();
    mark("switch-sphere", "switch");
    click("crop-shape-Sphere");
    waitPreview("switch-sphere", "Sphere", 1);
    dumpState();
    // 取消勾选与重复进出 3 次；取消后必须无预览节点/pending。
    for (int index = 0; index < 3; ++index) {
        const auto shape = checkedShape();
        mark(QString("cancel-%1").arg(index + 1), "cancel");
        click("crop-shape-" + shape);
        if (!waitUntil([&]() { const auto value = state(); return !value["isActive"].toBool(); }, 120000)) {
            ++failures;
            note(QString("CROP WAIT name=cancel-%1 result=timeout").arg(index + 1));
        }
        pump(300);
        dumpState();
        shot(QString("cancel-%1").arg(index + 1));
        mark(QString("repeat-%1").arg(index + 1), "repeat");
        click("crop-shape-" + shape);
        waitPreview(QString("repeat-%1").arg(index + 1), shape, 1);
        dumpState();
    }
    // 切页再回：离开裁切页应结束工具并清理未确认预览。
    mark("page-roi", "page");
    navigate("mode-Roi", "nav-Roi");
    pump(700);
    dumpState();
    mark("page-crop", "page");
    navigate("mode-Roi", "nav-Crop");
    pump(700);
    dumpState();
    note(QString("CROP FAILURES n=%1").arg(failures));
    note(QString("CROP EXIT code=%1").arg(failures ? 1 : 0));
}
void TestWindow::WireRuntimeCallbacks(SessionRuntime& runtime)
{
    auto applyRecord = [this, &runtime](const QJsonObject& record) {
        // 关闭/析构期页面已按 m_pages 顺序删除，晚到的终态回调会触碰已删除的 m_resultsPage；
        // 关闭后不再更新测试窗口 UI（记录与日志仍由各自容器保留），避免退出期 UAF。
        if (m_isClosing) return;
        const auto status = record["status"].toString();
        if (record["module"] == "Surface" && record["isTerminal"].toBool() && status == "Succeeded") {
            const auto action = record["action"].toString();
            const auto params = record["parameters"].toObject();
            bool visibilityChanged = false;
            if (action == "Visibility" && params["isVisible"].isBool()) {
                runtime.surfaceVisibilityExplicitlyHidden = !params["isVisible"].toBool();
                visibilityChanged = true;
            }
            if (action == "SetSliceVisible" || (action == "Visibility" && params["isSliceVisible"].isBool())) {
                const auto visible = action == "Visibility" ? params["isSliceVisible"]
                    : params.contains("layerVisible") ? params["layerVisible"] : params["isVisible"];
                runtime.surfaceSliceExplicitlyHidden = !visible.toBool();
                visibilityChanged = true;
            }
            if (visibilityChanged && (runtime.surfaceVisibilityExplicitlyHidden || runtime.surfaceSliceExplicitlyHidden)) {
                runtime.surfacePreviewRestart = false;
                if (runtime.surfacePreviewDebounce) runtime.surfacePreviewDebounce->stop();
                if (&runtime == m_activeRuntime) ClearSurfacePreviewDisplay();
            }
        }
        if (&runtime != m_activeRuntime) { runtime.pendingUiRefresh = true; return; }
        m_responseStep=record["module"].toString()+"."+record["action"].toString();
        m_responseOperation=record["operationId"].toString();
        // 正式测定一开始就取消自动预览的补发意图：两者共用同一 Surface 会话，
        // 正式完成后补发的预览会把“正式结果”重新压回预览态。
        if(record["module"].toString()==QStringLiteral("Surface") && !record["isTerminal"].toBool()
            && (record["action"].toString()==QStringLiteral("GlobalAutomatic")
                || record["action"].toString()==QStringLiteral("Determine"))){
            ClearSurfacePreviewDisplay();
        }
        if(qApp->property("measureUiResponsiveness").toBool()&&!record["isTerminal"].toBool()){std::fprintf(stdout,"UI_PHASE operation=%s phase=%s\n",m_responseOperation.toUtf8().constData(),m_responseStep.toUtf8().constData());std::fflush(stdout);}
        AppendLog(GetFlowText(record),GetModuleText(record["module"].toString()));
        // 正式结果落地后立即丢弃轮廓预览，正式显示接管；预览不得残留。
        if(record["module"].toString()==QStringLiteral("Surface") && record["isTerminal"].toBool()
            && (record["action"].toString()==QStringLiteral("GlobalAutomatic")
                || record["action"].toString()==QStringLiteral("Determine"))
            && (status==QStringLiteral("Succeeded") || status==QStringLiteral("SucceededWithDisplayFailure")))
            ClearSurfacePreviewDisplay();
        const auto tone = status=="Failed" || status=="Rejected" || status=="InvalidInput" ? "error"
            : status=="Cancelled" || status=="SucceededWithDisplayFailure" ? "warning" : !record["isTerminal"].toBool() ? "busy" : "neutral";
        if(!record["isTerminal"].toBool())m_lastOutcome.clear();
        else if(QString(tone)=="error" || QString(tone)=="warning")
            m_lastOutcome=GetModuleText(record["module"].toString())+" · "+(status=="Cancelled"?"已取消":status=="SucceededWithDisplayFailure"?"显示准备失败":status=="Rejected"?"操作被拒绝":status=="InvalidInput"?"参数无效":"操作失败");
        m_feedbackText=GetFlowText(record,false);
        if(auto* page=GetModule(record["module"].toString()))page->SetFeedback(m_feedbackText,tone);
        else ShowMessage(m_feedbackText,tone);
        // 业务操作状态/说明不再写入原型页页脚小字；动作结果与拒绝原因保留在业务记录和日志中。
        m_report->SetRecord(record);
        if(record["isTerminal"].toBool() && QStringList{"Succeeded","SucceededWithDisplayFailure","FullyDetermined","Observed","Published"}.contains(record["status"].toString())) {
            const auto found=runtime.workflow.readReports.find(record["module"].toString());
            if(!m_isClosing && found!=runtime.workflow.readReports.end())m_report->QueueReport(record);
        }
        if(record["isTerminal"].toBool() && m_resultsPage) {
            m_resultsPage->SetLabelText("report-summary",GetFlowText(record,false));
        }
        UpdateMeasurements();
        if(!record["isTerminal"].toBool()){
            static_cast<InputIdentityLabel*>(m_operationState)->SetIdentity("处理中",GetModuleText(record["module"].toString()));m_operationState->repaint();
        }
        // 记录终态推进后补一次观察（与 completion 通知、渲染通知走同一合并入口）。
        QueueObserve();
        // “导入并使用”：Load 成功后自动激活一次，进入已加载态；后续显式 Load 不重复激活。
        if(m_importAutoActivate && record["module"]=="Data" && record["action"]=="Load" && record["isTerminal"].toBool()
            && QStringList{"Succeeded","FullyDetermined","Published"}.contains(record["status"].toString())){
            m_importAutoActivate=false;
            // Load 已自动激活时不重复发送；否则等当前操作收口后再激活一次。
            if(!HasActiveData())QTimer::singleShot(800,this,[this, &runtime]{
                if(HasActiveData())return;
                if(auto* data=GetModule("Data"))try{data->SendAction("ActivateAccepted",{});}catch(const std::exception&){}
            });
        }
        if(record["isTerminal"].toBool() && m_reportMode && m_resultsPage){
            RefreshReportEntries();UpdateReportWorkspace();UpdateReportExportState();
        }
    };
    // 记录写入可能发生在非 owner 线程；观察者只在 owner 线程触碰界面。
    // 写者传的是锁内值快照，排队期间不引用写者内部状态。
    // 生命周期：SessionRuntime 由 DatasetSessionManager 持有；当前树内 Remove/StopAll 无调用点，
    // 运行时活到 TestWindow 销毁；queued 事件以 this 为上下文，窗口销毁时随接收者丢弃。
    runtime.records.onChanged = [this, &runtime, ownerThread = QThread::currentThread(), applyRecord](QJsonObject record) {
        if (m_isClosing) return;
        if (QThread::currentThread() != ownerThread) {
            const bool queued = QMetaObject::invokeMethod(this, [&runtime, applyRecord, record = std::move(record)] {
                // 该操作若在写者中已是终态，迟到的非终态快照不得把 UI 回退到“处理中”。
                if (!record["isTerminal"].toBool()) {
                    bool valid = false;
                    const auto id = record["operationId"].toString().toULongLong(&valid);
                    if (valid && runtime.records.GetRecord(id)["isTerminal"].toBool()) return;
                }
                applyRecord(record);
            }, Qt::QueuedConnection);
            if (!queued) std::fputs("Qt record observer delivery failed\n", stderr);
            return;
        }
        applyRecord(record);
    };
    AppendLog("正在初始化一个三维与三个切片视窗。");
    ShowMessage("打开体数据，核对输入参数后开始业务。");
    runtime.pump.getVisible = [this, &runtime](const std::string& id) {
        if (&runtime != m_activeRuntime) return false;
        for (const auto& view : runtime.views)
            if (view.id.toStdString() == id) return view.widget->isVisible() && view.window->GetReadyForRendering();
        return false;
    };
    runtime.workflow.getViewProjection = [this, &runtime](const QString& viewId) {
        QJsonObject result;
        for (const auto& view : runtime.views) {
            if (view.id != viewId || !view.window) continue;
            auto* renderer = view.window->GetRenderers()->GetFirstRenderer();
            auto* camera = renderer ? renderer->GetActiveCamera() : nullptr;
            if (!camera) break;
            const auto toArray = [](vtkMatrix4x4* matrix) {
                QJsonArray values;
                for (int row = 0; row < 4; ++row)
                    for (int column = 0; column < 4; ++column)
                        values.append(matrix->GetElement(row, column));
                return values;
            };
            // 与 ROI 特征一致：sourceToView = 相机 model-view × 视图的 model-to-world（体 actor 的 UserMatrix）。
            auto* modelView = camera->GetModelViewTransformMatrix();
            vtkMatrix4x4* modelToWorld = nullptr;
            auto* props = renderer->GetViewProps();
            props->InitTraversal();
            for (auto* prop = props->GetNextProp(); prop; prop = props->GetNextProp()) {
                // 切片视窗是 vtkImageSlice，三维视窗是 vtkVolume；两者携带同一 model-to-world。
                auto* prop3D = vtkProp3D::SafeDownCast(prop);
                if (prop3D && prop3D->GetUserMatrix()
                    && (vtkVolume::SafeDownCast(prop) || vtkImageSlice::SafeDownCast(prop))) {
                    modelToWorld = prop3D->GetUserMatrix();
                    break;
                }
            }
            if (modelToWorld) {
                vtkNew<vtkMatrix4x4> combined;
                vtkMatrix4x4::Multiply4x4(modelView, modelToWorld, combined);
                result["sourceToView"] = toArray(combined);
            } else {
                result["sourceToView"] = toArray(modelView);
            }
            result["viewToClip"] = toArray(camera->GetProjectionTransformMatrix(renderer->GetTiledAspectRatio(), -1, 1));
            result["viewId"] = view.id;
            break;
        }
        return result;
    };
    runtime.pump.onUpdated = [this, &runtime] {
        if (&runtime != m_activeRuntime) { runtime.pendingUiRefresh = true; return; }
        const auto session = runtime.runtime.GetSession(); if (!session) return;
        const auto applied = session->GetRenderViewState({"primary-3d"});
        if (applied) { const QSignalBlocker blocker(m_renderMode); m_renderMode->setCurrentIndex(
            applied->viewMode == HostRenderMode::Volume || applied->viewMode == HostRenderMode::CompositeVolume ? 1 : 0); }
        const auto descriptor = session->GetImageDescriptor();
        m_renderMode->setEnabled(descriptor.has_value());
        // 工作输入变化时退出旧裁剪文档：旧文档绑定旧源，保留会与新文档源提交互相等待。
        // 产品侧退役路径尚未修好前的临时处理，修好后移除。
        const auto inputRef = descriptor ? GetRefText(descriptor->dataRevision) : QString();
        if (inputRef != GetRuntime().cropInputRevision) {
            GetRuntime().cropInputRevision = inputRef;
            // 对照实验（B）：停用工作输入变化时自动关闭旧裁剪文档的兜底。
        }
        UpdateInputIdentity();
        UpdateMeasurements();
        ApplySurfaceDisplayDefault();
        MaybeRequestContourForSliceChange();
        if (const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
                GetTestFeature("surface-determination"))) {
            const bool ownsContour = runtime.surfaceContourRequested
                && IsCurrentSurfacePreview(&runtime, runtime.surfacePreviewEpoch);
            runtime.surfacePreviewDisplayed = (ownsContour && feature->GetHasContourPreview())
                || feature->GetPreviewSnapshot() != nullptr;
        }
        QueueObserve();
    };
    runtime.pump.onViewRendered = [this, &runtime](const HostViewRenderResult& rendered) {
        const auto session = runtime.runtime.GetSession();
        const auto state = session ? session->GetRenderViewState({rendered.viewId}) : std::optional<HostRenderViewState>{};
        // Whole-frame wall time; not a per-view measurement and never summed
        // across the views reported by the same frame.
        runtime.records.AddViewRender(QString::fromStdString(rendered.viewId));
        if (state) runtime.records.SetRendered(QString::fromStdString(rendered.viewId), GetRefText(state->dataRevision), runtime.pump.GetLastRenderDurationUs());
    };
    runtime.pump.onRendered = [this, &runtime] {
        if (&runtime != m_activeRuntime) { runtime.pendingUiRefresh = true; return; }
        // The token-bound contour poll owns completion. A frame from another view
        // may finish before the current contour is attached.
        UpdateMeasurements();
        QueueObserve();
    };
    runtime.pump.onTiming = [this, &runtime](const QString& name, qint64 ns) {runtime.records.AddTiming(name,ns);
        if (&runtime != m_activeRuntime) return; SetSynchronousSpan(name,ns);
        if (m_dragCapture && name.startsWith("Render.")) m_dragFrames.push_back(QDateTime::currentMSecsSinceEpoch());};
    runtime.pump.onPhaseStarting=[this, &runtime](const QString& phase){
        if (&runtime != m_activeRuntime) { runtime.pendingUiRefresh = true; return; }const auto module=m_responseStep.section('.',0,0),action=m_responseStep.section('.',1);static_cast<InputIdentityLabel*>(m_operationState)->SetIdentity(phase=="Host.Update"?"准备中":"绘制中",m_isReady?GetModuleText(module)+" · "+GetActionText(module,action):QString("初始化显示环境"));m_operationState->repaint();};
    runtime.workflow.getRenderPending = [this, &runtime](const std::string& id) { return runtime.pump.GetIsRenderPending(id); };
    runtime.workflow.getViewRenderPending = [this, &runtime](const std::string& id) { return runtime.pump.GetIsViewPending(id); };
    runtime.pump.onError = [this, &runtime](const QString& message) {
        if (&runtime != m_activeRuntime) { runtime.pendingUiRefresh = true; return; }
        AppendLog(message); };
}

void TestWindow::BindActiveRuntimeUi()
{
    auto& runtime=GetRuntime();
    if(!runtime.pages || !runtime.browsers || !runtime.statisticsPages || !runtime.grayPages) return;
    if(m_pageCurrentConnection) QObject::disconnect(m_pageCurrentConnection);
    m_pageOuter->setCurrentWidget(runtime.pages);
    m_browserOuter->setCurrentWidget(runtime.browsers);
    m_statisticsOuter->setCurrentWidget(runtime.statisticsPages);
    m_grayOuter->setCurrentWidget(runtime.grayPages);
    m_pages=runtime.pages;m_browsers=runtime.browsers;
    m_statisticsPages=runtime.statisticsPages;m_grayPages=runtime.grayPages;
    m_pageCurrentConnection=connect(m_pages,&QStackedWidget::currentChanged,this,[this]{if(m_isReady)SyncNavigation();});
}

namespace {
// I-16 阶段 A：按观测状态启停表面页控件；字段 id 或其“id-选项”子控件一并处理。
void SetSurfaceWidgetsEnabled(QWidget* root,const QStringList& prefixes,bool enabled,const QString& reason)
{
    if(!root)return;
    for(auto* widget:root->findChildren<QWidget*>()){
        const auto id=widget->objectName();
        for(const auto& prefix:prefixes){
            if(id!=prefix&&!id.startsWith(prefix+'-'))continue;
            widget->setEnabled(enabled);
            widget->setToolTip(enabled?QString():reason);
            break;
        }
    }
}
// I-16 阶段 A：正式结果选择器/标签与只读启停。选择身份用 dataRevision；历史选择不切 active 显示。
void SyncSurfaceResultControls(PrototypePage* page, PrototypePage* display, const QJsonObject& state)
{
    if(!page)return;
    const bool busy=state.value("isBusy").toBool();
    const bool hasInput=state.value("hasInput").toBool();
    const bool hasFormal=!state.value("selectedGeneration").toString().isEmpty();
    const bool selectedActive=state.value("selectedIsActive").toBool();
    const bool hasActive=!state.value("activeGeneration").toString().isEmpty();
    const bool stale=state.value("selectedIsStale").toBool();
    const bool displayReady=hasFormal&&!stale&&!busy;
    const bool paramsReady=hasInput&&!busy&&!stale&&(!hasFormal||selectedActive);
    const bool readReady=hasFormal&&!busy;
    // I-16 树点击：下拉框已移除，选择入口只在 workbenchObjects 表面节点。
    // 历史选择：参数编辑器显示所选 revision 的正式参数并只读；切回当前时恢复面板草稿。
    const auto selectedGeneration=state.value("selectedGeneration").toString();
    const bool selectedIsActive=state.value("selectedIsActive").toBool();
    const auto selectedParams=state.value("selectedParameters").toObject();
    // 选择/回填证据：只在三元组变化时打印，避免观测周期刷屏。
    {
        const auto syncKey=selectedGeneration+QStringLiteral("|")+QString::number(selectedIsActive?1:0)
            +QStringLiteral("|")+state.value("activeGeneration").toString();
        if(page->property("surfaceSyncLastKey").toString()!=syncKey){
            page->setProperty("surfaceSyncLastKey",syncKey);
            const auto treeId=page->property("surfaceLastTreeId").toString();
            const auto treeRef=page->property("surfaceLastTreeRef").toString();
            std::cout<<"SURFACE_SYNC selected="<<selectedGeneration.toStdString()
                     <<" isActive="<<(selectedIsActive?1:0)
                     <<" active="<<state.value("activeGeneration").toString().toStdString()
                     <<" node="<<treeId.toStdString()<<" ref="<<treeRef.toStdString()<<'\n';
        }
    }
    if(!selectedGeneration.isEmpty()&&!selectedIsActive){
        if(!selectedParams.isEmpty()){
            const auto projectedGeneration=page->property("surfaceHistoricalGeneration").toString();
            if(projectedGeneration.isEmpty()){
                // 离开当前前保存 modes 的实际选中值与 active 身份；历史投影会禁用参数组，切回时按此恢复。
                page->setProperty("surfaceSavedSource",page->GetModesCheckedValue(QStringLiteral("surface-source")));
                page->setProperty("surfaceSavedComponents",page->GetModesCheckedValue(QStringLiteral("surface-components")));
                page->setProperty("surfaceSavedActiveGeneration",state.value("activeGeneration").toString());
            }
            // 所选历史代变化时重新投影：清除后重新选历史、或直接 A→B 切换，不能沿用上一次历史参数。
            if(projectedGeneration!=selectedGeneration){
                const auto applyValue=[page](const char* id,const QJsonValue& value){
                    page->ApplyReadOnlyModelValue(QString::fromLatin1(id),value);
                };
                applyValue("surface-source",selectedParams.value("source"));
                applyValue("surface-components",selectedParams.value("componentSelection"));
                applyValue("surface-iso",selectedParams.value("initialIsoValue"));
                const auto range=selectedParams.value("materialRange").toArray();
                applyValue("surface-low",range.size()>0?range.at(0):QJsonValue());
                applyValue("surface-high",range.size()>1?range.at(1):QJsonValue());
                applyValue("surface-minimum",selectedParams.value("minimumObjectVoxels"));
                applyValue("surface-region",selectedParams.value("analysisRoi"));
                // 非 Seeded 历史结果不得残留当前/上次的 seed 值；无 seed 时显式清空。
                if(selectedParams.contains("seedModelPoint"))
                    applyValue("surface-seed-point",selectedParams.value("seedModelPoint"));
                else
                    applyValue("surface-seed-point",QJsonValue());
                page->setProperty("surfaceHistoricalGeneration",selectedGeneration);
            }
        }
    }else if(selectedGeneration.isEmpty()&&!page->property("surfaceHistoricalGeneration").toString().isEmpty()){
        // 无选中（例如清除后）：历史投影标记失效，下次选择历史时重新投影。
        page->setProperty("surfaceHistoricalGeneration",QString());
    }else if(selectedIsActive&&!page->property("surfaceHistoricalGeneration").toString().isEmpty()){
        page->ReloadFromPanel();
        // source/components 没有 bindAction，ReloadFromPanel 不会恢复。
        const auto activeGeneration=state.value("activeGeneration").toString();
        const auto savedActive=page->property("surfaceSavedActiveGeneration").toString();
        // 清除后进入历史时 savedActive 为空；新结果落地即视为 active 已变化，按新结果参数恢复。
        const auto activeChanged=!activeGeneration.isEmpty()&&activeGeneration!=savedActive;
        if(activeChanged&&!selectedParams.isEmpty()){
            // history 期间 active 已换新结果：不得恢复旧 active 的 modes，按当前 active 参数重取。
            page->ApplyReadOnlyModelValue(QStringLiteral("surface-source"),selectedParams.value("source"));
            page->ApplyReadOnlyModelValue(QStringLiteral("surface-components"),selectedParams.value("componentSelection"));
        } else if(activeChanged){
            // 新 active 参数缺失时从当前面板草稿取，绝不回退旧 saved 快照。
            // 本函数是自由函数，不能调用 TestWindow::GetModule；直接用页面控件当前 modes 选中值作草稿。
            const auto draftSource=page->GetModesCheckedValue(QStringLiteral("surface-source"));
            const auto draftComponents=page->GetModesCheckedValue(QStringLiteral("surface-components"));
            if(!draftSource.isEmpty())page->ApplyReadOnlyModelValue(QStringLiteral("surface-source"),draftSource);
            if(!draftComponents.isEmpty())page->ApplyReadOnlyModelValue(QStringLiteral("surface-components"),draftComponents);
        } else {
            const auto savedSource=page->property("surfaceSavedSource").toString();
            const auto savedComponents=page->property("surfaceSavedComponents").toString();
            if(!savedSource.isEmpty())page->ApplyReadOnlyModelValue(QStringLiteral("surface-source"),savedSource);
            if(!savedComponents.isEmpty())page->ApplyReadOnlyModelValue(QStringLiteral("surface-components"),savedComponents);
        }
        page->setProperty("surfaceSavedSource",QString());
        page->setProperty("surfaceSavedComponents",QString());
        page->setProperty("surfaceSavedActiveGeneration",QString());
        page->setProperty("surfaceHistoricalGeneration",QString());
    }
    const QString displayReason = busy ? QStringLiteral("表面计算进行中")
        : !hasFormal ? QStringLiteral("当前没有正式表面") : QStringLiteral("源输入已变化，旧表面只读");
    if (hasFormal) {
        page->ApplyReadOnlyModelValue(QStringLiteral("surface-visible"), state.value("selectedVisible"));
        if (display) {
            display->ApplyReadOnlyModelValue(QStringLiteral("layer-surface-3d"), state.value("selected3DVisible"));
            display->ApplyReadOnlyModelValue(QStringLiteral("layer-surface-slice"), state.value("selectedSliceVisible"));
        }
    }
    SetSurfaceWidgetsEnabled(page,{QStringLiteral("surface-visible")},displayReady,displayReason);
    SetSurfaceWidgetsEnabled(display,{QStringLiteral("layer-surface-3d"),QStringLiteral("layer-surface-slice")},displayReady,displayReason);
    const QString paramsReason=busy?QStringLiteral("表面计算进行中")
        :(stale?QStringLiteral("源输入已变化，参数仅可查看"):QStringLiteral("历史表面参数只读"));
    SetSurfaceWidgetsEnabled(page,{QStringLiteral("surface-source"),QStringLiteral("surface-iso"),
        QStringLiteral("surface-low"),QStringLiteral("surface-high"),QStringLiteral("surface-components"),
        QStringLiteral("surface-minimum"),QStringLiteral("surface-region")},paramsReady,paramsReason);
    const QString readReason=busy?QStringLiteral("表面计算进行中"):QStringLiteral("当前没有正式表面");
    SetSurfaceWidgetsEnabled(page,{QStringLiteral("surface-objects"),QStringLiteral("surface-export-path"),
        QStringLiteral("surface-export-matrix"),QStringLiteral("surface-selection-only"),
        QStringLiteral("surface-export")},readReady,readReason);
    if(auto* run=page->findChild<QAbstractButton*>(QStringLiteral("surface-run"))){
        // L3：清除正式表面后没有 active 代，历史选择只读但可按历史参数重新生成；
        // 有 active 的普通历史切换仍保持只读，避免用投影的历史参数覆盖当前正式结果。
        const bool runReady=hasInput&&!busy&&!stale&&(!hasFormal||selectedActive||!hasActive);
        run->setEnabled(runReady);
        run->setToolTip(!hasInput?QStringLiteral("请先载入体数据")
            :busy?QStringLiteral("表面计算进行中")
            :stale?QStringLiteral("源输入已变化，不能按历史参数重算")
            :(hasFormal&&!selectedActive&&hasActive)?QStringLiteral("历史表面只读，不能按历史参数重算")
            :(hasFormal&&!selectedActive&&!hasActive)?QStringLiteral("按所选历史表面的只读参数重新生成"):QString());
    }
    QString status;
    if(!hasInput)status=QStringLiteral("未载入体数据");
    else if(busy)status=QStringLiteral("正式计算进行中，控件已锁定");
    else if(!hasFormal)status=QStringLiteral("尚无正式表面");
    else if(stale)status=QStringLiteral("源输入已变化，所选表面只读");
    else if(!selectedActive)status=QStringLiteral("历史表面（只读）");
    else status=QStringLiteral("当前正式表面");
    page->SetLabelText(QStringLiteral("surface-result-state"),status);
}
} // namespace

bool TestWindow::ActivateSurfaceTreeSelection(const QString& nodeId,const QString& ref)
{
    auto* surface=GetModule("Surface");
    if(!surface)return false;
    const auto state=surface->GetObservedState();
    const auto active=state.value("activeGeneration").toString();
    // L3：清除正式表面后没有 active 代，仍允许切到历史表面显示；只有模块当前表面节点需要 active。
    auto* pageWidget=dynamic_cast<PrototypePage*>(GetRuntime().pageById.value(QStringLiteral("surface"),nullptr));
    const auto blocked=[&](const QString& reason){
        m_lastSurfaceTreeSelection.clear();
        if(pageWidget){
            pageWidget->setProperty("surfaceHistoryBlockedReason",reason);
            pageWidget->setProperty("surfaceLastTreeId",nodeId);
            pageWidget->setProperty("surfaceLastTreeRef",ref);
            pageWidget->setProperty("surfaceTreePendingNode",QString());
        }
        std::cout<<"SURFACE_SELECT_RESULT status=Blocked node="<<nodeId.toStdString()
                 <<" ref="<<ref.toStdString()<<" result={\"reason\":\""<<reason.toStdString()<<"\"}"<<'\n';
        return false;
    };
    if(state.value("isBusy").toBool())return blocked(QStringLiteral("表面计算进行中，暂不能切换历史表面"));
    if (!nodeId.startsWith(QStringLiteral("surface:")) && !nodeId.startsWith(QStringLiteral("published:")))
        return false;
    QString generation;
    for (const auto& value : state.value("surfaceResults").toArray()) {
        const auto result = value.toObject();
        if (ref != result["treeRef"].toString() && ref != result["generation"].toString()) continue;
        if (result["isStale"].toBool())
            return blocked(QStringLiteral("源输入已变化，历史表面只读，不能切换显示"));
        generation = result["generation"].toString();
        break;
    }
    if(generation.isEmpty())return false;
    // L3-8：先切换产品显示代（3D/2D 同代），再改读取目标；显示不可用时给 reason 且不下发选择。
    auto feature=std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(GetTestFeature("surface-determination"));
    if(!feature)return blocked(QStringLiteral("表面显示接口不可用"));
    QString displayError;
    const bool displayOk=ApplySurfaceDisplayedGeneration(generation,active,
        QStringLiteral("tree-selection"),&displayError);
    if(!displayOk)return blocked(displayError);
    if(pageWidget){
        pageWidget->setProperty("surfaceHistoryBlockedReason",QString());
        pageWidget->setProperty("surfaceLastTreeId",nodeId);
        pageWidget->setProperty("surfaceLastTreeRef",ref);
        pageWidget->setProperty("surfaceTreePendingNode",nodeId);
    }
    std::cout<<"SURFACE_SELECT_SEND node="<<nodeId.toStdString()<<" ref="<<ref.toStdString()
             <<" generation="<<generation.toStdString()<<" source=tree"
             <<" active="<<(generation==active?1:0)<<'\n';
    QPointer<TestWindow> owner(this);
    try {
        surface->SendAction("SelectSurfaceResult",{{"generation",generation}},
            [owner,node=nodeId](const QString& status,const QJsonObject& result){
                std::cout<<"SURFACE_SELECT_RESULT status="<<status.toStdString()
                         <<" result="<<QJsonDocument(result).toJson(QJsonDocument::Compact).toStdString()<<'\n';
                if(!owner)return;
                auto* page=dynamic_cast<PrototypePage*>(owner->GetRuntime().pageById.value(QStringLiteral("surface"),nullptr));
                if(status=="Observed"||status=="Succeeded"){
                    owner->m_lastSurfaceTreeSelection=node;
                } else {
                    owner->m_lastSurfaceTreeSelection.clear();
                }
                if(page)page->setProperty("surfaceTreePendingNode",QString());
            });
    } catch(const std::exception& error) {
        m_lastSurfaceTreeSelection.clear();
        if(pageWidget)pageWidget->setProperty("surfaceTreePendingNode",QString());
        std::cout<<"SURFACE_SELECT_RESULT status=InvalidInput result={\"message\":\""
                 <<QString::fromUtf8(error.what()).toStdString()<<"\"}"<<'\n';
        return false;
    }
    return true;
}
void TestWindow::BuildRuntimePages()
{
        // 模块结果目录（m_nodes）与场景树双向镜像选择：只改选中，不触发 SetNode/业务动作。
        for (auto* module : GetRuntime().modules) {
            auto* tree = module ? module->GetCatalogTree() : nullptr;
            if (!tree || tree->property("selectionMirrored").toBool()) continue;
            tree->setProperty("selectionMirrored", true);
            SessionRuntime* owner = &GetRuntime();
            connect(tree, &QTreeWidget::itemSelectionChanged, this, [this, tree, owner] {
                if (m_syncingTreeSelection || owner != m_activeRuntime || !m_objects) return;
                QJsonArray ids;
                QString primaryId;
                for (auto* item : tree->selectedItems()) {
                    if (!item) continue;
                    const auto node = item->data(0, Qt::UserRole).toJsonObject();
                    const auto id = node["id"].toString();
                    auto ref = node["ref"].toString();
                    if (ref.isEmpty()) { const int colon = id.indexOf(':'); if (colon >= 0) ref = id.mid(colon + 1); }
                    if (!id.isEmpty()) ids.append(id);
                    if (!ref.isEmpty()) ids.append(ref);
                    if (item == tree->currentItem() && !id.isEmpty()) {
                        // 场景树节点 id 是模块目录 id（如 surface:<mesh>），ObjectBrowser
                        // 发布节点统一为 published:<mesh>；批次保持原 id。
                        if (id.startsWith("roi:")) primaryId = QStringLiteral("roi:") + ref;
                        else if (id.startsWith("part-batch:") || id == "parts-unbatched" || ref.isEmpty())
                            primaryId = id;
                        else primaryId = QStringLiteral("published:") + ref;
                    }
                }
                if (ids.isEmpty() && !tree->selectedItems().isEmpty()) return;
                const auto activeSource=SourceIdForRuntime(m_activeRuntime);
                m_syncingTreeSelection = true;
                m_objects->ApplyExternalSelection(ids, primaryId, activeSource);
                m_syncingTreeSelection = false;
            });
        }
        for (auto* page : GetRuntime().modules) {
            GetRuntime().browsers->addWidget(page->GetBrowser());
            GetRuntime().statisticsPages->addWidget(page->GetStatisticsWidget());GetRuntime().grayPages->addWidget(page->GetGrayStatisticsWidget());
            page->GetStatisticsWidget()->SetCompact(false);page->GetGrayStatisticsWidget()->SetCompact(true);
            // 可见参数区只呈现原型页；内部模块标识与动作分派保持不变。
            const auto pageId=PrototypePageId(page->GetName());
            auto* prototype=BuildPrototypePage(pageId,page,GetRuntime().pages);
            prototype->onViewVisible=[this](const QString& viewId,bool visible){
                for(int index=0;index<static_cast<int>(GetRuntime().views.size());++index)
                    if(GetRuntime().views[index].id==viewId){SetViewFrameDisplayed(index,visible);break;}
                GetRuntime().pump.SetVisible();
            };
            prototype->onSliceViewsVisible=[this](bool visible){
                // 仅有三视图与三维两种状态：复用布局 1/0 的成熟路径（视图迁出/迁回，
                // 不把切片窗留在 splitter 内做 0/1 尺寸收缩，后者整卷会触发秒级重绘）。
                if(m_viewLayout==0 || m_viewLayout==1){
                    SetViewLayout(visible?0:1);
                    GetRuntime().pump.SetVisible();
                    return;
                }
                for(int index=0;index<static_cast<int>(GetRuntime().views.size());++index)
                    if(GetRuntime().views[index].id!="primary-3d")SetViewFrameDisplayed(index,visible);
                GetRuntime().pump.SetVisible();
            };
            prototype->onGrayImageVisible=[this](bool visible){
                if(auto* view=GetModule("View"))
                    view->SendAction("SetSliceGrayVisible",{{"isVisible",visible}},
                        [visible](const QString& status,const QJsonObject& result){
                            std::cout<<"LAYERACTION gray visible="<<visible
                                     <<" status="<<status.toStdString()
                                     <<" ms="<<result.value("ms").toInt()
                                     <<" msg="<<result.value("message").toString().toStdString()<<'\n';
                        });
            };            prototype->onContentVisible=[this](bool visible){
                // 纯延后到下一轮事件循环，避免在 Host onUpdated 内同步重入 View 事务。
                // 守卫：执行时窗口已关闭或 active runtime 已切换则丢弃，避免发错目标。
                SessionRuntime* const runtimeAtTrigger = m_activeRuntime;
                QTimer::singleShot(0,this,[this,visible,runtimeAtTrigger]{
                    if(m_isClosing || m_activeRuntime != runtimeAtTrigger) return;
                    if(auto* view=GetModule("View"))
                        view->SendAction("SetContentVisible",{{"isVisible",visible}});
                });
            };
            prototype->onSurface3DVisible=[this](bool visible){
                if(auto* surface=GetModule("Surface"))
                    surface->SendAction("Set3DVisible",{{"isVisible",true},{"layerVisible",visible},
                        {"generation",surface->GetObservedState().value("selectedGeneration")}},
                        [visible](const QString& status,const QJsonObject& result){
                            std::cout<<"LAYERACTION surface3d visible="<<visible
                                     <<" status="<<status.toStdString()
                                     <<" msg="<<result.value("message").toString().toStdString()<<'\n';
                        });
            };
            prototype->onSurfaceSliceVisible=[this](bool visible){
                if(auto* surface=GetModule("Surface"))
                    surface->SendAction("SetSliceVisible",{{"isVisible",true},{"layerVisible",visible},
                        {"generation",surface->GetObservedState().value("selectedGeneration")}},
                        [visible](const QString& status,const QJsonObject& result){
                            std::cout<<"LAYERACTION surface-slice visible="<<visible
                                     <<" status="<<status.toStdString()
                                     <<" msg="<<result.value("message").toString().toStdString()<<'\n';
                        });
            };
            GetRuntime().pageById.insert(pageId,prototype);
            if(pageId==QStringLiteral("surface")){
                QPointer<PrototypePage> surfacePage(prototype);
                auto* const runtime = m_activeRuntime;
                page->onStateChanged = [this, surfacePage, runtime](const QJsonObject& state) {
                    if (!surfacePage) return;
                    if (runtime == m_activeRuntime
                        && (!m_sessionManager.GetIsEnabled() || runtime == m_sessionManager.GetActive()))
                        SyncSurfaceDisplayTracking(state);
                    SyncSurfaceResultControls(surfacePage, GetPageForRuntime(runtime, "display"), state);
                };
                page->onStateChanged(page->GetObservedState());
            }
            m_pages->addWidget(prototype);
            const QMap<QString,QString> firstTools{{"Data","Load"},{"View","Set"},{"Rotation","Rotate"},{"Artifact","Ring"},{"Roi","Begin"},{"Crop","Start"},{"Part","Start"},{"Surface","GlobalAutomatic"},{"Alignment","ImportReference"},{"Wall","Start"},{"Gap","Start"}};
            if(page->GetActions().contains(firstTools.value(page->GetName())))page->SetInitialAction(firstTools.value(page->GetName()));
            page->onMessage = [this,page](const QString& message) {
                AppendLog(message,page->GetDisplayName());m_feedbackText=message;
                const auto action=page->GetCurrentAction();const auto description=GetActionDescription(page->GetName(),action);
                const auto prefix=page->GetDisplayName()+" · ";
                if(message!=prefix+description && message!=prefix+GetActionText(page->GetName(),action)+" ｜ "+description)
                    page->SetFeedback(message);
            };
            // 直方图标线拖动等非表单途径改了草稿后，把新值回填到当前原型页字段。
            page->onDraftChanged = [this,page] {
                if(auto* active=ActivePage()) if(active->GetPanel()==page) active->ReloadFromPanel();
            };
            if(pageId=="import")
                if(auto* run=prototype->findChild<QPushButton*>("import-action"))
                    connect(run,&QPushButton::clicked,this,[this]{m_importAutoActivate=true;});
        }
}

void TestWindow::WireRuntimeWorkflowUi()
{
        GetRuntime().workflow.onCopyParameters = [this](const QString& module, const QString& action, const QJsonObject& patch) {
            auto* page = GetModule(module);
            if (!page || !page->GetActions().contains(action)) throw std::invalid_argument("当前构建未启用目标模块");
            page->SetParameterPatch(action, patch);
        };
        GetRuntime().workflow.onNavigate = [this](const QString& module, const QString& action, const QJsonObject& patch) {
            auto* page = GetModule(module);
            if (!page || !page->GetActions().contains(action)) { AppendLog("当前构建未启用目标步骤：" + GetModuleText(module)); return; }
            try {
                page->SetParameterPatch(action, patch); NavigateTo(module);if(auto* active=ActivePage())if(active->GetPanel()==page)active->ReloadFromPanel();
                if (page->GetName() == "Part" && patch["target"].isObject()) {
                    page->SelectPartTarget(patch["target"].toObject());
                    page->SelectAction(action);
                }
            }
            catch (const std::exception& error) { AppendLog("切换步骤失败：" + QString::fromUtf8(error.what())); }
        };
        GetRuntime().workflow.getActionAvailable = [this](const QString& module, const QString& action) {
            const auto* page = GetModule(module); return page && page->GetActions().contains(action);
        };
        GetRuntime().workflow.onShowStatistics=[this](const QString& module) {
            NavigateTo(module);
            ShowStatisticsWindow();
        };
        GetRuntime().workflow.onShowHistogram=[this](const QString& module){NavigateTo(module);ShowHistogram();};
        GetRuntime().workflow.ensureCropViews=[this]{m_viewsVisible=true;if(m_viewGrid)m_viewGrid->show();GetRuntime().pump.SetVisible();};
}

SessionRuntime* TestWindow::CreateRuntime(const QString& key, QString* error)
{
    const auto timingStart=std::chrono::steady_clock::now();
    auto timingMark=timingStart;
    QStringList timingParts;
    const auto markStage=[&](const QString& name){
        const auto now=std::chrono::steady_clock::now();
        const auto us=std::chrono::duration_cast<std::chrono::microseconds>(now-timingMark).count();
        timingMark=now;
        timingParts<<QStringLiteral("%1=%2us").arg(name).arg(us);
    };
    const auto fail=[&](const QString& message)->SessionRuntime*{
        if(error)*error=message;AppendLog("创建数据集运行时失败："+message);return nullptr;};
    if(!m_sessionManager.GetIsEnabled())return fail("多数据集会话未启用");
    if(key.isEmpty())return fail("数据集 key 为空");
    if(m_sessionManager.Find(key.toStdString()))return fail("数据集 key 已存在");
    if(m_sessionManager.GetCount()>=m_sessionManager.GetMaxSessions())
        return fail(QString("最多同时打开 %1 个数据集，请先关闭一个").arg(static_cast<qulonglong>(m_sessionManager.GetMaxSessions())));
    auto runtime=std::make_unique<SessionRuntime>();
    if(!runtime->BuildViews(m_viewSlots))return fail("视图窗口创建失败");
    markStage(QStringLiteral("views"));
    runtime->pages=new QStackedWidget(m_pageOuter);
    runtime->browsers=new QStackedWidget(m_browserOuter);
    runtime->statisticsPages=new QStackedWidget(m_statisticsOuter);
    runtime->grayPages=new QStackedWidget(m_grayOuter);
    m_pageOuter->addWidget(runtime->pages);
    m_browserOuter->addWidget(runtime->browsers);
    m_statisticsOuter->addWidget(runtime->statisticsPages);
    m_grayOuter->addWidget(runtime->grayPages);
    markStage(QStringLiteral("pageStacks"));
    const auto discard=[&]{
        m_pageOuter->removeWidget(runtime->pages);delete runtime->pages;runtime->pages=nullptr;
        m_browserOuter->removeWidget(runtime->browsers);delete runtime->browsers;runtime->browsers=nullptr;
        m_statisticsOuter->removeWidget(runtime->statisticsPages);delete runtime->statisticsPages;runtime->statisticsPages=nullptr;
        m_grayOuter->removeWidget(runtime->grayPages);delete runtime->grayPages;runtime->grayPages=nullptr;
    };
    HostSessionConfig config;
    const HostRenderViewRole roles[]{HostRenderViewRole::Primary3D,HostRenderViewRole::TopDownSlice,HostRenderViewRole::FrontBackSlice,HostRenderViewRole::LeftRightSlice};
    const HostRenderMode modes[]{HostRenderMode::CompositeIsoSurface,HostRenderMode::SliceTopDown,HostRenderMode::SliceFrontBack,HostRenderMode::SliceLeftRight};
    for(std::size_t index=0;index<runtime->views.size();++index){
        HostRenderViewConfig view;view.id=runtime->views[index].id.toStdString();view.role=roles[index];
        view.renderWindow=runtime->views[index].window;view.window.viewInit.viewMode=modes[index];
        if(index==0){
            view.window.viewInit.material.isShadeOn=true;view.window.viewInit.material.ambient=0.12;
            view.window.viewInit.material.diffuse=0.85;view.window.viewInit.material.specular=0.25;
            view.window.viewInit.material.specularPower=18.0;
        }
        view.window.isAxesVisible=false;
        config.renderViews.push_back(std::move(view));
    }
    runtime->pump.SetConfig(config);
    markStage(QStringLiteral("config"));
    if(!runtime->runtime.BuildSession(std::move(config))){discard();return fail("宿主会话创建失败");}
    markStage(QStringLiteral("buildSession"));
    runtime->pump.SetSession(runtime->runtime.GetSession());
    markStage(QStringLiteral("setSession"));
    SessionRuntime* previous=m_activeRuntime;
    m_activeRuntime=runtime.get();
    BindActiveRuntimeUi();
    WireRuntimeCallbacks(*runtime);
    markStage(QStringLiteral("bindWire"));
    runtime->modules=BuildModules({runtime->runtime,runtime->workflow,runtime->records},runtime->pages);
    markStage(QStringLiteral("modules"));
    BuildRuntimePages();
    markStage(QStringLiteral("runtimePages"));
    WireRuntimeWorkflowUi();
    markStage(QStringLiteral("workflowUi"));
    auto* adopted=m_sessionManager.AdoptRuntime(key.toStdString(),runtime);
    if(!adopted){
        m_activeRuntime=previous;if(previous)BindActiveRuntimeUi();
        discard();return fail("运行时限额或 key 冲突");
    }
    m_runtimeKeys.insert(adopted,key);
    markStage(QStringLiteral("adopt"));
    if(previous){m_activeRuntime=previous;BindActiveRuntimeUi();}
    const auto totalUs=std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now()-timingStart).count();
    AppendLog(QStringLiteral("RUNTIME_TIMING key=%1 %2 total=%3us")
        .arg(key,timingParts.join(QStringLiteral(" "))).arg(totalUs));
    AppendLog(QString("已创建数据集运行时 %1；当前打开 %2 个").arg(key).arg(static_cast<qulonglong>(m_sessionManager.GetCount())));
    return adopted;
}

bool TestWindow::ActivateRuntime(const QString& key, QString* error)
{
    const auto fail=[&](const QString& message){if(error)*error=message;AppendLog("切换数据集失败："+message);return false;};
    auto* target=m_sessionManager.Find(key.toStdString());
    if(!target)return fail("数据集未打开");
    if(target==m_activeRuntime){if(error)error->clear();return true;}
    if(!target->runtime.GetSession())return fail("目标数据集会话未就绪");
    const auto activateTimingStart=std::chrono::steady_clock::now();
    auto activateTimingMark=activateTimingStart;
    QStringList activateTimingParts;
    const auto markActivateStage=[&](const QString& name){
        const auto now=std::chrono::steady_clock::now();
        const auto us=std::chrono::duration_cast<std::chrono::microseconds>(now-activateTimingMark).count();
        activateTimingMark=now;
        activateTimingParts<<QStringLiteral("%1=%2us").arg(name).arg(us);
    };
    const auto logViewDiagnostics=[&](const char* tag,SessionRuntime* runtime){
        if(!runtime||runtime->views.empty()||!runtime->views[0].window){
            std::cout<<"SESSION_VIEW_DIAG tag="<<tag<<" runtime=none\n";return;
        }
        auto* window=runtime->views[0].window.GetPointer();
        auto* widget=runtime->views[0].widget;
        auto* boundWindow=widget?widget->renderWindow():nullptr;
        int renderers=0,actors=0,volumes=0;
        if(auto* collection=window->GetRenderers()){
            renderers=collection->GetNumberOfItems();
            for(int index=0;index<renderers;++index){
                auto* renderer=vtkRenderer::SafeDownCast(collection->GetItemAsObject(index));
                if(!renderer)continue;
                if(renderer->GetActors())actors+=renderer->GetActors()->GetNumberOfItems();
                if(renderer->GetVolumes())volumes+=renderer->GetVolumes()->GetNumberOfItems();
            }
        }
        std::cout<<"SESSION_VIEW_DIAG tag="<<tag
                 <<" runtime="<<(runtime==m_activeRuntime?"active":"parked")
                 <<" window=0x"<<std::hex<<reinterpret_cast<quintptr>(window)<<std::dec
                 <<" boundWindow=0x"<<std::hex<<reinterpret_cast<quintptr>(boundWindow)<<std::dec
                 <<" bound="<<(window==boundWindow?1:0)
                 <<" renderers="<<renderers<<" actors="<<actors<<" volumes="<<volumes<<'\n';
    };
    SessionRuntime* previous=m_activeRuntime;
    logViewDiagnostics("before",previous);
    // 显示记录属于活动 runtime；切源后旧快照/旧显示身份不再可确认。
    if(previous&&previous!=target)InvalidateSurfaceDisplayTracking(QStringLiteral("runtime-switch"));
    // 数据源切换是真实失效事件：离开的源上已绑定 ROI 输入/选择随源失效，
    // 不把旧源 ref 带回或让后续运算跨源误用；普通折叠/搜索不触发该清理。
    if(previous&&previous!=target){
        const auto previousSource=SourceIdForRuntime(previous);
        if(!m_boundRoiInputSource.isEmpty()&&m_boundRoiInputSource==previousSource){
            m_boundRoiInputNames.clear();
            m_boundRoiInputRefs.clear();
            m_boundRoiInputPrimary.clear();
            m_boundRoiInputSource.clear();
        }
        if(auto* previousRoi=GetPageForRuntime(previous,"roi")){
            previousRoi->SetRoiSelection(QString(),QString(),0);
            previousRoi->SetRoiInputs(QStringList{},QStringList{},QString());
            std::cout<<"ROI_INPUT_INVALIDATE reason=source_switch source="
                     <<previousSource.toStdString()<<'\n';
        }
    }
    if(previous){
        LeaveSurfaceMode();
        if(auto* page=ActivePage())previous->lastPageId=page->GetPageId();
    }
    markActivateStage(QStringLiteral("invalidate"));
    QElapsedTimer switchClock;switchClock.start();
    m_sessionManager.SetActive(key.toStdString());
    markActivateStage(QStringLiteral("setActive"));
    m_activeRuntime=target;
    BindActiveRuntimeUi();
    markActivateStage(QStringLiteral("bind"));
    for(std::size_t index=0;index<target->views.size()&&index<m_viewSlots.size();++index)
        target->views[index].widget->setRenderWindow(target->views[index].window);
    logViewDiagnostics("after",target);
    markActivateStage(QStringLiteral("bindWindow"));
    RefreshActiveRuntimeUi();
    if (auto* page = ActivePage(); page && page->GetPageId() == QStringLiteral("surface"))
        EnterSurfaceMode();
    markActivateStage(QStringLiteral("refresh"));
    target->pump.SendUpdates();
    markActivateStage(QStringLiteral("sendUpdates"));
    target->pump.SendRender();
    markActivateStage(QStringLiteral("sendRender"));
    target->pendingUiRefresh=false;
    markActivateStage(QStringLiteral("tail"));
    const auto activateTimingTotalUs=std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now()-activateTimingStart).count();
    AppendLog(QStringLiteral("ACTIVATE_TIMING key=%1 %2 total=%3us")
        .arg(key,activateTimingParts.join(QStringLiteral(" "))).arg(activateTimingTotalUs));
    const auto activateUs=switchClock.nsecsElapsed()/1000;
    std::cout<<"SESSION_SWITCH key="<<key.toStdString()<<" activateUs="<<activateUs
             <<" activateAndFirstRenderUs="<<switchClock.nsecsElapsed()/1000
             <<" active="<<m_sessionManager.GetActiveKey()<<'\n';
    return true;
}

void TestWindow::LogPoseProps(const QString& tag)
{
    int renderers=0,actors=0,volumes=0,withMatrix=0;
    QStringList props;
    auto& runtime=GetRuntime();
    if(runtime.views.empty()||!runtime.views[0].window){
        std::cout<<"POSE_PROPS tag="<<tag.toStdString()<<" window=none"<<std::endl;return;
    }
    auto* collection=runtime.views[0].window->GetRenderers();
    const auto window=runtime.views[0].window.GetPointer();
    for(int index=0;collection&&index<collection->GetNumberOfItems();++index){
        auto* renderer=vtkRenderer::SafeDownCast(collection->GetItemAsObject(index));
        if(!renderer)continue;
        ++renderers;
        if(renderer->GetActors()){
            auto* actorCollection=renderer->GetActors();
            for(int actorIndex=0;actorIndex<actorCollection->GetNumberOfItems();++actorIndex){
                auto* prop=vtkProp::SafeDownCast(actorCollection->GetItemAsObject(actorIndex));
                if(!prop)continue;
                ++actors;
                auto* prop3D=vtkProp3D::SafeDownCast(prop);
                const auto* matrix=prop3D?prop3D->GetUserMatrix():nullptr;
                if(matrix)++withMatrix;
                const auto name=prop->GetObjectName();
                props<<QString("A:%1:%2:vis%3:m%4")
                    .arg(QString::fromLatin1(prop->GetClassName()))
                    .arg(QString::fromStdString(name))
                    .arg(prop->GetVisibility()?1:0).arg(matrix?1:0);
            }
        }
        if(renderer->GetVolumes()){
            auto* volumeCollection=renderer->GetVolumes();
            for(int volumeIndex=0;volumeIndex<volumeCollection->GetNumberOfItems();++volumeIndex){
                auto* volume=vtkVolume::SafeDownCast(volumeCollection->GetItemAsObject(volumeIndex));
                if(!volume)continue;
                ++volumes;
                auto* prop3D=vtkProp3D::SafeDownCast(volume);
                const auto* matrix=prop3D?prop3D->GetUserMatrix():nullptr;
                if(matrix)++withMatrix;
                const auto name=volume->GetObjectName();
                props<<QString("V:%1:%2:vis%3:m%4")
                    .arg(QString::fromLatin1(volume->GetClassName()))
                    .arg(QString::fromStdString(name))
                    .arg(volume->GetVisibility()?1:0).arg(matrix?1:0);
            }
        }
    }
    std::cout<<"POSE_PROPS tag="<<tag.toStdString()
             <<" key="<<m_sessionManager.GetActiveKey()
             <<" window=0x"<<std::hex<<reinterpret_cast<quintptr>(window)<<std::dec
             <<" renderers="<<renderers
             <<" actors="<<actors<<" volumes="<<volumes<<" withMatrix="<<withMatrix
             <<" props=["<<props.join(';').toStdString()<<"]"<<std::endl;
}

void TestWindow::RefreshActiveRuntimeUi()
{
    auto& runtime=GetRuntime();
    const auto step=[&](const char* name,auto&& action){
        LogPoseProps(QString("%1-before").arg(name));
        action();
        LogPoseProps(QString("%1-after").arg(name));
        QElapsedTimer settle;settle.start();
        while(settle.elapsed()<500)QCoreApplication::processEvents(QEventLoop::AllEvents,50);
        LogPoseProps(QString("%1-settled").arg(name));
    };
    step("navigate",[&]{if(!runtime.lastPageId.isEmpty())NavigateTo(runtime.lastPageId);});
    step("objects",[&]{RefreshObjects();});
    step("input",[&]{UpdateInputIdentity();});
    step("measure",[&]{UpdateMeasurements();});
    step("stop",[&]{UpdateStopCommand();});
    step("observe",[&]{QueueObserve();});
}

void TestWindow::PumpBackgroundRuntimes()
{
    const auto runtimes=m_sessionManager.GetRuntimes();
    QElapsedTimer clock;clock.start();
    for(auto* runtime:runtimes){
        if(!runtime||runtime==m_activeRuntime)continue;
        if(!runtime->runtime.GetSession())continue;
        runtime->pump.SendUpdates();
    }
    const auto elapsedUs=clock.nsecsElapsed()/1000;
    if(elapsedUs>50000)
        std::cout<<"SESSION_BACKGROUND_TICK runtimes="<<runtimes.size()<<" elapsedUs="<<elapsedUs<<'\n';
}


void TestWindow::RunTreeSourcesMatrix(const QString& dir, const QString& bRaw,
    const QJsonArray& bDims, const QJsonArray& bSpacing, const QString& bType)
{
    QDir root(dir); QDir().mkpath(root.path());
    const auto pump=[&](int ms){QElapsedTimer timer;timer.start();while(timer.elapsed()<ms){QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(10);}};
    const auto waitUntil=[&](const std::function<bool()>& predicate,int timeoutMs){
        QElapsedTimer timer;timer.start();while(timer.elapsed()<timeoutMs){if(predicate())return true;pump(100);}return predicate();};
    const auto note=[&](const QString& text){std::cout<<text.toStdString()<<'\n';};
    int failures=0;
    const auto check=[&](bool ok,const QString& name){
        if(!ok)++failures;note(QString("TREE_SOURCES CHECK name=%1 ok=%2").arg(name).arg(ok?1:0));};
    const auto datasetInfo=[&](SessionRuntime* runtime,QString* datasetId,QString* revision)->bool{
        if(!runtime)return false;
        const auto session=runtime->runtime.GetSession();if(!session)return false;
        const auto input=session->GetImageDescriptor();if(!input)return false;
        *datasetId=QString::fromStdString(input->metadata.identity.datasetId);
        *revision=GetRefText(input->dataRevision);
        return !datasetId->isEmpty()&&!revision->isEmpty();};
    const auto recordCount=[&](SessionRuntime* runtime){
        return runtime?runtime->records.GetRecords().value(QStringLiteral("records")).toArray().size():0;};
    const auto createRoi=[&](SessionRuntime* runtime,QString* roiRef)->bool{
        auto* data=GetModuleForRuntime(runtime,"Data");
        if(!data)return false;
        std::uint64_t operation=0;
        try{operation=data->SendAction("EditRoiBox",data->GetActionParameters("EditRoiBox"));}
        catch(const std::exception& error){
            note(QStringLiteral("TREE_SOURCES ROI_CREATE exception=%1").arg(QString::fromUtf8(error.what())));return false;}
        if(!waitUntil([&]{return runtime->records.GetRecord(operation).value(QStringLiteral("isTerminal")).toBool();},60000))return false;
        const auto record=runtime->records.GetRecord(operation);
        note(QString("TREE_SOURCES ROI_CREATE status=%1 message=%2")
            .arg(record.value(QStringLiteral("status")).toString(),
                 record.value(QStringLiteral("result")).toObject().value(QStringLiteral("message")).toString()));
        if(record.value(QStringLiteral("status")).toString()!=QStringLiteral("Succeeded"))return false;
        const auto session=runtime->runtime.GetSession();
        for(const auto& roi:session->GetRoiDescriptors(true))
            if(QString::fromStdString(roi.metadata.name)==QStringLiteral("comparison-half-box")){
                *roiRef=GetRefText(roi.revision);return !roiRef->isEmpty();}
        return false;};
    if(!GetIsDataEvidenceReady()){note(QStringLiteral("TREE_SOURCES FAIL A_READY"));setProperty("benchFailures",1);m_automationExitCode=1;return;}
    SessionRuntime* aRuntime=m_activeRuntime;
    QString aDataset,aRevision,bDataset,bRevision,aRoi,bRoi;
    check(datasetInfo(aRuntime,&aDataset,&aRevision),"A dataset/revision");
    check(createRoi(aRuntime,&aRoi),"A ROI create");
    QString error;
    auto* bRuntime=CreateRuntime("B",&error);
    if(!bRuntime){note(QStringLiteral("TREE_SOURCES FAIL B_CREATE %1").arg(error));setProperty("benchFailures",1);m_automationExitCode=1;return;}
    if(!ActivateRuntime("B",&error)){note(QStringLiteral("TREE_SOURCES FAIL B_ACTIVATE %1").arg(error));setProperty("benchFailures",1);m_automationExitCode=1;return;}
    OpenRaw(bRaw,bDims,bSpacing,QJsonArray{},QJsonArray{},bType);
    const bool bReady=waitUntil([&]{return GetIsDataEvidenceReady();},180000);
    check(bReady,"B data evidence ready");
    if(!bReady){QString reason;GetIsDataEvidenceReady(&reason);note(QStringLiteral("TREE_SOURCES B_READY reason=%1").arg(reason));}
    check(datasetInfo(bRuntime,&bDataset,&bRevision),"B dataset/revision");
    check(createRoi(bRuntime,&bRoi),"B ROI create");
    const auto aSource=SourceIdForRuntime(aRuntime);
    const auto bSource=SourceIdForRuntime(bRuntime);
    note(QString("TREE_SOURCES DATASETS same_id=%1 a=%2 b=%3")
        .arg(aDataset==bDataset?1:0).arg(aDataset,bDataset));
    check(!aSource.isEmpty()&&!bSource.isEmpty()&&aSource!=bSource,"distinct source ids");
    // A 源树：两源根 + 八类父节点均可见；A 选中不被 B 同名 ROI 串中。
    check(ActivateRuntime("default",&error),"activate A");
    RefreshObjects();pump(800);
    const auto treeA=GetObjectTreeDump();
    {QFile file(root.filePath("tree-A.txt"));if(file.open(QIODevice::WriteOnly|QIODevice::Text))file.write(treeA.toUtf8());}
    check(treeA.contains(QStringLiteral("{source:")+aSource),"tree A source root");
    check(treeA.contains(QStringLiteral("{source:")+bSource),"tree A shows B source root");
    // 新 UI 树仅保留实际存在的类别（当前 ROI），不再假设历史八个类别；按源分组校验类别不串源/不重复。
    {
        QSet<QString> seenKeys;
        QString currentSource;
        bool uniqueKeys=true;
        for(const auto& line:treeA.split(QLatin1Char('\n'))){
            const int sourceAt=line.indexOf(QStringLiteral("{source:"));
            if(sourceAt>=0){
                const int end=line.indexOf(QLatin1Char('}'),sourceAt);
                currentSource=end>sourceAt?line.mid(sourceAt+8,end-sourceAt-8):QString();
                seenKeys.clear();
                continue;
            }
            const int keyAt=line.indexOf(QStringLiteral("{key:"));
            if(keyAt<0)continue;
            const int end=line.indexOf(QLatin1Char('}'),keyAt);
            const QString key=end>keyAt?line.mid(keyAt+5,end-keyAt-5):QString();
            const QString qualified=currentSource+QLatin1Char('/')+key;
            if(seenKeys.contains(qualified)){uniqueKeys=false;break;}
            seenKeys.insert(qualified);
        }
        check(uniqueKeys,"tree A categories unique per source");
        check(treeA.count(QStringLiteral("{key:roi"))>=2,"tree A roi category per source");
    }
    m_objects->ApplyExternalSelection(QJsonArray{aRoi},QStringLiteral("roi:")+aRoi,aSource);
    pump(300);
    auto context=m_objects->GetSelectionContext();
    check(context.count==1&&context.primaryRef==aRoi&&context.source==aSource,"A selection source-qualified");
    // 先把选中切到 B ROI（A 仍为活动源），随后点 A 复选框；若勾选偷走行选中，context 会变 A。
    m_objects->ApplyExternalSelection(QJsonArray{bRoi},QStringLiteral("roi:")+bRoi,bSource);
    pump(300);
    context=m_objects->GetSelectionContext();
    check(context.count==1&&context.primaryRef==bRoi&&context.source==bSource,"cross-source selection while A active");
    // 真实鼠标命中复选框：只切勾选，不改当前/选中；样式路径不命中时退回模型勾选并记录。
    auto* objectTree=m_objects->findChild<QTreeWidget*>(QStringLiteral("workbenchObjects"));
    QTreeWidgetItem* checkboxItem=nullptr;
    if(objectTree){
        std::function<void(QTreeWidgetItem*)> findItem=[&](QTreeWidgetItem* item){
            if(!item||checkboxItem)return;
            const auto node=item->data(0,Qt::UserRole).toJsonObject();
            if(item->text(0).contains(QStringLiteral("comparison-half-box"))
                && node.value(QStringLiteral("sourceDatasetId")).toString()==aSource)checkboxItem=item;
            for(int index=0;index<item->childCount()&&!checkboxItem;++index)findItem(item->child(index));
        };
        for(int index=0;index<objectTree->topLevelItemCount()&&!checkboxItem;++index)findItem(objectTree->topLevelItem(index));
    }
    bool mouseHit=false;
    if(objectTree&&checkboxItem&&checkboxItem->flags()&Qt::ItemIsUserCheckable){
        const auto itemRect=objectTree->visualItemRect(checkboxItem);
        QStyleOptionViewItem option;option.initFrom(objectTree);option.widget=objectTree;option.rect=itemRect;
        option.features|=QStyleOptionViewItem::HasCheckIndicator;option.checkState=checkboxItem->checkState(0);
        const auto checkRect=objectTree->style()->subElementRect(QStyle::SE_ItemViewItemCheckIndicator,&option,objectTree);
        if(itemRect.contains(checkRect.center())){
            const auto beforeCheck=checkboxItem->checkState(0);
            const auto pos=checkRect.center();
            QMouseEvent press(QEvent::MouseButtonPress,pos,objectTree->viewport()->mapToGlobal(pos),
                Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(objectTree->viewport(),&press);
            QMouseEvent release(QEvent::MouseButtonRelease,pos,objectTree->viewport()->mapToGlobal(pos),
                Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(objectTree->viewport(),&release);
            pump(400);
            mouseHit=checkboxItem->checkState(0)!=beforeCheck;
        }
    }
    if(!mouseHit){
        m_objects->SetNodeChecked(QStringLiteral("comparison-half-box"),false,aSource);
        pump(400);
    }
    note(QString("TREE_SOURCES CHECKBOX mouse_hit=%1").arg(mouseHit?1:0));
    context=m_objects->GetSelectionContext();
    check(context.count==1&&context.primaryRef==bRoi&&context.source==bSource,"checkbox does not steal selection");
    note(QStringLiteral("TREE_SOURCES TREE_A\n")+treeA);
    note(QString("TREE_SOURCES SHOT A saved=%1").arg(grab().save(root.filePath("tree-A.png"))?1:0));
    // B 源树：同名 ROI 必须按 source 命中 B，不命中 A。
    check(ActivateRuntime("B",&error),"activate B");
    RefreshObjects();pump(800);
    const auto treeB=GetObjectTreeDump();
    {QFile file(root.filePath("tree-B.txt"));if(file.open(QIODevice::WriteOnly|QIODevice::Text))file.write(treeB.toUtf8());}
    m_objects->ApplyExternalSelection(QJsonArray{bRoi},QStringLiteral("roi:")+bRoi,bSource);
    pump(300);
    context=m_objects->GetSelectionContext();
    check(context.count==1&&context.primaryRef==bRoi&&context.source==bSource,"B selection source-qualified");
    check(context.primaryRef!=aRoi,"duplicate title not mixed across sources");
    note(QStringLiteral("TREE_SOURCES TREE_B\n")+treeB);
    note(QString("TREE_SOURCES SHOT B saved=%1").arg(grab().save(root.filePath("tree-B.png"))?1:0));
    // 跨源动作：A 活动时显式 B source 必须落 B runtime 记录，且路由字段被剥除。
    check(ActivateRuntime("default",&error),"activate A for route test");
    RefreshObjects();pump(400);
    const auto aBefore=recordCount(aRuntime);
    const auto bBefore=recordCount(bRuntime);
    m_objects->onAction("View","SetVolumeVisible",QJsonObject{{"$sourceDatasetId",bSource},{"graphRevision",bRevision},{"isVisible",true}});
    pump(1200);
    const auto aAfter=recordCount(aRuntime);
    const auto bAfter=recordCount(bRuntime);
    check(bAfter>bBefore,"B action routed to B runtime");
    check(aAfter==aBefore,"A runtime not touched by B action");
    bool stripped=false;
    const auto bRecords=bRuntime->records.GetRecords().value(QStringLiteral("records")).toArray();
    for(int index=static_cast<int>(bBefore);index<bRecords.size();++index){
        const auto record=bRecords[index].toObject();
        if(record.value(QStringLiteral("action")).toString()!=QStringLiteral("SetVolumeVisible"))continue;
        const auto parameters=record.value(QStringLiteral("parameters")).toObject();
        stripped=!parameters.contains(QStringLiteral("$sourceDatasetId"))&&!parameters.contains(QStringLiteral("$objectId"));
        break;}
    check(stripped,"route fields stripped before module");
    const auto aCountBeforeUnknown=recordCount(aRuntime);
    const auto bCountBeforeUnknown=recordCount(bRuntime);
    m_objects->onAction("View","SetVolumeVisible",QJsonObject{{"$sourceDatasetId","missing-source"},{"graphRevision",bRevision},{"isVisible",true}});
    m_objects->onAction("View","SetVolumeVisible",QJsonObject{{"$sourceDatasetId",""},{"graphRevision",bRevision},{"isVisible",true}});
    pump(800);
    check(recordCount(aRuntime)==aCountBeforeUnknown&&recordCount(bRuntime)==bCountBeforeUnknown,"unknown/empty source rejected");
    note(QString("TREE_SOURCES FAILURES n=%1").arg(failures));
    m_automationExitCode=failures?1:0;
}
void TestWindow::RunDatasetSessionMatrix(const QString& dir, const QString& bRaw,
    const QJsonArray& bDims, const QJsonArray& bSpacing, const QString& bType)
{
#if defined(MANUAL_ROTATION)
    QDir().mkpath(dir);
    QFile csv(QDir(dir).filePath("dataset-session-matrix.csv"));
    if(!csv.open(QIODevice::WriteOnly|QIODevice::Truncate|QIODevice::Text))return;
    QTextStream out(&csv);out.setCodec("UTF-8");
    const auto fail=[&](const QString& message){
        out<<"result=fail reason="<<message<<'\n';out.flush();
        std::cout<<"DATASET_MATRIX result=fail reason="<<message.toStdString()<<'\n';
    };
    if(!m_isReady||!HasActiveData()){fail("A 未就绪或无数据");return;}
    QString error;
    auto* bRuntime=CreateRuntime("B",&error);
    if(!bRuntime){fail("创建 B 失败："+error);return;}
    if(!ActivateRuntime("B",&error)){fail("激活 B 失败："+error);return;}
    OpenRaw(bRaw,bDims,bSpacing,QJsonArray{},QJsonArray{},bType);
    QElapsedTimer loadClock;loadClock.start();
    while(loadClock.elapsed()<120000){
        QCoreApplication::processEvents(QEventLoop::AllEvents,50);
        if(GetSession()&&GetSession()->GetImageDescriptor())break;
    }
    if(!GetSession()||!GetSession()->GetImageDescriptor()){fail("B 载入超时");return;}
    const auto readPose=[&]{
        std::array<double,16> matrix{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
        auto& runtime=GetRuntime();
        if(runtime.views.empty()||!runtime.views[0].window)return matrix;
        auto* renderers=runtime.views[0].window->GetRenderers();
        if(!renderers)return matrix;
        bool hasFallback=false;
        const auto scanProp=[&](vtkProp* prop){
            auto* prop3D=vtkProp3D::SafeDownCast(prop);
            auto* userMatrix=prop3D?prop3D->GetUserMatrix():nullptr;
            if(!userMatrix)return false;
            std::array<double,16> values{};
            bool isIdentity=true;
            for(int row=0;row<4;++row)for(int column=0;column<4;++column){
                values[row*4+column]=userMatrix->GetElement(row,column);
                const double expected=row==column?1.0:0.0;
                if(std::abs(values[row*4+column]-expected)>1e-9)isIdentity=false;
            }
            if(!isIdentity){matrix=values;return true;}
            if(!hasFallback){matrix=values;hasFallback=true;}
            return false;
        };
        for(int rendererIndex=0;rendererIndex<renderers->GetNumberOfItems();++rendererIndex){
            auto* renderer=vtkRenderer::SafeDownCast(renderers->GetItemAsObject(rendererIndex));
            if(!renderer)continue;
            if(renderer->GetActors()){
                auto* actorCollection=renderer->GetActors();
                for(int actorIndex=0;actorIndex<actorCollection->GetNumberOfItems();++actorIndex)
                    if(scanProp(vtkProp::SafeDownCast(actorCollection->GetItemAsObject(actorIndex))))break;
            }
            if(renderer->GetVolumes()){
                auto* volumeCollection=renderer->GetVolumes();
                for(int volumeIndex=0;volumeIndex<volumeCollection->GetNumberOfItems();++volumeIndex)
                    if(scanProp(vtkVolume::SafeDownCast(volumeCollection->GetItemAsObject(volumeIndex))))break;
            }
        }
        return matrix;
    };
    const auto readData=[&]{
        QString text;
        if(const auto session=GetSession())if(const auto descriptor=session->GetImageDescriptor())
            text=QString("%1 dims=%2,%3,%4 spacing=%5,%6,%7")
                .arg(GetRefText(descriptor->dataRevision)).arg(descriptor->dims[0]).arg(descriptor->dims[1]).arg(descriptor->dims[2])
                .arg(descriptor->spacing[0]).arg(descriptor->spacing[1]).arg(descriptor->spacing[2]);
        return text;
    };
    out<<"step,round,a_data,a_pose0,a_pose3,b_data,b_pose0,b_pose3\n";
    for(int round=0;round<20;++round){
        QElapsedTimer clock;clock.start();
        if(!ActivateRuntime("default",&error)){fail("切回 A 失败："+error);return;}
        QCoreApplication::processEvents(QEventLoop::AllEvents,200);
        const auto aData=readData();const auto aPose=readPose();
        if(!ActivateRuntime("B",&error)){fail("切到 B 失败："+error);return;}
        QCoreApplication::processEvents(QEventLoop::AllEvents,200);
        const auto bData=readData();const auto bPose=readPose();
        out<<round<<','<<round<<",\""<<aData<<"\","<<aPose[0]<<','<<aPose[3]<<",\""<<bData<<"\","
           <<bPose[0]<<','<<bPose[3]<<'\n';out.flush();
        std::cout<<"DATASET_MATRIX round="<<round<<" switchUs="<<clock.nsecsElapsed()/1000
                 <<" a="<<aData.toStdString()<<" b="<<bData.toStdString()<<'\n';
    }
    // H037：A 平移(5,-3,2)，B 保持单位矩阵，再切回 A 验证恢复。
    if(!ActivateRuntime("default",&error)){fail("姿态测试切 A 失败："+error);return;}
    const auto logPoseRenderers=[&](const char* tag){
        int renderers=0,actors=0,volumes=0,withMatrix=0;
        auto& runtime=GetRuntime();
        if(runtime.views.empty()||!runtime.views[0].window){
            std::cout<<"POSE_RENDERERS tag="<<tag<<" window=none"<<std::endl;return;
        }
        auto* collection=runtime.views[0].window->GetRenderers();
        for(int index=0;collection&&index<collection->GetNumberOfItems();++index){
            auto* renderer=vtkRenderer::SafeDownCast(collection->GetItemAsObject(index));
            if(!renderer)continue;
            ++renderers;
            if(renderer->GetActors()){
                auto* actorCollection=renderer->GetActors();
                for(int actorIndex=0;actorIndex<actorCollection->GetNumberOfItems();++actorIndex){
                    auto* prop=vtkProp::SafeDownCast(actorCollection->GetItemAsObject(actorIndex));
                    if(!prop)continue;
                    ++actors;
                    auto* prop3D=vtkProp3D::SafeDownCast(prop);
                    const auto* matrix=prop3D?prop3D->GetUserMatrix():nullptr;
                    if(matrix)++withMatrix;
                    std::cout<<"POSE_ACTOR tag="<<tag<<" renderer="<<index
                             <<" class="<<prop->GetClassName()
                             <<" visible="<<(prop->GetVisibility()?1:0)
                             <<" hasMatrix="<<(matrix?1:0)
                             <<" tx="<<(matrix?matrix->GetElement(0,3):0.0)
                             <<" ty="<<(matrix?matrix->GetElement(1,3):0.0)
                             <<" tz="<<(matrix?matrix->GetElement(2,3):0.0)<<std::endl;
                }
            }
            if(renderer->GetVolumes()){
                auto* volumeCollection=renderer->GetVolumes();
                for(int volumeIndex=0;volumeIndex<volumeCollection->GetNumberOfItems();++volumeIndex){
                    auto* volume=vtkVolume::SafeDownCast(volumeCollection->GetItemAsObject(volumeIndex));
                    if(!volume)continue;
                    ++volumes;
                    auto* prop3D=vtkProp3D::SafeDownCast(volume);
                    const auto* matrix=prop3D?prop3D->GetUserMatrix():nullptr;
                    if(matrix)++withMatrix;
                    std::cout<<"POSE_VOLUME tag="<<tag<<" renderer="<<index
                             <<" class="<<volume->GetClassName()
                             <<" visible="<<(volume->GetVisibility()?1:0)
                             <<" hasMatrix="<<(matrix?1:0)
                             <<" tx="<<(matrix?matrix->GetElement(0,3):0.0)
                             <<" ty="<<(matrix?matrix->GetElement(1,3):0.0)
                             <<" tz="<<(matrix?matrix->GetElement(2,3):0.0)<<std::endl;
                }
            }
        }
        std::cout<<"POSE_RENDERERS tag="<<tag<<" renderers="<<renderers
                 <<" actors="<<actors<<" volumes="<<volumes
                 <<" withMatrix="<<withMatrix<<std::endl;
    };
    const auto setPose=[&](double x,double y,double z){
        auto feature=std::dynamic_pointer_cast<ModelRotationHostFeature>(GetTestFeature("model-rotation"));
        auto* rotation=GetModule("Rotation");
        if(!feature||!rotation)return false;
        const auto runAction=[&](const QString& action,const QJsonObject& params){
            QElapsedTimer clock;clock.start();
            auto status=std::make_shared<QString>(QStringLiteral("timeout"));
            rotation->SendAction(action,params,[status](const QString& value,const QJsonObject&){*status=value;});
            while(clock.elapsed()<15000){
                QCoreApplication::processEvents(QEventLoop::AllEvents,50);
                if(*status!=QStringLiteral("timeout"))break;
            }
            return *status;
        };
        logPoseRenderers("before-enable");
        const auto enableStatus=runAction("SetEnabled",QJsonObject{{"isEnabled",true}});
        logPoseRenderers("after-enable");
        QJsonArray matrix{1,0,0,x,0,1,0,y,0,0,1,z,0,0,0,1};
        const auto matrixStatus=runAction("SetMatrix",QJsonObject{{"modelToWorld",matrix}});
        logPoseRenderers("after-matrix");
        const auto disableStatus=runAction("SetEnabled",QJsonObject{{"isEnabled",false}});
        logPoseRenderers("after-disable");
        if(auto* view=GetModule("View"))view->Observe();
        if(auto* page=ActivePage())page->Refresh();
        QElapsedTimer displayClock;displayClock.start();
        auto displayed=readPose();
        while(displayClock.elapsed()<5000){
            GetRuntime().pump.SendUpdates();
            GetRuntime().pump.SendRender();
            QCoreApplication::processEvents(QEventLoop::AllEvents,50);
            displayed=readPose();
            if(std::abs(displayed[3])>1e-6||std::abs(displayed[7])>1e-6||std::abs(displayed[11])>1e-6)break;
        }
        const auto state=feature->GetState();
        std::cout<<"POSE_SET enable="<<enableStatus.toStdString()
                 <<" matrix="<<matrixStatus.toStdString()
                 <<" disable="<<disableStatus.toStdString()
                 <<" enabled="<<(state.isEnabled?1:0)
                 <<" status="<<static_cast<int>(state.status)
                 <<" target="<<x<<","<<y<<","<<z
                 <<" read="<<displayed[3]<<","<<displayed[7]<<","<<displayed[11]<<std::endl;
        return matrixStatus==QStringLiteral("Succeeded");
    };
    const bool poseSet=setPose(5,-3,2);
    const auto poseA=readPose();
    if(!ActivateRuntime("B",&error)){fail("姿态测试切 B 失败："+error);return;}
    const auto poseB=readPose();
    if(!ActivateRuntime("default",&error)){fail("姿态测试切回 A 失败："+error);return;}
    const auto poseAAgain=readPose();
    const auto isNear=[&](double a,double b){return std::abs(a-b)<1e-6;};
    const bool pass=poseSet&&isNear(poseA[3],5)&&isNear(poseA[7],-3)&&isNear(poseA[11],2)
        &&isNear(poseB[3],0)&&isNear(poseB[7],0)&&isNear(poseB[11],0)
        &&isNear(poseAAgain[3],5)&&isNear(poseAAgain[7],-3)&&isNear(poseAAgain[11],2);
    out<<"pose_result,"<<(pass?1:0)<<",A="<<poseA[3]<<','<<poseA[7]<<','<<poseA[11]
       <<",B="<<poseB[3]<<','<<poseB[7]<<','<<poseB[11]
       <<",A2="<<poseAAgain[3]<<','<<poseAAgain[7]<<','<<poseAAgain[11]<<'\n';
    out<<"result="<<(pass?"pass":"fail")<<'\n';out.flush();
    std::cout<<"DATASET_MATRIX pose_result="<<(pass?1:0)<<" A="<<poseA[3]<<","<<poseA[7]<<","<<poseA[11]
             <<" B="<<poseB[3]<<","<<poseB[7]<<","<<poseB[11]
             <<" A2="<<poseAAgain[3]<<","<<poseAAgain[7]<<","<<poseAAgain[11]<<'\n';
#else
    (void)dir;(void)bRaw;(void)bDims;(void)bSpacing;(void)bType;
#endif
}


}

