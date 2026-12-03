#pragma once

#include <array>

// Interaction colours shared by ROI editing and crop overlays.
namespace InteractionTheme
{
inline constexpr std::array<double, 3> unselected{0.192, 0.373, 0.616};
inline constexpr std::array<double, 3> interactive{0.718, 0.835, 1.000};
inline constexpr std::array<double, 3> selected{0.886, 0.737, 0.478};
inline constexpr std::array<double, 3> draft = interactive;
inline constexpr std::array<double, 3> section = {0.621, 0.516, 0.334};
} // namespace InteractionTheme
