#pragma once

namespace levischematic::render::detail {

enum class PistonMotion : signed char {
    Retracted  = 0,
    Expanding  = 1,
    Expanded   = 2,
    Retracting = 3,
};

constexpr bool pistonProjectsExtended(PistonMotion newState, bool hasPistonData, bool armInFront) {
    if (hasPistonData) return newState == PistonMotion::Expanding || newState == PistonMotion::Expanded;
    return armInFront;
}

constexpr float pistonProjectionProgress(bool extended) { return extended ? 1.0f : 0.0f; }

} // namespace levischematic::render::detail
