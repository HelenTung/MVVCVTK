// 测试用途：启动功能自动化测试，执行默认回归或指定 JSON 用例并导出记录。
#include "../../VtkTestDiagnostics.h"
#include "App/TestWindow.h"
#include "App/PrototypePages.h"
#include "Support/AlignedMenuStyle.h"
#include "Support/WorkbenchStyle.h"
#include "Support/UiText.h"
#include "Support/PrototypePage.h"
#include "Data/RoiTypes.h"
#include "TestCaseRunner.h"
#include "UiChainSimTests.h"
#include "RecordWriterStress.h"
#if defined(MANUAL_GAP)
#include "GapReportTests.h"
#endif
#include "ReportWorkflowTests.h"
#include "ReportLargeTests.h"
#include "Stage15_3VgmaxTests.h"
#include "Stage15_5UserFixTests.h"
#include <QApplication>
#include <QAbstractButton>
#include <QLabel>
#include <QSettings>
#include <QTemporaryDir>
#include <QDir>
#include <QCommandLineParser>
#include <QSurfaceFormat>
#include <QStyleFactory>
#include <QMetaObject>
#include <QVTKOpenGLNativeWidget.h>
#include <iostream>
#include <memory>
#include <climits>
#include <cstring>
#include <string>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {
#ifdef Q_OS_WIN
struct DesktopHandle {
    HDESK value=nullptr;
    ~DesktopHandle(){if(value)CloseDesktop(value);}
};
int RunOnBackgroundDesktop()
{
    auto name=L"MVVCVTK-QtTest-"+std::to_wstring(GetCurrentProcessId());
    DesktopHandle desktop{CreateDesktopW(name.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr)};
    if(!desktop.value){std::cerr<<"Cannot create Qt test desktop: "<<GetLastError()<<std::endl;return 2;}
    wchar_t image[32768]{};const auto length=GetModuleFileNameW(nullptr,image,32768);
    if(!length || length>=32768){std::cerr<<"Cannot resolve Qt test executable."<<std::endl;return 2;}
    auto command=std::wstring(GetCommandLineW())+L" --background-child="+name;
    STARTUPINFOW startup{};startup.cb=sizeof(startup);startup.lpDesktop=name.data();
    startup.dwFlags=STARTF_USESTDHANDLES;startup.hStdInput=GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE);startup.hStdError=GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION child{};
    // 在加载 Qt/VTK 前指定子进程桌面；不切换用户当前显示的桌面。
    if(!CreateProcessW(image,command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child)){
        std::cerr<<"Cannot launch background Qt test: "<<GetLastError()<<std::endl;return 2;
    }
    CloseHandle(child.hThread);
    std::cout<<"BACKGROUND_DESKTOP: MVVCVTK-QtTest-"<<GetCurrentProcessId()<<" child="<<child.dwProcessId<<std::endl;
    DWORD result=2;
    if(WaitForSingleObject(child.hProcess,INFINITE)==WAIT_OBJECT_0)GetExitCodeProcess(child.hProcess,&result);
    else{TerminateProcess(child.hProcess,2);WaitForSingleObject(child.hProcess,5000);}
    CloseHandle(child.hProcess);
    return static_cast<int>(result);
}
bool IsBackgroundDesktop(const std::string& token)
{
    const std::wstring expected(token.begin(),token.end());wchar_t actual[256]{};DWORD size=0;
    return expected.rfind(L"MVVCVTK-QtTest-",0)==0
        && GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,actual,sizeof(actual),&size)
        && expected==actual;
}
#endif
}

static void CheckRoiWorkbenchPreferences(QApplication& app)
{
    QTemporaryDir profiles;
    if (!profiles.isValid()) throw std::runtime_error("Cannot create isolated ROI configurations");

    const auto pageFor = [&](const QString& profile) {
        app.setProperty("workbenchLayoutPath", profiles.filePath(profile));
        return std::unique_ptr<Manual::PrototypePage>(Manual::BuildPrototypePage("roi", nullptr));
    };
    const auto button = [](const Manual::PrototypePage& page, const char* name) {
        auto* control = page.findChild<QAbstractButton*>(QString::fromLatin1(name));
        if (!control) throw std::runtime_error(name);
        return control;
    };

    auto first = pageFor("first.ini");
    button(*first, "roi-tier-intermediate")->click();
    QSettings persisted(profiles.filePath("first.ini"), QSettings::IniFormat);
    persisted.sync();
    if (!button(*first, "roi-tier-intermediate")->isChecked()
        || persisted.value("roi/tier").toString() != "intermediate")
        throw std::runtime_error("ROI tier did not persist to the workbench configuration");

    auto second = pageFor("second.ini");
    if (!button(*second, "roi-tier-basic")->isChecked())
        throw std::runtime_error("ROI tier leaked across independent workbench configurations");

    first = pageFor("first.ini");
    auto* sphere = button(*first, "roi-mode-shape-Sphere");
    if (!button(*first, "roi-tier-intermediate")->isChecked() || sphere->property("tierVisible").toBool())
        throw std::runtime_error("ROI tier was not restored from the original configuration");
    sphere->click();
    if (!button(*first, "roi-tier-basic")->isChecked() || !sphere->isChecked()
        || !sphere->property("tierVisible").toBool())
        throw std::runtime_error("Explicit Sphere selection was replaced during ROI tier normalization");
    persisted.sync();
    std::cout << "ROI_WORKBENCH_PREFERENCES passed\n";
}

static void CheckRoiInputSummary(QApplication& app)
{
    QTemporaryDir profiles;
    if (!profiles.isValid()) throw std::runtime_error("Cannot create isolated ROI configurations");
    app.setProperty("workbenchLayoutPath", profiles.filePath("roi-input-summary.ini"));
    std::unique_ptr<Manual::PrototypePage> page(Manual::BuildPrototypePage("roi", nullptr));
    if (!page) throw std::runtime_error("ROI page was not built");
    const auto summary = [&]() -> QString {
        auto* label = page->findChild<QLabel*>(QStringLiteral("roi-op-input-summary"));
        if (!label) throw std::runtime_error("roi-op-input-summary label is missing");
        return label->text();
    };
    const auto require = [](const bool condition, const char* text) {
        if (!condition) throw std::runtime_error(text);
    };
    require(summary().isEmpty(), "empty ROI input summary must be blank");
    page->SetRoiInputs({ QStringLiteral("区域 1"), QStringLiteral("区域 2") },
        { QStringLiteral("roi:1"), QStringLiteral("roi:2") }, QStringLiteral("roi:1"));
    require(summary() == QStringLiteral("输入：区域 1（主）、区域 2"),
        "primary ROI input summary mismatch");
    page->SetRoiInputs({ QStringLiteral("区域 1") }, { QStringLiteral("roi:1") }, QString());
    require(summary() == QStringLiteral("输入：区域 1（未指定主 ROI）"),
        "single ROI input summary mismatch");
    page->SetRoiInputs({}, {}, {});
    require(summary().isEmpty(), "cleared ROI input summary did not reset");
    std::cout << "ROI_INPUT_SUMMARY passed (unset, primary, single, clear)\n";
}

static int RunWorkbench(int argc, char* argv[]);

int main(int argc, char* argv[])
{
    // 纯文本映射不需要QApplication、窗口或GL上下文。
    for(int i=1;i<argc;++i)if(std::strcmp(argv[i],"--roi-ui-text-only")==0){
        try{
            for(int code=1;code<=int(RoiError::DeadlineExceeded);++code){
                const auto reason=Manual::GetRoiErrorText(code);
                if(reason.isEmpty() || reason.contains("未知"))throw std::runtime_error("RoiError lacks a concrete UI reason");
                QJsonObject record{{"module","Roi"},{"action","AdaptivePolygon"},{"status","Failed"},{"isTerminal",true},{"result",QJsonObject{{"error",code}}}};
                if(!Manual::GetFlowText(record,false).contains(reason))throw std::runtime_error("integer-only ROI error missing from normal feedback");
            }
            if(!Manual::GetRoiErrorText(0).isEmpty() || !Manual::GetRoiErrorText(255).contains("255"))throw std::runtime_error("ROI success/unknown mapping is misleading");
            std::cout<<"RoiUiText: 13 error mappings, success and unknown passed\n";return 0;
        }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
    }
    // 并发记录分发压力：同样不需要 QApplication，只用 QtCore 与记录写入器。
    for(int i=1;i<argc;++i)if(std::strcmp(argv[i],"--record-writer-stress")==0){
        try{return Manual::RunRecordWriterStress();}
        catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
    }
    // 回调重入契约：onChanged 内查询/新增/StopPending 不持锁死锁，终态身份稳定。
    for(int i=1;i<argc;++i)if(std::strcmp(argv[i],"--record-writer-reentry")==0){
        try{return Manual::RunRecordWriterReentry();}
        catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
    }
    // 渐进显示增量合并：只命中同一 requestId 的成功 Surface 终态记录。
    for(int i=1;i<argc;++i)if(std::strcmp(argv[i],"--record-writer-surface-sync")==0){
        try{return Manual::RunRecordWriterSurfaceSync();}
        catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
    }
    bool background=false;std::string childDesktop;
    for(int i=1;i<argc;++i){
        background=background || std::strcmp(argv[i],"--background")==0;
        const std::string arg=argv[i];const std::string prefix="--background-child=";
        if(arg.rfind(prefix,0)==0)childDesktop=arg.substr(prefix.size());
    }
    if(background){
#ifdef Q_OS_WIN
        if(childDesktop.empty())return RunOnBackgroundDesktop();
        if(!IsBackgroundDesktop(childDesktop)){std::cerr<<"Qt test desktop isolation mismatch."<<std::endl;return 2;}
        std::cout<<"BACKGROUND_CHILD_DESKTOP: "<<childDesktop<<std::endl;
#else
        std::cerr<<"Background Qt tests require Windows desktop isolation."<<std::endl;return 2;
#endif
    }else if(!childDesktop.empty()){std::cerr<<"Background child requires desktop isolation."<<std::endl;return 2;}
    return TestSupport::RunWithVtkDiagnostics([&] { return RunWorkbench(argc, argv); });
}

static int RunWorkbench(int argc, char* argv[])
{
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
    // 自动化不弹原生文件对话框，控件级回归才能从测试进程接管浏览选择。
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
    auto format = QVTKOpenGLNativeWidget::defaultFormat(); format.setSamples(0); format.setAlphaBufferSize(8);
    QSurfaceFormat::setDefaultFormat(format);
    QApplication app(argc, argv);
    // 与 QtFeatureManual 同一字体与菜单代理链：菜单项矢量绘制/对齐必须先在
    // setStyleSheet 之前装为基样式，否则 QStyleSheetStyle 会绕过代理。
    app.setFont(Manual::GetWorkbenchFont());
    QStyle* menuBaseStyle = QStyleFactory::create(app.style()->objectName());
    if (!menuBaseStyle) {
        menuBaseStyle = QStyleFactory::create(QStringLiteral("Fusion"));
    }
    if (menuBaseStyle) {
        app.setStyle(new Manual::AlignedMenuProxyStyle(menuBaseStyle));
    } else {
        app.setStyle(new Manual::AlignedMenuProxyStyle());
    }
    app.setStyleSheet(Manual::GetWorkbenchStyle());
    Manual::InstallWorkbenchWindowTheme();
    QCommandLineParser parser;
    parser.setApplicationDescription("功能自动化测试；默认执行合成数据、界面分派和生命周期回归。");
    parser.addHelpOption();
    parser.addOption({"case", "执行指定的 JSON 用例文件", "path"});
    parser.addOption({"record", "导出自动化操作记录", "path"});
    parser.addOption({"roi-workbench-preferences", "Check profile-scoped ROI tiers and explicit shape selection"});
    parser.addOption({"roi-input-summary", "Check ROI operation input summary binding, primary marker and reset"});
    parser.addOption({"capture-consistency-only", "仅验证四视图整组截图的绑定切换、重拍和保存失败"});
    parser.addOption({"capture-output", "四视图截图守卫的输出根目录，每次保留独立 attempt", "path"});
    parser.addOption({"report-spatial-only", "仅复跑完整 CSV 的空间配对阶段"});
    parser.addOption({"report-csv", "复用已保存的完整 CSV 验证生产配对", "path"});
    parser.addOption({"volume-mode-pixels", "验证显示页切换体渲染后的实际三维像素"});
    parser.addOption({"ui-dataset-sessions", "验证正式 UI 导入、切换与关闭独立数据集"});
    parser.addOption({"stage15-4-wave1", "验证 Stage-15.4 Wave 1 导入去页与 ROI 安全切档/离页"});
    parser.addOption({"stage15-4-vgmax", "验证 Stage-15.4 Wave 3 全专项 UI/VTK 回归"});
    parser.addOption({"stage15-4-vgmax-output", "Stage-15.4 Wave 3 回归输出目录", "path"});
    parser.addOption({"stage15-4-screenshots", "采集 Stage-15.4 的 1920×1080 具名截图", "dir"});
    parser.addOption({"stage15-4-screenshots-hidpi", "采集 Stage-15.4 的 1280×800@125% 具名截图", "dir"});
    parser.addOption({"stage15-4-real-bottle", "在真实瓶体 RAW 上运行 Stage-15.4 闭环", "dir"});
    parser.addOption({"stage15-4-real-bottle-input", "真实瓶体 RAW 路径", "path"});
    parser.addOption({"stage15-5-user-fixes", "Stage-15.5 用户修复外置自动化（T1–T11）"});
    parser.addOption({"stage15-5-output", "Stage-15.5 截图与 JSON 报告输出目录", "path"});
    parser.addOption({"stage15-5-raw", "Stage-15.5 真瓶 RAW 路径；缺省时真瓶用例记 BLOCKED", "path"});
    parser.addOption({"stage15-5-hidpi", "按 125% 缩放采集 Stage-15.5 近景截图"});
    parser.addOption({"remediation3h-ui", "执行 Stage 2C 报告/导入/TIFF/裁切/表面显示 UI 回归"});
    parser.addOption({"remediation3h-output", "Stage 2C UI 回归输出目录", "path"});
    parser.addOption({"part-opacity-intent", "验证零件预览与主三维显隐请求的终态顺序"});
    parser.addOption({"part-catalog-pedal", "在真实 pedal RAW 上运行大目录回归", "path"});
    parser.addOption({"wall-pedal", "在真实 pedal RAW 上验证默认测厚和 owner tick 耗时", "path"});
    parser.addOption({"wall-workflow", "验证壁厚样本定位同步移动三向切片游标"});
    parser.addOption({"reports-only", "仅执行独立报告导入、比较、分页与选择回归，不创建业务会话"});
    parser.addOption({"gap-report-contract", "仅验证孔隙边界/混合报告、历史分页身份与 CSV 单元格，不创建旧工作台窗口"});
    parser.addOption({"gap-report-real-input", "孔隙报告契约使用的真实 32^3 float32 输入", "path"});
    parser.addOption({"gap-report-real-spacing", "真实输入的等距体素间距 mm（必须与数据契约一致）", "mm"});
    parser.addOption({"gap-report-real-iso", "真实输入的绝对 ISO 阈值", "value"});
    parser.addOption({"gap-report-real-background", "真实输入使用的背景灰度均值", "value"});
    parser.addOption({"gap-report-real-material", "真实输入使用的材料灰度均值", "value"});
    parser.addOption({"layout-config", "自动化独立布局配置文件", "path"});
    parser.addOption({"background", "在独立后台桌面运行实际 Qt/VTK 窗口，不显示在用户桌面"});
    parser.addOption({"background-child", "内部测试子进程桌面标识", "name"});
    parser.addOption({"memory-budget-mib", "算法工作集上限（MiB），0 为不启用估算工作集硬限额", "MiB", "0"});
    parser.addOption({"ui-chain-sim", "Batch 17 前台实操前全链路全尺寸 CT 程序化模拟（pedal/pocketwatch）", "leg"});
    parser.addOption({"ui-chain-sim-output", "UI 链模拟结构化 CSV/JSON 输出目录", "dir"});
    parser.addOption({"ui-chain-sim-console", "UI 链模拟进程 stdout 重定向文件（读取 Feature 直接日志）", "file"});
    parser.addOption({"ui-chain-sim-phases", "仅执行指定阶段（逗号分隔；开发用，最终验收不传）", "list"});
    parser.addOption({"ui-chain-sim-fresh", "截断旧 CSV/JSON 后开始（正式双卷终跑第一条腿使用）"});
    parser.addOption({"vgmax-stage15-3-tests", "Stage-15.3 VGMAX UI 回归（导入弹窗/扩展点/裁切微调）"});
    parser.addOption({"vgmax-stage15-3-output", "Stage-15.3 VGMAX UI 回归输出目录", "path"});
    parser.process(app);
    bool valid = false; const auto budget = parser.value("memory-budget-mib").toULongLong(&valid);
    if (!valid) parser.showHelp(2);
    try {
    if (parser.isSet("roi-workbench-preferences")) { CheckRoiWorkbenchPreferences(app); return 0; }
    if (parser.isSet("roi-input-summary")) { CheckRoiInputSummary(app); return 0; }
    if(parser.isSet("report-csv")){Manual::CheckSavedReportComparisons(parser.value("report-csv"),parser.isSet("report-spatial-only"));return 0;}
    if(parser.isSet("reports-only")){Manual::CheckImportFooterGate();Manual::CheckReportWorkflow();return 0;}
#if defined(MANUAL_GAP)
    if(parser.isSet("gap-report-contract")){
        Manual::GapRealReportInput real;
        real.path=parser.value("gap-report-real-input");
        const auto readNumber=[&](const char* name,double& value) {
            if(!parser.isSet(name)) return true;
            bool valid=false;value=parser.value(name).toDouble(&valid);
            if(!valid){std::cerr<<"invalid numeric value for --"<<name<<std::endl;return false;}
            return true;
        };
        if(!readNumber("gap-report-real-spacing",real.spacingMM)
            || !readNumber("gap-report-real-iso",real.isoValue)
            || !readNumber("gap-report-real-background",real.backgroundMean)
            || !readNumber("gap-report-real-material",real.materialMean)) return 2;
        real.spacingProvided=parser.isSet("gap-report-real-spacing");
        real.isoProvided=parser.isSet("gap-report-real-iso");
        real.backgroundProvided=parser.isSet("gap-report-real-background");
        real.materialProvided=parser.isSet("gap-report-real-material");
        Manual::CheckGapBoundaryReport(real);
        return 0;
    }
#endif
    QTemporaryDir layoutDirectory(QDir::tempPath()+"/qt-workbench-XXXXXX");
    if(!layoutDirectory.isValid())throw std::runtime_error("cannot isolate workbench layout");
    app.setProperty("workbenchLayoutPath",parser.isSet("layout-config")?parser.value("layout-config"):layoutDirectory.filePath("layout.ini"));
    app.setProperty("measureUiResponsiveness",true);
    app.setProperty("measureWallPublication", parser.isSet("wall-pedal"));
    Manual::TestWindow window(budget);
    window.setWindowTitle("功能自动化测试");
    if(parser.isSet("background")){window.setAttribute(Qt::WA_ShowWithoutActivating,true);window.setWindowFlag(Qt::WindowDoesNotAcceptFocus,true);window.setWindowFlag(Qt::WindowTransparentForInput,true);}
    window.show();
    QMetaObject::invokeMethod(&window, [&] {
        if (parser.isSet("wall-pedal")) {
            app.setQuitOnLastWindowClosed(false);
            app.exit(Manual::CheckPedalWall(window, parser.value("wall-pedal")));
            return;
        }
        if (parser.isSet("ui-chain-sim")) {
            app.setQuitOnLastWindowClosed(false);
            const auto phases = parser.value("ui-chain-sim-phases")
                .split(',', Qt::SkipEmptyParts);
            app.exit(Manual::RunUiChainSim(window, parser.value("ui-chain-sim"),
                parser.value("ui-chain-sim-output"), parser.value("ui-chain-sim-console"), phases,
                parser.isSet("ui-chain-sim-fresh")));
            return;
        }
        if (parser.isSet("volume-mode-pixels")) {
            app.setQuitOnLastWindowClosed(false);
            app.exit(Manual::CheckVolumeModePixels(window));
            return;
        }
#if defined(MANUAL_WALL)
        if (parser.isSet("wall-workflow")) {
            app.setQuitOnLastWindowClosed(false);
            QTemporaryDir wallDirectory(QDir::tempPath()+"/qt-wall-workflow-XXXXXX");
            if(!wallDirectory.isValid()){std::cerr<<"cannot isolate wall workflow fixture"<<std::endl;app.exit(2);return;}
            app.exit(Manual::RunWallWorkflow(window,wallDirectory.path()));
            return;
        }
#endif
        if (parser.isSet("part-opacity-intent") || parser.isSet("part-catalog-pedal")) {
            app.setQuitOnLastWindowClosed(false);
            app.exit(Manual::CheckPartOpacityIntent(window, parser.value("part-catalog-pedal")));
            return;
        }
        if (parser.isSet("ui-dataset-sessions")) {
            app.setQuitOnLastWindowClosed(false);
            app.exit(Manual::CheckUiDatasetSessions(window));
            return;
        }
        if (parser.isSet("stage15-4-wave1")) {
            app.setQuitOnLastWindowClosed(false);
            app.exit(Manual::CheckStage15_4Wave1(window));
            return;
        }
        if (parser.isSet("stage15-4-vgmax")) {
            app.setQuitOnLastWindowClosed(false);
            const auto output = parser.isSet("stage15-4-vgmax-output")
                ? parser.value("stage15-4-vgmax-output")
                : QDir(QDir::temp()).filePath(QStringLiteral("stage15-4-vgmax"));
            QDir().mkpath(output);
            Manual::RunStage15_4VgmaxTests(window, output);
            return;
        }
        if (parser.isSet("stage15-4-screenshots") || parser.isSet("stage15-4-screenshots-hidpi")) {
            app.setQuitOnLastWindowClosed(false);
            const bool highDpi = parser.isSet("stage15-4-screenshots-hidpi");
            const auto output = highDpi ? parser.value("stage15-4-screenshots-hidpi")
                                        : parser.value("stage15-4-screenshots");
            QDir().mkpath(output);
            Manual::RunStage15_4VgmaxScreenshots(window, output, highDpi);
            return;
        }
        if (parser.isSet("stage15-4-real-bottle")) {
            app.setQuitOnLastWindowClosed(false);
            const auto output = parser.value("stage15-4-real-bottle");
            const auto input = parser.value("stage15-4-real-bottle-input");
            QDir().mkpath(output);
            if (input.isEmpty()) {
                std::cerr << "missing --stage15-4-real-bottle-input" << std::endl;
                app.exit(2);
                return;
            }
            Manual::RunStage15_4VgmaxRealBottle(window, output, input);
            return;
        }
        if (parser.isSet("stage15-5-user-fixes")) {
            app.setQuitOnLastWindowClosed(false);
            const auto output = parser.isSet("stage15-5-output")
                ? parser.value("stage15-5-output")
                : QDir(QDir::temp()).filePath(QStringLiteral("stage15-5"));
            QDir().mkpath(output);
            Manual::RunStage15_5UserFixTests(window, output, parser.value("stage15-5-raw"),
                parser.isSet("stage15-5-hidpi"));
            return;
        }
        if (parser.isSet("remediation3h-ui")) {
            const auto output = parser.isSet("remediation3h-output")
                ? parser.value("remediation3h-output")
                : QDir(QDir::tempPath()).filePath(QStringLiteral("remediation3h-ui"));
            QDir().mkpath(output);
            app.setQuitOnLastWindowClosed(false);
            app.exit(Manual::CheckRemediation3hUi(window, output));
            return;
        }
        if(parser.isSet("capture-consistency-only")) {
            const auto result = Manual::StartCaptureConsistencyTest(window,parser.value("capture-output"),parser.value("record"));
            if (!window.GetSession()) app.exit(result);
            return;
        }
        if (parser.isSet("vgmax-stage15-3-tests")) {
            app.setQuitOnLastWindowClosed(false);
            const auto output = parser.isSet("vgmax-stage15-3-output")
                ? parser.value("vgmax-stage15-3-output")
                : QDir(QDir::temp()).filePath(QStringLiteral("stage15-3-vgmax"));
            QDir().mkpath(output);
            Manual::RunStage15_3VgmaxTests(window, output);
            return;
        }
        if(parser.value("case").isEmpty()) {
            std::cerr << "no test selected" << std::endl;
            app.exit(2);
            return;
        }
        const auto result = Manual::StartTestCase(window, parser.value("case"), parser.value("record"));
        if (!window.GetSession()) app.exit(result);
    }, Qt::QueuedConnection);
    return app.exec();
    } catch (const std::exception& e) { std::cerr << e.what() << std::endl; return 2; }
}
