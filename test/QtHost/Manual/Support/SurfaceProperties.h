#pragma once
#include <QDialog>
#include <QJsonObject>
#include <cstddef>
#include <cstdint>
#include <functional>
class QLabel;
class QPushButton;
class QShowEvent;
class QTreeWidget;
namespace Manual {
// 显示完成态的统一文案：测试工作台状态行与属性页共用，避免两处口径漂移。
// isDisplayComplete/hasDisplayFailure/displayLoadedBatches/displayRequestedBatches
// 均来自 SurfaceDeterminationState，不在此推断业务成功或几何数量。
inline QString SurfaceDisplayStatusText(const QJsonObject& summary)
{
    if (summary["hasDisplayFailure"].toBool()) return QStringLiteral("显示载入失败");
    if (summary["isDisplayComplete"].toBool()) return QStringLiteral("完整显示就绪");
    const auto countText = [](const QJsonValue& value) {
        return value.isDouble() ? QString::number(static_cast<qulonglong>(value.toDouble()))
                                : value.toString();
    };
    const auto loaded = countText(summary["displayLoadedBatches"]);
    const auto requested = countText(summary["displayRequestedBatches"]);
    if (!loaded.isEmpty() && loaded != QStringLiteral("0"))
        return QStringLiteral("分批载入中（%1/%2）").arg(loaded, requested.isEmpty() ? QStringLiteral("?") : requested);
    if (!requested.isEmpty() && requested != QStringLiteral("0"))
        return QStringLiteral("尚未载入显示（0/%1）").arg(requested);
    return QStringLiteral("尚未载入显示");
}
// 表面节点右键“属性”：摘要一次展示，对象明细按页读取，避免为大量对象一次创建全部行控件。
class SurfacePropertiesDialog final : public QDialog {
public:
    using PageReader = std::function<QJsonObject(std::uint64_t offset, std::size_t count)>;
    explicit SurfacePropertiesDialog(QWidget* parent = nullptr);
    void ShowProperties(PageReader reader, std::size_t pageSize = 100);
protected:
    // Stage-15.3：显示后只读 internalWinId() 套用 Windows 深色标题栏。
    void showEvent(QShowEvent* event) override;
private:
    void LoadPage(std::uint64_t offset);
    void FillSummary(const QJsonObject& summary);
    void FillObjects(const QJsonObject& summary);
    // 顶部显示状态胶囊：ready/loading/error/idle 四态，文字与状态行同源。
    void SetDisplayStatus(const QString& text, const QString& state);
    PageReader m_reader;
    std::size_t m_pageSize = 100;
    std::uint64_t m_offset = 0, m_total = 0, m_next = 0;
    bool m_complete = true;
    QTreeWidget* m_summary = nullptr;
    QTreeWidget* m_objects = nullptr;
    QLabel* m_displayStatus = nullptr;
    QLabel* m_page = nullptr;
    QPushButton* m_previous = nullptr;
    QPushButton* m_nextPage = nullptr;
};
} // namespace Manual
