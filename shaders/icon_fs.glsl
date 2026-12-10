#version 300 es
precision highp float;
// Procedural vector icons drawn with signed distance fields.
//   id <  100 : full-colour app icon on a squircle tile
//   id >= 100 : glyphs. 100-104,107-117 are monochrome (uColor), 105-106 colour.
in vec2 vPos;
uniform vec4  uBox;
uniform int   uIcon;
uniform vec4  uColor;
uniform float uScale;
uniform float uOpacity;
out vec4 frag;

const float PI = 3.14159265;
float AA;
vec4 acc;   // straight-alpha accumulator

float sdBox(vec2 p, vec2 b) { vec2 d = abs(p) - b; return length(max(d, 0.0)) + min(max(d.x, d.y), 0.0); }
float sdRBox(vec2 p, vec2 b, float r) { return sdBox(p, b - r) - r; }
float sdCircle(vec2 p, float r) { return length(p) - r; }
float sdSeg(vec2 p, vec2 a, vec2 b) {
    vec2 pa = p - a, ba = b - a;
    float h = clamp(dot(pa, ba) / dot(ba, ba), 0.0, 1.0);
    return length(pa - ba * h);
}
float cov(float d) { return clamp(0.5 - d / AA, 0.0, 1.0); }
void put(vec3 c, float a) { acc.rgb = mix(acc.rgb, c, a); acc.a = acc.a + a * (1.0 - acc.a); }
vec2 rot(vec2 p, float a) { float c = cos(a), s = sin(a); return vec2(c * p.x - s * p.y, s * p.x + c * p.y); }
vec3 hsv(float h, float s, float v) {
    vec3 k = clamp(abs(mod(h * 6.0 + vec3(0, 4, 2), 6.0) - 3.0) - 1.0, 0.0, 1.0);
    return v * mix(vec3(1.0), k, s);
}
float squircle(vec2 q, float r) {
    vec2 a = abs(q) / r;
    return (pow(pow(a.x, 5.0) + pow(a.y, 5.0), 0.2) - 1.0) * r;
}
void tile(vec2 q, vec3 top, vec3 bot) {
    float t = q.y * 0.5 + 0.5;
    put(mix(bot, top, t), cov(squircle(q, 0.88)));
}
float tileMask(vec2 q) { return cov(squircle(q, 0.88)); }

void folder(vec2 q, vec3 back, vec3 front) {
    float b = min(sdRBox(q - vec2(0.0, 0.04), vec2(0.62, 0.40), 0.08),
                  sdRBox(q - vec2(-0.34, 0.40), vec2(0.26, 0.10), 0.07));
    put(back, cov(b));
    float f = sdRBox(q - vec2(0.0, -0.10), vec2(0.64, 0.36), 0.08);
    put(mix(front * 0.93, front, q.y * 0.5 + 0.5), cov(f));
}

void main() {
    vec2 c = uBox.xy + uBox.zw * 0.5;
    vec2 q = (vPos - c) / (uBox.zw * 0.5);
    q.y = -q.y;
    AA = 2.0 / (uBox.z * uScale);
    acc = vec4(0.0);
    int id = uIcon;

    if (id == 0) {                       // Files: folder on blue
        tile(q, vec3(0.40, 0.76, 1.00), vec3(0.08, 0.42, 0.95));
        folder(q * 1.15, vec3(0.70, 0.88, 1.0), vec3(0.95, 0.98, 1.0));
    } else if (id == 1) {                // Browser: compass
        tile(q, vec3(1.0), vec3(0.88, 0.89, 0.92));
        float r = length(q);
        put(mix(vec3(0.05, 0.36, 0.92), vec3(0.25, 0.75, 1.0), q.y * 0.5 + 0.5), cov(r - 0.68));
        float a = atan(q.y, q.x);
        float tick = step(abs(fract(a / (2.0 * PI) * 48.0 + 0.5) - 0.5), 0.12);
        put(vec3(1.0), tick * cov(abs(r - 0.60) - 0.05) * 0.85);
        vec2 n = rot(q, -PI * 0.25);
        float d = (abs(n.x) / 0.52 + abs(n.y) / 0.10 - 1.0) * 0.09;
        put(n.x > 0.0 ? vec3(1.0, 0.24, 0.22) : vec3(0.96), cov(d));
        put(vec3(0.3), cov(r - 0.04));
    } else if (id == 2) {                // Mail
        tile(q, vec3(0.38, 0.78, 1.0), vec3(0.10, 0.48, 0.98));
        put(vec3(1.0), cov(sdRBox(q, vec2(0.60, 0.40), 0.07)));
        float fl = min(sdSeg(q, vec2(-0.56, 0.36), vec2(0.0, -0.04)), sdSeg(q, vec2(0.56, 0.36), vec2(0.0, -0.04)));
        put(vec3(0.70, 0.82, 0.95), cov(fl - 0.025) * step(abs(q.x), 0.6));
    } else if (id == 3) {                // Music
        tile(q, vec3(1.0, 0.42, 0.48), vec3(0.93, 0.15, 0.30));
        float h1 = length((q - vec2(-0.26, -0.36)) * vec2(1.0, 1.35)) - 0.17;
        float h2 = length((q - vec2(0.34, -0.24)) * vec2(1.0, 1.35)) - 0.17;
        float s1 = sdBox(q - vec2(-0.12, 0.02), vec2(0.04, 0.38));
        float s2 = sdBox(q - vec2(0.48, 0.14), vec2(0.04, 0.38));
        float beam = sdSeg(q, vec2(-0.12, 0.36), vec2(0.48, 0.48)) - 0.08;
        put(vec3(1.0), cov(min(min(min(h1, h2), min(s1, s2)), beam)));
    } else if (id == 4) {                // Photos: petals
        tile(q, vec3(1.0), vec3(0.94, 0.94, 0.96));
        for (int i = 0; i < 8; i++) {
            float th = float(i) * PI * 0.25;
            vec2 r = rot(q, -th) - vec2(0.30, 0.0);
            float d = length(r * vec2(1.0, 1.55)) - 0.27;
            put(hsv(float(i) / 8.0 + 0.02, 0.75, 1.0), cov(d) * 0.72);
        }
    } else if (id == 5) {                // Terminal
        tile(q, vec3(0.24, 0.24, 0.27), vec3(0.09, 0.09, 0.10));
        put(vec3(0.38), cov(abs(squircle(q, 0.84)) - 0.012) * tileMask(q));
        float chev = min(sdSeg(q, vec2(-0.48, 0.28), vec2(-0.20, 0.06)), sdSeg(q, vec2(-0.20, 0.06), vec2(-0.48, -0.16)));
        float us = sdSeg(q, vec2(-0.10, -0.18), vec2(0.22, -0.18));
        put(vec3(0.92, 0.95, 0.92), cov(min(chev, us) - 0.055));
    } else if (id == 6) {                // Notes
        tile(q, vec3(1.0), vec3(0.97, 0.96, 0.92));
        put(vec3(1.0, 0.80, 0.22), tileMask(q) * step(0.46, q.y));
        for (int i = 0; i < 4; i++) {
            float y = 0.24 - float(i) * 0.2;
            put(vec3(0.80, 0.80, 0.80), cov(sdBox(q - vec2(0.0, y), vec2(0.58, 0.012))));
        }
        put(vec3(0.78, 0.6, 0.1), cov(abs(q.y - 0.46) - 0.012) * tileMask(q) * 0.5);
    } else if (id == 7) {                // Calendar (numbers are drawn as text on top)
        tile(q, vec3(1.0), vec3(0.95, 0.95, 0.96));
    } else if (id == 8) {                // Settings: gear
        tile(q, vec3(0.64, 0.65, 0.69), vec3(0.36, 0.37, 0.41));
        float r = length(q), a = atan(q.y, q.x);
        float R = 0.54 + 0.10 * smoothstep(-0.25, 0.25, cos(a * 12.0));
        put(mix(vec3(0.70, 0.71, 0.74), vec3(0.95, 0.95, 0.97), q.y * 0.5 + 0.5), cov(r - R));
        put(vec3(0.42, 0.43, 0.47), cov(r - 0.34));
        float R2 = 0.26 + 0.05 * smoothstep(-0.3, 0.3, cos(a * 8.0 + 0.4));
        put(vec3(0.82, 0.83, 0.86), cov(r - R2));
        put(vec3(0.36, 0.37, 0.41), cov(r - 0.10));
    } else if (id == 9) {                // Maps
        tile(q, vec3(0.62, 0.86, 0.52), vec3(0.46, 0.76, 0.40));
        put(vec3(0.38, 0.68, 0.98), tileMask(q) * cov(q.x + 0.45 * q.y + 0.25));
        float road = sdSeg(q, vec2(-0.2, -1.0), vec2(0.6, 1.0)) - 0.07;
        put(vec3(1.0, 0.95, 0.80), cov(road) * tileMask(q));
        put(vec3(0.96, 0.72, 0.2), cov(abs(sdSeg(q, vec2(-0.2, -1.0), vec2(0.6, 1.0))) - 0.015) * tileMask(q));
        float pin = min(sdCircle(q - vec2(-0.12, 0.30), 0.19),
                        sdSeg(q, vec2(-0.12, 0.25), vec2(-0.12, -0.05)) - 0.05);
        put(vec3(0.95, 0.22, 0.22), cov(pin));
        put(vec3(1.0), cov(sdCircle(q - vec2(-0.12, 0.30), 0.07)));
    } else if (id == 10) {               // Trash: frosted bin, no tile
        vec2 b = q - vec2(0.0, -0.08);
        float w = 0.50 - 0.08 * (0.5 - b.y * 0.7);
        float body = sdRBox(b, vec2(w, 0.72), 0.10);
        put(mix(vec3(0.70, 0.72, 0.76), vec3(0.95, 0.96, 0.98), q.y * 0.5 + 0.5), cov(body) * 0.92);
        float rib = abs(fract(b.x * 5.0 + 0.5) - 0.5);
        put(vec3(0.55, 0.57, 0.62), cov(rib / 5.0 - 0.012) * cov(body + 0.12) * 0.7);
        put(vec3(0.86, 0.87, 0.90), cov(sdRBox(q - vec2(0.0, 0.74), vec2(0.60, 0.07), 0.05)));
        put(vec3(0.6), cov(abs(sdRBox(q - vec2(0.0, 0.74), vec2(0.60, 0.07), 0.05)) - 0.01));
    } else if (id == 11) {               // App launcher grid
        tile(q, vec3(0.94, 0.94, 0.97), vec3(0.80, 0.81, 0.86));
        for (int i = 0; i < 9; i++) {
            vec2 g = vec2(float(i % 3) - 1.0, float(i / 3) - 1.0) * 0.42;
            put(hsv(float(i) / 9.0, 0.65, 0.98), cov(sdRBox(q - g, vec2(0.15), 0.06)));
        }
    } else if (id == 12) {               // Activity Monitor: a green load line on a dark screen
        tile(q, vec3(0.29, 0.29, 0.32), vec3(0.09, 0.09, 0.10));
        float scr = sdRBox(q - vec2(0.0, 0.02), vec2(0.60, 0.50), 0.10);
        put(vec3(0.03, 0.03, 0.04), cov(scr));
        for (int i = 0; i < 3; i++)
            put(vec3(0.20), cov(sdBox(q - vec2(0.0, -0.28 + float(i) * 0.30), vec2(0.56, 0.008))) * 0.8);
        vec2 p0 = vec2(-0.50, -0.02), p1 = vec2(-0.26, -0.02), p2 = vec2(-0.14, 0.30), p3 = vec2(0.02, -0.34);
        vec2 p4 = vec2(0.16, 0.16), p5 = vec2(0.26, -0.02), p6 = vec2(0.50, -0.02);
        float g = min(min(min(sdSeg(q, p0, p1), sdSeg(q, p1, p2)), min(sdSeg(q, p2, p3), sdSeg(q, p3, p4))),
                      min(sdSeg(q, p4, p5), sdSeg(q, p5, p6)));
        put(vec3(0.19, 0.82, 0.35), cov(g - 0.045));
    } else if (id == 100) {              // logo: sphere with highlight
        float d = max(sdCircle(q, 0.82), -sdCircle(q - vec2(-0.28, 0.30), 0.22));
        float ring = abs(length((q - vec2(0.0, 0.0)) * vec2(1.0, 2.6)) - 0.80) - 0.06;
        put(uColor.rgb, cov(d));
        acc.a *= 1.0 - cov(ring) * step(abs(q.y), 0.5) * 0.9;
    } else if (id == 101) {              // wifi
        vec2 o = q - vec2(0.0, -0.62);
        float r = length(o), a = abs(atan(o.x, o.y));
        float arcs = min(abs(r - 0.62) - 0.11, abs(r - 1.12) - 0.11);
        put(uColor.rgb, max(cov(arcs) * step(a, 0.78), cov(r - 0.17)));
    } else if (id == 102) {              // battery
        float outline = abs(sdRBox(q - vec2(-0.08, 0.0), vec2(0.78, 0.42), 0.16)) - 0.055;
        float level = sdRBox(q - vec2(-0.20, 0.0), vec2(0.56, 0.27), 0.08);
        float nub = sdRBox(q - vec2(0.80, 0.0), vec2(0.06, 0.14), 0.04);
        put(uColor.rgb, max(cov(outline) * 0.55, cov(min(level, nub))));
    } else if (id == 103) {              // search
        float ring = abs(sdCircle(q - vec2(-0.14, 0.14), 0.44)) - 0.10;
        float handle = sdSeg(q, vec2(0.20, -0.20), vec2(0.66, -0.66)) - 0.12;
        put(uColor.rgb, cov(min(ring, handle)));
    } else if (id == 104) {              // control centre toggles
        float t1 = abs(sdRBox(q - vec2(0.0, 0.40), vec2(0.78, 0.28), 0.28)) - 0.07;
        float k1 = sdCircle(q - vec2(-0.44, 0.40), 0.17);
        float t2 = sdRBox(q - vec2(0.0, -0.40), vec2(0.78, 0.28), 0.28);
        float k2 = sdCircle(q - vec2(0.44, -0.40), 0.17);
        put(uColor.rgb, max(cov(min(t1, k1)), cov(max(t2, -k2 + 0.0))));
    } else if (id == 105) {              // folder glyph (colour)
        folder(q, vec3(0.36, 0.66, 0.96), vec3(0.50, 0.78, 1.0));
    } else if (id == 106) {              // document glyph (colour)
        vec2 p = q - vec2(0.0, 0.0);
        float page = max(sdRBox(p, vec2(0.56, 0.78), 0.05), (p.x + p.y) - 0.96);
        put(vec3(0.62), cov(abs(page) - 0.012) + cov(page) * 0.0);
        put(vec3(1.0), cov(page + 0.012));
        put(vec3(0.85), cov(max(sdBox(p - vec2(0.36, 0.58), vec2(0.22)), -(p.x + p.y) + 0.94)));
        for (int i = 0; i < 5; i++) {
            float y = 0.30 - float(i) * 0.20;
            put(vec3(0.78), cov(sdBox(p - vec2(-0.06, y), vec2(0.34, 0.018))));
        }
    } else if (id == 107 || id == 108) { // chevrons
        float s = id == 107 ? 1.0 : -1.0;
        float d = min(sdSeg(q, vec2(0.22 * s, 0.6), vec2(-0.25 * s, 0.0)), sdSeg(q, vec2(-0.25 * s, 0.0), vec2(0.22 * s, -0.6)));
        put(uColor.rgb, cov(d - 0.1));
    } else if (id == 109) {              // grid view
        float d = 1e9;
        for (int i = 0; i < 4; i++) {
            vec2 g = vec2(float(i % 2) - 0.5, float(i / 2) - 0.5) * 0.9;
            d = min(d, sdRBox(q - g, vec2(0.3), 0.08));
        }
        put(uColor.rgb, cov(d));
    } else if (id == 110) {              // list view
        float d = 1e9;
        for (int i = 0; i < 3; i++) d = min(d, sdRBox(q - vec2(0.18, 0.55 - float(i) * 0.55), vec2(0.6, 0.09), 0.08));
        for (int i = 0; i < 3; i++) d = min(d, sdCircle(q - vec2(-0.66, 0.55 - float(i) * 0.55), 0.11));
        put(uColor.rgb, cov(d));
    } else if (id == 111) {              // house
        float roof = sdSeg(q, vec2(-0.75, 0.05), vec2(0.0, 0.72));
        roof = min(roof, sdSeg(q, vec2(0.75, 0.05), vec2(0.0, 0.72))) - 0.1;
        float walls = abs(sdBox(q - vec2(0.0, -0.32), vec2(0.5, 0.42))) - 0.09;
        walls = max(walls, -(q.y - 0.0) - 0.9);
        float door = sdBox(q - vec2(0.0, -0.48), vec2(0.13, 0.26));
        put(uColor.rgb, cov(min(min(roof, walls), door)));
    } else if (id == 112) {              // monitor
        float scr = abs(sdRBox(q - vec2(0.0, 0.18), vec2(0.82, 0.56), 0.1)) - 0.09;
        float stand = sdBox(q - vec2(0.0, -0.62), vec2(0.34, 0.07));
        float neck = sdBox(q - vec2(0.0, -0.48), vec2(0.08, 0.12));
        put(uColor.rgb, cov(min(min(scr, stand), neck)));
    } else if (id == 113) {              // document outline
        float page = max(sdRBox(q, vec2(0.56, 0.80), 0.1), (q.x + q.y) - 0.98);
        float fold = max(sdSeg(q, vec2(0.18, 0.80), vec2(0.56, 0.42)) - 0.07, -0.0);
        put(uColor.rgb, cov(min(abs(page) - 0.08, fold)));
    } else if (id == 114) {              // download arrow in circle
        float ring = abs(sdCircle(q, 0.78)) - 0.09;
        float stem = sdSeg(q, vec2(0.0, 0.42), vec2(0.0, -0.38)) - 0.09;
        float head = min(sdSeg(q, vec2(-0.30, -0.08), vec2(0.0, -0.40)), sdSeg(q, vec2(0.30, -0.08), vec2(0.0, -0.40))) - 0.09;
        put(uColor.rgb, cov(min(ring, min(stem, head))));
    } else if (id == 115) {              // apps: "A"-ish rocket of squares
        float d = 1e9;
        for (int i = 0; i < 4; i++) {
            vec2 g = vec2(float(i % 2) - 0.5, float(i / 2) - 0.5) * 0.92;
            d = min(d, abs(sdRBox(q - g, vec2(0.32), 0.12)) - 0.07);
        }
        put(uColor.rgb, cov(d));
    } else if (id == 116) {              // disk
        float body = abs(sdRBox(q, vec2(0.85, 0.48), 0.16)) - 0.08;
        float led = sdCircle(q - vec2(0.52, -0.16), 0.08);
        float slot = sdBox(q - vec2(-0.25, -0.16), vec2(0.38, 0.04));
        put(uColor.rgb, cov(min(body, min(led, slot))));
    } else if (id == 117) {              // globe
        float r = length(q);
        float ring = abs(r - 0.80) - 0.08;
        float eq = max(abs(q.y) - 0.06, r - 0.8);
        float mer = max(abs(length(q * vec2(2.4, 1.0)) - 0.80) - 0.08, r - 0.8);
        float lat = max(abs(abs(q.y) - 0.42) - 0.06, r - 0.8);
        put(uColor.rgb, cov(min(min(ring, eq), min(mer, lat))));
    } else if (id == 118) {              // traffic light: close (x)
        float d = min(sdSeg(q, vec2(-0.42, -0.42), vec2(0.42, 0.42)), sdSeg(q, vec2(-0.42, 0.42), vec2(0.42, -0.42)));
        put(uColor.rgb, cov(d - 0.11));
    } else if (id == 119) {              // traffic light: minimise (-)
        put(uColor.rgb, cov(sdSeg(q, vec2(-0.5, 0.0), vec2(0.5, 0.0)) - 0.11));
    } else if (id == 120) {              // traffic light: zoom (two corner triangles)
        float t1 = max(max(-q.x - 0.45, q.y - 0.45), (q.x - q.y) * 0.7071 - 0.02);
        float t2 = max(max(q.x - 0.45, -q.y - 0.45), (q.y - q.x) * 0.7071 - 0.02);
        put(uColor.rgb, cov(min(t1, t2) - 0.0));
    } else if (id == 121) {              // bluetooth rune
        float d = sdSeg(q, vec2(-0.02, 0.86), vec2(-0.02, -0.86));
        d = min(d, sdSeg(q, vec2(-0.02, 0.86), vec2(0.42, 0.44)));
        d = min(d, sdSeg(q, vec2(0.42, 0.44), vec2(-0.46, -0.40)));
        d = min(d, sdSeg(q, vec2(-0.02, -0.86), vec2(0.42, -0.44)));
        d = min(d, sdSeg(q, vec2(0.42, -0.44), vec2(-0.46, 0.40)));
        put(uColor.rgb, cov(d - 0.09));
    } else if (id == 122) {              // nearby share: dot + two arcs below
        vec2 o = q - vec2(0.0, 0.10);
        float r = length(o), a = atan(o.x, -o.y);
        float arcs = min(abs(r - 0.42) - 0.08, abs(r - 0.76) - 0.08);
        put(uColor.rgb, max(cov(arcs) * step(abs(a), 0.95), cov(r - 0.16)));
    } else if (id == 123) {              // moon
        float d = max(sdCircle(q, 0.74), -sdCircle(q - vec2(0.36, 0.30), 0.60));
        put(uColor.rgb, cov(d));
    } else if (id == 124) {              // sun
        float d = sdCircle(q, 0.36);
        float a = atan(q.y, q.x);
        float sec = (floor(a / (PI / 4.0) + 0.5)) * (PI / 4.0);
        vec2 rq = rot(q, -sec);
        d = min(d, sdSeg(rq, vec2(0.56, 0.0), vec2(0.80, 0.0)) - 0.08);
        put(uColor.rgb, cov(d));
    } else if (id == 125) {              // speaker with waves
        float body = min(sdBox(q - vec2(-0.56, 0.0), vec2(0.16, 0.22)),
                         max(abs(q.y) - (0.22 + (q.x + 0.40) * 0.95), max(q.x - 0.06, -q.x - 0.40)));
        vec2 o = q - vec2(0.02, 0.0);
        float r = length(o);
        float w = min(abs(r - 0.40) - 0.07, abs(r - 0.68) - 0.07);
        w = max(w, -(o.x - abs(o.y) * 0.9));
        put(uColor.rgb, cov(min(body, w)));
    } else if (id == 126) {              // play
        float d = max(max(-q.x - 0.40, (q.x * 0.866 + abs(q.y) * 0.5) - 0.38), -1.0);
        put(uColor.rgb, cov(d - 0.04));
    } else if (id == 127) {              // tag
        vec2 p = rot(q, 0.785);
        float d = sdRBox(p - vec2(0.0, -0.10), vec2(0.36, 0.60), 0.10);
        d = min(d, max(sdBox(rot(p - vec2(0.0, 0.50), 0.785), vec2(0.255)), -p.y + 0.40));
        d = abs(d) - 0.075;
        d = min(d, abs(sdCircle(p - vec2(0.0, 0.40), 0.10)) - 0.06);
        put(uColor.rgb, cov(d));
    } else if (id == 128) {              // share: box + arrow up
        float box = abs(sdRBox(q - vec2(0.0, -0.28), vec2(0.58, 0.52), 0.10)) - 0.075;
        box = max(box, -sdBox(q - vec2(0.0, 0.20), vec2(0.24, 0.20)));
        float stem = sdSeg(q, vec2(0.0, -0.30), vec2(0.0, 0.84)) - 0.075;
        float head = min(sdSeg(q, vec2(-0.28, 0.58), vec2(0.0, 0.86)), sdSeg(q, vec2(0.28, 0.58), vec2(0.0, 0.86))) - 0.075;
        put(uColor.rgb, cov(min(box, min(stem, head))));
    } else if (id == 129) {              // ellipsis in a circle
        float d = abs(sdCircle(q, 0.82)) - 0.075;
        for (int i = -1; i <= 1; i++) d = min(d, sdCircle(q - vec2(float(i) * 0.36, 0.0), 0.10));
        put(uColor.rgb, cov(d));
    } else if (id == 130) {              // gear glyph
        float r = length(q), a = atan(q.y, q.x);
        float R = 0.66 + 0.16 * smoothstep(-0.3, 0.3, cos(a * 8.0));
        put(uColor.rgb, cov(max(r - R, -(r - 0.26))));
    } else if (id == 131) {              // lock
        float body = sdRBox(q - vec2(0.0, -0.30), vec2(0.58, 0.46), 0.12);
        float shackle = max(abs(sdCircle(q - vec2(0.0, 0.26), 0.36)) - 0.09, -(q.y - 0.20));
        shackle = min(shackle, max(abs(abs(q.x) - 0.36) - 0.09, max(q.y - 0.30, -q.y)));
        put(uColor.rgb, cov(min(body, shackle)));
    } else if (id == 132) {              // person
        float head = sdCircle(q - vec2(0.0, 0.40), 0.30);
        float bodyd = max(sdCircle(q - vec2(0.0, -0.86), 0.76), -q.y - 0.86);
        put(uColor.rgb, cov(min(head, bodyd)));
    } else if (id == 133) {              // hand / accessibility: figure in circle
        float d = abs(sdCircle(q, 0.84)) - 0.07;
        d = min(d, sdCircle(q - vec2(0.0, 0.42), 0.12));
        d = min(d, sdSeg(q, vec2(-0.46, 0.18), vec2(0.46, 0.18)) - 0.07);
        d = min(d, sdSeg(q, vec2(0.0, 0.18), vec2(0.0, -0.12)) - 0.07);
        d = min(d, min(sdSeg(q, vec2(0.0, -0.12), vec2(-0.24, -0.54)), sdSeg(q, vec2(0.0, -0.12), vec2(0.24, -0.54))) - 0.07);
        put(uColor.rgb, cov(d));
    } else if (id == 134) {              // palette / appearance: half-filled circle
        float c = sdCircle(q, 0.78);
        put(uColor.rgb, cov(abs(c) - 0.08));
        put(uColor.rgb, cov(max(c, q.x)));
    } else if (id == 135) {              // battery glyph vertical-ish / energy bolt
        float d = min(sdSeg(q, vec2(0.20, 0.86), vec2(-0.32, 0.0)), sdSeg(q, vec2(-0.32, 0.0), vec2(0.32, 0.0)));
        d = min(d, sdSeg(q, vec2(0.32, 0.0), vec2(-0.20, -0.86)));
        put(uColor.rgb, cov(d - 0.10));
    }

    float o = acc.a * uOpacity * (id >= 100 && id != 105 && id != 106 ? uColor.a : 1.0);
    frag = vec4(acc.rgb * o, o);
}
