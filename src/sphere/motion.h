// SphereOS motion: the curves and springs every animation uses (shell, apps, compositor).
// Header-only and std-only, so sphere-compositor (which does not link libsphere) shares it.
// Numbers follow WacOS's anim.rs, which follows macOS / SwiftUI:
//   ease          cubic-bezier(.25, .1, .25, 1)   CSS / Core Animation default
//   easeInOut     cubic-bezier(.42, 0, .58, 1)
//   easeOut       cubic-bezier(0, 0, .58, 1)
//   spring        SwiftUI .spring(response, dampingFraction); default (.55, .825)
// Animate on real elapsed time per display frame, never "x % per tick".
#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace sphere::motion {

inline float clamp01(float t) { return std::clamp(t, 0.f, 1.f); }
inline float lerp(float a, float b, float t) { return a + (b - a) * t; }

// CSS cubic-bezier(x1, y1, x2, y2) at time t (0..1): solves x(s) = t, returns y(s).
struct Bezier {
    float x1, y1, x2, y2;
    float operator()(float t) const {
        t = clamp01(t);
        if (t <= 0 || t >= 1) return t;
        auto bx = [&](float s) { return ((1 - 3 * x2 + 3 * x1) * s + (3 * x2 - 6 * x1)) * s * s + 3 * x1 * s; };
        auto by = [&](float s) { return ((1 - 3 * y2 + 3 * y1) * s + (3 * y2 - 6 * y1)) * s * s + 3 * y1 * s; };
        auto dx = [&](float s) { return 3 * (1 - 3 * x2 + 3 * x1) * s * s + 2 * (3 * x2 - 6 * x1) * s + 3 * x1; };
        float s = t;
        for (int i = 0; i < 6; i++) {   // Newton, then bisection if it wandered
            float e = bx(s) - t, d = dx(s);
            if (std::fabs(e) < 1e-5f) return by(s);
            if (std::fabs(d) < 1e-6f) break;
            s -= e / d;
        }
        float lo = 0, hi = 1;
        s = t;
        for (int i = 0; i < 24; i++) {
            float x = bx(s);
            if (std::fabs(x - t) < 1e-5f) break;
            (x < t ? lo : hi) = s;
            s = (lo + hi) / 2;
        }
        return by(s);
    }
};

inline constexpr Bezier ease{0.25f, 0.1f, 0.25f, 1.0f};
inline constexpr Bezier easeInOut{0.42f, 0.0f, 0.58f, 1.0f};
inline constexpr Bezier easeOut{0.0f, 0.0f, 0.58f, 1.0f};
inline constexpr Bezier easeIn{0.42f, 0.0f, 1.0f, 1.0f};
inline constexpr Bezier tahoeClose{0.25f, 1.0f, 0.5f, 1.0f};   // WacOS Tahoe window close

inline float outCubic(float t) { t = 1 - clamp01(t); return 1 - t * t * t; }
inline float outExpo(float t) { t = clamp01(t); return t >= 1 ? 1 : 1 - std::pow(2.f, -10 * t); }
inline float inQuad(float t) { t = clamp01(t); return t * t; }

// Step response of a damped spring from 0 to 1 at time t (seconds). response = period of the
// undamped oscillation (s), damping = fraction of critical (1 = no overshoot). May overshoot 1.
inline float spring(float t, float response = 0.55f, float damping = 0.825f) {
    if (t <= 0) return 0;
    float w0 = 2 * 3.14159265f / std::max(response, 1e-3f);
    if (damping >= 1) return 1 - std::exp(-w0 * t) * (1 + w0 * t);
    float wd = w0 * std::sqrt(1 - damping * damping);
    float k = damping * w0;
    return 1 - std::exp(-k * t) * (std::cos(wd * t) + k / wd * std::sin(wd * t));
}
// When the spring is within 0.1 % of rest, for scheduling the last frame.
inline float springDuration(float response = 0.55f, float damping = 0.825f) {
    float w0 = 2 * 3.14159265f / std::max(response, 1e-3f);
    return std::min(3.f, 6.9f / (std::min(damping, 1.f) * w0));
}

// Panels (menus, popovers, Control Center): fade + scale in, fade + scale out.
struct PanelState { float opacity, scale; };
inline PanelState panelIn(float t) {    // t seconds since it opened
    return {clamp01(t / 0.18f), lerp(0.96f, 1.f, spring(t, 0.30f, 0.78f))};
}
inline PanelState panelOut(float t) {   // t seconds since it started closing
    float k = clamp01(t / 0.15f);
    return {(1 - k) * (1 - k), lerp(1.f, 0.96f, k)};
}

// SPHERE_REDUCE_MOTION=1: moves and scales become cuts or short fades.
inline bool reduceMotion() {
    static int v = [] {
        const char* e = getenv("SPHERE_REDUCE_MOTION");
        return e && *e && strcmp(e, "0") ? 1 : 0;
    }();
    return v;
}
// SPHERE_ANIM_SLOW=k stretches every duration k times (to look at an animation, or test it).
inline float slow() {
    static float v = [] {
        const char* e = getenv("SPHERE_ANIM_SLOW");
        float k = e ? (float)atof(e) : 1.f;
        return k > 0 ? k : 1.f;
    }();
    return v;
}

inline double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

} // namespace sphere::motion
