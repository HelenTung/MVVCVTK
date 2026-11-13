// B1 source-only compile probe. It deliberately contains no behavior: the
// headers are internal preparation and must stay out of installed surfaces.
#include "Host/Internal/FeatureDataTransition.h"
#include "Host/Internal/FeatureDataPortAccess.h"
#include "Host/Internal/FeatureOperationState.h"
#include "Host/Internal/FeatureRuntimePort.h"
#include "Host/Internal/FeatureViewLease.h"
#include "Host/Internal/FeatureViewLeaseAccess.h"
#include "Host/Internal/HostDiagnostics.h"
#include "Host/Internal/HostFrameControl.h"
#include "Host/Internal/HostFrameTracking.h"
#include "Host/Internal/HostSessionAccess.h"
#include "Host/Internal/HostSharedUpload.h"
#include "Host/Internal/HostStateSnapshot.h"
#include "Host/Internal/HostStopControl.h"
#include "Host/Internal/HostTimerConfig.h"
#include "Host/Internal/HostTimerControl.h"
#include "Host/Internal/ImageReadAdmissionInternal.h"
#include "Host/Internal/PartCaptureGuard.h"
#include "Host/Internal/SharedUploadContext.h"

#include "Data/Internal/DataArrayStorageAccess.h"
#include "Data/Internal/DataLifetimeAccess.h"
#include "Data/Internal/DataLoadState.h"
#include "Data/Internal/DataTransactionResources.h"
#include "Data/Internal/ImageScalarStorageImpl.h"
#include "Data/Internal/PayloadFactories.h"
#include "Data/Internal/RoiPreparedCandidate.h"
#include "Data/Internal/SurfaceMeshPayloadImpl.h"
#include "Data/Internal/VtkPreparedDataView.h"

#include "Render/Internal/RenderEffectStateInternal.h"

#include "Interaction/Internal/BindingDiagnostics.h"
#include "Interaction/Internal/InteractionRoutingTypes.h"

namespace {
[[maybe_unused]] const bool kB1InternalHeadersCompileProbe = true;
}
