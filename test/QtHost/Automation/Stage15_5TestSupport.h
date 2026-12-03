// 测试用途：Stage-15.5 外置自动化的共享断言、截图与真实控件驱动工具。
// 只经真实 Qt 控件/菜单/树与公开 Session/View 观察接口取证，不扩测试后门。
#pragma once
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QVector>
#include <array>
#include <functional>
class QAbstractButton;
class QMenu;
class QTreeWidget;
class QTreeWidgetItem;
class QWidget;
class vtkPolyData;
class vtkRenderer;
namespace Manual {
class TestWindow;

struct Stage15_5Shot final {
    QString path;
    int width = 0;
    int height = 0;
    double dpr = 0.0;
    QString note;
};

class Stage15_5Recorder final {
public:
    void Finish(const QString& id, const QString& status, const QString& detail);
    void AddShot(const Stage15_5Shot& shot);
    void SetContext(const QString& key, const QJsonValue& value);
    QJsonObject ToJson() const;
    bool Write(const QString& path) const;
    int Count(const QString& status) const;
    bool HasFailure() const;
    QString SummaryLine() const;
private:
    struct Entry final {
        QString id;
        QString status;
        QString detail;
    };
    QVector<Entry> m_entries;
    QVector<Stage15_5Shot> m_shots;
    QJsonObject m_context;
};

class Stage15_5Case final {
public:
    Stage15_5Case(Stage15_5Recorder& recorder, QString id);
    ~Stage15_5Case();
    Stage15_5Case(const Stage15_5Case&) = delete;
    Stage15_5Case& operator=(const Stage15_5Case&) = delete;
    void Check(bool ok, const QString& detail);
    void Note(const QString& detail);
    void Block(const QString& reason);
    void Skip(const QString& reason);
    bool Failed() const { return m_failed; }
    bool Blocked() const { return m_blocked; }
    bool Skipped() const { return m_skipped; }
private:
    Stage15_5Recorder* m_recorder = nullptr;
    QString m_id;
    QStringList m_notes;
    bool m_failed = false;
    bool m_blocked = false;
    bool m_skipped = false;
    bool m_finished = false;
};

void Pump(int ms);
bool WaitUntil(const std::function<bool()>& predicate, int timeoutMs);
bool WaitUiSettled(TestWindow& window, int timeoutMs);
bool Click(QAbstractButton* button);
bool ClickHidden(QAbstractButton* button);
bool LoadRawThroughDialog(TestWindow& window, const QString& path, const QString& type,
    double spacing);
QString InputRevision(TestWindow& window);
QJsonObject CropState(TestWindow& window);
QJsonObject SurfaceState(TestWindow& window);
QTreeWidget* ObjectTree(TestWindow& window);
QJsonObject TreeNode(const QTreeWidgetItem* item);
QTreeWidgetItem* FindTreeItem(TestWindow& window,
    const std::function<bool(const QJsonObject&)>& match);
QTreeWidgetItem* FindTreeItemById(TestWindow& window, const QString& nodeId);
QString TreeItemNodeId(const QTreeWidgetItem* item);
bool OpenTreeMenu(TestWindow& window, QTreeWidgetItem* item,
    const std::function<bool(QMenu&)>& visit, int timeoutMs = 15000);
bool OpenTreeMenuAt(TestWindow& window, const QPoint& viewportPos,
    const std::function<bool(QMenu&)>& visit, int timeoutMs = 15000);
bool TriggerMenuAction(QMenu& menu, const QString& text, bool requireEnabled = true);
QStringList MenuActionTexts(QMenu& menu);
bool SaveWidgetShot(QWidget* widget, const QString& path, Stage15_5Shot* shot = nullptr);
bool SaveWindowShot(TestWindow& window, const QString& path, int targetWidth,
    int targetHeight, Stage15_5Shot* shot = nullptr);
bool SaveMenuShot(QMenu* menu, const QString& path, Stage15_5Shot* shot = nullptr,
    QMenu* extra = nullptr);
bool SaveSliceComposite(TestWindow& window, const QStringList& viewIds, const QString& path,
    Stage15_5Shot* shot = nullptr);
QImage GrabView(TestWindow& window, const QString& viewId);
bool ValidateShotFile(const QString& path, Stage15_5Shot* shot, QString* detail = nullptr);
double ChangedFraction(const QImage& before, const QImage& after, int threshold);
bool ImageHasContent(const QImage& image);
QString RectText(const QRect& rect);
QString ImageSizeText(const QImage& image);
vtkPolyData* FindActorMesh(vtkRenderer* renderer, const QString& className,
    QString* classNames = nullptr, int* visibleCount = nullptr);
std::array<double, 6> MeshBounds(vtkPolyData* mesh);
bool SameMatrix(const std::array<double, 16>& left, const QJsonArray& right,
    double tolerance);
std::array<double, 6> ReadModelBounds(TestWindow& window);
bool ReadVolumeWorldBounds(TestWindow& window, std::array<double, 6>* worldBounds,
    std::array<double, 16>* modelToWorld = nullptr);
}
