#version 300 es
// Unit quad expanded to a rect given in logical (UI) pixels, top-left origin.
layout(location = 0) in vec2 aPos;
uniform vec4 uRect;   // x, y, w, h  (logical px)
uniform vec2 uView;   // logical viewport size
uniform vec2 uOrigin; // logical position of the viewport's top-left (screen space)
out vec2 vPos;        // logical px position of this fragment
out vec2 vUV;         // 0..1 across the quad
void main() {
    vec2 p = uRect.xy + aPos * uRect.zw;
    vPos = p;
    vUV = aPos;
    vec2 c = (p - uOrigin) / uView * 2.0 - 1.0;
    gl_Position = vec4(c.x, -c.y, 0.0, 1.0);
}
