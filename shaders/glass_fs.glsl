#version 300 es
precision highp float;
// Liquid Glass, following WacOS's backdrop.rs / backdrop_rg.rs pipeline:
//   backdrop -> Gaussian blur (sigma 0..16 px, from sharp / light / heavy
//   copies) -> lens displacement at the rim (Snell refraction, n = 1.5,
//   through a convex squircle bevel h(t) = (1 - (1-t)^4)^(1/4)) with
//   chromatic aberration (red bends 10 % more, blue 10 % less) -> vibrancy
//   (saturation) -> tint -> 5 % white veil -> 2.5 % noise -> edge light.
// Edge light:
//   * lens glass ("real"): specular rim, a sharp line at the edge plus a soft
//     glow up to 6 px inside, lit from above and a bit stronger at the bottom,
//     and a faint dark hairline;
//   * frosted glass: dark outer hairline + a light hairline that is brighter
//     at the top and bottom and almost vanishes on the sides (Tahoe dock rim).
in vec2 vPos;
uniform sampler2D uScene;      // sharp copy of the scene (full res)
uniform sampler2D uLight;      // Gaussian sigma = 6 px (half res)
uniform sampler2D uHeavy;      // Gaussian sigma = 16 px (quarter res)
uniform vec2  uFbSize;         // physical size of the scene framebuffer
uniform vec4  uBox;
uniform float uRadius;
uniform vec4  uTint;           // rgb + amount
uniform float uSaturation;
uniform float uBrightness;
uniform float uScale;
uniform float uOpacity;
uniform vec4  uRimCol;         // edge light colour + strength
uniform float uSigma;          // blur, logical px (0 = clear)
uniform float uLightSigma;     // sigma of uLight, logical px
uniform float uHeavySigma;     // sigma of uHeavy, logical px
uniform float uRefract;        // lens strength 0..1 (WacOS liquid_refracao, 0.6)
uniform float uChroma;         // chromatic aberration 0..1
uniform float uVeil;           // white veil (0.05)
uniform float uDark;           // dark appearance
uniform float uEdge;           // 0: skip the built-in edge light
uniform float uSee;            // 1: the compositor blurs the backdrop; draw tint + rim only
// Liquid shapes: with uBlobN > 0 the glass is the smooth union of uBlobN
// rounded rects (x, y, w, h + radius) instead of uBox / uRadius, so drops of
// glass pull together and merge like water as they come close (uBlobK = how
// far the attraction reaches, px). uBox is then their bounds; uThick the
// thickness the lens bevel follows.
uniform int   uBlobN;
uniform vec4  uBlob[6];
uniform float uBlobR[6];
uniform float uBlobK;
uniform float uThick;
// 1: blur what is already drawn inside the shape (alpha kept): panels blur in and out
uniform float uBlurOnly;
out vec4 frag;

//@lib_shape

// polynomial smooth minimum (Inigo Quilez): a neck of width ~k between shapes
float smin(float a, float b, float k) {
    if (k <= 0.0) return min(a, b);
    float h = max(k - abs(a - b), 0.0) / k;
    return min(a, b) - h * h * k * 0.25;
}

float shapeD(vec2 p) {
    if (uBlobN <= 0) {
        vec2 c = uBox.xy + uBox.zw * 0.5;
        return sdRRect(p - c, uBox.zw * 0.5, uRadius);
    }
    float d = 1e5;
    for (int i = 0; i < 6; i++) {
        if (i >= uBlobN) break;
        vec4 B = uBlob[i];
        float di = sdRRect(p - (B.xy + B.zw * 0.5), B.zw * 0.5, uBlobR[i]);
        d = i == 0 ? di : smin(d, di, uBlobK);
    }
    return d;
}

vec2 shapeN(vec2 p) {
    const float e = 0.35;
    vec2 n = vec2(shapeD(p + vec2(e, 0.0)) - shapeD(p - vec2(e, 0.0)),
                  shapeD(p + vec2(0.0, e)) - shapeD(p - vec2(0.0, e)));
    return n / max(length(n), 1e-5);
}

float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }

// how far the backdrop shifts at bevel depth t (0 = edge, 1 = flat), 0..1
float snell(float t) {
    float x = max(t, 1e-4), u = 1.0 - x, u3 = u * u * u;
    float slope = u3 / pow(max(1.0 - u3 * u, 1e-6), 0.75) * 2.5;
    float th = atan(slope);
    float tr = asin(sin(th) / 1.5);
    return tan(th - tr) / 1.11549;
}

vec3 backdrop(vec2 fragPx, vec2 offLogical) {
    // logical offsets are y-down; the framebuffer is y-up
    vec2 uv = (fragPx + vec2(offLogical.x, -offLogical.y) * uScale) / uFbSize;
    uv = clamp(uv, vec2(0.5) / uFbSize, 1.0 - vec2(0.5) / uFbSize);
    float s = uSigma;
    if (s <= 0.01) return texture(uScene, uv).rgb;
    if (s <= uLightSigma) return mix(texture(uScene, uv).rgb, texture(uLight, uv).rgb, s / uLightSigma);
    float k = clamp((s - uLightSigma) / (uHeavySigma - uLightSigma), 0.0, 1.0);
    return mix(texture(uLight, uv).rgb, texture(uHeavy, uv).rgb, k);
}

vec4 backdrop4(vec2 fragPx) {
    vec2 uv = clamp(fragPx / uFbSize, vec2(0.5) / uFbSize, 1.0 - vec2(0.5) / uFbSize);
    float s = uSigma;
    if (s <= 0.01) return texture(uScene, uv);
    if (s <= uLightSigma) return mix(texture(uScene, uv), texture(uLight, uv), s / uLightSigma);
    float k = clamp((s - uLightSigma) / (uHeavySigma - uLightSigma), 0.0, 1.0);
    return mix(texture(uLight, uv), texture(uHeavy, uv), k);
}

void main() {
    float d = shapeD(vPos);
    float cover = clamp(0.5 - d * uScale, 0.0, 1.0);
    if (cover <= 0.0) discard;
    if (uBlurOnly > 0.5) {   // drawn with blending off: the pixels become their blurred selves
        frag = backdrop4(gl_FragCoord.xy);
        return;
    }
    vec2 n = shapeN(vPos);
    float inside = max(-d, 0.0);
    float hh = uBlobN > 0 ? uThick : min(uBox.z, uBox.w);

    if (uSee > 0.5) {
        // premultiplied, over the compositor's blurred (and saturated) backdrop
        vec4 P = vec4(uTint.rgb * uTint.a, uTint.a);
        P = P * (1.0 - uVeil) + vec4(uVeil);
        float px1 = 1.0 / uScale;
        float hair1 = clamp(1.0 - abs(inside / px1 - 0.5), 0.0, 1.0);
        float t1 = clamp((vPos.y - uBox.y) / max(uBox.w, 1.0), 0.0, 1.0);
        if (uEdge > 0.5) {
            float hd = hair1 * (uDark > 0.5 ? 0.38 : 0.10);
            P = P * (1.0 - hd) + vec4(0.0, 0.0, 0.0, hd);
            float hi = (uDark > 0.5 ? 0.30 : 0.45), lo = (uDark > 0.5 ? 0.08 : 0.14);
            float a = t1 < 0.35 ? mix(hi, lo, t1 / 0.35) : t1 > 0.65 ? mix(lo, hi * 0.75, (t1 - 0.65) / 0.35) : lo;
            float al = hair1 * a * uRimCol.a;
            P = P * (1.0 - al) + vec4(uRimCol.rgb * al, al);
        }
        frag = P * cover * uOpacity;
        return;
    }

    // ---- lens: near the rim each point reads the screen further inside
    vec2 off = vec2(0.0);
    float lensK = 0.0;
    if (uRefract > 0.0) {
        float bezel = clamp(hh * 0.25, 4.0, 20.0);
        float dmax = min(hh * 0.8, 60.0) * (0.4 + uRefract);
        float t = clamp(inside / bezel, 0.0, 1.0);
        lensK = snell(t);
        off = -n * dmax * lensK;
    }
    vec3 b;
    if (uChroma > 0.0 && lensK > 0.002) {
        float kk = 0.10 * uChroma;
        b.r = backdrop(gl_FragCoord.xy, off * (1.0 + kk)).r;
        b.g = backdrop(gl_FragCoord.xy, off).g;
        b.b = backdrop(gl_FragCoord.xy, off * (1.0 - kk)).b;
    } else {
        b = backdrop(gl_FragCoord.xy, off);
    }

    // ---- vibrancy, tint, veil, grain
    float l = dot(b, vec3(0.2126, 0.7152, 0.0722));
    vec3 col = max(mix(vec3(l), b, uSaturation), 0.0) * uBrightness;
    col = mix(col, uTint.rgb, uTint.a);
    col = mix(col, vec3(1.0), uVeil);
    col = mix(col, vec3(hash(floor(gl_FragCoord.xy))), 0.025);

    // ---- edge light
    float px = 1.0 / uScale;                        // one physical px, logical
    float hair = clamp(1.0 - abs(inside / px - 0.5), 0.0, 1.0);   // inner 1-px stroke
    float t = clamp((vPos.y - uBox.y) / max(uBox.w, 1.0), 0.0, 1.0);
    if (uEdge < 0.5) {
        // caller draws its own rim
    } else if (uRefract > 0.0) {
        col = mix(col, vec3(0.0), hair * (uDark > 0.5 ? 0.18 : 0.03));
        float band = clamp(hh * 0.08, 2.0 * px, 6.0 * px);
        if (inside < band) {
            float soft = 1.0 - inside / band;
            soft = soft * soft * soft;
            float edge = 0.8 * exp(-inside / (0.55 * px)) + 0.16 * soft;
            float a = -n.y;                         // light from above
            float ang = 0.04 + 0.85 * pow(max(a, 0.0), 2.0) + 1.0 * pow(max(-a, 0.0), 2.0);
            float al = clamp(edge * ang * (uDark > 0.5 ? 0.80 : 0.85) * uRimCol.a, 0.0, 1.0);
            col = mix(col, uRimCol.rgb, al);
        }
    } else {
        col = mix(col, vec3(0.0), hair * (uDark > 0.5 ? 0.38 : 0.10));
        float hi = (uDark > 0.5 ? 0.24 : 0.42), lo = (uDark > 0.5 ? 0.06 : 0.12);
        float a = t < 0.35 ? mix(hi, lo, t / 0.35) : t > 0.65 ? mix(lo, hi * 0.75, (t - 0.65) / 0.35) : lo;
        col = mix(col, uRimCol.rgb, hair * a * uRimCol.a);
    }
    frag = vec4(clamp(col, 0.0, 1.0), 1.0) * cover * uOpacity;
}
