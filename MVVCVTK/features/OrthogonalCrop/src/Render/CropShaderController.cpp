#include "Render/CropShaderController.h"

#include "Algorithms/CropAlgorithm.h"
#include "Render/Internal/RenderEffectStateInternal.h"

#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkObject.h>
#include <vtkImageData.h>
#include <vtkMatrix3x3.h>
#include <vtkMatrix4x4.h>
#include <vtkGPUVolumeRayCastMapper.h>
#include <vtkOpenGLPolyDataMapper.h>
#include <vtkOpenGLVertexBufferObject.h>
#include <vtkOpenGLVertexBufferObjectGroup.h>
#include <vtkPolyData.h>
#include <cmath>
#include <vtkOpenGLRenderWindow.h>
#include <vtkOpenGLShaderCache.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkShader.h>
#include <vtkShaderProgram.h>
#include <vtkShaderProperty.h>
#include <vtkSmartPointer.h>
#include <vtkTextureObject.h>
#include <vtkType.h>
#include <vtkWeakPointer.h>
#ifndef GLAD_API_CALL_EXPORT
#define GLAD_API_CALL_EXPORT
#endif
#include <vtk_glad.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace {
constexpr const char* kPredicateCode = R"glsl(
bool mvvcvtkCropKept(vec3 pointMC)
{
  for (int cropIndex = 0; cropIndex < mvvcvtk_cropNodeCount; ++cropIndex) {
    int cropBase = cropIndex * 5;
    vec4 cropMeta = texelFetch(mvvcvtk_cropTable, cropBase, 0);
    bool cropInside = false;
    if (int(cropMeta.x + 0.5) == 0) {
      vec4 cropPoint = vec4(pointMC, 1.0);
      vec4 cropBox = vec4(
        dot(texelFetch(mvvcvtk_cropTable, cropBase + 1, 0), cropPoint),
        dot(texelFetch(mvvcvtk_cropTable, cropBase + 2, 0), cropPoint),
        dot(texelFetch(mvvcvtk_cropTable, cropBase + 3, 0), cropPoint),
        dot(texelFetch(mvvcvtk_cropTable, cropBase + 4, 0), cropPoint));
      cropInside = all(lessThanEqual(abs(cropBox.xyz), vec3(1.000001)));
    } else if (int(cropMeta.x + 0.5) == 1) {
      vec3 cropCenter = texelFetch(mvvcvtk_cropTable, cropBase + 1, 0).xyz;
      vec3 cropNormal = texelFetch(mvvcvtk_cropTable, cropBase + 2, 0).xyz;
      cropInside = dot(pointMC - cropCenter, cropNormal) > 0.0;
    } else {
      vec4 cropCenterRadius = texelFetch(mvvcvtk_cropTable, cropBase + 1, 0);
      vec3 cropOffset = pointMC - cropCenterRadius.xyz;
      bool cropCap = true;
      if (int(cropMeta.x + 0.5) == 2) {
        vec4 cropAxisHeight = texelFetch(mvvcvtk_cropTable, cropBase + 2, 0);
        float cropAxial = dot(cropOffset, cropAxisHeight.xyz);
        cropOffset -= cropAxial * cropAxisHeight.xyz;
        cropCap = abs(cropAxial) <= cropAxisHeight.w;
      }
      cropInside = cropCap && dot(cropOffset, cropOffset) <= cropCenterRadius.w * cropCenterRadius.w;
    }
    bool cropKept = int(cropMeta.y + 0.5) == 0 ? cropInside : !cropInside;
    if (!cropKept) { return false; }
  }
  return true;
}
)glsl";

std::string GetPolyDec(const char* marker, const bool hasMatrix)
{
    std::string code(marker);
    code += "\nuniform sampler1D mvvcvtk_cropTable;\nuniform int mvvcvtk_cropNodeCount;\n";
    if (hasMatrix) {
        code += "uniform mat4 mvvcvtk_localToInput;\n";
    }
    code += "in vec3 mvvcvtk_cropPointMC;\n";
    code += kPredicateCode;
    return code;
}
}

namespace {
constexpr double FloatU=0x1p-24,DoubleU=0x1p-53;
constexpr double FloatFloor=std::numeric_limits<float>::min();
double Gamma(double count,double unit){return count*unit/(1-count*unit);}
bool ValidBounds(const CropBoundsDouble6Array& bounds) {
    for(int i=0;i<3;++i)if(!std::isfinite(bounds[i*2])||!std::isfinite(bounds[i*2+1])||bounds[i*2]>bounds[i*2+1])return false;
    return true;
}
bool Contains(const CropBoundsDouble6Array& bounds,const CropVectorDouble3Array& point) {
    for(int i=0;i<3;++i)if(!std::isfinite(point[i])||point[i]<bounds[i*2]||point[i]>bounds[i*2+1])return false;
    return true;
}
CropBoundsDouble6Array TransformBounds(const CropMatrixDouble16Array& matrix,const CropBoundsDouble6Array& bounds) {
    CropBoundsDouble6Array result{INFINITY,-INFINITY,INFINITY,-INFINITY,INFINITY,-INFINITY};
    for(int corner=0;corner<8;++corner)for(int row=0;row<3;++row) {
        double value=matrix[row*4+3];for(int col=0;col<3;++col)value+=matrix[row*4+col]*bounds[col*2+((corner>>col)&1)];
        result[row*2]=std::min(result[row*2],value);result[row*2+1]=std::max(result[row*2+1],value);
    }
    return result;
}
struct CoordinateFrame final {
    CropCoordinatePrecision precision;
    CropMatrixDouble16Array vertexToInput=CropAlgorithm::GetIdentityMatrix();
    CropBoundsDouble6Array bounds{};
};
CoordinateFrame GetCoordinateFrame(vtkObject* object,RenderTargetKind kind,const CropMatrixDouble16Array& localToInput) {
    CoordinateFrame result;result.vertexToInput=localToInput;
    if(kind==RenderTargetKind::Volume) {
        auto* mapper=vtkGPUVolumeRayCastMapper::SafeDownCast(object);
        auto* input=mapper?vtkImageData::SafeDownCast(mapper->GetInput()):nullptr;
        if(!input)return result;
        input->GetBounds(result.bounds.data());if(!ValidBounds(result.bounds))return result;
        const auto* extent=input->GetExtent();const auto* spacing=input->GetSpacing();const auto* origin=input->GetOrigin();
        const auto* direction=input->GetDirectionMatrix();if(!direction)return result;
        CropVectorDouble3Array maxIndex{},translation{},width{};
        for(int axis=0;axis<3;++axis) {
            if(!std::isfinite(spacing[axis])||spacing[axis]<=0||!std::isfinite(origin[axis]))return result;
            maxIndex[axis]=std::max(std::abs(double(extent[axis*2])),std::abs(double(extent[axis*2+1])))+1;
        }
        for(int row=0;row<3;++row) {
            translation[row]=std::abs(origin[row]);
            for(int col=0;col<3;++col)translation[row]+=std::abs(direction->GetElement(row,col))*spacing[col]*maxIndex[col];
            translation[row]*=1+Gamma(16,DoubleU);
        }
        // VTK 9.4.2 uploads each block matrix AFTER UpdateShaderEvent. A
        // current-block read here would miss other blocks (and may be unsorted).
        // Bound every block: each width is at most the full extent width;
        // every block origin is within the input's physical-coordinate envelope.
        // The 32 binary64 steps cover bounds/reciprocal/matrix construction;
        // 16 binary32 steps cover coefficient/sample rounding and the 4-term dot.
        for(int axis=0;axis<3;++axis)width[axis]=spacing[axis]*(double(extent[axis*2+1])-extent[axis*2]+1)
            +Gamma(32,DoubleU)*(2*translation[axis]+2*spacing[axis]*maxIndex[axis]);
        for(int row=0;row<3;++row) {
            double magnitude=translation[row];
            for(int col=0;col<3;++col)magnitude+=std::abs(direction->GetElement(row,col))*width[col];
            if(!std::isfinite(magnitude)||magnitude>std::numeric_limits<float>::max())return result;
            result.precision.inputError[row]=std::nextafter(
                (Gamma(16,FloatU)+Gamma(64,DoubleU))*magnitude+FloatFloor*(16+magnitude),INFINITY);
            if(!std::isfinite(result.precision.inputError[row]))return result;
        }
        result.precision.isAvailable=true;return result;
    }
    auto* mapper=vtkOpenGLPolyDataMapper::SafeDownCast(object);auto* input=mapper?mapper->GetInput():nullptr;
    if(!input||!input->GetNumberOfPoints()||!mapper->GetVBOs())return result;
    auto* vertices=mapper->GetVBOs()->GetVBO("vertexMC");if(!vertices)return result;
    CropBoundsDouble6Array sourceBounds{},bufferBounds{};input->GetBounds(sourceBounds.data());if(!ValidBounds(sourceBounds))return result;
    CropVectorDouble3Array bufferError{},sourceMagnitude{};
    auto undo=CropAlgorithm::GetIdentityMatrix();
    for(int axis=0;axis<3;++axis) {
        double shift=0,scale=1;
        if(vertices->GetCoordShiftAndScaleEnabled()) {
            if(vertices->GetShift().size()!=3||vertices->GetScale().size()!=3)return result;
            shift=vertices->GetShift()[axis];scale=vertices->GetScale()[axis];
        }
        if(!std::isfinite(shift)||!std::isfinite(scale)||scale==0)return result;
        undo[axis*4+axis]=1/scale;undo[axis*4+3]=shift;
        const double a=(sourceBounds[axis*2]-shift)*scale,b=(sourceBounds[axis*2+1]-shift)*scale;
        bufferBounds[axis*2]=std::min(a,b);bufferBounds[axis*2+1]=std::max(a,b);
        sourceMagnitude[axis]=std::max(std::abs(sourceBounds[axis*2]),std::abs(sourceBounds[axis*2+1]));
        const double maximum=std::max(std::abs(a),std::abs(b));
        bufferError[axis]=Gamma(4,DoubleU)*(sourceMagnitude[axis]+std::abs(shift))*std::abs(scale)+FloatU*maximum+FloatFloor;
    }
    vtkMatrix4x4::Multiply4x4(localToInput.data(),undo.data(),result.vertexToInput.data());
    const auto transformed=CropGeometry::GetAffineFloatErrorOnBounds(result.vertexToInput,bufferBounds,bufferError);
    if(!transformed)return result;
    result.bounds=TransformBounds(localToInput,sourceBounds);if(!ValidBounds(result.bounds))return result;
    for(int row=0;row<3;++row) {
        double conditioning=std::abs(localToInput[row*4+3])+std::abs(result.vertexToInput[row*4+3]);
        for(int col=0;col<3;++col)conditioning+=std::abs(localToInput[row*4+col])*sourceMagnitude[col]
            +std::abs(result.vertexToInput[row*4+col])*std::max(std::abs(bufferBounds[col*2]),std::abs(bufferBounds[col*2+1]));
        const double magnitude=std::max(std::abs(result.bounds[row*2]),std::abs(result.bounds[row*2+1]));
        // Positive perspective interpolation weights: include their normalization,
        // three weighted terms, output rounding and FTZ (32 binary32 operations).
        result.precision.inputError[row]=std::nextafter((*transformed)[row]+Gamma(32,DoubleU)*conditioning
            +Gamma(32,FloatU)*(magnitude+(*transformed)[row])+32*FloatFloor,INFINITY);
        if(!std::isfinite(result.precision.inputError[row]))return result;
    }
    result.precision.isAvailable=true;return result;
}
bool GetPrecisionValid(const CropShaderPayload& payload,const CoordinateFrame& coordinates) {
    if(!payload.nodeCount)return true;
    if(!coordinates.precision.isAvailable||!payload.predicateTable)return false;
    CropVectorDouble3Array domainCenter{},domainError{};
    for(int axis=0;axis<3;++axis) {
        domainCenter[axis]=coordinates.bounds[axis*2]*0.5+coordinates.bounds[axis*2+1]*0.5;
        domainError[axis]=std::nextafter(std::max(std::abs(coordinates.bounds[axis*2]-domainCenter[axis]),
            std::abs(coordinates.bounds[axis*2+1]-domainCenter[axis]))+coordinates.precision.inputError[axis],INFINITY);
    }
    for(std::size_t index=0;index<payload.nodeCount;++index) {
        const auto& geometry=payload.predicateTable->geometry[index];
        // Domain interval checks arithmetic range, not uniform sign: surfaces
        // legitimately cross the boundary band. Point queries certify signs.
        if(geometry.GetFloatBounds(domainCenter,domainError).classification==CropPointClassification::PrecisionNotMet)return false;
        for(int corner=0;corner<8;++corner) {
            CropVectorDouble3Array point{};for(int axis=0;axis<3;++axis)point[axis]=coordinates.bounds[axis*2+((corner>>axis)&1)];
            const auto classification=geometry.GetFloatBounds(point,coordinates.precision.inputError).classification;
            if(classification==CropPointClassification::PrecisionNotMet)return false;
        }
        const auto& operation=geometry.GetOperation();CropVectorDouble3Array center{};
        // A valid plane may coincide with an entire 2-D slice. Its samples are
        // then BoundaryBand, not an unrepresentable geometry. Range/encoding
        // checks still apply; point diagnostics retain their uncertainty.
        if(operation.geometryType==CropShape::Plane)continue;
        if(operation.geometryType==CropShape::Box)center={operation.boxToInputModelMatrix[3],operation.boxToInputModelMatrix[7],operation.boxToInputModelMatrix[11]};
        else center=operation.centerInInputModel;
        if(Contains(coordinates.bounds,center)) {
            const auto classification=geometry.GetFloatBounds(center,coordinates.precision.inputError).classification;
            if(classification==CropPointClassification::BoundaryBand||classification==CropPointClassification::PrecisionNotMet)return false;
        }
    }
    return true;
}
}

class CropShaderController::Impl final {
public:
    struct Resource final {
        CropShaderPayload payload;
        vtkSmartPointer<vtkTextureObject> texture;
    };

    explicit Impl(const RenderTargetKind targetKind)
        : m_targetKind(targetKind)
    {
        m_localToInput = {
            1.0, 0.0, 0.0, 0.0,
            0.0, 1.0, 0.0, 0.0,
            0.0, 0.0, 1.0, 0.0,
            0.0, 0.0, 0.0, 1.0
        };
    }

    ~Impl()
    {
        if (m_mapper && m_observerTag != 0) {
            m_mapper->RemoveObserver(m_observerTag);
        }
        if (auto* context = m_context.GetPointer()) {
            context->MakeCurrent();
            if (m_active.texture) {
                m_active.texture->ReleaseGraphicsResources(context);
            }
            if (m_previous.texture
                && m_previous.texture != m_active.texture) {
                m_previous.texture->ReleaseGraphicsResources(context);
            }
            if (m_staged.texture && m_staged.texture != m_active.texture) {
                m_staged.texture->ReleaseGraphicsResources(context);
            }
            ClearDeferred(context);
        }
    }

    bool SetShaderTarget(vtkObject* mapper, vtkShaderProperty* shaderProperty);
    bool SetCropParams(CropShaderPayload payload);
    struct FrameState final {
        std::uint64_t frameId=0,revision=0,generation=0;
        CropNodeId nodeId=0;
        std::size_t pending=0;
        bool conflict=false;
        CropShaderPayload presented;
        CropCoordinatePrecision precision;
        CropBoundsDouble6Array bounds{};
    };
    RenderEffectState GetState() const {
        auto state=m_state;state.renderedRevision=m_frameState->conflict?0:m_frameState->revision;
        state.isRenderPending=m_frameState->pending!=0;
        return state;
    }
    CropNodeId GetRenderedNode() const {return m_frameState->conflict?0:m_frameState->nodeId;}
    bool GetPointVisible(RenderInputStamp input,const std::array<double,3>& point) const {
        if(m_frameState->conflict)return false;
        const auto& shown=m_frameState->presented;
        if(!shown.revision)return m_active.payload.revision==0;
        if(shown.sourceStamp!=input)return false;
        if(!shown.predicateTable||shown.nodeCount>shown.predicateTable->geometry.size())return false;
        return std::all_of(shown.predicateTable->geometry.begin(),shown.predicateTable->geometry.begin()+shown.nodeCount,
            [&](const auto& geometry){return geometry.GetKept(point);});
    }
    CropCoordinatePrecision GetCoordinatePrecision() const {return m_frameState->conflict?CropCoordinatePrecision{}:m_frameState->precision;}
    CropPreviewPrecision GetPreviewPrecision(const std::vector<CropVectorDouble3Array>& points) const;
    void SetFrameCompletionQueue(std::function<bool(std::function<void(RenderFrameOutcome)>)> queue){m_frameQueue=std::move(queue);}
    bool SetCropCommit(std::uint64_t revision);
    bool GetCropCommitReady(std::uint64_t revision) const;
    bool SetCropComplete(std::uint64_t revision);
    bool ClearCropCommit(std::uint64_t revision);
    bool ClearCropStage(std::uint64_t revision);
    bool ClearCropParams();
    bool SetLocalToInput(const std::array<double, 16>& localToInput);
    bool StartRender(vtkRenderer* renderer,bool isCurrent);
    bool StopRender();

private:
    static void OnShader(vtkObject*, unsigned long, void* clientData, void* callData);
    bool SetProgram(vtkShaderProgram* program,bool isShaderEvent=false);
    bool BuildTexture(vtkOpenGLRenderWindow* context);
    void ClearDeferred(vtkOpenGLRenderWindow* context);

    std::shared_ptr<FrameState> m_frameState=std::make_shared<FrameState>();
    std::function<bool(std::function<void(RenderFrameOutcome)>)> m_frameQueue;
    CropShaderPayload m_drawPayload;
    CoordinateFrame m_drawCoordinates;
    std::uint64_t m_precisionRevision=0;
    CropVectorDouble3Array m_provedError{};
    CropBoundsDouble6Array m_provedBounds{};
    bool m_precisionValid=false;
    std::uint64_t m_drawRevision=0;
    CropNodeId m_drawNode=0;
    bool m_drawValid=false,m_drawIsCurrent=false;
    bool m_drawFailed=false,m_drawCoordinatesIncomplete=false;
    RenderTargetKind m_targetKind;
    RenderEffectState m_state;
    Resource m_previous;
    Resource m_active;
    Resource m_staged;
    std::uint64_t m_commitRevision = 0;
    std::array<double, 16> m_localToInput = {};
    vtkWeakPointer<vtkObject> m_mapper;
    unsigned long m_observerTag = 0;
    vtkSmartPointer<vtkCallbackCommand> m_observer;
    vtkWeakPointer<vtkOpenGLRenderWindow> m_context;
    vtkWeakPointer<vtkShaderProgram> m_program;
    std::vector<vtkSmartPointer<vtkTextureObject>> m_deferred;
    vtkSmartPointer<vtkTextureObject> m_boundTexture;
    bool m_isActive = false;
    bool m_hasProgramSync = false;
    int m_stageRenderCount = 0;
};

bool CropShaderController::Impl::SetShaderTarget(
    vtkObject* mapper,
    vtkShaderProperty* shaderProperty)
{
    if (!mapper || !shaderProperty || m_mapper) {
        return false;
    }

    if (m_targetKind == RenderTargetKind::Volume) {
        const std::string declarations = std::string("//VTK::Cropping::Dec\n")
            + "uniform sampler1D mvvcvtk_cropTable;\nuniform int mvvcvtk_cropNodeCount;\n"
            + kPredicateCode;
        const std::string implementation =
            "//VTK::Cropping::Impl\n"
            "vec3 mvvcvtk_cropPointMC = (in_textureDatasetMatrix[0] * vec4(g_dataPos, 1.0)).xyz;\n"
            "if (!mvvcvtkCropKept(mvvcvtk_cropPointMC)) { g_skip = true; }\n";
        shaderProperty->AddFragmentShaderReplacement(
            "//VTK::Cropping::Dec", true, declarations, false);
        shaderProperty->AddFragmentShaderReplacement(
            "//VTK::Cropping::Impl", true, implementation, false);
    }
    else {
        const bool hasMatrix = true;
        std::string vertexDec = "//VTK::PositionVC::Dec\nout vec3 mvvcvtk_cropPointMC;\n";
        if (hasMatrix) {
            vertexDec += "uniform mat4 mvvcvtk_localToInput;\n";
        }
        const std::string vertexImpl = hasMatrix
            ? "//VTK::PositionVC::Impl\nmvvcvtk_cropPointMC = (mvvcvtk_localToInput * vertexMC).xyz;\n"
            : "//VTK::PositionVC::Impl\nmvvcvtk_cropPointMC = vertexMC.xyz;\n";
        const std::string fragmentDec = GetPolyDec("//VTK::PositionVC::Dec", false);
        // 深度剥离的初始化阶段会在 Color 之前返回；裁切必须位于它之前，
        // 同时保留 UniformFlow 中的导数计算先执行，避免 discard 破坏导数。
        const std::string fragmentImpl =
            "//VTK::UniformFlow::Impl\n"
            "if (!mvvcvtkCropKept(mvvcvtk_cropPointMC)) { discard; }\n";
        shaderProperty->AddVertexShaderReplacement(
            "//VTK::PositionVC::Dec", true, vertexDec, false);
        shaderProperty->AddVertexShaderReplacement(
            "//VTK::PositionVC::Impl", true, vertexImpl, false);
        shaderProperty->AddFragmentShaderReplacement(
            "//VTK::PositionVC::Dec", true, fragmentDec, false);
        shaderProperty->AddFragmentShaderReplacement(
            "//VTK::UniformFlow::Impl", true, fragmentImpl, false);
    }

    m_observer = vtkSmartPointer<vtkCallbackCommand>::New();
    m_observer->SetClientData(this);
    m_observer->SetCallback(&Impl::OnShader);
    m_observerTag = mapper->AddObserver(vtkCommand::UpdateShaderEvent, m_observer);
    m_mapper = mapper;
    return m_observerTag != 0;
}

bool CropShaderController::Impl::SetCropParams(CropShaderPayload payload)
{
    if (payload.revision == 0
        || !GetDataRevisionRefValid(payload.sourceStamp.dataRevision)
        || !payload.predicateTable
        || !CropAlgorithm::GetTableValid(*payload.predicateTable,payload.nodeCount)
        || payload.nodeCount > payload.predicateTable->operationCount
        || payload.predicateTable->rgbaValues.size()
            != payload.predicateTable->operationCount
                * CropAlgorithm::GetTexelCount() * 4
        || m_commitRevision != 0
        || payload.revision <= m_active.payload.revision
        || payload.revision <= m_staged.payload.revision) {
        return false;
    }

    m_staged = {};
    m_staged.payload = std::move(payload);
    // 新绑定或既有 Root 均无裁切谓词，不依赖空等值面永远不会触发的着色器事件。
    // Ready 只表示效果准备完成；已呈现节点仍只能由真实帧完成通知更新。
    m_state.status = m_staged.payload.nodeCount==0 && m_active.payload.nodeCount==0
        ? RenderEffectStatus::Ready : RenderEffectStatus::Staged;
    m_state.failureReason = RenderEffectFailure::None;
    m_state.stagedRevision = m_staged.payload.revision;
    m_state.message.clear();
    m_stageRenderCount = 0;
    return true;
}

bool CropShaderController::Impl::BuildTexture(vtkOpenGLRenderWindow* context)
{
    // Root 可在首帧前提交；首次实际绘制仍需独立中性纹理，避免 sampler 单元冲突。
    auto& resource=m_staged.payload.revision ? m_staged:m_active;
    if (resource.payload.revision == 0 || resource.texture) {
        return true;
    }
    if (!context
        || !vtkTextureObject::IsSupported(context, true, false, false)) {
        m_state.status = RenderEffectStatus::Failed;
        m_state.failureReason = RenderEffectFailure::ContextLost;
        m_state.message = "The render context cannot create float crop textures.";
        return false;
    }

    if (resource.payload.predicateTable == m_active.payload.predicateTable
        && m_active.texture) {
        resource.texture = m_active.texture;
        return true;
    }

    const auto& values = resource.payload.predicateTable->rgbaValues;
    // Root 的业务表为空；绑定一个中性 texel，仍每帧同步 nodeCount=0。
    // 不复用其它历史分支的业务表，也不让零宽纹理导致 Root 事务失败。
    const std::array<float,4> emptyTexel{};
    const std::size_t width = std::max(std::size_t{1},values.size() / 4);
    if (width > static_cast<std::size_t>(vtkTextureObject::GetMaximumTextureSize(context))) {
        m_state.status = RenderEffectStatus::Failed;
        m_state.failureReason = RenderEffectFailure::ResourceLimit;
        m_state.message = "The crop table exceeds the context texture-width limit.";
        return false;
    }

    auto texture = vtkSmartPointer<vtkTextureObject>::New();
    texture->SetContext(context);
    texture->SetInternalFormat(GL_RGBA32F);
    texture->SetFormat(GL_RGBA);
    texture->SetDataType(GL_FLOAT);
    texture->SetWrapS(vtkTextureObject::ClampToEdge);
    texture->SetMinificationFilter(vtkTextureObject::Nearest);
    texture->SetMagnificationFilter(vtkTextureObject::Nearest);
    // VTK 9.4 的上传 API 错误地把只读源声明为 void*；实现只读取该缓冲区。
    auto* uploadValues = const_cast<float*>(values.empty() ? emptyTexel.data() : values.data());
    if (!texture->Create1DFromRaw(
            static_cast<unsigned int>(width), 4, VTK_FLOAT, uploadValues)) {
        m_state.status = RenderEffectStatus::Failed;
        m_state.failureReason = RenderEffectFailure::TextureFailed;
        m_state.message = "The RGBA32F crop table upload failed.";
        return false;
    }
    resource.texture = std::move(texture);
    return true;
}

void CropShaderController::Impl::ClearDeferred(vtkOpenGLRenderWindow* context)
{
    for (auto& texture : m_deferred) {
        if (texture) {
            texture->ReleaseGraphicsResources(context);
        }
    }
    m_deferred.clear();
}

bool CropShaderController::Impl::StartRender(vtkRenderer* renderer,bool isCurrent)
{
    m_drawValid=false;m_drawIsCurrent=isCurrent;m_drawCoordinates={};
    m_drawFailed=false;m_drawCoordinatesIncomplete=false;
    auto* context = renderer
        ? vtkOpenGLRenderWindow::SafeDownCast(renderer->GetRenderWindow())
        : nullptr;
    if (!context) {
        if (m_staged.payload.revision != 0
            || m_active.payload.revision != 0) {
            m_state.status = RenderEffectStatus::Failed;
            m_state.failureReason = RenderEffectFailure::ContextLost;
            m_state.message = "No OpenGL render context is bound.";
        }
        return false;
    }
    if (m_context && m_context.GetPointer() != context) {
        m_state.status = RenderEffectStatus::Failed;
        m_state.failureReason = RenderEffectFailure::ContextLost;
        m_state.message = "A crop shader resource cannot migrate between OpenGL contexts.";
        return false;
    }
    context->MakeCurrent();
    m_hasProgramSync = false;
    m_context = context;
    ClearDeferred(context);
    (void)BuildTexture(context);
    // node 0 仍绑定 active table，确保既有 shader program 每帧都收到 nodeCount=0。
    // 若在这里把纹理解绑，部分 Volume mapper 不再产生 UpdateShaderEvent，旧的正数
    // uniform 会残留并继续丢弃全部采样点。
    m_boundTexture = m_active.texture
        ? m_active.texture
        : m_staged.texture;
    if (m_boundTexture) {
        m_boundTexture->Activate();
        m_isActive = true;
    }
    // UpdateShaderEvent 并非每帧触发；历史归零只改变 nodeCount，
    // 且会复用既有 table/program，因此必须主动刷新缓存 program 的 uniform。
    if (auto* program = m_program.GetPointer()) {
        auto* shaderCache = context->GetShaderCache();
        (void)SetProgram(shaderCache
                ? shaderCache->ReadyShaderProgram(program)
                : nullptr);
    }
    return true;
}

bool CropShaderController::Impl::StopRender()
{
    if(m_drawIsCurrent&&m_frameQueue) {
        const auto state=m_frameState;
        const std::weak_ptr<FrameState> weak=state;
        const auto revision=m_drawRevision,node=m_drawNode,generation=state->generation;
        const auto payload=m_drawPayload;const bool drawValid=m_drawValid&&!m_drawFailed;
        auto coordinates=m_drawCoordinates;
        coordinates.precision.isAvailable=coordinates.precision.isAvailable&&!m_drawCoordinatesIncomplete;
        bool queued=false;
        try {queued=m_frameQueue([weak,revision,node,generation,payload,drawValid,coordinates](RenderFrameOutcome frame) {
            const auto state=weak.lock();if(!state)return;
            if(state->pending)--state->pending;
            if(state->generation!=generation||!frame.isPresented||frame.frameId<state->frameId)return;
            if(!frame.isSucceeded||!drawValid) {
                state->frameId=frame.frameId;state->revision=0;state->nodeId=0;state->presented={};state->precision={};state->conflict=true;return;
            }
            if(frame.frameId==state->frameId&&(state->revision!=revision||state->nodeId!=node))state->conflict=true;
            else if(frame.frameId>state->frameId){state->frameId=frame.frameId;state->revision=revision;state->nodeId=node;state->conflict=false;state->presented=payload;state->precision=coordinates.precision;state->bounds=coordinates.bounds;}
            else if(frame.frameId==state->frameId) {
                state->precision.isAvailable=state->precision.isAvailable&&coordinates.precision.isAvailable;
                for(int axis=0;axis<3;++axis) {
                    state->precision.inputError[axis]=std::max(state->precision.inputError[axis],coordinates.precision.inputError[axis]);
                    state->bounds[axis*2]=std::min(state->bounds[axis*2],coordinates.bounds[axis*2]);
                    state->bounds[axis*2+1]=std::max(state->bounds[axis*2+1],coordinates.bounds[axis*2+1]);
                }
            }
        });}catch(...){}
        if(queued)++state->pending;
        else {
            // No completion can certify this frame. Revoke the old predicate
            // and exclude older pending callbacks from restoring it later.
            if(state->generation!=std::numeric_limits<std::uint64_t>::max())++state->generation;
            else state->frameId=std::numeric_limits<std::uint64_t>::max();
            state->revision=0;state->nodeId=0;state->presented={};state->precision={};state->conflict=true;
        }
    }
    m_drawValid=false;m_drawIsCurrent=false;
    if (m_isActive && m_boundTexture) {
        m_boundTexture->Deactivate();
    }
    m_boundTexture = nullptr;
    m_isActive = false;
    if (m_staged.payload.revision != 0
        && m_staged.texture
        && m_state.status == RenderEffectStatus::Staged
        && !m_hasProgramSync
        && ++m_stageRenderCount >= 2) {
        m_state.status = RenderEffectStatus::Failed;
        m_state.failureReason = RenderEffectFailure::CompileFailed;
        m_state.message = "The crop shader did not produce an UpdateShaderEvent.";
    }
    return true;
}

void CropShaderController::Impl::OnShader(
    vtkObject*, unsigned long, void* clientData, void* callData)
{
    auto* self = static_cast<Impl*>(clientData);
    (void)self->SetProgram(static_cast<vtkShaderProgram*>(callData),true);
}

bool CropShaderController::Impl::SetProgram(vtkShaderProgram* program,bool isShaderEvent)
{
    if (!program) {
        if(isShaderEvent)m_drawFailed=true;
        return false;
    }
    m_program = program;
    m_hasProgramSync = true;
    const auto coordinates=GetCoordinateFrame(m_mapper,m_targetKind,m_localToInput);
    const int nodeCount = m_isActive
        ? static_cast<int>(m_active.payload.nodeCount)
        : 0;

    // 先把谓词关闭；其余任一必需 uniform 更新失败时，本帧继续显示原图，
    // 不能让旧 nodeCount 搭配新矩阵或新纹理进入半提交状态。
    bool hasUniforms = program->SetUniformi(
        "mvvcvtk_cropNodeCount", 0);
    if (hasUniforms && m_isActive && m_boundTexture) {
        hasUniforms = program->SetUniformi(
            "mvvcvtk_cropTable", m_boundTexture->GetTextureUnit());
    }
    if (hasUniforms && m_targetKind != RenderTargetKind::Volume) {
        float localToInput[16] = {};
        // 矩阵按 VTK row-major 保存；glUniformMatrix4fv 的
        // transpose 参数固定为 false，因此上传前必须显式转成 column-major。
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                localToInput[column * 4 + row] = static_cast<float>(
                    coordinates.vertexToInput[row * 4 + column]);
            }
        }
        hasUniforms = program->SetUniformMatrix4x4(
            "mvvcvtk_localToInput", localToInput);
    }
    if (hasUniforms && nodeCount > 0) {
        hasUniforms = program->SetUniformi(
            "mvvcvtk_cropNodeCount", nodeCount);
    }
    if (!hasUniforms) {
        if(isShaderEvent)m_drawFailed=true;
        m_state.status = RenderEffectStatus::Failed;
        m_state.failureReason = RenderEffectFailure::CompileFailed;
        m_state.message = "The crop shader program is missing a required uniform.";
        return false;
    }

    m_drawValid=true;m_drawPayload=m_active.payload;m_drawRevision=m_active.payload.revision;m_drawNode=m_active.payload.nodeId;
    if(coordinates.precision.isAvailable) {
        if(!m_drawCoordinates.precision.isAvailable)m_drawCoordinates=coordinates;
        else for(int axis=0;axis<3;++axis) {
            m_drawCoordinates.precision.inputError[axis]=std::max(m_drawCoordinates.precision.inputError[axis],coordinates.precision.inputError[axis]);
            m_drawCoordinates.bounds[axis*2]=std::min(m_drawCoordinates.bounds[axis*2],coordinates.bounds[axis*2]);
            m_drawCoordinates.bounds[axis*2+1]=std::max(m_drawCoordinates.bounds[axis*2+1],coordinates.bounds[axis*2+1]);
        }
    } else if(isShaderEvent) {
        // A later successful event cannot certify an earlier unknown draw.
        // Cached-program sync before VBO creation is not itself a draw.
        m_drawCoordinatesIncomplete=true;
        if(m_active.payload.nodeCount)m_drawFailed=true;
    }
    if(isShaderEvent&&m_staged.payload.revision&&m_active.payload.nodeCount
        &&!GetPrecisionValid(m_active.payload,coordinates))m_drawFailed=true;
    if(m_staged.payload.revision&&!m_staged.texture&&m_state.status==RenderEffectStatus::Failed)return true;
    const auto& toValidate=m_staged.payload.revision?m_staged.payload:m_active.payload;
    if(toValidate.revision&&(coordinates.precision.isAvailable||isShaderEvent)) {
        bool covered=coordinates.precision.isAvailable&&m_precisionRevision==toValidate.revision&&m_provedBounds==coordinates.bounds;
        for(int axis=0;axis<3;++axis)covered=covered&&coordinates.precision.inputError[axis]<=m_provedError[axis];
        if(!covered) {
            m_precisionRevision=toValidate.revision;m_provedBounds=coordinates.bounds;m_provedError=coordinates.precision.inputError;
            m_precisionValid=GetPrecisionValid(toValidate,coordinates);
        }
        if(!m_precisionValid) {
            m_state.status=RenderEffectStatus::Failed;m_state.failureReason=RenderEffectFailure::PrecisionNotMet;
            m_state.message="Crop preview cannot resolve this geometry within its coordinate arithmetic error bound.";
            if(!m_staged.payload.revision){m_drawValid=false;if(isShaderEvent)m_drawFailed=true;}
            return false;
        }
    } else if(toValidate.nodeCount&&!coordinates.precision.isAvailable)return true;

    if (m_staged.payload.revision != 0
        && m_staged.texture
        && m_state.status == RenderEffectStatus::Staged) {
        m_state.status = RenderEffectStatus::Ready;
        m_state.failureReason = RenderEffectFailure::None;
        m_state.message.clear();
    }
    return true;
}

bool CropShaderController::Impl::SetCropCommit(const std::uint64_t revision)
{
    if (revision == 0
        || revision != m_staged.payload.revision
        || m_state.status != RenderEffectStatus::Ready) {
        return false;
    }
    m_previous = std::move(m_active);
    m_active = std::move(m_staged);
    m_staged = {};
    m_commitRevision = revision;
    m_state.status = RenderEffectStatus::Committed;
    m_state.activeRevision = revision;
    m_state.stagedRevision = 0;
    return true;
}

bool CropShaderController::Impl::GetCropCommitReady(
    const std::uint64_t revision) const
{
    return revision != 0 && revision == m_commitRevision;
}

bool CropShaderController::Impl::SetCropComplete(
    const std::uint64_t revision)
{
    if (!GetCropCommitReady(revision)) {
        return false;
    }
    if (m_previous.texture
        && m_previous.texture != m_active.texture) {
        m_deferred.push_back(m_previous.texture);
    }
    m_previous = {};
    m_commitRevision = 0;
    return true;
}

bool CropShaderController::Impl::ClearCropCommit(
    const std::uint64_t revision)
{
    if (revision == 0 || revision != m_commitRevision) {
        return false;
    }
    if (m_active.texture
        && m_active.texture != m_previous.texture) {
        m_deferred.push_back(m_active.texture);
    }
    m_active = std::move(m_previous);
    m_previous = {};
    m_commitRevision = 0;
    m_state.status = m_active.payload.revision == 0
        ? RenderEffectStatus::Idle
        : RenderEffectStatus::Committed;
    m_state.failureReason = RenderEffectFailure::None;
    m_state.activeRevision = m_active.payload.revision;
    m_state.stagedRevision = 0;
    m_state.message.clear();
    return true;
}

bool CropShaderController::Impl::ClearCropStage(const std::uint64_t revision)
{
    if (revision != 0 && revision == m_staged.payload.revision) {
        if (m_staged.texture && m_staged.texture != m_active.texture) {
            m_deferred.push_back(m_staged.texture);
        }
        m_staged = {};
        m_state.stagedRevision = 0;
        m_state.status = m_active.payload.revision == 0
            ? RenderEffectStatus::Idle
            : RenderEffectStatus::Committed;
        m_state.failureReason = RenderEffectFailure::None;
        m_state.message.clear();
    }
    return true;
}

bool CropShaderController::Impl::ClearCropParams()
{
    // Old frames keep their resource holds, but cannot label a new input as rendered.
    if(m_frameState->generation==std::numeric_limits<std::uint64_t>::max())return false;
    ++m_frameState->generation;m_frameState->presented={};m_frameState->precision={};m_precisionRevision=0;m_drawPayload={};m_frameState->frameId=0;m_frameState->revision=0;m_frameState->nodeId=0;m_frameState->conflict=false;
    m_drawValid=false;
    if (m_previous.texture
        && m_previous.texture != m_active.texture
        && m_previous.texture != m_staged.texture) {
        m_deferred.push_back(m_previous.texture);
    }
    if (m_active.texture) {
        m_deferred.push_back(m_active.texture);
    }
    if (m_staged.texture && m_staged.texture != m_active.texture) {
        m_deferred.push_back(m_staged.texture);
    }
    m_previous = {};
    m_active = {};
    m_staged = {};
    m_commitRevision = 0;
    m_state = {};
    return true;
}

bool CropShaderController::Impl::SetLocalToInput(
    const std::array<double, 16>& localToInput)
{
    m_localToInput = localToInput;
    return true;
}

CropShaderController::CropShaderController(const RenderTargetKind targetKind)
    : m_impl(std::make_unique<Impl>(targetKind))
{
}

CropShaderController::~CropShaderController() = default;

bool CropShaderController::SetShaderTarget(vtkObject* mapper, vtkShaderProperty* shaderProperty)
{
    return m_impl->SetShaderTarget(mapper, shaderProperty);
}

bool CropShaderController::SetCropParams(CropShaderPayload payload)
{
    return m_impl->SetCropParams(std::move(payload));
}

RenderEffectState CropShaderController::GetState() const { return m_impl->GetState(); }
bool CropShaderController::SetCropCommit(const std::uint64_t revision) { return m_impl->SetCropCommit(revision); }
bool CropShaderController::GetCropCommitReady(const std::uint64_t revision) const { return m_impl->GetCropCommitReady(revision); }
bool CropShaderController::SetCropComplete(const std::uint64_t revision) { return m_impl->SetCropComplete(revision); }
bool CropShaderController::ClearCropCommit(const std::uint64_t revision) { return m_impl->ClearCropCommit(revision); }
bool CropShaderController::ClearCropStage(const std::uint64_t revision) { return m_impl->ClearCropStage(revision); }
bool CropShaderController::ClearCropParams() { return m_impl->ClearCropParams(); }
bool CropShaderController::SetLocalToInput(const std::array<double, 16>& matrix) { return m_impl->SetLocalToInput(matrix); }
void CropShaderController::SetFrameCompletionQueue(std::function<bool(std::function<void(RenderFrameOutcome)>)> queue){m_impl->SetFrameCompletionQueue(std::move(queue));}
CropNodeId CropShaderController::GetRenderedNode() const{return m_impl->GetRenderedNode();}
bool CropShaderController::StartRender(vtkRenderer* renderer,bool isCurrent) { return m_impl->StartRender(renderer,isCurrent); }
bool CropShaderController::StopRender() { return m_impl->StopRender(); }

namespace {
RenderInternal::EffectStatus GetInternalStatus(
    const RenderEffectStatus status) noexcept
{
    switch (status) {
    case RenderEffectStatus::Idle: return RenderInternal::EffectStatus::Idle;
    case RenderEffectStatus::Staged: return RenderInternal::EffectStatus::Staged;
    case RenderEffectStatus::Ready: return RenderInternal::EffectStatus::Ready;
    case RenderEffectStatus::Failed: return RenderInternal::EffectStatus::Failed;
    case RenderEffectStatus::Committed: return RenderInternal::EffectStatus::Committed;
    }
    return RenderInternal::EffectStatus::Idle;
}

RenderInternal::EffectState ToEffectStateInternal(const RenderEffectState& state)
{
    RenderInternal::EffectState result;
    result.status = GetInternalStatus(state.status);
    result.failureReason = state.failureReason;
    result.message = state.message;
    result.stagedRevision = state.stagedRevision;
    result.activeRevision = state.activeRevision;
    result.renderedRevision = state.renderedRevision;
    result.isRenderPending = state.isRenderPending;
    return result;
}

class CropEffectBinding final
    : public RenderEffectBinding
    , public RenderInternal::EffectStateProvider {
public:
    CropEffectBinding(
        const RenderEffectTarget& target,
        const RenderBindingUse bindingUse,
        std::shared_ptr<RenderInternal::FrameCompletionPort> completion = {})
        : m_controller(target.targetKind)
        , m_inputStamp(target.inputStamp)
        , m_bindingUse(bindingUse)
        , m_completion(std::move(completion))
    {
        if (m_completion) {
            m_controller.SetFrameCompletionQueue(
                [completion = m_completion](
                    std::function<void(RenderFrameOutcome)> callback) {
                    if (!callback) return false;
                    return completion->Queue(
                        [callback = std::move(callback)](
                            RenderInternal::FrameOutcome outcome) {
                            callback(RenderFrameOutcome{ outcome.frameId,
                                outcome.isSucceeded, outcome.isPresented });
                        });
                });
        }
        else {
            m_controller.SetFrameCompletionQueue(target.queueFrameCompletion);
        }
        m_isTargetReady = m_controller.SetShaderTarget(
            target.mapper, target.shaderProperty);
        m_isTargetReady = m_isTargetReady
            && m_controller.SetLocalToInput(
                target.localToInput);
    }

    ~CropEffectBinding() override
    {
        // Binding teardown only: normal per-frame OnRenderStop must not retire.
        if (m_completion) m_completion->BeginRetire();
    }

    bool GetTargetReady() const { return m_isTargetReady; }
    CropNodeId GetRenderedNode() const {return m_controller.GetRenderedNode();}

    RenderInternal::EffectState GetEffectStateInternal() const override
    {
        return ToEffectStateInternal(m_controller.GetState());
    }

    bool SetCropParams(CropShaderPayload payload)
    {
        if (!m_isTargetReady
            || payload.sourceStamp != m_inputStamp) {
            return false;
        }
        m_replayRevision = 0;
        return m_controller.SetCropParams(std::move(payload));
    }

    bool SetCommittedReplay(CropShaderPayload payload)
    {
        const auto revision = payload.revision;
        if (!SetCropParams(std::move(payload))) {
            return false;
        }
        m_replayRevision = revision;
        return true;
    }

    RenderInputStamp GetInputStamp() const override
    {
        return m_inputStamp;
    }

    RenderBindingUse GetBindingUse() const override
    {
        return m_bindingUse;
    }

    RenderEffectState GetEffectState() const override
    {
        return m_controller.GetState();
    }

    bool SetBindingUse(const RenderBindingUse bindingUse) override
    {
        if (m_bindingUse == bindingUse) {
            return true;
        }
        if (m_controller.GetState().status == RenderEffectStatus::Staged) {
            return false;
        }
        m_bindingUse = bindingUse;
        return true;
    }

    bool SetEffectCommit(const std::uint64_t revision) override
    {
        if (!SetCropCommit(revision)) {
            return false;
        }
        if (SetCropComplete(revision)) {
            return true;
        }
        (void)ClearCropCommit(revision);
        return false;
    }

    bool SetCropCommit(const std::uint64_t revision)
    {
        m_replayRevision = 0;
        return m_controller.SetCropCommit(revision);
    }

    bool GetCropCommitReady(const std::uint64_t revision) const
    {
        return m_controller.GetCropCommitReady(revision);
    }

    bool SetCropComplete(const std::uint64_t revision)
    {
        return m_controller.SetCropComplete(revision);
    }

    bool ClearCropCommit(const std::uint64_t revision)
    {
        return m_controller.ClearCropCommit(revision);
    }

    bool ClearEffectStage(const std::uint64_t revision) override
    {
        if (revision == m_replayRevision) {
            m_replayRevision = 0;
        }
        return m_controller.ClearCropStage(revision);
    }

    bool ResetEffect() override
    {
        m_replayRevision = 0;
        return m_controller.ClearCropParams();
    }

    bool SetLocalToInput(
        const std::array<double, 16>& localToInput) override
    {
        return m_controller.SetLocalToInput(localToInput);
    }

    bool SetRenderInput(const RenderInputStamp inputStamp) override
    {
        if (inputStamp == m_inputStamp) {
            return true;
        }
        if (!ResetEffect()) {
            return false;
        }
        m_inputStamp = inputStamp;
        return true;
    }

    bool GetPointVisible(RenderInputStamp input,const std::array<double,3>& point) const {
        return input==m_inputStamp&&m_controller.GetPointVisible(input,point);
    }

    CropCoordinatePrecision GetCoordinatePrecision() const {return m_controller.GetCoordinatePrecision();}
    CropPreviewPrecision GetPreviewPrecision(const std::vector<CropVectorDouble3Array>& points) const {return m_controller.GetPreviewPrecision(points);}

    bool OnRenderStart(vtkRenderer* renderer) override
    {
        const bool started = m_controller.StartRender(
            renderer,m_bindingUse==RenderBindingUse::Current);
        // Context retirement point: a lost/changed GL context closes the port;
        // the normal per-frame OnRenderStop deliberately does not.
        if (!started && m_completion
            && m_controller.GetState().failureReason == RenderEffectFailure::ContextLost) {
            m_completion->BeginRetire();
        }
        return started;
    }

    bool OnRenderStop() override
    {
        if (!m_controller.StopRender()) {
            return false;
        }
        const auto state = m_controller.GetState();
        if (m_replayRevision != 0
            && state.status == RenderEffectStatus::Ready
            && state.stagedRevision == m_replayRevision) {
            const auto revision = m_replayRevision;
            m_replayRevision = 0;
            return SetEffectCommit(revision);
        }
        return true;
    }

private:
    CropShaderController m_controller;
    RenderInputStamp m_inputStamp;
    RenderBindingUse m_bindingUse = RenderBindingUse::Current;
    std::shared_ptr<RenderInternal::FrameCompletionPort> m_completion;
    std::uint64_t m_replayRevision = 0;
    bool m_isTargetReady = false;
};
}

class CropShaderEffect::Impl final {
public:
    bool SetCropParams(CropShaderPayload payload);
    RenderEffectState GetState() const;
    bool StartCropCommit(std::uint64_t revision);
    bool GetCropCommitReady(std::uint64_t revision) const;
    bool SetCropCommit(std::uint64_t revision);
    bool SetCropComplete(std::uint64_t revision);
    bool ClearCropCommit(std::uint64_t revision);
    bool ClearCropStage(std::uint64_t revision);
    bool ClearCropParams();
    CropNodeId GetRenderedNode() const;
    bool GetHasCurrentBindingsForInput(RenderInputStamp input) const;
    bool GetStageReplaced() const;
    CropCoordinatePrecision GetCoordinatePrecision() const;
    CropPreviewPrecision GetPreviewPrecision(const std::vector<CropVectorDouble3Array>& points) const;
    bool GetPointVisible(RenderInputStamp input,const std::array<double,3>& point) const;
    bool SetSourcePreview(CropShaderPayload payload);
    void SetSourcePreviewComplete(std::uint64_t revision) noexcept;
    void ClearSourcePreview(std::uint64_t revision) noexcept;
    std::shared_ptr<RenderEffectBinding> BuildEffectBinding(
        const RenderEffectTarget& target,
        RenderBindingUse bindingUse,
        std::shared_ptr<RenderInternal::FrameCompletionPort> completion = {});

private:
    std::vector<std::shared_ptr<CropEffectBinding>> GetBindings() const;
    std::vector<std::shared_ptr<CropEffectBinding>>
        GetCurrentBindings() const;
    std::vector<std::shared_ptr<CropEffectBinding>>
        GetStagedBindings() const;

    mutable std::vector<std::weak_ptr<CropEffectBinding>> m_bindings;
    std::vector<std::weak_ptr<CropEffectBinding>> m_stagedBindings;
    std::vector<std::weak_ptr<CropEffectBinding>> m_commitBindings;
    CropShaderPayload m_sourcePreview;
    CropShaderPayload m_previous;
    CropShaderPayload m_active;
    CropShaderPayload m_staged;
    RenderEffectState m_state;
    std::uint64_t m_commitRevision = 0;
};

std::vector<std::shared_ptr<CropEffectBinding>>
CropShaderEffect::Impl::GetBindings() const
{
    std::vector<std::shared_ptr<CropEffectBinding>> bindings;
    auto output = m_bindings.begin();
    for (auto input = m_bindings.begin();
        input != m_bindings.end(); ++input) {
        auto binding = input->lock();
        if (!binding) {
            continue;
        }
        *output++ = *input;
        bindings.push_back(std::move(binding));
    }
    m_bindings.erase(output, m_bindings.end());
    return bindings;
}

std::vector<std::shared_ptr<CropEffectBinding>>
CropShaderEffect::Impl::GetCurrentBindings() const
{
    auto bindings = GetBindings();
    bindings.erase(
        std::remove_if(
            bindings.begin(),
            bindings.end(),
            [](const auto& binding) {
                return binding->GetBindingUse()
                    != RenderBindingUse::Current;
            }),
        bindings.end());
    return bindings;
}

std::vector<std::shared_ptr<CropEffectBinding>>
CropShaderEffect::Impl::GetStagedBindings() const
{
    std::vector<std::shared_ptr<CropEffectBinding>> bindings;
    bindings.reserve(m_stagedBindings.size());
    for (const auto& weakBinding : m_stagedBindings) {
        if (auto binding = weakBinding.lock()) {
            bindings.push_back(std::move(binding));
        }
    }
    return bindings;
}

bool CropShaderEffect::Impl::SetCropParams(CropShaderPayload payload)
{
    if (payload.revision == 0
        || !GetDataRevisionRefValid(payload.sourceStamp.dataRevision)
        || !payload.predicateTable
        || m_commitRevision != 0
        || m_staged.revision != 0
        || payload.revision <= m_active.revision) {
        return false;
    }

    auto currentBindings = GetCurrentBindings();
    if (currentBindings.empty()) {
        return false;
    }

    std::vector<std::shared_ptr<CropEffectBinding>> stagedBindings;
    for (const auto& binding : currentBindings) {
        if (!binding->SetCropParams(payload)) {
            for (const auto& stagedBinding : stagedBindings) {
                (void)stagedBinding->ClearEffectStage(payload.revision);
            }
            return false;
        }
        stagedBindings.push_back(binding);
    }

    m_staged = std::move(payload);
    m_stagedBindings.assign(
        stagedBindings.begin(), stagedBindings.end());
    m_state.status = RenderEffectStatus::Staged;
    m_state.failureReason = RenderEffectFailure::None;
    m_state.stagedRevision = m_staged.revision;
    m_state.message.clear();
    return true;
}

bool CropShaderEffect::Impl::GetHasCurrentBindingsForInput(const RenderInputStamp input) const
{
    const auto bindings = GetCurrentBindings();
    return std::any_of(bindings.begin(), bindings.end(),
        [&input](const auto& binding) { return binding->GetInputStamp() == input; });
}

bool CropShaderEffect::Impl::GetStageReplaced() const
{
    if (m_staged.revision == 0) return false;
    const auto current = GetCurrentBindings();
    const auto staged = GetStagedBindings();
    return !(staged.size() == m_stagedBindings.size()
        && current.size() == staged.size()
        && std::all_of(staged.begin(), staged.end(),
            [&current](const auto& binding) {
                return std::find(current.begin(), current.end(), binding)
                    != current.end();
            }));
}

RenderEffectState CropShaderEffect::Impl::GetState() const
{
    const auto currentBindings = GetCurrentBindings();
    auto state=m_state;state.renderedRevision=0;state.isRenderPending=false;bool first=true,mixed=false;
    if(currentBindings.empty()&&state.activeRevision)state.message="No current crop render binding.";
    for(const auto& binding:currentBindings) {
        const auto value=binding->GetEffectState();state.isRenderPending=state.isRenderPending||value.isRenderPending;
        if(state.message.empty())state.message=value.message;
        if(value.status==RenderEffectStatus::Failed){state.status=value.status;state.failureReason=value.failureReason;state.message=value.message;}
        if(first){state.renderedRevision=value.renderedRevision;first=false;}
        else mixed=mixed||state.renderedRevision!=value.renderedRevision;
    }
    if(mixed)state.renderedRevision=0;
    if(m_staged.revision==0)return state;
    const auto stagedBindings = GetStagedBindings();
    const bool isComplete =
        stagedBindings.size() == m_stagedBindings.size()
        && currentBindings.size() == stagedBindings.size()
        && std::all_of(
            stagedBindings.begin(),
            stagedBindings.end(),
            [&currentBindings](const auto& binding) {
                return std::find(
                    currentBindings.begin(),
                    currentBindings.end(),
                    binding) != currentBindings.end();
            });
    if (!isComplete) {
        state.status = RenderEffectStatus::Failed;
        state.failureReason = RenderEffectFailure::ContextLost;
        state.message =
            "A staged crop target was detached or replaced before commit.";
        return state;
    }

    bool isReady = true;
    for (const auto& binding : stagedBindings) {
        const auto bindingState = binding->GetEffectState();
        if (bindingState.status == RenderEffectStatus::Failed) {
            return bindingState;
        }
        if (bindingState.status != RenderEffectStatus::Ready
            || bindingState.stagedRevision != m_staged.revision) {
            isReady = false;
        }
    }
    if (isReady) {
        state.status = RenderEffectStatus::Ready;
    }
    return state;
}

bool CropShaderEffect::Impl::StartCropCommit(
    const std::uint64_t revision)
{
    if (revision == 0
        || m_commitRevision != 0
        || revision != m_staged.revision) {
        return false;
    }
    const auto currentBindings = GetCurrentBindings();
    const auto stagedBindings = GetStagedBindings();
    if (stagedBindings.size() != m_stagedBindings.size()
        || currentBindings.size() != stagedBindings.size()
        || !std::all_of(
            stagedBindings.begin(),
            stagedBindings.end(),
            [&currentBindings](const auto& binding) {
                return std::find(
                    currentBindings.begin(),
                    currentBindings.end(),
                    binding) != currentBindings.end();
            })) {
        return false;
    }
    for (const auto& binding : stagedBindings) {
        const auto state = binding->GetEffectState();
        if (state.status != RenderEffectStatus::Ready
            || state.stagedRevision != revision) {
            return false;
        }
    }
    std::vector<std::shared_ptr<CropEffectBinding>>
        committedBindings;
    committedBindings.reserve(stagedBindings.size());
    for (const auto& binding : stagedBindings) {
        if (!binding->SetCropCommit(revision)) {
            for (auto committed = committedBindings.rbegin();
                committed != committedBindings.rend();
                ++committed) {
                (void)(*committed)->ClearCropCommit(revision);
            }
            for (const auto& stagedBinding : stagedBindings) {
                (void)stagedBinding->ClearEffectStage(revision);
            }
            m_staged = {};
            m_stagedBindings.clear();
            m_state.status = RenderEffectStatus::Failed;
            m_state.failureReason =
                RenderEffectFailure::ContextLost;
            m_state.stagedRevision = 0;
            m_state.message =
                "A crop target failed during the atomic commit.";
            return false;
        }
        committedBindings.push_back(binding);
    }
    // Effect 根只进入可逆 commit；Bridge 对全部 Effect 成功后才 complete。
    // 这样后续目标失败时，已切换的 binding 仍可恢复上一版 active。
    m_previous = std::move(m_active);
    m_active = std::move(m_staged);
    m_staged = {};
    m_stagedBindings.clear();
    m_commitBindings.assign(
        committedBindings.begin(),
        committedBindings.end());
    m_commitRevision = revision;
    m_state.status = RenderEffectStatus::Committed;
    m_state.failureReason = RenderEffectFailure::None;
    m_state.activeRevision = revision;
    m_state.stagedRevision = 0;
    m_state.message.clear();
    return true;
}

bool CropShaderEffect::Impl::SetCropCommit(
    const std::uint64_t revision)
{
    if (!StartCropCommit(revision)) {
        return false;
    }
    if (SetCropComplete(revision)) {
        return true;
    }
    (void)ClearCropCommit(revision);
    return false;
}

bool CropShaderEffect::Impl::GetCropCommitReady(
    const std::uint64_t revision) const
{
    if (revision == 0 || revision != m_commitRevision) {
        return false;
    }
    const auto currentBindings = GetCurrentBindings();
    if (currentBindings.size() != m_commitBindings.size()) {
        return false;
    }
    for (const auto& weakBinding : m_commitBindings) {
        const auto binding = weakBinding.lock();
        if (!binding
            || std::find(
                currentBindings.begin(),
                currentBindings.end(),
                binding) == currentBindings.end()
            || !binding->GetCropCommitReady(revision)) {
            return false;
        }
    }
    return true;
}

bool CropShaderEffect::Impl::SetCropComplete(
    const std::uint64_t revision)
{
    // 先验证所有 binding，再释放任何 previous 资源。Bridge 会对所有 Effect
    // 做同样的全局预检，因此进入完成循环后不再存在可预期的部分失败点。
    if (!GetCropCommitReady(revision)) {
        return false;
    }
    std::vector<std::shared_ptr<CropEffectBinding>> bindings;
    bindings.reserve(m_commitBindings.size());
    for (const auto& weakBinding : m_commitBindings) {
        auto binding = weakBinding.lock();
        if (!binding) {
            return false;
        }
        bindings.push_back(std::move(binding));
    }
    for (const auto& binding : bindings) {
        if (!binding->SetCropComplete(revision)) {
            return false;
        }
    }
    m_previous = {};
    m_commitBindings.clear();
    m_commitRevision = 0;
    return true;
}

bool CropShaderEffect::Impl::ClearCropCommit(
    const std::uint64_t revision)
{
    if (revision == 0 || revision != m_commitRevision) {
        return false;
    }
    std::vector<std::shared_ptr<CropEffectBinding>> bindings;
    bindings.reserve(m_commitBindings.size());
    for (const auto& weakBinding : m_commitBindings) {
        auto binding = weakBinding.lock();
        if (!binding) {
            return false;
        }
        bindings.push_back(std::move(binding));
    }
    for (auto binding = bindings.rbegin();
        binding != bindings.rend();
        ++binding) {
        if (!(*binding)->ClearCropCommit(revision)) {
            return false;
        }
    }
    m_active = std::move(m_previous);
    m_previous = {};
    m_commitBindings.clear();
    m_commitRevision = 0;
    m_state.status = m_active.revision == 0
        ? RenderEffectStatus::Idle
        : RenderEffectStatus::Committed;
    m_state.failureReason = RenderEffectFailure::None;
    m_state.activeRevision = m_active.revision;
    m_state.stagedRevision = 0;
    m_state.message.clear();
    return true;
}

bool CropShaderEffect::Impl::ClearCropStage(
    const std::uint64_t revision)
{
    bool isCleared = true;
    for (const auto& binding : GetBindings()) {
        isCleared = binding->ClearEffectStage(revision) && isCleared;
    }
    if (revision == m_staged.revision) {
        m_staged = {};
        m_stagedBindings.clear();
        m_state.status = m_active.revision == 0
            ? RenderEffectStatus::Idle
            : RenderEffectStatus::Committed;
        m_state.failureReason = RenderEffectFailure::None;
        m_state.stagedRevision = 0;
        m_state.message.clear();
    }
    return isCleared;
}

bool CropShaderEffect::Impl::ClearCropParams()
{
    bool isCleared = true;
    for (const auto& binding : GetBindings()) {
        isCleared = binding->ResetEffect() && isCleared;
    }
    m_active = {};
    m_staged = {};
    m_previous = {};
    m_stagedBindings.clear();
    m_commitBindings.clear();
    m_commitRevision = 0;
    m_state = {};
    return isCleared;
}

std::shared_ptr<RenderEffectBinding>
CropShaderEffect::Impl::BuildEffectBinding(
    const RenderEffectTarget& target,
    const RenderBindingUse bindingUse,
    std::shared_ptr<RenderInternal::FrameCompletionPort> completion)
{
    if (target.targetKind == RenderTargetKind::Unknown
        || !target.mapper
        || !target.shaderProperty
        || !GetDataRevisionRefValid(target.inputStamp.dataRevision)) {
        return {};
    }
    auto binding = std::make_shared<CropEffectBinding>(
        target, bindingUse, std::move(completion));
    if (!binding->GetTargetReady()) {
        return {};
    }
    const auto& replay = bindingUse==RenderBindingUse::Candidate && m_sourcePreview.revision
        ? m_sourcePreview : m_active;
    if (replay.revision != 0
        && replay.sourceStamp == target.inputStamp
        && !binding->SetCommittedReplay(replay)) {
        return {};
    }
    m_bindings.push_back(binding);
    return binding;
}

bool CropShaderEffect::Impl::SetSourcePreview(CropShaderPayload payload)
{
    if(!payload.revision || payload.revision<=m_active.revision || m_sourcePreview.revision
        || m_staged.revision || m_commitRevision || !GetDataRevisionRefValid(payload.sourceStamp.dataRevision)
        || !payload.predicateTable || !CropAlgorithm::GetTableValid(*payload.predicateTable,payload.nodeCount)) return false;
    m_sourcePreview=std::move(payload);return true;
}

void CropShaderEffect::Impl::SetSourcePreviewComplete(std::uint64_t revision) noexcept
{
    if(!revision || revision!=m_sourcePreview.revision)std::terminate();
    m_active=std::move(m_sourcePreview);m_sourcePreview={};
    m_state.status=RenderEffectStatus::Committed;m_state.failureReason=RenderEffectFailure::None;
    m_state.activeRevision=revision;m_state.stagedRevision=0;m_state.message.clear();
}

void CropShaderEffect::Impl::ClearSourcePreview(std::uint64_t revision) noexcept
{
    if(m_sourcePreview.revision==revision)m_sourcePreview={};
}

bool CropShaderEffect::SetSourcePreview(CropShaderPayload payload) {return m_impl->SetSourcePreview(std::move(payload));}
void CropShaderEffect::SetSourcePreviewComplete(std::uint64_t revision) noexcept {m_impl->SetSourcePreviewComplete(revision);}
void CropShaderEffect::ClearSourcePreview(std::uint64_t revision) noexcept {m_impl->ClearSourcePreview(revision);}

CropShaderEffect::CropShaderEffect()
    : m_impl(std::make_unique<Impl>())
{
}

CropShaderEffect::~CropShaderEffect() = default;

bool CropShaderEffect::SetCropParams(CropShaderPayload payload)
{
    return m_impl->SetCropParams(std::move(payload));
}

RenderEffectState CropShaderEffect::GetState() const
{
    return m_impl->GetState();
}

bool CropShaderEffect::StartCropCommit(
    const std::uint64_t revision)
{
    return m_impl->StartCropCommit(revision);
}

bool CropShaderEffect::GetCropCommitReady(
    const std::uint64_t revision) const
{
    return m_impl->GetCropCommitReady(revision);
}

bool CropShaderEffect::SetCropCommit(const std::uint64_t revision)
{
    return m_impl->SetCropCommit(revision);
}

bool CropShaderEffect::SetCropComplete(
    const std::uint64_t revision)
{
    return m_impl->SetCropComplete(revision);
}

bool CropShaderEffect::ClearCropCommit(
    const std::uint64_t revision)
{
    return m_impl->ClearCropCommit(revision);
}

bool CropShaderEffect::ClearCropStage(const std::uint64_t revision)
{
    return m_impl->ClearCropStage(revision);
}

bool CropShaderEffect::GetHasCurrentBindingsForInput(const RenderInputStamp input) const
{
    return m_impl && m_impl->GetHasCurrentBindingsForInput(input);
}

bool CropShaderEffect::GetStageReplaced() const
{
    return m_impl && m_impl->GetStageReplaced();
}

bool CropShaderEffect::ClearCropParams()
{
    return m_impl->ClearCropParams();
}

std::shared_ptr<RenderEffectBinding>
CropShaderEffect::BuildEffectBinding(
    const RenderEffectTarget& target,
    const RenderBindingUse bindingUse)
{
    return m_impl->BuildEffectBinding(target, bindingUse);
}

std::shared_ptr<RenderEffectBinding>
CropShaderEffect::BuildEffectBindingInternal(
    const RenderEffectTarget& target,
    const RenderBindingUse bindingUse,
    std::shared_ptr<RenderInternal::FrameCompletionPort> completion)
{
    return m_impl
        ? m_impl->BuildEffectBinding(target, bindingUse, std::move(completion))
        : nullptr;
}

CropNodeId CropShaderEffect::Impl::GetRenderedNode() const
{
    CropNodeId result=0;bool first=true;
    for(const auto& binding:GetCurrentBindings()) {
        const auto node=binding->GetRenderedNode();if(first){result=node;first=false;}else if(result!=node)return 0;
    }
    return result;
}
CropNodeId CropShaderEffect::GetRenderedNode() const {return m_impl->GetRenderedNode();}

bool CropShaderController::GetPointVisible(RenderInputStamp input,const std::array<double,3>& point) const {
    return m_impl->GetPointVisible(input,point);
}
bool CropShaderEffect::Impl::GetPointVisible(RenderInputStamp input,const std::array<double,3>& point) const {
    if(!m_active.revision||m_active.sourceStamp!=input)return true;
    const auto bindings=GetCurrentBindings();
    if(bindings.empty()||!GetRenderedNode())return false;
    return std::all_of(bindings.begin(),bindings.end(),[&](const auto& binding){return binding->GetPointVisible(input,point);});
}
bool CropShaderEffect::GetPointVisible(RenderInputStamp input,const std::array<double,3>& point) const {
    return m_impl->GetPointVisible(input,point);
}

CropPreviewPrecision CropShaderController::Impl::GetPreviewPrecision(const std::vector<CropVectorDouble3Array>& points) const {
    CropPreviewPrecision result;result.renderedHead=GetRenderedNode();result.coordinates=GetCoordinatePrecision();
    if(points.size()>256){result.failureReason=CropFailure::ResourceLimit;return result;}
    if(!result.renderedHead||!result.coordinates.isAvailable)return result;
    result.failureReason=CropFailure::None;result.samples.reserve(points.size());
    const auto& payload=m_frameState->presented;
    for(const auto& point:points) {
        auto classification=Contains(m_frameState->bounds,point)?CropPointClassification::Kept:CropPointClassification::PrecisionNotMet;
        if(classification!=CropPointClassification::PrecisionNotMet)for(std::size_t index=0;index<payload.nodeCount;++index) {
            const auto value=payload.predicateTable->geometry[index].GetFloatBounds(point,result.coordinates.inputError).classification;
            if(value==CropPointClassification::Removed){classification=value;break;}
            if(value==CropPointClassification::PrecisionNotMet){classification=value;break;}
            if(value==CropPointClassification::BoundaryBand)classification=value;
        }
        result.samples.push_back(classification);
        switch(classification) {
        case CropPointClassification::Kept:++result.keptCount;break;
        case CropPointClassification::Removed:++result.removedCount;break;
        case CropPointClassification::BoundaryBand:++result.boundaryBandCount;break;
        case CropPointClassification::PrecisionNotMet:++result.precisionNotMetCount;break;
        }
    }
    return result;
}
CropCoordinatePrecision CropShaderController::GetCoordinatePrecision() const {return m_impl->GetCoordinatePrecision();}
CropPreviewPrecision CropShaderController::GetPreviewPrecision(const std::vector<CropVectorDouble3Array>& points) const {return m_impl->GetPreviewPrecision(points);}
CropCoordinatePrecision CropShaderEffect::Impl::GetCoordinatePrecision() const {
    CropCoordinatePrecision result;const auto bindings=GetCurrentBindings();if(bindings.empty()||!GetRenderedNode())return result;
    result.isAvailable=true;
    for(const auto& binding:bindings) {
        const auto value=binding->GetCoordinatePrecision();result.isAvailable=result.isAvailable&&value.isAvailable;
        for(int axis=0;axis<3;++axis)result.inputError[axis]=std::max(result.inputError[axis],value.inputError[axis]);
    }
    return result;
}
CropPreviewPrecision CropShaderEffect::Impl::GetPreviewPrecision(const std::vector<CropVectorDouble3Array>& points) const {
    CropPreviewPrecision result;result.renderedHead=GetRenderedNode();result.coordinates=GetCoordinatePrecision();
    if(points.size()>256){result.failureReason=CropFailure::ResourceLimit;return result;}
    if(!result.renderedHead||!result.coordinates.isAvailable)return result;
    bool first=true;
    for(const auto& binding:GetCurrentBindings()) {
        const auto value=binding->GetPreviewPrecision(points);if(value.failureReason!=CropFailure::None)return value;
        if(first){result.samples=value.samples;first=false;}
        else for(std::size_t i=0;i<points.size();++i)if(result.samples[i]!=value.samples[i]) {
            result.samples[i]=result.samples[i]==CropPointClassification::PrecisionNotMet||value.samples[i]==CropPointClassification::PrecisionNotMet
                ?CropPointClassification::PrecisionNotMet:CropPointClassification::BoundaryBand;
        }
    }
    result.failureReason=CropFailure::None;
    for(auto value:result.samples)switch(value) {
        case CropPointClassification::Kept:++result.keptCount;break;
        case CropPointClassification::Removed:++result.removedCount;break;
        case CropPointClassification::BoundaryBand:++result.boundaryBandCount;break;
        case CropPointClassification::PrecisionNotMet:++result.precisionNotMetCount;break;
    }
    return result;
}
CropCoordinatePrecision CropShaderEffect::GetCoordinatePrecision() const {return m_impl->GetCoordinatePrecision();}
CropPreviewPrecision CropShaderEffect::GetPreviewPrecision(const std::vector<CropVectorDouble3Array>& points) const {return m_impl->GetPreviewPrecision(points);}
