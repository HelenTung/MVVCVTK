// 测试用途：原型 12 页的公开入口；页面规格实现位于 App/Pages/*，本文件只做分发。
#include "PrototypePages.h"
#include "Pages/PageSpecBuilder.h"
#include <utility>
namespace Manual {
QStringList GetPrototypePageIds()
{
    return {"import", "display", "pose", "artifact", "roi", "crop", "surface", "part",
        "alignment", "wall", "gap", "results"};
}
QString GetPrototypePageTitle(const QString& pageId)
{
    static const QHash<QString, QString> titles{
        {"import", "数据导入"}, {"display", "显示"}, {"pose", "模型姿态"}, {"artifact", "校正"},
        {"roi", "ROI"}, {"crop", "裁切"}, {"surface", "表面测定"}, {"part", "零件分割"},
        {"alignment", "测量"}, {"wall", "壁厚"}, {"gap", "孔隙"}, {"results", "报告"}};
    return titles.value(pageId);
}
PrototypePage* BuildPrototypePage(const QString& pageId, ModulePanel* panel, QWidget* parent)
{
    ProtoPageSpec spec;
    if (pageId == "import") spec = BuildImportPageSpec();
    else if (pageId == "display") spec = BuildDisplayPageSpec();
    else if (pageId == "pose") spec = BuildPosePageSpec();
    else if (pageId == "artifact") spec = BuildArtifactPageSpec();
    else if (pageId == "roi") spec = BuildRoiPageSpec();
    else if (pageId == "crop") spec = BuildCropPageSpec();
    else if (pageId == "surface") spec = BuildSurfacePageSpec();
    else if (pageId == "part") spec = BuildPartPageSpec();
    else if (pageId == "alignment") spec = BuildAlignmentPageSpec();
    else if (pageId == "wall") spec = BuildWallPageSpec();
    else if (pageId == "gap") spec = BuildGapPageSpec();
    else if (pageId == "results") spec = BuildResultsPageSpec();
    else return nullptr;
    return new PrototypePage(panel, std::move(spec), parent);
}
}
