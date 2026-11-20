#pragma once

#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkOutputWindow.h>
#include <vtkSmartPointer.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string_view>

#ifdef _MSC_VER
#include <cstdlib>
#include <crtdbg.h>
#endif

namespace TestSupport {

#if defined(_MSC_VER) && defined(_DEBUG)
inline int __cdecl ReportDebugAssertion(int type, char* message, int*)
{
    if (type != _CRT_ASSERT) return 0;
    std::fprintf(stderr, "VTK_TEST_ASSERT %s\n", message ? message : "");
    std::fflush(stderr);
    std::abort();
}
#endif

class VtkDiagnosticWindow final : public vtkOutputWindow {
public:
    static VtkDiagnosticWindow* New()
    {
        auto* window = new VtkDiagnosticWindow;
        window->InitializeObjectBase();
        return window;
    }
    vtkTypeMacro(VtkDiagnosticWindow, vtkOutputWindow);

    void DisplayErrorText(const char* message) override
    {
        Record("error", message, m_errors, m_errorSamples);
    }

    void DisplayWarningText(const char* message) override
    {
        Record("warning", message, m_warnings, m_warningSamples);
    }

    void DisplayGenericWarningText(const char* message) override
    {
        DisplayWarningText(message);
    }

    void DisplayText(const char* message) override
    {
        if (!message) return;
        std::lock_guard<std::mutex> lock(m_mutex);
        std::fputs(message, stderr);
        std::fflush(stderr);
    }

    unsigned GetErrorCount() const { return m_errors.load(); }
    unsigned GetWarningCount() const { return m_warnings.load(); }

private:
    using Samples = std::array<std::array<char, 512>, 8>;

    void Record(const char* level, const char* message,
        std::atomic<unsigned>& count, Samples& samples)
    {
        if (!message) message = "";
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto index = count.fetch_add(1);
        if (index < samples.size()) {
            std::snprintf(samples[index].data(), samples[index].size(), "%s", message);
        }
        std::fprintf(stderr, "VTK_OUTPUT level=%s %s\n", level, message);
        std::fflush(stderr);
    }

    std::mutex m_mutex;
    std::atomic<unsigned> m_errors{0};
    std::atomic<unsigned> m_warnings{0};
    Samples m_errorSamples{};
    Samples m_warningSamples{};
};

// Deliberate failure tests still require the exact VTK error on its source.
// Unrelated events are sent to the same failure gate as normal test runs.
class ExpectedVtkError final {
    static std::string_view GetPayload(std::string_view message)
    {
        constexpr std::string_view header = "ERROR: In ";
        constexpr std::string_view lineMarker = ", line ";
        const auto newline = message.find('\n');
        if (message.substr(0, header.size()) != header || newline == message.npos
            || message.size() - newline < 3 || message.substr(message.size() - 2) != "\n\n") return message;

        const auto location = message.substr(header.size(), newline - header.size());
        const auto line = location.rfind(lineMarker);
        if (line == location.npos) return message;
        const auto digits = location.substr(line + lineMarker.size());
        if (digits.empty() || !std::all_of(digits.begin(), digits.end(),
                [](char value) { return value >= '0' && value <= '9'; })) return message;

        const auto body = message.substr(newline + 1, message.size() - newline - 3);
        const auto object = body.find(" (");
        const auto separator = body.find("): ");
        if (object == body.npos || separator == body.npos || object + 2 >= separator
            || separator >= body.find('\n')) return body;
        const auto address = body.substr(object + 2, separator - object - 2);
        const auto hex = address.substr(address.substr(0, 2) == "0x" ? 2 : 0);
        if (hex.empty() || !std::all_of(hex.begin(), hex.end(), [](char value) {
                return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f')
                    || (value >= 'A' && value <= 'F');
            })) return body;
        return body.substr(separator + 3);
    }

public:
    ExpectedVtkError(vtkObject* source, std::string_view expected)
        : m_source(source), m_expected(expected)
    {
        if (!source) return;
        auto observer = vtkSmartPointer<vtkCallbackCommand>::New();
        observer->SetClientData(this);
        observer->SetCallback([](vtkObject*, unsigned long, void* data, void* callData) {
            auto& self = *static_cast<ExpectedVtkError*>(data);
            const auto* message = static_cast<const char*>(callData);
            if (message && GetPayload(message) == self.m_expected) {
                ++self.m_count;
                std::fprintf(stderr, "VTK_EXPECTED_ERROR %s", message);
            } else {
                vtkOutputWindow::GetInstance()->DisplayErrorText(message);
            }
        });
        m_tag = source->AddObserver(vtkCommand::ErrorEvent, observer);
    }

    ~ExpectedVtkError()
    {
        if (m_source) m_source->RemoveObserver(m_tag);
    }
    ExpectedVtkError(const ExpectedVtkError&) = delete;
    ExpectedVtkError& operator=(const ExpectedVtkError&) = delete;

    unsigned GetCount() const { return m_count; }

private:
    vtkSmartPointer<vtkObject> m_source;
    std::string_view m_expected;
    unsigned long m_tag = 0;
    unsigned m_count = 0;
};

// Run the entry point inside the capture lifetime, including destruction of
// application windows, render contexts and worker owners on every return path.
template <typename EntryPoint>
int RunWithVtkDiagnostics(EntryPoint run)
{
    const vtkSmartPointer<vtkOutputWindow> previous = vtkOutputWindow::GetInstance();
    auto capture = vtkSmartPointer<VtkDiagnosticWindow>::New();
    vtkOutputWindow::SetInstance(capture);
    struct RestoreWindow {
        vtkOutputWindow* previous;
        ~RestoreWindow() { vtkOutputWindow::SetInstance(previous); }
    } restore{previous};

#ifdef _MSC_VER
    // Standard assertions keep their fatal exit and report to stderr.
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _CALL_REPORTFAULT);
#endif
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtSetReportHook2(_CRT_RPTHOOK_INSTALL, ReportDebugAssertion);
    struct RestoreAssertionReport {
        ~RestoreAssertionReport()
        {
            _CrtSetReportHook2(_CRT_RPTHOOK_REMOVE, ReportDebugAssertion);
        }
    } restoreAssertionReport;
#endif
    const int result = run();
    const auto errors = capture->GetErrorCount();
    const auto warnings = capture->GetWarningCount();
    std::fprintf(stderr, "VTK_ERROR_COUNT=%u VTK_WARNING_COUNT=%u\n", errors, warnings);
    return result == 0 && (errors != 0 || warnings != 0) ? 1 : result;
}

} // namespace TestSupport
