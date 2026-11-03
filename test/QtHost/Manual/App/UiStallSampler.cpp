// 测试用途：UI 心跳超时后挂起 UI 线程，用 StackWalk64 抓取当前调用栈。
#include "UiStallSampler.h"

#include <QTimer>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <string>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>
#endif

namespace Manual {
namespace {
std::uint64_t NowUs()
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}
}

class UiStallSampler::Impl final {
public:
    explicit Impl(int thresholdMs) : thresholdMs(thresholdMs) {}
    ~Impl() { Stop(); }

    void Start(unsigned long uiThreadId)
    {
#if defined(_WIN32)
        if (m_thread.joinable()) return;
        m_uiThreadId = static_cast<DWORD>(uiThreadId);
        m_stop.store(false);
        m_lastTickUs.store(NowUs());
        m_thread = std::thread([this] { Run(); });
#else
        (void)uiThreadId;
#endif
    }

    void Stop()
    {
#if defined(_WIN32)
        m_stop.store(true);
        if (m_thread.joinable()) m_thread.join();
#endif
    }

    void MarkUiTick() { m_lastTickUs.store(NowUs()); }
    void SetPaused(bool value) { m_isPaused.store(value); }

    int thresholdMs = 250;

private:
    void Run()
    {
#if defined(_WIN32)
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS);
        if (!SymInitialize(GetCurrentProcess(), nullptr, TRUE)) {
            std::cerr << "RT_STALL sampler: SymInitialize failed " << GetLastError() << std::endl;
            return;
        }
        HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT
            | THREAD_QUERY_INFORMATION, FALSE, m_uiThreadId);
        if (!thread) {
            std::cerr << "RT_STALL sampler: OpenThread failed " << GetLastError() << std::endl;
            return;
        }
        bool isReported = false;
        while (!m_stop.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            if (m_stop.load()) break;
            if (m_isPaused.load()) {
                m_lastTickUs.store(NowUs());
                isReported = false;
                continue;
            }
            const std::uint64_t last = m_lastTickUs.load();
            const std::uint64_t ageUs = NowUs() - last;
            if (ageUs < static_cast<std::uint64_t>(thresholdMs) * 1000ULL) {
                isReported = false;
                continue;
            }
            if (isReported) continue;
            isReported = true;
            // 只在挂起窗口内取上下文，立刻恢复；符号解析放在恢复之后，
            // 避免被挂起的 UI 线程正持有加载器锁时与 SymFromAddr 互相等待。
            CONTEXT context{};
            context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            bool hasContext = false;
            if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
                hasContext = GetThreadContext(thread, &context) != 0;
                ResumeThread(thread);
            }
            if (hasContext) DumpStack(thread, context, ageUs / 1000.0);
        }
        CloseHandle(thread);
        SymCleanup(GetCurrentProcess());
#endif
    }

#if defined(_WIN32)
    static BOOL CALLBACK ReadProcessMemoryProc(HANDLE process, DWORD64 address,
        PVOID buffer, DWORD size, LPDWORD bytesRead)
    {
        SIZE_T read = 0;
        const BOOL isOk = ReadProcessMemory(process,
            reinterpret_cast<LPCVOID>(address), buffer, size, &read);
        if (bytesRead) *bytesRead = static_cast<DWORD>(read);
        return isOk;
    }

    void DumpStack(HANDLE thread, const CONTEXT& context, double stallMs)
    {
        STACKFRAME64 frame{};
        frame.AddrPC.Offset = context.Rip;
        frame.AddrPC.Mode = AddrModeFlat;
        frame.AddrFrame.Offset = context.Rbp;
        frame.AddrFrame.Mode = AddrModeFlat;
        frame.AddrStack.Offset = context.Rsp;
        frame.AddrStack.Mode = AddrModeFlat;
        const HANDLE process = GetCurrentProcess();
        std::cout << "RT_STALL ms=" << static_cast<long long>(stallMs) << " stack=";
        for (int index = 0; index < 40; ++index) {
            if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame,
                const_cast<CONTEXT*>(&context), ReadProcessMemoryProc,
                SymFunctionTableAccess64, SymGetModuleBase64, nullptr)) {
                break;
            }
            if (frame.AddrPC.Offset == 0) break;
            char buffer[sizeof(SYMBOL_INFO) + 256]{};
            auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
            symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
            symbol->MaxNameLen = 255;
            DWORD64 displacement = 0;
            std::string text = "?";
            if (SymFromAddr(process, frame.AddrPC.Offset, &displacement, symbol)) {
                text = symbol->Name;
                if (displacement != 0) text += "+" + std::to_string(displacement);
                IMAGEHLP_LINE64 line{};
                line.SizeOfStruct = sizeof(IMAGEHLP_LINE64);
                DWORD lineDisplacement = 0;
                if (SymGetLineFromAddr64(process, frame.AddrPC.Offset, &lineDisplacement, &line)) {
                    text += " [";
                    text += line.FileName ? line.FileName : "?";
                    text += ":" + std::to_string(line.LineNumber) + "]";
                }
            }
            std::cout << (index == 0 ? "" : "|") << text;
        }
        std::cout << std::endl;
    }
#endif

    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_isPaused{false};
    std::atomic<std::uint64_t> m_lastTickUs{0};
    DWORD m_uiThreadId = 0;
#if defined(_WIN32)
    std::thread m_thread;
#endif
};

UiStallSampler::UiStallSampler(int thresholdMs) : m_impl(std::make_unique<Impl>(thresholdMs)) {}
UiStallSampler::~UiStallSampler() = default;
void UiStallSampler::MarkUiTick() { m_impl->MarkUiTick(); }
void UiStallSampler::Start(unsigned long uiThreadId) { m_impl->Start(uiThreadId); }
void UiStallSampler::Stop() { m_impl->Stop(); }
void UiStallSampler::SetPaused(bool isPaused) { m_impl->SetPaused(isPaused); }

std::shared_ptr<UiStallSampler> BeginUiStallWatch(QObject* parent, int thresholdMs)
{
    auto sampler = std::make_shared<UiStallSampler>(thresholdMs);
    auto* timer = new QTimer(parent);
    timer->setTimerType(Qt::PreciseTimer);
    QObject::connect(timer, &QTimer::timeout, [weak = std::weak_ptr<UiStallSampler>(sampler)] {
        if (const auto value = weak.lock()) value->MarkUiTick();
    });
    timer->start(20);
#if defined(_WIN32)
    sampler->Start(GetCurrentThreadId());
#endif
    return sampler;
}
}
