#pragma once

#include "Interaction/Internal/InteractionPalette.h"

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

constexpr std::array<double, 3> ScaleThemeColour(
    const std::array<double, 3>& colour, const double scale)
{
    return {colour[0] * scale, colour[1] * scale, colour[2] * scale};
}

constexpr std::array<double, 3> MixThemeColours(
    const std::array<double, 3>& first,
    const std::array<double, 3>& second,
    const double amount)
{
    return {
        first[0] + (second[0] - first[0]) * amount,
        first[1] + (second[1] - first[1]) * amount,
        first[2] + (second[2] - first[2]) * amount};
}

// 唯一色板：ROI 全生命周期的每一处颜色都从 InteractionTheme 派生。
// 非状态色（控制点暗边、壳体不透明度）也只做派生或固定语义值，不再出现另一套字面色。
struct ThemePalette final {
    std::array<double, 3> unselected;
    std::array<double, 3> interactive;
    std::array<double, 3> selected;
    std::array<double, 3> draft;
    std::array<double, 3> section;
    std::array<double, 3> handle;
    std::array<double, 3> handleCorner;
    std::array<double, 3> handleCenter;
    std::array<double, 3> handleActive;
    std::array<double, 3> handleHalo;
    std::array<double, 3> polygonDraft;
};

constexpr ThemePalette GetThemePalette()
{
    return {
        InteractionTheme::unselected,
        InteractionTheme::interactive,
        InteractionTheme::selected,
        InteractionTheme::draft,
        InteractionTheme::section,
        InteractionTheme::interactive,
        MixThemeColours(InteractionTheme::interactive, InteractionTheme::selected, 0.45),
        InteractionTheme::selected,
        InteractionTheme::selected,
        ScaleThemeColour(InteractionTheme::unselected, 0.30),
        InteractionTheme::draft};
}

// 半透明壳体的中心不透明度与 Fresnel 边缘增益；片元着色器使用同一组数值。
// 工业 CT 风格：中心约 12%，掠射边缘约 18%，绝不遮挡内部体渲染细节。
inline constexpr double shellOpacity = 0.18;
inline constexpr double shellCenterOpacity = 0.65;

ThemeColours GetThemeColours();
std::array<double, 3> GetHighlightColour(HighlightState state);
std::array<double, 3> GetXrayColour(const std::array<double, 3>& colour);
std::array<double, 3> GetBackBoundaryColour(const std::array<double, 3>& colour);

} // namespace RoiEditingInternal
