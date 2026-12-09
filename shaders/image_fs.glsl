#version 300 es
precision highp float;
in vec2 vPos;
in vec2 vUV;
uniform sampler2D uTex;
uniform vec4  uBox;
uniform float uRadius;
uniform float uScale;
uniform float uOpacity;
uniform vec4  uTint;     // used when uMask > 0.5: draw tint * texture alpha
uniform float uMask;
out vec4 frag;
//@lib_shape
void main() {
    vec2 c = uBox.xy + uBox.zw * 0.5;
    float d = sdRRect(vPos - c, uBox.zw * 0.5, uRadius);
    float cover = clamp(0.5 - d * uScale, 0.0, 1.0);
    vec4 t = texture(uTex, vec2(vUV.x, 1.0 - vUV.y));
    if (uMask > 0.5) t = uTint * t.a;
    frag = t * cover * uOpacity;
}
