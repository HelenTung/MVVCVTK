#pragma once
#include <QList>

class QOpenGLWidget;
class QWidget;

namespace Manual {
void InstallWorkbenchPresentation(QWidget& window, const QList<QOpenGLWidget*>& views);
}
