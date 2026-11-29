// 测试用途：Batch 17 前台实操前的全尺寸 CT 全链路程序化模拟。
// 该文件只调用现有测试宿主/原型页/场景树公开入口，不复制业务模型，也不进入 MVVCVTK 生产代码。
#include "UiChainSimTests.h"

#include "App/TestWindow.h"
#include "App/PrototypePages.h"
#include "Host/SurfaceDeterminationHostFeature.h"
#include "Support/JsonInput.h"
#include "Support/ObjectBrowser.h"
#include "Support/PrototypePage.h"
#include "Support/TestRecordWriter.h"
#include "Data/ImageReadTypes.h"
#include "Data/RoiTypes.h"

#include <QAbstractButton>
#include <QAbstractEventDispatcher>
#include <QAbstractItemModel>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVector>
#include <QVTKOpenGLNativeWidget.h>

#include <vtkActor.h>
#include <vtkOpenGLVertexBufferObject.h>
#include <vtkOpenGLVertexBufferObjectGroup.h>
#include <vtkOpenGLPolyDataMapper.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkPropCollection.h>
#include <vtkRenderer.h>
#include <vtkRendererCollection.h>
#include <vtkRenderWindow.h>
#include <vtkScalarBarActor.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#include <dxgi1_4.h>
#endif

namespace Manual {
// TestWindow.cpp 中的统一用户编辑提交入口（textEdited + editingFinished）。
void EmitEditingFinished(QLineEdit* edit);

namespace {
using Session = VtkAppHostSession;

struct SimError final : std::runtime_error {
    using std::runtime_error::runtime_error;
};

[[noreturn]] void Fail(const QString& message) { throw SimError(message.toStdString()); }
void Require(bool condition, const QString& message) { if (!condition) Fail(message); }

QString JsonText(const QJsonObject& value)
{
    return QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact));
}

QString Number(double value)
{
    return QString::number(value, 'g', 12);
}

bool Wait(const std::function<bool()>& done, int timeoutMs = 0)
{
    // 与 TestCaseRunner 相同的等待语义：运行事件循环，避免轮询阻塞 Host 帧。
    QElapsedTimer elapsed;
    elapsed.start();
    for (;;) {
        if (done()) return true;
        const auto remaining = static_cast<qint64>(timeoutMs) - elapsed.elapsed();
        if (timeoutMs > 0 && remaining <= 0) return false;
        QEventLoop loop;
        QTimer deadline;
        QTimer observer;
        deadline.setSingleShot(true);
        bool quitting = false;
        QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, &loop,
            [&] { quitting = true; loop.quit(); });
        if (timeoutMs == 0) {
            QObject::connect(&observer, &QTimer::timeout, &loop, [&] { if (done()) loop.quit(); });
            observer.start(10);
        } else {
            QObject::connect(QAbstractEventDispatcher::instance(), &QAbstractEventDispatcher::aboutToBlock,
                &loop, [&] { if (done()) loop.quit(); });
            deadline.start(static_cast<int>(remaining));
        }
        QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
        loop.exec();
        if (quitting) return false;
    }
}

void Pump(int milliseconds)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
}

#ifdef Q_OS_WIN
// 显存只读采样：优先 NVML（被动查询，不创建 CUDA 上下文），其次 DXGI 预算/占用。
struct NvmlMemoryInfo final {
    unsigned long long total = 0;
    unsigned long long freeBytes = 0;
    unsigned long long used = 0;
};
struct NvmlState final {
    void* device = nullptr;
    int (*memory)(void*, NvmlMemoryInfo*) = nullptr;
};
NvmlState& Nvml()
{
    static NvmlState state = [] {
        NvmlState value;
        const auto module = LoadLibraryW(L"nvml.dll");
        if (!module) return value;
        using InitFn = int (*)();
        using HandleFn = int (*)(unsigned int, void**);
        using MemoryFn = int (*)(void*, NvmlMemoryInfo*);
        const auto init = reinterpret_cast<InitFn>(GetProcAddress(module, "nvmlInit_v2"));
        const auto handle = reinterpret_cast<HandleFn>(
            GetProcAddress(module, "nvmlDeviceGetHandleByIndex_v2"));
        const auto memory = reinterpret_cast<MemoryFn>(
            GetProcAddress(module, "nvmlDeviceGetMemoryInfo"));
        if (init && handle && memory && init() == 0 && handle(0, &value.device) == 0)
            value.memory = memory;
        return value;
    }();
    return state;
}
struct DxgiState final {
    IDXGIAdapter3* adapter = nullptr;
};
DxgiState& Dxgi()
{
    static DxgiState state = [] {
        DxgiState value;
        IDXGIFactory1* factory = nullptr;
        if (CreateDXGIFactory1(IID_PPV_ARGS(&factory)) != S_OK || !factory) return value;
        IDXGIAdapter1* adapter = nullptr;
        if (factory->EnumAdapters1(0, &adapter) == S_OK && adapter) {
            (void)adapter->QueryInterface(IID_PPV_ARGS(&value.adapter));
            adapter->Release();
        }
        factory->Release();
        return value;
    }();
    return state;
}
#endif

struct MemorySample final {
    qint64 workingSetMiB = -1;
    qint64 privateMiB = -1;
    qint64 vramUsedMiB = -1;
    qint64 vramTotalMiB = -1;

    QJsonObject ToJson() const
    {
        return {{"workingSetMiB", workingSetMiB}, {"privateMiB", privateMiB},
            {"vramUsedMiB", vramUsedMiB}, {"vramTotalMiB", vramTotalMiB}};
    }
    QString Csv() const
    {
        return QStringLiteral("%1,%2,%3").arg(workingSetMiB).arg(privateMiB).arg(vramUsedMiB);
    }
};

MemorySample SampleMemory()
{
    MemorySample sample;
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
            sizeof(counters))) {
        sample.workingSetMiB = static_cast<qint64>(counters.WorkingSetSize / (1024ULL * 1024ULL));
        sample.privateMiB = static_cast<qint64>(counters.PrivateUsage / (1024ULL * 1024ULL));
    }
    bool vramAvailable = false;
    if (auto& nvml = Nvml(); nvml.memory) {
        NvmlMemoryInfo info;
        if (nvml.memory(nvml.device, &info) == 0 && info.total > 0) {
            sample.vramTotalMiB = static_cast<qint64>(info.total / (1024ULL * 1024ULL));
            sample.vramUsedMiB = static_cast<qint64>(info.used / (1024ULL * 1024ULL));
            vramAvailable = true;
        }
    }
    if (!vramAvailable) {
        auto& dxgi = Dxgi();
        if (dxgi.adapter) {
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            if (dxgi.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info) == S_OK
                && info.Budget > 0) {
                sample.vramTotalMiB = static_cast<qint64>(info.Budget / (1024ULL * 1024ULL));
                sample.vramUsedMiB = static_cast<qint64>(info.CurrentUsage / (1024ULL * 1024ULL));
            }
        }
    }
#endif
    return sample;
}

struct SimRun;

class StepScope final {
public:
    StepScope(SimRun& run, QString name);
    ~StepScope();
    StepScope(const StepScope&) = delete;
    StepScope& operator=(const StepScope&) = delete;

    QJsonObject& Detail() { return m_detail; }
    void SetStatus(const QString& status) { m_status = status; }
    void Disable() { m_active = false; }

private:
    SimRun& m_run;
    QString m_name;
    QElapsedTimer m_timer;
    QJsonObject m_detail;
    QString m_status = QStringLiteral("PASS");
    bool m_active = true;
    bool m_finished = false;
    MemorySample m_startMemory;
};

// 每次运行（一个 leg）的日志、CSV 与结构化 JSON 上下文。
struct SimRun final {
    TestWindow& window;
    QString leg;
    QString outputDir;
    QString consoleLog;
    QSet<QString> phases;
    QFile csv;
    QJsonArray steps;
    QJsonObject summary;
    QElapsedTimer legClock;
    int phaseFailures = 0;
    QString currentStep;

    explicit SimRun(TestWindow& windowValue, QString legValue, QString outputValue, QString consoleValue,
        const QStringList& phaseFilter, bool freshOutputs)
        : window(windowValue), leg(std::move(legValue)), outputDir(std::move(outputValue)),
          consoleLog(std::move(consoleValue))
    {
        for (const auto& phase : phaseFilter) {
            const auto trimmed = phase.trimmed();
            if (!trimmed.isEmpty()) phases.insert(trimmed);
        }
        QDir().mkpath(outputDir);
        const auto csvPath = QDir(outputDir).filePath(QStringLiteral("batch17-preforeground-sim-20261127.csv"));
        const auto jsonPath = QDir(outputDir).filePath(QStringLiteral("batch17-preforeground-sim-20261127.json"));
        // 正式终跑：第一条腿截断旧冒烟行，保证交付件只含本次干净 HEAD 的通过记录。
        if (freshOutputs) {
            QFile::remove(csvPath);
            QFile::remove(jsonPath);
        }
        csv.setFileName(csvPath);
        const bool writeHeader = !QFileInfo::exists(csvPath) || QFileInfo(csvPath).size() == 0;
        Require(csv.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text),
            QStringLiteral("无法打开 CSV 输出 %1").arg(csvPath));
        if (writeHeader) {
            csv.write("leg,step,status,elapsed_ms,working_set_mib,private_mib,vram_used_mib,detail\n");
            csv.flush();
        }
        legClock.start();
        Log(QStringLiteral("LEG_BEGIN leg=%1 headless-control drive=page/tree/module").arg(leg));
    }

    bool HasPhase(const QString& name) const
    {
        return phases.isEmpty() || phases.contains(name);
    }

    QString Timestamp() const
    {
        return QDateTime::currentDateTime().toString(Qt::ISODateWithMs);
    }

    void Log(const QString& message)
    {
        // std::endl 立即冲刷到重定向日志；统一 UTF-8，避免中文校验提示在证据里变成乱码。
        const auto line = QStringLiteral("[%1] [%2] %3\n").arg(Timestamp(), leg, message);
        std::cout << line.toUtf8().constData() << std::flush;
    }

    void AppendCsv(const QString& step, const QString& status, qint64 elapsedMs,
        const MemorySample& memory, const QJsonObject& detail)
    {
        QString line = leg + ',' + step + ',' + status + ',' + QString::number(elapsedMs) + ','
            + memory.Csv() + ',' ;
        auto text = JsonText(detail);
        text.replace('"', QStringLiteral("\"\""));
        line += '"' + text + '"' + '\n';
        csv.write(line.toUtf8());
        csv.flush();
    }

    void WriteJson()
    {
        const auto path = QDir(outputDir).filePath(QStringLiteral("batch17-preforeground-sim-20261127.json"));
        // 两条腿由两个进程顺序执行：读取既有 JSON，保留另一条腿的步骤后再原子写回。
        QJsonArray legs;
        {
            QFile existing(path);
            if (existing.open(QIODevice::ReadOnly)) {
                const auto root = QJsonDocument::fromJson(existing.readAll()).object();
                legs = root.value(QStringLiteral("legs")).toArray();
            }
        }
        QJsonArray merged;
        bool replaced = false;
        for (const auto& value : legs) {
            const auto entry = value.toObject();
            if (entry.value(QStringLiteral("leg")).toString() == leg) {
                merged.append(QJsonObject{{"leg", leg}, {"steps", steps}, {"summary", summary}});
                replaced = true;
            } else {
                merged.append(entry);
            }
        }
        if (!replaced) merged.append(QJsonObject{{"leg", leg}, {"steps", steps}, {"summary", summary}});
        QSaveFile file(path);
        Require(file.open(QIODevice::WriteOnly), QStringLiteral("无法写入 JSON 输出 %1").arg(path));
        QJsonObject root{{"schema", "batch17-ui-chain-sim-1"}, {"generatedAt", Timestamp()},
            {"legs", merged}};
        file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
        Require(file.commit(), QStringLiteral("JSON 输出提交失败 %1").arg(path));
    }

    void RecordStep(const QString& name, const QString& status, qint64 elapsedMs,
        const MemorySample& memory, const QJsonObject& detail)
    {
        auto stored = detail;
        if (elapsedMs > 60000 && !stored.contains(QStringLiteral("performanceHotspot")))
            stored["performanceHotspot"] = true;
        steps.append(QJsonObject{{"step", name}, {"status", status}, {"elapsedMs", elapsedMs},
            {"memory", memory.ToJson()}, {"detail", stored}});
        AppendCsv(name, status, elapsedMs, memory, stored);
        Log(QStringLiteral("STEP_END name=%1 status=%2 elapsed_ms=%3 working_set_mib=%4 private_mib=%5 "
                           "vram_used_mib=%6 detail=%7")
                .arg(name, status).arg(elapsedMs).arg(memory.workingSetMiB).arg(memory.privateMiB)
                .arg(memory.vramUsedMiB).arg(JsonText(stored)));
        WriteJson();
    }
};

StepScope::StepScope(SimRun& run, QString name)
    : m_run(run), m_name(std::move(name))
{
    m_startMemory = SampleMemory();
    m_run.currentStep = m_name;
    m_timer.start();
    m_run.Log(QStringLiteral("STEP_BEGIN name=%1 working_set_mib=%2 private_mib=%3 vram_used_mib=%4")
        .arg(m_name).arg(m_startMemory.workingSetMiB).arg(m_startMemory.privateMiB)
        .arg(m_startMemory.vramUsedMiB));
    std::cout << "SIM_STEP_BEGIN " << m_run.leg.toStdString() << ' ' << m_name.toStdString()
              << std::endl;
}

StepScope::~StepScope()
{
    if (!m_active) return;
    if (m_finished) return;
    m_finished = true;
    const auto memory = SampleMemory();
    m_run.RecordStep(m_name, m_status, m_timer.elapsed(), memory, m_detail);
}

// MessageBox 自动应答：后台桌面没有真实用户，任何产品确认框都必须显式处理，
// 否则同步等待会一直卡住。只处理 QMessageBox，不干扰对齐页的文件选择对话框。
class ModalGuard final {
public:
    explicit ModalGuard(QMessageBox::StandardButton answer = QMessageBox::No)
        : m_answer(answer)
    {
        m_timer.setInterval(100);
        QObject::connect(&m_timer, &QTimer::timeout, [this] {
            auto* widget = QApplication::activeModalWidget();
            auto* box = qobject_cast<QMessageBox*>(widget);
            if (!box) return;
            m_texts.append(box->windowTitle() + QStringLiteral(" | ") + box->text());
            if (m_answer == QMessageBox::Yes) box->button(QMessageBox::Yes)->click();
            else box->reject();
        });
        m_timer.start();
    }
    void SetAnswer(QMessageBox::StandardButton answer) { m_answer = answer; }
    QStringList Texts() const { return m_texts; }

private:
    QMessageBox::StandardButton m_answer;
    QTimer m_timer;
    QStringList m_texts;
};

// ---------------------------------------------------------------------------------------------
// 页面 / 场景树 / 记录基础操作
// ---------------------------------------------------------------------------------------------

PrototypePage* ShowPage(SimRun& run, const QString& pageId)
{
    run.window.ShowPage(pageId);
    auto* page = run.window.GetPageWidgetForTest(pageId);
    Require(page != nullptr, QStringLiteral("页面 %1 未构建").arg(pageId));
    Pump(80);
    return page;
}

QAbstractButton* FindButton(QWidget* root, const QString& name)
{
    return root ? root->findChild<QAbstractButton*>(name) : nullptr;
}

void ClickButton(SimRun& run, QAbstractButton* button, const QString& what)
{
    Require(button != nullptr, QStringLiteral("找不到控件 %1").arg(what));
    Require(button->isEnabled(), QStringLiteral("控件 %1 处于禁用状态").arg(what));
    button->click();
    Pump(60);
}

void ClickMode(SimRun& run, PrototypePage* page, const QString& fieldId, const QString& value)
{
    auto* button = FindButton(page, fieldId + '-' + value);
    Require(button != nullptr, QStringLiteral("找不到模式控件 %1-%2").arg(fieldId, value));
    if (!button->isChecked()) button->click();
    Pump(120);
    Require(button->isChecked(), QStringLiteral("模式 %1-%2 未进入选中态").arg(fieldId, value));
}

// ROI 创建模式表把图元/生成方式编码成 "shape:Box"/"family:threshold"/"grow:Static"，
// 控件 objectName 把冒号替换为短横线（roi-mode-shape-Box）。
void ClickRoiModeGrid(SimRun& run, PrototypePage* page, const QString& encoded)
{
    auto objectName = encoded;
    objectName.replace(':', '-');
    auto* button = FindButton(page, QStringLiteral("roi-mode-") + objectName);
    Require(button != nullptr, QStringLiteral("找不到 ROI 模式表项 %1").arg(encoded));
    if (!button->isChecked()) button->click();
    Pump(150);
    Require(button->isChecked(), QStringLiteral("ROI 模式表项 %1 未进入选中态").arg(encoded));
}

void SetText(SimRun& run, PrototypePage* page, const QString& fieldId, const QString& text)
{
    Require(page->SetFieldText(fieldId, text), QStringLiteral("字段 %1 写入失败").arg(fieldId));
    Pump(30);
}

void SetVector(SimRun& run, PrototypePage* page, const QString& fieldId, const std::vector<double>& values)
{
    for (int index = 0; index < static_cast<int>(values.size()); ++index) {
        auto* edit = page->findChild<QLineEdit*>(QStringLiteral("%1-%2").arg(fieldId).arg(index));
        Require(edit != nullptr, QStringLiteral("向量字段 %1[%2] 不存在").arg(fieldId).arg(index));
        edit->setText(Number(values[static_cast<std::size_t>(index)]));
        EmitEditingFinished(edit);
    }
    Pump(60);
}

void Check(SimRun& run, PrototypePage* page, const QString& fieldId, bool checked)
{
    Require(page->SetFieldChecked(fieldId, checked), QStringLiteral("勾选字段 %1 不存在").arg(fieldId));
    Pump(80);
}

std::uint64_t RecordCount(SimRun& run)
{
    return static_cast<std::uint64_t>(run.window.GetRecords().GetRecords()["records"].toArray().size());
}

QJsonObject FindRecord(SimRun& run, std::uint64_t from, const std::function<bool(const QJsonObject&)>& predicate)
{
    const auto records = run.window.GetRecords().GetRecords()["records"].toArray();
    for (std::uint64_t index = from; index < static_cast<std::uint64_t>(records.size()); ++index) {
        const auto record = records[static_cast<int>(index)].toObject();
        if (predicate(record)) return record;
    }
    return {};
}

QJsonObject WaitRecord(SimRun& run, std::uint64_t from, const QString& module, const QString& action,
    const QStringList& okStatuses, int timeoutMs)
{
    QJsonObject found;
    const bool done = Wait([&] {
        found = FindRecord(run, from, [&](const QJsonObject& record) {
            return record["module"].toString() == module && record["action"].toString() == action
                && record["isTerminal"].toBool();
        });
        return !found.isEmpty();
    }, timeoutMs);
    if (!done) {
        const auto records = run.window.GetRecords().GetRecords()["records"].toArray();
        QStringList pending;
        QStringList recent;
        for (std::uint64_t index = from; index < static_cast<std::uint64_t>(records.size()); ++index) {
            const auto record = records[static_cast<int>(index)].toObject();
            const auto label = QStringLiteral("%1.%2=%3").arg(record["module"].toString(),
                record["action"].toString(), record["isTerminal"].toBool()
                    ? record["status"].toString() : QStringLiteral("<pending>"));
            if (!record["isTerminal"].toBool())
                pending << QStringLiteral("%1.%2").arg(record["module"].toString(), record["action"].toString());
            recent << label;
        }
        // 超时既报未终态，也报本次起点后的最近终态；被拒绝的 Begin 等不再被只列 pending 掩盖。
        if (recent.size() > 8) recent = recent.mid(recent.size() - 8);
        Fail(QStringLiteral("等待 %1.%2 终态超时（%3 ms），未终态记录：%4；最近记录：%5")
            .arg(module, action).arg(timeoutMs).arg(pending.join(',')).arg(recent.join(',')));
    }
    const auto status = found["status"].toString();
    if (!okStatuses.isEmpty() && !okStatuses.contains(status)) {
        Fail(QStringLiteral("%1.%2 终态为 %3，期望 %4；result=%5")
            .arg(module, action, status, okStatuses.join('/'),
                JsonText(found["result"].toObject())));
    }
    return found;
}

QJsonObject ClickFooter(SimRun& run, PrototypePage* page, const QString& footerId,
    const QString& module, const QString& action, const QStringList& okStatuses, int timeoutMs)
{
    auto* button = FindButton(page, footerId);
    Require(button != nullptr, QStringLiteral("页脚按钮 %1 不存在").arg(footerId));
    if (!button->isVisible()) {
        run.Log(QStringLiteral("FOOTER_HIDDEN id=%1，按同一发送链程序化点击").arg(footerId));
    }
    Require(button->isEnabled(), QStringLiteral("页脚按钮 %1 处于禁用状态").arg(footerId));
    const auto before = RecordCount(run);
    QElapsedTimer timer;
    timer.start();
    button->click();
    const auto record = WaitRecord(run, before, module, action, okStatuses, timeoutMs);
    run.Log(QStringLiteral("OP_TIMING kind=footer page=%1 id=%2 module=%3 action=%4 status=%5 elapsed_ms=%6")
        .arg(page ? page->GetPageId() : QString(), footerId, module, action,
            record["status"].toString()).arg(timer.elapsed()));
    return record;
}

QString StatusLabel(PrototypePage* page)
{
    const auto* label = page ? page->findChild<QLabel*>(QStringLiteral("prototypeStatus")) : nullptr;
    return label ? label->text() : QString();
}

bool ViewsSettled(SimRun& run)
{
    if (run.window.GetRenderCount() == 0) return false;
    const auto states = run.window.GetSession() ? run.window.GetSession()->GetRenderViewStates()
                                                : std::vector<HostRenderViewState>{};
    if (states.empty()) return false;
    const auto& workflow = run.window.GetWorkflow();
    for (const auto& state : states) {
        if (workflow.getRenderPending && workflow.getRenderPending(state.id)) return false;
    }
    return true;
}

void WaitViewsSettled(SimRun& run, int timeoutMs, const QString& what)
{
    Require(Wait([&] { return ViewsSettled(run); }, timeoutMs),
        QStringLiteral("%1 后四视图未在 %2 ms 内稳定").arg(what).arg(timeoutMs));
}

std::shared_ptr<Session> ActiveSession(SimRun& run)
{
    const auto session = run.window.GetSession();
    Require(session != nullptr, QStringLiteral("当前没有 Host 会话"));
    return session;
}

std::optional<ImageDescriptor> ActiveImage(SimRun& run)
{
    const auto session = ActiveSession(run);
    const auto input = session->GetImageDescriptor();
    Require(input.has_value(), QStringLiteral("当前没有已发布体数据"));
    return input;
}

QString RoiName(const RoiDescriptor& descriptor)
{
    return QString::fromStdString(descriptor.metadata.name);
}

QString RoiRef(const RoiDescriptor& descriptor) { return GetRefText(descriptor.revision); }

std::set<QString> RoiRefSet(SimRun& run)
{
    std::set<QString> refs;
    const auto session = ActiveSession(run);
    for (const auto& descriptor : session->GetRoiDescriptors(false)) refs.insert(RoiRef(descriptor));
    return refs;
}

std::optional<RoiDescriptor> FindRoiByRef(SimRun& run, const QString& ref)
{
    const auto session = ActiveSession(run);
    for (const auto& descriptor : session->GetRoiDescriptors(true))
        if (RoiRef(descriptor) == ref) return descriptor;
    return std::nullopt;
}

std::optional<RoiDescriptor> FindRoiByName(SimRun& run, const QString& name)
{
    const auto session = ActiveSession(run);
    for (const auto& descriptor : session->GetRoiDescriptors(false))
        if (RoiName(descriptor) == name) return descriptor;
    return std::nullopt;
}

std::optional<RoiDescriptor> WaitNewRoi(SimRun& run, const std::set<QString>& before, int timeoutMs,
    const QString& what)
{
    std::optional<RoiDescriptor> found;
    Require(Wait([&] {
        for (const auto& descriptor : ActiveSession(run)->GetRoiDescriptors(false)) {
            if (!before.count(RoiRef(descriptor))) { found = descriptor; return true; }
        }
        return false;
    }, timeoutMs), QStringLiteral("%1 未在 %2 ms 内发布新 ROI").arg(what).arg(timeoutMs));
    return found;
}

QJsonObject FindTreeNode(SimRun& run, const std::function<bool(const QJsonObject&)>& predicate)
{
    auto* browser = run.window.GetObjectBrowserForTest();
    auto* tree = browser ? browser->findChild<QTreeWidget*>(QStringLiteral("workbenchObjects")) : nullptr;
    if (!tree) return {};
    for (QTreeWidgetItemIterator it(tree); *it; ++it) {
        const auto node = (*it)->data(0, Qt::UserRole).toJsonObject();
        if (predicate(node)) return node;
    }
    return {};
}

QJsonObject WaitTreeNode(SimRun& run, const std::function<bool(const QJsonObject&)>& predicate,
    int timeoutMs, const QString& what)
{
    QJsonObject node;
    Require(Wait([&] {
        node = FindTreeNode(run, predicate);
        return !node.isEmpty();
    }, timeoutMs), QStringLiteral("场景树缺少 %1（%2 ms）").arg(what).arg(timeoutMs));
    return node;
}

QJsonObject FindRoiNode(SimRun& run, const QString& ref)
{
    return FindTreeNode(run, [&](const QJsonObject& node) {
        return node["kind"].toString() == QStringLiteral("roi") && node["ref"].toString() == ref;
    });
}

QString SourceIdOf(const QJsonObject& node) { return node["sourceDatasetId"].toString(); }

void BindRoiInputs(SimRun& run, const QStringList& names, const QStringList& refs,
    const QString& primaryRef, const QString& sourceId)
{
    auto* browser = run.window.GetObjectBrowserForTest();
    Require(browser != nullptr, QStringLiteral("场景树不可用"));
    QJsonObject patch{{"refs", QJsonArray::fromStringList(refs)},
        {"names", QJsonArray::fromStringList(names)}};
    if (!primaryRef.isEmpty()) patch["primaryRef"] = primaryRef;
    if (!sourceId.isEmpty()) patch["$sourceDatasetId"] = sourceId;
    browser->onAction(QStringLiteral("Roi"), QStringLiteral("SetRoiInputs"), patch);
    Pump(150);
}

void SelectRoiInTree(SimRun& run, const QString& ref, const QString& sourceId)
{
    auto* browser = run.window.GetObjectBrowserForTest();
    Require(browser != nullptr, QStringLiteral("场景树不可用"));
    browser->ApplyExternalSelection(QJsonArray{ref}, QStringLiteral("roi:") + ref, sourceId);
    Pump(100);
}

void SetRoiVisible(SimRun& run, const QString& title, bool visible, const QString& sourceId)
{
    auto* browser = run.window.GetObjectBrowserForTest();
    Require(browser != nullptr, QStringLiteral("场景树不可用"));
    browser->SetNodeChecked(title, visible, sourceId);
    Pump(100);
}

// 通过正式 Data.ReadRoi 证据动作读取 ROI 体素计数（Host 公开结果，不是测试旁路算法）。
QJsonObject ReadRoiMetrics(SimRun& run, const QString& ref, int timeoutMs = 120000)
{
    auto* panel = run.window.GetModule(QStringLiteral("Data"));
    Require(panel != nullptr, QStringLiteral("Data 模块未构建"));
    Require(panel->GetActions().contains(QStringLiteral("ReadRoi")),
        QStringLiteral("Data.ReadRoi 不存在"));
    const auto before = RecordCount(run);
    panel->SetParameterPatch(QStringLiteral("ReadRoi"), {{"roi", ref}, {"maskPath", ""}});
    panel->SendAction(QStringLiteral("ReadRoi"), panel->GetActionParameters(QStringLiteral("ReadRoi")));
    const auto record = WaitRecord(run, before, QStringLiteral("Data"), QStringLiteral("ReadRoi"),
        {QStringLiteral("Observed")}, timeoutMs);
    return record["result"].toObject();
}

// 采样点：在体数据网格上做稀疏小窗均值扫描，为样本 ROI / 生长种子提供真实材料/背景位置。
struct VoxelSample final {
    std::array<int, 3> index{};
    double mean = 0.0;
    bool valid = false;
};

std::optional<double> RegionMean(const std::shared_ptr<Session>& session, const ImageDescriptor& image,
    const std::array<int, 3>& center, int radius)
{
    ImageReadRegion region;
    for (int axis = 0; axis < 3; ++axis) {
        const int low = std::max(0, center[static_cast<std::size_t>(axis)] - radius);
        const int high = std::min(image.dims[static_cast<std::size_t>(axis)] - 1,
            center[static_cast<std::size_t>(axis)] + radius);
        if (high < low) return std::nullopt;
        region.offset[static_cast<std::size_t>(axis)] = static_cast<std::size_t>(low);
        region.size[static_cast<std::size_t>(axis)] = static_cast<std::size_t>(high - low + 1);
    }
    ImageReadRequest request;
    request.region = region;
    request.maxBytes = 0;
    const auto result = session->GetImageReadResult(request);
    if (result.error != ImageReadError::None || !result.state || !result.state->values) return std::nullopt;
    const auto& state = *result.state;
    if (state.componentBytes != sizeof(float) || state.componentCount != 1) return std::nullopt;
    const auto count = state.voxelCount;
    if (count == 0 || state.values->size() < count * sizeof(float)) return std::nullopt;
    const auto* values = reinterpret_cast<const float*>(state.values->data());
    double sum = 0.0;
    for (std::size_t index = 0; index < count; ++index) sum += values[index];
    return sum / static_cast<double>(count);
}

VoxelSample FindExtremeSample(SimRun& run, const ImageDescriptor& image, bool material)
{
    const auto session = ActiveSession(run);
    VoxelSample best;
    double bestMean = material ? -std::numeric_limits<double>::infinity()
                               : std::numeric_limits<double>::infinity();
    constexpr int grid = 7;
    for (int gx = 0; gx < grid; ++gx)
        for (int gy = 0; gy < grid; ++gy)
            for (int gz = 0; gz < grid; ++gz) {
                std::array<int, 3> index{};
                index[0] = static_cast<int>((gx + 1.0) / (grid + 1.0) * (image.dims[0] - 1));
                index[1] = static_cast<int>((gy + 1.0) / (grid + 1.0) * (image.dims[1] - 1));
                index[2] = static_cast<int>((gz + 1.0) / (grid + 1.0) * (image.dims[2] - 1));
                const auto mean = RegionMean(session, image, index, 2);
                if (!mean) continue;
                const bool better = material ? *mean > bestMean : *mean < bestMean;
                if (!better) continue;
                bestMean = *mean;
                best.index = index;
                best.mean = *mean;
                best.valid = true;
            }
    Require(best.valid, QStringLiteral("无法在体数据中找到材料/背景样本"));
    return best;
}

std::array<double, 3> IndexToWorld(const ImageDescriptor& image, const std::array<int, 3>& index)
{
    std::array<double, 3> point{};
    for (int row = 0; row < 3; ++row) {
        double value = image.origin[static_cast<std::size_t>(row)];
        for (int axis = 0; axis < 3; ++axis)
            value += image.direction[static_cast<std::size_t>(row * 3 + axis)]
                * index[static_cast<std::size_t>(axis)] * image.spacing[static_cast<std::size_t>(axis)];
        point[static_cast<std::size_t>(row)] = value;
    }
    return point;
}

// 创建 ROI：模式 → 参数 → 页脚确认 → 等待 Commit 记录与真实目录发布。
RoiDescriptor CreateRoiByPage(SimRun& run, const QString& shapeOrFamily, const QString& tier,
    const std::function<void(PrototypePage*)>& fillParameters, int timeoutMs = 300000)
{
    auto* page = ShowPage(run, QStringLiteral("roi"));
    // ROI 的隐式 Begin 以参考三维视图已消费当前输入为前提；切源/离开裁切页后等视图
    // 真正完成切换，避免把“参考三维视图正在切换输入”的合法门禁当成业务失败。
    {
        const auto session = run.window.GetSession();
        Require(Wait([&] {
            const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
            const auto view = session ? session->GetRenderViewState({"primary-3d"})
                                      : std::optional<HostRenderViewState>{};
            return input && view && view->dataRevision == input->dataRevision;
        }, 180000), QStringLiteral("ROI 参考三维视图未在 180 s 内同步到当前输入"));
    }
    // 起点覆盖整次创建（含隐式 Begin）：超时可回看被拒绝/挂起的中间动作。
    const auto before = RecordCount(run);
    const auto beforeRefs = RoiRefSet(run);
    // 已有草稿必须先取消，保证本次创建语义从干净状态开始。
    if (run.window.GetModule(QStringLiteral("Roi"))->GetObservedState()["hasDraft"].toBool()) {
        auto* cancel = FindButton(page, QStringLiteral("roi-cancel"));
        if (cancel) cancel->click();
        Require(Wait([&] {
            return !run.window.GetModule(QStringLiteral("Roi"))->GetObservedState()["hasDraft"].toBool();
        }, 15000), QStringLiteral("旧 ROI 草稿未取消"));
    }
    if (auto* create = FindButton(page, QStringLiteral("roi-task-create"))) {
        if (!create->isChecked()) create->click();
        Pump(120);
    }
    ClickMode(run, page, QStringLiteral("roi-tier"), tier);
    // encoded 直接是模式表项：shape:Box / family:threshold / grow:Static。
    ClickRoiModeGrid(run, page, shapeOrFamily);
    fillParameters(page);
    Pump(120);
    auto* confirm = FindButton(page, QStringLiteral("roi-confirm"));
    Require(confirm != nullptr && confirm->isEnabled(),
        QStringLiteral("roi-confirm 不可用（shape=%1）").arg(shapeOrFamily));
    QElapsedTimer timer;
    timer.start();
    confirm->click();
    // 等 Commit 终态；同轮中 Begin/SetDraft 已失败或被门禁拒绝时立即带完整原因退出，
    // 不能把前置动作的确定失败拖成 Commit 的 300 s 超时。
    QJsonObject record;
    QJsonObject blocker;
    const bool completed = Wait([&] {
        record = FindRecord(run, before, [](const QJsonObject& value) {
            return value["module"].toString() == QStringLiteral("Roi")
                && value["action"].toString() == QStringLiteral("Commit")
                && value["isTerminal"].toBool();
        });
        if (!record.isEmpty()) return true;
        blocker = FindRecord(run, before, [](const QJsonObject& value) {
            if (value["module"].toString() != QStringLiteral("Roi") || !value["isTerminal"].toBool())
                return false;
            const auto action = value["action"].toString();
            if (action != QStringLiteral("Begin") && action != QStringLiteral("SetDraft")
                && action != QStringLiteral("Commit")) return false;
            const auto status = value["status"].toString();
            return status == QStringLiteral("Failed") || status == QStringLiteral("Rejected")
                || status == QStringLiteral("InvalidInput");
        });
        return !blocker.isEmpty();
    }, timeoutMs);
    if (!completed || record.isEmpty()) {
        auto* roiPanel = run.window.GetModule(QStringLiteral("Roi"));
        if (roiPanel) roiPanel->Observe();
        const auto observed = roiPanel ? roiPanel->GetObservedState() : QJsonObject{};
        const auto session = run.window.GetSession();
        const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        const auto view = session ? session->GetRenderViewState({"primary-3d"})
                                  : std::optional<HostRenderViewState>{};
        const auto& workflow = run.window.GetWorkflow();
        const auto busy = workflow.GetBusyOperation();
        Require(false, QStringLiteral("ROI 创建未完成（shape=%1）：%2")
            .arg(shapeOrFamily, JsonText(QJsonObject{
                {"pageStatus", StatusLabel(page)},
                {"failedAction", blocker.isEmpty() ? QJsonObject{} : QJsonObject{
                    {"action", blocker["action"]}, {"status", blocker["status"]},
                    {"result", blocker["result"]}}},
                {"input", input ? GetRefText(input->dataRevision) : QString()},
                {"renderView", view ? GetRefText(view->dataRevision) : QString()},
                {"viewPending", view && workflow.getRenderPending
                    ? workflow.getRenderPending("primary-3d") : false},
                {"roiDisabled", observed["disabled"]},
                {"roiObservedSource", observed["source"]},
                {"busyOperation", QString::number(busy)}})));
    }
    Require(record["status"].toString() == QStringLiteral("Succeeded"),
        QStringLiteral("Roi.Commit 终态为 %1：%2")
            .arg(record["status"].toString(), JsonText(record)));
    const auto ref = record["result"].toObject()["roi"].toString();
    std::optional<RoiDescriptor> descriptor;
    Require(Wait([&] {
        descriptor = ref.isEmpty() ? WaitNewRoi(run, beforeRefs, 1000, QStringLiteral("ROI"))
                                   : FindRoiByRef(run, ref);
        return descriptor.has_value();
    }, 15000), QStringLiteral("ROI 记录已成功但目录不可读：%1").arg(ref));
    run.Log(QStringLiteral("OP_TIMING kind=roi-create mode=%1 name=%2 elapsed_ms=%3")
        .arg(shapeOrFamily, RoiName(*descriptor)).arg(timer.elapsed()));
    return *descriptor;
}

QJsonObject RoiDetail(const RoiDescriptor& descriptor, const QJsonObject& extra = {})
{
    QJsonObject detail{{"name", RoiName(descriptor)}, {"ref", RoiRef(descriptor)},
        {"nodeCount", static_cast<int>(descriptor.definition.nodes.size())}};
    for (auto it = extra.begin(); it != extra.end(); ++it) detail.insert(it.key(), it.value());
    return detail;
}

void WaitTreeRoi(SimRun& run, const QString& ref, int timeoutMs = 15000)
{
    const auto node = WaitTreeNode(run, [&](const QJsonObject& value) {
        return value["kind"].toString() == QStringLiteral("roi") && value["ref"].toString() == ref;
    }, timeoutMs, QStringLiteral("ROI 节点 %1").arg(ref));
    Require(!node["title"].toString().isEmpty(), QStringLiteral("ROI 节点缺少标题"));
}

// ---------------------------------------------------------------------------------------------
// 日志、空闲与帧取证
// ---------------------------------------------------------------------------------------------

qint64 WorkbenchLogSize(SimRun& run)
{
    const auto path = run.window.GetLogPath();
    return path.isEmpty() ? 0 : QFileInfo(path).size();
}

QString ReadWorkbenchLogSince(SimRun& run, qint64 from)
{
    const auto path = run.window.GetLogPath();
    if (path.isEmpty()) return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    if (from > 0 && !file.seek(from)) return {};
    return QString::fromUtf8(file.readAll());
}

qint64 ConsoleLogSize(SimRun& run)
{
    return run.consoleLog.isEmpty() ? 0 : QFileInfo(run.consoleLog).size();
}

QString ReadConsoleLogSince(SimRun& run, qint64 from)
{
    if (run.consoleLog.isEmpty()) return {};
    QFile file(run.consoleLog);
    if (!file.open(QIODevice::ReadOnly)) return {};
    if (from > 0 && !file.seek(from)) return {};
    return QString::fromUtf8(file.readAll());
}

QStringList ModuleNames()
{
    return {QStringLiteral("Data"), QStringLiteral("View"), QStringLiteral("Rotation"),
        QStringLiteral("Artifact"), QStringLiteral("Roi"), QStringLiteral("Crop"),
        QStringLiteral("Surface"), QStringLiteral("Part"), QStringLiteral("Alignment"),
        QStringLiteral("Wall"), QStringLiteral("Gap")};
}

QJsonObject ModuleIdleState(SimRun& run)
{
    QJsonObject state;
    for (const auto& name : ModuleNames()) {
        auto* panel = run.window.GetModule(name);
        if (!panel) continue;
        state[name] = QJsonObject{{"pending", panel->GetHasPending()},
            {"backgroundRead", panel->GetHasBackgroundReadTask()},
            {"algorithm", panel->GetAlgorithmActivity().has_value()}};
    }
    return state;
}

bool ModulesIdle(SimRun& run)
{
    if (run.window.GetWorkflow().GetBusyOperation() != 0) return false;
    for (const auto& name : ModuleNames()) {
        auto* panel = run.window.GetModule(name);
        if (!panel) continue;
        if (panel->GetHasPending() || panel->GetHasBackgroundReadTask()
            || panel->GetAlgorithmActivity().has_value()) return false;
    }
    return true;
}

void WaitModulesIdle(SimRun& run, int timeoutMs, const QString& what)
{
    Require(Wait([&] { return ModulesIdle(run); }, timeoutMs),
        QStringLiteral("%1 后模块未空闲：%2").arg(what, JsonText(ModuleIdleState(run))));
}

int NonTerminalRecordCount(SimRun& run)
{
    int count = 0;
    for (const auto& value : run.window.GetRecords().GetRecords()["records"].toArray())
        if (!value.toObject()["isTerminal"].toBool()) ++count;
    return count;
}

QImage CapturePrimary3D(SimRun& run)
{
    const auto session = run.window.GetSession();
    if (!session) return {};
    const auto* endpoint = session->GetRenderViewEndpoint("primary-3d");
    if (!endpoint || !endpoint->renderWindow) return {};
    for (auto* widget : run.window.findChildren<QVTKOpenGLNativeWidget*>())
        if (widget->renderWindow() == endpoint->renderWindow && widget->isVisible())
            return widget->grabFramebuffer();
    return {};
}

struct FrameStats final {
    double nonBackground = 0.0;
    double meanLuma = 0.0;
};

FrameStats AnalyzeFrame(const QImage& image)
{
    FrameStats stats;
    if (image.isNull()) return stats;
    const auto converted = image.convertToFormat(QImage::Format_RGB32);
    std::uint64_t nonBackground = 0;
    long double luma = 0.0L;
    const auto total = static_cast<std::uint64_t>(converted.width()) * converted.height();
    for (int y = 0; y < converted.height(); ++y) {
        const auto* line = reinterpret_cast<const QRgb*>(converted.constScanLine(y));
        for (int x = 0; x < converted.width(); ++x) {
            const int value = qRed(line[x]) + qGreen(line[x]) + qBlue(line[x]);
            luma += value / 3.0L;
            if (value > 24) ++nonBackground;
        }
    }
    if (total) {
        stats.nonBackground = static_cast<double>(nonBackground) / static_cast<double>(total);
        stats.meanLuma = static_cast<double>(luma / static_cast<long double>(total));
    }
    return stats;
}

double ChangedFraction(const QImage& before, const QImage& after)
{
    if (before.isNull() || after.isNull() || before.size() != after.size()) return -1.0;
    std::uint64_t changed = 0;
    const auto a = before.convertToFormat(QImage::Format_RGB32);
    const auto b = after.convertToFormat(QImage::Format_RGB32);
    for (int y = 0; y < a.height(); ++y) {
        const auto* left = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const auto* right = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        for (int x = 0; x < a.width(); ++x)
            if (std::abs(qRed(left[x]) - qRed(right[x])) + std::abs(qGreen(left[x]) - qGreen(right[x]))
                    + std::abs(qBlue(left[x]) - qBlue(right[x])) > 12) ++changed;
    }
    return static_cast<double>(changed) / (static_cast<double>(a.width()) * a.height());
}

// 大坐标表面叠加 ROI 体渲染时，记录 PolyData 目标 mapper 的 vertexMC VBO shift/scale，
// 并给出 3D 帧的前后像素有效性（不是全黑/未调度重绘）。
QJsonObject InspectVboShiftScale(SimRun& run)
{
    QJsonObject report{{"polydataActors", 0}, {"vertexMCMappers", 0}, {"nonIdentityShiftScale", 0},
        {"actors", QJsonArray{}}};
    const auto session = run.window.GetSession();
    if (!session) return report;
    const auto* endpoint = session->GetRenderViewEndpoint("primary-3d");
    if (!endpoint || !endpoint->renderWindow) return report;
    auto* renderer = endpoint->renderWindow->GetRenderers()->GetFirstRenderer();
    if (!renderer) return report;
    int polydata = 0, vertexMappers = 0, shifted = 0;
    QJsonArray actors;
    auto* props = renderer->GetViewProps();
    props->InitTraversal();
    while (auto* prop = props->GetNextProp()) {
        auto* actor = vtkActor::SafeDownCast(prop);
        if (!actor) continue;
        auto* mapper = vtkPolyDataMapper::SafeDownCast(actor->GetMapper());
        if (!mapper || !mapper->GetInput()) continue;
        ++polydata;
        auto* glMapper = vtkOpenGLPolyDataMapper::SafeDownCast(mapper);
        if (!glMapper) continue;
        auto* vbos = glMapper->GetVBOs();
        if (!vbos) continue;
        auto* vbo = vbos->GetVBO("vertexMC");
        if (!vbo) continue;
        ++vertexMappers;
        const bool coordShiftScale = vbo->GetCoordShiftAndScaleEnabled();
        const auto& shift = vbo->GetShift();
        const auto& scale = vbo->GetScale();
        const bool identity = shift.size() == 3 && scale.size() == 3
            && shift[0] == 0.0 && shift[1] == 0.0 && shift[2] == 0.0
            && scale[0] == 1.0 && scale[1] == 1.0 && scale[2] == 1.0;
        if (coordShiftScale && !identity) ++shifted;
        QJsonArray shiftArray, scaleArray;
        for (int axis = 0; axis < 3 && axis < static_cast<int>(shift.size()); ++axis)
            shiftArray.append(shift[static_cast<std::size_t>(axis)]);
        for (int axis = 0; axis < 3 && axis < static_cast<int>(scale.size()); ++axis)
            scaleArray.append(scale[static_cast<std::size_t>(axis)]);
        actors.append(QJsonObject{{"points", QString::number(mapper->GetInput()->GetNumberOfPoints())},
            {"coordShiftScaleEnabled", coordShiftScale},
            {"shift", shiftArray}, {"scale", scaleArray}, {"identity", identity}});
    }
    report["polydataActors"] = polydata;
    report["vertexMCMappers"] = vertexMappers;
    report["nonIdentityShiftScale"] = shifted;
    report["actors"] = actors;
    return report;
}

// ---------------------------------------------------------------------------------------------
// 场景树动作与数据源切换
// ---------------------------------------------------------------------------------------------

QJsonObject FindVolumeNode(SimRun& run, const QString& ref)
{
    return FindTreeNode(run, [&](const QJsonObject& node) {
        return node["ref"].toString() == ref
            && (node["kind"].toString() == QStringLiteral("volume")
                || node["kind"].toString() == QStringLiteral("data")
                || node["isVolume"].toBool());
    });
}

QJsonObject UseDataNode(SimRun& run, const QJsonObject& node, const QString& what)
{
    auto* browser = run.window.GetObjectBrowserForTest();
    Require(browser != nullptr, QStringLiteral("场景树不可用"));
    auto patch = node["patches"].toObject()["UseData"].toObject();
    if (patch.value("graphRevision").toString().isEmpty())
        patch["graphRevision"] = node["ref"].toString();
    patch["$sourceDatasetId"] = node["sourceDatasetId"].toString();
    patch["$objectId"] = node["id"].toString();
    run.Log(QStringLiteral("USE_DATA %1 patch=%2").arg(what, JsonText(patch)));
    browser->onAction(QStringLiteral("Data"), QStringLiteral("UseData"), patch);
    return patch;
}

void WaitInputRevision(SimRun& run, const QString& ref, int timeoutMs, const QString& what)
{
    Require(Wait([&] {
        const auto session = run.window.GetSession();
        const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
        return input && GetRefText(input->dataRevision) == ref;
    }, timeoutMs), QStringLiteral("%1 后输入修订未切换为 %2").arg(what, ref));
}

QString SourceIdForRoi(SimRun& run, const QString& ref)
{
    const auto node = FindRoiNode(run, ref);
    return node.isEmpty() ? QString() : SourceIdOf(node);
}

// ---------------------------------------------------------------------------------------------
// 表面测定 / 表面选区 ROI
// ---------------------------------------------------------------------------------------------

QJsonObject RunSurface(SimRun& run, const std::function<void(PrototypePage*)>& setup,
    int timeoutMs, const QString& what)
{
    auto* page = ShowPage(run, QStringLiteral("surface"));
    setup(page);
    Pump(120);
    const auto before = RecordCount(run);
    auto* button = FindButton(page, QStringLiteral("surface-run"));
    Require(button != nullptr && button->isEnabled(),
        QStringLiteral("%1 前 surface-run 不可用").arg(what));
    QElapsedTimer timer;
    timer.start();
    button->click();
    const auto record = WaitRecord(run, before, QStringLiteral("Surface"),
        QStringLiteral("GlobalAutomatic"), {QStringLiteral("Succeeded")}, timeoutMs);
    run.Log(QStringLiteral("OP_TIMING kind=surface what=%1 status=%2 elapsed_ms=%3")
        .arg(what, record["status"].toString()).arg(timer.elapsed()));
    return QJsonObject{{"status", record["status"]},
        {"result", record["result"].toObject()}, {"parameters", record["parameters"].toObject()},
        {"elapsedMs", timer.elapsed()}};
}

// 从正式表面真实点集取一个表面点，用凸盒 ROI 构造局部表面/ROI 体渲染取证区域。
std::optional<std::array<double, 3>> PickSurfacePoint(SimRun& run, const QString& generation)
{
    const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
        run.window.GetTestFeature("surface-determination"));
    if (!feature) return std::nullopt;
    std::shared_ptr<const SurfaceGenerationSnapshot> snapshot;
    try { snapshot = feature->GetSurfaceSnapshot(GetRef(generation)); }
    catch (const std::exception&) { snapshot = feature->GetSurfaceSnapshot(); }
    if (!snapshot || !snapshot->points || snapshot->points->empty()) return std::nullopt;
    const auto& record = (*snapshot->points)[snapshot->points->size() / 2];
    return std::array<double, 3>{record.positionModel[0], record.positionModel[1],
        record.positionModel[2]};
}

// 正式表面或选区片段的点集包围盒（用于局部表面/选区范围对比）。
QJsonObject SurfaceBounds(SimRun& run, const QString& generation, bool selection)
{
    const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
        run.window.GetTestFeature("surface-determination"));
    if (!feature) return {};
    std::shared_ptr<const SurfaceGenerationSnapshot> snapshot;
    try { snapshot = feature->GetSurfaceSnapshot(GetRef(generation)); }
    catch (const std::exception&) { return {}; }
    if (!snapshot) return {};
    std::array<double, 3> low{std::numeric_limits<double>::max(),
        std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
    std::array<double, 3> high{std::numeric_limits<double>::lowest(),
        std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};
    std::uint64_t points = 0;
    const auto add = [&](const std::array<double, 3>& point) {
        for (int axis = 0; axis < 3; ++axis) {
            low[static_cast<std::size_t>(axis)] = std::min(low[static_cast<std::size_t>(axis)],
                point[static_cast<std::size_t>(axis)]);
            high[static_cast<std::size_t>(axis)] = std::max(high[static_cast<std::size_t>(axis)],
                point[static_cast<std::size_t>(axis)]);
        }
        ++points;
    };
    if (selection) {
        if (snapshot->selection) {
            for (const auto& piece : *snapshot->selection)
                for (const auto& point : piece.points) add(point);
        }
    } else if (snapshot->points) {
        for (const auto& record : *snapshot->points) add(record.positionModel);
    }
    if (!points) return {};
    return {{"points", QString::number(points)},
        {"low", QJsonArray{low[0], low[1], low[2]}},
        {"high", QJsonArray{high[0], high[1], high[2]}}};
}

// 树端“生成 ROI…”：只预填 ROI 页，不读取网格内容。
void PrefillRoiFromSurface(SimRun& run, const QJsonObject& surfaceNode, QString* meshRef)
{
    auto* browser = run.window.GetObjectBrowserForTest();
    Require(browser != nullptr, QStringLiteral("场景树不可用"));
    auto patch = surfaceNode["patches"].toObject()["CreateRoiFromSurface"].toObject();
    Require(!patch.isEmpty(), QStringLiteral("表面节点没有生成 ROI 入口"));
    patch["$sourceDatasetId"] = surfaceNode["sourceDatasetId"].toString();
    patch["$objectId"] = surfaceNode["id"].toString();
    browser->onAction(QStringLiteral("Surface"), QStringLiteral("CreateRoiFromSurface"), patch);
    Pump(200);
    auto* page = ShowPage(run, QStringLiteral("roi"));
    auto* mesh = page->findChild<QLineEdit*>(QStringLiteral("roi-surface-mesh"));
    Require(mesh != nullptr && !mesh->property("refId").toString().isEmpty(),
        QStringLiteral("生成 ROI 未预填正式表面"));
    if (meshRef) *meshRef = mesh->property("refId").toString();
}

QJsonObject RunInteriorRoi(SimRun& run, const QJsonObject& surfaceNode, bool expectReject,
    int timeoutMs)
{
    PrefillRoiFromSurface(run, surfaceNode, nullptr);
    auto* page = ShowPage(run, QStringLiteral("roi"));
    ClickMode(run, page, QStringLiteral("roi-surface-mode"), QStringLiteral("Interior"));
    Pump(100);
    const auto beforeRefs = RoiRefSet(run);
    const auto beforeRecords = RecordCount(run);
    const auto logFrom = WorkbenchLogSize(run);
    const auto consoleFrom = ConsoleLogSize(run);
    auto* confirm = FindButton(page, QStringLiteral("roi-confirm"));
    Require(confirm != nullptr && confirm->isEnabled(), QStringLiteral("内部选区确认按钮不可用"));
    confirm->click();

    QJsonObject detail{{"expectReject", expectReject}};
    if (expectReject) {
        const auto expectedText = QStringLiteral("An open surface cannot define a reliable interior.");
        bool sawUi = false;
        QString uiStatus;
        QString logDelta;
        QString consoleDelta;
        const bool rejected = Wait([&] {
            uiStatus = StatusLabel(page);
            if (uiStatus.contains(QStringLiteral("开放表面"))
                || uiStatus.contains(QStringLiteral("运算结果几何无效"))) sawUi = true;
            logDelta = ReadWorkbenchLogSince(run, logFrom);
            consoleDelta = ReadConsoleLogSince(run, consoleFrom);
            const bool logHit = logDelta.contains(expectedText) || consoleDelta.contains(expectedText);
            // 英文契约文本与中文 UI 提示任一先到都继续等另一项，最多到超时。
            return logHit && sawUi;
        }, timeoutMs);
        Pump(500);
        logDelta = ReadWorkbenchLogSince(run, logFrom);
        consoleDelta = ReadConsoleLogSince(run, consoleFrom);
        const bool logHit = logDelta.contains(expectedText) || consoleDelta.contains(expectedText);
        const auto afterRefs = RoiRefSet(run);
        const bool noNewRoi = afterRefs == beforeRefs;
        const bool noSucceededCommit = FindRecord(run, beforeRecords, [](const QJsonObject& record) {
            return record["module"] == QStringLiteral("Roi") && record["action"] == QStringLiteral("Commit")
                && record["isTerminal"].toBool() && record["status"] == QStringLiteral("Succeeded");
        }).isEmpty();
        // 取消草稿，保留拒收现场的日志/状态证据。
        if (auto* cancel = FindButton(page, QStringLiteral("roi-cancel")); cancel && cancel->isEnabled())
            cancel->click();
        Pump(200);
        detail["uiStatus"] = uiStatus;
        detail["statusSeen"] = sawUi;
        detail["logSeen"] = logHit;
        detail["noNewRoi"] = noNewRoi;
        detail["noSucceededCommit"] = noSucceededCommit;
        Require(rejected || (sawUi && logHit),
            QStringLiteral("开放表面内部选区未被中英文双重拒收：ui=%1 log=%2 logTail=%3 consoleTail=%4")
                .arg(uiStatus, logHit ? QStringLiteral("1") : QStringLiteral("0"),
                    logDelta.right(600), consoleDelta.right(600)));
        Require(sawUi && logHit, QStringLiteral("开放表面拒收缺少 UI 或日志证据"));
        Require(noNewRoi, QStringLiteral("开放表面内部选区仍发布了 ROI"));
        Require(noSucceededCommit, QStringLiteral("开放表面内部选区出现成功 Commit"));
        return detail;
    }
    const auto record = WaitRecord(run, beforeRecords, QStringLiteral("Roi"),
        QStringLiteral("Commit"), {QStringLiteral("Succeeded")}, timeoutMs);
    const auto ref = record["result"].toObject()["roi"].toString();
    std::optional<RoiDescriptor> descriptor;
    Require(Wait([&] {
        if (ref.isEmpty()) { descriptor = WaitNewRoi(run, beforeRefs, 1000, QStringLiteral("Interior ROI")); }
        else descriptor = FindRoiByRef(run, ref);
        return descriptor.has_value();
    }, 15000), QStringLiteral("闭合表面 Interior ROI 未进入目录"));
    const auto metrics = ReadRoiMetrics(run, RoiRef(*descriptor));
    const auto voxels = metrics["voxelCount"].toString().toULongLong();
    Require(voxels > 0, QStringLiteral("闭合表面 Interior ROI 体素为空"));
    detail = RoiDetail(*descriptor, {{"voxelCount", QString::number(voxels)},
        {"bounds", metrics["bounds"]}, {"volumeMM3", metrics["volumeMM3"]}});
    return detail;
}

QJsonObject ExportSurfaceStl(SimRun& run, const QString& path)
{
    auto* page = ShowPage(run, QStringLiteral("surface"));
    // 导出组默认折叠；Collect(visibleOnly=true) 只收可见字段，必须按用户展开路径打开。
    page->SetGroupExpanded(QStringLiteral("采样与文件导出"), true);
    Pump(120);
    SetText(run, page, QStringLiteral("surface-export-path"), path);
    auto* pathEdit = page->findChild<QLineEdit*>(QStringLiteral("surface-export-path"));
    Require(pathEdit != nullptr && QFileInfo(pathEdit->text()) == QFileInfo(path),
        QStringLiteral("表面导出路径未写入控件：%1").arg(pathEdit ? pathEdit->text() : QString()));
    const auto before = RecordCount(run);
    ClickButton(run, FindButton(page, QStringLiteral("surface-export")), QStringLiteral("surface-export"));
    const auto record = WaitRecord(run, before, QStringLiteral("Surface"),
        QStringLiteral("ExportNominalMeshFixture"), {QStringLiteral("Exported")}, 600000);
    Require(Wait([&] { return QFileInfo::exists(path) && QFileInfo(path).size() > 0; }, 30000),
        QStringLiteral("表面 STL 导出文件未落盘 %1").arg(path));
    return QJsonObject{{"path", path}, {"bytes", QFileInfo(path).size()},
        {"result", record["result"].toObject()}};
}

// 对齐页“打开参考文件…”使用真实 QFileDialog（AA_DontUseNativeDialogs 下为 Qt 对话框）。
void PickAlignmentReference(SimRun& run, PrototypePage* page, const QString& path)
{
    QPushButton* open = nullptr;
    for (auto* button : page->findChildren<QPushButton*>(QStringLiteral("prototypeTrailingButton")))
        if (button->text() == QStringLiteral("打开参考文件…")) { open = button; break; }
    Require(open != nullptr, QStringLiteral("对齐页缺少打开参考文件按钮"));
    bool picked = false;
    QElapsedTimer timer;
    timer.start();
    QTimer picker;
    picker.setInterval(50);
    QObject::connect(&picker, &QTimer::timeout, &picker, [&] {
        auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        if (!dialog) {
            if (timer.elapsed() > 15000) dialog = nullptr;
            return;
        }
        auto* edit = dialog->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"));
        if (!edit) return;
        edit->setText(QDir::toNativeSeparators(path));
        picked = true;
        QMetaObject::invokeMethod(dialog, "accept");
    });
    picker.start();
    open->click();
    picker.stop();
    Require(picked, QStringLiteral("对齐参考文件对话框未选中 %1").arg(path));
    auto* target = page->findChild<QLineEdit*>(QStringLiteral("align-target"));
    Require(target && QFileInfo(target->toolTip()) == QFileInfo(path),
        QStringLiteral("对齐参考文件未写入 align-target"));
    Pump(100);
}

// ---------------------------------------------------------------------------------------------
// ROI 创建与运算
// ---------------------------------------------------------------------------------------------

RoiDescriptor RunRoiOperation(SimRun& run, const QString& family, const QString& subOperation,
    const QStringList& refs, const QString& primaryRef,
    const std::function<void(PrototypePage*)>& extraSetup, const QString& what, int timeoutMs)
{
    Require(refs.size() >= 1, QStringLiteral("%1 缺少 ROI 输入").arg(what));
    auto* page = ShowPage(run, QStringLiteral("roi"));
    QStringList names;
    for (const auto& ref : refs) {
        const auto descriptor = FindRoiByRef(run, ref);
        Require(descriptor.has_value(), QStringLiteral("%1 输入 ROI 不可读 %2").arg(what, ref));
        names << RoiName(*descriptor);
    }
    BindRoiInputs(run, names, refs, primaryRef, SourceIdForRoi(run, refs.first()));
    ClickMode(run, page, QStringLiteral("roi-op-family"), family);
    if (family == QStringLiteral("set")) {
        ClickMode(run, page, QStringLiteral("roi-set-operation"), subOperation);
    } else if (family == QStringLiteral("morphology")) {
        ClickMode(run, page, QStringLiteral("roi-morph-operation"), subOperation);
        SetText(run, page, QStringLiteral("roi-morph-radius"), QStringLiteral("2"));
        ClickMode(run, page, QStringLiteral("roi-morph-unit"), QStringLiteral("Millimetres"));
        ClickMode(run, page, QStringLiteral("roi-morph-kernel"), QStringLiteral("Sphere"));
    } else if (family == QStringLiteral("components")) {
        ClickMode(run, page, QStringLiteral("roi-component-operation"), subOperation);
    } else if (family == QStringLiteral("invert")) {
        // 反选只消费输入 ROI；允许域在 extraSetup 中由调用方写入。
    } else if (family == QStringLiteral("transform")) {
        // 矩阵在 extraSetup 中写入。
    }
    if (extraSetup) extraSetup(page);
    Pump(120);
    const auto beforeRefs = RoiRefSet(run);
    const auto beforeRecords = RecordCount(run);
    auto* confirm = FindButton(page, QStringLiteral("roi-confirm"));
    Require(confirm != nullptr && confirm->isEnabled(), QStringLiteral("%1 的 roi-confirm 不可用").arg(what));
    QElapsedTimer timer;
    timer.start();
    confirm->click();
    const auto record = WaitRecord(run, beforeRecords, QStringLiteral("Roi"),
        QStringLiteral("Commit"), {QStringLiteral("Succeeded")}, timeoutMs);
    const auto ref = record["result"].toObject()["roi"].toString();
    std::optional<RoiDescriptor> descriptor;
    Require(Wait([&] {
        if (ref.isEmpty()) descriptor = WaitNewRoi(run, beforeRefs, 1000, what);
        else descriptor = FindRoiByRef(run, ref);
        return descriptor.has_value();
    }, 15000), QStringLiteral("%1 记录成功但目录不可读：%2").arg(what, ref));
    run.Log(QStringLiteral("OP_TIMING kind=roi-op what=%1 family=%2 sub=%3 elapsed_ms=%4")
        .arg(what, family, subOperation).arg(timer.elapsed()));
    return *descriptor;
}

std::uint64_t RoiVoxelCount(SimRun& run, const QString& ref, QJsonObject* metricsOut = nullptr)
{
    const auto metrics = ReadRoiMetrics(run, ref);
    if (metricsOut) *metricsOut = metrics;
    return metrics["voxelCount"].toString().toULongLong();
}

// ---------------------------------------------------------------------------------------------
// 阶段：导入
// ---------------------------------------------------------------------------------------------

struct LegSpec final {
    QString leg;
    QString rawPath;
    QString valueType;
    std::array<int, 3> dims{};
    std::array<double, 3> spacing{};
    bool expectOpenSurface = false;
    // 壁厚搜索距离（mm）；0 表示沿用壁厚页 UI 默认（源数据跨度 span/16）。
    // 薄壁件默认可用；pedal 的 nestedRef 内是直径 9.7–16 mm 的实心钢轴，
    // 默认 2.26925 mm 会让法向射线在到达对侧壁前被搜索上限截断。
    double wallMaxDistanceMm = 0.0;
};

struct LegState final {
    ImageDescriptor original;
    QString originalSourceId;
    VoxelSample material;
    VoxelSample background;
    QString boxRef, sphereRef, cylinderRef, ellipsoidRef, thresholdRef, growRef;
    QString cavityRef, boxSphereIntersectionRef, nestedRef, nestedCylinderIntersectionRef;
    QString erodeRef, dilateRef, openRef, closeRef, invertRef, transformRef;
    QString sampleBackgroundRef, sampleMaterialRef;
    QString fullSurfaceMesh, fullSurfaceGeneration;
    qulonglong fullSurfacePoints = 0;
    double nestedVoxels = 0;
    QJsonObject nestedBounds;
    QString cropOutput;
    QString d1RoiRef, d1SurfaceMesh;
    QString interiorRef;
    QString interiorCombinedRef;
    QString localRegionRef;
};

int sessionViewCount(SimRun& run);

QJsonObject PhaseImport(SimRun& run, const LegSpec& spec)
{
    auto* page = ShowPage(run, QStringLiteral("import"));
    ModalGuard guard(QMessageBox::No);
    ClickMode(run, page, QStringLiteral("import-mode"), QStringLiteral("RawFile"));
    SetText(run, page, QStringLiteral("import-file"), spec.rawPath);
    auto* type = page->findChild<QComboBox*>(QStringLiteral("import-value-type"));
    Require(type != nullptr, QStringLiteral("导入页缺少数据类型"));
    const int typeIndex = type->findData(spec.valueType);
    Require(typeIndex >= 0, QStringLiteral("导入类型 %1 不可选").arg(spec.valueType));
    type->setCurrentIndex(typeIndex);
    SetVector(run, page, QStringLiteral("import-dimension"),
        {static_cast<double>(spec.dims[0]), static_cast<double>(spec.dims[1]),
            static_cast<double>(spec.dims[2])});
    SetVector(run, page, QStringLiteral("import-spacing"),
        {spec.spacing[0], spec.spacing[1], spec.spacing[2]});
    SetVector(run, page, QStringLiteral("import-origin"), {0.0, 0.0, 0.0});
    SetText(run, page, QStringLiteral("import-direction"), QStringLiteral("1 0 0\n0 1 0\n0 0 1"));
    Pump(120);
    auto* action = FindButton(page, QStringLiteral("import-action"));
    Require(action != nullptr && action->isEnabled(), QStringLiteral("导入页脚不可用"));
    action->click();

    const auto matches = [&]() -> std::optional<ImageDescriptor> {
        if (!run.window.HasActiveData()) return std::nullopt;
        const auto session = run.window.GetSession();
        if (!session) return std::nullopt;
        auto input = session->GetImageDescriptor();
        if (!input) return std::nullopt;
        for (int axis = 0; axis < 3; ++axis) {
            if (input->dims[static_cast<std::size_t>(axis)] != spec.dims[static_cast<std::size_t>(axis)])
                return std::nullopt;
            if (std::abs(input->spacing[static_cast<std::size_t>(axis)]
                    - spec.spacing[static_cast<std::size_t>(axis)]) > 1e-9) return std::nullopt;
        }
        return input;
    };
    Require(Wait([&] { return matches().has_value(); }, 1800000),
        QStringLiteral("整卷导入未在期限内激活：guard=%1").arg(guard.Texts().join(" / ")));
    const auto input = *matches();
    Require(guard.Texts().isEmpty(), QStringLiteral("导入期间出现产品弹窗：%1").arg(guard.Texts().join(" / ")));
    WaitViewsSettled(run, 1800000, QStringLiteral("导入"));
    // 导入会为新数据集重建运行时页面；必须从新运行时重新取页。
    page = ShowPage(run, QStringLiteral("import"));
    const auto importStatus = StatusLabel(page);
    const auto loadRecord = FindRecord(run, 0, [&](const QJsonObject& record) {
        return record["module"] == QStringLiteral("Data") && record["action"] == QStringLiteral("Load")
            && record["isTerminal"].toBool() && record["status"] == QStringLiteral("Succeeded")
            && record["parameters"].toObject()["filePath"].toString() == spec.rawPath;
    });
    Require(!loadRecord.isEmpty(), QStringLiteral("整卷导入缺少 Data.Load 成功记录（页面状态：%1）")
        .arg(importStatus));
    return QJsonObject{{"dims", QJsonArray{input.dims[0], input.dims[1], input.dims[2]}},
        {"spacing", QJsonArray{input.spacing[0], input.spacing[1], input.spacing[2]}},
        {"origin", QJsonArray{input.origin[0], input.origin[1], input.origin[2]}},
        {"scalarRange", QJsonArray{input.scalarRange[0], input.scalarRange[1]}},
        {"revision", GetRefText(input.dataRevision)},
        {"valueType", static_cast<int>(input.valueType)},
        {"views", static_cast<int>(sessionViewCount(run))},
        {"importStatus", importStatus}, {"loadStatus", loadRecord["status"]}};
}

int sessionViewCount(SimRun& run)
{
    const auto session = run.window.GetSession();
    return session ? static_cast<int>(session->GetRenderViewStates().size()) : 0;
}

// ---------------------------------------------------------------------------------------------
// 阶段：ROI 多组合与嵌套运算
// ---------------------------------------------------------------------------------------------

std::array<double, 3> ClampCenterInsideVolume(const ImageDescriptor& image,
    std::array<double, 3> point, double halfSize)
{
    std::array<double, 3> mins{}, maxs{};
    for (int axis = 0; axis < 3; ++axis) {
        mins[static_cast<std::size_t>(axis)] = IndexToWorld(image, {0, 0, 0})[static_cast<std::size_t>(axis)];
        maxs[static_cast<std::size_t>(axis)] = IndexToWorld(image,
            {image.dims[0] - 1, image.dims[1] - 1, image.dims[2] - 1})[static_cast<std::size_t>(axis)];
    }
    for (int axis = 0; axis < 3; ++axis) {
        const auto index = static_cast<std::size_t>(axis);
        const double low = mins[index] + halfSize;
        const double high = maxs[index] - halfSize;
        point[index] = low <= high ? std::clamp(point[index], low, high) : 0.5 * (mins[index] + maxs[index]);
    }
    return point;
}

QJsonObject PhaseRoi(SimRun& run, LegState& state)
{
    const auto input = *ActiveImage(run);
    state.original = input;
    state.originalSourceId = FindVolumeNode(run, GetRefText(input.dataRevision))["sourceDatasetId"].toString();
    if (state.originalSourceId.isEmpty())
        state.originalSourceId = FindTreeNode(run, [](const QJsonObject& node) {
            return node["kind"].toString() == QStringLiteral("root");
        })["sourceDatasetId"].toString();
    state.material = FindExtremeSample(run, input, true);
    state.background = FindExtremeSample(run, input, false);
    const auto materialPoint = IndexToWorld(input, state.material.index);
    // 预留 15 mm 边距：20 mm 盒平移 2.32 mm 后仍完整落在源域内，避免边界裁剪混淆体素守恒。
    const auto boxCenter = ClampCenterInsideVolume(input, materialPoint, 15.0);

    QJsonObject created;
    const auto box = CreateRoiByPage(run, QStringLiteral("shape:Box"), QStringLiteral("basic"),
        [&](PrototypePage* p) {
            SetVector(run, p, QStringLiteral("roi-center"), {boxCenter[0], boxCenter[1], boxCenter[2]});
            SetVector(run, p, QStringLiteral("roi-size"), {20.0, 20.0, 20.0});
        });
    state.boxRef = RoiRef(box);
    WaitTreeRoi(run, state.boxRef);
    auto boxMetrics = ReadRoiMetrics(run, state.boxRef);
    const auto boxVoxels = boxMetrics["voxelCount"].toString().toULongLong();
    Require(boxVoxels > 0, QStringLiteral("Box ROI 体素为空"));
    created["box"] = QJsonObject{{"name", RoiName(box)}, {"voxels", boxMetrics["voxelCount"]}};

    auto sphere = CreateRoiByPage(run, QStringLiteral("shape:Sphere"), QStringLiteral("basic"),
        [&](PrototypePage* p) {
            SetVector(run, p, QStringLiteral("roi-center"),
                {boxCenter[0] + 2.0, boxCenter[1], boxCenter[2]});
            SetText(run, p, QStringLiteral("roi-radius"), QStringLiteral("7"));
        });
    state.sphereRef = RoiRef(sphere);
    WaitTreeRoi(run, state.sphereRef);
    const auto sphereVoxels = RoiVoxelCount(run, state.sphereRef);
    created["sphere"] = QJsonObject{{"name", RoiName(sphere)}, {"voxels", QString::number(sphereVoxels)}};

    auto cylinder = CreateRoiByPage(run, QStringLiteral("shape:Cylinder"), QStringLiteral("basic"),
        [&](PrototypePage* p) {
            SetVector(run, p, QStringLiteral("roi-center"), {boxCenter[0], boxCenter[1], boxCenter[2]});
            SetText(run, p, QStringLiteral("roi-radius"), QStringLiteral("6"));
            SetText(run, p, QStringLiteral("roi-height"), QStringLiteral("30"));
            SetVector(run, p, QStringLiteral("roi-axis"), {0.0, 0.0, 1.0});
        });
    state.cylinderRef = RoiRef(cylinder);
    WaitTreeRoi(run, state.cylinderRef);
    const auto cylinderVoxels = RoiVoxelCount(run, state.cylinderRef);
    created["cylinder"] = QJsonObject{{"name", RoiName(cylinder)}, {"voxels", QString::number(cylinderVoxels)}};

    auto ellipsoid = CreateRoiByPage(run, QStringLiteral("shape:Ellipsoid"), QStringLiteral("basic"),
        [&](PrototypePage* p) {
            SetVector(run, p, QStringLiteral("roi-center"),
                {boxCenter[0] - 2.0, boxCenter[1], boxCenter[2]});
            SetVector(run, p, QStringLiteral("roi-size"), {14.0, 10.0, 14.0});
        });
    state.ellipsoidRef = RoiRef(ellipsoid);
    WaitTreeRoi(run, state.ellipsoidRef);
    created["ellipsoid"] = QJsonObject{{"name", RoiName(ellipsoid)},
        {"voxels", QString::number(RoiVoxelCount(run, state.ellipsoidRef))}};

    const double rangeLow = input.scalarRange[0];
    const double rangeHigh = input.scalarRange[1];
    const double thresholdLow = rangeLow + 0.6 * (rangeHigh - rangeLow);
    auto threshold = CreateRoiByPage(run, QStringLiteral("family:threshold"), QStringLiteral("basic"),
        [&](PrototypePage* p) {
            SetVector(run, p, QStringLiteral("roi-threshold-range"), {thresholdLow, rangeHigh});
        });
    state.thresholdRef = RoiRef(threshold);
    WaitTreeRoi(run, state.thresholdRef);
    const auto thresholdVoxels = RoiVoxelCount(run, state.thresholdRef);
    Require(thresholdVoxels > 0, QStringLiteral("灰度选区 ROI 体素为空"));
    created["threshold"] = QJsonObject{{"name", RoiName(threshold)},
        {"voxels", QString::number(thresholdVoxels)}};

    auto grow = CreateRoiByPage(run, QStringLiteral("grow:Static"), QStringLiteral("intermediate"),
        [&](PrototypePage* p) {
            SetText(run, p, QStringLiteral("roi-grow-seeds"),
                QStringLiteral("%1,%2,%3").arg(Number(materialPoint[0]), Number(materialPoint[1]),
                    Number(materialPoint[2])));
            SetVector(run, p, QStringLiteral("roi-grow-range"), {thresholdLow, rangeHigh});
            SetText(run, p, QStringLiteral("roi-grow-tolerance"), QStringLiteral("25"));
            Check(run, p, QStringLiteral("roi-grow-limit-radius"), true);
            SetText(run, p, QStringLiteral("roi-grow-max-radius"), QStringLiteral("10"));
        });
    state.growRef = RoiRef(grow);
    WaitTreeRoi(run, state.growRef);
    const auto growVoxels = RoiVoxelCount(run, state.growRef);
    Require(growVoxels > 0, QStringLiteral("连通生长 ROI 体素为空"));
    created["grow"] = QJsonObject{{"name", RoiName(grow)}, {"voxels", QString::number(growVoxels)}};

    // 空腔差集：Cavity = Box \ Sphere；同一交集用于精确核对差集语义。
    auto boxSphere = RunRoiOperation(run, QStringLiteral("set"), QStringLiteral("intersection"),
        {state.boxRef, state.sphereRef}, QString(), nullptr, QStringLiteral("Box∩Sphere"), 600000);
    state.boxSphereIntersectionRef = RoiRef(boxSphere);
    const auto boxSphereVoxels = RoiVoxelCount(run, state.boxSphereIntersectionRef);
    // 球完全位于盒内时交集应与球体素一致；只要求非空、不超过球且严格小于盒。
    Require(boxSphereVoxels > 0 && boxSphereVoxels <= sphereVoxels && boxSphereVoxels < boxVoxels,
        QStringLiteral("Box∩Sphere 交集体素不符合嵌套预期：inter=%1 sphere=%2 box=%3")
            .arg(boxSphereVoxels).arg(sphereVoxels).arg(boxVoxels));
    auto cavity = RunRoiOperation(run, QStringLiteral("set"), QStringLiteral("difference"),
        {state.boxRef, state.sphereRef}, state.boxRef, nullptr, QStringLiteral("Box-Sphere"), 600000);
    state.cavityRef = RoiRef(cavity);
    const auto cavityVoxels = RoiVoxelCount(run, state.cavityRef);
    Require(cavityVoxels == boxVoxels - boxSphereVoxels,
        QStringLiteral("空腔差集不满足 Box-Sphere 体素守恒：%1 != %2 - %3")
            .arg(cavityVoxels).arg(boxVoxels).arg(boxSphereVoxels));
    Require(cavityVoxels > 0, QStringLiteral("空腔差集为空（球内空心未保留壳体）"));
    created["cavity"] = QJsonObject{{"name", RoiName(cavity)}, {"voxels", QString::number(cavityVoxels)},
        {"boxVoxels", QString::number(boxVoxels)}, {"intersectionVoxels", QString::number(boxSphereVoxels)}};

    // 嵌套组合：(Box \ Sphere) ∪ Cylinder。
    auto cavityCylinder = RunRoiOperation(run, QStringLiteral("set"), QStringLiteral("intersection"),
        {state.cavityRef, state.cylinderRef}, QString(), nullptr,
        QStringLiteral("Cavity∩Cylinder"), 600000);
    state.nestedCylinderIntersectionRef = RoiRef(cavityCylinder);
    const auto cavityCylinderVoxels = RoiVoxelCount(run, state.nestedCylinderIntersectionRef);
    auto nested = RunRoiOperation(run, QStringLiteral("set"), QStringLiteral("union"),
        {state.cavityRef, state.cylinderRef}, QString(), nullptr,
        QStringLiteral("Cavity∪Cylinder"), 600000);
    state.nestedRef = RoiRef(nested);
    QJsonObject nestedMetrics;
    state.nestedVoxels = static_cast<double>(RoiVoxelCount(run, state.nestedRef, &nestedMetrics));
    state.nestedBounds = nestedMetrics;
    Require(static_cast<qulonglong>(state.nestedVoxels) == cavityVoxels + cylinderVoxels
            - cavityCylinderVoxels,
        QStringLiteral("嵌套并集不满足体素守恒"));
    created["nested"] = QJsonObject{{"name", RoiName(nested)},
        {"voxels", QString::number(static_cast<qulonglong>(state.nestedVoxels))},
        {"bounds", nestedMetrics["bounds"]}, {"volumeMM3", nestedMetrics["volumeMM3"]}};

    // 形态学链。
    auto erode = RunRoiOperation(run, QStringLiteral("morphology"), QStringLiteral("erode"),
        {state.nestedRef}, QString(), nullptr, QStringLiteral("Erode"), 600000);
    state.erodeRef = RoiRef(erode);
    const auto erodeVoxels = RoiVoxelCount(run, state.erodeRef);
    auto dilate = RunRoiOperation(run, QStringLiteral("morphology"), QStringLiteral("dilate"),
        {state.nestedRef}, QString(), nullptr, QStringLiteral("Dilate"), 600000);
    state.dilateRef = RoiRef(dilate);
    const auto dilateVoxels = RoiVoxelCount(run, state.dilateRef);
    auto open = RunRoiOperation(run, QStringLiteral("morphology"), QStringLiteral("open"),
        {state.nestedRef}, QString(), nullptr, QStringLiteral("Open"), 600000);
    state.openRef = RoiRef(open);
    const auto openVoxels = RoiVoxelCount(run, state.openRef);
    auto close = RunRoiOperation(run, QStringLiteral("morphology"), QStringLiteral("close"),
        {state.nestedRef}, QString(), nullptr, QStringLiteral("Close"), 600000);
    state.closeRef = RoiRef(close);
    const auto closeVoxels = RoiVoxelCount(run, state.closeRef);
    Require(erodeVoxels < static_cast<quint64>(state.nestedVoxels)
            && dilateVoxels > static_cast<quint64>(state.nestedVoxels)
            && openVoxels <= static_cast<quint64>(state.nestedVoxels)
            && closeVoxels >= static_cast<quint64>(state.nestedVoxels),
        QStringLiteral("形态学链体素不满足 Erode<Base<Dilate / Open<=Base<=Close"));
    created["morphology"] = QJsonObject{{"erode", QString::number(erodeVoxels)},
        {"base", QString::number(static_cast<qulonglong>(state.nestedVoxels))},
        {"dilate", QString::number(dilateVoxels)}, {"open", QString::number(openVoxels)},
        {"close", QString::number(closeVoxels)}};

    // 反选 + 变换。
    auto invert = RunRoiOperation(run, QStringLiteral("invert"), QString(),
        {state.cavityRef}, QString(), [&](PrototypePage* p) {
            SetText(run, p, QStringLiteral("roi-invert-domain"), state.boxRef);
        }, QStringLiteral("Invert"), 600000);
    state.invertRef = RoiRef(invert);
    const auto invertVoxels = RoiVoxelCount(run, state.invertRef);
    Require(invertVoxels == boxVoxels - cavityVoxels,
        QStringLiteral("反选未在 Box 允许域内精确取补：%1 != %2 - %3")
            .arg(invertVoxels).arg(boxVoxels).arg(cavityVoxels));
    auto transform = RunRoiOperation(run, QStringLiteral("transform"), QString(),
        {state.cavityRef}, QString(), [&](PrototypePage* p) {
            // 20 个体素（X 轴）的整数平移：索引域重采样应保持体素总数不变。
            const double shift = 20.0 * input.spacing[0];
            SetText(run, p, QStringLiteral("roi-transform-matrix"),
                QStringLiteral("1 0 0 %1\n0 1 0 0\n0 0 1 0\n0 0 0 1").arg(Number(shift)));
        }, QStringLiteral("Transform"), 600000);
    state.transformRef = RoiRef(transform);
    QJsonObject transformMetrics;
    const auto transformVoxels = RoiVoxelCount(run, state.transformRef, &transformMetrics);
    const auto cavityMetrics = ReadRoiMetrics(run, state.cavityRef);
    const auto cavityBounds = cavityMetrics["bounds"].toArray();
    const auto transformBounds = transformMetrics["bounds"].toArray();
    Require(transformBounds.size() == 6 && cavityBounds.size() == 6,
        QStringLiteral("变换 ROI 包围盒不可读"));
    const double expectedShift = 20.0 * input.spacing[0];
    const double shiftX = transformBounds[0].toDouble() - cavityBounds[0].toDouble();
    Require(std::abs(shiftX - expectedShift) < 0.5 * input.spacing[0],
        QStringLiteral("变换 ROI 的 X 包围盒未按 %1 mm 平移：%2").arg(expectedShift).arg(shiftX));
    // 整数体素平移的体素集合对曲面/复合 ROI 只能一致到浮点边界量化：0.06 mm 间距下
    // 20 体素=1.2 mm 的球面判定会有极少数边界体素翻转（pocketwatch 全卷实测
    // 30,052,283 vs 30,052,279，Δ=4，约 1.3e-7）。仍以绝对+相对双上限校验；
    // 错轴、错量或丢域会远超该边界，不能靠此容差通过。
    const quint64 voxelDelta = transformVoxels >= cavityVoxels
        ? transformVoxels - cavityVoxels : cavityVoxels - transformVoxels;
    const quint64 voxelTolerance = std::max<quint64>(64, cavityVoxels / 1000000);
    Require(voxelDelta <= voxelTolerance,
        QStringLiteral("整数体素平移改变 ROI 体素数超出边界量化：%1 vs %2，Δ=%3 > %4")
            .arg(transformVoxels).arg(cavityVoxels).arg(voxelDelta).arg(voxelTolerance));
    created["invert"] = QJsonObject{{"voxels", QString::number(invertVoxels)}};
    created["transform"] = QJsonObject{{"voxels", QString::number(transformVoxels)},
        {"voxelDelta", QString::number(voxelDelta)}, {"voxelTolerance", QString::number(voxelTolerance)},
        {"shiftX", shiftX}, {"bounds", transformMetrics["bounds"]}};

    // 场景树显隐：节点勾选的 Visibility/SetVolumeVisible 与恢复。
    const auto boxNode = FindRoiNode(run, state.boxRef);
    const auto boxTitle = boxNode["title"].toString();
    Require(!boxTitle.isEmpty(), QStringLiteral("Box 树节点标题为空"));
    SetRoiVisible(run, boxTitle, false, state.originalSourceId);
    Pump(300);
    SetRoiVisible(run, boxTitle, true, state.originalSourceId);
    Pump(300);
    created["treeVisibility"] = true;
    run.summary["roi"] = created;
    return created;
}

// ---------------------------------------------------------------------------------------------
// 阶段：表面测定全模式
// ---------------------------------------------------------------------------------------------

QJsonObject PhaseSurface(SimRun& run, LegState& state, const LegSpec& spec)
{
    QJsonObject detail;
    const auto full = RunSurface(run, [](PrototypePage*) {}, 1800000, QStringLiteral("GlobalAutomatic"));
    const auto fullResult = full["result"].toObject();
    const auto fullParameters = full["parameters"].toObject();
    const auto pointsValue = fullResult["acceptedPoints"].toString().isEmpty()
        ? fullResult["points"].toString() : fullResult["acceptedPoints"].toString();
    state.fullSurfacePoints = pointsValue.toULongLong();
    state.fullSurfaceMesh = fullResult["mesh"].toString();
    state.fullSurfaceGeneration = fullResult["generation"].toString();
    Require(!state.fullSurfaceMesh.isEmpty() && state.fullSurfacePoints > 0,
        QStringLiteral("全量自动表面未发布：%1").arg(JsonText(fullResult)));
    detail["full"] = QJsonObject{{"mesh", state.fullSurfaceMesh},
        {"generation", state.fullSurfaceGeneration}, {"points", pointsValue},
        {"objectCount", fullResult["objectCount"]},
        {"method", fullResult["method"]}, {"roiUsage", fullResult["roiUsage"]},
        {"parameters", fullParameters}};
    const auto surfaceNode = WaitTreeNode(run, [&](const QJsonObject& node) {
        return node["kind"].toString() == QStringLiteral("surface")
            && node["ref"].toString() == state.fullSurfaceMesh;
    }, 30000, QStringLiteral("正式表面节点"));
    // LocalSurface 需要凸裁剪域：取正式表面真实点构造 8 mm 盒 ROI（非并集 ROI）。
    const auto surfacePoint = PickSurfacePoint(run, state.fullSurfaceGeneration);
    Require(surfacePoint.has_value(), QStringLiteral("正式表面点集不可读"));
    const auto localRoi = CreateRoiByPage(run, QStringLiteral("shape:Box"), QStringLiteral("basic"),
        [&](PrototypePage* p) {
            SetVector(run, p, QStringLiteral("roi-center"),
                {(*surfacePoint)[0], (*surfacePoint)[1], (*surfacePoint)[2]});
            SetVector(run, p, QStringLiteral("roi-size"), {8.0, 8.0, 8.0});
        });
    state.localRegionRef = RoiRef(localRoi);
    WaitTreeRoi(run, state.localRegionRef);
    detail["localRegion"] = QJsonObject{{"name", RoiName(localRoi)},
        {"ref", state.localRegionRef},
        {"center", QJsonArray{(*surfacePoint)[0], (*surfacePoint)[1], (*surfacePoint)[2]}}};

    if (spec.expectOpenSurface) {
        detail["interior"] = RunInteriorRoi(run, surfaceNode, true, 240000);
    } else {
        const auto interior = RunInteriorRoi(run, surfaceNode, false, 1800000);
        state.interiorRef = interior["ref"].toString();
        detail["interior"] = interior;
        // Leg 2：闭合表面 Interior ROI 与几何 Box/Cylinder 组合运算。
        if (!state.boxRef.isEmpty() && !state.cylinderRef.isEmpty()) {
            auto combined = RunRoiOperation(run, QStringLiteral("set"), QStringLiteral("union"),
                {state.interiorRef, state.boxRef, state.cylinderRef}, QString(), nullptr,
                QStringLiteral("Interior∪Box∪Cylinder"), 1800000);
            state.interiorCombinedRef = RoiRef(combined);
            WaitTreeRoi(run, state.interiorCombinedRef);
            detail["interiorCombined"] = QJsonObject{{"name", RoiName(combined)},
                {"ref", state.interiorCombinedRef},
                {"voxels", QString::number(RoiVoxelCount(run, state.interiorCombinedRef))}};
        }
    }

    // 样本 ROI 定阈值：两个真实材料/背景样本；先验证缺省样本被前端中文拦下。
    auto* page = ShowPage(run, QStringLiteral("surface"));
    ClickMode(run, page, QStringLiteral("surface-source"), QStringLiteral("roiSamples"));
    SetText(run, page, QStringLiteral("surface-bg-roi"), QString());
    SetText(run, page, QStringLiteral("surface-mat-roi"), QString());
    Pump(80);
    {
        const auto before = RecordCount(run);
        auto* button = FindButton(page, QStringLiteral("surface-run"));
        Require(button && button->isEnabled(), QStringLiteral("样本阈值缺省时 surface-run 不可用"));
        button->click();
        bool sawStatus = false;
        QString status;
        Wait([&] {
            status = StatusLabel(page);
            sawStatus = status.contains(QStringLiteral("请选择背景样本 ROI 与材料样本 ROI"));
            return sawStatus;
        }, 30000);
        Require(sawStatus, QStringLiteral("缺少样本 ROI 未被前端中文校验拦下：%1").arg(status));
        Require(RecordCount(run) == before, QStringLiteral("缺少样本 ROI 仍提交了业务记录"));
        detail["missingSamplesStatus"] = status;
    }
    // 背景/材料样本 Box（2 mm 立方，位于真实极值区域）。
    const auto backgroundPoint = IndexToWorld(state.original, state.background.index);
    const auto materialPoint = IndexToWorld(state.original, state.material.index);
    const auto sampleBox = [&](const std::array<double, 3>& center, const QString& label) {
        const auto roi = CreateRoiByPage(run, QStringLiteral("shape:Box"), QStringLiteral("basic"),
            [&](PrototypePage* p) {
                SetVector(run, p, QStringLiteral("roi-center"), {center[0], center[1], center[2]});
                SetVector(run, p, QStringLiteral("roi-size"), {2.0, 2.0, 2.0});
            });
        run.Log(QStringLiteral("SURFACE_SAMPLE_ROI %1 name=%2").arg(label, RoiName(roi)));
        return RoiRef(roi);
    };
    state.sampleBackgroundRef = sampleBox(backgroundPoint, QStringLiteral("background"));
    state.sampleMaterialRef = sampleBox(materialPoint, QStringLiteral("material"));
    page = ShowPage(run, QStringLiteral("surface"));
    ClickMode(run, page, QStringLiteral("surface-source"), QStringLiteral("roiSamples"));
    SetText(run, page, QStringLiteral("surface-bg-roi"), state.sampleBackgroundRef);
    SetText(run, page, QStringLiteral("surface-mat-roi"), state.sampleMaterialRef);
    Pump(120);
    const auto meanIso = RunSurface(run, [](PrototypePage*) {}, 1800000,
        QStringLiteral("RoiMeanIso50"));
    const auto meanResult = meanIso["result"].toObject();
    const auto meanParameters = meanIso["parameters"].toObject();
    Require(meanParameters["method"].toString() == QStringLiteral("RoiMeanIso50")
            && meanResult["method"].toInt(8) == 8,
        QStringLiteral("样本阈值表面未按 RoiMeanIso50 执行：%1").arg(JsonText(meanResult)));
    detail["roiMeanIso50"] = QJsonObject{{"mesh", meanResult["mesh"]},
        {"points", meanResult["acceptedPoints"].toString().isEmpty()
            ? meanResult["points"] : meanResult["acceptedPoints"]},
        {"backgroundMean", meanParameters["backgroundMean"]},
        {"materialMean", meanParameters["materialMean"]},
        {"iso", meanParameters["initialIsoValue"]},
        {"method", meanParameters["method"]}, {"parameters", meanParameters}};

    // 局部表面：默认 4 体素 halo 与显式 0.0 紧贴轮廓对比（凸盒 ROI）。
    page = ShowPage(run, QStringLiteral("surface"));
    ClickMode(run, page, QStringLiteral("surface-source"), QStringLiteral("auto"));
    Require(!state.localRegionRef.isEmpty(), QStringLiteral("局部表面缺少凸选区 ROI"));
    SetText(run, page, QStringLiteral("surface-region"), state.localRegionRef);
    ClickMode(run, page, QStringLiteral("surface-roi-mode"), QStringLiteral("LocalSurface"));
    SetText(run, page, QStringLiteral("surface-search-distance"), QString());
    Pump(100);
    const auto localDefault = RunSurface(run, [](PrototypePage*) {}, 1800000,
        QStringLiteral("LocalSurface 默认搜索距离"));
    const auto localDefaultResult = localDefault["result"].toObject();
    const auto localDefaultPoints = localDefaultResult["acceptedPoints"].toString().isEmpty()
        ? localDefaultResult["points"].toString() : localDefaultResult["acceptedPoints"].toString();
    Require(localDefaultPoints.toULongLong() > 0,
        QStringLiteral("LocalSurface 默认搜索距离未生成点：%1").arg(JsonText(localDefaultResult)));
    page = ShowPage(run, QStringLiteral("surface"));
    SetText(run, page, QStringLiteral("surface-search-distance"), QStringLiteral("0.0"));
    Pump(100);
    const auto localTight = RunSurface(run, [](PrototypePage*) {}, 1800000,
        QStringLiteral("LocalSurface 0.0"));
    const auto localTightResult = localTight["result"].toObject();
    const auto localTightPoints = localTightResult["acceptedPoints"].toString().isEmpty()
        ? localTightResult["points"].toString() : localTightResult["acceptedPoints"].toString();
    Require(localTightPoints.toULongLong() > 0,
        QStringLiteral("LocalSurface 0.0 未生成点"));
    Require(localTightPoints != localDefaultPoints
            || localTightResult["mesh"].toString() != localDefaultResult["mesh"].toString(),
        QStringLiteral("局部搜索距离留空与 0.0 输出完全相同，无法区分语义"));
    detail["localSurface"] = QJsonObject{{"defaultPoints", localDefaultPoints},
        {"tightPoints", localTightPoints},
        {"defaultMesh", localDefaultResult["mesh"]}, {"tightMesh", localTightResult["mesh"]},
        {"defaultBounds", SurfaceBounds(run, localDefaultResult["generation"].toString(), false)},
        {"tightBounds", SurfaceBounds(run, localTightResult["generation"].toString(), false)},
        {"searchDistanceDefault", localDefault["parameters"].toObject()["searchDistanceMM"]},
        {"searchDistanceZero", localTight["parameters"].toObject()["searchDistanceMM"]}};
    // 负数非法距离必须被页面中文拦截且不产生业务记录。
    page = ShowPage(run, QStringLiteral("surface"));
    SetText(run, page, QStringLiteral("surface-search-distance"), QStringLiteral("-1"));
    Pump(80);
    {
        const auto before = RecordCount(run);
        auto* button = FindButton(page, QStringLiteral("surface-run"));
        Require(button && button->isEnabled(), QStringLiteral("负搜索距离时 surface-run 不可用"));
        button->click();
        bool sawStatus = false;
        QString status;
        Wait([&] {
            status = StatusLabel(page);
            sawStatus = status.contains(QStringLiteral("局部搜索距离须为非负有限数值"));
            return sawStatus;
        }, 30000);
        Require(sawStatus, QStringLiteral("负搜索距离未被前端拦截：%1").arg(status));
        Require(RecordCount(run) == before, QStringLiteral("负搜索距离仍提交了业务记录"));
        detail["negativeDistanceStatus"] = status;
    }
    // 表面选区裁片：网格仍是完整表面，选区面积/选区网格单独给出。
    page = ShowPage(run, QStringLiteral("surface"));
    SetText(run, page, QStringLiteral("surface-search-distance"), QString());
    SetText(run, page, QStringLiteral("surface-region"),
        spec.expectOpenSurface ? state.nestedRef : state.interiorRef);
    if (auto* selectionMode = page->findChild<QAbstractButton*>(
            QStringLiteral("surface-roi-mode-SelectionOnly"))) {
        Require(selectionMode->text().contains(QStringLiteral("完整表面")),
            QStringLiteral("选区裁片按钮未标注“完整表面”，用户会误以为网格被 ROI 裁剪：%1")
                .arg(selectionMode->text()));
    }
    ClickMode(run, page, QStringLiteral("surface-roi-mode"), QStringLiteral("SelectionOnly"));
    Pump(100);
    const auto selection = RunSurface(run, [](PrototypePage*) {}, 1800000,
        QStringLiteral("SelectionOnly"));
    const auto selectionResult = selection["result"].toObject();
    const auto selectionPoints = selectionResult["acceptedPoints"].toString().isEmpty()
        ? selectionResult["points"].toString() : selectionResult["acceptedPoints"].toString();
    Require(selectionPoints == pointsValue,
        QStringLiteral("SelectionOnly 改变了完整表面点数：%1 vs %2").arg(selectionPoints, pointsValue));
    Require(selectionResult["selectedAreaMM2"].toDouble() > 0.0,
        QStringLiteral("SelectionOnly 选区面积为 0"));
    Require(!selectionResult["selectionMesh"].toString().isEmpty(),
        QStringLiteral("SelectionOnly 未生成选区网格"));
    // 裁片模式必须在结果文案里明确“完整表面 + 橙色高亮”，避免用户把整瓶白表面
    // 误当成 ROI 局部结果；同时给出切到局部表面的下一步。
    Pump(200);
    auto* summaryPage = ShowPage(run, QStringLiteral("surface"));
    const auto* selectionSummary = summaryPage
        ? summaryPage->findChild<QLabel*>(QStringLiteral("surface-selection-summary")) : nullptr;
    Require(selectionSummary
            && selectionSummary->text().contains(QStringLiteral("完整表面"))
            && selectionSummary->text().contains(QStringLiteral("橙色"))
            && selectionSummary->text().contains(QStringLiteral("局部表面")),
        QStringLiteral("选区裁片结果未明确标注完整表面/橙色选区/局部表面入口：%1")
            .arg(selectionSummary ? selectionSummary->text() : QStringLiteral("<missing>")));
    // 选区片段包围盒必须落在组合 ROI 包围盒内（0.5 mm 容差覆盖离散边界）。
    const auto selectionBounds = SurfaceBounds(run, selectionResult["generation"].toString(), true);
    Require(!selectionBounds.isEmpty(), QStringLiteral("SelectionOnly 选区点集不可读"));
    const auto selectionLow = selectionBounds["low"].toArray();
    const auto selectionHigh = selectionBounds["high"].toArray();
    const auto roiBounds = state.nestedBounds["bounds"].toArray();
    if (spec.expectOpenSurface && roiBounds.size() == 6) {
        for (int axis = 0; axis < 3; ++axis) {
            Require(selectionLow[axis].toDouble() >= roiBounds[axis * 2].toDouble() - 0.5
                    && selectionHigh[axis].toDouble() <= roiBounds[axis * 2 + 1].toDouble() + 0.5,
                QStringLiteral("SelectionOnly 选区超出组合 ROI（轴 %1）").arg(axis));
        }
    }
    detail["selectionOnly"] = QJsonObject{{"points", selectionPoints},
        {"selectedAreaMM2", selectionResult["selectedAreaMM2"]},
        {"selectionMesh", selectionResult["selectionMesh"]},
        {"selectionBounds", selectionBounds},
        {"parameters", selection["parameters"]}};

    // 大坐标全尺寸表面上叠加 ROI 体渲染：VBO shift/scale 与真实 3D 帧有效性。
    const auto beforeFrame = CapturePrimary3D(run);
    page = ShowPage(run, QStringLiteral("roi"));
    ClickMode(run, page, QStringLiteral("roi-task"), QStringLiteral("display"));
    SetText(run, page, QStringLiteral("roi-display-roi"), state.localRegionRef);
    Check(run, page, QStringLiteral("roi-volume-enabled"), true);
    Pump(100);
    {
        const auto before = RecordCount(run);
        ClickButton(run, FindButton(page, QStringLiteral("roi-present")), QStringLiteral("roi-present"));
        (void)WaitRecord(run, before, QStringLiteral("Roi"), QStringLiteral("SetPresentation"),
            {QStringLiteral("Succeeded")}, 120000);
    }
    WaitViewsSettled(run, 120000, QStringLiteral("ROI 体渲染"));
    Pump(400);
    const auto afterFrame = CapturePrimary3D(run);
    const auto beforeStats = AnalyzeFrame(beforeFrame);
    const auto afterStats = AnalyzeFrame(afterFrame);
    const auto changed = ChangedFraction(beforeFrame, afterFrame);
    Require(!afterFrame.isNull() && afterStats.nonBackground > 0.002,
        QStringLiteral("ROI 体渲染后 3D 帧全黑"));
    Require(changed > 0.0002,
        QStringLiteral("ROI 体渲染未改变 3D 帧：%1").arg(changed));
    detail["roiVolumeEffect"] = QJsonObject{{"beforeNonBackground", beforeStats.nonBackground},
        {"afterNonBackground", afterStats.nonBackground}, {"changedFraction", changed},
        {"vbo", InspectVboShiftScale(run)}};

    run.summary["surface"] = detail;
    return detail;
}

// ---------------------------------------------------------------------------------------------
// 阶段：配准对齐 + 体素体积
// ---------------------------------------------------------------------------------------------

std::array<int, 6> ExtentFromBounds(const ImageDescriptor& image, const QJsonArray& bounds)
{
    Require(bounds.size() == 6, QStringLiteral("ROI bounds 不是 6 个元素"));
    std::array<double, 3> minPoint{}, maxPoint{};
    for (int axis = 0; axis < 3; ++axis) {
        minPoint[static_cast<std::size_t>(axis)] = bounds[axis * 2].toDouble();
        maxPoint[static_cast<std::size_t>(axis)] = bounds[axis * 2 + 1].toDouble();
    }
    std::array<int, 6> extent{};
    for (int axis = 0; axis < 3; ++axis) {
        const auto project = [&](const std::array<double, 3>& point) {
            double index = 0.0;
            for (int row = 0; row < 3; ++row)
                index += image.direction[static_cast<std::size_t>(row * 3 + axis)]
                    * (point[static_cast<std::size_t>(row)] - image.origin[static_cast<std::size_t>(row)]);
            return index / image.spacing[static_cast<std::size_t>(axis)];
        };
        int low = static_cast<int>(std::floor(project(minPoint)));
        int high = static_cast<int>(std::ceil(project(maxPoint)));
        low = std::clamp(low, 0, image.dims[static_cast<std::size_t>(axis)] - 1);
        high = std::clamp(high, 0, image.dims[static_cast<std::size_t>(axis)] - 1);
        extent[axis * 2] = low;
        extent[axis * 2 + 1] = high;
    }
    return extent;
}

// 用正式表面自身构造 ConstrainedBestFit 参考文档：真实点集的自对应应解出单位变换。
// 参考文档仍是产品支持的真实 JSON 参考输入（synthetic-regression 声明），走完整 UI 导入/配方/求解链。
QJsonObject BuildIdentityAlignmentReference(SimRun& run, const QString& path, const QString& meshRef,
    const QString& generation)
{
    auto* panel = run.window.GetModule(QStringLiteral("Alignment"));
    Require(panel != nullptr, QStringLiteral("Alignment 模块缺失"));
    QFile::remove(path);
    const auto before = RecordCount(run);
    panel->SetParameterPatch(QStringLiteral("ExportConstrainedBestFitTemplate"),
        {{"outputPath", path}});
    panel->SendAction(QStringLiteral("ExportConstrainedBestFitTemplate"),
        panel->GetActionParameters(QStringLiteral("ExportConstrainedBestFitTemplate")));
    (void)WaitRecord(run, before, QStringLiteral("Alignment"),
        QStringLiteral("ExportConstrainedBestFitTemplate"), {QStringLiteral("TemplateExported")}, 120000);
    QFile file(path);
    Require(file.open(QIODevice::ReadOnly), QStringLiteral("对齐参考模板不可读 %1").arg(path));
    auto document = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    Require(document.contains("recipe"), QStringLiteral("对齐参考模板缺少 recipe"));
    document["evidenceKind"] = QStringLiteral("synthetic-regression");
    document["provenance"] = QStringLiteral(
        "Batch 17 全尺寸 CT UI 链模拟：正式表面自身点对点参考，验证单位对齐与偏差 ROI 链。");
    auto recipe = document["recipe"].toObject();
    recipe["method"] = QStringLiteral("ConstrainedBestFit");
    recipe["exactMesh"] = QStringLiteral("$mesh");
    // 名义数据必须是可读的正式表面网格，偏差评价入口才可用；这里就是同一正式表面。
    recipe["nominalData"] = meshRef;
    recipe["geometries"] = QJsonArray{};
    recipe["constraints"] = QJsonArray{};
    recipe["datumCount"] = 0;
    recipe["maxPairDistance"] = 1.0;
    recipe["minPairCoverage"] = 0.25;
    const auto feature = std::dynamic_pointer_cast<SurfaceDeterminationHostFeature>(
        run.window.GetTestFeature("surface-determination"));
    Require(feature != nullptr, QStringLiteral("表面 Feature 不可用"));
    std::shared_ptr<const SurfaceGenerationSnapshot> snapshot;
    try { snapshot = feature->GetSurfaceSnapshot(GetRef(generation)); }
    catch (const std::exception&) { snapshot = feature->GetSurfaceSnapshot(); }
    Require(snapshot && snapshot->points && snapshot->points->size() >= 16,
        QStringLiteral("正式表面点集不足以构造参考"));
    QJsonArray pairs;
    const auto count = snapshot->points->size();
    for (int step = 0; step < 12; ++step) {
        const auto index = static_cast<std::size_t>(static_cast<double>(count - 1) * step / 11.0);
        const auto& point = (*snapshot->points)[index];
        pairs.append(QJsonObject{{"vertexId", QString::number(index)},
            {"nominalPoint", QJsonArray{point.positionModel[0], point.positionModel[1],
                point.positionModel[2]}},
            {"weight", 1.0}});
    }
    recipe["fitPairs"] = pairs;
    document["recipe"] = recipe;
    QSaveFile output(path);
    Require(output.open(QIODevice::WriteOnly), QStringLiteral("参考文档不可写 %1").arg(path));
    output.write(QJsonDocument(document).toJson(QJsonDocument::Indented));
    Require(output.commit(), QStringLiteral("参考文档提交失败 %1").arg(path));
    return QJsonObject{{"path", path}, {"pairs", pairs.size()},
        {"points", QString::number(count)}};
}

QJsonObject PhaseMeasure(SimRun& run, LegState& state, const LegSpec& spec)
{
    QJsonObject detail;
    // 对齐/偏差以当前正式测量表面为输入。先做一次局部表面测量，把测量表面收敛到
    // 局部网格，避免对整卷 4.7M 点表面做 CPU 偏差评价（本构建没有 CUDA 偏差后端）。
    auto* measurePage = ShowPage(run, QStringLiteral("surface"));
    ClickMode(run, measurePage, QStringLiteral("surface-source"), QStringLiteral("auto"));
    Require(!state.localRegionRef.isEmpty(), QStringLiteral("对齐测量缺少局部选区 ROI"));
    SetText(run, measurePage, QStringLiteral("surface-region"), state.localRegionRef);
    ClickMode(run, measurePage, QStringLiteral("surface-roi-mode"), QStringLiteral("LocalSurface"));
    SetText(run, measurePage, QStringLiteral("surface-search-distance"), QString());
    Pump(100);
    const auto measureSurface = RunSurface(run, [](PrototypePage*) {}, 1800000,
        QStringLiteral("measure LocalSurface"));
    const auto measureResult = measureSurface["result"].toObject();
    const QString measureMesh = measureResult["mesh"].toString();
    const QString measureGeneration = measureResult["generation"].toString();
    Require(!measureMesh.isEmpty() && !measureGeneration.isEmpty(),
        QStringLiteral("对齐测量表面未发布：%1").arg(JsonText(measureResult)));
    detail["measurementSurface"] = QJsonObject{{"mesh", measureMesh},
        {"generation", measureGeneration},
        {"points", measureResult["acceptedPoints"].toString().isEmpty()
            ? measureResult["points"] : measureResult["acceptedPoints"]}};
    auto* page = ShowPage(run, QStringLiteral("alignment"));
    ClickMode(run, page, QStringLiteral("alignment-tabs"), QStringLiteral("volume"));
    auto* method = page->findChild<QComboBox*>(QStringLiteral("m-volume-method"));
    Require(method != nullptr, QStringLiteral("体素体积方法控件缺失"));
    method->setCurrentIndex(std::max(0, method->findData(QStringLiteral("Count"))));
    SetText(run, page, QStringLiteral("volume-min"), Number(state.original.scalarRange[0]));
    SetText(run, page, QStringLiteral("volume-max"), Number(state.original.scalarRange[1]));
    Pump(100);
    const auto fullRecord = ClickFooter(run, page, QStringLiteral("alignment-volume"),
        QStringLiteral("Alignment"), QStringLiteral("EvaluateVoxelVolume"),
        {QStringLiteral("FullyDetermined")}, 900000);
    const auto full = fullRecord["result"].toObject();
    const auto fullSelected = full["selected"].toString().toULongLong();
    Require(fullSelected > 0, QStringLiteral("全量体素体积为 0：%1").arg(JsonText(full)));

    const auto extent = ExtentFromBounds(state.original, state.nestedBounds["bounds"].toArray());
    const QJsonArray extentArray{extent[0], extent[1], extent[2], extent[3], extent[4], extent[5]};
    auto* panel = run.window.GetModule(QStringLiteral("Alignment"));
    Require(panel != nullptr, QStringLiteral("Alignment 模块缺失"));
    panel->SetParameterPatch(QStringLiteral("EvaluateVoxelVolume"), {{"extent", extentArray}});
    Pump(80);
    const auto limitedRecord = ClickFooter(run, page, QStringLiteral("alignment-volume"),
        QStringLiteral("Alignment"), QStringLiteral("EvaluateVoxelVolume"),
        {QStringLiteral("FullyDetermined")}, 900000);
    const auto limited = limitedRecord["result"].toObject();
    const auto limitedSelected = limited["selected"].toString().toULongLong();
    Require(limitedSelected > 0, QStringLiteral("ROI 限域体素体积为 0"));
    Require(limitedSelected < fullSelected,
        QStringLiteral("ROI 限域体素体积未实质收窄：%1 vs %2").arg(limitedSelected).arg(fullSelected));
    panel->SetParameterPatch(QStringLiteral("EvaluateVoxelVolume"), {{"extent", QJsonValue()}});
    detail["voxelVolume"] = QJsonObject{{"fullSelected", QString::number(fullSelected)},
        {"fullVolumeMm3", full["volumeMm3"]}, {"fullTotal", full["total"]},
        {"limitedSelected", QString::number(limitedSelected)},
        {"limitedVolumeMm3", limited["volumeMm3"]}, {"limitedTotal", limited["total"]},
        {"extent", extentArray}};

    // 对齐参考：先导出正式表面 STL 作为网格导出证据，再用表面自身点对构造真实 JSON 参考。
    const auto stlPath = QDir(run.outputDir).filePath(
        QStringLiteral("batch17-%1-measured-surface.stl").arg(spec.leg));
    detail["surfaceExport"] = ExportSurfaceStl(run, stlPath);
    const auto referencePath = QDir(run.outputDir).filePath(
        QStringLiteral("batch17-%1-alignment-reference.json").arg(spec.leg));
    detail["alignmentReference"] = BuildIdentityAlignmentReference(run, referencePath,
        measureMesh, measureGeneration);
    page = ShowPage(run, QStringLiteral("alignment"));
    ClickMode(run, page, QStringLiteral("alignment-tabs"), QStringLiteral("align"));
    PickAlignmentReference(run, page, referencePath);
    const auto importStart = RecordCount(run);
    ClickButton(run, FindButton(page, QStringLiteral("alignment-run")), QStringLiteral("alignment-run"));
    const auto imported = WaitRecord(run, importStart, QStringLiteral("Alignment"),
        QStringLiteral("ImportReference"), {QStringLiteral("ReferencePublished")}, 300000);
    const auto saved = WaitRecord(run, importStart, QStringLiteral("Alignment"),
        QStringLiteral("SaveRecipe"), {QStringLiteral("FullyDetermined")}, 300000);
    const auto solved = WaitRecord(run, importStart, QStringLiteral("Alignment"),
        QStringLiteral("Start"), {QStringLiteral("FullyDetermined")}, 1800000);
    detail["alignment"] = QJsonObject{{"importStatus", imported["status"]},
        {"recipeStatus", saved["status"]}, {"startStatus", solved["status"]},
        {"result", solved["result"].toObject()}};

    // 表面偏差 + 偏差 ROI 评价（页面无 ROI 字段，按同一动作参数注入 Host 已声明键）。
    // 评价 ROI 必须覆盖当前局部测量表面，否则选区为空、统计无值。
    page = ShowPage(run, QStringLiteral("alignment"));
    ClickMode(run, page, QStringLiteral("alignment-tabs"), QStringLiteral("deviation"));
    panel->SetParameterPatch(QStringLiteral("EvaluateSurface"),
        {{"evaluationRoi", state.localRegionRef}, {"maxDistance", 1.0},
            {"reverseCoverage", true}});
    Pump(80);
    const auto deviationRecord = ClickFooter(run, page, QStringLiteral("alignment-deviation"),
        QStringLiteral("Alignment"), QStringLiteral("EvaluateSurface"),
        {QStringLiteral("FullyDetermined")}, 1800000);
    const auto deviation = deviationRecord["result"].toObject();
    const auto deviationStats = deviation["surfaceDeviation"].toObject();
    Require(deviationStats["hasValues"].toBool(),
        QStringLiteral("偏差 ROI 评价没有数值：%1").arg(JsonText(deviation)));
    Require(deviationRecord["parameters"].toObject()["evaluationRoi"].toString() == state.localRegionRef,
        QStringLiteral("偏差评价未携带 ROI 参数"));
    detail["deviation"] = QJsonObject{{"hasValues", deviationStats["hasValues"]},
        {"rms", deviationStats["rms"]}, {"absoluteP95", deviationStats["absoluteP95"]},
        {"evaluationRoi", deviationRecord["parameters"].toObject()["evaluationRoi"]}};
    run.summary["measure"] = detail;
    return detail;
}

// ---------------------------------------------------------------------------------------------
// 阶段：平面裁剪与跨源切换（D0 → D1 → D0 → D1 → D0）
// ---------------------------------------------------------------------------------------------

QJsonObject PhaseCrop(SimRun& run, LegState& state, const LegSpec&)
{
    QJsonObject detail;
    auto* page = ShowPage(run, QStringLiteral("crop"));
    // 表面测定后 3D 可能默认只显示表面；裁切预览需要可用的三维体显示。
    if (auto* restore = FindButton(page, QStringLiteral("crop-restore-volume"))) {
        restore->click();
        Pump(250);
    }
    SetText(run, page, QStringLiteral("crop-region"), state.nestedRef);
    const auto bounds = state.nestedBounds["bounds"].toArray();
    Require(bounds.size() == 6, QStringLiteral("嵌套 ROI 包围盒不可读"));
    std::array<double, 3> center{}, size{};
    for (int axis = 0; axis < 3; ++axis) {
        center[static_cast<std::size_t>(axis)] = 0.5 * (bounds[axis * 2].toDouble()
            + bounds[axis * 2 + 1].toDouble());
        size[static_cast<std::size_t>(axis)] = std::max(1.0,
            bounds[axis * 2 + 1].toDouble() - bounds[axis * 2].toDouble() + 0.5);
    }
    SetVector(run, page, QStringLiteral("crop-center"), {center[0], center[1], center[2]});
    SetVector(run, page, QStringLiteral("crop-size"), {size[0], size[1], size[2]});
    ClickMode(run, page, QStringLiteral("crop-keep"), QStringLiteral("KeepInside"));
    ClickMode(run, page, QStringLiteral("crop-shape"), QStringLiteral("Box"));
    // 目标模式若已在选中态就不再点击：可取消的模式按钮再次点击会取消勾选并触发
    // Crop.Exit，导致本轮预览被主动取消；几何字段变化已足以重建预览。
    if (auto* keep = FindButton(page, QStringLiteral("crop-keep-KeepInside")); keep && !keep->isChecked())
        keep->click();
    if (auto* shape = FindButton(page, QStringLiteral("crop-shape-Box")); shape && !shape->isChecked())
        shape->click();
    Pump(200);
    // 等待预览就绪时同步监视 Crop.Start/AppendExact 的失败终态与页面错误栏：
    // 真实业务衔接失败要立刻带着 failureReason/message 报出，不能干等 30 分钟。
    const auto previewFrom = RecordCount(run);
    const auto findCropTerminal = [&](bool failedOnly) {
        return FindRecord(run, previewFrom, [failedOnly](const QJsonObject& record) {
            if (record["module"].toString() != QStringLiteral("Crop")) return false;
            const auto action = record["action"].toString();
            if (action != QStringLiteral("Start") && action != QStringLiteral("AppendExact")) return false;
            if (!record["isTerminal"].toBool()) return false;
            const auto status = record["status"].toString();
            if (failedOnly)
                return status == QStringLiteral("Failed") || status == QStringLiteral("Rejected")
                    || status == QStringLiteral("Cancelled");
            return status == QStringLiteral("Succeeded");
        });
    };
    bool previewReady = false;
    (void)Wait([&] {
        if (auto* confirm = FindButton(page, QStringLiteral("crop-confirm")); confirm && confirm->isEnabled()) {
            previewReady = true;
            return true;
        }
        // 失败终态立即结束等待；成功终态只代表文档/追加完成，仍继续等页脚就绪。
        return !findCropTerminal(true).isEmpty();
    }, 1800000);
    if (!previewReady) {
        const auto failed = findCropTerminal(true);
        const auto status = StatusLabel(page);
        Require(false, QStringLiteral("裁切预览未就绪（页面状态：%1）：%2")
            .arg(status.isEmpty() ? QStringLiteral("<空>") : status, JsonText(failed)));
    }
    // 自动协调证据：当前源上启用独立体渲染的 ROI 已被暂停（目录元数据为真源），
    // ROI 页勾选态同步为未选中，且裁切文档/预览确实建立成功。
    int holdingVolumes = 0;
    for (const auto& roi : run.window.GetSession()->GetRoiDescriptors(true)) {
        if (roi.definition.source != state.original.dataRevision) continue;
        if (roi.metadata.presentation && roi.metadata.presentation->volumeEnabled) ++holdingVolumes;
    }
    Require(holdingVolumes == 0,
        QStringLiteral("进入裁切后仍有 %1 个 ROI 独立体渲染占用 3D 效果槽").arg(holdingVolumes));
    bool roiPageSynced = true;
    if (auto* roiPage = run.window.GetPageWidgetForTest(QStringLiteral("roi"))) {
        if (auto* check = roiPage->findChild<QCheckBox*>(QStringLiteral("roi-volume-enabled")))
            roiPageSynced = !check->isChecked();
    }
    Require(roiPageSynced, QStringLiteral("ROI 页独立体渲染勾选态未随自动暂停同步"));
    detail["roiVolumeAutoPause"] = QJsonObject{{"holdingVolumes", holdingVolumes},
        {"roiPageSynced", roiPageSynced},
        {"startRecord", findCropTerminal(false)}};
    const auto before = RecordCount(run);
    ClickButton(run, FindButton(page, QStringLiteral("crop-confirm")), QStringLiteral("crop-confirm"));
    const auto record = WaitRecord(run, before, QStringLiteral("Crop"),
        QStringLiteral("BuildResult"), {QStringLiteral("Published")}, 1800000);
    const auto output = record["result"].toObject()["output"].toString();
    Require(!output.isEmpty(), QStringLiteral("裁切结果未发布：%1").arg(JsonText(record["result"].toObject())));
    state.cropOutput = output;
    WaitModulesIdle(run, 600000, QStringLiteral("裁切发布"));
    const auto outputNode = WaitTreeNode(run, [&](const QJsonObject& node) {
        return node["ref"].toString() == output && node["isVolume"].toBool();
    }, 60000, QStringLiteral("裁切体节点"));
    UseDataNode(run, outputNode, QStringLiteral("crop-output"));
    WaitInputRevision(run, output, 600000, QStringLiteral("采用裁切体 D1"));
    WaitModulesIdle(run, 600000, QStringLiteral("采用 D1"));
    const auto d1 = *ActiveImage(run);
    Require(d1.dims != state.original.dims || d1.dataRevision != state.original.dataRevision,
        QStringLiteral("D1 与 D0 不是实质不同的输入"));
    detail["d1"] = QJsonObject{{"revision", GetRefText(d1.dataRevision)},
        {"dims", QJsonArray{d1.dims[0], d1.dims[1], d1.dims[2]}},
        {"spacing", QJsonArray{d1.spacing[0], d1.spacing[1], d1.spacing[2]}}};

    // 在 D1 上创建 ROI 与表面，验证派生源上的完整业务链。
    auto d1Roi = CreateRoiByPage(run, QStringLiteral("shape:Box"), QStringLiteral("basic"),
        [&](PrototypePage* p) {
            const auto materialD1 = FindExtremeSample(run, d1, true);
            const auto point = IndexToWorld(d1, materialD1.index);
            SetVector(run, p, QStringLiteral("roi-center"), {point[0], point[1], point[2]});
            SetVector(run, p, QStringLiteral("roi-size"), {10.0, 10.0, 10.0});
        });
    state.d1RoiRef = RoiRef(d1Roi);
    WaitTreeRoi(run, state.d1RoiRef);
    const auto d1Metrics = ReadRoiMetrics(run, state.d1RoiRef);
    Require(d1Metrics["voxelCount"].toString().toULongLong() > 0,
        QStringLiteral("D1 ROI 体素为空"));
    // D1 是新的输入源：表面页上一轮仍保留 D0 的选区/样本阈值，必须清空后才能按
    // GlobalAutomatic 对新源执行，否则会把“所选区域与源数据修订不一致”当业务失败。
    const auto d1Surface = RunSurface(run, [&](PrototypePage* p) {
        ClickMode(run, p, QStringLiteral("surface-source"), QStringLiteral("auto"));
        // 测量阶段留下 LocalSurface；不恢复选区裁片方式时，空 ROI 会被合法拒绝。
        ClickMode(run, p, QStringLiteral("surface-roi-mode"), QStringLiteral("SelectionOnly"));
        SetText(run, p, QStringLiteral("surface-region"), QString());
        SetText(run, p, QStringLiteral("surface-search-distance"), QString());
    }, 1800000, QStringLiteral("D1 GlobalAutomatic"));
    state.d1SurfaceMesh = d1Surface["result"].toObject()["mesh"].toString();
    const auto d1SurfacePoints = d1Surface["result"].toObject()["acceptedPoints"].toString().isEmpty()
        ? d1Surface["result"].toObject()["points"].toString()
        : d1Surface["result"].toObject()["acceptedPoints"].toString();
    Require(!state.d1SurfaceMesh.isEmpty() && d1SurfacePoints.toULongLong() > 0,
        QStringLiteral("D1 表面未生成：%1").arg(JsonText(d1Surface["result"].toObject())));
    detail["d1Business"] = QJsonObject{{"roi", state.d1RoiRef},
        {"roiVoxels", d1Metrics["voxelCount"]}, {"surfaceMesh", state.d1SurfaceMesh},
        {"surfacePoints", d1SurfacePoints}};

    // 切回 D0：原始体节点 UseData；旧 ROI/表面必须完好。
    const auto originalNode = WaitTreeNode(run, [&](const QJsonObject& node) {
        return node["ref"].toString() == GetRefText(state.original.dataRevision)
            && node["isVolume"].toBool();
    }, 60000, QStringLiteral("原始体节点"));
    UseDataNode(run, originalNode, QStringLiteral("original-volume"));
    WaitInputRevision(run, GetRefText(state.original.dataRevision), 600000,
        QStringLiteral("切回 D0"));
    WaitModulesIdle(run, 600000, QStringLiteral("切回 D0"));
    Require(RoiRefSet(run).count(state.nestedRef) == 1,
        QStringLiteral("切回 D0 后旧 ROI 丢失"));
    // D1 的 ROI 仍保留在目录中，但来源必须是 D1 修订，不能成为 D0 的活动输入。
    const auto d1RoiDescriptor = FindRoiByRef(run, state.d1RoiRef);
    Require(d1RoiDescriptor.has_value()
            && GetRefText(d1RoiDescriptor->definition.source) == output,
        QStringLiteral("D1 ROI 的来源修订不是裁切体"));
    detail["backToD0"] = QJsonObject{{"revision", GetRefText(state.original.dataRevision)},
        {"roiCount", static_cast<int>(RoiRefSet(run).size())},
        {"d1RoiSource", GetRefText(d1RoiDescriptor->definition.source)}};

    // ABA 往返：再切 D1 再切回 D0，核对唯一节点、无镜像目录。
    UseDataNode(run, outputNode, QStringLiteral("crop-output-aba"));
    WaitInputRevision(run, output, 600000, QStringLiteral("ABA 切到 D1"));
    WaitModulesIdle(run, 600000, QStringLiteral("ABA D1"));
    UseDataNode(run, originalNode, QStringLiteral("original-volume-aba"));
    WaitInputRevision(run, GetRefText(state.original.dataRevision), 600000,
        QStringLiteral("ABA 切回 D0"));
    WaitModulesIdle(run, 600000, QStringLiteral("ABA D0"));
    int outputNodes = 0, originalNodes = 0;
    QStringList outputNodeIds, originalNodeIds;
    auto* browser = run.window.GetObjectBrowserForTest();
    auto* tree = browser ? browser->findChild<QTreeWidget*>(QStringLiteral("workbenchObjects")) : nullptr;
    const auto collectVolumeNodes = [&] {
        outputNodes = originalNodes = 0;
        outputNodeIds.clear();
        originalNodeIds.clear();
        if (!tree) return;
        for (QTreeWidgetItemIterator it(tree); *it; ++it) {
            const auto node = (*it)->data(0, Qt::UserRole).toJsonObject();
            if (!node["isVolume"].toBool()) continue;
            if (node["ref"].toString() == output) {
                ++outputNodes;
                outputNodeIds << node["id"].toString();
            } else if (node["ref"].toString() == GetRefText(state.original.dataRevision)) {
                ++originalNodes;
                originalNodeIds << node["id"].toString();
            }
        }
    };
    // 场景树投影按观察周期合并节点；切源后要等稳态唯一，而不是取切源瞬间的中间帧。
    // 同时记录收敛耗时与重复节点 ID：若长期不收敛即为真实重复投影，不能靠等待掩盖。
    QElapsedTimer abaSettle;
    abaSettle.start();
    Require(Wait([&] {
        collectVolumeNodes();
        return outputNodes == 1 && originalNodes == 1;
    }, 30000), QStringLiteral("ABA 往返后体数据节点不唯一：D1=%1 [%2] D0=%3 [%4]")
        .arg(outputNodes).arg(outputNodeIds.join(','))
        .arg(originalNodes).arg(originalNodeIds.join(',')));
    detail["abaSettleMs"] = static_cast<qint64>(abaSettle.elapsed());
    detail["aba"] = QJsonObject{{"outputNodes", outputNodes}, {"originalNodes", originalNodes}};

    // D1 的局部覆盖结果不在切回后参与 D0：用 D1 ROI 绑定应被同源校验拒绝。
    auto* roiPage = ShowPage(run, QStringLiteral("roi"));
    const auto inputsBefore = roiPage->GetRoiInputRefs();
    BindRoiInputs(run, {QStringLiteral("D1ROI")}, {state.d1RoiRef}, QString(), state.originalSourceId);
    const auto inputsAfter = roiPage->GetRoiInputRefs();
    // 避免 QList<QString>::operator==（Qt 5.15 头与新版 MSVC STL 的 checked iterator 不兼容）。
    bool unchanged = inputsBefore.size() == inputsAfter.size();
    for (int index = 0; unchanged && index < inputsBefore.size(); ++index)
        unchanged = inputsBefore.at(index) == inputsAfter.at(index);
    Require(unchanged && !inputsAfter.contains(state.d1RoiRef),
        QStringLiteral("跨源 D1 ROI 被写入 D0 运算输入"));
    detail["crossSourceReject"] = true;
    run.summary["crop"] = detail;
    return detail;
}

// ---------------------------------------------------------------------------------------------
// 阶段：零件分割 + f8 重绘 + 拆分/合并 + 目录审计
// ---------------------------------------------------------------------------------------------

std::optional<std::array<int, 3>> FindLabelVoxel(SimRun& run, const QString& labelMapRef,
    std::uint64_t labelId, const std::array<int, 6>& extent, bool last)
{
    const auto session = ActiveSession(run);
    std::optional<LabelMapDescriptor> descriptor;
    for (const auto& value : session->GetLabelMapDescriptors())
        if (GetRefText(value.dataRevision) == labelMapRef) descriptor = value;
    if (!descriptor) return std::nullopt;
    LabelMapReadRequest request;
    request.id = descriptor->id;
    request.expectedRevision = descriptor->dataRevision;
    ImageReadRegion region;
    std::array<int, 3> base{descriptor->extent[0], descriptor->extent[2], descriptor->extent[4]};
    for (int axis = 0; axis < 3; ++axis) {
        const int low = std::max(extent[axis * 2], base[static_cast<std::size_t>(axis)]);
        const int high = std::min(extent[axis * 2 + 1],
            base[static_cast<std::size_t>(axis)] + descriptor->dims[static_cast<std::size_t>(axis)] - 1);
        if (high < low) return std::nullopt;
        region.offset[static_cast<std::size_t>(axis)] =
            static_cast<std::size_t>(low - base[static_cast<std::size_t>(axis)]);
        region.size[static_cast<std::size_t>(axis)] = static_cast<std::size_t>(high - low + 1);
    }
    request.region = region;
    request.maxBytes = 8ULL * 1024ULL * 1024ULL;
    std::size_t offset = 0;
    std::optional<std::array<int, 3>> first;
    std::optional<std::array<int, 3>> lastMatch;
    for (;;) {
        const auto chunk = session->GetLabelMapReadChunk(request, offset);
        if (chunk.error != LabelMapError::None || !chunk.state || !chunk.state->values) return std::nullopt;
        const auto& state = *chunk.state;
        const auto* values = reinterpret_cast<const std::uint32_t*>(state.values->data());
        const auto count = state.voxelCount;
        for (std::size_t index = 0; index < count; ++index) {
            if (values[index] != labelId) continue;
            const auto local = state.voxelOffset + index;
            const auto sx = region.size[0];
            const auto sy = region.size[1];
            std::array<int, 3> found{
                static_cast<int>(base[0] + region.offset[0] + local % sx),
                static_cast<int>(base[1] + region.offset[1] + (local / sx) % sy),
                static_cast<int>(base[2] + region.offset[2] + local / (sx * sy))};
            if (!first) first = found;
            lastMatch = found;
            if (!last) return found;
        }
        if (chunk.isDone || chunk.nextVoxelOffset <= offset) break;
        offset = chunk.nextVoxelOffset;
    }
    return last ? lastMatch : first;
}

struct SplitSeedCover final {
    std::array<int, 3> index;
    std::uint32_t target = 1;
};

// 拆分算法沿面邻接的多源 Dijkstra 传播，并要求每个父分量的体素都能到达某个种子；
// 分割标签可能因 26 连通而在面邻接下分成多个分量，只放两个任意种子会得到
// "A parent component has no reachable seed."。这里读取零件 extent 内的标签块，
// 按 6 邻接求分量并为每个分量放一个种子；单分量零件用两个不同体素组成 1/2 子序号。
std::vector<SplitSeedCover> FindLabelSeedCover(SimRun& run, const QString& labelMapRef,
    std::uint64_t labelId, const std::array<int, 6>& extent, std::size_t maxComponents,
    std::size_t maxCells)
{
    const auto session = ActiveSession(run);
    std::optional<LabelMapDescriptor> descriptor;
    for (const auto& value : session->GetLabelMapDescriptors())
        if (GetRefText(value.dataRevision) == labelMapRef) descriptor = value;
    if (!descriptor) return {};
    ImageReadRegion region;
    std::array<int, 3> base{descriptor->extent[0], descriptor->extent[2], descriptor->extent[4]};
    std::size_t cells = 1;
    for (int axis = 0; axis < 3; ++axis) {
        const int low = std::max(extent[axis * 2], base[static_cast<std::size_t>(axis)]);
        const int high = std::min(extent[axis * 2 + 1],
            base[static_cast<std::size_t>(axis)] + descriptor->dims[static_cast<std::size_t>(axis)] - 1);
        if (high < low) return {};
        const auto size = static_cast<std::size_t>(high - low + 1);
        region.offset[static_cast<std::size_t>(axis)] =
            static_cast<std::size_t>(low - base[static_cast<std::size_t>(axis)]);
        region.size[static_cast<std::size_t>(axis)] = size;
        cells *= size;
    }
    if (cells == 0 || cells > maxCells) return {};
    LabelMapReadRequest request;
    request.id = descriptor->id;
    request.expectedRevision = descriptor->dataRevision;
    request.region = region;
    request.maxBytes = 8ULL * 1024ULL * 1024ULL;
    std::vector<std::uint32_t> labels(cells, 0);
    std::size_t offset = 0;
    for (;;) {
        const auto chunk = session->GetLabelMapReadChunk(request, offset);
        if (chunk.error != LabelMapError::None || !chunk.state || !chunk.state->values) return {};
        const auto& state = *chunk.state;
        const auto count = state.voxelCount;
        if (state.voxelOffset + count > cells) return {};
        const auto* values = reinterpret_cast<const std::uint32_t*>(state.values->data());
        std::copy(values, values + count, labels.begin() + static_cast<std::ptrdiff_t>(state.voxelOffset));
        if (chunk.isDone || chunk.nextVoxelOffset <= offset) break;
        offset = chunk.nextVoxelOffset;
    }
    const auto sx = region.size[0];
    const auto sy = region.size[1];
    const auto sz = region.size[2];
    std::vector<std::uint8_t> visited(cells, 0);
    std::vector<std::array<int, 3>> components;
    std::array<int, 3> singleSecond{};
    bool hasSingleSecond = false;
    std::vector<std::size_t> queue;
    for (std::size_t start = 0; start < cells; ++start) {
        if (visited[start] || labels[start] != labelId) continue;
        if (components.size() >= maxComponents) return {};
        const auto firstZ = start / (sx * sy), firstY = (start / sx) % sy, firstX = start % sx;
        components.push_back({static_cast<int>(base[0] + region.offset[0] + firstX),
            static_cast<int>(base[1] + region.offset[1] + firstY),
            static_cast<int>(base[2] + region.offset[2] + firstZ)});
        queue.clear();
        queue.push_back(start);
        visited[start] = 1;
        std::size_t lastCell = start;
        for (std::size_t head = 0; head < queue.size(); ++head) {
            const auto cell = queue[head];
            lastCell = cell;
            const auto z = cell / (sx * sy), y = (cell / sx) % sy, x = cell % sx;
            const std::array<std::array<int, 3>, 6> delta{{{{-1, 0, 0}}, {{1, 0, 0}}, {{0, -1, 0}},
                {{0, 1, 0}}, {{0, 0, -1}}, {{0, 0, 1}}}};
            for (const auto& step : delta) {
                const int nx = static_cast<int>(x) + step[0];
                const int ny = static_cast<int>(y) + step[1];
                const int nz = static_cast<int>(z) + step[2];
                if (nx < 0 || ny < 0 || nz < 0 || nx >= static_cast<int>(sx)
                    || ny >= static_cast<int>(sy) || nz >= static_cast<int>(sz)) continue;
                const auto next = static_cast<std::size_t>((static_cast<std::size_t>(nz) * sy
                    + static_cast<std::size_t>(ny)) * sx + static_cast<std::size_t>(nx));
                if (visited[next] || labels[next] != labelId) continue;
                visited[next] = 1;
                queue.push_back(next);
            }
        }
        if (components.size() == 1 && lastCell != start) {
            const auto lz = lastCell / (sx * sy), ly = (lastCell / sx) % sy, lx = lastCell % sx;
            singleSecond = {static_cast<int>(base[0] + region.offset[0] + lx),
                static_cast<int>(base[1] + region.offset[1] + ly),
                static_cast<int>(base[2] + region.offset[2] + lz)};
            hasSingleSecond = true;
        }
    }
    std::vector<SplitSeedCover> seeds;
    if (components.size() == 1) {
        if (!hasSingleSecond) return {};
        seeds.push_back({components.front(), 1});
        seeds.push_back({singleSecond, 2});
    } else {
        for (std::size_t index = 0; index < components.size(); ++index)
            seeds.push_back({components[index], index == 0 ? 1U : 2U});
    }
    return seeds;
}

QJsonObject PhasePart(SimRun& run, LegState& state, const LegSpec& spec)
{
    QJsonObject detail;
    auto* page = ShowPage(run, QStringLiteral("part"));
    ClickMode(run, page, QStringLiteral("part-tabs"), QStringLiteral("segment"));
    auto* threshold = page->findChild<QLineEdit*>(QStringLiteral("part-threshold"));
    Require(threshold != nullptr, QStringLiteral("零件阈值控件缺失"));
    if (threshold->text().trimmed().isEmpty())
        SetText(run, page, QStringLiteral("part-threshold"),
            Number(state.original.scalarRange[0] + 0.5
                * (state.original.scalarRange[1] - state.original.scalarRange[0])));
    SetText(run, page, QStringLiteral("part-minimum"), QStringLiteral("1"));
    const auto startRecord = ClickFooter(run, page, QStringLiteral("part-start"),
        QStringLiteral("Part"), QStringLiteral("Start"), {QStringLiteral("Succeeded")}, 3600000);
    WaitModulesIdle(run, 900000, QStringLiteral("零件分割"));
    auto* panel = run.window.GetModule(QStringLiteral("Part"));
    Require(panel != nullptr, QStringLiteral("Part 模块缺失"));
    panel->Observe();
    auto parts = panel->GetObservedState()["parts"].toArray();
    const bool fullPartChain = spec.leg == QStringLiteral("pedal");
    Require(parts.size() >= (fullPartChain ? 2 : 1),
        QStringLiteral("零件分割结果少于所需零件数：%1").arg(parts.size()));
    detail["segmentation"] = QJsonObject{{"parts", parts.size()},
        {"result", startRecord["result"].toObject()}};

    // Leg 2 只要求 PartSegmentation 串联；f8/拆分/合并属于 Leg 1 的全链覆盖。
    if (!fullPartChain) {
        panel->Observe();
        parts = panel->GetObservedState()["parts"].toArray();
        auto* catalog = panel->GetCatalogTree();
        int resets = 0;
        QObject receiver;
        QObject::connect(catalog->model(), &QAbstractItemModel::modelReset, &receiver, [&] { ++resets; });
        const auto a = parts[0].toObject()["binding"].toObject();
        Require(panel->SelectPartTarget(a), QStringLiteral("无法在零件目录选择审计目标"));
        const auto editBefore = RecordCount(run);
        if (auto* button = panel->findChild<QPushButton*>(QStringLiteral("action_EditSelected")))
            button->click();
        (void)WaitRecord(run, editBefore, QStringLiteral("Part"), QStringLiteral("EditSelected"),
            {QStringLiteral("ParametersCopied")}, 60000);
        panel->Observe();
        // 编辑对象标记由观测投影的 editingParts 承载；逐零件节点只带选择/可见等状态。
        bool editingMarked = false;
        for (const auto& value : panel->GetObservedState()["editingParts"].toArray())
            if (value.toObject()["binding"].toObject() == a) editingMarked = true;
        int mirrorNodes = 0, uniqueA = 0;
        const auto partNodeId = [](const QJsonObject& binding) {
            return QStringLiteral("part:") + QString::fromUtf8(
                QJsonDocument(binding).toJson(QJsonDocument::Compact));
        };
        for (QTreeWidgetItemIterator it(catalog); *it; ++it) {
            const auto id = (*it)->data(0, Qt::UserRole).toJsonObject()["id"].toString();
            if (id.contains(QStringLiteral("part-highlights"))
                || id.contains(QStringLiteral("part-edit-targets"))
                || id.contains(QStringLiteral("editing-part:"))) ++mirrorNodes;
            if (id == partNodeId(a)) ++uniqueA;
        }
        Require(resets == 0 && mirrorNodes == 0 && uniqueA == 1 && editingMarked,
            QStringLiteral("Leg 2 零件目录审计失败 resets=%1 mirror=%2 unique=%3 editing=%4")
                .arg(resets).arg(mirrorNodes).arg(uniqueA).arg(editingMarked));
        detail["audit"] = QJsonObject{{"partCount", parts.size()}, {"modelResets", resets},
            {"mirrorNodes", mirrorNodes}, {"uniqueA", uniqueA},
            {"editingMarked", editingMarked}};
        run.summary["part"] = detail;
        return detail;
    }

    // #128：真实窗口像素比较四个视口的擦除重绘。
    const auto consoleFrom = ConsoleLogSize(run);
    const bool f8Started = run.window.ApplyState(QStringLiteral("f8-part-erase-repaint"));
    Require(f8Started, QStringLiteral("f8-part-erase-repaint 入口不可用"));
    bool sawNotReady = false;
    Require(Wait([&] {
        if (!run.window.IsStateReady()) sawNotReady = true;
        return sawNotReady && run.window.IsStateReady();
    }, 900000), QStringLiteral("f8 擦除重绘探针未在期限内结束"));
    QString f8Delta;
    Require(Wait([&] {
        f8Delta = ReadConsoleLogSince(run, consoleFrom);
        return f8Delta.contains(QStringLiteral("PART_ERASE_REPAINT_RESULT fails="));
    }, 60000), QStringLiteral("f8 结果行未落盘"));
    const QRegularExpression resultPattern(QStringLiteral("PART_ERASE_REPAINT_RESULT fails=(\\d+)"));
    const auto match = resultPattern.match(f8Delta);
    Require(match.hasMatch(), QStringLiteral("f8 结果行不可解析"));
    const int f8Fails = match.captured(1).toInt();
    const int viewLines = f8Delta.count(QStringLiteral("PART_ERASE_REPAINT view="));
    Require(f8Fails == 0, QStringLiteral("f8 擦除重绘存在 %1 个视口失败").arg(f8Fails));
    Require(viewLines >= 4, QStringLiteral("f8 擦除重绘缺少四视口逐项结果：%1").arg(viewLines));
    detail["f8"] = QJsonObject{{"fails", f8Fails}, {"viewLines", viewLines}};
    WaitModulesIdle(run, 600000, QStringLiteral("f8"));
    panel->Observe();
    parts = panel->GetObservedState()["parts"].toArray();

    // 选中真实零件后执行 ROI 限域 Erase。
    // 擦除点必须落在目标零件自己的标签体素上；开壳/多连通零件的质心可能在体外，
    // 那样只会得到合法的“没有标签发生变化”，不能证明擦除链。目标选择也不回退到
    // 其他零件，避免点位与目标错配。
    const auto firstPart = parts[0].toObject();
    const auto firstBinding = firstPart["binding"].toObject();
    const auto eraseLabelMap = panel->GetObservedState()["labelMap"].toString();
    Require(!eraseLabelMap.isEmpty(), QStringLiteral("零件编辑缺少正式标签图"));
    const auto firstExtentArray = firstPart["extent"].toArray();
    Require(firstExtentArray.size() == 6, QStringLiteral("目标零件缺少体素范围"));
    std::array<int, 6> firstExtent{};
    for (int index = 0; index < 6; ++index)
        firstExtent[static_cast<std::size_t>(index)] = firstExtentArray[index].toInt();
    const auto eraseSeed = FindLabelVoxel(run, eraseLabelMap,
        firstPart["labelId"].toString().toULongLong(), firstExtent, false);
    Require(eraseSeed.has_value(), QStringLiteral("目标零件在标签图中没有体素"));
    const auto brushPoint = IndexToWorld(state.original, *eraseSeed);
    const auto eraseWindow = CreateRoiByPage(run, QStringLiteral("shape:Box"), QStringLiteral("basic"),
        [&](PrototypePage* p) {
            SetVector(run, p, QStringLiteral("roi-center"),
                {brushPoint[0], brushPoint[1], brushPoint[2]});
            SetVector(run, p, QStringLiteral("roi-size"), {8.0, 8.0, 8.0});
        });
    const auto eraseRoi = RoiRef(eraseWindow);
    page = ShowPage(run, QStringLiteral("part"));
    ClickMode(run, page, QStringLiteral("part-tabs"), QStringLiteral("edit"));
    Pump(200);
    auto* target = page->findChild<QComboBox*>(QStringLiteral("part-target"));
    Require(target != nullptr, QStringLiteral("零件目标选择器缺失"));
    Require(Wait([&] { return target->count() > 1; }, 60000),
        QStringLiteral("零件目标目录为空"));
    int targetIndex = -1;
    for (int index = 1; index < target->count(); ++index)
        if (target->itemData(index).toJsonObject() == firstBinding) { targetIndex = index; break; }
    Require(targetIndex > 0, QStringLiteral("零件目标选择器缺少目标绑定"));
    target->setCurrentIndex(targetIndex);
    Pump(150);
    Require(target->currentData().toJsonObject() == firstBinding,
        QStringLiteral("零件目标选择未生效"));
    ClickMode(run, page, QStringLiteral("part-tools"), QStringLiteral("erase"));
    SetText(run, page, QStringLiteral("part-brush-radius"), QStringLiteral("1.5"));
    SetVector(run, page, QStringLiteral("part-brush-point"),
        {brushPoint[0], brushPoint[1], brushPoint[2]});
    SetText(run, page, QStringLiteral("part-edit-roi"), eraseRoi);
    Pump(150);
    const auto previewBefore = RecordCount(run);
    auto* preview = FindButton(page, QStringLiteral("part-preview"));
    Require(preview && preview->isEnabled(), QStringLiteral("零件擦除预览不可用"));
    preview->click();
    const auto previewRecord = WaitRecord(run, previewBefore, QStringLiteral("Part"),
        QStringLiteral("Erase"), {QStringLiteral("PreviewReady")}, 900000);
    const auto commitBefore = RecordCount(run);
    auto* commit = FindButton(page, QStringLiteral("part-commit"));
    Require(commit && commit->isEnabled(), QStringLiteral("零件擦除应用不可用"));
    commit->click();
    const auto commitRecord = WaitRecord(run, commitBefore, QStringLiteral("Part"),
        QStringLiteral("Commit"), {QStringLiteral("Succeeded")}, 900000);
    WaitModulesIdle(run, 600000, QStringLiteral("零件擦除提交"));
    // 擦除的 8 mm ROI 只服务本次擦除；继续沿用会限制拆分双种子与合并范围。
    SetText(run, page, QStringLiteral("part-edit-roi"), QString());
    detail["roiErase"] = QJsonObject{{"roi", eraseRoi},
        {"roiVoxels", QString::number(RoiVoxelCount(run, eraseRoi))},
        {"previewChanges", previewRecord["result"].toObject()["previewChanges"]},
        {"commitStatus", commitRecord["status"]}};

    // 拆分：按 6 邻接为每个父分量放置种子（单分量用两个不同体素拆成 1/2）。
    panel->Observe();
    parts = panel->GetObservedState()["parts"].toArray();
    const auto labelMap = panel->GetObservedState()["labelMap"].toString();
    Require(!labelMap.isEmpty(), QStringLiteral("拆分缺少正式标签图"));
    page = ShowPage(run, QStringLiteral("part"));
    Pump(150);
    Require(target != nullptr, QStringLiteral("零件目标选择器缺失"));
    Require(Wait([&] { return target->count() > 1; }, 60000),
        QStringLiteral("零件目标目录为空"));
    // 目标下拉只投影当前页/批次的可选项；种子零件必须能在下拉中真实选中。
    QSet<QString> selectableTargets;
    for (int index = 1; index < target->count(); ++index)
        selectableTargets.insert(JsonText(target->itemData(index).toJsonObject()));
    QJsonObject splitPart;
    std::vector<SplitSeedCover> splitSeeds;
    for (const auto& value : parts) {
        const auto part = value.toObject();
        if (!selectableTargets.contains(JsonText(part["binding"].toObject()))) continue;
        const auto extentArray = part["extent"].toArray();
        if (extentArray.size() != 6) continue;
        std::array<int, 6> extent{};
        for (int index = 0; index < 6; ++index)
            extent[static_cast<std::size_t>(index)] = extentArray[index].toInt();
        std::uint64_t cells = 1;
        bool valid = true;
        for (int axis = 0; axis < 3; ++axis) {
            const auto size = extent[axis * 2 + 1] - extent[axis * 2] + 1;
            if (size <= 0) { valid = false; break; }
            cells *= static_cast<std::uint64_t>(size);
        }
        if (!valid || cells == 0 || cells > 262144) continue;
        const auto labelId = part["labelId"].toString().toULongLong();
        auto seeds = FindLabelSeedCover(run, labelMap, labelId, extent, 3, 262144);
        if (seeds.size() < 2) continue;
        splitPart = part;
        splitSeeds = std::move(seeds);
        break;
    }
    Require(!splitPart.isEmpty(), QStringLiteral("无法找到可完整读取且可分拆的零件"));
    QStringList splitRows;
    for (const auto& seed : splitSeeds)
        splitRows << QStringLiteral("%1,%2,%3,%4").arg(seed.index[0]).arg(seed.index[1])
            .arg(seed.index[2]).arg(seed.target);
    page = ShowPage(run, QStringLiteral("part"));
    ClickMode(run, page, QStringLiteral("part-tabs"), QStringLiteral("edit"));
    ClickMode(run, page, QStringLiteral("part-tools"), QStringLiteral("split"));
    int splitTargetIndex = -1;
    for (int index = 1; index < target->count(); ++index)
        if (target->itemData(index).toJsonObject() == splitPart["binding"].toObject())
            { splitTargetIndex = index; break; }
    Require(splitTargetIndex > 0, QStringLiteral("零件目标选择器缺少拆分目标绑定"));
    target->setCurrentIndex(splitTargetIndex);
    SetText(run, page, QStringLiteral("part-split-seeds"), splitRows.join(';'));
    Pump(100);
    const auto splitBefore = RecordCount(run);
    preview = FindButton(page, QStringLiteral("part-preview"));
    Require(preview && preview->isEnabled(), QStringLiteral("拆分预览不可用"));
    preview->click();
    const auto splitPreview = WaitRecord(run, splitBefore, QStringLiteral("Part"),
        QStringLiteral("Split"), {QStringLiteral("PreviewReady")}, 900000);
    const auto splitCommitBefore = RecordCount(run);
    commit = FindButton(page, QStringLiteral("part-commit"));
    Require(commit && commit->isEnabled(), QStringLiteral("拆分应用不可用"));
    commit->click();
    const auto splitCommit = WaitRecord(run, splitCommitBefore, QStringLiteral("Part"),
        QStringLiteral("Commit"), {QStringLiteral("Succeeded")}, 900000);
    WaitModulesIdle(run, 600000, QStringLiteral("零件拆分"));
    detail["split"] = QJsonObject{{"previewChanges", splitPreview["result"].toObject()["previewChanges"]},
        {"status", splitCommit["status"]}};

    // 合并：零件页多选列表勾选两个真实零件。
    page = ShowPage(run, QStringLiteral("part"));
    ClickMode(run, page, QStringLiteral("part-tabs"), QStringLiteral("edit"));
    ClickMode(run, page, QStringLiteral("part-tools"), QStringLiteral("merge"));
    Pump(200);
    SetText(run, page, QStringLiteral("part-edit-roi"), QString());
    auto* mergeHolder = page->findChild<QWidget*>(QStringLiteral("part-merge-parts"));
    Require(mergeHolder != nullptr, QStringLiteral("零件合并多选列表缺失"));
    Require(Wait([&] { return mergeHolder->findChildren<QCheckBox*>().size() >= 2; }, 120000),
        QStringLiteral("零件合并列表少于 2 项"));
    const auto checks = mergeHolder->findChildren<QCheckBox*>();
    int checked = 0;
    for (auto* check : checks) {
        if (checked >= 2) break;
        if (!check->isChecked()) check->setChecked(true);
        ++checked;
    }
    Pump(150);
    const auto mergeBefore = RecordCount(run);
    preview = FindButton(page, QStringLiteral("part-preview"));
    Require(preview && preview->isEnabled(), QStringLiteral("合并预览不可用"));
    preview->click();
    const auto mergePreview = WaitRecord(run, mergeBefore, QStringLiteral("Part"),
        QStringLiteral("Merge"), {QStringLiteral("PreviewReady")}, 900000);
    const auto mergeCommitBefore = RecordCount(run);
    commit = FindButton(page, QStringLiteral("part-commit"));
    Require(commit && commit->isEnabled(), QStringLiteral("合并应用不可用"));
    commit->click();
    const auto mergeCommit = WaitRecord(run, mergeCommitBefore, QStringLiteral("Part"),
        QStringLiteral("Commit"), {QStringLiteral("Succeeded")}, 900000);
    WaitModulesIdle(run, 600000, QStringLiteral("零件合并"));
    detail["merge"] = QJsonObject{{"previewChanges", mergePreview["result"].toObject()["previewChanges"]},
        {"status", mergeCommit["status"]}};

    // 目录审计：唯一 part 节点、无镜像目录、modelReset 0、编辑/高亮标记落在真实节点。
    panel->Observe();
    parts = panel->GetObservedState()["parts"].toArray();
    Require(parts.size() >= 2, QStringLiteral("审计需要至少两个真实零件"));
    // 目录树按页面/批次投影，不能假定 parts[0]/[1] 一定有可选中节点；选两个真实可选零件。
    QJsonArray auditBindings;
    for (const auto& value : parts) {
        const auto binding = value.toObject()["binding"].toObject();
        if (binding.isEmpty()) continue;
        if (!panel->SelectPartTarget(binding)) continue;
        auditBindings.append(binding);
        if (auditBindings.size() >= 2) break;
    }
    Require(auditBindings.size() >= 2, QStringLiteral("无法在零件目录选择两个审计目标"));
    auto* catalog = panel->GetCatalogTree();
    int resets = 0;
    QObject receiver;
    QObject::connect(catalog->model(), &QAbstractItemModel::modelReset, &receiver, [&] { ++resets; });
    const auto a = auditBindings[0].toObject();
    const auto b = auditBindings[1].toObject();
    Require(panel->SelectPartTarget(a), QStringLiteral("无法在零件目录选择审计目标"));
    const auto editBefore = RecordCount(run);
    if (auto* button = panel->findChild<QPushButton*>(QStringLiteral("action_EditSelected")))
        button->click();
    (void)WaitRecord(run, editBefore, QStringLiteral("Part"), QStringLiteral("EditSelected"),
        {QStringLiteral("ParametersCopied")}, 60000);
    panel->Observe();
    // 编辑对象标记由观测投影的 editingParts 承载；高亮动作把目标零件置为 selected。
    bool editingMarked = false;
    for (const auto& value : panel->GetObservedState()["editingParts"].toArray())
        if (value.toObject()["binding"].toObject() == a) editingMarked = true;
    panel->SelectPartTarget(b);
    const auto highlightBefore = RecordCount(run);
    if (auto* button = panel->findChild<QPushButton*>(QStringLiteral("action_Highlight")))
        button->click();
    (void)WaitRecord(run, highlightBefore, QStringLiteral("Part"), QStringLiteral("Highlight"),
        {QStringLiteral("Succeeded")}, 120000);
    panel->Observe();
    bool highlightMarked = false;
    for (const auto& value : panel->GetObservedState()["parts"].toArray()) {
        const auto part = value.toObject();
        if (part["binding"].toObject() == b) highlightMarked = part["selected"].toBool();
    }
    int mirrorNodes = 0, uniqueA = 0, uniqueB = 0;
    const auto partNodeId = [](const QJsonObject& binding) {
        return QStringLiteral("part:") + QString::fromUtf8(
            QJsonDocument(binding).toJson(QJsonDocument::Compact));
    };
    for (QTreeWidgetItemIterator it(catalog); *it; ++it) {
        const auto node = (*it)->data(0, Qt::UserRole).toJsonObject();
        const auto id = node["id"].toString();
        if (id.contains(QStringLiteral("part-highlights")) || id.contains(QStringLiteral("part-edit-targets"))
            || id.contains(QStringLiteral("editing-part:"))) ++mirrorNodes;
        if (id == partNodeId(a)) ++uniqueA;
        if (id == partNodeId(b)) ++uniqueB;
    }
    Require(resets == 0, QStringLiteral("零件目录在状态标记期间发生 %1 次 modelReset").arg(resets));
    Require(mirrorNodes == 0, QStringLiteral("零件目录出现 %1 个镜像目录节点").arg(mirrorNodes));
    Require(uniqueA == 1 && uniqueB == 1,
        QStringLiteral("零件目录节点不唯一：A=%1 B=%2").arg(uniqueA).arg(uniqueB));
    Require(editingMarked && highlightMarked,
        QStringLiteral("编辑/高亮标记未落在真实零件节点：edit=%1 highlight=%2")
            .arg(editingMarked).arg(highlightMarked));
    detail["audit"] = QJsonObject{{"partCount", parts.size()}, {"modelResets", resets},
        {"mirrorNodes", mirrorNodes}, {"uniqueA", uniqueA}, {"uniqueB", uniqueB},
        {"editingMarked", editingMarked}, {"highlightMarked", highlightMarked}};

    // f8 擦除、ROI 擦除、拆分与合并都会改写正式标签图；壁厚阶段必须使用与全量正式
    // 表面匹配的完整标签图，否则 ROI 限域评价会落在被擦成背景的空标签上。目录审计
    // 完成后以同一阈值重跑一次全零件分割，恢复未破坏的 labelMap（此前历史栈退役）。
    WaitModulesIdle(run, 600000, QStringLiteral("零件目录审计"));
    page = ShowPage(run, QStringLiteral("part"));
    ClickMode(run, page, QStringLiteral("part-tabs"), QStringLiteral("segment"));
    QElapsedTimer restoreTimer;
    restoreTimer.start();
    const auto restoreRecord = ClickFooter(run, page, QStringLiteral("part-start"),
        QStringLiteral("Part"), QStringLiteral("Start"), {QStringLiteral("Succeeded")}, 3600000);
    WaitModulesIdle(run, 900000, QStringLiteral("零件标签图恢复"));
    panel->Observe();
    const auto restoredLabelMap = panel->GetObservedState()["labelMap"].toString();
    Require(!restoredLabelMap.isEmpty(), QStringLiteral("零件标签图恢复后缺少正式标签图"));
    detail["labelRestore"] = QJsonObject{{"labelMap", restoredLabelMap},
        {"elapsedMs", static_cast<qint64>(restoreTimer.elapsed())},
        {"result", restoreRecord["result"].toObject()}};
    run.summary["part"] = detail;
    return detail;
}

// ---------------------------------------------------------------------------------------------
// 阶段：孔隙
// ---------------------------------------------------------------------------------------------

// 孔隙检测记录终态后仍可能有显示批次读取在途；紧接的 Start 会因租约/读取竞争
// 被 Busy 拒绝。这里只做防竞态加固，不参与 Evaluate 的参数一致性判定。
void WaitGapDisplaySettled(SimRun& run, int timeoutMs, const QString& what)
{
    auto* panel = run.window.GetModule(QStringLiteral("Gap"));
    Require(panel != nullptr, QStringLiteral("Gap 模块缺失"));
    QJsonObject state;
    Require(Wait([&] {
        panel->Observe();
        state = panel->GetObservedState();
        const auto requested = state["displayRequestedBatches"].toString().toULongLong();
        const auto loaded = state["displayLoadedBatches"].toString().toULongLong();
        return !state["isBusy"].toBool() && state["hasResult"].toBool()
            && (requested == 0 || loaded >= requested);
    }, timeoutMs), QStringLiteral("%1 后孔隙显示读取未收口：%2").arg(what, JsonText(state)));
}

QJsonObject PhaseGap(SimRun& run, LegState& state)
{
    QJsonObject detail;
    auto* page = ShowPage(run, QStringLiteral("gap"));
    ClickMode(run, page, QStringLiteral("gap-tabs"), QStringLiteral("detect"));
    const auto fullRecord = ClickFooter(run, page, QStringLiteral("gap-start"),
        QStringLiteral("Gap"), QStringLiteral("Start"),
        {QStringLiteral("Succeeded"), QStringLiteral("SucceededWithDisplayFailure")}, 1800000);
    const auto full = fullRecord["result"].toObject();
    WaitModulesIdle(run, 900000, QStringLiteral("孔隙全量检测"));
    WaitGapDisplaySettled(run, 900000, QStringLiteral("孔隙全量检测"));
    // 孔隙统计键：voidCount 为孔隙数，voidVolumeMM3 为孔隙体积。
    const auto fullCount = full["voidCount"].toString().toLongLong();
    Require(fullCount > 0, QStringLiteral("孔隙全量检测无对象：%1").arg(JsonText(full)));
    detail["full"] = full;

    page = ShowPage(run, QStringLiteral("gap"));
    Check(run, page, QStringLiteral("gap-use-detection-region"), true);
    SetText(run, page, QStringLiteral("gap-detection-roi"), state.nestedRef);
    Pump(120);
    const auto limitedRecord = ClickFooter(run, page, QStringLiteral("gap-start"),
        QStringLiteral("Gap"), QStringLiteral("Start"),
        {QStringLiteral("Succeeded"), QStringLiteral("SucceededWithDisplayFailure")}, 1800000);
    const auto limited = limitedRecord["result"].toObject();
    WaitModulesIdle(run, 900000, QStringLiteral("孔隙 ROI 检测"));
    WaitGapDisplaySettled(run, 900000, QStringLiteral("孔隙 ROI 检测"));
    const auto limitedCount = limited["voidCount"].toString().toLongLong();
    Require(limitedCount <= fullCount,
        QStringLiteral("ROI 孔隙计数超过全量：%1 > %2").arg(limitedCount).arg(fullCount));
    Require(limited["resultSet"].toString() != full["resultSet"].toString(),
        QStringLiteral("ROI 检测没有产生独立结果集"));
    const bool detectionChanged = limitedCount != fullCount
        || limited["voidVoxels"].toString() != full["voidVoxels"].toString()
        || std::abs(limited["voidVolumeMM3"].toDouble() - full["voidVolumeMM3"].toDouble()) > 1e-9;
    Require(detectionChanged,
        QStringLiteral("ROI 检测结果与全量完全相同，未证明限域生效"));
    detail["detectionRoi"] = QJsonObject{{"voidCount", QString::number(limitedCount)},
        {"voidVoxels", limited["voidVoxels"]}, {"voidVolumeMM3", limited["voidVolumeMM3"]},
        {"resultSet", limited["resultSet"]}, {"fullVoidCount", QString::number(fullCount)},
        {"fullVoidVolumeMM3", full["voidVolumeMM3"]}};

    page = ShowPage(run, QStringLiteral("gap"));
    ClickMode(run, page, QStringLiteral("gap-tabs"), QStringLiteral("results"));
    // 先按全部检测范围统计，再按组合 ROI 统计，证明评价 ROI 真实收窄。
    ClickMode(run, page, QStringLiteral("gap-scope"), QStringLiteral("all"));
    Pump(120);
    const auto fullEvaluationRecord = ClickFooter(run, page, QStringLiteral("gap-evaluate"),
        QStringLiteral("Gap"), QStringLiteral("Evaluate"),
        {QStringLiteral("Succeeded"), QStringLiteral("SucceededWithDisplayFailure")}, 1800000);
    const auto fullEvaluation = fullEvaluationRecord["result"].toObject();
    WaitGapDisplaySettled(run, 900000, QStringLiteral("孔隙全范围评价"));
    ClickMode(run, page, QStringLiteral("gap-scope"), QStringLiteral("roi"));
    SetText(run, page, QStringLiteral("gap-evaluation-roi"), state.nestedRef);
    Pump(120);
    const auto evaluated = ClickFooter(run, page, QStringLiteral("gap-evaluate"),
        QStringLiteral("Gap"), QStringLiteral("Evaluate"),
        {QStringLiteral("Succeeded"), QStringLiteral("SucceededWithDisplayFailure")}, 1800000);
    const auto evaluation = evaluated["result"].toObject();
    Require(!evaluation["resultSet"].toString().isEmpty(),
        QStringLiteral("孔隙统计现有结果无结果集：%1").arg(JsonText(evaluation)));
    const bool evaluationChanged = evaluation["evaluationVoxels"].toString()
            != fullEvaluation["evaluationVoxels"].toString()
        || evaluation["voidVoxels"].toString() != fullEvaluation["voidVoxels"].toString()
        || std::abs(evaluation["voidVolumeMM3"].toDouble()
            - fullEvaluation["voidVolumeMM3"].toDouble()) > 1e-9;
    Require(evaluationChanged,
        QStringLiteral("评价 ROI 统计与全部检测范围完全相同，未证明限域生效"));
    WaitGapDisplaySettled(run, 900000, QStringLiteral("孔隙评价 ROI"));
    detail["fullEvaluation"] = fullEvaluation;
    detail["evaluationRoi"] = evaluation;
    run.summary["gap"] = detail;
    return detail;
}

// ---------------------------------------------------------------------------------------------
// 阶段：壁厚
// ---------------------------------------------------------------------------------------------

int ScalarBarCount(SimRun& run)
{
    const auto session = run.window.GetSession();
    if (!session) return 0;
    const auto* endpoint = session->GetRenderViewEndpoint("primary-3d");
    if (!endpoint || !endpoint->renderWindow) return 0;
    auto* renderer = endpoint->renderWindow->GetRenderers()->GetFirstRenderer();
    if (!renderer) return 0;
    int count = 0;
    auto* props = renderer->GetViewProps();
    props->InitTraversal();
    while (auto* prop = props->GetNextProp())
        if (vtkScalarBarActor::SafeDownCast(prop)) ++count;
    return count;
}

QJsonObject PhaseWall(SimRun& run, LegState& state, const LegSpec& spec)
{
    QJsonObject detail;
    auto* page = ShowPage(run, QStringLiteral("wall"));
    ClickMode(run, page, QStringLiteral("wall-tabs"), QStringLiteral("compute"));
    // 对齐阶段的局部测量表面不能冒充全量厚度输入；显式选用首次全量正式表面。
    Require(!state.fullSurfaceMesh.isEmpty(), QStringLiteral("壁厚缺少全量正式表面"));
    SetText(run, page, QStringLiteral("wall-mesh"), state.fullSurfaceMesh);
    if (auto* partPanel = run.window.GetModule(QStringLiteral("Part"))) {
        partPanel->Observe();
        const auto labelMap = partPanel->GetObservedState()["labelMap"].toString();
        if (!labelMap.isEmpty()) SetText(run, page, QStringLiteral("wall-label-ref"), labelMap);
    }
    // 搜索距离必须覆盖目标零件的真实截面：pedal 的 nestedRef 覆盖直径约 9.7–16 mm
    // 的实心钢轴，UI 默认 span/16=2.26925 mm 会让全部法向射线在对侧壁前被截断
    // （ThicknessAlgorithm 归为 NoValidSource）。全量与 ROI 限域使用同一搜索距离，
    // 采样面积对比才成立；pocketwatch 薄壁件沿用 UI 默认。放在网格/标签之后设置，
    // 避免页面的默认值刷新覆盖显式值。
    if (spec.wallMaxDistanceMm > 0.0) {
        SetText(run, page, QStringLiteral("wall-distance"), Number(spec.wallMaxDistanceMm));
        detail["wallDistanceMm"] = spec.wallMaxDistanceMm;
        detail["wallDistanceSource"] =
            QStringLiteral("显式设置：覆盖 pedal nestedRef 内 9.7–16 mm 实心钢轴；"
                           "UI 默认 span/16=2.26925 mm 不足");
    } else {
        detail["wallDistanceMm"] = QStringLiteral("ui-default");
        detail["wallDistanceSource"] = QStringLiteral("薄壁件沿用壁厚页默认 span/16");
    }
    Pump(200);
    const auto fullRecord = ClickFooter(run, page, QStringLiteral("wall-run"),
        QStringLiteral("Wall"), QStringLiteral("Start"),
        {QStringLiteral("Succeeded"), QStringLiteral("SucceededWithDisplayFailure")}, 3600000);
    const auto full = fullRecord["result"].toObject();
    WaitModulesIdle(run, 900000, QStringLiteral("壁厚全量"));
    const auto fullValid = full["validCount"].toString().toULongLong();
    Require(fullValid > 0, QStringLiteral("壁厚全量无有效样本：%1").arg(JsonText(full)));
    detail["full"] = QJsonObject{{"validCount", full["validCount"]}, {"minimum", full["minimum"]},
        {"maximum", full["maximum"]}, {"coverage", full["coverage"]},
        {"sampleCount", full["sampleCount"]}, {"algorithmVersion", full["algorithmVersion"]},
        {"isDisplayReady", full["isDisplayReady"]}};

    auto* panel = run.window.GetModule(QStringLiteral("Wall"));
    Require(panel != nullptr, QStringLiteral("Wall 模块缺失"));
    panel->SetParameterPatch(QStringLiteral("Start"), {{"evaluationRoi", state.nestedRef}});
    SetText(run, page, QStringLiteral("wall-mesh"), state.fullSurfaceMesh);
    Pump(100);    const auto limitedRecord = ClickFooter(run, page, QStringLiteral("wall-run"),
        QStringLiteral("Wall"), QStringLiteral("Start"),
        {QStringLiteral("Succeeded"), QStringLiteral("SucceededWithDisplayFailure")}, 3600000);
    const auto limited = limitedRecord["result"].toObject();
    WaitModulesIdle(run, 900000, QStringLiteral("壁厚 ROI 限域"));
    const auto limitedValid = limited["validCount"].toString().toULongLong();
    // 限域 ROI 通过裁片三角形采样，碎片化会让样本计数变大，不能用 validCount <= 全量
    // 作为子集判据；按面积权重比较总采样面积才是收窄的真实度量。
    const auto totalSampleArea = [](const QJsonObject& result) {
        double sum = 0.0;
        const auto areas = result["reasonAreas"].toObject();
        for (auto it = areas.begin(); it != areas.end(); ++it) sum += it.value().toDouble();
        return sum;
    };
    const auto fullSampleArea = totalSampleArea(full);
    const auto limitedSampleArea = totalSampleArea(limited);
    Require(limitedSampleArea > 0.0 && limitedSampleArea <= fullSampleArea * (1.0 + 1e-6),
        QStringLiteral("ROI 限域壁厚采样面积超过全量：%1 > %2；full=%3 limited=%4")
            .arg(limitedSampleArea).arg(fullSampleArea).arg(JsonText(full)).arg(JsonText(limited)));
    Require(limitedSampleArea < fullSampleArea * 0.99,
        QStringLiteral("ROI 限域壁厚未实质收窄采样面积：%1 vs %2")
            .arg(limitedSampleArea).arg(fullSampleArea));
    Require(limitedValid > 0, QStringLiteral("ROI 限域壁厚无有效厚度样本"));
    Require(limitedRecord["parameters"].toObject()["evaluationRoi"].toString() == state.nestedRef,
        QStringLiteral("壁厚限域未携带 evaluationRoi"));
    detail["roiLimited"] = QJsonObject{{"validCount", limited["validCount"]},
        {"validCountFull", QString::number(fullValid)},
        {"sampleArea", limitedSampleArea}, {"sampleAreaFull", fullSampleArea},
        {"minimum", limited["minimum"]}, {"maximum", limited["maximum"]},
        {"coverage", limited["coverage"]}, {"algorithmVersion", limited["algorithmVersion"]},
        {"evaluationRoi", limitedRecord["parameters"].toObject()["evaluationRoi"]}};
    panel->SetParameterPatch(QStringLiteral("Start"), {{"evaluationRoi", QJsonValue()}});

    // #489 标量条 / 直方图同步：图例开关真实下发并更新评价。
    page = ShowPage(run, QStringLiteral("wall"));
    ClickMode(run, page, QStringLiteral("wall-tabs"), QStringLiteral("evaluate"));
    const auto scalarBar = ScalarBarCount(run);
    const auto legendBefore = RecordCount(run);
    Check(run, page, QStringLiteral("wall-has-legend"), false);
    (void)WaitRecord(run, legendBefore, QStringLiteral("Wall"), QStringLiteral("SetDisplay"),
        {QStringLiteral("Succeeded")}, 120000);
    const auto legendAfter = RecordCount(run);
    Check(run, page, QStringLiteral("wall-has-legend"), true);
    (void)WaitRecord(run, legendAfter, QStringLiteral("Wall"), QStringLiteral("SetDisplay"),
        {QStringLiteral("Succeeded")}, 120000);
    SetText(run, page, QStringLiteral("wall-lower"), Number(
        full["minimum"].toDouble() > 0 ? full["minimum"].toDouble() : 0.0));
    SetText(run, page, QStringLiteral("wall-upper"), Number(std::max(0.5, full["maximum"].toDouble())));
    Pump(80);
    const auto evaluationRecord = ClickFooter(run, page, QStringLiteral("wall-evaluate"),
        QStringLiteral("Wall"), QStringLiteral("SetEvaluation"),
        {QStringLiteral("Succeeded")}, 600000);
    detail["legend"] = QJsonObject{{"scalarBars", scalarBar},
        {"statisticsWidget", panel->GetStatisticsWidget() != nullptr},
        {"evaluationStatus", evaluationRecord["status"]},
        {"evaluationResult", evaluationRecord["result"].toObject()}};
    run.summary["wall"] = detail;
    return detail;
}

// ---------------------------------------------------------------------------------------------
// 阶段：报告导出与退场
// ---------------------------------------------------------------------------------------------

QJsonObject PhaseReportClose(SimRun& run, LegState& state, const LegSpec& spec)
{
    QJsonObject detail;
    auto* page = ShowPage(run, QStringLiteral("results"));
    auto* selector = page->findChild<QComboBox*>(QStringLiteral("right-show-results"));
    Require(selector != nullptr, QStringLiteral("报告结果选择器缺失"));
    Require(Wait([&] { return selector->count() > 1; }, 60000),
        QStringLiteral("报告页在 60 s 内没有可选结果条目"));
    int chosen = -1;
    for (int index = selector->count() - 1; index >= 0; --index)
        if (!selector->itemData(index).toString().isEmpty()) { chosen = index; break; }
    Require(chosen >= 0, QStringLiteral("报告页没有可选结果"));
    selector->setCurrentIndex(chosen);
    Pump(150);
    auto* format = page->findChild<QComboBox*>(QStringLiteral("report-format"));
    auto* name = page->findChild<QLineEdit*>(QStringLiteral("report-name"));
    auto* exportButton = page->findChild<QPushButton*>(QStringLiteral("report-export"));
    Require(format && name && exportButton, QStringLiteral("报告导出控件缺失"));
    QJsonObject exports;
    for (const auto& entry : std::vector<std::pair<QString, QString>>{
             {QStringLiteral("html"), QStringLiteral("html")}, {QStringLiteral("csv"), QStringLiteral("csv")}}) {
        const auto suffix = entry.first;
        const auto path = QDir(run.outputDir).filePath(
            QStringLiteral("batch17-%1-report.%2").arg(spec.leg, suffix));
        QFile::remove(path);
        format->setCurrentIndex(format->findData(suffix));
        name->setText(path);
        Pump(80);
        exportButton->click();
        Require(Wait([&] { return QFileInfo::exists(path) && QFileInfo(path).size() > 0; }, 120000),
            QStringLiteral("报告 %1 未导出").arg(path));
        QFile file(path);
        Require(file.open(QIODevice::ReadOnly), QStringLiteral("报告不可读 %1").arg(path));
        const auto content = QString::fromUtf8(file.readAll());
        Require(content.size() > 64, QStringLiteral("报告内容过短 %1").arg(path));
        if (suffix == QStringLiteral("html"))
            Require(content.contains(QStringLiteral("<html"), Qt::CaseInsensitive)
                    || content.contains(QStringLiteral("报告")),
                QStringLiteral("HTML 报告缺少可识别内容"));
        else
            Require(content.contains(','), QStringLiteral("CSV 报告缺少分隔列"));
        exports[suffix] = QJsonObject{{"path", path}, {"bytes", QFileInfo(path).size()}};
    }
    detail["exports"] = exports;

    WaitModulesIdle(run, 600000, QStringLiteral("报告导出"));
    // 非 surface 页不得触发跨轨表面键过滤日志；整条链要求零命中。
    const auto consoleAll = ReadConsoleLogSince(run, 0);
    const auto skippedKeys = consoleAll.count(QStringLiteral("SURFACE_ROI_KEY_SKIPPED"));
    Require(skippedKeys == 0,
        QStringLiteral("全链出现 %1 次 SURFACE_ROI_KEY_SKIPPED").arg(skippedKeys));
    detail["surfaceRoiKeySkipped"] = skippedKeys;
    detail["moduleIdle"] = ModuleIdleState(run);
    detail["nonTerminalRecords"] = NonTerminalRecordCount(run);
    Require(NonTerminalRecordCount(run) == 0,
        QStringLiteral("退场前仍有 %1 条未终态记录").arg(NonTerminalRecordCount(run)));
    const auto session = run.window.GetSession();
    Require(session != nullptr, QStringLiteral("退场前会话缺失"));
    // StopSession 在读取/报告任务尚未收口时返回 false；按关闭控制器的同一语义重试。
    bool stopped = false;
    for (int attempt = 0; attempt < 120 && !stopped; ++attempt) {
        stopped = run.window.StopSession();
        if (!stopped) Pump(500);
    }
    Require(stopped, QStringLiteral("StopSession 在重试后仍失败"));
    Require(Wait([&] { return session->GetIsStopped(); }, 120000),
        QStringLiteral("会话未在期限内停止"));
    detail["stopped"] = session->GetIsStopped();
    detail["backgroundReadsAfterStop"] = ModuleIdleState(run);
    run.summary["report"] = detail;
    run.summary["close"] = QJsonObject{{"stopped", detail["stopped"]}};
    return detail;
}

// ---------------------------------------------------------------------------------------------
// 阶段调度
// ---------------------------------------------------------------------------------------------

template <typename Fn>
void RunPhase(SimRun& run, const QString& name, Fn&& fn)
{
    if (!run.HasPhase(name)) {
        run.Log(QStringLiteral("PHASE_SKIP name=%1").arg(name));
        return;
    }
    StepScope step(run, name);
    try {
        step.Detail() = fn();
    } catch (const std::exception& error) {
        step.SetStatus(QStringLiteral("FAIL"));
        step.Detail()["error"] = QString::fromUtf8(error.what());
        throw;
    }
}

LegSpec PedalSpec()
{
    LegSpec spec;
    spec.leg = QStringLiteral("pedal");
    spec.rawPath = QStringLiteral("E:/ctdata/pedal_900x314x967_0.116.raw");
    spec.valueType = QStringLiteral("UInt16");
    spec.dims = {900, 314, 967};
    spec.spacing = {0.116, 0.116, 0.116};
    spec.expectOpenSurface = true;
    // nestedRef 内是直径 9.7–16 mm 的实心钢轴；壁厚页默认 span/16=2.26925 mm
    // 不足以到达对侧壁，按真实截面给 20 mm（覆盖 16 mm 并留裕量）。
    spec.wallMaxDistanceMm = 20.0;
    return spec;
}

LegSpec PocketwatchSpec()
{
    LegSpec spec;
    spec.leg = QStringLiteral("pocketwatch");
    spec.rawPath = QStringLiteral("E:/ctdata/pocketwatch_792x331x1001_0.06.raw");
    spec.valueType = QStringLiteral("UInt16");
    spec.dims = {792, 331, 1001};
    spec.spacing = {0.06, 0.06, 0.06};
    spec.expectOpenSurface = false;
    return spec;
}

} // namespace

int RunUiChainSim(TestWindow& window, const QString& leg, const QString& outputDir,
    const QString& consoleLog, const QStringList& phases, bool freshOutputs)
{
    try {
        Require(leg == QStringLiteral("pedal") || leg == QStringLiteral("pocketwatch"),
            QStringLiteral("未知模拟腿：%1（应为 pedal/pocketwatch）").arg(leg));
        Require(!outputDir.isEmpty(), QStringLiteral("缺少 --ui-chain-sim-output"));
        SimRun run(window, leg, outputDir, consoleLog, phases, freshOutputs);
        Require(Wait([&] { return window.GetIsReady() || !window.GetFailure().isEmpty(); }, 180000),
            QStringLiteral("工作台初始化未在期限内完成"));
        Require(window.GetIsReady(), QStringLiteral("工作台初始化失败：%1").arg(window.GetFailure()));
        // 显存采样必须可用（NVML 只读，DXGI 回退），避免交付件出现 -1 失真。
        const auto vramProbe = SampleMemory();
        Require(vramProbe.vramUsedMiB >= 0 && vramProbe.vramTotalMiB > 0,
            QStringLiteral("GPU 显存采样不可用（NVML/DXGI）：used=%1 total=%2")
                .arg(vramProbe.vramUsedMiB).arg(vramProbe.vramTotalMiB));
        const auto spec = leg == QStringLiteral("pedal") ? PedalSpec() : PocketwatchSpec();
        LegState state;
        run.summary["raw"] = spec.rawPath;
        run.summary["dims"] = QJsonArray{spec.dims[0], spec.dims[1], spec.dims[2]};
        run.summary["spacing"] = QJsonArray{spec.spacing[0], spec.spacing[1], spec.spacing[2]};
        try {
            RunPhase(run, QStringLiteral("import"), [&] { return PhaseImport(run, spec); });
            RunPhase(run, QStringLiteral("roi"), [&] { return PhaseRoi(run, state); });
            RunPhase(run, QStringLiteral("surface"), [&] { return PhaseSurface(run, state, spec); });
            if (spec.leg == QStringLiteral("pedal")) {
                RunPhase(run, QStringLiteral("measure"), [&] { return PhaseMeasure(run, state, spec); });
                RunPhase(run, QStringLiteral("crop"), [&] { return PhaseCrop(run, state, spec); });
            } else {
                run.Log(QStringLiteral("PHASE_SKIP name=measure reason=pocketwatch-leg"));
                run.Log(QStringLiteral("PHASE_SKIP name=crop reason=pocketwatch-leg"));
            }
            RunPhase(run, QStringLiteral("part"), [&] { return PhasePart(run, state, spec); });
            RunPhase(run, QStringLiteral("gap"), [&] { return PhaseGap(run, state); });
            RunPhase(run, QStringLiteral("wall"), [&] { return PhaseWall(run, state, spec); });
            RunPhase(run, QStringLiteral("report"), [&] { return PhaseReportClose(run, state, spec); });
            RunPhase(run, QStringLiteral("close"), [&] {
                const auto session = window.GetSession();
                const bool stopped = !session || session->GetIsStopped();
                Require(stopped, QStringLiteral("退场后会话仍在运行"));
                const auto pending = NonTerminalRecordCount(run);
                Require(pending == 0, QStringLiteral("退场后仍有 %1 条未终态记录").arg(pending));
                return QJsonObject{{"stopped", stopped}, {"nonTerminalRecords", pending},
                    {"moduleState", ModuleIdleState(run)}};
            });
        } catch (const std::exception& error) {
            run.summary["status"] = QStringLiteral("FAIL");
            run.summary["error"] = QString::fromUtf8(error.what());
            run.summary["failedPhase"] = run.currentStep;
            run.WriteJson();
            if (const auto session = window.GetSession(); session && !session->GetIsStopped())
                (void)window.StopSession();
            run.Log(QStringLiteral("SIM_RESULT leg=%1 status=FAIL phase=%2 error=%3")
                .arg(leg, run.currentStep, QString::fromUtf8(error.what())));
            std::cerr << "SIM_RESULT leg=" << leg.toStdString() << " status=FAIL phase="
                      << run.currentStep.toStdString() << " error=" << error.what() << std::endl;
            return 1;
        }
        run.summary["status"] = QStringLiteral("PASS");
        run.summary["elapsedMs"] = run.legClock.elapsed();
        run.WriteJson();
        run.Log(QStringLiteral("SIM_RESULT leg=%1 status=PASS steps=%2 elapsed_ms=%3")
            .arg(leg).arg(static_cast<int>(run.steps.size())).arg(run.legClock.elapsed()));
        std::cout << "SIM_RESULT leg=" << leg.toStdString() << " status=PASS steps="
                  << run.steps.size() << " elapsed_ms=" << run.legClock.elapsed() << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "SIM_RESULT leg=" << leg.toStdString() << " status=FAIL setup error="
                  << error.what() << std::endl;
        return 2;
    }
}

} // namespace Manual
