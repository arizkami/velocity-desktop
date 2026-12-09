#version 300 es
precision highp float;
in vec2 vPos;
uniform vec4  uBox;
uniform float uRadius;
uniform float uBlur;       // softness (logical px)
uniform vec4  uColor;
uniform float uOpacity;
out vec4 frag;

//@lib_shape
// Abramowitz-Stegun erf approximation: a gaussian-blurred edge.
float erf_(float x) {
    float s = sign(x), a = abs(x);
    x = 1.0 + (0.278393 + (0.230389 + 0.078108 * (a * a)) * a) * a;
    x *= x;
    return s - s / (x * x);
}
void main() {
    vec2 c = uBox.xy + uBox.zw * 0.5;
    float d = sdRRect(vPos - c, uBox.zw * 0.5, min(uRadius, min(uBox.z, uBox.w) * 0.5));
    float a = 0.5 - 0.5 * erf_(d / max(uBlur * 0.5, 0.001));
    frag = vec4(uColor.rgb * uColor.a, uColor.a) * a * uOpacity;
}
