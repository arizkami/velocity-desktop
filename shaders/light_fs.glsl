#version 300 es
precision highp float;
// Window buttons ("traffic lights") of macOS 26/27, as measured from WacOS's
// 2x capture of the Finder (semaforo_mac27.inc): no glossy cap any more, the
// fill is a flat colour that gets lighter towards the bottom, a thin dark
// saturated rim shows on the left and right sides only, and a soft light
// glow sits just below the disc. Inactive buttons (dark mode) are a flat grey
// disc with a light hairline on top and a fainter one at the bottom.
in vec2 vPos;
uniform vec4  uBox;      // the button's square, logical px
uniform int   uKind;     // 0 close, 1 minimise, 2 zoom, 3 inactive (light), 4 inactive (dark)
uniform int   uGlyph;    // 1: draw the hover glyph
uniform float uScale;
uniform float uOpacity;
out vec4 frag;

vec3 rgb(int r, int g, int b) { return vec3(float(r), float(g), float(b)) / 255.0; }
float sdSeg(vec2 p, vec2 a, vec2 b) {
    vec2 pa = p - a, ba = b - a;
    return length(pa - ba * clamp(dot(pa, ba) / dot(ba, ba), 0.0, 1.0));
}
// full-screen arrow head: right triangle with the right angle at (a, a),
// legs reaching back to -b (WacOS Finder: a = 3.1, b = 1.6)
float sdCornerTri(vec2 u, float a, float b) {
    return max(max(u.x - a, u.y - a), (a - b - u.x - u.y) * 0.70711);
}

void main() {
    vec2 c = uBox.xy + uBox.zw * 0.5;
    float R = uBox.z * 0.5;
    vec2 p = vPos - c;
    float dist = length(p);
    vec2 n = p / max(dist, 1e-4);
    float d = dist - R;                       // > 0 outside
    float pxs = uScale;                        // physical px per logical px
    float cover = clamp(0.5 - d * pxs, 0.0, 1.0);
    float t = clamp((p.y + R) / (2.0 * R), 0.0, 1.0);

    vec3 top, bot, ring;
    if (uKind == 0)      { top = rgb(252, 111, 101); bot = rgb(243, 139, 131); ring = rgb(196, 22, 20); }
    else if (uKind == 1) { top = rgb(251, 186, 41);  bot = rgb(254, 211, 67);  ring = rgb(196, 122, 16); }
    else if (uKind == 2) { top = rgb(97, 207, 41);   bot = rgb(152, 218, 119); ring = rgb(22, 110, 18); }
    else if (uKind == 3) { top = rgb(233, 234, 235); bot = rgb(236, 237, 239); ring = rgb(167, 167, 171); }
    else                 { top = rgb(84, 83, 83);    bot = rgb(74, 73, 73);    ring = rgb(180, 180, 180); }
    vec3 col = mix(top, bot, smoothstep(0.22, 0.80, t));

    // rim: about 1.3 physical px wide
    float inside = max(-d, 0.0) * pxs;
    float rimCov = clamp(1.3 - inside, 0.0, 1.0);
    if (uKind <= 3) {
        col = mix(col, ring, rimCov * pow(abs(n.x), 3.0));       // sides only
    } else {
        col = mix(col, ring, rimCov * pow(max(-n.y, 0.0), 2.0));  // light hairline on top
        col = mix(col, rgb(117, 117, 117), rimCov * pow(max(n.y, 0.0), 2.0));
    }

    // hover glyphs, designed for a 7 pt radius
    if (uGlyph == 1 && uKind <= 2) {
        vec2 u = p * (7.0 / R);
        float gd;
        if (uKind == 0) gd = min(sdSeg(u, vec2(-2.6), vec2(2.6)), sdSeg(u, vec2(-2.6, 2.6), vec2(2.6, -2.6))) - 0.6;
        else if (uKind == 1) gd = sdSeg(u, vec2(-3.2, 0.0), vec2(3.2, 0.0)) - 0.65;
        else gd = min(sdCornerTri(u, 3.1, 1.6), sdCornerTri(-u, 3.1, 1.6));   // full-screen arrows
        float g = clamp(0.5 - gd * (R / 7.0) * pxs, 0.0, 1.0);
        col = mix(col, vec3(0.0), 0.55 * g);
    }

    vec4 o = vec4(col, 1.0) * cover;
    // soft glow under the lit buttons (2 physical px, strongest at the bottom)
    if (uKind <= 2 && d > 0.0) {
        float k = clamp(1.0 - d * pxs / 2.2, 0.0, 1.0);
        float a = k * (0.06 + 0.20 * pow(max(n.y, 0.0), 1.5));
        vec3 gc = mix(bot, vec3(1.0), 0.45);
        o += vec4(gc, 1.0) * a * (1.0 - cover);
    }
    frag = o * uOpacity;
}
