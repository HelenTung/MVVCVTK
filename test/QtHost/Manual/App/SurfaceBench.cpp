// 测试用途：表面测定工作台端到端基准。
// 计时对象是“点击生成表面 → 业务终态 → 显示就绪”，并单独采样 UI 线程停顿。
#include "SurfaceBench.h"
#include "Host/Internal/HostSessionAccess.h"
#include "App/TestWindow.h"
#include "Modules/ModulePanel.h"
#include "Support/JsonInput.h"
#include "Support/PrototypePage.h"
#include "UiStallSampler.h"
#include "RenderBench.h"

#include <QAbstractButton>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextStream>
#include <QThread>

#include <Windows.h>
#include <Psapi.h>
#include <TlHelp32.h>

#include <algorithm>
#include <array>
#include <cwchar>
#include <iostream>
#include <memory>
#include <optional>
#include <vector>

namespace Manual {
namespace {

struct CpuTimes final { unsigned long long idle = 0, kernel = 0, user = 0; };

CpuTimes ReadCpuTimes()
{
    FILETIME idle{}, kernel{}, user{};
    GetSystemTimes(&idle, &kernel, &user);
    const auto toU64 = [](const FILETIME& value) {
        ULARGE_INTEGER number{};
        number.LowPart = value.dwLowDateTime;
        number.HighPart = value.dwHighDateTime;
        return static_cast<unsigned long long>(number.QuadPart);
    };
    return { toU64(idle), toU64(kernel), toU64(user) };
}

int CountProcess(const wchar_t* name)
{
    int count = 0;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, name) == 0) ++count;
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return count;
}

struct NoiseSample final
{
    double systemCpuPct = 0.0;
    int clCount = 0;
    int msbuildCount = 0;
    int qtCount = 0;
};

// 一次测量窗口内的全机 CPU 占用与并发实例/编译进程数量，用于标注噪声。
class NoiseWindow final
{
public:
    NoiseWindow() : m_start(ReadCpuTimes()), m_cl(CountProcess(L"cl.exe")),
        m_msbuild(CountProcess(L"MSBuild.exe")), m_qt(CountProcess(L"QtFeatureManual.exe")) {}
    NoiseSample Close()
    {
        const auto end = ReadCpuTimes();
        const auto idle = end.idle - m_start.idle;
        const auto total = (end.kernel - m_start.kernel) + (end.user - m_start.user);
        NoiseSample sample;
        sample.systemCpuPct = total > 0 ? 100.0 * (1.0 - static_cast<double>(idle) / static_cast<double>(total)) : 0.0;
        sample.clCount = std::max(m_cl, CountProcess(L"cl.exe"));
        sample.msbuildCount = std::max(m_msbuild, CountProcess(L"MSBuild.exe"));
        sample.qtCount = std::max(m_qt, CountProcess(L"QtFeatureManual.exe"));
        return sample;
    }
private:
    CpuTimes m_start;
    int m_cl = 0, m_msbuild = 0, m_qt = 0;
};

struct MemPeak final
{
    unsigned long long workingSet = 0;
    unsigned long long privateBytes = 0;
};

void SampleMemory(MemPeak& peak)
{
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
            sizeof(counters))) {
        peak.workingSet = std::max(peak.workingSet, static_cast<unsigned long long>(counters.WorkingSetSize));
        peak.privateBytes = std::max(peak.privateBytes, static_cast<unsigned long long>(counters.PrivateUsage));
    }
}

struct UiGap final
{
    qint64 maxMs = 0;
    qint64 blockedMs = 0;   // 超过 20 ms 的部分累计
    qint64 over50 = 0;
    qint64 over100 = 0;
};

void AccountGap(UiGap& gap, qint64 durationMs)
{
    gap.maxMs = std::max(gap.maxMs, durationMs);
    if (durationMs > 20) gap.blockedMs += durationMs - 20;
    if (durationMs > 50) ++gap.over50;
    if (durationMs > 100) ++gap.over100;
}

struct RunOutcome final
{
    bool settled = false;
    bool displayReady = false;
    QString status;
    qint64 businessMs = -1;
    qint64 displayMs = -1;
    qint64 recordElapsedMs = -1;
    UiGap ui;
    MemPeak mem;
    QJsonObject state;
};

int RecordCount(TestWindow& window)
{
    return window.GetRecords().GetRecords()["records"].toArray().size();
}

QJsonObject NewTerminalRecord(TestWindow& window, int before, const QString& action)
{
    const auto records = window.GetRecords().GetRecords()["records"].toArray();
    for (int index = before; index < records.size(); ++index) {
        const auto record = records[index].toObject();
        if (!action.isEmpty() && record["action"].toString() != action) continue;
        if (record["isTerminal"].toBool()) return record;
    }
    return {};
}

bool WaitForPage(TestWindow& window, int timeoutMs)
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < timeoutMs) {
        auto* page = window.findChild<PrototypePage*>("prototypePage_surface");
        auto* panel = window.ActivePanel();
        if (page && panel && panel->GetName() == "Surface" && page->isVisible()) return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return false;
}

// 入场前等 Data 的 ActivateAccepted 等忙操作真正收口，而不是靠固定时长赌它已完成。
// 等待预算默认 120 s，可用 MVVCVTK_BENCH_IDLE_WAIT_MS 覆盖；processEvents 可能被同步任务
// 阻塞，实际 waitedMs 可超过该值（证据：395064/427304 ms）。超时返回 false 并给出忙操作与等待时长。
int BenchIdleWaitMs()
{
    bool valid = false;
    const int configured = qEnvironmentVariableIntValue("MVVCVTK_BENCH_IDLE_WAIT_MS", &valid);
    return valid && configured > 0 ? configured : 120000;
}

bool WaitForWorkflowIdle(TestWindow& window, QString& busyDetail)
{
    const int timeoutMs = BenchIdleWaitMs();
    QElapsedTimer clock;
    clock.start();
    for (;;) {
        const auto busy = window.GetWorkflow().GetBusyOperation();
        if (!busy) return true;
        if (clock.elapsed() >= timeoutMs) {
            const auto record = window.GetRecords().GetRecord(busy);
            busyDetail = QString("busyOperation=%1 busyModule=%2 busyAction=%3 waitedMs=%4 timeoutMs=%5")
                .arg(busy).arg(record["module"].toString()).arg(record["action"].toString())
                .arg(clock.elapsed()).arg(timeoutMs);
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
}

// busy 负例专用 setup：只认 OpenRaw 之前记录边界之后的本次 Data Load / ActivateAccepted。
QJsonObject LatestDataRecord(const QJsonArray& records, std::uint64_t boundary, const QString& action)
{
    QJsonObject latest;
    std::uint64_t latestId = boundary;
    for (const auto& value : records) {
        const auto record = value.toObject();
        if (record["module"].toString() != QStringLiteral("Data")
            || record["action"].toString() != action) continue;
        bool valid = false;
        const auto id = record["operationId"].toString().toULongLong(&valid);
        if (valid && id > latestId) {
            latestId = id;
            latest = record;
        }
    }
    return latest;
}

// 有界等待本次 Load 与 Activate 成对收口；失败原因按 Load/Activate 的失败、拒绝、
// 缺 acceptedRevision 与等待超时细分，供 uncovered 日志定位。
// 绑定规则：
// - 只认边界之后的本次 Data Load，且必须真实终态 Succeeded、admission 接纳；
// - 本次 Load 成功当刻读取并固定 snapshot.load.acceptedRevision；不读 record.current，
//   后者是完成瞬间的显示 descriptor，可能是旧 active 修订，不能替代 accepted；
// - ActivateAccepted 必须晚于被固定的 Load（activateId > loadId），其 admission.target 与
//   固定的 acceptedRevision、snapshot.load.activeRevision、当前图像 descriptor 非空相等；
//   同 ref 是合法激活，不要求修订发生变化；
// - workflow 空闲后才返回，供调用方发真实 Part Start。setup 使用独立 420s 预算，
//   与负例在 Part 接纳后临时收紧的 1ms WAIT 预算无关。
bool WaitForBusyNegativeSetup(TestWindow& window, std::uint64_t boundary,
    QString& reason, QString& detail)
{
    constexpr int kSetupTimeoutMs = 420000;
    QElapsedTimer clock;
    clock.start();
    QString loadStatus, activateStatus, target, activeRef;
    bool loadAccepted = false, activateAccepted = false;
    bool loadTerminal = false, activateTerminal = false;
    std::uint64_t busy = 0;
    std::uint64_t loadId = 0, activateId = 0;
    // 本次 Load 成功时固定的 acceptedRevision 与其 Load 记录号；固定后不再改读。
    QString acceptedRef;
    std::uint64_t boundLoadId = 0;
    for (;;) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        const auto records = window.GetRecords().GetRecords()["records"].toArray();
        const auto load = LatestDataRecord(records, boundary, QStringLiteral("Load"));
        const auto activate = LatestDataRecord(records, boundary, QStringLiteral("ActivateAccepted"));
        bool loadIdValid = false, activateIdValid = false;
        loadId = load["operationId"].toString().toULongLong(&loadIdValid);
        activateId = activate["operationId"].toString().toULongLong(&activateIdValid);
        loadStatus = load["status"].toString();
        activateStatus = activate["status"].toString();
        loadTerminal = loadIdValid && load["isTerminal"].toBool();
        activateTerminal = activateIdValid && activate["isTerminal"].toBool();
        loadAccepted = load["admission"].toObject().value("isAccepted").toBool();
        activateAccepted = activate["admission"].toObject().value("isAccepted").toBool();
        target = activate["admission"].toObject().value("target").toString();
        const auto session = window.GetSession();
        const auto descriptor = session ? session->GetImageDescriptor()
                                        : std::optional<ImageDescriptor>{};
        activeRef = descriptor ? GetRefText(descriptor->dataRevision) : QString();
        busy = window.GetWorkflow().GetBusyOperation();

        // Load 终态未成功/未接纳时继续等待不会改变绑定，立即按细因收口。
        if (loadTerminal && (loadStatus != QStringLiteral("Succeeded") || !loadAccepted)) {
            reason = loadStatus == QStringLiteral("Rejected") || !loadAccepted
                ? QStringLiteral("setup_load_rejected") : QStringLiteral("setup_load_failed");
            detail = QString("load=%1 status=%2 accepted=%3")
                .arg(loadId).arg(loadStatus).arg(loadAccepted ? 1 : 0);
            return false;
        }
        // 本次 Load 成功当刻固定 acceptedRevision（只读 snapshot；不拿 record.current 旧 descriptor）。
        if (boundLoadId == 0 && loadTerminal && loadStatus == QStringLiteral("Succeeded")
            && loadAccepted) {
            const auto snapshot = session ? HostInternal::GetSessionSnapshot(*session)
                                          : std::optional<HostInternal::StateSnapshot>{};
            if (snapshot && GetDataRevisionRefValid(snapshot->load.acceptedRevision)) {
                acceptedRef = GetRefText(snapshot->load.acceptedRevision);
                boundLoadId = loadId;
            }
        }

        // Activate 终态未成功/未接纳时立即按细因收口。
        if (activateTerminal && (activateStatus != QStringLiteral("Succeeded") || !activateAccepted)) {
            reason = activateStatus == QStringLiteral("Rejected") || !activateAccepted
                ? QStringLiteral("setup_activate_rejected") : QStringLiteral("setup_activate_failed");
            detail = QString("activate=%1 status=%2 accepted=%3")
                .arg(activateId).arg(activateStatus).arg(activateAccepted ? 1 : 0);
            return false;
        }
        if (activateTerminal && activateStatus == QStringLiteral("Succeeded") && activateAccepted) {
            // target 由 DataTest 在 move 之前写入 admission；为空或不属于固定 accepted 即绑定失败。
            if (target.isEmpty()) {
                reason = QStringLiteral("setup_target_missing");
                detail = QString("activate=%1 load=%2").arg(activateId).arg(boundLoadId);
                return false;
            }
            if (boundLoadId != 0 && target != acceptedRef) {
                reason = QStringLiteral("setup_target_mismatch");
                detail = QString("activate=%1 load=%2 target=%3 accepted=%4")
                    .arg(activateId).arg(boundLoadId).arg(target, acceptedRef);
                return false;
            }
        }

        const bool pairBound = boundLoadId != 0 && loadId == boundLoadId
            && activateIdValid && activateId > boundLoadId;
        const bool loadOk = pairBound && loadTerminal
            && loadStatus == QStringLiteral("Succeeded") && loadAccepted;
        const bool activateOk = pairBound && activateTerminal
            && activateStatus == QStringLiteral("Succeeded") && activateAccepted;
        if (busy == 0 && loadOk && activateOk && !acceptedRef.isEmpty() && !target.isEmpty()
            && target == acceptedRef && !activeRef.isEmpty() && target == activeRef) {
            // 最后再核实 session 侧 active 修订与 target 相等（非空）；不重新解释 accepted。
            const auto snapshot = session ? HostInternal::GetSessionSnapshot(*session)
                                          : std::optional<HostInternal::StateSnapshot>{};
            const auto snapshotActive = snapshot && GetDataRevisionRefValid(snapshot->load.activeRevision)
                ? GetRefText(snapshot->load.activeRevision) : QString();
            if (!snapshotActive.isEmpty() && target == snapshotActive) {
                detail = QString("load=%1 activate=%2 target=%3 accepted=%4 active=%5 busy=0")
                    .arg(loadId).arg(activateId).arg(target, acceptedRef, activeRef);
                return true;
            }
        }
        if (clock.elapsed() >= kSetupTimeoutMs) break;
        QThread::msleep(20);
    }
    // 超时细分：缺 accepted / active 不匹配 / 记录或配对未到（含 workflow 未空闲）。
    QString snapshotActive;
    if (const auto session = window.GetSession()) {
        const auto snapshot = HostInternal::GetSessionSnapshot(*session);
        if (snapshot && GetDataRevisionRefValid(snapshot->load.activeRevision))
            snapshotActive = GetRefText(snapshot->load.activeRevision);
    }
    if (boundLoadId == 0 && loadTerminal && loadStatus == QStringLiteral("Succeeded") && loadAccepted)
        reason = QStringLiteral("setup_missing_accepted");
    else if (boundLoadId != 0 && activateTerminal && activateStatus == QStringLiteral("Succeeded")
        && activateAccepted && !target.isEmpty() && target == acceptedRef
        && (!activeRef.isEmpty() || !snapshotActive.isEmpty())
        && (target != activeRef || target != snapshotActive))
        reason = QStringLiteral("setup_active_mismatch");
    else
        reason = QStringLiteral("setup_timeout");
    detail = QString("busy=%1 load=%2/%3/%4 accepted=%5 activate=%6/%7/%8 target=%9 active=%10 activeSnapshot=%11 waitedMs=%12")
        .arg(busy).arg(loadId).arg(loadStatus).arg(loadAccepted ? 1 : 0)
        .arg(acceptedRef.isEmpty() ? QStringLiteral("<none>") : acceptedRef)
        .arg(activateId).arg(activateStatus).arg(activateAccepted ? 1 : 0)
        .arg(target.isEmpty() ? QStringLiteral("<none>") : target,
            activeRef.isEmpty() ? QStringLiteral("<none>") : activeRef,
            snapshotActive.isEmpty() ? QStringLiteral("<none>") : snapshotActive)
        .arg(clock.elapsed());
    return false;
}

bool SetMode(TestWindow& window, PrototypePage* page, const QString& mode,
    const QString& iso, const QString& low, const QString& high)
{
    if (!page) return false;
    if (mode == "auto") {
        if (auto* button = window.findChild<QAbstractButton*>("surface-source-auto")) {
            if (!button->isChecked()) button->click();
        }
        return true;
    }
    if (auto* button = window.findChild<QAbstractButton*>("surface-source-manual")) {
        if (!button->isChecked()) button->click();
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    if (!iso.isEmpty()) page->SetFieldText("surface-iso", iso);
    page->SetFieldText("surface-low", mode == "range" ? low : QString());
    page->SetFieldText("surface-high", mode == "range" ? high : QString());
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return true;
}

RunOutcome RunOnceAttempt(TestWindow& window, const QString& mode,
    const QString& iso, const QString& low, const QString& high)
{
    RunOutcome outcome;
    auto* page = window.findChild<PrototypePage*>("prototypePage_surface");
    auto* panel = window.GetModule("Surface");
    if (!page || !panel) return outcome;
    SetMode(window, page, mode, iso, low, high);
    auto* run = window.findChild<QAbstractButton*>("surface-run");
    if (!run) return outcome;
    {
        // 数据加载完成后面板仍可能短暂没有输入；等到当前输入出现再点，避免被策略拒绝。
        QElapsedTimer inputClock;
        inputClock.start();
        bool hasInput = false;
        while (inputClock.elapsed() < 30000) {
            panel->Observe();
            hasInput = !panel->GetObservedState()["source"].toString().isEmpty();
            if (hasInput) break;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
        if (!hasInput) { outcome.status = QStringLiteral("NoInput"); return outcome; }
    }
    {
        QElapsedTimer enableClock;
        enableClock.start();
        while (!run->isEnabled() && enableClock.elapsed() < 30000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(5);
        }
        if (!run->isEnabled()) { outcome.status = QStringLiteral("RunDisabled"); return outcome; }
    }
    const int before = RecordCount(window);
    NoiseWindow noise;
    QElapsedTimer clock;
    clock.start();
    run->click();
    SampleMemory(outcome.mem);
    qint64 last = clock.elapsed();
    qint64 lastReport = clock.elapsed();
    int memCounter = 0;
    while (clock.elapsed() < 1800000) {
        const auto record = NewTerminalRecord(window, before, QStringLiteral("GlobalAutomatic"));
        if (!record.isEmpty()) {
            outcome.settled = true;
            outcome.status = record["status"].toString();
            outcome.state["__message"] = record["result"].toObject()["message"].toString();
            outcome.recordElapsedMs = record["elapsedMs"].toString().toLongLong();
            outcome.businessMs = clock.elapsed();
            break;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(2);
        if ((++memCounter & 63) == 0) SampleMemory(outcome.mem);
        const auto now = clock.elapsed();
        AccountGap(outcome.ui, now - last);
        last = now;
        if (now - lastReport >= 10000) {
            lastReport = now;
            panel->Observe();
            const auto state = panel->GetObservedState();
            std::cout << "SURFACE_BENCH_PROGRESS mode=" << mode.toStdString()
                      << " elapsedMs=" << now
                      << " stage=" << state["stage"].toInt()
                      << " progress=" << state["progress"].toDouble()
                      << " points=" << state["points"].toString().toStdString() << '\n';
        }
    }
    if (!outcome.settled) outcome.businessMs = clock.elapsed();
    // 结果出现：正式结果与显示批次都就绪；显示准备在 worker 侧完成，这里只等观察状态。
    last = clock.elapsed();
    const bool expectDisplay = outcome.status == "Succeeded";
    qint64 displayReport = clock.elapsed();
    while (expectDisplay && clock.elapsed() < outcome.businessMs + 30000) {
        panel->Observe();
        const auto state = panel->GetObservedState();
        if (state["isDisplayComplete"].toBool() || state["hasDisplayFailure"].toBool()) {
            outcome.displayReady = state["isDisplayComplete"].toBool();
            outcome.displayMs = clock.elapsed();
            outcome.state = state;
            break;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(2);
        if ((++memCounter & 63) == 0) SampleMemory(outcome.mem);
        const auto now = clock.elapsed();
        AccountGap(outcome.ui, now - last);
        last = now;
        if (now - displayReport >= 10000) {
            displayReport = now;
            std::cout << "SURFACE_BENCH_PROGRESS mode=" << mode.toStdString()
                      << " phase=display elapsedMs=" << now
                      << " requested=" << state["displayRequestedBatches"].toString().toStdString()
                      << " loaded=" << state["displayLoadedBatches"].toString().toStdString() << '\n';
        }
    }
    if (outcome.displayMs < 0) {
        panel->Observe();
        outcome.state = panel->GetObservedState();
        outcome.displayMs = outcome.businessMs;
    }
    const auto noiseSample = noise.Close();
    SampleMemory(outcome.mem);
    outcome.state["__cpuPct"] = noiseSample.systemCpuPct;
    outcome.state["__clCount"] = noiseSample.clCount;
    outcome.state["__msbuildCount"] = noiseSample.msbuildCount;
    outcome.state["__qtCount"] = noiseSample.qtCount;
    return outcome;
}

// 首次提交可能因面板尚未观察到输入被策略拒绝；重试只丢弃被拒绝的尝试，不重复计数。
RunOutcome RunOnce(TestWindow& window, const QString& mode,
    const QString& iso, const QString& low, const QString& high)
{
    RunOutcome outcome;
    for (int attempt = 0; attempt < 5; ++attempt) {
        // 先等工作流空闲（Data ActivateAccepted 等）；超过等待预算返回超时，不无限等
        // （processEvents 若被同步任务阻塞，实际 waitedMs 可能超过预算）。
        QString busyDetail;
        if (!WaitForWorkflowIdle(window, busyDetail)) {
            outcome.status = QStringLiteral("BusyTimeout");
            outcome.state["__message"] = QStringLiteral("等待工作流空闲超时：%1").arg(busyDetail);
            std::cout << "SURFACE_BENCH_WAIT status=timeout " << busyDetail.toStdString() << '\n';
            return outcome;
        }
        outcome = RunOnceAttempt(window, mode, iso, low, high);
        if (outcome.status != QStringLiteral("Rejected")) break;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(1500);
    }
    return outcome;
}

QString GetRefText(const QJsonObject& state, const char* key)
{
    return state.value(key).toString();
}

QString FormatLine(const QString& mode, int iteration, const RunOutcome& outcome)
{
    const auto& state = outcome.state;
    const auto isoEstimate = state["isoEstimate"].toObject();
    QString line;
    QTextStream stream(&line);
    stream << "SURFACE_BENCH mode=" << mode
           << " iter=" << iteration
           << " status=" << outcome.status
           << " displayReady=" << (outcome.displayReady ? 1 : 0)
           << " businessMs=" << outcome.businessMs
           << " displayMs=" << outcome.displayMs
           << " recordMs=" << outcome.recordElapsedMs
           << " uiMaxGapMs=" << outcome.ui.maxMs
           << " uiBlockedMs=" << outcome.ui.blockedMs
           << " uiOver50=" << outcome.ui.over50
           << " uiOver100=" << outcome.ui.over100
           << " memPeakMB=" << (outcome.mem.workingSet / (1024.0 * 1024.0))
           << " memPrivateMB=" << (outcome.mem.privateBytes / (1024.0 * 1024.0))
           << " points=" << GetRefText(state, "points")
           << " objects=" << state["objectCount"].toVariant().toString()
           << " areaMM2=" << QString::number(state["surfaceAreaMM2"].toDouble(), 'g', 17)
           << " volumeMM3=" << QString::number(state["surfaceVolumeMM3"].toDouble(), 'g', 17)
           << " totalAreaMM2=" << QString::number(state["totalSurfaceAreaMM2"].toDouble(), 'g', 17)
           << " totalVolumeMM3=" << QString::number(state["totalSurfaceVolumeMM3"].toDouble(), 'g', 17)
           << " areaObjects=" << GetRefText(state, "surfaceAreaObjectCount")
           << " volumeObjects=" << GetRefText(state, "surfaceVolumeObjectCount")
           << " truncatedObjects=" << GetRefText(state, "truncatedSurfaceObjectCount")
           << " closedObjects=" << GetRefText(state, "closedSurfaceVolumeObjectCount")
           << " iso=" << QString::number(isoEstimate["iso"].toDouble(), 'g', 17)
           << " background=" << QString::number(isoEstimate["background"].toDouble(), 'g', 17)
           << " material=" << QString::number(isoEstimate["material"].toDouble(), 'g', 17)
           << " sysCpuPct=" << QString::number(state["__cpuPct"].toDouble(), 'f', 1)
           << " cl=" << state["__clCount"].toInt()
           << " msbuild=" << state["__msbuildCount"].toInt()
           << " qtInstances=" << state["__qtCount"].toInt()
           << " error=\"" << state["error"].toString() << "\""
           << " message=\"" << state["__message"].toString() << "\"";
    stream.flush();
    return line;
}

class Emitter final
{
public:
    explicit Emitter(QFile& file) : m_file(file) {}
    void Line(const QString& text)
    {
        std::cout << text.toStdString() << '\n';
        if (m_file.isOpen()) {
            QTextStream stream(&m_file);
            stream.setCodec("UTF-8");
            stream << text << '\n';
            stream.flush();
        }
    }
private:
    QFile& m_file;
};

enum class CancelBenchResult { Pass, Fail, Uncovered };

CancelBenchResult RunCancel(Emitter& emitter, TestWindow& window)
{
    auto* panel = window.GetModule("Surface");
    auto* page = window.findChild<PrototypePage*>("prototypePage_surface");
    auto* run = window.findChild<QAbstractButton*>("surface-run");
    if (!panel || !page) {
        emitter.Line(QStringLiteral("SURFACE_BENCH_CANCEL_RESULT result=uncovered reason=surface_controls_missing"));
        return CancelBenchResult::Uncovered;
    }
    if (!run || !run->isEnabled()) {
        emitter.Line(QStringLiteral("SURFACE_BENCH_CANCEL_RESULT result=uncovered reason=run_disabled"));
        return CancelBenchResult::Uncovered;
    }
    {
        QElapsedTimer inputClock;
        inputClock.start();
        while (inputClock.elapsed() < 30000) {
            panel->Observe();
            if (!panel->GetObservedState()["source"].toString().isEmpty()) break;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(10);
        }
    }
    SetMode(window, page, "auto", {}, {}, {});
    const int before = RecordCount(window);
    UiGap ui;
    QElapsedTimer clock;
    clock.start();
    run->click();
    // 只等 400 ms 让 worker 进入计算，不判断业务状态。
    qint64 last = clock.elapsed();
    while (clock.elapsed() < 400) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
        const auto now = clock.elapsed();
        AccountGap(ui, now - last);
        last = now;
    }
    const auto startMs = clock.elapsed();
    auto params = QJsonObject{};
    try { params = panel->GetActionParameters("Stop"); } catch (...) {}
    QElapsedTimer cancelClock;
    cancelClock.start();
    bool settled = false;
    QString status;
    try {
        panel->SendAction("Stop", params, [&](const QString& value, const QJsonObject&) {
            settled = true;
            status = value;
        });
    } catch (const std::exception& error) {
        status = QString::fromUtf8(error.what());
    }
    last = cancelClock.elapsed();
    while (cancelClock.elapsed() < 30000 && !settled) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
        const auto now = cancelClock.elapsed();
        AccountGap(ui, now - last);
        last = now;
    }
    const auto cancelMs = cancelClock.elapsed();
    // 等待本次测定的终态记录，确认取消已落到测定请求本身。
    QJsonObject record;
    while (clock.elapsed() < startMs + 30000 && record.isEmpty()) {
        record = NewTerminalRecord(window, before, QStringLiteral("GlobalAutomatic"));
        if (record.isEmpty()) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(2);
        }
    }
    QString line;
    QTextStream stream(&line);
    stream << "SURFACE_BENCH_CANCEL stopStatus=" << status
           << " cancelMs=" << cancelMs
           << " settled=" << (settled ? 1 : 0)
           << " runStatus=" << record["status"].toString()
           << " runMs=" << record["elapsedMs"].toString()
           << " uiMaxGapMs=" << ui.maxMs
           << " uiBlockedMs=" << ui.blockedMs;
    stream.flush();
    emitter.Line(line);
    // 预期 Cancelled 才是取消验证通过；Stop 拒绝/失败、回调未 settle、无终态或
    // 运行在 Stop 前已完成（未实际覆盖取消）都必须显式计入失败/未覆盖，不能默默 exit 0。
    const auto runStatus = record["status"].toString();
    CancelBenchResult result = CancelBenchResult::Pass;
    QString reason;
    if (!settled) {
        result = CancelBenchResult::Fail;
        reason = QStringLiteral("stop_callback_unsettled");
    } else if (status != QStringLiteral("Succeeded")) {
        // Surface Test 的 Stop 动作只以 Succeeded/Cancelled/Failed 收口（SurfaceTest.cpp:409-412）；
        // Observed 属 CancelRead（SurfaceTest.cpp:539），不在 RunCancel 的 Stop 调用路径。
        result = CancelBenchResult::Fail;
        reason = QStringLiteral("stop_status_%1").arg(status);
    } else if (record.isEmpty()) {
        result = CancelBenchResult::Fail;
        reason = QStringLiteral("run_terminal_missing");
    } else if (runStatus != QStringLiteral("Cancelled")) {
        result = runStatus == QStringLiteral("Succeeded") ? CancelBenchResult::Uncovered : CancelBenchResult::Fail;
        reason = QStringLiteral("run_status_%1").arg(runStatus);
    }
    emitter.Line(QStringLiteral("SURFACE_BENCH_CANCEL_RESULT result=%1 reason=%2")
        .arg(result == CancelBenchResult::Pass ? QStringLiteral("pass")
            : result == CancelBenchResult::Fail ? QStringLiteral("fail") : QStringLiteral("uncovered"), reason));
    return result;
}

} // namespace

bool RunSurfaceBench(TestWindow& window, const QString& outputDir, int repeats, const QString& modes,
    bool skipPreviewWait)
{
    const auto stallWatch = BeginUiStallWatch(&window, 100);
    (void)stallWatch;
    QDir().mkpath(outputDir);
    QFile log(QDir(outputDir).filePath("surface-bench.log"));
    log.open(QIODevice::WriteOnly | QIODevice::Truncate);
    Emitter emitter(log);
    int benchFailures = 0;
    int measuredIterations = 0;
    // 三种模式都经同一个 GlobalAutomatic/Determine 业务入口（surface-run），正式快照统一提供
    // points 与 isDisplayComplete/hasDisplayFailure；因此统一要求成功终态 + 显示就绪 + points>0，
    // 不能只拿 Succeeded 代替实际显示/当前输出，也不能让空跑退出 0。
    const auto isMeasuredSuccess = [](const RunOutcome& outcome) {
        if (outcome.status != QStringLiteral("Succeeded") || !outcome.displayReady) return false;
        const auto points = outcome.state["points"];
        return points.isDouble() ? points.toDouble() > 0
                                 : points.toString().toLongLong() > 0;
    };
    emitter.Line(QStringLiteral("SURFACE_BENCH_LOG version=1"));
    // 显式负例：真实 busy 操作可能短于下方页面前置 + 10×100ms settle（本次真实 Part 仅 80ms，
    // 而入口到首个 RunOnce 的 WAIT 约 1s），若等到 RunOnce 才检查必然读到 busy=0。
    // 只在 skipPreviewWait（负例独占）把既有 WaitForWorkflowIdle 前移到入口：同一真实预算、
    // 同一真实 busy、不睡眠强造超时；超时按既有 BusyTimeout 语义记一次失败并收口。
    // 该行经 Emitter 写入 surface-bench.log（旧 RunOnce 路径只写 stdout，脚本无法判定）。
    if (skipPreviewWait) {
        QString busyDetail;
        if (!WaitForWorkflowIdle(window, busyDetail)) {
            emitter.Line(QString("SURFACE_BENCH_WAIT status=timeout %1").arg(busyDetail));
            emitter.Line(QStringLiteral("SURFACE_BENCH_FAILURES n=1"));
            emitter.Line(QStringLiteral("SURFACE_BENCH_DONE"));
            return false;
        }
    }
    if (auto* mode = window.findChild<QAbstractButton*>("mode-Surface")) mode->click();
    if (!WaitForPage(window, 8000)) {
        emitter.Line(QStringLiteral("SURFACE_BENCH failed: surface page not active"));
        return false;
    }
    const auto descriptor = window.GetSession() ? window.GetSession()->GetImageDescriptor()
                                                 : std::optional<ImageDescriptor>{};
    const auto dims = descriptor ? descriptor->dims : std::array<int, 3>{};
    emitter.Line(QString("SURFACE_BENCH_START dims=%1,%2,%3 repeats=%4")
        .arg(dims[0]).arg(dims[1]).arg(dims[2]).arg(repeats));

    // 683d0cb4 起测试工作台进入 Surface 页会自动预览并在整卷上计算；等它收口再测正式路径，
    // 否则首个 GlobalAutomatic 会被 busy=Preview 拒绝（RunOnce 只重试 5×1.5s）。
    // 仅测试入口等待，产品代码不变；与 VerifySurfaceMode 的 enter 等待口径一致。
    // 显式负例（skipPreviewWait）入场时已有真实 Part busy，必须直接进入 RunOnce 等待预算。
    if (!skipPreviewWait) {
        if (auto* panel = window.GetModule("Surface")) {
            QElapsedTimer previewClock;
            previewClock.start();
            while (previewClock.elapsed() < 180000) {
                panel->Observe();
                if (panel->GetObservedState().value(QStringLiteral("hasPreview")).toBool()
                    && !panel->GetHasPending()) break;
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                QThread::msleep(100);
            }
        }
    }

    QString iso, low, high;
    // 数据加载完成后先让页面/面板完成一次观测，避免首个提交被策略拒绝。
    for (int settle = 0; settle < 10; ++settle) {
        if (auto* panel = window.GetModule("Surface")) panel->Observe();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(100);
    }
    const bool allModes = modes.isEmpty() || modes == QStringLiteral("all");
    const bool runAuto = allModes || modes.contains(QStringLiteral("auto"));
    const bool runIso = allModes || modes.contains(QStringLiteral("iso"));
    const bool runRange = allModes || modes.contains(QStringLiteral("range"));
    // 预热：数据加载后的首次提交可能被策略拒绝；先跑一次自动并丢弃，避免计入基线。
    if (runAuto) (void)RunOnce(window, "auto", {}, {}, {});
    for (int iteration = 0; iteration < repeats; ++iteration) {
        // 第一轮先跑全局自动，用其估计值固定后续 ISO/范围路径，保证同一构建内可比。
        const auto autoOutcome = runAuto ? RunOnce(window, "auto", {}, {}, {}) : RunOutcome{};
        if (runAuto) { ++measuredIterations; emitter.Line(FormatLine("auto", iteration, autoOutcome)); }
        if (runAuto && !isMeasuredSuccess(autoOutcome)) ++benchFailures;
        const auto estimate = autoOutcome.state["isoEstimate"].toObject();
        if (iso.isEmpty() && estimate.contains("iso")) {
            iso = QString::number(estimate["iso"].toDouble(), 'g', 17);
            low = QString::number(estimate["background"].toDouble(), 'g', 17);
            high = QString::number(estimate["material"].toDouble(), 'g', 17);
        }
        if (runIso) {
            const auto isoOutcome = RunOnce(window, "iso", iso, {}, {});
            ++measuredIterations; emitter.Line(FormatLine("iso", iteration, isoOutcome));
            if (!isMeasuredSuccess(isoOutcome)) ++benchFailures;
        }
        if (runRange) {
            const auto rangeOutcome = RunOnce(window, "range", iso, low, high);
            ++measuredIterations; emitter.Line(FormatLine("range", iteration, rangeOutcome));
            if (!isMeasuredSuccess(rangeOutcome)) ++benchFailures;
        }
    }
    if (measuredIterations == 0) {
        emitter.Line(QStringLiteral("SURFACE_BENCH_FAILED reason=no_measured_mode modes=%1").arg(modes));
        ++benchFailures;
    }
    const auto cancelResult = RunCancel(emitter, window);
    if (cancelResult != CancelBenchResult::Pass) ++benchFailures;
    emitter.Line(QStringLiteral("SURFACE_BENCH_FAILURES n=%1").arg(benchFailures));
    emitter.Line(QStringLiteral("SURFACE_BENCH_DONE"));
    return benchFailures == 0;
}

BenchOutcome RunSurfaceExport(TestWindow& window, const QString& outputDir)
{
    // 测试用途：跑一次全局自动表面测定，再按 ExportComparison / ExportNominalMeshFixture
    // 既有动作导出逐点 CSV 与全网格 PLY，作为逐位比对的证据；不改变产品行为。
    // 任一环节失败都返回 Failed（调用方据此给非零退出码），不打印“完成”冒充成功；
    // 只有完成回调真实返回 Cancelled 才返回 Cancelled，交调用方按关闭归属处理。
    QDir().mkpath(outputDir);
    if (auto* mode = window.findChild<QAbstractButton*>("mode-Surface")) mode->click();
    if (!WaitForPage(window, 8000)) {
        std::cout << "SURFACE_EXPORT failed: surface page not active\n";
        return BenchOutcome::Failed;
    }
    for (int settle = 0; settle < 10; ++settle) {
        if (auto* panel = window.GetModule("Surface")) panel->Observe();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(100);
    }
    const auto outcome = RunOnce(window, "auto", {}, {}, {});
    const auto points = GetRefText(outcome.state, "points");
    const bool runOk = outcome.status == QStringLiteral("Succeeded") && !points.isEmpty() && points != QStringLiteral("0");
    std::cout << "SURFACE_EXPORT run status=" << outcome.status.toStdString()
              << " businessMs=" << outcome.businessMs
              << " displayMs=" << outcome.displayMs
              << " points=" << points.toStdString()
              << " objects=" << outcome.state["objectCount"].toVariant().toString().toStdString()
              << " usable=" << (runOk ? 1 : 0) << static_cast<char>(10);
    if (!runOk) {
        std::cout << "SURFACE_EXPORT failed: current surface determination is not usable"
                  << " status=" << outcome.status.toStdString() << static_cast<char>(10);
        // 关闭请求取消测定：按关闭归属取消收口，不当作业务失败。
        if (outcome.status == QStringLiteral("Cancelled") && window.IsShutdownRequested())
            return BenchOutcome::Cancelled;
        return BenchOutcome::Failed;
    }
    auto* panel = window.GetModule("Surface");
    if (!panel) {
        std::cout << "SURFACE_EXPORT failed: surface module missing\n";
        return BenchOutcome::Failed;
    }
    // 完成状态由 shared_ptr 持有：动作超时后迟到的回调只会写这块所有权内存，不会触碰已离栈局部变量。
    struct Completion final { bool settled = false; QString status; QJsonObject result; };
    const auto exportOne = [&](const QString& action, const QString& fileName, const QString& label,
                               QJsonObject overrides) {
        auto params = panel->GetActionParameters(action);
        for (auto it = overrides.begin(); it != overrides.end(); ++it) params[it.key()] = it.value();
        const auto path = QDir(outputDir).filePath(fileName);
        params["outputPath"] = path;
        const auto completion = std::make_shared<Completion>();
        try {
            panel->SendAction(action, params, [completion](const QString& value, const QJsonObject& payload) {
                completion->settled = true;
                completion->status = value;
                completion->result = payload;
            });
        } catch (const std::exception& error) {
            std::cout << "SURFACE_EXPORT " << label.toStdString() << " failed action="
                      << action.toStdString() << " error=" << error.what() << static_cast<char>(10);
            return BenchOutcome::Failed;
        }
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < 300000 && !completion->settled) {
            // 关闭控制器已收口（成功或超时）而导出回调未落地：按关闭归属取消收口，
            // 不无限等待，也不伪填 Exported；最终退出码由关闭控制器终态决定。
            if (window.IsShutdownRequested() && window.IsShutdownSettled()) {
                std::cout << "SURFACE_EXPORT " << label.toStdString()
                          << " cancelled by close (callback unsettled)" << static_cast<char>(10);
                return BenchOutcome::Cancelled;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(2);
        }
        const QFileInfo file(path);
        const bool fileOk = file.exists() && file.size() > 0;
        const bool ok = completion->settled && completion->status == QStringLiteral("Exported") && fileOk;
        const bool cancelled = completion->settled && completion->status == QStringLiteral("Cancelled");
        std::cout << "SURFACE_EXPORT " << label.toStdString()
                  << " action=" << action.toStdString()
                  << " status=" << completion->status.toStdString()
                  << " settled=" << (completion->settled ? 1 : 0)
                  << " cancelled=" << (cancelled ? 1 : 0)
                  << " exists=" << (file.exists() ? 1 : 0)
                  << " bytes=" << file.size()
                  << " path=" << path.toStdString()
                  << " result=" << QJsonDocument(completion->result).toJson(QJsonDocument::Compact).toStdString()
                  << static_cast<char>(10);
        if (ok) return BenchOutcome::Succeeded;
        return cancelled ? BenchOutcome::Cancelled : BenchOutcome::Failed;
    };
    const auto csvOutcome = exportOne(QStringLiteral("ExportComparison"), QStringLiteral("surface-export.csv"),
                                      QStringLiteral("csv"), {});
    const auto plyOutcome = exportOne(QStringLiteral("ExportNominalMeshFixture"), QStringLiteral("surface-fixture.ply"),
                                      QStringLiteral("ply"), QJsonObject{{"selectionOnly", false}});
    if (csvOutcome != BenchOutcome::Succeeded || plyOutcome != BenchOutcome::Succeeded) {
        // 任一导出被真实取消即归为关闭归属取消；其余不完整一律 Failed。
        const bool cancelled = csvOutcome == BenchOutcome::Cancelled
            || plyOutcome == BenchOutcome::Cancelled;
        std::cout << "SURFACE_EXPORT failed: export incomplete csv="
                  << static_cast<int>(csvOutcome) << " ply=" << static_cast<int>(plyOutcome)
                  << " cancelled=" << (cancelled ? 1 : 0) << static_cast<char>(10);
        return cancelled ? BenchOutcome::Cancelled : BenchOutcome::Failed;
    }
    std::cout << "SURFACE_EXPORT_DONE" << static_cast<char>(10);
    return BenchOutcome::Succeeded;
}

BenchOutcome RunSurfaceExportHash(TestWindow& window, const QString& outputDir)
{
    // 方案 B：与文件导出相同的列/顺序/17 位精度，但流式哈希、不落大文件。
    QDir().mkpath(outputDir);
    if (auto* mode = window.findChild<QAbstractButton*>("mode-Surface")) mode->click();
    if (!WaitForPage(window, 8000)) {
        std::cout << "SURFACE_EXPORT_HASH failed: surface page not active\n";
        return BenchOutcome::Failed;
    }
    for (int settle = 0; settle < 10; ++settle) {
        if (auto* panel = window.GetModule("Surface")) panel->Observe();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(100);
    }
    const auto outcome = RunOnce(window, "auto", {}, {}, {});
    const auto points = GetRefText(outcome.state, "points");
    const bool runOk = outcome.status == QStringLiteral("Succeeded") && !points.isEmpty() && points != QStringLiteral("0");
    std::cout << "SURFACE_EXPORT_HASH run status=" << outcome.status.toStdString()
              << " businessMs=" << outcome.businessMs
              << " displayMs=" << outcome.displayMs
              << " points=" << points.toStdString()
              << " objects=" << outcome.state["objectCount"].toVariant().toString().toStdString()
              << " usable=" << (runOk ? 1 : 0) << '\n';
    if (!runOk) {
        std::cout << "SURFACE_EXPORT_HASH failed: current surface determination is not usable"
                  << " status=" << outcome.status.toStdString() << '\n';
        // 关闭请求取消测定：按关闭归属取消收口，不当作业务失败。
        if (outcome.status == QStringLiteral("Cancelled") && window.IsShutdownRequested())
            return BenchOutcome::Cancelled;
        return BenchOutcome::Failed;
    }
    auto* panel = window.GetModule("Surface");
    if (!panel) {
        std::cout << "SURFACE_EXPORT_HASH failed: surface module missing\n";
        return BenchOutcome::Failed;
    }
    struct Completion final { bool settled = false; QString status; QJsonObject result; };
    auto params = panel->GetActionParameters("ExportComparisonDigest");
    const auto path = QDir(outputDir).filePath("surface-digest.txt");
    params["outputPath"] = path;
    const auto completion = std::make_shared<Completion>();
    try {
        panel->SendAction("ExportComparisonDigest", params, [completion](const QString& value, const QJsonObject& payload) {
            completion->settled = true;
            completion->status = value;
            completion->result = payload;
        });
    } catch (const std::exception& error) {
        std::cout << "SURFACE_EXPORT_HASH failed action=ExportComparisonDigest error=" << error.what() << '\n';
        return BenchOutcome::Failed;
    }
    QElapsedTimer clock;
    clock.start();
    qint64 nextReport = 30000;
    while (clock.elapsed() < 1800000 && !completion->settled) {
        // 关闭控制器已收口而摘要回调未落地：按关闭归属取消收口，不拖到 30 分钟。
        if (window.IsShutdownRequested() && window.IsShutdownSettled()) {
            std::cout << "SURFACE_EXPORT_HASH cancelled by close (callback unsettled)" << '\n';
            return BenchOutcome::Cancelled;
        }
        // I08 post 归因：导出收尾的 owner 泵若被单个事件长时间占用，打印其耗时；默认不开。
        const qint64 pumpStart = clock.elapsed();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        const qint64 pumpMs = clock.elapsed() - pumpStart;
        if (pumpMs > 100 && qEnvironmentVariableIsSet("MVVCVTK_I08_POST_TRACE"))
            std::cout << "I08_POST_CHAIN_PUMP ms=" << pumpMs << " elapsedMs=" << clock.elapsed() << '\n';
        QThread::msleep(2);
        if (clock.elapsed() >= nextReport) {
            std::cout << "SURFACE_EXPORT_HASH_PROGRESS elapsedMs=" << clock.elapsed() << '\n';
            nextReport += 30000;
        }
    }
    const QFileInfo file(path);
    const bool ok = completion->settled && completion->status == QStringLiteral("Exported") && file.exists() && file.size() > 0;
    const bool cancelled = completion->settled && completion->status == QStringLiteral("Cancelled");
    std::cout << "SURFACE_EXPORT_HASH status=" << completion->status.toStdString()
              << " settled=" << (completion->settled ? 1 : 0)
              << " cancelled=" << (cancelled ? 1 : 0)
              << " bytes=" << file.size()
              << " path=" << path.toStdString()
              << " result=" << QJsonDocument(completion->result).toJson(QJsonDocument::Compact).toStdString()
              << '\n';
    if (!ok) {
        std::cout << "SURFACE_EXPORT_HASH failed: digest not produced"
                  << " cancelled=" << (cancelled ? 1 : 0) << '\n';
        return cancelled ? BenchOutcome::Cancelled : BenchOutcome::Failed;
    }
    QFile digest(path);
    if (digest.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const auto body = QString::fromUtf8(digest.readAll()).trimmed();
        std::cout << "SURFACE_EXPORT_HASH_DIGEST " << body.toStdString() << '\n';
    }
    std::cout << "SURFACE_EXPORT_HASH_DONE" << '\n';
    return BenchOutcome::Succeeded;
}

bool RunSurfaceOrderHash(TestWindow& window, const QString& outputDir)
{
    QDir().mkpath(outputDir);
    if (auto* mode = window.findChild<QAbstractButton*>("mode-Surface")) mode->click();
    if (!WaitForPage(window, 8000)) {
        std::cout << "SURFACE_ORDER_HASH failed: surface page not active\n";
        return false;
    }
    for (int settle = 0; settle < 10; ++settle) {
        if (auto* panel = window.GetModule("Surface")) panel->Observe();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(100);
    }
    const auto outcome = RunOnce(window, "auto", {}, {}, {});
    const auto points = GetRefText(outcome.state, "points");
    const bool runOk = outcome.status == QStringLiteral("Succeeded") && !points.isEmpty() && points != QStringLiteral("0");
    std::cout << "SURFACE_ORDER_HASH run status=" << outcome.status.toStdString()
              << " businessMs=" << outcome.businessMs << " points=" << points.toStdString() << '\n';
    if (!runOk) {
        std::cout << "SURFACE_ORDER_HASH failed: current surface determination is not usable\n";
        return false;
    }
    auto* panel = window.GetModule("Surface");
    if (!panel) {
        std::cout << "SURFACE_ORDER_HASH failed: surface module missing\n";
        return false;
    }
    struct Completion final { bool settled = false; QString status; QJsonObject result; };
    auto params = panel->GetActionParameters("ExportOrderDigest");
    const auto path = QDir(outputDir).filePath("surface-order-digest.txt");
    params["outputPath"] = path;
    const auto completion = std::make_shared<Completion>();
    try {
        panel->SendAction("ExportOrderDigest", params, [completion](const QString& value, const QJsonObject& payload) {
            completion->settled = true;
            completion->status = value;
            completion->result = payload;
        });
    } catch (const std::exception& error) {
        std::cout << "SURFACE_ORDER_HASH failed action=ExportOrderDigest error=" << error.what() << '\n';
        return false;
    }
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < 1800000 && !completion->settled) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(2);
    }
    const QFileInfo file(path);
    const bool ok = completion->settled && completion->status == QStringLiteral("Exported") && file.exists() && file.size() > 0;
    std::cout << "SURFACE_ORDER_HASH status=" << completion->status.toStdString()
              << " settled=" << (completion->settled ? 1 : 0)
              << " result=" << QJsonDocument(completion->result).toJson(QJsonDocument::Compact).toStdString() << '\n';
    if (!ok) {
        std::cout << "SURFACE_ORDER_HASH failed: digest not produced\n";
        return false;
    }
    QFile digest(path);
    if (digest.open(QIODevice::ReadOnly | QIODevice::Text)) {
        std::cout << "SURFACE_ORDER_HASH_DIGEST " << QString::fromUtf8(digest.readAll()).trimmed().toStdString() << '\n';
    }
    std::cout << "SURFACE_ORDER_HASH_DONE" << '\n';
    return true;
}

bool RunSurfaceInteractBench(TestWindow& window, const QString& outputDir, int moves)
{
    QDir().mkpath(outputDir);
    const bool benchOk = RunSurfaceBench(window, outputDir, 1, QStringLiteral("auto"));
    RunCameraBench(window, QDir(outputDir).filePath("camera"), moves);
    std::cout << "SURFACE_INTERACT_DONE" << '\n';
    return benchOk;
}

bool RunBenchBusyNegative(TestWindow& window, const QString& outputDir, std::uint64_t recordBoundary)
{
    QDir().mkpath(outputDir);
    QFile log(QDir(outputDir).filePath("surface-bench-busy-negative.log"));
    log.open(QIODevice::WriteOnly | QIODevice::Truncate);
    QTextStream stream(&log);
    const auto line = [&stream](const QString& text) {
        stream << text << '\n';
        stream.flush();
        std::cout << text.toStdString() << '\n';
    };
    auto* part = window.GetModule("Part");
    if (!part) {
        line(QStringLiteral("SURFACE_BENCH_BUSY_NEGATIVE result=uncovered reason=part_module_unavailable"));
        return false;
    }
    // setup：先等本次 Load/Activate 成对真实收口且 workflow 空闲，再发 Part Start；
    // 这段不使用 1ms 预算，也不改正式测定判据；失败按细因 uncovered 收口。
    QString setupReason, setupDetail;
    if (!WaitForBusyNegativeSetup(window, recordBoundary, setupReason, setupDetail)) {
        line(QString("SURFACE_BENCH_BUSY_NEGATIVE result=uncovered reason=%1 %2")
            .arg(setupReason, setupDetail));
        (void)window.StopSession();
        return false;
    }
    line(QString("SURFACE_BENCH_BUSY_NEGATIVE setup %1").arg(setupDetail));
    QJsonObject params;
    try {
        params = part->GetActionParameters("Start");
        params["minPartVoxels"] = "1";
    } catch (const std::exception& error) {
        line(QString("SURFACE_BENCH_BUSY_NEGATIVE result=uncovered reason=start_params_unavailable detail=%1")
            .arg(QString::fromUtf8(error.what())));
        return false;
    }
    // 真实 Part Start：走既有动作、接纳与 workflow busy 路径；本函数只观察，不伪造 busy。
    std::uint64_t actionId = 0;
    try {
        actionId = part->SendAction("Start", params);
    } catch (const std::exception& error) {
        line(QString("SURFACE_BENCH_BUSY_NEGATIVE result=uncovered reason=start_send_failed detail=%1")
            .arg(QString::fromUtf8(error.what())));
        (void)window.StopSession();
        return false;
    }
    QElapsedTimer admissionClock;
    admissionClock.start();
    bool isAccepted = false;
    bool isTerminal = false;
    std::uint64_t busy = 0;
    QString status;
    while (admissionClock.elapsed() < 15000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
        const auto record = part->GetRecord(actionId);
        isAccepted = record["admission"].toObject().value("isAccepted").toBool();
        isTerminal = record["isTerminal"].toBool();
        status = record["status"].toString();
        busy = window.GetWorkflow().GetBusyOperation();
        // workflow 的 busy 就是发起该动作的记录号；确认 busy 确实属于本次 Part Start。
        if (isAccepted && busy == actionId) break;
        if (isTerminal) break;
    }
    if (!isAccepted || busy != actionId) {
        // 预操作不可达/已完成：本次未构造出可控 busy，明确 uncovered，不能当通过。
        line(QString("SURFACE_BENCH_BUSY_NEGATIVE result=uncovered reason=part_start_not_busy action=%1 accepted=%2 terminal=%3 status=%4 busy=%5")
            .arg(actionId).arg(isAccepted ? 1 : 0).arg(isTerminal ? 1 : 0).arg(status).arg(busy));
        try { part->SendAction("Stop", {}); } catch (const std::exception&) {}
        (void)window.StopSession();
        return false;
    }
    line(QString("SURFACE_BENCH_BUSY_NEGATIVE preaction action=%1 accepted=1 busy=%2")
        .arg(actionId).arg(busy));
    // 只在显式负例内临时收紧既有等待预算，让真实 busy 触发 WaitForWorkflowIdle 超时分支；
    // 不修改产品/正常 bench 的默认 120s，也不改失败判定。
    const auto previousIdleWait = qgetenv("MVVCVTK_BENCH_IDLE_WAIT_MS");
    qputenv("MVVCVTK_BENCH_IDLE_WAIT_MS", "1");
    const bool benchOk = RunSurfaceBench(window, outputDir, 1, QStringLiteral("auto"), true);
    if (previousIdleWait.isEmpty()) qunsetenv("MVVCVTK_BENCH_IDLE_WAIT_MS");
    else qputenv("MVVCVTK_BENCH_IDLE_WAIT_MS", previousIdleWait);
    QFile benchLog(QDir(outputDir).filePath("surface-bench.log"));
    QString benchText;
    if (benchLog.open(QIODevice::ReadOnly | QIODevice::Text)) benchText = QString::fromUtf8(benchLog.readAll());
    const bool waitTimedOut = benchText.contains(QStringLiteral("SURFACE_BENCH_WAIT status=timeout"))
        && benchText.contains(QStringLiteral("busyModule=Part"))
        && benchText.contains(QStringLiteral("busyAction=Start"));
    const bool benchFailed = benchText.contains(QStringLiteral("SURFACE_BENCH_FAILURES n="))
        && !benchText.contains(QStringLiteral("SURFACE_BENCH_FAILURES n=0"));
    // 清理自己发起的真实 Part 任务并正常收尾会话；不把 busy 清零伪装成覆盖。
    try { part->SendAction("Stop", {}); } catch (const std::exception&) {}
    QElapsedTimer cleanupClock;
    cleanupClock.start();
    while (window.GetWorkflow().GetBusyOperation() != 0 && cleanupClock.elapsed() < 30000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(20);
    }
    const auto busyAfter = window.GetWorkflow().GetBusyOperation();
    const bool stopped = window.StopSession();
    const bool covered = waitTimedOut && benchFailed && busyAfter == 0 && stopped;
    line(QString("SURFACE_BENCH_BUSY_NEGATIVE result=%1 waitTimeout=%2 benchFailed=%3 busyAfter=%4 stopSession=%5 benchOk=%6")
        .arg(covered ? QStringLiteral("covered") : QStringLiteral("uncovered"))
        .arg(waitTimedOut ? 1 : 0).arg(benchFailed ? 1 : 0).arg(busyAfter)
        .arg(stopped ? 1 : 0).arg(benchOk ? 1 : 0));
    return covered;
}
}
