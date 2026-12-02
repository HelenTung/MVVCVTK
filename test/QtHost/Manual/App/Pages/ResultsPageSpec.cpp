#include "PageSpecBuilder.h"
#include <QJsonArray>
#include <QJsonObject>
#include <utility>
#include <vector>

namespace Manual {
using namespace PageSpec;
ProtoPageSpec BuildResultsPageSpec()
{
    ProtoPageSpec spec;
    spec.id = "results";
    spec.title = "报告";
    auto& content = AddGroup(spec.groups, "报告内容");
    auto& results = AddField(content, "right-show-results", "查看结果", "combo", "");
    Options(results, {{"", "（未选择结果）"}});
    // 报告包含内容参与既有报告截图/勾选链，保持默认展开。
    auto& includes = AddGroup(spec.groups, "包含内容");
    AddField(includes, "report-include-results", "结果明细表", "check", "true");
    AddField(includes, "report-include-parameters", "计算与显示设置", "check", "true");
    AddField(includes, "report-include-view", "数据来源", "check", "true");
    auto& exportGroup = AddGroup(spec.groups, "文件导出");
    auto& format = AddField(exportGroup, "report-format", "格式", "combo", "html");
    Options(format, {{"html", "HTML报告"}, {"csv", "CSV"}});
    AddField(exportGroup, "report-name", "文件名", "text", "报告.html");
    // 图册把主按钮紧跟“文件名”内联在分组内，其下留空，不固定在 dock 底部。
    auto& exportButton = AddField(exportGroup, "report-export", "导出报告", "button");
    exportButton.primary = true;
    exportButton.block = true;
    // 导出由宿主用当前选中结果生成 HTML；按钮可用性随选择与文件名更新。
    exportButton.bindKind = "hostReport";
    return spec;
}

}
