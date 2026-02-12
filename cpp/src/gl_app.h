#pragma once

#ifdef USE_OPENGL
#include "particles.cuh"
#include <vector>

struct GLFWwindow;

class GLApp {
public:
  GLApp(int width, int height);
  ~GLApp();

  bool running() const;
  void poll();
  // Allocate buffer storage for the VBO (used by CUDA interop).
  void allocate_buffer(size_t count);
  // Allocate history SSBO for trails.
  void allocate_history(size_t count);
  void clear(float r, float g, float b, float a);
  // If cpuData is provided, buffer is updated from CPU. If nullptr, assumes VBO already contains GPU data.
  void draw(size_t count, const Vec3 *cpuData = nullptr,
            float r = 0.2f, float g = 0.8f, float b = 1.0f, float a = 1.0f);
  // Overlay draw using a separate VBO so CUDA-interoped particle buffer is untouched.
  void draw_overlay(size_t count, const Vec3 *cpuData,
                    float r = 0.2f, float g = 0.8f, float b = 1.0f, float a = 1.0f);
  void draw_lines(size_t count, const Vec3 *cpuData, float width = 1.5f,
                  float r = 0.2f, float g = 0.8f, float b = 1.0f, float a = 1.0f);
  // Instanced trail rendering using history SSBO.
  void draw_trails_instanced(size_t particleCount, int historyLen, int head,
                             float r = 0.8f, float g = 0.9f, float b = 1.0f, float a = 0.6f);
  // Set EEG-driven weights for shader-based coloring.
  void set_color_weights(float wCalm, float wFocused, float wStable, float wUnfocused,
                         float activation, float colorBoost, float alphaScale,
                         float asymmetry = 0.0f, float time = 0.0f);
  unsigned int vbo() const { return vbo_; }
  unsigned int history_buffer() const { return history_ssbo_; }
  GLFWwindow *window() const { return window_; }

private:
  void init_gl(int width, int height);
  unsigned int vao_ = 0;
  unsigned int vbo_ = 0;
  unsigned int overlay_vbo_ = 0;
  unsigned int prog_ = 0;
  unsigned int trail_prog_ = 0;
  unsigned int history_ssbo_ = 0;
  int color_loc_ = -1;
  int weights_loc_ = -1;
  int activation_loc_ = -1;
  int colorboost_loc_ = -1;
  int alpha_loc_ = -1;
  int trail_head_loc_ = -1;
  int trail_k_loc_ = -1;
  int trail_color_loc_ = -1;
  int trail_weights_loc_ = -1;
  int trail_activation_loc_ = -1;
  int trail_colorboost_loc_ = -1;
  int trail_alpha_loc_ = -1;
  int asymmetry_loc_ = -1;
  int trail_asymmetry_loc_ = -1;
  int time_loc_ = -1;
  int trail_time_loc_ = -1;
  GLFWwindow *window_ = nullptr;
  float wCalm_ = 0.0f, wFocused_ = 0.0f, wStable_ = 0.0f, wUnfocused_ = 0.0f, activation_ = 0.0f;
  float colorBoost_ = 1.0f;
  float alphaScale_ = 1.0f;
  float asymmetry_ = 0.0f;
  float time_ = 0.0f;
};
#else
// Stub when OpenGL is disabled.
class GLApp {
public:
  GLApp(int, int) {}
  bool running() const { return true; }
  void poll() {}
  void draw(size_t, const void * = nullptr) {}
  unsigned int vbo() const { return 0; }
  void allocate_buffer(size_t) {}
  void *window() const { return nullptr; }
};
#endif
