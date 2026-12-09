#version 300 es
precision mediump float;
in vec2 vUV;
uniform sampler2D uTex;
out vec4 frag;
void main() { frag = vec4(texture(uTex, vUV).rgb, 1.0); }
