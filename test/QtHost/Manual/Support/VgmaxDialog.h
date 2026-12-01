// 测试用途：Stage-15.3 统一 VGMAX 暗色弹窗基座；非模态、token 派生、灰度审计兼容。
#pragma once
#include <QColor>
#include <QDialog>
#include <QString>

class QHBoxLayout;
class QLabel;
class QPushButton;
class QScrollArea;
class QVBoxLayout;
class QWidget;

namespace Manual {
class TestWindow;
class VgmaxDialog : public QDialog {
public:
    enum class FrameStyle { NativeDark, FramelessTool };
    struct Options {
        FrameStyle frame = FrameStyle::NativeDark;
        bool scrollBody = true;
        bool resizable = true;
        int minimumWidth = 460;
        int minimumHeight = 320;
    };
    explicit VgmaxDialog(const QString& title, QWidget* parent = nullptr, Options options = {});
    ~VgmaxDialog() override;
    // 可滚动正文容器；AddCard 的卡片加入这里。
    QVBoxLayout* Body();
    // 页脚按钮栏（右对齐）；AddFooterButton 自动追加。
    QHBoxLayout* Footer();
    QPushButton* AddFooterButton(const QString& text, bool primary,
        const QString& objectName = {});
    QLabel* AddSectionTitle(const QString& text);
    QWidget* AddCard(const QString& objectName = {});
    void SetStatus(const QString& text, bool error = false);
    QString GetStatusForTest() const;
    FrameStyle GetFrameStyle() const { return m_options.frame; }
    static QString DialogStyleSheet();
    // 与 WorkbenchStyle 同一审计口径：uiAuditGrayscale 为真时按 qGray 派生。
    static QColor AuditColor(const QColor& color);
    // Windows 深色标题栏只读校验：不可用/非 Windows/无原生句柄返回 false。
    static bool IsDarkTitleBarEnabled(QWidget* window);
protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void changeEvent(QEvent* event) override;
private:
    void RegisterOverlay(bool shown);
    TestWindow* FindTestWindow() const;
    Options m_options;
    QVBoxLayout* m_root = nullptr;
    QScrollArea* m_scroll = nullptr;
    QVBoxLayout* m_bodyLayout = nullptr;
    QWidget* m_footerWidget = nullptr;
    QHBoxLayout* m_footer = nullptr;
    QLabel* m_status = nullptr;
    QPushButton* m_primary = nullptr;
    bool m_overlayRegistered = false;
    bool m_positioned = false;
    bool m_toolAutoCloseArmed = false;
};
}
