// 测试用途：Stage-15.5 共享夹具实现；真实控件驱动、观察读取与近景截图。
#include "Stage15_5TestSupport.h"
#include "App/ImportDialog.h"
#include "App/TestWindow.h"
#include "Modules/ModulePanel.h"
#include "Support/JsonInput.h"
#include "Support/ObjectBrowser.h"
#include "Support/PrototypePage.h"
#include "TestCaseRunner.h"
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QList>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QSet>
#include <QThread>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVTKOpenGLNativeWidget.h>
#include <QtTest/QTest>
#include <vtkActor.h>
#include <vtkImageData.h>
#include <vtkImageMapper3D.h>
#include <vtkImageSlice.h>
#include <vtkMapper.h>
#include <vtkMatrix4x4.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProp3D.h>
#include <vtkPropCollection.h>
#include <vtkRenderer.h>
#include <vtkSmartPointer.h>
#include <vtkVolume.h>
#include <vtkVolumeMapper.h>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <optional>

namespace Manual {
namespace {
QString StatusOfCase(bool failed, bool blocked, bool skipped)
{
    if (blocked) return QStringLiteral("BLOCKED");
    if (skipped) return QStringLiteral("SKIP");
    if (failed) return QStringLiteral("FAIL");
    return QStringLiteral("PASS");
}

QColor PopupBackground(QWidget* widget)
{
    if (!widget) return QColor(32, 34, 38);
    QColor color = widget->palette().color(QPalette::Window);
    if (!color.isValid()) color = QColor(32, 34, 38);
    return color;
}
}

void Stage15_5Recorder::Finish(const QString& id, const QString& status, const QString& detail)
{
    m_entries.append(Entry{id, status, detail});
    std::cout << "STAGE15_5 RESULT " << id.toStdString() << " " << status.toStdString();
    if (!detail.isEmpty()) std::cout << " detail=\"" << detail.toStdString() << "\"";
    std::cout << '\n';
    std::cout.flush();
}

void Stage15_5Recorder::AddShot(const Stage15_5Shot& shot)
{
    m_shots.append(shot);
}

void Stage15_5Recorder::SetContext(const QString& key, const QJsonValue& value)
{
    m_context.insert(key, value);
}

int Stage15_5Recorder::Count(const QString& status) const
{
    int count = 0;
    for (const auto& entry : m_entries)
        if (entry.status == status) ++count;
    return count;
}

bool Stage15_5Recorder::HasFailure() const
{
    return Count(QStringLiteral("FAIL")) > 0;
}

QString Stage15_5Recorder::SummaryLine() const
{
    return QStringLiteral("PASS=%1 FAIL=%2 BLOCKED=%3 SKIP=%4 NOT_RUN=%5")
        .arg(Count(QStringLiteral("PASS")))
        .arg(Count(QStringLiteral("FAIL")))
        .arg(Count(QStringLiteral("BLOCKED")))
        .arg(Count(QStringLiteral("SKIP")))
        .arg(Count(QStringLiteral("NOT_RUN")));
}

QJsonObject Stage15_5Recorder::ToJson() const
{
    QJsonObject root = m_context;
    QJsonArray results;
    for (const auto& entry : m_entries) {
        results.append(QJsonObject{{QStringLiteral("id"), entry.id},
            {QStringLiteral("status"), entry.status},
            {QStringLiteral("detail"), entry.detail}});
    }
    QJsonArray shots;
    for (const auto& shot : m_shots) {
        shots.append(QJsonObject{{QStringLiteral("path"), shot.path},
            {QStringLiteral("width"), shot.width},
            {QStringLiteral("height"), shot.height},
            {QStringLiteral("dpr"), shot.dpr},
            {QStringLiteral("note"), shot.note}});
    }
    QJsonObject counts{{QStringLiteral("PASS"), Count(QStringLiteral("PASS"))},
        {QStringLiteral("FAIL"), Count(QStringLiteral("FAIL"))},
        {QStringLiteral("BLOCKED"), Count(QStringLiteral("BLOCKED"))},
        {QStringLiteral("SKIP"), Count(QStringLiteral("SKIP"))},
        {QStringLiteral("NOT_RUN"), Count(QStringLiteral("NOT_RUN"))}};
    root.insert(QStringLiteral("results"), results);
    root.insert(QStringLiteral("shots"), shots);
    root.insert(QStringLiteral("counts"), counts);
    return root;
}

bool Stage15_5Recorder::Write(const QString& path) const
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const auto payload = QJsonDocument(ToJson()).toJson(QJsonDocument::Indented);
    const bool written = file.write(payload) == payload.size();
    file.close();
    return written;
}

Stage15_5Case::Stage15_5Case(Stage15_5Recorder& recorder, QString id)
    : m_recorder(&recorder), m_id(std::move(id))
{
}

Stage15_5Case::~Stage15_5Case()
{
    if (m_finished || !m_recorder) return;
    m_finished = true;
    const auto status = StatusOfCase(m_failed, m_blocked, m_skipped);
    m_recorder->Finish(m_id, status, m_notes.join(QStringLiteral("; ")));
}

void Stage15_5Case::Check(bool ok, const QString& detail)
{
    if (!ok) m_failed = true;
    if (!detail.isEmpty()) m_notes.append((ok ? QStringLiteral("ok=") : QStringLiteral("FAIL=")) + detail);
}

void Stage15_5Case::Note(const QString& detail)
{
    if (!detail.isEmpty()) m_notes.append(detail);
}

void Stage15_5Case::Block(const QString& reason)
{
    if (!m_blocked) m_notes.append(QStringLiteral("blocked=") + reason);
    m_blocked = true;
}

void Stage15_5Case::Skip(const QString& reason)
{
    if (!m_skipped) m_notes.append(QStringLiteral("skip=") + reason);
    m_skipped = true;
}

void Pump(int ms)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
        QThread::msleep(10);
    }
}

bool WaitUntil(const std::function<bool()>& predicate, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (predicate()) return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
        QThread::msleep(10);
    }
    return predicate();
}

bool WaitUiSettled(TestWindow& window, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    quint64 update = window.GetUpdateCount();
    quint64 render = window.GetRenderCount();
    qint64 stableSince = -1;
    while (timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
        const quint64 nextUpdate = window.GetUpdateCount();
        const quint64 nextRender = window.GetRenderCount();
        if (nextUpdate == update && nextRender == render) {
            if (stableSince < 0) stableSince = timer.elapsed();
            if (timer.elapsed() - stableSince >= 350 && timer.elapsed() >= 120) return true;
        } else {
            update = nextUpdate;
            render = nextRender;
            stableSince = -1;
        }
    }
    return false;
}

bool Click(QAbstractButton* button)
{
    if (!button || !button->isEnabled() || !button->isVisible()) return false;
    QTest::mouseClick(button, Qt::LeftButton);
    Pump(40);
    return true;
}

bool ClickHidden(QAbstractButton* button)
{
    if (!button) return false;
    button->click();
    Pump(40);
    return true;
}

bool LoadRawThroughDialog(TestWindow& window, const QString& path, const QString& type,
    double spacing)
{
    window.OpenImportDialog();
    auto* dialog = window.findChild<ImportDialog*>(QStringLiteral("vgmaxImportDialog"));
    if (!dialog || !WaitUntil([&] {
        return dialog->isVisible();
    }, 8000)) return false;
    dialog->ResetEmptyState();
    dialog->SetModeForTest(QStringLiteral("RawFile"));
    dialog->SetTypeForTest(type);
    dialog->SetSpacingForTest(spacing, spacing, spacing);
    if (!dialog->SetPathForTest(path) || !dialog->GetSubmitEnabledForTest()) return false;
    dialog->SubmitForTest();
    const bool loaded = WaitUntil([&] {
        return window.HasActiveData();
    }, 600000);
    if (!loaded) return false;
    if (!WaitUntil([&] {
            auto* display = window.GetPageWidgetForTest(QStringLiteral("display"));
            auto* import = window.GetPageWidgetForTest(QStringLiteral("import"));
            return display && display->isVisible() && import && !import->isVisible();
        }, 60000))
        return false;
    dialog->close();
    Pump(400);
    return true;
}

QString InputRevision(TestWindow& window)
{
    const auto session = window.GetSession();
    const auto input = session ? session->GetImageDescriptor() : std::optional<ImageDescriptor>{};
    return input ? GetRefText(input->dataRevision) : QString();
}

QJsonObject CropState(TestWindow& window)
{
    auto* panel = window.GetModule(QStringLiteral("Crop"));
    if (!panel) return {};
    panel->Observe(false);
    return panel->GetObservedState();
}

QJsonObject SurfaceState(TestWindow& window)
{
    auto* panel = window.GetModule(QStringLiteral("Surface"));
    if (!panel) return {};
    panel->Observe(false);
    return panel->GetObservedState();
}

QTreeWidget* ObjectTree(TestWindow& window)
{
    auto* browser = window.GetObjectBrowser();
    return browser ? browser->findChild<QTreeWidget*>(QStringLiteral("workbenchObjects")) : nullptr;
}

QJsonObject TreeNode(const QTreeWidgetItem* item)
{
    if (!item) return {};
    return item->data(0, Qt::UserRole).toJsonObject();
}

QTreeWidgetItem* FindTreeItem(TestWindow& window,
    const std::function<bool(const QJsonObject&)>& match)
{
    auto* tree = ObjectTree(window);
    if (!tree) return nullptr;
    for (QTreeWidgetItemIterator it(tree); *it; ++it) {
        if (match(TreeNode(*it))) return *it;
    }
    return nullptr;
}

QTreeWidgetItem* FindTreeItemById(TestWindow& window, const QString& nodeId)
{
    if (nodeId.isEmpty()) return nullptr;
    return FindTreeItem(window, [&](const QJsonObject& node) {
        return node.value(QStringLiteral("id")).toString() == nodeId
            || node.value(QStringLiteral("nodeId")).toString() == nodeId
            || node.value(QStringLiteral("ref")).toString() == nodeId;
    });
}

QString TreeItemNodeId(const QTreeWidgetItem* item)
{
    const auto node = TreeNode(item);
    const auto nodeId = node.value(QStringLiteral("nodeId")).toString();
    if (!nodeId.isEmpty()) return nodeId;
    const auto id = node.value(QStringLiteral("id")).toString();
    const int colon = id.indexOf(QLatin1Char(':'));
    return colon >= 0 ? id.mid(colon + 1) : id;
}

bool OpenTreeMenuAt(TestWindow& window, const QPoint& viewportPos,
    const std::function<bool(QMenu&)>& visit, int timeoutMs)
{
    auto* tree = ObjectTree(window);
    if (!tree) return false;
    bool handled = false;
    try {
        DrivePopupInteraction(
            [&] {
                QMetaObject::invokeMethod(tree, "customContextMenuRequested",
                    Q_ARG(QPoint, viewportPos));
            },
            [&] {
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (!menu) return false;
                handled = visit(*menu);
                menu->close();
                return true;
            },
            "tree context menu did not open", timeoutMs);
    } catch (const std::exception& error) {
        std::cout << "STAGE15_5 MENU_ERROR " << error.what() << '\n';
        return false;
    }
    return handled;
}

bool OpenTreeMenu(TestWindow& window, QTreeWidgetItem* item,
    const std::function<bool(QMenu&)>& visit, int timeoutMs)
{
    auto* tree = ObjectTree(window);
    if (!tree || !item) return false;
    for (auto* ancestor = item->parent(); ancestor; ancestor = ancestor->parent())
        ancestor->setExpanded(true);
    tree->scrollToItem(item);
    const QRect rect = tree->visualItemRect(item);
    if (!rect.isValid()) return false;
    return OpenTreeMenuAt(window, rect.center(), visit, timeoutMs);
}

bool TriggerMenuAction(QMenu& menu, const QString& text, bool requireEnabled)
{
    for (auto* action : menu.actions()) {
        if (!action || action->isSeparator()) continue;
        if (action->text() != text) continue;
        if (requireEnabled && !action->isEnabled()) return false;
        action->trigger();
        return true;
    }
    return false;
}

QStringList MenuActionTexts(QMenu& menu)
{
    QStringList texts;
    for (const auto* action : menu.actions()) {
        if (action && !action->isSeparator()) texts << action->text();
    }
    return texts;
}

bool SaveWidgetShot(QWidget* widget, const QString& path, Stage15_5Shot* shot)
{
    if (!widget) return false;
    QPixmap pixmap = widget->grab();
    if (pixmap.isNull()) return false;
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (!pixmap.save(path)) return false;
    if (shot) {
        shot->path = path;
        shot->width = pixmap.width();
        shot->height = pixmap.height();
        shot->dpr = pixmap.devicePixelRatio();
    }
    return true;
}

bool SaveWindowShot(TestWindow& window, const QString& path, int targetWidth,
    int targetHeight, Stage15_5Shot* shot)
{
    if (!window.isVisible()) return false;
    QPixmap canvas = window.grab();
    if (canvas.isNull()) return false;
    QPainter painter(&canvas);
    const QPoint windowOrigin = window.mapToGlobal(QPoint(0, 0));
    for (auto* overlay : window.GetOverlayWidgets()) {
        if (!overlay || overlay == &window || !overlay->isVisible()) continue;
        const QPoint origin = overlay->mapToGlobal(QPoint(0, 0)) - windowOrigin;
        painter.drawPixmap(origin, overlay->grab());
    }
    for (auto* top : QApplication::topLevelWidgets()) {
        if (top == &window || !top->isVisible()) continue;
        if (qobject_cast<QMenu*>(top) || (top->windowFlags() & Qt::Popup)) {
            const QPoint origin = top->mapToGlobal(QPoint(0, 0)) - windowOrigin;
            painter.drawPixmap(origin, top->grab());
        }
    }
    painter.end();
    if (targetWidth > 0 && targetHeight > 0
        && canvas.size() != QSize(targetWidth, targetHeight)) {
        QPixmap padded(targetWidth, targetHeight);
        padded.setDevicePixelRatio(canvas.devicePixelRatio());
        padded.fill(window.palette().color(QPalette::Window));
        QPainter padPainter(&padded);
        padPainter.drawPixmap(0, 0, canvas);
        padPainter.end();
        canvas = padded;
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (!canvas.save(path)) return false;
    if (shot) {
        shot->path = path;
        shot->width = canvas.width();
        shot->height = canvas.height();
        shot->dpr = canvas.devicePixelRatio();
    }
    return true;
}

bool SaveMenuShot(QMenu* menu, const QString& path, Stage15_5Shot* shot, QMenu* extra)
{
    if (!menu || !menu->isVisible()) return false;
    QList<QWidget*> widgets{menu};
    if (extra && extra->isVisible()) widgets << extra;
    QRect unionRect;
    for (auto* widget : widgets) {
        const QRect rect(widget->mapToGlobal(QPoint(0, 0)), widget->size());
        unionRect = unionRect.isNull() ? rect : unionRect.united(rect);
    }
    if (unionRect.isEmpty()) return false;
    const double dpr = menu->devicePixelRatioF();
    QPixmap canvas(qRound(unionRect.width() * dpr), qRound(unionRect.height() * dpr));
    canvas.setDevicePixelRatio(dpr);
    canvas.fill(PopupBackground(menu));
    QPainter painter(&canvas);
    for (auto* widget : widgets) {
        const QPixmap pixmap = widget->grab();
        if (pixmap.isNull()) continue;
        const QPoint origin = widget->mapToGlobal(QPoint(0, 0)) - unionRect.topLeft();
        painter.drawPixmap(origin, pixmap);
    }
    painter.end();
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (!canvas.save(path)) return false;
    if (shot) {
        shot->path = path;
        shot->width = canvas.width();
        shot->height = canvas.height();
        shot->dpr = canvas.devicePixelRatio();
    }
    return true;
}

QImage GrabView(TestWindow& window, const QString& viewId)
{
    // 逻辑视图 id "primary-3d" 对应的控件 objectName 是 "primary3D"
    // （TestWindow.cpp BuildViewGrid），直接按逻辑 id 查找会得到空图。
    const QString targetId = viewId == QStringLiteral("primary-3d")
        ? QStringLiteral("primary3D") : viewId;
    auto* widget = window.findChild<QVTKOpenGLNativeWidget*>(targetId);
    if (!widget) return {};
    return widget->grabFramebuffer().convertToFormat(QImage::Format_RGB32);
}

bool SaveSliceComposite(TestWindow& window, const QStringList& viewIds, const QString& path,
    Stage15_5Shot* shot)
{
    QVector<QImage> images;
    for (const auto& id : viewIds) {
        const QImage image = GrabView(window, id);
        if (image.isNull()) return false;
        images.append(image);
    }
    if (images.isEmpty()) return false;
    int width = 0;
    int height = 0;
    for (const auto& image : images) {
        width += image.width();
        height = std::max(height, image.height());
    }
    QImage canvas(width, height, QImage::Format_RGB32);
    canvas.fill(QColor(24, 26, 30));
    QPainter painter(&canvas);
    int x = 0;
    for (const auto& image : images) {
        painter.drawImage(QPoint(x, 0), image);
        x += image.width();
    }
    painter.end();
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (!canvas.save(path)) return false;
    if (shot) {
        shot->path = path;
        shot->width = canvas.width();
        shot->height = canvas.height();
        shot->dpr = 1.0;
    }
    return true;
}

bool ValidateShotFile(const QString& path, Stage15_5Shot* shot, QString* detail)
{
    const QFileInfo info(path);
    if (!info.exists()) {
        if (detail) *detail = QStringLiteral("missing");
        return false;
    }
    QImage image(path);
    if (image.isNull()) {
        if (detail) *detail = QStringLiteral("unreadable");
        return false;
    }
    QSet<QRgb> colors;
    int samples = 0;
    int black = 0;
    int white = 0;
    for (int y = 0; y < image.height(); y += 7) {
        for (int x = 0; x < image.width(); x += 7) {
            const QRgb pixel = image.pixel(x, y);
            colors.insert(pixel & 0xFFFFFF);
            const int gray = qGray(pixel);
            if (gray < 4) ++black;
            if (gray > 251) ++white;
            ++samples;
        }
    }
    const double blackFraction = samples ? double(black) / samples : 0.0;
    const double whiteFraction = samples ? double(white) / samples : 0.0;
    const bool ok = colors.size() > 6 && blackFraction < 0.98 && whiteFraction < 0.98
        && info.size() > 512;
    if (shot) {
        shot->path = path;
        shot->width = image.width();
        shot->height = image.height();
    }
    if (detail) {
        *detail = QStringLiteral("%1x%2 colors=%3 bytes=%4")
            .arg(image.width()).arg(image.height()).arg(colors.size()).arg(info.size());
    }
    return ok;
}

double ChangedFraction(const QImage& before, const QImage& after, int threshold)
{
    if (before.isNull() || after.isNull() || before.size() != after.size()) return 1.0;
    const QImage left = before.convertToFormat(QImage::Format_RGB32);
    const QImage right = after.convertToFormat(QImage::Format_RGB32);
    qint64 changed = 0;
    for (int y = 0; y < left.height(); ++y) {
        const auto* rowLeft = reinterpret_cast<const QRgb*>(left.constScanLine(y));
        const auto* rowRight = reinterpret_cast<const QRgb*>(right.constScanLine(y));
        for (int x = 0; x < left.width(); ++x) {
            const int distance = std::abs(qRed(rowLeft[x]) - qRed(rowRight[x]))
                + std::abs(qGreen(rowLeft[x]) - qGreen(rowRight[x]))
                + std::abs(qBlue(rowLeft[x]) - qBlue(rowRight[x]));
            if (distance > threshold) ++changed;
        }
    }
    return double(changed) / (double(left.width()) * double(left.height()));
}

bool ImageHasContent(const QImage& image)
{
    if (image.isNull()) return false;
    QSet<QRgb> colors;
    qint64 graySum = 0;
    qint64 samples = 0;
    for (int y = 0; y < image.height(); y += 5) {
        for (int x = 0; x < image.width(); x += 5) {
            const QRgb pixel = image.pixel(x, y);
            colors.insert(pixel & 0xFFFFFF);
            graySum += qGray(pixel);
            ++samples;
        }
    }
    const double mean = samples ? double(graySum) / samples : 0.0;
    return colors.size() > 24 && mean > 4.0 && mean < 251.0;
}

QString RectText(const QRect& rect)
{
    return QStringLiteral("%1,%2 %3x%4")
        .arg(rect.left()).arg(rect.top()).arg(rect.width()).arg(rect.height());
}

QString ImageSizeText(const QImage& image)
{
    return QStringLiteral("%1x%2").arg(image.width()).arg(image.height());
}

vtkPolyData* FindActorMesh(vtkRenderer* renderer, const QString& className,
    QString* classNames, int* visibleCount)
{
    if (!renderer) return nullptr;
    vtkPolyData* best = nullptr;
    vtkIdType bestPolys = 0;
    auto* props = renderer->GetViewProps();
    if (!props) return nullptr;
    props->InitTraversal();
    QStringList names;
    int visible = 0;
    for (auto* prop = props->GetNextProp(); prop; prop = props->GetNextProp()) {
        const QString name = QString::fromLatin1(prop->GetClassName());
        names << name;
        if (!prop->GetVisibility()) continue;
        ++visible;
        if (!className.isEmpty() && name != className) continue;
        auto* actor = vtkActor::SafeDownCast(prop);
        auto* mapper = actor ? vtkPolyDataMapper::SafeDownCast(actor->GetMapper()) : nullptr;
        auto* mesh = mapper ? mapper->GetInput() : nullptr;
        if (!mesh || !mesh->GetPoints() || mesh->GetNumberOfPoints() == 0) continue;
        if (mesh->GetNumberOfPolys() <= bestPolys) continue;
        best = mesh;
        bestPolys = mesh->GetNumberOfPolys();
    }
    if (classNames) *classNames = names.join(QStringLiteral(","));
    if (visibleCount) *visibleCount = visible;
    return best;
}

std::array<double, 6> MeshBounds(vtkPolyData* mesh)
{
    std::array<double, 6> bounds{};
    if (!mesh) return bounds;
    double raw[6]{};
    mesh->GetBounds(raw);
    for (int index = 0; index < 6; ++index) bounds[index] = raw[index];
    return bounds;
}

bool SameMatrix(const std::array<double, 16>& left, const QJsonArray& right,
    double tolerance)
{
    if (right.size() != 16) return false;
    for (int index = 0; index < 16; ++index) {
        if (std::abs(left[index] - right.at(index).toDouble()) > tolerance) return false;
    }
    return true;
}

namespace {
vtkImageData* FindVolumeImage(TestWindow& window, vtkProp3D** propOut)
{
    const QStringList viewIds{QStringLiteral("primary-3d"), QStringLiteral("slice-top-down")};
    for (const auto& viewId : viewIds) {
        auto* renderer = window.GetRenderer(viewId);
        if (!renderer) continue;
        auto* props = renderer->GetViewProps();
        if (!props) continue;
        props->InitTraversal();
        for (auto* prop = props->GetNextProp(); prop; prop = props->GetNextProp()) {
            vtkImageData* image = nullptr;
            if (auto* volume = vtkVolume::SafeDownCast(prop)) {
                auto* mapper = vtkVolumeMapper::SafeDownCast(volume->GetMapper());
                image = mapper ? vtkImageData::SafeDownCast(mapper->GetInput()) : nullptr;
            } else if (auto* slice = vtkImageSlice::SafeDownCast(prop)) {
                auto* mapper = slice->GetMapper();
                image = mapper ? vtkImageData::SafeDownCast(mapper->GetInput()) : nullptr;
            }
            if (!image || !image->GetPointData() || image->GetNumberOfPoints() == 0) continue;
            if (propOut) *propOut = vtkProp3D::SafeDownCast(prop);
            return image;
        }
    }
    return nullptr;
}
}

std::array<double, 6> ReadModelBounds(TestWindow& window)
{
    std::array<double, 6> bounds{};
    vtkProp3D* prop = nullptr;
    auto* image = FindVolumeImage(window, &prop);
    if (!image) return bounds;
    double raw[6]{};
    image->GetBounds(raw);
    for (int index = 0; index < 6; ++index) bounds[index] = raw[index];
    return bounds;
}

bool ReadVolumeWorldBounds(TestWindow& window, std::array<double, 6>* worldBounds,
    std::array<double, 16>* modelToWorld)
{
    if (!worldBounds) return false;
    vtkProp3D* prop = nullptr;
    auto* image = FindVolumeImage(window, &prop);
    if (!image) return false;
    double raw[6]{};
    image->GetBounds(raw);
    vtkSmartPointer<vtkMatrix4x4> matrix = vtkSmartPointer<vtkMatrix4x4>::New();
    if (prop && prop->GetUserMatrix()) matrix->DeepCopy(prop->GetUserMatrix());
    std::array<double, 3> minimum{1e300, 1e300, 1e300};
    std::array<double, 3> maximum{-1e300, -1e300, -1e300};
    for (int corner = 0; corner < 8; ++corner) {
        const double point[4]{corner & 1 ? raw[1] : raw[0],
            corner & 2 ? raw[3] : raw[2], corner & 4 ? raw[5] : raw[4], 1.0};
        double world[4]{};
        matrix->MultiplyPoint(point, world);
        for (int axis = 0; axis < 3; ++axis) {
            minimum[axis] = std::min(minimum[axis], world[axis]);
            maximum[axis] = std::max(maximum[axis], world[axis]);
        }
    }
    (*worldBounds)[0] = minimum[0];
    (*worldBounds)[1] = maximum[0];
    (*worldBounds)[2] = minimum[1];
    (*worldBounds)[3] = maximum[1];
    (*worldBounds)[4] = minimum[2];
    (*worldBounds)[5] = maximum[2];
    if (modelToWorld) {
        for (int index = 0; index < 16; ++index) {
            (*modelToWorld)[index] = matrix->GetElement(index / 4, index % 4);
        }
    }
    return true;
}
}
