#ifdef USE_OPENGL
#include "gl_app.h"
#define GLFW_INCLUDE_NONE
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <iostream>
#include <string>
#include <stdexcept>

namespace {
const char *vs_src = R"(#version 330 core
layout(location = 0) in vec3 aPos;
void main() {
  gl_Position = vec4(aPos, 1.0);
  gl_PointSize = 2.0;
})";

const char *fs_src = R"(#version 330 core
uniform vec4 uColor;
out vec4 FragColor;
void main() {
  FragColor = uColor;
})";

const char *trail_vs = R"(#version 430 core
layout(std430, binding = 0) buffer History {
  vec4 historyPos[];
};
uniform int uHead;
uniform int uK;
uniform vec4 uColor;
flat out vec4 vColor;
void main() {
  int segCount = uK - 1;
  int instance = gl_InstanceID;
  int particle = instance / segCount;
  int seg = instance - particle * segCount;
  int idx0 = (uHead - seg + uK) % uK;
  int idx1 = (uHead - (seg + 1) + uK) % uK;
  vec3 p0 = historyPos[particle * uK + idx0].xyz;
  vec3 p1 = historyPos[particle * uK + idx1].xyz;
  vec3 pos = (gl_VertexID == 0) ? p0 : p1;
  vColor = uColor * vec4(1.0, 1.0, 1.0, 1.0 - float(seg) / float(max(segCount, 1)));
  gl_Position = vec4(pos, 1.0);
})";

const char *trail_fs = R"(#version 430 core
flat in vec4 vColor;
out vec4 FragColor;
void main() {
  FragColor = vColor;
})";

unsigned int compile_shader(unsigned int type, const char *src) {
  unsigned int id = glCreateShader(type);
  glShaderSource(id, 1, &src, nullptr);
  glCompileShader(id);
  int success = 0;
  glGetShaderiv(id, GL_COMPILE_STATUS, &success);
  if (!success) {
    char log[512];
    glGetShaderInfoLog(id, 512, nullptr, log);
    std::cerr << "Shader compile failed: " << log << "\n";
  }
  return id;
}

unsigned int make_program() {
  unsigned int vs = compile_shader(GL_VERTEX_SHADER, vs_src);
  unsigned int fs = compile_shader(GL_FRAGMENT_SHADER, fs_src);
  unsigned int prog = glCreateProgram();
  glAttachShader(prog, vs);
  glAttachShader(prog, fs);
  glLinkProgram(prog);
  int success = 0;
  glGetProgramiv(prog, GL_LINK_STATUS, &success);
  if (!success) {
    char log[512];
    glGetProgramInfoLog(prog, 512, nullptr, log);
    std::cerr << "Program link failed: " << log << "\n";
  }
  glDeleteShader(vs);
  glDeleteShader(fs);
  return prog;
}

unsigned int make_trail_program(int &head_loc, int &k_loc, int &color_loc) {
  unsigned int vs = compile_shader(GL_VERTEX_SHADER, trail_vs);
  unsigned int fs = compile_shader(GL_FRAGMENT_SHADER, trail_fs);
  unsigned int prog = glCreateProgram();
  glAttachShader(prog, vs);
  glAttachShader(prog, fs);
  glLinkProgram(prog);
  int success = 0;
  glGetProgramiv(prog, GL_LINK_STATUS, &success);
  if (!success) {
    char log[512];
    glGetProgramInfoLog(prog, 512, nullptr, log);
    std::cerr << "Trail program link failed: " << log << "\n";
  }
  glDeleteShader(vs);
  glDeleteShader(fs);
  head_loc = glGetUniformLocation(prog, "uHead");
  k_loc = glGetUniformLocation(prog, "uK");
  color_loc = glGetUniformLocation(prog, "uColor");
  return prog;
}
} // namespace

GLApp::GLApp(int width, int height) { init_gl(width, height); }

GLApp::~GLApp() {
  if (prog_) glDeleteProgram(prog_);
  if (vbo_) glDeleteBuffers(1, &vbo_);
  if (vao_) glDeleteVertexArrays(1, &vao_);
  glfwTerminate();
}

void GLApp::init_gl(int width, int height) {
  if (!glfwInit()) {
    throw std::runtime_error("Failed to init GLFW");
  }
  glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
  glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
  glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
  GLFWwindow *win = glfwCreateWindow(width, height, "Crown Viz", nullptr, nullptr);
  if (!win) {
    glfwTerminate();
    throw std::runtime_error("Failed to create GLFW window");
  }
  glfwMakeContextCurrent(win);
  glewExperimental = GL_TRUE;
  if (glewInit() != GLEW_OK) {
    throw std::runtime_error("Failed to initialize GLEW");
  }
  window_ = win;
  glViewport(0, 0, width, height);
  glDisable(GL_DEPTH_TEST);
  glEnable(GL_PROGRAM_POINT_SIZE);
  glfwSetWindowUserPointer(win, this);
  glGenVertexArrays(1, &vao_);
  glGenBuffers(1, &vbo_);
  prog_ = make_program();
  trail_prog_ = make_trail_program(trail_head_loc_, trail_k_loc_, trail_color_loc_);
  color_loc_ = glGetUniformLocation(prog_, "uColor");
  glGenBuffers(1, &history_ssbo_);
}

bool GLApp::running() const {
  return window_ && !glfwWindowShouldClose(window_);
}

void GLApp::poll() {
  glfwPollEvents();
}

void GLApp::allocate_buffer(size_t count) {
  glBindBuffer(GL_ARRAY_BUFFER, vbo_);
  glBufferData(GL_ARRAY_BUFFER, count * sizeof(Vec3), nullptr, GL_DYNAMIC_DRAW);
}

void GLApp::allocate_history(size_t count) {
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, history_ssbo_);
  glBufferData(GL_SHADER_STORAGE_BUFFER, count * sizeof(float) * 4, nullptr, GL_DYNAMIC_DRAW);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, history_ssbo_);
}

void GLApp::clear(float r, float g, float b, float a) {
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  glClearColor(r, g, b, a);
  glClear(GL_COLOR_BUFFER_BIT);
}

void GLApp::draw(size_t count, const Vec3 *cpuData,
                 float r, float g, float b, float a) {
  GLFWwindow *win = glfwGetCurrentContext();
  if (!win) return;
  if (count > 0) {
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    if (cpuData) {
      glBufferData(GL_ARRAY_BUFFER, count * sizeof(Vec3), cpuData, GL_DYNAMIC_DRAW);
    }
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vec3), (void *)0);
    glEnableVertexAttribArray(0);
    glUseProgram(prog_);
    if (color_loc_ >= 0) glUniform4f(color_loc_, r, g, b, a);
    glDrawArrays(GL_POINTS, 0, static_cast<GLsizei>(count));
  }
}

void GLApp::draw_lines(size_t count, const Vec3 *cpuData, float width,
                       float r, float g, float b, float a) {
  GLFWwindow *win = glfwGetCurrentContext();
  if (!win) return;
  if (count > 0) {
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, count * sizeof(Vec3), cpuData, GL_DYNAMIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vec3), (void *)0);
    glEnableVertexAttribArray(0);
    glUseProgram(prog_);
    if (color_loc_ >= 0) glUniform4f(color_loc_, r, g, b, a);
    glLineWidth(width);
    glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(count));
  }
}

void GLApp::draw_trails_instanced(size_t particleCount, int historyLen, int head,
                                  float r, float g, float b, float a) {
  if (historyLen < 2 || particleCount == 0) return;
  GLFWwindow *win = glfwGetCurrentContext();
  if (!win) return;
  int segments = historyLen - 1;
  size_t instances = particleCount * static_cast<size_t>(segments);
  glBindVertexArray(vao_);
  glUseProgram(trail_prog_);
  if (trail_head_loc_ >= 0) glUniform1i(trail_head_loc_, head);
  if (trail_k_loc_ >= 0) glUniform1i(trail_k_loc_, historyLen);
  if (trail_color_loc_ >= 0) glUniform4f(trail_color_loc_, r, g, b, a);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, history_ssbo_);
  glDrawArraysInstanced(GL_LINES, 0, 2, static_cast<GLsizei>(instances));
}
#endif
