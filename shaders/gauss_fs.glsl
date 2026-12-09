#version 300 es
precision highp float;
// One direction of a separable Gaussian blur (WacOS uses D2D's Gaussian:
// sigma 16 DIP for frosted surfaces, ~6 for Liquid Glass). Taps are paired
// and read between texels so the hardware bilinear filter does half the work.
in vec2 vUV;
uniform sampler2D uTex;
uniform vec2  uStep;     // one texel along the blur direction (UV)
uniform float uSigma;    // in texels
out vec4 frag;
void main() {
    float s = max(uSigma, 0.3);
    int R = int(ceil(s * 3.0));
    float k = -0.5 / (s * s);
    vec4 sum = texture(uTex, vUV);
    float wsum = 1.0;
    for (int i = 1; i <= 96; i += 2) {
        if (i > R) break;
        float w1 = exp(float(i * i) * k);
        float w2 = exp(float((i + 1) * (i + 1)) * k);
        float w = w1 + w2;
        float o = (float(i) * w1 + float(i + 1) * w2) / w;
        sum += (texture(uTex, vUV + uStep * o) + texture(uTex, vUV - uStep * o)) * w;
        wsum += 2.0 * w;
    }
    frag = sum / wsum;
}
