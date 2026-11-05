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
    // vtkTimeStamp 单调递增，是“最近一次上下文初始化时间”，不是窗口身份；
    // 只记录事实，不参与门禁。
    unsigned long contextInitTime = 0;
    // 可靠身份：VTK 窗口指针由探针持有；Qt 上下文与共享组在窗口重绑期间应保持不变。
    const void* renderWindow = nullptr;
    QOpenGLContext* qtContext = nullptr;
    QOpenGLContextGroup* shareGroup = nullptr;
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

vtkSmartPointer<vtkImageData> BuildVolumeImage(const std::array<int, 3>& dims, int scalarType,
    const QString& rawPath, QString& error)
{
    auto image = vtkSmartPointer<vtkImageData>::New();
    image->SetDimensions(dims[0], dims[1], dims[2]);
    image->SetSpacing(1.0, 1.0, 1.0);
    image->SetOrigin(0.0, 0.0, 0.0);
    image->AllocateScalars(scalarType, 1);
    auto* voxels = static_cast<unsigned char*>(image->GetScalarPointer());
    if (!voxels) { error = QStringLiteral("image-allocation"); return {}; }
    const std::uint64_t count = static_cast<std::uint64_t>(dims[0]) * dims[1] * dims[2];
    if (!rawPath.isEmpty()) {
        // 真实 RAW：调用方给出尺寸与类型；文件必须与体素字节数一致。
        QFile raw(rawPath);
        const qint64 expected = static_cast<qint64>(count) * image->GetScalarSize();
        if (!raw.open(QIODevice::ReadOnly) || raw.size() != expected) {
            error = QStringLiteral("raw-size-mismatch expected=%1 actual=%2")
                .arg(expected).arg(raw.size());
            return {};
        }
        qint64 read = 0;
        while (read < expected) {
            const qint64 chunk = raw.read(reinterpret_cast<char*>(voxels) + read, expected - read);
            if (chunk <= 0) { error = QStringLiteral("raw-read-failed"); return {}; }
            read += chunk;
        }
        return image;
    }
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
        const unsigned char value = radius <= 1.0 ? 220 : static_cast<unsigned char>(20 + ((index * 2654435761ULL) >> 24) % 40);
        if (image->GetScalarSize() == 1) {
            voxels[index] = value;
        } else if (image->GetScalarSize() == 2) {
            reinterpret_cast<unsigned short*>(voxels)[index] = static_cast<unsigned short>(value) * 257;
        } else {
            reinterpret_cast<float*>(voxels)[index] = static_cast<float>(value);
        }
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
    double range[2] = { 0.0, 255.0 };
    image->GetScalarRange(range);
    const double low = range[0];
    const double high = std::max(range[1], low + 1.0);
    const double mid = low + (high - low) * 0.35;
    vtkNew<vtkColorTransferFunction> color;
    color->AddRGBPoint(low, 0.05, 0.05, 0.05);
    color->AddRGBPoint(mid, 0.35, 0.35, 0.35);
    color->AddRGBPoint(high, 0.95, 0.95, 0.85);
    vtkNew<vtkPiecewiseFunction> opacity;
    opacity->AddPoint(low, 0.0);
    opacity->AddPoint(low + (high - low) * 0.15, 0.05);
    opacity->AddPoint(high, 0.65);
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
    sample.contextInitTime = pipeline.window->GetContextCreationTime();
    sample.renderWindow = pipeline.window.GetPointer();
    sample.qtContext = widget->context();
    sample.shareGroup = sample.qtContext ? sample.qtContext->shareGroup() : nullptr;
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
    const auto ptr = [](const void* value) {
        return QStringLiteral("0x") + QString::number(
            static_cast<qulonglong>(reinterpret_cast<quintptr>(value)), 16);
    };
    csv << round << ',' << step << ',' << sample.renderUs << ',' << sample.syncUs << ','
        << sample.contextInitTime << ',' << (sample.isReady ? 1 : 0) << ','
        << sample.width << 'x' << sample.height << ',' << ptr(sample.renderWindow) << ','
        << ptr(sample.qtContext) << ',' << ptr(sample.shareGroup) << '\n';
    const QString line = QStringLiteral("REBIND_PROBE step=%1 round=%2 renderUs=%3 syncUs=%4 contextInit=%5 ready=%6 size=%7x%8 renderWindow=%9 qtContext=%10 shareGroup=%11")
        .arg(step).arg(round).arg(sample.renderUs).arg(sample.syncUs)
        .arg(sample.contextInitTime).arg(sample.isReady ? 1 : 0)
        .arg(sample.width).arg(sample.height)
        .arg(ptr(sample.renderWindow)).arg(ptr(sample.qtContext)).arg(ptr(sample.shareGroup));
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
    csv << "round,step,render_us,sync_us,context_init,ready,size,render_window,qt_context,share_group\n";
    const auto dims = GetProbeDimensions();
    const QString rawPath = qEnvironmentVariable("MVVCVTK_REBIND_RAW");
    int scalarType = VTK_UNSIGNED_CHAR;
    const QByteArray typeName = qgetenv("MVVCVTK_REBIND_TYPE");
    if (typeName.compare("Float32", Qt::CaseInsensitive) == 0) scalarType = VTK_FLOAT;
    else if (typeName.compare("UInt16", Qt::CaseInsensitive) == 0) scalarType = VTK_UNSIGNED_SHORT;
    WriteLine(log, QStringLiteral("REBIND_PROBE start dims=%1x%2x%3 rounds=%4 source=%5 type=%6")
        .arg(dims[0]).arg(dims[1]).arg(dims[2]).arg(rounds)
        .arg(rawPath.isEmpty() ? QStringLiteral("synthetic") : rawPath)
        .arg(scalarType == VTK_FLOAT ? QStringLiteral("Float32")
            : scalarType == VTK_UNSIGNED_SHORT ? QStringLiteral("UInt16") : QStringLiteral("UInt8")));
    QString inputError;
    const auto image = BuildVolumeImage(dims, scalarType, rawPath, inputError);
    if (!image) {
        WriteLine(log, QStringLiteral("REBIND_PROBE error=%1").arg(inputError));
        return 2;
    }
    auto pipelineA = BuildPipeline(image.GetPointer());
    auto pipelineB = BuildPipeline(image.GetPointer());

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
    bool isContextInitChanged = false;
    bool isQtContextStable = true;
    bool isShareGroupStable = true;
    bool isRenderWindowStable = true;
    for (const auto& sample : warmA) {
        isGatePassed = isGatePassed && IsWarmFrameWithinGate(sample, steadyA, coldA);
        isContextInitChanged = isContextInitChanged || sample.contextInitTime != coldA.contextInitTime;
        isQtContextStable = isQtContextStable && sample.qtContext == coldA.qtContext;
        isShareGroupStable = isShareGroupStable && sample.shareGroup == coldA.shareGroup;
        isRenderWindowStable = isRenderWindowStable && sample.renderWindow == coldA.renderWindow;
    }
    // GetContextCreationTime 是 vtkTimeStamp（单调递增的最近初始化时间），只记录事实；
    // 门禁仅使用首帧耗时。Qt 上下文/共享组/VTK 窗口指针的稳定性作为可靠身份证据记录。
    WriteLine(log, QStringLiteral("REBIND_PROBE contextInitChanged=%1 qtContextStable=%2 shareGroupStable=%3 renderWindowStable=%4 gate=%5")
        .arg(isContextInitChanged ? 1 : 0).arg(isQtContextStable ? 1 : 0)
        .arg(isShareGroupStable ? 1 : 0).arg(isRenderWindowStable ? 1 : 0)
        .arg(isGatePassed ? 1 : 0));

    widget->setRenderWindow(static_cast<vtkGenericOpenGLRenderWindow*>(nullptr));
    host.hide();
    QApplication::processEvents();
    return isGatePassed ? 0 : 1;
}

} // namespace Manual
