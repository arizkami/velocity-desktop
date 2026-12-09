// Shared shape library, spliced in where a shader says `//@lib_shape`.
//
// Apple's "continuous" corner (squircle, 60 % corner smoothing, as in WacOS
// squircle.rs): the curve starts 1.6 R from the corner and eases into the
// straight edge instead of meeting it with a curvature jump. Modelled as a
// superellipse of extent E = 1.6 R whose 45-degree point matches the circle
// of radius R; when the box is too small for the full extent the smoothing
// shrinks (E -> R, exponent -> 2) so capsules and circles stay round.
float sdRRect(vec2 p, vec2 b, float r) {
    r = min(r, min(b.x, b.y));
    if (r <= 0.0) { vec2 q = abs(p) - b; return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0); }
    float s = clamp((min(b.x, b.y) - r) / (0.6 * r), 0.0, 1.0);
    float E = r * (1.0 + 0.6 * s);
    float n = -0.693147 / log(1.0 - 0.292893 * r / E);
    vec2 q = abs(p) - b + E;
    if (q.x > 0.0 && q.y > 0.0) {
        vec2 u = q / max(q.x, q.y);                    // scale for pow() stability
        float N = max(q.x, q.y) * pow(pow(u.x, n) + pow(u.y, n), 1.0 / n);
        vec2 g = pow(q / N, vec2(n - 1.0));            // gradient of the p-norm
        return (N - E) / max(length(g), 0.5);          // first-order true distance
    }
    return max(q.x, q.y) - E;
}
// outward unit normal of the shape at p
vec2 rrNormal(vec2 p, vec2 b, float r) {
    const float e = 0.35;
    vec2 n = vec2(sdRRect(p + vec2(e, 0.0), b, r) - sdRRect(p - vec2(e, 0.0), b, r),
                  sdRRect(p + vec2(0.0, e), b, r) - sdRRect(p - vec2(0.0, e), b, r));
    return n / max(length(n), 1e-5);
}
