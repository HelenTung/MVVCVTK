#pragma once

#include <array>
#include <cstdint>

// Feature-private theme state; the public RoiHighlightState is retired in B2/B4.
namespace RoiEditingInternal {

enum class HighlightState : std::uint8_t {
    Unselected,
    Interactive,
    Selected
};

struct ThemeColours final {
    std::array<double, 3> unselected{};
    std::array<double, 3> interactive{};
    std::array<double, 3> selected{};
};

} // namespace RoiEditingInternal
