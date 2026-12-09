#version 300 es
layout(location = 0) in vec2 aPos;   // logical px
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aCol;
uniform vec2 uView;
uniform vec2 uOrigin;
out vec2 vUV;
out vec4 vCol;
void main() {
    vUV = aUV;
    vCol = aCol;
    vec2 c = (aPos - uOrigin) / uView * 2.0 - 1.0;
    gl_Position = vec4(c.x, -c.y, 0.0, 1.0);
}
