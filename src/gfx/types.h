#pragma once
#include <algorithm>

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    Rect inset(float d) const { return {x + d, y + d, w - 2 * d, h - 2 * d}; }
    Rect inset(float dx, float dy) const { return {x + dx, y + dy, w - 2 * dx, h - 2 * dy}; }
    Rect offset(float dx, float dy) const { return {x + dx, y + dy, w, h}; }
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    float cx() const { return x + w * 0.5f; }
    float cy() const { return y + h * 0.5f; }
    Rect intersect(const Rect& o) const {
        float x0 = std::max(x, o.x), y0 = std::max(y, o.y);
        float x1 = std::min(right(), o.right()), y1 = std::min(bottom(), o.bottom());
        return {x0, y0, std::max(0.f, x1 - x0), std::max(0.f, y1 - y0)};
    }
};

struct Color {
    float r = 0, g = 0, b = 0, a = 1;
    static constexpr Color rgb(int R, int G, int B, float A = 1.f) { return {R / 255.f, G / 255.f, B / 255.f, A}; }
    static constexpr Color white(float A = 1.f) { return {1, 1, 1, A}; }
    static constexpr Color black(float A = 1.f) { return {0, 0, 0, A}; }
    constexpr Color alpha(float A) const { return {r, g, b, A}; }
    constexpr Color mul(float k) const { return {r * k, g * k, b * k, a}; }
};
