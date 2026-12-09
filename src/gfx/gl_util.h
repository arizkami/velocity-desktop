#pragma once
#include <GLES3/gl3.h>
#include <string>
#include <unordered_map>

namespace gfx {

// A linked GLSL program with a lazily-filled uniform location cache.
class Program {
public:
    bool build(const char* name, const char* vs, const char* fs);
    void use() const { glUseProgram(id_); }
    GLint loc(const char* name);
    void set(const char* n, float v) { glUniform1f(loc(n), v); }
    void set(const char* n, int v) { glUniform1i(loc(n), v); }
    void set(const char* n, float a, float b) { glUniform2f(loc(n), a, b); }
    void set(const char* n, float a, float b, float c, float d) { glUniform4f(loc(n), a, b, c, d); }
    GLuint id() const { return id_; }

private:
    GLuint id_ = 0;
    std::string name_;
    std::unordered_map<std::string, GLint> cache_;
};

// Colour attachment + FBO pair.
struct RenderTarget {
    GLuint fbo = 0, tex = 0;
    int w = 0, h = 0;
    void create(int width, int height, GLenum filter = GL_LINEAR);
    void destroy();
};

} // namespace gfx
