#version 300 es
precision highp float;
// Procedural "Golden Gate" wallpaper: golden hour, seen from the rocky shore
// beneath the south end of the bridge. Hazy headlands and a low sun on the
// left, surf rolling in over the bay, sunlit boulders in the foreground, and
// the bridge in true perspective on the right: two cable planes, the deck's
// stiffening truss and underside, stepped towers with portal struts, a
// concrete pier and anchorage. Baked once into a texture.
in vec2 vUV;
uniform vec2 uRes;
out vec4 frag;

float A;          // aspect
float PX;         // one pixel in scene units (y spans 0..1, bottom to top)
const float HZ = 0.505;
vec2 SUN;

float hash(vec2 p) { p = fract(p * vec2(123.34, 456.21)); p += dot(p, p + 45.32); return fract(p.x * p.y); }
float noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), u.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), u.x), u.y);
}
float fbm(vec2 p) {
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 6; i++) { v += a * noise(p); p = p * 2.03 + 17.1; a *= 0.5; }
    return v;
}
// fbm with the lattice rotated every octave: no axis-aligned grid shows
// when its derivative is used for lighting
float fbmR(vec2 p) {
    const mat2 R = mat2(0.80, 0.60, -0.60, 0.80);
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 4; i++) { v += a * noise(p); p = R * p * 2.02 + 11.3; a *= 0.5; }
    return v;
}
float fbm3(vec2 p) {
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 3; i++) { v += a * noise(p); p = p * 2.07 + 5.3; a *= 0.5; }
    return v;
}
float edge(float d) { return clamp(0.5 - d / PX, 0.0, 1.0); }   // d < 0 inside
float sdSeg(vec2 p, vec2 a, vec2 b) {
    vec2 pa = p - a, ba = b - a;
    float h = clamp(dot(pa, ba) / dot(ba, ba), 0.0, 1.0);
    return length(pa - ba * h);
}
// anti-aliased line around f == 0, `halfPx` pixels thick on each side
float line(float f, float halfPx) {
    float w = max(fwidth(f), 1e-6);
    return clamp(halfPx - abs(f) / w + 0.5, 0.0, 1.0);
}

// ------------------------------------------------------------------ sky
vec3 sky(vec2 p) {
    float h = clamp((p.y - HZ) / (1.0 - HZ), 0.0, 1.0);
    vec3 c = mix(vec3(1.00, 0.76, 0.46), vec3(0.95, 0.74, 0.62), smoothstep(0.0, 0.18, h));
    c = mix(c, vec3(0.80, 0.74, 0.76), smoothstep(0.12, 0.50, h));
    c = mix(c, vec3(0.56, 0.60, 0.74), smoothstep(0.45, 1.00, h));
    vec2 d = p - SUN;
    c += vec3(1.0, 0.62, 0.25) * exp(-length(d * vec2(0.55, 1.1)) * 2.6) * 0.55;
    c += vec3(1.0, 0.86, 0.60) * exp(-length(d) * 9.0) * 0.55;
    // thin high cirrus catching the light
    vec2 q = vec2(p.x * 0.8 + fbm3(p * 3.0) * 0.4, p.y * 7.0);
    float cl = smoothstep(0.55, 0.85, fbm(q + 11.0)) * smoothstep(0.62, 0.8, p.y);
    c = mix(c, vec3(1.0, 0.86, 0.80), cl * 0.35);
    return c;
}

// --------------------------------------------------------------- bridge
vec2 V, DN, LAT;
const float S1 = 0.56, S2 = 0.205;     // tower depths (perspective scale)
const float TH = 1.55;                  // tower height above the deck
const float TB = -0.15;                 // bottom of the stiffening truss
const vec3 ORL = vec3(0.96, 0.40, 0.14);   // international orange, sunlit
const vec3 ORS = vec3(0.36, 0.09, 0.04);   // in shade

float Z1() { return 1.0 / S1; }
float Z2() { return 1.0 / S2; }
float cableY(float z) {
    float z1 = Z1(), z2 = Z2();
    if (z < z1) {                         // near side span, down to the anchorage behind us
        float u = clamp((z - 0.80) / (z1 - 0.80), 0.0, 1.0);
        return mix(-0.10, TH - 0.02, u * u);
    }
    if (z > z2) {
        float u = clamp((z - z2) / (9.0 - z2), 0.0, 1.0);
        return mix(TH - 0.02, -0.10, 1.0 - (1.0 - u) * (1.0 - u));
    }
    float k = (z - 0.5 * (z1 + z2)) / (0.5 * (z2 - z1));
    return mix(0.05, TH - 0.02, k * k);
}
// screen point of (depth s, height y above deck, lateral offset lat)
vec2 P(float s, float y, float lat) { return V + s * (DN + lat * LAT + vec2(0.0, y)); }
// inverse for the vertical plane at `lat`: returns (s, y)
vec2 planeSY(vec2 p, float lat) {
    vec2 B = DN + lat * LAT;
    vec2 d = p - V;
    float s = d.x / B.x;
    return vec2(s, d.y / max(s, 1e-4) - B.y);
}

// one cable plane: main cable, suspenders and the stiffening truss
vec4 cablePlane(vec2 p, float lat, float lit) {
    vec2 sy = planeSY(p, lat);
    float s = sy.x, y = sy.y;
    float valid = step(0.095, s) * step(s, 1.35);
    float z = 1.0 / max(s, 1e-3);
    vec4 o = vec4(0.0);
    vec3 orange = mix(ORS * 1.3, ORL, lit);

    // suspenders (fade into a haze where they get denser than ~3 px)
    float cy = cableY(z);
    float u = z / 0.065;
    float g = fract(u + 0.5) - 0.5;
    float dens = fwidth(u);
    float susp = line(g, max(0.45, 0.0025 * s / PX)) * (1.0 - smoothstep(0.18, 0.45, dens)) + 0.10 * smoothstep(0.18, 0.45, dens);
    susp *= step(0.0, y) * step(y, cy) * valid;
    o = mix(o, vec4(orange * 0.85, 1.0), susp * 0.85);

    // main cable
    float cab = line(y - cy, max(0.6, 0.018 * s / PX)) * valid;
    o = mix(o, vec4(mix(orange, vec3(1.0, 0.7, 0.45), 0.15 * lit), 1.0), cab);

    // stiffening truss: chords, posts and Warren diagonals over a dark web
    float band = clamp(min(y - TB, -y) / max(fwidth(y), 1e-5) + 0.5, 0.0, 1.0) * valid * step(z, 9.0);
    float tu = z / 0.07;
    float tv = (y - TB) / -TB;
    float members = max(line(y, max(0.6, 0.010 * s / PX)), line(y - TB, max(0.6, 0.010 * s / PX)));
    float denseT = smoothstep(0.25, 0.6, fwidth(tu));
    members = max(members, line(fract(tu + 0.5) - 0.5, max(0.5, 0.004 * s / PX)) * (1.0 - denseT));
    members = max(members, line((1.0 - abs(fract(tu) - 0.5) * 2.0) - tv, max(0.5, 0.004 * s / PX)) * (1.0 - denseT));
    vec3 web = mix(ORS * 0.9, orange * 0.6, denseT);
    vec4 truss = vec4(mix(web, orange * mix(0.95, 1.1, tv), max(members, denseT * 0.5)), 1.0);
    o = mix(o, truss, band);
    // lit railing on top of the deck
    float rail = clamp(min(y, 0.014 - y) / max(fwidth(y), 1e-5) + 0.5, 0.0, 1.0) * valid;
    o = mix(o, vec4(mix(orange, vec3(1.0, 0.8, 0.55), 0.35 * lit), 1.0), rail);
    return o;
}

// deck underside between the two planes
vec4 underside(vec2 p) {
    vec2 Dp = DN + vec2(0.0, TB);
    vec2 d = p - V;
    float det = Dp.x * LAT.y - Dp.y * LAT.x;
    float s = (d.x * LAT.y - d.y * LAT.x) / det;
    float m = (Dp.x * d.y - Dp.y * d.x) / det;
    float lat = m / max(s, 1e-4);
    float inside = step(0.095, s) * step(s, 1.4) * step(abs(lat), 0.5);
    float z = 1.0 / max(s, 1e-3);
    float beams = line(fract(z / 0.07 + 0.5) - 0.5, 0.8) * (1.0 - smoothstep(0.2, 0.5, fwidth(z / 0.07)));
    float str = line(fract((lat + 0.5) * 7.0 + 0.5) - 0.5, 0.6);
    vec3 c = ORS * (0.85 + 0.35 * (lat + 0.5));
    c = mix(c, ORL * 0.55, max(beams, str * 0.6));
    return vec4(c, inside);
}

// tower legs (lat = -0.5 near, +0.5 far) at depth si
vec4 towerLeg(vec2 p, float si, float lat, float hazeK) {
    float cx = V.x + si * (DN.x + lat * LAT.x);
    float yw = (p.y - V.y) / si - DN.y - lat * LAT.y;          // world height at this pixel
    float t = yw / TH;
    float hw = 0.046 * si * (1.0 - 0.10 * step(0.40, t) - 0.10 * step(0.66, t) - 0.08 * step(0.86, t));
    float dx = p.x - cx;
    float inside = edge(abs(dx) - hw) * step(-0.95, yw) * step(yw, TH + 0.01);
    float u = dx / hw;                                          // -1 left .. 1 right
    vec3 c = mix(ORL * 1.04, ORS * 1.5, smoothstep(-0.35, 0.85, u));
    c *= 1.0 - 0.35 * line(abs(u) - 0.42, 0.7);                 // recessed vertical panels
    c = mix(c, vec3(1.0, 0.72, 0.45), smoothstep(0.985, 1.0, t) * 0.4);
    c = mix(c, sky(p) * vec3(1.0, 0.85, 0.75), hazeK);
    return vec4(c, inside);
}

vec4 struts(vec2 p, float si, float hazeK) {
    float levels[6] = float[6](-0.55, -0.02, 0.40, 0.66, 0.86, 1.0);
    float cov = 0.0, shade = 0.0;
    for (int k = 0; k < 6; k++) {
        float yw = levels[k] * (k < 2 ? 1.0 : TH);
        float th = (k == 5 ? 0.075 : k < 2 ? 0.05 : 0.045) * si;
        vec2 a = P(si, yw, -0.5), b = P(si, yw, 0.5);
        float d = sdSeg(p, a, b) - th;
        float c = edge(d);
        if (c > cov) { cov = c; shade = clamp((p.y - (mix(a.y, b.y, 0.5) - th)) / (2.0 * th), 0.0, 1.0); }
    }
    vec3 col = mix(ORS * 1.6, ORL * 0.95, shade);
    col = mix(col, sky(p) * vec3(1.0, 0.85, 0.75), hazeK);
    return vec4(col, cov);
}

vec3 concrete(vec2 p, float lit) {
    float n = fbm3(p * 60.0);
    vec3 c = mix(vec3(0.42, 0.30, 0.24), vec3(0.96, 0.74, 0.52), lit);
    return c * (0.85 + 0.25 * n);
}

float smin(float a, float b, float k) {
    float h = clamp(0.5 + 0.5 * (b - a) / k, 0.0, 1.0);
    return mix(b, a, h) - k * h * (1.0 - h);
}
float rockSDF(vec2 p) {
    float ridge = abs(noise(vec2(p.x * 7.0, 1.3)) - 0.5) * 2.0;
    float slope = 0.45 * pow(smoothstep(0.56 * A, 1.0 * A, p.x), 0.8) + 0.06 * fbm3(vec2(p.x * 4.0, 7.0)) + 0.03 * ridge - 0.03;
    vec2 c1 = vec2(0.30 * A, 0.05), c2 = vec2(0.64 * A, 0.03);
    float a1 = atan(p.y - c1.y, p.x - c1.x), a2 = atan(p.y - c2.y, p.x - c2.x);
    float b1 = length((p - c1) * vec2(1.0, 1.15)) - 0.17 - 0.05 * fbm3(vec2(a1 * 1.6, 1.0));
    float b2 = length((p - c2) * vec2(1.0, 1.5)) - 0.075 - 0.03 * fbm3(vec2(a2 * 2.0, 5.0));
    float bottom = p.y - (0.03 + 0.05 * fbm3(vec2(p.x * 3.0, 2.0)) * smoothstep(0.0, 0.1 * A, p.x));
    // smooth union: no lighting seam where the boulders meet the slope
    return smin(smin(p.y - slope, b1, 0.025), smin(b2, bottom, 0.02), 0.02);
}

// ------------------------------------------------------------------ main
void main() {
    A = uRes.x / uRes.y;
    PX = 1.0 / uRes.y;
    vec2 p = vec2(vUV.x * A, vUV.y);
    SUN = vec2(A * 0.06, 0.585);
    V = vec2(0.60 * A, 0.53);
    DN = vec2(1.12 * A, 1.08) - V;
    LAT = vec2(0.16 * A, 0.10);

    vec3 col = sky(p);

    // distant headlands behind the bridge (right) and Marin hills (left)
    float far = HZ + 0.085 * smoothstep(0.44 * A, 0.58 * A, p.x) * (1.0 - 0.45 * smoothstep(0.62 * A, 0.80 * A, p.x)) + 0.045 * smoothstep(0.55 * A, 0.80 * A, p.x)
              + 0.022 * fbm(vec2(p.x * 6.0, 2.0)) - 0.008;
    if (p.y < far) {
        vec3 fc = mix(vec3(0.74, 0.47, 0.38), sky(vec2(p.x, HZ)), 0.50);
        fc *= 0.9 + 0.15 * fbm(p * vec2(18.0, 40.0));
        col = mix(col, fc, edge(p.y - far));
    }
    float back = HZ + 0.17 * (1.0 - smoothstep(0.0, 0.42 * A, p.x)) + 0.03 * fbm(vec2(p.x * 3.5, 1.0)) - 0.02;
    float front = HZ + 0.11 * (1.0 - smoothstep(0.02 * A, 0.33 * A, p.x)) + 0.025 * fbm(vec2(p.x * 7.0, 4.0)) - 0.03;
    col = mix(col, mix(vec3(0.86, 0.55, 0.36), sky(vec2(p.x, HZ + 0.05)), 0.40), edge(p.y - back));
    {
        float ridges = fbm(vec2(p.x * 10.0 + p.y * 14.0, p.y * 30.0));
        vec3 hc = vec3(0.70, 0.40, 0.24) * (0.72 + 0.42 * ridges);
        hc = mix(hc, vec3(1.0, 0.72, 0.42), 0.25 * exp(-length(p - SUN) * 3.0));
        col = mix(col, hc, edge(p.y - front));
    }
    // golden haze sitting on the water at the foot of the hills
    col = mix(col, vec3(1.0, 0.78, 0.52), smoothstep(HZ + 0.06, HZ - 0.01, p.y) * smoothstep(HZ - 0.06, HZ, p.y) * 0.45);

    // the bay
    if (p.y < HZ) {
        float dpt = (HZ - p.y) / HZ;
        float z = 1.0 / (HZ - p.y + 0.02);
        float n = fbm(vec2(p.x * z * 0.55, z * 1.5));
        float n2 = fbm(vec2(p.x * z * 1.6 + 3.0, z * 4.0));
        vec3 nearc = vec3(0.16, 0.20, 0.24), farc = vec3(0.94, 0.72, 0.52);
        vec3 wc = mix(farc, nearc, smoothstep(0.0, 0.75, dpt));
        wc = mix(wc, sky(vec2(p.x, HZ + 0.25)) * 0.8, 0.25 * (1.0 - dpt));
        wc *= 0.70 + 0.55 * n * (0.7 + 0.3 * n2);
        // warm sheen of the low sun across the water, strongest on the left
        float sheen = exp(-abs(p.x - SUN.x - 0.25) / (0.25 + dpt * 0.6)) * smoothstep(0.50, 0.85, n * 0.7 + n2 * 0.4);
        wc += vec3(1.0, 0.70, 0.38) * sheen * (1.1 - dpt * 0.7) * 0.8;
        // surf: lacy foam crests rolling in, and wash on the shore
        float shore = 0.16 + 0.035 * fbm3(vec2(p.x * 2.5, 0.0));
        float k = (p.y - shore) / 0.16;
        float crest = sin(k * 26.0 + fbm(p * vec2(5.0, 12.0)) * 5.0);
        float lace = smoothstep(0.42, 0.78, fbm(p * vec2(14.0, 46.0)));
        float foam = smoothstep(0.80, 0.98, crest) * lace * smoothstep(1.0, 0.0, k) * step(0.0, k);
        foam += smoothstep(0.05, -0.02, k) * smoothstep(0.30, 0.70, fbm(p * vec2(10.0, 24.0)));
        wc = mix(wc, vec3(1.0, 0.90, 0.80), clamp(foam, 0.0, 1.0) * 0.9);
        col = wc;
    }

    // ---- bridge, back to front
    float lit = 1.0;
    vec4 o;
    // far cable plane, then the far tower
    o = cablePlane(p, 0.5, 0.55);                 col = mix(col, o.rgb, o.a);
    o = towerLeg(p, S2, 0.5, 0.22);               col = mix(col, o.rgb, o.a);
    o = towerLeg(p, S1, 0.5, 0.0);                col = mix(col, o.rgb, o.a);
    o = underside(p);                             col = mix(col, o.rgb, o.a);
    o = struts(p, S2, 0.20);                      col = mix(col, o.rgb, o.a);
    o = struts(p, S1, 0.0);                       col = mix(col, o.rgb, o.a);
    o = towerLeg(p, S2, -0.5, 0.18);              col = mix(col, o.rgb, o.a);
    o = cablePlane(p, -0.5, lit);                 col = mix(col, o.rgb, o.a);
    o = towerLeg(p, S1, -0.5, 0.0);               col = mix(col, o.rgb, o.a);

    // small pier at the foot of the far tower
    {
        float xl = V.x + S2 * (DN.x - 0.5 * LAT.x) - 0.06 * S2, xr = V.x + S2 * (DN.x + 0.5 * LAT.x) + 0.06 * S2;
        float top = P(S2, -0.82, 0.0).y;
        float m = edge(max(max(xl - p.x, p.x - xr), max(p.y - top, HZ - 0.02 - p.y)));
        col = mix(col, mix(concrete(p, 0.6), sky(vec2(p.x, HZ)), 0.25), m);
    }
    // concrete pier under the near tower
    {
        float xl = V.x + S1 * (DN.x - 0.5 * LAT.x) - 0.075 * S1;
        float xr = V.x + S1 * (DN.x + 0.5 * LAT.x) + 0.075 * S1;
        float k = clamp((p.x - xl) / (xr - xl), 0.0, 1.0);
        float top = mix(P(S1, -0.80, -0.5).y, P(S1, -0.80, 0.5).y, k);
        float m = edge(max(max(xl - p.x, p.x - xr), p.y - top));
        col = mix(col, concrete(p, 1.0 - 0.55 * k), m);
    }
    // ---- foreground: rocky slope under the bridge (right) and boulders
    {
        float rock = rockSDF(p);
        float m = edge(rock);
        if (m > 0.0) {
            // macro normal from the silhouette (top faces catch the sun) + facets from noise
            float e = 0.006;
            vec2 g = vec2(rockSDF(p + vec2(e, 0.0)) - rockSDF(p - vec2(e, 0.0)),
                          rockSDF(p + vec2(0.0, e)) - rockSDF(p - vec2(0.0, e)));
            vec2 q = p * 6.0;
            float fe = 0.012;
            float h0 = fbmR(q), hx = fbmR(q + vec2(fe, 0.0)), hy = fbmR(q + vec2(0.0, fe));
            vec3 facet = normalize(vec3((h0 - hx) * (0.42 / fe), (hy - h0) * (0.42 / fe), 0.5));
            float depthIn = clamp(-rock / 0.10, 0.0, 1.0);
            vec2 n2 = normalize(g + 1e-6);                                  // outward silhouette normal
            float macroLit = clamp(dot(n2, normalize(vec2(-0.75, 0.66))) * 1.2, 0.0, 1.0) * (1.0 - 0.75 * depthIn);
            float facetLit = clamp(dot(facet, normalize(vec3(-0.80, 0.50, 0.35))), 0.0, 1.0);
            float k = clamp(0.62 * macroLit + 0.55 * pow(facetLit, 1.4), 0.0, 1.0);
            vec3 dark = vec3(0.10, 0.07, 0.055), litc = vec3(1.0, 0.64, 0.34);
            vec3 rc = mix(dark, litc, k);
            // grain: two rotated octaves so the value-noise lattice never lines up into blocks
            vec2 gq = mat2(0.80, -0.60, 0.60, 0.80) * p;
            float grain = 0.6 * noise(gq * 90.0) + 0.4 * noise(mat2(0.6, 0.8, -0.8, 0.6) * p * 170.0 + 3.7);
            rc *= 0.84 + 0.26 * fbm3(gq * 38.0) + 0.06 * (grain - 0.5);
            rc *= mix(0.5, 1.0, smoothstep(0.0, 0.14, p.y));          // contact shadow at the bottom
            col = mix(col, rc, m);
        }
    }

    // ---- grade
    vec2 v = vUV - 0.5;
    col *= 1.0 - 0.22 * dot(v * vec2(0.9, 1.1), v * vec2(0.9, 1.1));
    col = mix(col, col * vec3(1.04, 0.98, 0.92), 0.5);
    col = pow(clamp(col, 0.0, 1.0), vec3(1.02));
    col += (hash(gl_FragCoord.xy) - 0.5) / 255.0;
    frag = vec4(col, 1.0);
}
