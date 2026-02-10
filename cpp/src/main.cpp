#include "cuda_features.cuh"
#include "gl_app.h"
#include "particles.cuh"
#include "ring_buffer.h"
#include "udp_receiver.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <cfloat>

namespace {
inline float frac01(float v) { return v - floorf(v); }
inline float hash3(float x, float y, float z) {
  float n = sinf(x * 17.0f + y * 59.0f + z * 113.0f) * 43758.5453f;
  return frac01(n);
}
float value_noise3(float x, float y, float z) {
  float xi = floorf(x);
  float yi = floorf(y);
  float zi = floorf(z);
  float xf = x - xi;
  float yf = y - yi;
  float zf = z - zi;
  auto fade = [](float t) { return t * t * (3.0f - 2.0f * t); };
  float u = fade(xf);
  float v = fade(yf);
  float w = fade(zf);
  float n000 = hash3(xi, yi, zi);
  float n100 = hash3(xi + 1.0f, yi, zi);
  float n010 = hash3(xi, yi + 1.0f, zi);
  float n110 = hash3(xi + 1.0f, yi + 1.0f, zi);
  float nx00 = n000 * (1.0f - u) + n100 * u;
  float nx10 = n010 * (1.0f - u) + n110 * u;
  float slice0 = nx00 * (1.0f - v) + nx10 * v;
  float n001 = hash3(xi, yi, zi + 1.0f);
  float n101 = hash3(xi + 1.0f, yi, zi + 1.0f);
  float n011 = hash3(xi, yi + 1.0f, zi + 1.0f);
  float n111 = hash3(xi + 1.0f, yi + 1.0f, zi + 1.0f);
  float nx01 = n001 * (1.0f - u) + n101 * u;
  float nx11 = n011 * (1.0f - u) + n111 * u;
  float slice1 = nx01 * (1.0f - v) + nx11 * v;
  return slice0 * (1.0f - w) + slice1 * w;
}
float fbm_noise3(float x, float y, float z, int octaves = 4) {
  float sum = 0.0f, norm = 0.0f, amp = 1.0f, freq = 1.0f;
  for (int o = 0; o < octaves; ++o) {
    sum += amp * value_noise3(x * freq, y * freq, z * freq);
    norm += amp;
    amp *= 0.5f;
    freq *= 2.0f;
  }
  return norm > 0.0f ? sum / norm : 0.0f;
}
} // namespace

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
  float userNoiseRandomness = 0.153f;
  float userDirectionality = 0.0f;
  float userNoiseResponsiveness = 0.091f;
  float userNoiseFade = 0.015f;
  int userNoiseOctaves = 4;
  bool showNoiseMap = true;
  int trailSegments = 6;
  float noiseTime = 0.0f;    // z-coordinate through 3D noise field; controls field evolution
  float colorBoost = 1.5f;
  float brightnessMin = 0.2f, brightnessMax = 10.0f;
  float manualAlpha = 1.0f;
  float alphaMin = 0.1f, alphaMax = 10.0f;
  float noisePreviewContrast = 3.714f;
  int particleCount = 8000;
  int desiredParticleCount = particleCount;
  bool useGpuRiverPoints = true;
  bool useGpuTrails = true;
  bool eegControlsEnabled = true;
  float controlPanelWidth = 300.0f; // updated from window size each frame
  int historyLength = 16;
  int currentHistoryLength = historyLength;
  int historyHead = 0;
  size_t frameIndex = 0;
  bool historyDirty = true;
  bool prevGpuTrails = useGpuTrails;
  bool showNoiseBehind = false;
  bool showParticles = true;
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
  unsigned char *d_respawn = nullptr;
  bool cudaInteropOk = true;
  if (!forceCpu) {
    cudaMalloc(&d_pos, particleCount * sizeof(Vec3));
    cudaMalloc(&d_vel, particleCount * sizeof(Vec3));
    cudaMemcpy(d_pos, positions.data(), particleCount * sizeof(Vec3),
               cudaMemcpyHostToDevice);
    cudaMemcpy(d_vel, velocities.data(), particleCount * sizeof(Vec3),
               cudaMemcpyHostToDevice);
    cudaMalloc(&d_respawn, particleCount * sizeof(unsigned char));
    cudaMemset(d_respawn, 0, particleCount * sizeof(unsigned char));
  }
#endif

#ifdef USE_OPENGL
  GLApp app(1280, 720);
  app.allocate_buffer(particleCount);
  app.allocate_history(static_cast<size_t>(particleCount * historyLength));
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  (void)io;
  ImGui::StyleColorsDark();
  ImGui_ImplGlfw_InitForOpenGL(app.window(), true);
  ImGui_ImplOpenGL3_Init("#version 430");
#else
  GLApp app(0, 0);
#endif

#ifdef USE_CUDA
  cudaGraphicsResource *cudaVbo = nullptr;
  cudaGraphicsResource *cudaHistory = nullptr;
  if (app.vbo() && !forceCpu) {
    if (cudaGraphicsGLRegisterBuffer(&cudaVbo, app.vbo(), cudaGraphicsMapFlagsWriteDiscard) != cudaSuccess) {
      std::cerr << "Failed to register VBO with CUDA, will use CPU path." << std::endl;
      cudaVbo = nullptr;
      cudaInteropOk = false;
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
  if (app.history_buffer() && !forceCpu) {
    if (cudaGraphicsGLRegisterBuffer(&cudaHistory, app.history_buffer(), cudaGraphicsMapFlagsWriteDiscard) != cudaSuccess) {
      std::cerr << "Failed to register history buffer with CUDA, history writes will use CPU." << std::endl;
      cudaHistory = nullptr;
      cudaInteropOk = false;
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
  // Smoothed EEG-derived controls.
  auto smooth_val = [](float prev, float x) {
    return prev + 0.03f * (x - prev);
  };
  float calm = 0.0f, focus = 0.0f, instability = 0.0f, activation = 0.0f;
  struct ParamSet {
    float noiseResolution;
    float noiseResponsiveness;
    float noiseFade;
    float particleSpeed;
    float speedRandomness;
    float dampingScale;
    float downwardBias;
    float noiseMapContrast;
  };
  ParamSet simParams{userNoiseScale, userNoiseResponsiveness, userNoiseFade,
                     userSpeedScale, userSpeedJitter, userDampScale, userDirectionality, noisePreviewContrast};
  float wCalm = 0.0f, wFocused = 0.0f, wStable = 1.0f, wUnfocused = 0.0f;
  // Slider ranges (live; used for EEG normalization).
  float speedMin = 0.1f, speedMax = 6.0f;
  float dampingMin = 0.1f, dampingMax = 2.5f;
  float noiseResMin = 0.1f, noiseResMax = 8.0f;
  float noiseRandMin = 0.0f, noiseRandMax = 6.0f;
  float noiseRespMin = 0.0f, noiseRespMax = 3.0f;
  float noiseFadeMin = 0.0f, noiseFadeMax = 2.0f;
  float noiseContrastMin = 0.1f, noiseContrastMax = 4.0f;
  float speedJitterMin = 0.0f, speedJitterMax = 3.0f;
  float biasMin = 0.0f, biasMax = 10.0f;
  float countMin = 500.0f, countMax = 20000.0f;
  float trailMin = 3.0f, trailMax = 32.0f;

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
#endif
    auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - lastTime).count();
    lastTime = now;
    // Noise fade controls how fast the 3D noise field evolves (z-axis movement).
    float fadeRate = std::clamp(userNoiseFade, 0.0f, 2.0f);
    noiseTime += dt * 0.05f * fadeRate;
    historyHead = static_cast<int>(frameIndex % static_cast<size_t>(std::max(1, currentHistoryLength)));
    ++frameIndex;
    // Resize particles if requested.
    if (desiredParticleCount != particleCount || historyLength != currentHistoryLength) {
      particleCount = desiredParticleCount;
      currentHistoryLength = historyLength;
      initialize_particles(particleCount);
#ifdef USE_OPENGL
      app.allocate_buffer(particleCount);
      app.allocate_history(static_cast<size_t>(particleCount * historyLength));
#endif
#ifdef USE_CUDA
      if (d_pos) cudaFree(d_pos);
      if (d_vel) cudaFree(d_vel);
      if (d_respawn) cudaFree(d_respawn);
      d_pos = nullptr;
      d_vel = nullptr;
      d_respawn = nullptr;
      cudaInteropOk = true;
      if (!forceCpu) {
        cudaMalloc(&d_pos, particleCount * sizeof(Vec3));
        cudaMalloc(&d_vel, particleCount * sizeof(Vec3));
        cudaMalloc(&d_respawn, particleCount * sizeof(unsigned char));
        cudaMemcpy(d_pos, positions.data(), particleCount * sizeof(Vec3),
                   cudaMemcpyHostToDevice);
        cudaMemset(d_vel, 0, particleCount * sizeof(Vec3));
        cudaMemset(d_respawn, 0, particleCount * sizeof(unsigned char));
        if (cudaVbo) {
          cudaGraphicsUnregisterResource(cudaVbo);
          cudaVbo = nullptr;
          if (cudaGraphicsGLRegisterBuffer(&cudaVbo, app.vbo(), cudaGraphicsMapFlagsWriteDiscard) != cudaSuccess) {
            std::cerr << "Failed to register VBO with CUDA after resize, using CPU path." << std::endl;
            cudaVbo = nullptr;
            cudaInteropOk = false;
          }
        }
        if (cudaHistory) {
          cudaGraphicsUnregisterResource(cudaHistory);
          cudaHistory = nullptr;
        }
        if (app.history_buffer()) {
          if (cudaGraphicsGLRegisterBuffer(&cudaHistory, app.history_buffer(), cudaGraphicsMapFlagsWriteDiscard) != cudaSuccess) {
            std::cerr << "Failed to register history buffer with CUDA after resize, history writes on CPU." << std::endl;
            cudaHistory = nullptr;
            cudaInteropOk = false;
          }
        }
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
      historyHead = 0;
      frameIndex = 0;
      historyDirty = true;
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

      // EEG → motion/color mapping (smoothed).
      float calmRaw = std::clamp(alpha_gain / 3.0f, 0.0f, 1.0f);
      float focusRaw = std::clamp(beta_gain / 3.0f, 0.0f, 1.0f);
      float instabilityRaw = std::clamp(spike * 0.5f, 0.0f, 1.0f);
      float activationRaw = std::clamp(beta_gain / (alpha_gain + 1e-3f), 0.0f, 1.0f);
      calm = smooth_val(calm, calmRaw);
      focus = smooth_val(focus, focusRaw);
      instability = smooth_val(instability, instabilityRaw);
      activation = smooth_val(activation, activationRaw);

      wStable =
          (1.0f - instability) * 0.7f +
          calm * 0.3f;
      wCalm =
          calm *
          (1.0f - instability) *
          (1.0f - activation * 0.5f);
      wFocused =
          focus *
          (1.0f - instability) *
          (1.0f - calm * 0.2f);
      wUnfocused =
          instability *
          (1.0f - focus * 0.4f);
      float sumW = wStable + wCalm + wFocused + wUnfocused + 1e-6f;
      wStable /= sumW;
      wCalm /= sumW;
      wFocused /= sumW;
      wUnfocused /= sumW;

      ParamSet stable{0.8f, 0.20f, 0.0f, 0.45f, 0.0f, 1.8f, 0.04f, 3.7f};
      ParamSet calmP{0.6f, 0.25f, 0.0f, 0.30f, 0.0f, 2.2f, 0.03f, 3.6f};
      ParamSet focused{1.0f, 0.35f, 0.0f, 0.70f, 0.0f, 1.4f, 0.06f, 3.7f};
      ParamSet unfocused{4.5f, 0.80f, 0.60f, 1.10f, 0.50f, 0.6f, 0.02f, 3.7f};
      ParamSet target{
          wStable * stable.noiseResolution + wCalm * calmP.noiseResolution + wFocused * focused.noiseResolution + wUnfocused * unfocused.noiseResolution,
          wStable * stable.noiseResponsiveness + wCalm * calmP.noiseResponsiveness + wFocused * focused.noiseResponsiveness + wUnfocused * unfocused.noiseResponsiveness,
          wStable * stable.noiseFade + wCalm * calmP.noiseFade + wFocused * focused.noiseFade + wUnfocused * unfocused.noiseFade,
          wStable * stable.particleSpeed + wCalm * calmP.particleSpeed + wFocused * focused.particleSpeed + wUnfocused * unfocused.particleSpeed,
          wStable * stable.speedRandomness + wCalm * calmP.speedRandomness + wFocused * focused.speedRandomness + wUnfocused * unfocused.speedRandomness,
          wStable * stable.dampingScale + wCalm * calmP.dampingScale + wFocused * focused.dampingScale + wUnfocused * unfocused.dampingScale,
          wStable * stable.downwardBias + wCalm * calmP.downwardBias + wFocused * focused.downwardBias + wUnfocused * unfocused.downwardBias,
          wStable * stable.noiseMapContrast + wCalm * calmP.noiseMapContrast + wFocused * focused.noiseMapContrast + wUnfocused * unfocused.noiseMapContrast};
      if (eegControlsEnabled) {
        auto clamp_to_range = [](float v, float minv, float maxv) {
          float norm = (v - minv) / std::max(1e-5f, maxv - minv);
          norm = std::clamp(norm, 0.0f, 1.0f);
          return minv + norm * (maxv - minv);
        };
        auto blend_param = [](float current, float target) {
          return current + 0.02f * (target - current);
        };
        simParams.noiseResolution = blend_param(simParams.noiseResolution, clamp_to_range(target.noiseResolution, noiseResMin, noiseResMax));
        simParams.noiseResponsiveness = blend_param(simParams.noiseResponsiveness, clamp_to_range(target.noiseResponsiveness, noiseRespMin, noiseRespMax));
        simParams.noiseFade = blend_param(simParams.noiseFade, clamp_to_range(target.noiseFade, noiseFadeMin, noiseFadeMax));
        simParams.particleSpeed = blend_param(simParams.particleSpeed, clamp_to_range(target.particleSpeed, speedMin, speedMax));
        simParams.speedRandomness = blend_param(simParams.speedRandomness, clamp_to_range(target.speedRandomness, speedJitterMin, speedJitterMax));
        simParams.dampingScale = blend_param(simParams.dampingScale, clamp_to_range(target.dampingScale, dampingMin, dampingMax));
        simParams.downwardBias = blend_param(simParams.downwardBias, clamp_to_range(target.downwardBias, biasMin, biasMax));
        simParams.noiseMapContrast = blend_param(simParams.noiseMapContrast, clamp_to_range(target.noiseMapContrast, noiseContrastMin, noiseContrastMax));

        // Apply smoothed params into the live controls.
        userNoiseScale = simParams.noiseResolution;
        userNoiseResponsiveness = simParams.noiseResponsiveness;
        userNoiseFade = simParams.noiseFade;
        userSpeedScale = simParams.particleSpeed;
        userSpeedJitter = simParams.speedRandomness;
        userDampScale = simParams.dampingScale;
        userDirectionality = simParams.downwardBias;
        noisePreviewContrast = simParams.noiseMapContrast;
      } else {
        // When EEG control is off, fix weights to stable and leave sliders untouched.
        wCalm = 0.0f; wFocused = 0.0f; wUnfocused = 0.0f; wStable = 1.0f;
        activation = 0.0f;
      }

    }

    // Update color weights every frame so slider changes take effect immediately.
#ifdef USE_OPENGL
    app.set_color_weights(wCalm, wFocused, wStable, wUnfocused, activation, colorBoost, manualAlpha);
#endif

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
    ImGuiIO &imguiIO = ImGui::GetIO();
    float uiMargin = 10.0f;
    float uiWidth = controlPanelWidth;
    float uiHeightControls = imguiIO.DisplaySize.y * 0.75f; // taller controls panel
    float uiX = imguiIO.DisplaySize.x - uiWidth - uiMargin;
    float uiY = uiMargin;

    ImGui::SetNextWindowPos(ImVec2(uiX, uiY), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(uiWidth, uiHeightControls), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(280.0f, 300.0f), ImVec2(800.0f, FLT_MAX));
    ImGui::Begin("Controls", nullptr, ImGuiWindowFlags_NoCollapse);
    controlPanelWidth = ImGui::GetWindowSize().x;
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
      float sliderWidth = 150.0f; // consistent width
      ImGui::SetNextItemWidth(sliderWidth);
      ImGui::SliderFloat("##slider", &value, minV, maxV, fmt);
      ImGui::SameLine();
      ImGui::Text("min %.4f / max %.4f", minV, maxV);
      if (ImGui::BeginPopup("range")) {
        ImGui::Text("Adjust range");
        ImGui::InputFloat("Min", &minV, 0.1f, 1.0f, "%.2f");
        ImGui::InputFloat("Max", &maxV, 0.1f, 1.0f, "%.2f");
        if (minV >= maxV - 0.01f) maxV = minV + 0.01f;
        ImGui::EndPopup();
      }
      ImGui::PopID();
    };
    ImGui::Checkbox("EEG drives controls", &eegControlsEnabled);
    slider_with_range("Particle speed", userSpeedScale, speedMin, speedMax, "%.4f");
    slider_with_range("Min speed", userSpeedMin, speedMin, speedMax, "%.4f");
    slider_with_range("Max speed", userSpeedMax, speedMin, speedMax, "%.4f");
    slider_with_range("Speed randomness", userSpeedJitter, speedJitterMin, speedJitterMax, "%.4f");
    slider_with_range("Damping scale", userDampScale, dampingMin, dampingMax, "%.4f");
    ImGui::SeparatorText("Noise Field");
    slider_with_range("Noise resolution", userNoiseScale, noiseResMin, noiseResMax, "%.4f");
    slider_with_range("Noise randomness", userNoiseRandomness, noiseRandMin, noiseRandMax, "%.4f");
    slider_with_range("Noise responsiveness", userNoiseResponsiveness, noiseRespMin, noiseRespMax, "%.4f");
    slider_with_range("Noise fade", userNoiseFade, noiseFadeMin, noiseFadeMax, "%.4f");
    ImGui::SliderInt("Noise detail", &userNoiseOctaves, 1, 8);
    slider_with_range("Noise map contrast", noisePreviewContrast, noiseContrastMin, noiseContrastMax, "%.4f");
    slider_with_range("Downward bias (top to bottom)", userDirectionality, biasMin, biasMax, "%.4f");
    slider_with_range("Visual brightness", colorBoost, brightnessMin, brightnessMax, "%.3f");
    slider_with_range("Particle alpha", manualAlpha, alphaMin, alphaMax, "%.3f");
    {
      float countF = static_cast<float>(desiredParticleCount);
      slider_with_range("Particle count", countF, countMin, countMax, "%.0f");
      desiredParticleCount = std::clamp(static_cast<int>(countF + 0.5f),
                                        static_cast<int>(countMin),
                                        static_cast<int>(countMax));
    }
    ImGui::Checkbox("GPU river points (no trails)", &useGpuRiverPoints);
    ImGui::Checkbox("GPU trails (instanced)", &useGpuTrails);
    ImGui::Checkbox("Show noise behind particles", &showNoiseBehind);
    ImGui::Checkbox("Show particles", &showParticles);
    {
      float histF = static_cast<float>(historyLength);
      float histMin = 4.0f, histMax = 32.0f;
      slider_with_range("Trail history length", histF, histMin, histMax, "%.0f");
      historyLength = std::clamp(static_cast<int>(histF + 0.5f), 2, 64);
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
      float uiHeightNoise = imguiIO.DisplaySize.y - uiHeightControls - 3 * uiMargin;
      ImGui::SetNextWindowPos(ImVec2(uiX, uiY + uiHeightControls + uiMargin), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(controlPanelWidth, std::min(uiHeightNoise, imguiIO.DisplaySize.y * 0.25f)), ImGuiCond_FirstUseEver);
    ImGui::Begin("Noise Map", nullptr, ImGuiWindowFlags_NoCollapse);
      const int N = 96;
      ImVec2 start = ImGui::GetCursorScreenPos();
      float size = 140.0f; // fixed smaller map to mirror reference
      ImDrawList *draw = ImGui::GetWindowDrawList();
      static std::vector<float> noiseGrid;
      if (noiseGrid.size() != static_cast<size_t>(N * N)) {
        noiseGrid.assign(static_cast<size_t>(N * N), 0.5f);
      }
      float cell = size / N;
      for (int y = 0; y < N; ++y) {
        for (int x = 0; x < N; ++x) {
          // Map to same domain as flow: [-1,1] scaled by userNoiseScale
          float px = (static_cast<float>(x) / (N - 1) - 0.5f) * 2.0f;
          float py = (static_cast<float>(y) / (N - 1) - 0.5f) * 2.0f;
          float worldScale = std::max(0.1f, userNoiseScale);
          float v = fbm_noise3(px * worldScale,
                               py * worldScale,
                               noiseTime, userNoiseOctaves);
          float vis = std::clamp((v - 0.5f) * noisePreviewContrast + 0.5f, 0.0f, 1.0f);
          ImU32 col = ImGui::GetColorU32(ImVec4(vis, vis, vis, 1.0f));
          ImVec2 a = ImVec2(start.x + x * cell, start.y + y * cell);
          ImVec2 b = ImVec2(start.x + (x + 1) * cell, start.y + (y + 1) * cell);
          draw->AddRectFilled(a, b, col);
        }
      }
      ImGui::Dummy(ImVec2(size, size));
      ImGui::Text("Noise driven by resolution/randomness/fade sliders");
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
    bool gpu_ok = !forceCpu && (!river_mode || useGpuRiverPoints);

    Vec3 *mappedPos = d_pos;
    if (gpu_ok && cudaInteropOk && cudaVbo) {
      cudaError_t mapErr = cudaGraphicsMapResources(1, &cudaVbo, 0);
      if (mapErr != cudaSuccess) {
        std::cerr << "CUDA map VBO failed: " << cudaGetErrorString(mapErr) << " — falling back to CPU\n";
        gpu_ok = false;
        cudaInteropOk = false;
        cudaGraphicsUnregisterResource(cudaVbo);
        cudaVbo = nullptr;
      } else {
        size_t size = 0;
        cudaGraphicsResourceGetMappedPointer(reinterpret_cast<void **>(&mappedPos), &size, cudaVbo);
      }
    }
    if (gpu_ok) {
      float coherence = std::clamp(0.60f * wFocused + 0.50f * wStable + 0.35f * wCalm - 0.80f * wUnfocused, 0.0f, 1.0f);
      float microAmt = std::clamp(0.80f * wUnfocused + 0.40f * instability, 0.0f, 1.0f);
      update_particles_gpu(mappedPos, d_vel, particleCount, dt, alpha_gain, beta_gain,
                           river_mode, speedScale, dampScale, noiseScale,
                           noiseRandomness, directionality, noiseResponsiveness,
                           noiseTime, coherence, microAmt, userNoiseOctaves, d_respawn);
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
    if (gpu_ok && cudaInteropOk && cudaVbo) {
      cudaGraphicsUnmapResources(1, &cudaVbo, 0);
    }
    if (gpu_ok && useGpuTrails) {
#ifdef USE_CUDA
      if (cudaHistory) {
        if (cudaGraphicsMapResources(1, &cudaHistory, 0) == cudaSuccess) {
          float4 *mappedHist = nullptr;
          size_t histSize = 0;
          cudaGraphicsResourceGetMappedPointer(reinterpret_cast<void **>(&mappedHist), &histSize, cudaHistory);
          if (historyDirty) {
            // Initialize all slots with current positions (host copy).
            std::vector<float4> init(static_cast<size_t>(particleCount * currentHistoryLength));
            for (int i = 0; i < particleCount; ++i) {
              for (int k = 0; k < currentHistoryLength; ++k) {
                size_t idx = static_cast<size_t>(i * currentHistoryLength + k);
                init[idx] = {positions[i].x, positions[i].y, positions[i].z, 1.0f};
              }
            }
            cudaMemcpy(mappedHist, init.data(),
                       init.size() * sizeof(float4), cudaMemcpyHostToDevice);
            historyDirty = false;
          }
          HistoryConfig hcfg{currentHistoryLength, historyHead, particleCount};
          write_history_gpu(mappedPos, mappedHist, hcfg, d_respawn);
          cudaGraphicsUnmapResources(1, &cudaHistory, 0);
        }
      } else
#endif
      {
#ifdef USE_OPENGL
        // Fallback: write via CPU if CUDA interop not available.
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, app.history_buffer());
        float4 *histMap = reinterpret_cast<float4 *>(
            glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0,
                             static_cast<GLsizeiptr>(particleCount * currentHistoryLength * sizeof(float4)),
                             GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT));
        if (histMap) {
          if (historyDirty) {
            for (int i = 0; i < particleCount; ++i) {
              for (int k = 0; k < currentHistoryLength; ++k) {
                size_t idx = static_cast<size_t>(i * currentHistoryLength + k);
                histMap[idx] = {positions[i].x, positions[i].y, positions[i].z, 1.0f};
              }
            }
            historyDirty = false;
          } else {
            for (int i = 0; i < particleCount; ++i) {
              size_t idx = static_cast<size_t>(i * currentHistoryLength + historyHead);
              histMap[idx] = {positions[i].x, positions[i].y, positions[i].z, 1.0f};
              // If we just respawned, clear the rest of the history.
              // Note: no respawn flags in CPU path; conservative: if at border, reset all.
              if (positions[i].x > 1.04f || positions[i].x < -1.04f ||
                  positions[i].y > 1.04f || positions[i].y < -1.04f) {
                for (int k = 0; k < currentHistoryLength; ++k) {
                  size_t id2 = static_cast<size_t>(i * currentHistoryLength + k);
                  histMap[id2] = {positions[i].x, positions[i].y, positions[i].z, 1.0f};
                }
              }
            }
          }
          glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
        }
#endif
      }
    }
    if (!gpu_ok) {
#endif
      float coherence = std::clamp(0.60f * wFocused + 0.50f * wStable + 0.35f * wCalm - 0.80f * wUnfocused, 0.0f, 1.0f);
      float microAmt = std::clamp(0.80f * wUnfocused + 0.40f * instability, 0.0f, 1.0f);
      update_particles_cpu(positions, velocities, dt, alpha_gain, beta_gain,
                           river_mode, speedScale, dampScale, noiseScale,
                           noiseRandomness, directionality, noiseResponsiveness,
                           noiseTime, coherence, microAmt, userNoiseOctaves);
#ifdef USE_OPENGL
      if (useGpuTrails && app.history_buffer()) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, app.history_buffer());
        float4 *histMap = reinterpret_cast<float4 *>(
            glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0,
                             static_cast<GLsizeiptr>(particleCount * currentHistoryLength * sizeof(float4)),
                             GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT));
        if (histMap) {
          if (historyDirty) {
            for (int i = 0; i < particleCount; ++i) {
              for (int k = 0; k < currentHistoryLength; ++k) {
                size_t idx = static_cast<size_t>(i * currentHistoryLength + k);
                histMap[idx] = {positions[i].x, positions[i].y, positions[i].z, 1.0f};
              }
            }
            historyDirty = false;
          } else {
            for (int i = 0; i < particleCount; ++i) {
              size_t idx = static_cast<size_t>(i * currentHistoryLength + historyHead);
              histMap[idx] = {positions[i].x, positions[i].y, positions[i].z, 1.0f};
            }
          }
          glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
        }
      }
#endif
#ifdef USE_CUDA
    }
#endif

  bool renderParticles = mode != ViewMode::Scopes;

  // Draw: if CUDA+GL interop is active, buffer already holds positions.
#if defined(USE_OPENGL)
  float reservedWidth = controlPanelWidth + 2 * uiMargin;
  int renderWidth = static_cast<int>(std::max(1.0f, imguiIO.DisplaySize.x - reservedWidth));
  int renderHeight = static_cast<int>(imguiIO.DisplaySize.y);
  glViewport(0, 0, renderWidth, renderHeight);
    app.clear(0.02f, 0.02f, 0.05f, 1.0f);
    if (showNoiseBehind) {
      // Draw the noise map as a grayscale background behind particles using the same FBM.
      constexpr int N = 128;
      constexpr int bins = 32;
      std::vector<std::vector<Vec3>> buckets(bins);
      float worldScale = std::max(0.1f, userNoiseScale);
      for (int y = 0; y < N; ++y) {
        for (int x = 0; x < N; ++x) {
          float px = (static_cast<float>(x) / (N - 1) - 0.5f) * 2.0f;
          float py = (static_cast<float>(y) / (N - 1) - 0.5f) * 2.0f;
          float v = fbm_noise3(px * worldScale, py * worldScale, noiseTime, userNoiseOctaves);
          float vis = std::clamp((v - 0.5f) * noisePreviewContrast + 0.5f, 0.0f, 1.0f);
          int bin = std::min(bins - 1, static_cast<int>(vis * static_cast<float>(bins)));
          buckets[bin].push_back(Vec3{px, py, 0.0f});
        }
      }
      for (int b = 0; b < bins; ++b) {
        if (buckets[b].empty()) continue;
        float intensity = (static_cast<float>(b) + 0.5f) / static_cast<float>(bins);
        // Apply noise map contrast to background for visibility.
        intensity = std::clamp((intensity - 0.5f) * noisePreviewContrast + 0.5f, 0.0f, 1.0f);
        float alpha = 0.14f + 0.22f * intensity;
        app.draw_overlay(buckets[b].size(), buckets[b].data(), intensity, intensity, intensity, alpha);
      }
    }
    if (renderParticles && showParticles) {
      bool trailsActive = useGpuTrails && currentHistoryLength > 1;
      if (trailsActive != prevGpuTrails) {
        historyDirty = true;
        historyHead = 0;
        frameIndex = 0;
        prevGpuTrails = trailsActive;
      }
      if (useGpuTrails && currentHistoryLength > 1) {
        app.draw_trails_instanced(static_cast<size_t>(particleCount), currentHistoryLength, historyHead,
                                  0.8f, 0.9f, 1.0f, 0.6f);
      } else if (river_mode && !useGpuRiverPoints) {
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
    if (renderParticles && showParticles) {
      app.draw(particleCount, positions.data());
    }
#endif

#ifdef USE_OPENGL
    // Restore full viewport for ImGui.
    glViewport(0, 0, static_cast<GLsizei>(imguiIO.DisplaySize.x), static_cast<GLsizei>(imguiIO.DisplaySize.y));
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
  if (d_respawn) cudaFree(d_respawn);
#endif
#ifdef USE_OPENGL
  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplGlfw_Shutdown();
  ImGui::DestroyContext();
#endif
  std::cout << "Exiting visualization loop.\n";
  return 0;
}
