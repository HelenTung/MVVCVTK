#include "PageSpecBuilder.h"
#include <QJsonArray>
#include <QJsonObject>
#include <array>
#include <utility>
#include <vector>

namespace Manual {
using namespace PageSpec;

ProtoPageSpec BuildImportPageSpec()
{
    ProtoPageSpec spec;
    spec.id = "import";
    spec.title = "数据导入";
    auto& input = AddGroup(spec.groups, {});
    // 参考实现：文件输入、选择…按钮、数据类型、字节序同属一个无标题分组。
    // 导入方式只增加测试端入口：RAW 仍走原有单文件契约与全部校验；
    // TIFF 模式按 DataManager 的同一自然排序读取序列文件夹。
    auto& mode = AddField(input, "import-mode", "导入方式", "modes", "RawFile");
    Options(mode, {{"RawFile", "RAW 文件"}, {"TiffFolder", "TIFF 序列文件夹"}});
    mode.columns = 2;
    mode.fixedColumns = true;
    mode.checkMark = true;
    auto& tiffSummary = AddField(input, "import-tiff-summary", "", "label", "尚未选择 TIFF 序列文件夹。");
    tiffSummary.when = WhenIs("import-mode", "TiffFolder");
    AddField(input, "import-file", "输入文件", "file", "", {}).placeholder = "选择或输入 RAW 数据文件";
    // 宿主支持 float32/uint16/float16 小端 X 最快；未实现的类型不展示。
    Options(AddField(input, "import-value-type", "数据类型", "combo", "Float32"),
        {{"Float32", "Float32"}, {"UInt16", "UInt16"}, {"Float16", "Float16"}});
    auto& order = AddField(input, "import-byte-order", "字节序", "modes", "LittleEndian");
    // 大端保留入口但暂未支持：可见、禁用、不可选，避免选了大端却按小端读成错数据。
    Options(order, {{"LittleEndian", "小端"}, {"BigEndian", "大端"}});
    order.columns = 2;
    order.disabledOptions = QStringList{"BigEndian"};
    order.disabledOptionReason = "大端暂未支持，后续版本提供";
    auto& geometry = AddGroup(spec.groups, {});
    AddField(geometry, "import-dimension-title", "体素数量", "heading");
    // 参考实现的初值来自演示数据集；载入数据后由绑定值覆盖。
    auto& dimension = AddField(geometry, "import-dimension", "", "vector", "", {"600", "1800", "600"});
    dimension.axisLabels = QStringList{"X", "Y", "Z"};
    AddField(geometry, "import-spacing-title", "体素间距 / mm", "heading");
    auto& spacing = AddField(geometry, "import-spacing", "", "vector", "", {"0.02", "0.02", "0.02"});
    spacing.axisLabels = QStringList{"X", "Y", "Z"};
    auto& info = AddGroup(spec.groups, "空间信息 · LPS", {}, true);
    auto& origin = AddField(info, "import-origin", "原点 / mm", "vector", "", {"0", "0", "0"});
    origin.axisLabels = QStringList{"X", "Y", "Z"};
    auto& direction = AddField(info, "import-direction", "3 × 3 方向 · LPS", "matrix",
        "1 0 0\n0 1 0\n0 0 1");
    // 后端 directionLPS 契约为 9 个元素的 3×3 线性矩阵（Modules/DataTest.cpp:52、Support/JsonInput.cpp:96）。
    direction.matrixCount = 9;
    Q_UNUSED(direction);
    auto& reset = AddField(info, "reset-import-direction", "单位矩阵", "button");
    reset.bindKind = "localIdentity";
    reset.bindConstant = "import-direction";
    // 字段接入既有 Load 请求；类型写入 valueType，值类型已隐含小端，字节序不重复下发。
    auto& groups = spec.groups;
    Bind(groups, "import-mode", "Load", "importMode");
    Bind(groups, "import-file", "Load", "filePath");
    Bind(groups, "import-value-type", "Load", "valueType");
    Bind(groups, "import-dimension", "Load", "dimensions", "numbers3");
    IntegerValue(groups, "import-dimension");
    Bind(groups, "import-spacing", "Load", "spacingLPS", "numbers3");
    Bind(groups, "import-origin", "Load", "originLPS", "numbers3");
    Bind(groups, "import-direction", "Load", "directionLPS", "matrix");
    auto& run = AddFooter(spec.footer, "import-action", "导入并使用", true);
    run.action = "Load";
    // 导入是首个输入，不能走“需要已有输入”的业务输出采用路径。
    run.business = false;
    run.requires = QStringList{"import-file"};
    run.tooltip = "请先选择输入文件。";
    // 限流提示是常驻页脚 label：只在 Data.Load 被忙/会话状态阻断时显示；
    // 顶栏“打开”不在页面内禁用，用户仍可继续挑选文件或文件夹。
    ProtoFooter limitHint;
    limitHint.id = "import-limit-hint";
    limitHint.type = "label";
    limitHint.row = QString();
    spec.footer.append(limitHint);
    return spec;
}

}
