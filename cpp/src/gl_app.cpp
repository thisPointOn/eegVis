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
  glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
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
  color_loc_ = glGetUniformLocation(prog_, "uColor");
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
#endif
