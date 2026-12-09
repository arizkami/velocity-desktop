#version 300 es
precision highp float;
// Dual Kawase blur - downsample step (Marius Bjorge, SIGGRAPH 2015).
in vec2 vUV;
uniform sampler2D uTex;
uniform vec2  uHalfPixel;   // 0.5 / source size
uniform float uOffset;
out vec4 frag;
void main() {
    vec2 o = uHalfPixel * uOffset;
    vec4 s = texture(uTex, vUV) * 4.0;
    s += texture(uTex, vUV - o);
    s += texture(uTex, vUV + o);
    s += texture(uTex, vUV + vec2(o.x, -o.y));
    s += texture(uTex, vUV - vec2(o.x, -o.y));
    frag = s / 8.0;
}
