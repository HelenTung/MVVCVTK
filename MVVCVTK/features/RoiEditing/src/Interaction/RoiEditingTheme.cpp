#include "Interaction/RoiEditingTheme.h"

namespace RoiEditingInternal {

ThemeColours GetThemeColours()
{
    return {InteractionTheme::unselected, InteractionTheme::interactive,
        InteractionTheme::selected};
}

std::array<double, 3> GetHighlightColour(const HighlightState state)
{
    if (state == HighlightState::Selected) return InteractionTheme::selected;
    if (state == HighlightState::Interactive) return InteractionTheme::interactive;
    return InteractionTheme::unselected;
}

std::array<double, 3> GetXrayColour(const std::array<double, 3>& colour)
{
    return ScaleThemeColour(colour, 0.75);
}

std::array<double, 3> GetBackBoundaryColour(const std::array<double, 3>& colour)
{
    return ScaleThemeColour(colour, 0.32);
}

} // namespace RoiEditingInternal
