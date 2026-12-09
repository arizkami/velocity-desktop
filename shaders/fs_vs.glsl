#version 300 es
// Fullscreen pass. vUV.y = 0 at the bottom (GL convention).
layout(location = 0) in vec2 aPos;
out vec2 vUV;
void main() {
    vUV = aPos;
    gl_Position = vec4(aPos * 2.0 - 1.0, 0.0, 1.0);
}
