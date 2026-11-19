#include "WorkbenchPresentation.h"

#ifdef Q_OS_WIN
#include <QElapsedTimer>
#include <QEvent>
#include <QImage>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLWidget>
#include <QPointer>
#include <QTimer>
#include <QToolBar>
#include <QWindow>
#include <qt_windows.h>
#include <array>

namespace Manual {
namespace {

class FrontBufferReader final {
public:
    explicit FrontBufferReader(QOpenGLExtraFunctions& gl) : m_gl(gl)
    {
        m_gl.glGetIntegerv(GL_READ_BUFFER, &m_readBuffer);
        m_gl.glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &m_packBuffer);
        for (auto& entry : m_pack) {
            m_gl.glGetIntegerv(entry.name, &entry.previous);
            m_gl.glPixelStorei(entry.name, entry.required);
        }
        m_gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        m_gl.glReadBuffer(GL_FRONT);
    }

    ~FrontBufferReader()
    {
        m_gl.glReadBuffer(m_readBuffer);
        m_gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(m_packBuffer));
        for (const auto& entry : m_pack)
            m_gl.glPixelStorei(entry.name, entry.previous);
    }

    FrontBufferReader(const FrontBufferReader&) = delete;
    FrontBufferReader& operator=(const FrontBufferReader&) = delete;

    void Read(int x, int y, int width, int height, unsigned char* pixels)
    {
        m_gl.glReadPixels(x, y, width, height, GL_BGRA, GL_UNSIGNED_BYTE, pixels);
    }

private:
    struct PackParameter { GLenum name; GLint required, previous = 0; };
    QOpenGLExtraFunctions& m_gl;
    GLint m_readBuffer = 0;
    GLint m_packBuffer = 0;
    std::array<PackParameter, 4> m_pack{{
        {GL_PACK_ALIGNMENT, 4}, {GL_PACK_ROW_LENGTH, 0},
        {GL_PACK_SKIP_ROWS, 0}, {GL_PACK_SKIP_PIXELS, 0}
    }};
};

enum class DesktopSample { Inconclusive, Visible, White };

class WorkbenchPresenter final : public QObject {
public:
    WorkbenchPresenter(QWidget& window, const QList<QOpenGLWidget*>& views)
        : QObject(&window), m_window(window), m_toolbar(window.findChild<QToolBar*>("mainToolbar"))
    {
        m_window.installEventFilter(this);
        m_probe.setInterval(150);
        connect(&m_probe, &QTimer::timeout, this, [this] {
            if (--m_checksLeft <= 0 || !m_window.isActiveWindow()) m_probe.stop();
            else m_window.update();
        });
        for (auto* view : views) {
            connect(view, &QOpenGLWidget::aboutToCompose, this, [this] { m_frameHandled = false; });
            connect(view, &QOpenGLWidget::frameSwapped, this, [this] { Present(); });
        }
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (!m_useGdi && (event->type() == QEvent::Show || event->type() == QEvent::WindowActivate)) {
            m_nativeVisible = false;
            m_sawWhite = false;
            m_lastDesktopSample.invalidate();
            m_checksLeft = 12;
            m_probe.start();
        }
        return QObject::eventFilter(watched, event);
    }

private:
    DesktopSample SampleDesktop(HWND hwnd, QSize clientSize, FrontBufferReader& front)
    {
        if (!m_toolbar || !m_toolbar->isVisible() || GetForegroundWindow() != hwnd)
            return DesktopSample::Inconclusive;

        auto dc = GetDC(nullptr);
        if (!dc) return DesktopSample::Inconclusive;
        int samples = 0;
        int visible = 0;
        int white = 0;
        const auto ratio = m_window.devicePixelRatioF();
        for (const int quarter : {1, 2, 3}) {
            const auto logical = m_toolbar->mapTo(&m_window,
                QPoint(m_toolbar->width() * quarter / 4, m_toolbar->height() / 2));
            POINT pixel{qRound(logical.x() * ratio), qRound(logical.y() * ratio)};
            if (!QRect(QPoint(), clientSize).contains(pixel.x, pixel.y)) continue;
            POINT screen = pixel;
            if (!ClientToScreen(hwnd, &screen) || GetAncestor(WindowFromPoint(screen), GA_ROOT) != hwnd)
                continue;
            const auto rgb = GetPixel(dc, screen.x, screen.y);
            if (rgb == CLR_INVALID) continue;

            std::array<unsigned char, 4> expected{};
            front.Read(pixel.x, clientSize.height() - 1 - pixel.y, 1, 1, expected.data());
            // Require dark content in the already-composed frame. A white
            // desktop sample alone can be normal during the first repaint.
            if (expected[0] > 200 || expected[1] > 200 || expected[2] > 200) continue;
            ++samples;
            if (GetRValue(rgb) >= 246 && GetGValue(rgb) >= 246 && GetBValue(rgb) >= 246) ++white;
            else if (++visible >= 2) break;
        }
        ReleaseDC(nullptr, dc);
        if (visible >= 2) return DesktopSample::Visible;
        if (samples >= 2 && white == samples) return DesktopSample::White;
        return DesktopSample::Inconclusive;
    }

    void Present()
    {
        if (m_frameHandled || m_nativeVisible || !m_window.isVisible() || m_window.isMinimized()) return;
        // Front-buffer reads can wait for outstanding drawing. Use the same
        // cadence as the startup probe even when a gesture composes faster.
        if (!m_useGdi && m_lastDesktopSample.isValid()
            && m_lastDesktopSample.elapsed() < m_probe.interval()) return;
        auto* context = QOpenGLContext::currentContext();
        if (!context || context->isOpenGLES() || context->surface() != m_window.windowHandle()) return;
        const auto hwnd = reinterpret_cast<HWND>(m_window.winId());
        if (!m_useGdi && GetForegroundWindow() != hwnd) return;
        m_frameHandled = true;

        RECT client{};
        if (!GetClientRect(hwnd, &client)) return;
        const QSize size(client.right, client.bottom);
        if (size.isEmpty()) return;
        auto& gl = *context->extraFunctions();
        GLint readFramebuffer = -1;
        gl.glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFramebuffer);
        if (readFramebuffer != 0) return;
        FrontBufferReader front(gl);

        if (!m_useGdi) {
            m_lastDesktopSample.start();
            switch (SampleDesktop(hwnd, size, front)) {
            case DesktopSample::Visible:
                m_nativeVisible = true;
                m_probe.stop();
                return;
            case DesktopSample::Inconclusive:
                m_sawWhite = false;
                return;
            case DesktopSample::White:
                if (!m_sawWhite) {
                    m_sawWhite = true;
                    return;
                }
                m_useGdi = true;
                m_probe.stop();
                break;
            }
        }

        // Some Windows display paths leave the desktop redirection surface
        // white even though Qt's WGL front buffer contains the composed frame.
        // Keep hardware rendering and submit that frame to the client DC.
        if (m_pixels.size() != size) m_pixels = QImage(size, QImage::Format_RGB32);
        if (m_pixels.isNull()) return;
        front.Read(0, 0, size.width(), size.height(), m_pixels.bits());
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = size.width();
        info.bmiHeader.biHeight = size.height();
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        if (auto dc = GetDC(hwnd)) {
            SetDIBitsToDevice(dc, 0, 0, size.width(), size.height(), 0, 0, 0,
                size.height(), m_pixels.constBits(), &info, DIB_RGB_COLORS);
            GdiFlush();
            ReleaseDC(hwnd, dc);
        }
    }

    QWidget& m_window;
    QPointer<QToolBar> m_toolbar;
    QTimer m_probe;
    QElapsedTimer m_lastDesktopSample;
    QImage m_pixels;
    int m_checksLeft = 0;
    bool m_frameHandled = false;
    bool m_nativeVisible = false;
    bool m_sawWhite = false;
    bool m_useGdi = false;
};

} // namespace

void InstallWorkbenchPresentation(QWidget& window, const QList<QOpenGLWidget*>& views)
{
    new WorkbenchPresenter(window, views);
}

} // namespace Manual
#else
namespace Manual {
void InstallWorkbenchPresentation(QWidget&, const QList<QOpenGLWidget*>&) {}
}
#endif
