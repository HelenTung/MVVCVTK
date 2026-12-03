#include "SurfaceRecipe.h"
#include <type_traits>
static_assert(std::is_default_constructible_v<SurfaceRecipe>);
static_assert(std::is_default_constructible_v<SurfacePointDiagnostic>);
static_assert(static_cast<unsigned>(SurfaceDeterminationMethod::GlobalAutomatic) == 7);
static_assert(static_cast<unsigned>(SurfaceDeterminationMethod::RoiMeanIso50) == 8);
static_assert(static_cast<unsigned>(SurfaceRoiMode::SelectionOnly) == 0);
static_assert(static_cast<unsigned>(SurfaceRoiMode::LocalSurface) == 1);
static_assert(std::is_default_constructible_v<SurfaceRecipe>
    && std::is_same_v<decltype(SurfaceRecipe{}.surfaceRoiMode), SurfaceRoiMode>);
