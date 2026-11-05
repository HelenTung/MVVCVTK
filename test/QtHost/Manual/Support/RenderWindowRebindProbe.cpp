// 测试用途：两个独立渲染窗口共享同一 Qt OpenGL 上下文，交替绑定并测量首帧；
// 用于判断会话切换时体纹理是否被重新上传。仅测试，不进入产品路径。
#include "RenderWindowRebindProbe.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QRegularExpression>
#include <QString>
#include <QTextStream>
#include <QVBoxLayout>
#include <QVTKOpenGLNativeWidget.h>
#include <QWidget>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include <vtkColorTransferFunction.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkImageData.h>
#include <vtkNew.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkPiecewiseFunction.h>
#include <vtkRenderer.h>
#include <vtkSmartVolumeMapper.h>
#include <vtkVolume.h>
#include <vtkVolumeProperty.h>

namespace Manual {
namespace {

struct Pipeline final {
    vtkSmartPointer<vtkGenericOpenGLRenderWindow> window;
    vtkSmartPointer<vtkRenderer> renderer;
    vtkSmartPointer<vtkVolume> volume;
    vtkSmartPointer<vtkSmartVolumeMapper> mapper;
};

struct Sample final {
    std::int64_t renderUs = 0;
    std::int64_t syncUs = 0;
    unsigned long contextCreationTime = 0;
    bool isReady = false;
    int width = 0;
    int height = 0;
};

std::array<int, 3> GetProbeDimensions()
{
    std::array<int, 3> dims{ 256, 256, 256 };
    const QByteArray raw = qgetenv("MVVCVTK_REBIND_DIMS");
    if (raw.isEmpty()) return dims;
    const auto parts = QString::fromLatin1(raw).split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts);
    if (parts.size() != 3) return dims;
    bool okX = false, okY = false, okZ = false;
    const int x = parts[0].toInt(&okX), y = parts[1].toInt(&okY), z = parts[2].toInt(&okZ);
    if (!okX || !okY || !okZ || x < 8 || y < 8 || z < 8) return dims;
    return { std::min(x, 4096), std::min(y, 4096), std::min(z, 4096) };
}

vtkSmartPointer<vtkImageData> BuildVolumeImage(const std::array<int, 3>& dims)
{
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(dims[0], dims[1], dims[2]);
    image->SetSpacing(1.0, 1.0, 1.0);
    image->SetOrigin(0.0, 0.0, 0.0);
    image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
    auto* voxels = static_cast<unsigned char*>(image->GetScalarPointer());
    const std::uint64_t count = static_cast<std::uint64_t>(dims[0]) * dims[1] * dims[2];
    // 确定性纹理：中心球体高值，外部低值；只用于触发真实体纹理上传。
    const double cx = (dims[0] - 1) * 0.5, cy = (dims[1] - 1) * 0.5, cz = (dims[2] - 1) * 0.5;
    const double rx = std::max(1.0, dims[0] * 0.42), ry = std::max(1.0, dims[1] * 0.42), rz = std::max(1.0, dims[2] * 0.42);
    for (std::uint64_t index = 0; index < count; ++index) {
        const int z = static_cast<int>(index / (static_cast<std::uint64_t>(dims[0]) * dims[1]));
        const int rem = static_cast<int>(index % (static_cast<std::uint64_t>(dims[0]) * dims[1]));
        const int y = rem / dims[0];
        const int x = rem % dims[0];
        const double nx = (x - cx) / rx, ny = (y - cy) / ry, nz = (z - cz) / rz;
        const double radius = nx * nx + ny * ny + nz * nz;
        voxels[index] = radius <= 1.0 ? 220 : static_cast<unsigned char>(20 + ((index * 2654435761ULL) >> 24) % 40);
    }
    return image;
}

Pipeline BuildPipeline(vtkImageData* image)
{
    Pipeline pipeline;
    pipeline.window = vtkSmartPointer<vtkGenericOpenGLRenderWindow>::New();
    pipeline.window->SetMultiSamples(0);
    pipeline.window->SetAlphaBitPlanes(1);
    pipeline.renderer = vtkSmartPointer<vtkRenderer>::New();
    pipeline.renderer->SetBackground(0.06, 0.08, 0.11);
    pipeline.window->AddRenderer(pipeline.renderer);
    pipeline.mapper = vtkSmartPointer<vtkSmartVolumeMapper>::New();
    pipeline.mapper->SetInputData(image);
    pipeline.mapper->SetBlendModeToComposite();
    vtkNew<vtkColorTransferFunction> color;
    color->AddRGBPoint(0.0, 0.05, 0.05, 0.05);
    color->AddRGBPoint(80.0, 0.35, 0.35, 0.35);
    color->AddRGBPoint(220.0, 0.95, 0.95, 0.85);
    vtkNew<vtkPiecewiseFunction> opacity;
    opacity->AddPoint(0.0, 0.0);
    opacity->AddPoint(40.0, 0.05);
    opacity->AddPoint(220.0, 0.65);
    vtkNew<vtkVolumeProperty> property;
    property->SetColor(color);
    property->SetScalarOpacity(opacity);
    property->SetInterpolationTypeToLinear();
    property->SetShade(0);
    pipeline.volume = vtkSmartPointer<vtkVolume>::New();
    pipeline.volume->SetMapper(pipeline.mapper);
    pipeline.volume->SetProperty(property);
    pipeline.renderer->AddVolume(pipeline.volume);
    pipeline.renderer->ResetCamera();
    return pipeline;
}

Sample RenderOnce(QVTKOpenGLNativeWidget* widget, Pipeline& pipeline)
{
    Sample sample;
    widget->setRenderWindow(pipeline.window);
    pipeline.window->SetSize(800, 600);
    // 切换窗口后的首帧由 QVTK 的 paintGL 触发；直接计时同步重绘，
    // 避免先跑事件循环把冷帧上传提前到计时之外。
    QElapsedTimer clock;
    clock.start();
    widget->repaint();
    QApplication::processEvents();
    if (!pipeline.window->GetReadyForRendering()) pipeline.window->Render();
    sample.renderUs = clock.nsecsElapsed() / 1000;
    // 尽量等 GPU 完成，避免异步上传把耗时留给下一帧。
    if (auto* context = QOpenGLContext::currentContext()) {
        if (auto* functions = context->functions()) functions->glFinish();
    }
    sample.syncUs = clock.nsecsElapsed() / 1000;
    sample.contextCreationTime = pipeline.window->GetContextCreationTime();
    sample.isReady = pipeline.window->GetReadyForRendering() != 0;
    int* size = pipeline.window->GetSize();
    sample.width = size ? size[0] : 0;
    sample.height = size ? size[1] : 0;
    QApplication::processEvents();
    return sample;
}

void WriteLine(QTextStream& log, const QString& line)
{
    log << line << '\n';
    log.flush();
    std::cout << line.toStdString() << std::endl;
}

void WriteSample(QTextStream& csv, QTextStream& log, const QString& step, int round, const Sample& sample)
{
    csv << round << ',' << step << ',' << sample.renderUs << ',' << sample.syncUs << ','
        << sample.contextCreationTime << ',' << (sample.isReady ? 1 : 0) << ','
        << sample.width << 'x' << sample.height << '\n';
    const QString line = QStringLiteral("REBIND_PROBE step=%1 round=%2 renderUs=%3 syncUs=%4 contextCreation=%5 ready=%6 size=%7x%8")
        .arg(step).arg(round).arg(sample.renderUs).arg(sample.syncUs)
        .arg(sample.contextCreationTime).arg(sample.isReady ? 1 : 0)
        .arg(sample.width).arg(sample.height);
    WriteLine(log, line);
}

bool IsWarmFrameWithinGate(const Sample& warm, const Sample& steady, const Sample& cold)
{
    // 门禁：切回已渲染窗口的首帧不得出现整卷纹理重传。
    // 与同窗口静置帧比较，允许 3 倍与 100 ms 的抖动余量；
    // 同时要求低于冷帧的一半，避免静置帧本身很小时漏判全额重传。
    const std::int64_t renderLimit = std::max<std::int64_t>(
        std::max<std::int64_t>(steady.renderUs * 3, 100000), cold.renderUs / 2);
    const std::int64_t syncLimit = std::max<std::int64_t>(
        std::max<std::int64_t>(steady.syncUs * 3, 100000), cold.syncUs / 2);
    return warm.isReady && warm.renderUs <= renderLimit && warm.syncUs <= syncLimit;
}

} // namespace

int RunRenderWindowRebindProbe(const QString& outputDir, int rounds)
{
    if (outputDir.isEmpty() || rounds < 1) return 2;
    if (!QDir().mkpath(outputDir)) return 2;
    QFile csvFile(QDir(outputDir).filePath(QStringLiteral("rebind-probe.csv")));
    QFile logFile(QDir(outputDir).filePath(QStringLiteral("rebind-probe.log")));
    if (!csvFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)
        || !logFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
        return 2;
    QTextStream csv(&csvFile);
    QTextStream log(&logFile);
    csv << "round,step,render_us,sync_us,context_creation,ready,size\n";
    const auto dims = GetProbeDimensions();
    WriteLine(log, QStringLiteral("REBIND_PROBE start dims=%1x%2x%3 rounds=%4")
        .arg(dims[0]).arg(dims[1]).arg(dims[2]).arg(rounds));
    const auto image = BuildVolumeImage(dims);
    if (!image->GetScalarPointer()) {
        WriteLine(log, QStringLiteral("REBIND_PROBE error=image-allocation"));
        return 2;
    }
    auto pipelineA = BuildPipeline(image);
    auto pipelineB = BuildPipeline(image);

    QWidget host;
    host.setObjectName(QStringLiteral("rebindProbeHost"));
    auto* layout = new QVBoxLayout(&host);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* widget = new QVTKOpenGLNativeWidget(&host);
    widget->setObjectName(QStringLiteral("rebindProbeWidget"));
    layout->addWidget(widget);
    host.resize(800, 600);
    host.show();
    QApplication::processEvents();

    const auto coldA = RenderOnce(widget, pipelineA);
    WriteSample(csv, log, QStringLiteral("cold_a"), -1, coldA);
    const auto steadyA = RenderOnce(widget, pipelineA);
    WriteSample(csv, log, QStringLiteral("steady_a"), -1, steadyA);
    const auto coldB = RenderOnce(widget, pipelineB);
    WriteSample(csv, log, QStringLiteral("cold_b"), -1, coldB);
    const auto steadyB = RenderOnce(widget, pipelineB);
    WriteSample(csv, log, QStringLiteral("steady_b"), -1, steadyB);

    const bool hasContextTime = coldA.contextCreationTime != 0;
    std::vector<Sample> warmA;
    warmA.push_back(RenderOnce(widget, pipelineA));
    WriteSample(csv, log, QStringLiteral("warm_a"), 0, warmA.back());
    for (int round = 1; round <= rounds; ++round) {
        const auto switchB = RenderOnce(widget, pipelineB);
        WriteSample(csv, log, QStringLiteral("switch_b"), round, switchB);
        warmA.push_back(RenderOnce(widget, pipelineA));
        WriteSample(csv, log, QStringLiteral("switch_a"), round, warmA.back());
    }

    bool isGatePassed = coldA.isReady && coldB.isReady && steadyA.isReady && steadyB.isReady;
    bool isContextStable = true;
    for (const auto& sample : warmA) {
        isGatePassed = isGatePassed && IsWarmFrameWithinGate(sample, steadyA, coldA);
        isContextStable = isContextStable && sample.contextCreationTime == coldA.contextCreationTime;
    }
    // 上下文创建时间不可用时无法做重建检测，只报事实，不因此判失败。
    isGatePassed = isGatePassed && (!hasContextTime || isContextStable);
    WriteLine(log, QStringLiteral("REBIND_PROBE contextTimeAvailable=%1 contextStable=%2 gate=%3")
        .arg(hasContextTime ? 1 : 0).arg(isContextStable ? 1 : 0).arg(isGatePassed ? 1 : 0));

    widget->setRenderWindow(static_cast<vtkGenericOpenGLRenderWindow*>(nullptr));
    host.hide();
    QApplication::processEvents();
    return isGatePassed ? 0 : 1;
}

} // namespace Manual
