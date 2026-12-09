#version 300 es
precision mediump float;
// Greyscale glyph coverage blended like Core Graphics text on a dark/light
// UI: coverage is blended in gamma (sRGB) space, which on its own makes
// light-on-dark text look thin and dark-on-light text look heavy. CoreText's
// text appears evenly weighted in both appearances, so the coverage curve
// is lifted for light text (stems keep their weight on dark glass) and left
// almost linear for dark text.
in vec2 vUV;
in vec4 vCol;
uniform sampler2D uAtlas;
uniform float uOpacity;
out vec4 frag;
void main() {
    float a = texture(uAtlas, vUV).r;
    float lum = dot(vCol.rgb, vec3(0.2126, 0.7152, 0.0722));
    a = pow(a, mix(0.96, 0.78, lum));
    float o = a * vCol.a * uOpacity;
    frag = vec4(vCol.rgb * o, o);
}
