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
out vec3 vWorldPos;
void main() {
  vWorldPos = aPos;
  gl_Position = vec4(aPos, 1.0);
  gl_PointSize = 2.0;
})";

const char *fs_src = R"(#version 330 core
in vec3 vWorldPos;
uniform vec4 uColor;
uniform vec4 uWeights;    // calm, focused, stable, unfocused
uniform float uActivation;
uniform float uColorBoost;
uniform float uAlphaScale;
uniform float uAsymmetry;
uniform float uTime;
out vec4 FragColor;

// Hash functions for spatial noise
float hash(vec2 p) {
  return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}
float hash3(vec3 p) {
  return fract(sin(dot(p, vec3(17.0, 59.0, 113.0))) * 43758.5453);
}
float vnoise(vec2 p) {
  vec2 i = floor(p);
  vec2 f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  float a = hash(i);
  float b = hash(i + vec2(1.0, 0.0));
  float c = hash(i + vec2(0.0, 1.0));
  float d = hash(i + vec2(1.0, 1.0));
  return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

void main() {
  // 4 region colors matching brain states
  vec3 regionColors[4] = vec3[4](
    vec3(0.15, 0.50, 1.00),   // serene: vivid blue
    vec3(1.00, 0.82, 0.20),   // flow: warm gold
    vec3(0.60, 0.25, 1.00),   // active: electric purple
    vec3(1.00, 0.18, 0.30)    // turbulent: hot red
  );

  // Region index encoded in z: 0.0, 0.25, 0.5, 0.75
  int region = clamp(int(round(vWorldPos.z * 4.0)), 0, 3);
  vec3 base = regionColors[region];

  // Subtle variation within a region so it's not flat
  float t = uTime * 0.15;
  float n = vnoise(vWorldPos.xy * 5.0 + vec2(t, vWorldPos.z * 30.0));
  base += (n - 0.5) * 0.08;

  // Keep colors vivid
  float l = dot(base, vec3(0.2126, 0.7152, 0.0722));
  vec3 color = mix(vec3(l), base, 0.95);

  color *= mix(0.5, 1.0, uActivation);

  // Asymmetry warm/cool shift
  float asym = clamp(uAsymmetry, -1.0, 1.0);
  color += mix(vec3(-0.10, 0.05, 0.15), vec3(0.15, 0.05, -0.10), asym * 0.5 + 0.5) * abs(asym);

  // Subtle dither
  float dither = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453);
  color += (dither - 0.5) * 0.02;

  color *= uColor.rgb;
  color *= uColorBoost;
  FragColor = vec4(color, uColor.a * uAlphaScale);
})";

const char *trail_vs = R"(#version 430 core
layout(std430, binding = 0) buffer History {
  vec4 historyPos[];
};
uniform int uHead;
uniform int uK;
uniform vec4 uColor;
flat out vec4 vColor;
flat out vec3 vWorldPos;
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
  vWorldPos = p0;  // use head position for consistent trail color
  vColor = uColor * vec4(1.0, 1.0, 1.0, 1.0 - float(seg) / float(max(segCount, 1)));
  gl_Position = vec4(pos, 1.0);
})";

const char *trail_fs = R"(#version 430 core
flat in vec4 vColor;
flat in vec3 vWorldPos;
uniform vec4 uWeights;    // calm, focused, stable, unfocused
uniform float uActivation;
uniform float uColorBoost;
uniform float uAlphaScale;
uniform float uAsymmetry;
uniform float uTime;
out vec4 FragColor;

float hash(vec2 p) {
  return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}
float vnoise(vec2 p) {
  vec2 i = floor(p);
  vec2 f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  float a = hash(i);
  float b = hash(i + vec2(1.0, 0.0));
  float c = hash(i + vec2(0.0, 1.0));
  float d = hash(i + vec2(1.0, 1.0));
  return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

void main() {
  vec3 regionColors[4] = vec3[4](
    vec3(0.15, 0.50, 1.00),
    vec3(1.00, 0.82, 0.20),
    vec3(0.60, 0.25, 1.00),
    vec3(1.00, 0.18, 0.30)
  );

  int region = clamp(int(round(vWorldPos.z * 4.0)), 0, 3);
  vec3 base = regionColors[region];

  float t = uTime * 0.15;
  float n = vnoise(vWorldPos.xy * 5.0 + vec2(t, vWorldPos.z * 30.0));
  base += (n - 0.5) * 0.08;

  float l = dot(base, vec3(0.2126, 0.7152, 0.0722));
  vec3 color = mix(vec3(l), base, 0.95);

  color *= mix(0.5, 1.0, uActivation);

  float asym = clamp(uAsymmetry, -1.0, 1.0);
  color += mix(vec3(-0.10, 0.05, 0.15), vec3(0.15, 0.05, -0.10), asym * 0.5 + 0.5) * abs(asym);

  float dither = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453);
  color += (dither - 0.5) * 0.02;

  color *= vColor.rgb;
  color *= uColorBoost;
  FragColor = vec4(color, vColor.a * uAlphaScale);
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
  // weight uniforms fetched in init_gl (trail_weights_loc_, trail_activation_loc_)
  return prog;
}
} // namespace

GLApp::GLApp(int width, int height) { init_gl(width, height); }

GLApp::~GLApp() {
  if (prog_) glDeleteProgram(prog_);
  if (vbo_) glDeleteBuffers(1, &vbo_);
  if (overlay_vbo_) glDeleteBuffers(1, &overlay_vbo_);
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
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  glfwSetWindowUserPointer(win, this);
  glGenVertexArrays(1, &vao_);
  glGenBuffers(1, &vbo_);
  glGenBuffers(1, &overlay_vbo_);
  prog_ = make_program();
  trail_prog_ = make_trail_program(trail_head_loc_, trail_k_loc_, trail_color_loc_);
  color_loc_ = glGetUniformLocation(prog_, "uColor");
  weights_loc_ = glGetUniformLocation(prog_, "uWeights");
  activation_loc_ = glGetUniformLocation(prog_, "uActivation");
  colorboost_loc_ = glGetUniformLocation(prog_, "uColorBoost");
  alpha_loc_ = glGetUniformLocation(prog_, "uAlphaScale");
  asymmetry_loc_ = glGetUniformLocation(prog_, "uAsymmetry");
  // trail shader alpha uses per-vertex alpha scaled separately
  trail_weights_loc_ = glGetUniformLocation(trail_prog_, "uWeights");
  trail_activation_loc_ = glGetUniformLocation(trail_prog_, "uActivation");
  trail_colorboost_loc_ = glGetUniformLocation(trail_prog_, "uColorBoost");
  trail_alpha_loc_ = glGetUniformLocation(trail_prog_, "uAlphaScale");
  trail_asymmetry_loc_ = glGetUniformLocation(trail_prog_, "uAsymmetry");
  time_loc_ = glGetUniformLocation(prog_, "uTime");
  trail_time_loc_ = glGetUniformLocation(trail_prog_, "uTime");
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
    if (weights_loc_ >= 0) glUniform4f(weights_loc_, wCalm_, wFocused_, wStable_, wUnfocused_);
    if (activation_loc_ >= 0) glUniform1f(activation_loc_, activation_);
    if (colorboost_loc_ >= 0) glUniform1f(colorboost_loc_, colorBoost_);
    if (alpha_loc_ >= 0) glUniform1f(alpha_loc_, alphaScale_);
    if (asymmetry_loc_ >= 0) glUniform1f(asymmetry_loc_, asymmetry_);
    if (time_loc_ >= 0) glUniform1f(time_loc_, time_);
    glDrawArrays(GL_POINTS, 0, static_cast<GLsizei>(count));
  }
}

void GLApp::draw_overlay(size_t count, const Vec3 *cpuData,
                         float r, float g, float b, float a) {
  if (!cpuData || count == 0) return;
  GLFWwindow *win = glfwGetCurrentContext();
  if (!win) return;
  glBindVertexArray(vao_);
  glBindBuffer(GL_ARRAY_BUFFER, overlay_vbo_);
  glBufferData(GL_ARRAY_BUFFER, count * sizeof(Vec3), cpuData, GL_DYNAMIC_DRAW);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vec3), (void *)0);
  glEnableVertexAttribArray(0);
  glUseProgram(prog_);
  if (color_loc_ >= 0) glUniform4f(color_loc_, r, g, b, a);
  if (weights_loc_ >= 0) glUniform4f(weights_loc_, wCalm_, wFocused_, wStable_, wUnfocused_);
  if (activation_loc_ >= 0) glUniform1f(activation_loc_, activation_);
  if (colorboost_loc_ >= 0) glUniform1f(colorboost_loc_, colorBoost_);
  if (alpha_loc_ >= 0) glUniform1f(alpha_loc_, alphaScale_);
  if (asymmetry_loc_ >= 0) glUniform1f(asymmetry_loc_, asymmetry_);
  if (time_loc_ >= 0) glUniform1f(time_loc_, time_);
  glDrawArrays(GL_POINTS, 0, static_cast<GLsizei>(count));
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
    if (weights_loc_ >= 0) glUniform4f(weights_loc_, wCalm_, wFocused_, wStable_, wUnfocused_);
    if (activation_loc_ >= 0) glUniform1f(activation_loc_, activation_);
    if (colorboost_loc_ >= 0) glUniform1f(colorboost_loc_, colorBoost_);
    if (alpha_loc_ >= 0) glUniform1f(alpha_loc_, alphaScale_);
    if (asymmetry_loc_ >= 0) glUniform1f(asymmetry_loc_, asymmetry_);
    if (time_loc_ >= 0) glUniform1f(time_loc_, time_);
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
  if (trail_weights_loc_ >= 0) glUniform4f(trail_weights_loc_, wCalm_, wFocused_, wStable_, wUnfocused_);
  if (trail_activation_loc_ >= 0) glUniform1f(trail_activation_loc_, activation_);
  if (trail_colorboost_loc_ >= 0) glUniform1f(trail_colorboost_loc_, colorBoost_);
  if (trail_alpha_loc_ >= 0) glUniform1f(trail_alpha_loc_, alphaScale_);
  if (trail_asymmetry_loc_ >= 0) glUniform1f(trail_asymmetry_loc_, asymmetry_);
  if (trail_time_loc_ >= 0) glUniform1f(trail_time_loc_, time_);
  glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, history_ssbo_);
  glDrawArraysInstanced(GL_LINES, 0, 2, static_cast<GLsizei>(instances));
}

void GLApp::set_color_weights(float wCalm, float wFocused, float wStable, float wUnfocused,
                              float activation, float colorBoost, float alphaScale,
                              float asymmetry, float time) {
  wCalm_ = wCalm;
  wFocused_ = wFocused;
  wStable_ = wStable;
  wUnfocused_ = wUnfocused;
  activation_ = activation;
  colorBoost_ = colorBoost;
  alphaScale_ = alphaScale;
  asymmetry_ = asymmetry;
  time_ = time;
}
#endif
