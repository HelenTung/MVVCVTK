// 测试用途：Stage-15.3 通用平滑往复进度条；Qt 标准不确定/确定语义 + 8px 暗色工业视觉。
#pragma once
#include <QProgressBar>

class QElapsedTimer;
class QHideEvent;
class QShowEvent;
class QTimer;

namespace Manual {
class VgmaxProgressBar final : public QProgressBar {
public:
    explicit VgmaxProgressBar(QWidget* parent = nullptr);
    ~VgmaxProgressBar() override;
protected:
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
private:
    void SyncAnimationState();
    QTimer* m_animationTimer = nullptr;
    QTimer* m_watchTimer = nullptr;
    QElapsedTimer* m_clock = nullptr;
};
}
