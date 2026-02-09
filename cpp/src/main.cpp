#include "cuda_features.cuh"
#include "gl_app.h"
#include "particles.cuh"
#include "ring_buffer.h"
#include "udp_receiver.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <thread>

#ifdef USE_OPENGL
#define GLEW_NO_GLU
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#endif
#ifdef USE_CUDA
#include <cuda_runtime.h>
#include <cuda_gl_interop.h>
#endif

int main() {
  const bool forceCpu = std::getenv("EEG_FORCE_CPU") != nullptr;
  if (forceCpu) {
    std::cout << "EEG_FORCE_CPU set: using CPU particle path." << std::endl;
  }
  constexpr int channels = 8;
  constexpr int capacity = 2048; // ~8 seconds at 256 Hz
  const char *channelNames[channels] = {"CP3", "C3", "F5", "PO3", "PO4", "F6", "C4", "CP4"};
  const ImVec4 scopeColors[channels] = {
      ImVec4(0.9f, 0.2f, 0.2f, 1.0f),  ImVec4(0.2f, 0.8f, 0.2f, 1.0f),
      ImVec4(0.2f, 0.6f, 0.9f, 1.0f),  ImVec4(0.9f, 0.5f, 0.2f, 1.0f),
      ImVec4(0.8f, 0.3f, 0.8f, 1.0f),  ImVec4(0.3f, 0.9f, 0.6f, 1.0f),
      ImVec4(0.9f, 0.8f, 0.2f, 1.0f),  ImVec4(0.6f, 0.6f, 1.0f, 1.0f)};
  enum class ViewMode { Particles, Scopes, Split };
  enum class VisualMode { Base, River };
  ViewMode mode = ViewMode::Particles;
  VisualMode visual = VisualMode::Base;
  const int scope_window = 256;
  std::vector<float> scope_latest;
  float userSpeedScale = 4.575f;
  float userSpeedMin = 0.5f;
  float userSpeedMax = 2.976f;
  float userSpeedJitter = 0.493f;
  float userDampScale = 0.922f;
  float userNoiseScale = 2.105f;
  float userNoiseAmplitude = 5.040f;
  float userNoiseRandomness = 0.153f;
  float userDirectionality = 0.0f;
  float userNoiseResponsiveness = 0.091f;
  float userNoiseFade = 0.015f;
  float userNoiseFadeSpeed = 0.001f;
  bool showNoiseMap = true;
  int trailSegments = 6;
  float noiseTime = 0.0f;
  float noisePreviewContrast = 3.714f;
  int particleCount = 8000;
  int desiredParticleCount = particleCount;
  RingBuffer buffer(channels, capacity);

  UdpConfig cfg;
  cfg.port = 9001;
  UdpReceiver receiver(cfg, buffer);
  receiver.start();

  std::vector<Vec3> positions(static_cast<size_t>(particleCount));
  std::vector<Vec3> velocities(static_cast<size_t>(particleCount));
  std::mt19937 rng(42);
  std::uniform_real_distribution<float> dist(-0.5f, 0.5f);
  auto initialize_particles = [&](int count) {
    positions.assign(static_cast<size_t>(count), Vec3{0, 0, 0});
    velocities.assign(static_cast<size_t>(count), Vec3{0, 0, 0});
    for (int i = 0; i < count; ++i) {
      positions[i] = {dist(rng), dist(rng), dist(rng)};
      velocities[i] = {0.0f, 0.0f, 0.0f};
    }
  };
  initialize_particles(particleCount);

#ifdef USE_CUDA
  Vec3 *d_pos = nullptr;
  Vec3 *d_vel = nullptr;
  if (!forceCpu) {
    cudaMalloc(&d_pos, particleCount * sizeof(Vec3));
    cudaMalloc(&d_vel, particleCount * sizeof(Vec3));
    cudaMemcpy(d_pos, positions.data(), particleCount * sizeof(Vec3),
               cudaMemcpyHostToDevice);
    cudaMemcpy(d_vel, velocities.data(), particleCount * sizeof(Vec3),
               cudaMemcpyHostToDevice);
  }
#endif

#ifdef USE_OPENGL
  GLApp app(1280, 720);
  app.allocate_buffer(particleCount);
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  (void)io;
  ImGui::StyleColorsDark();
  ImGui_ImplGlfw_InitForOpenGL(app.window(), true);
  ImGui_ImplOpenGL3_Init("#version 330");
#else
  GLApp app(0, 0);
#endif

#ifdef USE_CUDA
  cudaGraphicsResource *cudaVbo = nullptr;
  if (app.vbo() && !forceCpu) {
    if (cudaGraphicsGLRegisterBuffer(&cudaVbo, app.vbo(), cudaGraphicsMapFlagsWriteDiscard) != cudaSuccess) {
      std::cerr << "Failed to register VBO with CUDA, will use CPU path." << std::endl;
      cudaVbo = nullptr;
    } else {
      // Initialize VBO with starting positions so the first frame has valid data.
      cudaGraphicsMapResources(1, &cudaVbo, 0);
      Vec3 *mappedInit = nullptr;
      size_t mappedSize = 0;
      cudaGraphicsResourceGetMappedPointer(reinterpret_cast<void **>(&mappedInit), &mappedSize, cudaVbo);
      cudaMemcpy(mappedInit, positions.data(), particleCount * sizeof(Vec3), cudaMemcpyHostToDevice);
      cudaGraphicsUnmapResources(1, &cudaVbo, 0);
    }
  }
#endif

  std::cout << "Listening for raw EEG epochs on UDP port " << cfg.port << "...\n";
  auto lastTime = std::chrono::steady_clock::now();
  std::vector<float> latest;
  static BandPowers smooth{0, 0, 0, 0};
  size_t last_feature_idx = 0;
  bool announced_wait = false;
  bool have_features = false;
  float alpha_gain = 0.0f;
  float beta_gain = 0.0f;
  float red_noise = 0.0f;

  // Calibration accumulators
  enum class CalState { Calm, Active, Done };
  CalState calState = CalState::Calm;
  int calFrames = 0;
  const int calmFramesTarget = 30;   // ~2s @ 15 FPS feature updates
  const int activeFramesTarget = 30; // ~2s
  BandPowers calmSum{0, 0, 0, 0};
  BandPowers calmSq{0, 0, 0, 0};
  BandPowers activeSum{0, 0, 0, 0};
  bool baselineReady = false;
  BandPowers calmMean{0, 0, 0, 0};
  BandPowers calmStd{1, 1, 1, 1};
  while (app.running()) {
    app.poll();
#ifdef USE_OPENGL
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Once);
#endif
    auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - lastTime).count();
    lastTime = now;
    float fadeRate = std::clamp(userNoiseFade, 0.0f, 1.0f);
    float fadeSpeed = std::clamp(userNoiseFadeSpeed, 0.0f, 2.0f);
    noiseTime += dt * 0.1f * fadeSpeed;
    // Resize particles if requested.
    if (desiredParticleCount != particleCount) {
      particleCount = desiredParticleCount;
      initialize_particles(particleCount);
#ifdef USE_OPENGL
      app.allocate_buffer(particleCount);
#endif
#ifdef USE_CUDA
      if (d_pos) cudaFree(d_pos);
      if (d_vel) cudaFree(d_vel);
      d_pos = nullptr;
      d_vel = nullptr;
      if (!forceCpu) {
        cudaMalloc(&d_pos, particleCount * sizeof(Vec3));
        cudaMalloc(&d_vel, particleCount * sizeof(Vec3));
        cudaMemcpy(d_pos, positions.data(), particleCount * sizeof(Vec3),
                   cudaMemcpyHostToDevice);
        cudaMemset(d_vel, 0, particleCount * sizeof(Vec3));
        if (cudaVbo) {
          cudaGraphicsMapResources(1, &cudaVbo, 0);
          Vec3 *mappedInit = nullptr;
          size_t mappedSize = 0;
          cudaGraphicsResourceGetMappedPointer(reinterpret_cast<void **>(&mappedInit), &mappedSize, cudaVbo);
          cudaMemcpy(mappedInit, positions.data(), particleCount * sizeof(Vec3), cudaMemcpyHostToDevice);
          cudaGraphicsUnmapResources(1, &cudaVbo, 0);
        }
      }
#endif
    }
    size_t written = buffer.write_count();
    bool river_mode = (visual == VisualMode::River);
    float speedScale = userSpeedScale;
    float speedMinVal = userSpeedMin;
    float speedMaxVal = std::max(userSpeedMin + 0.01f, userSpeedMax);
    float jitterVal = userSpeedJitter;
    // Apply jitter and clamp to min/max bounds.
    {
      static std::uniform_real_distribution<float> jitterDist(-1.0f, 1.0f);
      float jittered = speedScale + jitterVal * jitterDist(rng);
      speedScale = std::clamp(jittered, speedMinVal, speedMaxVal);
    }
    float dampScale = userDampScale;
    float noiseScale = userNoiseScale;
    float noiseAmp = userNoiseAmplitude;
    float noiseRandomness = userNoiseRandomness;
    float noiseResponsiveness = userNoiseResponsiveness;
    float directionality = userDirectionality;
    if (river_mode) {
      speedScale *= 1.0f + 0.7f * red_noise;
      dampScale = std::max(0.4f, userDampScale * (1.0f - 0.3f * red_noise));
    }

    const int window = 256;
    const int hop = 64;
    if (written < static_cast<size_t>(window)) {
      if (!announced_wait) {
        std::cout << "Waiting for enough samples: have " << written
                  << ", need " << window << "..." << std::endl;
        announced_wait = true;
      }
    } else if (written - last_feature_idx >= static_cast<size_t>(hop)) {
      if (announced_wait && !have_features) {
        std::cout << "Sample threshold reached, computing features..." << std::endl;
      }
      announced_wait = false;
      have_features = true;
      last_feature_idx = written;

      buffer.latest(window, latest);
      BandPowers bp = compute_bandpowers_cpu(latest, channels, window);
#ifdef USE_CUDA
      if (!forceCpu) {
        try {
          bp = compute_bandpowers_gpu(latest, channels, window);
        } catch (...) {
          // fall back to CPU if GPU path fails
        }
      }
#endif
      // Red scope (channel 0) noise proxy from RMS.
      if (latest.size() >= static_cast<size_t>(window)) {
        double sumsq = 0.0;
        for (int i = 0; i < window; ++i) {
          float v = latest[static_cast<size_t>(i)];
          sumsq += static_cast<double>(v) * static_cast<double>(v);
        }
        double rms = std::sqrt(sumsq / window);
        red_noise = std::clamp(static_cast<float>(rms / 80.0), 0.0f, 1.0f);
      }
      // Artifact gating: track variance spikes and damp gains.
      float mean = 0.0f;
      for (float v : latest) mean += v;
      mean /= static_cast<float>(latest.size());
      float var = 0.0f;
      for (float v : latest) {
        float d = v - mean;
        var += d * d;
      }
      var /= static_cast<float>(latest.size());
      static float varEma = var;
      const float varDecay = 0.98f;
      varEma = varDecay * varEma + (1.0f - varDecay) * var;
      float spike = std::max(0.0f, (var - varEma) / (varEma + 1e-6f));
      float artifactGate = 1.0f / (1.0f + spike); // damp when spike rises

      // Calibration accumulation
      if (calState == CalState::Calm) {
        calmSum.theta += bp.theta;
        calmSum.alpha += bp.alpha;
        calmSum.beta += bp.beta;
        calmSum.gamma += bp.gamma;
        calmSq.theta += bp.theta * bp.theta;
        calmSq.alpha += bp.alpha * bp.alpha;
        calmSq.beta += bp.beta * bp.beta;
        calmSq.gamma += bp.gamma * bp.gamma;
        calFrames++;
        if (calFrames >= calmFramesTarget) {
          calState = CalState::Active;
          calFrames = 0;
          std::cout << "\nCalibration: switch to ACTIVE (mental math)..." << std::endl;
        }
      } else if (calState == CalState::Active) {
        activeSum.theta += bp.theta;
        activeSum.alpha += bp.alpha;
        activeSum.beta += bp.beta;
        activeSum.gamma += bp.gamma;
        calFrames++;
        if (calFrames >= activeFramesTarget) {
          calState = CalState::Done;
          std::cout << "\nCalibration complete." << std::endl;
        }
      }

      const float ema = 0.9f;
      smooth.theta = ema * smooth.theta + (1.0f - ema) * bp.theta;
      smooth.alpha = ema * smooth.alpha + (1.0f - ema) * bp.alpha;
      smooth.beta = ema * smooth.beta + (1.0f - ema) * bp.beta;
      smooth.gamma = ema * smooth.gamma + (1.0f - ema) * bp.gamma;

      alpha_gain = std::clamp(smooth.alpha / (smooth.theta + 1e-3f), 0.0f, 3.0f);
      beta_gain = std::clamp(smooth.beta / (smooth.theta + 1e-3f), 0.0f, 3.0f);

      if (calState == CalState::Done) {
        if (!baselineReady) {
          auto mean_std = [&](const BandPowers &sum, const BandPowers &sq, int n) {
            BandPowers m{sum.theta / n, sum.alpha / n, sum.beta / n, sum.gamma / n};
            BandPowers s{
                std::sqrt(std::max(0.0f, sq.theta / n - m.theta * m.theta)),
                std::sqrt(std::max(0.0f, sq.alpha / n - m.alpha * m.alpha)),
                std::sqrt(std::max(0.0f, sq.beta / n - m.beta * m.beta)),
                std::sqrt(std::max(0.0f, sq.gamma / n - m.gamma * m.gamma))};
            return std::pair<BandPowers, BandPowers>(m, s);
          };
          auto res = mean_std(calmSum, calmSq, calmFramesTarget);
          calmMean = res.first;
          calmStd = res.second;
          baselineReady = true;
        }
        auto z = [&](float v, float mean, float stdv) {
          return (v - mean) / (stdv + 1e-3f);
        };
        alpha_gain = std::clamp(z(smooth.alpha, calmMean.alpha, calmStd.alpha), 0.0f, 3.0f);
        beta_gain = std::clamp(z(smooth.beta, calmMean.beta, calmStd.beta), 0.0f, 3.0f);
      }

      alpha_gain *= artifactGate;
      beta_gain *= artifactGate;

      static int log_counter = 0;
      if (++log_counter % 30 == 0) { // log every ~30 feature updates (~2s)
        std::cout << "Features theta/alpha/beta/gamma: " << smooth.theta << " / "
                  << smooth.alpha << " / " << smooth.beta << " / " << smooth.gamma
                  << " | gains alpha/beta: " << alpha_gain << " / " << beta_gain
                  << " | calState: " << static_cast<int>(calState)
                  << " | artifactGate: " << artifactGate << std::endl;
      }
    }

#ifdef USE_OPENGL
    // Keyboard shortcuts as fallback UI when buttons not visible.
    GLFWwindow *winKeys = app.window();
    if (winKeys && !ImGui::GetIO().WantCaptureKeyboard) {
      if (glfwGetKey(winKeys, GLFW_KEY_1) == GLFW_PRESS || glfwGetKey(winKeys, GLFW_KEY_P) == GLFW_PRESS) {
        mode = ViewMode::Particles;
      } else if (glfwGetKey(winKeys, GLFW_KEY_2) == GLFW_PRESS || glfwGetKey(winKeys, GLFW_KEY_S) == GLFW_PRESS) {
        mode = ViewMode::Scopes;
      } else if (glfwGetKey(winKeys, GLFW_KEY_3) == GLFW_PRESS || glfwGetKey(winKeys, GLFW_KEY_D) == GLFW_PRESS) {
        mode = ViewMode::Split;
      }
      if (glfwGetKey(winKeys, GLFW_KEY_V) == GLFW_PRESS) {
        visual = (visual == VisualMode::Base) ? VisualMode::River : VisualMode::Base;
      }
    }
#endif

#ifdef USE_OPENGL
    ImGui::Begin("Controls");
    if (ImGui::Button("Particles")) mode = ViewMode::Particles;
    ImGui::SameLine();
    if (ImGui::Button("Scopes")) mode = ViewMode::Scopes;
    ImGui::SameLine();
    if (ImGui::Button("Split")) mode = ViewMode::Split;
    if (ImGui::RadioButton("Base Flow", visual == VisualMode::Base)) visual = VisualMode::Base;
    ImGui::SameLine();
    if (ImGui::RadioButton("River/Weather", visual == VisualMode::River)) visual = VisualMode::River;
    ImGui::Text("Alpha gain: %.2f  Beta gain: %.2f", alpha_gain, beta_gain);
    ImGui::Text("Samples in buffer: %zu", written);
    {
      int noiseToggle = showNoiseMap ? 1 : 0;
      ImGui::RadioButton("Noise map preview", &noiseToggle, 1);
      ImGui::SameLine();
      ImGui::RadioButton("Hide noise map", &noiseToggle, 0);
      showNoiseMap = (noiseToggle == 1);
    }
    ImGui::SeparatorText("Particle Controls");
    auto slider_with_range = [&](const char *label, float &value, float &minV, float &maxV, const char *fmt) {
      ImGui::PushID(label);
      if (ImGui::Button(label)) ImGui::OpenPopup("range");
      ImGui::SameLine();
      if (minV >= maxV - 0.01f) maxV = minV + 0.01f;
      ImGui::SliderFloat("##slider", &value, minV, maxV, fmt);
      if (ImGui::BeginPopup("range")) {
        ImGui::Text("Adjust range");
        ImGui::InputFloat("Min", &minV, 0.1f, 1.0f, "%.2f");
        ImGui::InputFloat("Max", &maxV, 0.1f, 1.0f, "%.2f");
        if (minV >= maxV - 0.01f) maxV = minV + 0.01f;
        ImGui::EndPopup();
      }
      ImGui::PopID();
    };
    static float speedMin = 0.1f, speedMax = 6.0f;
    static float dampingMin = 0.1f, dampingMax = 2.5f;
    static float noiseResMin = 0.1f, noiseResMax = 8.0f;
    static float noiseAmpMin = 0.0f, noiseAmpMax = 6.0f;
    static float noiseRandMin = 0.0f, noiseRandMax = 6.0f;
    static float noiseRespMin = 0.0f, noiseRespMax = 3.0f;
    static float noiseFadeMin = 0.0f, noiseFadeMax = 1.0f;
    static float noiseFadeSpeedMin = 0.0f, noiseFadeSpeedMax = 2.0f;
    static float noiseContrastMin = 0.1f, noiseContrastMax = 4.0f;
    static float speedJitterMin = 0.0f, speedJitterMax = 3.0f;
    static float biasMin = 0.0f, biasMax = 10.0f;
    static float countMin = 500.0f, countMax = 20000.0f;
    static float trailMin = 3.0f, trailMax = 32.0f;
    slider_with_range("Particle speed", userSpeedScale, speedMin, speedMax, "%.4f");
    slider_with_range("Min speed", userSpeedMin, speedMin, speedMax, "%.4f");
    slider_with_range("Max speed", userSpeedMax, speedMin, speedMax, "%.4f");
    slider_with_range("Speed randomness", userSpeedJitter, speedJitterMin, speedJitterMax, "%.4f");
    slider_with_range("Damping scale", userDampScale, dampingMin, dampingMax, "%.4f");
    ImGui::SeparatorText("Noise Field");
    slider_with_range("Noise resolution", userNoiseScale, noiseResMin, noiseResMax, "%.4f");
    slider_with_range("Noise amplitude", userNoiseAmplitude, noiseAmpMin, noiseAmpMax, "%.4f");
    slider_with_range("Noise randomness", userNoiseRandomness, noiseRandMin, noiseRandMax, "%.4f");
    slider_with_range("Noise responsiveness", userNoiseResponsiveness, noiseRespMin, noiseRespMax, "%.4f");
    slider_with_range("Noise fade", userNoiseFade, noiseFadeMin, noiseFadeMax, "%.4f");
    slider_with_range("Noise fade speed", userNoiseFadeSpeed, noiseFadeSpeedMin, noiseFadeSpeedMax, "%.4f");
    slider_with_range("Noise map contrast", noisePreviewContrast, noiseContrastMin, noiseContrastMax, "%.4f");
    slider_with_range("Downward bias (top to bottom)", userDirectionality, biasMin, biasMax, "%.4f");
    {
      float countF = static_cast<float>(desiredParticleCount);
      slider_with_range("Particle count", countF, countMin, countMax, "%.0f");
      desiredParticleCount = std::clamp(static_cast<int>(countF + 0.5f),
                                        static_cast<int>(countMin),
                                        static_cast<int>(countMax));
    }
    {
      if (trailMin < 1.0f) trailMin = 1.0f;
      if (trailMax < trailMin + 1.0f) trailMax = trailMin + 1.0f;
      float trailF = static_cast<float>(trailSegments);
      slider_with_range("Trail segments", trailF, trailMin, trailMax, "%.0f");
      trailSegments = std::clamp(static_cast<int>(trailF + 0.5f),
                                 static_cast<int>(trailMin),
                                 static_cast<int>(trailMax));
      if (trailSegments < 1) trailSegments = 1;
    }
    ImGui::End();

    if (showNoiseMap) {
      ImGui::Begin("Noise Map");
      static float previewTime = 0.0f;
      // Drift controlled by noise fade speed (0 = static).
      float fadeRate = std::clamp(userNoiseFade, 0.0f, 1.0f);
      float fadeSpeed = std::clamp(userNoiseFadeSpeed, 0.0f, 2.0f);
      previewTime += dt * 0.00001f * fadeSpeed;
      const int N = 96;
      const float size = 256.0f;
      ImVec2 start = ImGui::GetCursorScreenPos();
      ImDrawList *draw = ImGui::GetWindowDrawList();
      auto value_noise = [](float x, float y, float t) {
        auto frac = [](float v) { return v - floorf(v); };
        auto hash = [&](float xi, float yi, float ti) {
          return frac(sinf(xi * 127.1f + yi * 311.7f + ti * 74.7f) * 43758.5453f);
        };
        float xi = floorf(x);
        float yi = floorf(y);
        float xf = x - xi;
        float yf = y - yi;
        float n00 = hash(xi, yi, t);
        float n10 = hash(xi + 1.0f, yi, t);
        float n01 = hash(xi, yi + 1.0f, t);
        float n11 = hash(xi + 1.0f, yi + 1.0f, t);
        float u = xf * xf * (3.0f - 2.0f * xf);
        float v = yf * yf * (3.0f - 2.0f * yf);
        float nx0 = n00 * (1.0f - u) + n10 * u;
        float nx1 = n01 * (1.0f - u) + n11 * u;
        return nx0 * (1.0f - v) + nx1 * v;
      };
      auto perlin_noise = [&](float x, float y, float t) {
        return value_noise(x, y, t);
      };
      static std::vector<float> noiseGrid;
      if (noiseGrid.size() != static_cast<size_t>(N * N)) {
        noiseGrid.assign(static_cast<size_t>(N * N), 0.5f);
      }
      float cell = size / N;
      for (int y = 0; y < N; ++y) {
        for (int x = 0; x < N; ++x) {
          float px = static_cast<float>(x) / (N - 1);
          float py = static_cast<float>(y) / (N - 1);
          float worldScale = std::max(0.1f, userNoiseScale * 2.0f);
          float v = perlin_noise(px * worldScale,
                                 py * worldScale,
                                 noiseTime * 0.05f);
          // Use raw noise value (0..1) so darkest = 0, brightest = 1.
          float target = std::clamp(v, 0.0f, 1.0f);
          size_t idx = static_cast<size_t>(y * N + x);
          float prev = noiseGrid[idx];
          // Fade amount controls blending, fade speed controls time; if fade is 0, keep last frame.
          float fadeRate = std::clamp(userNoiseFade, 0.0f, 1.0f);
          float lerp = fadeRate * 0.2f;
          float blended = (fadeRate > 0.0f) ? prev * (1.0f - lerp) + target * lerp : prev;
          noiseGrid[idx] = blended;
          // Contrast slider to tune visibility.
          float vis = std::clamp((blended - 0.5f) * noisePreviewContrast + 0.5f, 0.0f, 1.0f);
          ImU32 col = ImGui::GetColorU32(ImVec4(vis, vis, vis, 1.0f));
          ImVec2 a = ImVec2(start.x + x * cell, start.y + y * cell);
          ImVec2 b = ImVec2(start.x + (x + 1) * cell, start.y + (y + 1) * cell);
          draw->AddRectFilled(a, b, col);
        }
      }
      ImGui::Dummy(ImVec2(size, size));
      ImGui::Text("Noise driven by resolution/amp/randomness sliders");
      ImGui::End();
    }

    if (mode == ViewMode::Scopes || mode == ViewMode::Split) {
      ImGui::Begin("Scopes");
      if (written >= static_cast<size_t>(scope_window)) {
        buffer.latest(scope_window, scope_latest);
        for (int ch = 0; ch < channels; ++ch) {
          ImGui::PushStyleColor(ImGuiCol_PlotLines, scopeColors[ch]);
          ImGui::PushStyleColor(ImGuiCol_PlotLinesHovered, scopeColors[ch]);
          ImGui::PlotLines(channelNames[ch],
                           scope_latest.data() + static_cast<size_t>(ch) * scope_window,
                           scope_window, 0, nullptr, -120.0f, 120.0f, ImVec2(-1, 60));
          ImGui::PopStyleColor(2);
        }
      } else {
        ImGui::Text("Waiting for scope data (%zu/%d)", written, scope_window);
      }
      ImGui::End();
    }
#endif

#ifdef USE_CUDA
    bool gpu_ok = !forceCpu && !river_mode;

    Vec3 *mappedPos = d_pos;
    if (gpu_ok && cudaVbo) {
      if (cudaGraphicsMapResources(1, &cudaVbo, 0) != cudaSuccess) {
        std::cerr << "CUDA map VBO failed, falling back to CPU\n";
        gpu_ok = false;
      } else {
        size_t size = 0;
        cudaGraphicsResourceGetMappedPointer(reinterpret_cast<void **>(&mappedPos), &size, cudaVbo);
      }
    }
    if (gpu_ok) {
      update_particles_gpu(mappedPos, d_vel, particleCount, dt, alpha_gain, beta_gain,
                           river_mode, speedScale, dampScale, noiseScale, noiseAmp,
                           noiseRandomness, directionality, noiseResponsiveness,
                           noiseTime);
      cudaError_t err = cudaPeekAtLastError();
      if (err != cudaSuccess) {
        std::cerr << "CUDA particle update error: " << cudaGetErrorString(err)
                  << " — switching to CPU\n";
        gpu_ok = false;
      }
      if (gpu_ok && cudaDeviceSynchronize() != cudaSuccess) {
        std::cerr << "CUDA sync failed, switching to CPU\n";
        gpu_ok = false;
      }
    }
    if (gpu_ok && cudaVbo) {
      cudaGraphicsUnmapResources(1, &cudaVbo, 0);
    }
    if (!gpu_ok) {
#endif
      update_particles_cpu(positions, velocities, dt, alpha_gain, beta_gain,
                           river_mode, speedScale, dampScale, noiseScale, noiseAmp,
                           noiseRandomness, directionality, noiseResponsiveness,
                           noiseTime);
#ifdef USE_CUDA
    }
#endif

    bool renderParticles = mode != ViewMode::Scopes;

    // Draw: if CUDA+GL interop is active, buffer already holds positions.
#if defined(USE_OPENGL)
    app.clear(0.02f, 0.02f, 0.05f, 1.0f);
    if (renderParticles) {
      if (river_mode) {
        // CPU-rendered line trails for river mode.
        const int segments = std::max(1, trailSegments);
        const float spacing = 14.0f; // history per segment (frames back)
        const float baseAlpha = 0.25f;
        float mix = std::clamp(beta_gain / (alpha_gain + beta_gain + 1e-3f), 0.0f, 1.0f);
        ImVec4 c1 = ImVec4(0.8f, 0.95f, 0.9f, 1.0f); // soft teal
        ImVec4 c2 = ImVec4(0.95f, 0.7f, 0.95f, 1.0f); // soft magenta
        float cr = c1.x * (1.0f - mix) + c2.x * mix;
        float cg = c1.y * (1.0f - mix) + c2.y * mix;
        float cb = c1.z * (1.0f - mix) + c2.z * mix;
        // Build polyline segments from stored trail history per particle.
        static std::vector<std::vector<Vec3>> trails;
        static int trailsSegments = segments;
        if (trails.size() != static_cast<size_t>(particleCount) || trailsSegments != segments) {
          trails.assign(static_cast<size_t>(particleCount),
                        std::vector<Vec3>(segments, Vec3{0, 0, 0}));
          trailsSegments = segments;
        }
        for (int i = 0; i < particleCount; ++i) {
          float dx = positions[i].x - trails[i][0].x;
          float dy = positions[i].y - trails[i][0].y;
          float dist2 = dx * dx + dy * dy;
          bool reset = (trails[i][0].x == 0.0f && trails[i][0].y == 0.0f) || dist2 > 1.5f
                       || velocities[i].x == 0.0f && velocities[i].y == 0.0f;
          if (reset) {
            for (int s = 0; s < segments; ++s) trails[i][s] = positions[i];
          } else {
            for (int s = segments - 1; s > 0; --s) {
              trails[i][s] = trails[i][s - 1];
            }
            trails[i][0] = positions[i];
          }
        }
        if (segments >= 2) {
          std::vector<Vec3> lines;
          std::vector<float> alphas;
          lines.reserve(static_cast<size_t>(particleCount) * 2 * (segments - 1));
          alphas.reserve(static_cast<size_t>(particleCount) * (segments - 1));
          for (int i = 0; i < particleCount; ++i) {
            for (int s = 0; s < segments - 1; ++s) {
              Vec3 a = trails[i][s];
              Vec3 b = trails[i][s + 1];
              // Only add if both points are valid (non-zero init)
              lines.push_back(b);
              lines.push_back(a);
              float t = static_cast<float>(s) / static_cast<float>(segments - 1);
              alphas.push_back(baseAlpha * (1.0f - t));
            }
          }
          // Draw fading segments in batches with per-segment alpha.
          size_t idx = 0;
          for (int s = 0; s < segments - 1; ++s) {
            size_t batchCount = static_cast<size_t>(particleCount) * 2;
            float alpha = baseAlpha * (1.0f - static_cast<float>(s) / static_cast<float>(segments - 1));
            app.draw_lines(batchCount, lines.data() + idx, 1.5f, cr, cg, cb, alpha);
            idx += batchCount;
          }
        } else {
          app.draw(particleCount, positions.data());
        }
      } else if (
#ifdef USE_CUDA
          !forceCpu && cudaVbo
#else
          false
#endif
      ) {
        app.draw(particleCount, nullptr);
      } else {
        app.draw(particleCount, positions.data());
      }
    } else {
      // background already cleared
    }
#else
    if (renderParticles) {
      app.draw(particleCount, positions.data());
    }
#endif

#ifdef USE_OPENGL
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(app.window());
#endif
  }

  receiver.stop();
#ifdef USE_CUDA
  if (cudaVbo) cudaGraphicsUnregisterResource(cudaVbo);
  if (d_pos) cudaFree(d_pos);
  if (d_vel) cudaFree(d_vel);
#endif
#ifdef USE_OPENGL
  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplGlfw_Shutdown();
  ImGui::DestroyContext();
#endif
  std::cout << "Exiting visualization loop.\n";
  return 0;
}
