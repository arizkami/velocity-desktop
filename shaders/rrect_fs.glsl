#version 300 es
precision highp float;
in vec2 vPos;
uniform vec4  uBox;        // shape rect (logical px)
uniform float uRadius;
uniform vec4  uColA;       // gradient top   (straight alpha)
uniform vec4  uColB;       // gradient bottom
uniform float uBorder;     // border width (logical px), 0 = none
uniform vec4  uBorderCol;
// Gradient border (uRimMode > 0): the border alpha is multiplied by a 4-stop
// profile (uRimStops at 0, uRimPos.x, uRimPos.y, 1) along the box, top to
// bottom (mode 1) or top-left to bottom-right corner (mode 2), as the light
// rims of WacOS's dock, windows and Tahoe sidebar panel.
uniform float uRimMode;
uniform vec4  uRimStops;
uniform vec2  uRimPos;
uniform float uScale;      // physical px per logical px
uniform float uOpacity;
out vec4 frag;

//@lib_shape

void main() {
    vec2 c = uBox.xy + uBox.zw * 0.5;
    float r = min(uRadius, min(uBox.z, uBox.w) * 0.5);
    float d = sdRRect(vPos - c, uBox.zw * 0.5, r);
    float cover = clamp(0.5 - d * uScale, 0.0, 1.0);
    float t = clamp((vPos.y - uBox.y) / max(uBox.w, 1.0), 0.0, 1.0);
    vec4 col = mix(uColA, uColB, t);
    if (uBorder > 0.0) {
        float inner = clamp(0.5 - (d + uBorder) * uScale, 0.0, 1.0);
        // Composite fill under the border ring.
        vec4 b = uBorderCol;
        if (uRimMode > 0.5) {
            float u = t;
            if (uRimMode > 1.5) {
                vec2 dir = uBox.zw;
                u = clamp(dot(vPos - uBox.xy, dir) / dot(dir, dir), 0.0, 1.0);
            }
            vec4 S = uRimStops;
            float a = u < uRimPos.x ? mix(S.x, S.y, u / uRimPos.x)
                    : u < uRimPos.y ? mix(S.y, S.z, (u - uRimPos.x) / (uRimPos.y - uRimPos.x))
                    : mix(S.z, S.w, (u - uRimPos.y) / (1.0 - uRimPos.y));
            b.a *= a;
        }
        vec4 ring = vec4(b.rgb * b.a, b.a) * (1.0 - inner);
        vec4 fill = vec4(col.rgb * col.a, col.a) * inner;
        vec4 o = ring + fill * (1.0 - ring.a);
        frag = o * cover * uOpacity;
        return;
    }
    frag = vec4(col.rgb * col.a, col.a) * cover * uOpacity;
}
