#pragma once
#include <QDialog>
#include <QJsonObject>
#include <cstddef>
#include <cstdint>
#include <functional>
class QLabel;
class QPushButton;
class QTreeWidget;
namespace Manual {
// 表面节点右键“属性”：摘要一次展示，对象明细按页读取，避免为大量对象一次创建全部行控件。
class SurfacePropertiesDialog final : public QDialog {
public:
    using PageReader = std::function<QJsonObject(std::uint64_t offset, std::size_t count)>;
    explicit SurfacePropertiesDialog(QWidget* parent = nullptr);
    void ShowProperties(PageReader reader, std::size_t pageSize = 100);
private:
    void LoadPage(std::uint64_t offset);
    void FillSummary(const QJsonObject& summary);
    void FillObjects(const QJsonObject& summary);
    PageReader m_reader;
    std::size_t m_pageSize = 100;
    std::uint64_t m_offset = 0, m_total = 0, m_next = 0;
    bool m_complete = true;
    QTreeWidget* m_summary = nullptr;
    QTreeWidget* m_objects = nullptr;
    QLabel* m_page = nullptr;
    QPushButton* m_previous = nullptr;
    QPushButton* m_nextPage = nullptr;
};
} // namespace Manual
