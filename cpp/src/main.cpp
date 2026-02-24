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
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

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

// Percentile buffer: collects data during calibration, then freezes a fixed
// baseline range.  After freeze(), normalize() maps against the locked bounds
// so real-time deviations show up instantly.
struct PercentileBuffer {
  std::vector<float> data;
  int head = 0;
  int count = 0;
  int capacity;
  bool frozen = false;
  float frozenLo = 0.0f;
  float frozenHi = 1.0f;
  PercentileBuffer(int cap = 3000) : data(cap, 0.0f), capacity(cap) {}
  void push(float v) {
    data[head] = v;
    head = (head + 1) % capacity;
    if (count < capacity) count++;
  }
  float percentile(float p) const {
    if (count == 0) return 0.0f;
    std::vector<float> sorted(data.begin(), data.begin() + count);
    std::sort(sorted.begin(), sorted.end());
    int idx = std::clamp(static_cast<int>(p * static_cast<float>(count - 1) + 0.5f), 0, count - 1);
    return sorted[idx];
  }
  // Lock the P5/P95 range from calibration data — all future normalize()
  // calls use these fixed bounds for instant responsiveness.
  void freeze(float lo_pct = 0.05f, float hi_pct = 0.95f) {
    if (count >= 10) {
      frozenLo = percentile(lo_pct);
      frozenHi = percentile(hi_pct);
      if (frozenHi - frozenLo < 1e-6f) frozenHi = frozenLo + 1.0f;
      frozen = true;
    }
  }
  float normalize(float v, float lo_pct = 0.05f, float hi_pct = 0.95f) const {
    if (frozen) {
      return std::clamp((v - frozenLo) / (frozenHi - frozenLo), 0.0f, 1.0f);
    }
    if (count < 10) return 0.5f;
    float p_lo = percentile(lo_pct);
    float p_hi = percentile(hi_pct);
    if (p_hi - p_lo < 1e-6f) return 0.5f;
    return std::clamp((v - p_lo) / (p_hi - p_lo), 0.0f, 1.0f);
  }
  void reset() { head = 0; count = 0; frozen = false; }
};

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
  ViewMode mode = ViewMode::Particles;
  const int scope_window = 256;
  std::vector<float> scope_latest;
  float userSpeedScale = 3.3f;
  float userSpeedMin = 0.5f;
  float userSpeedMax = 2.0f;
  float userSpeedJitter = 0.493f;
  float userDampScale = 2.05f;
  float userNoiseScale = 2.105f;
  float userNoiseRandomness = 0.153f;
  float userDirectionality = 0.0f;
  float userNoiseResponsiveness = 0.091f;
  float userNoiseFade = 0.015f;
  int userNoiseOctaves = 4;
  bool showNoiseMap = true;
  int trailSegments = 6;
  float noiseTime = []{
    std::mt19937 g(std::random_device{}());
    return std::uniform_real_distribution<float>(0.0f, 1000.0f)(g);
  }();    // random start in 3D noise field
  float colorTime = 0.0f;    // steadily advancing clock for color evolution (independent of noise fade)
  float colorBoost = 1.5f;
  float brightnessMin = 0.2f, brightnessMax = 10.0f;
  float manualAlpha = 0.32f;
  float alphaMin = 0.1f, alphaMax = 10.0f;
  float noisePreviewContrast = 3.714f;
  int particleCount = 600000;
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
  std::mt19937 rng(std::random_device{}());
  std::uniform_real_distribution<float> dist(-0.5f, 0.5f);
  std::uniform_real_distribution<float> seedDist(0.0f, 1.0f);
  auto initialize_particles = [&](int count) {
    positions.assign(static_cast<size_t>(count), Vec3{0, 0, 0});
    velocities.assign(static_cast<size_t>(count), Vec3{0, 0, 0});
    for (int i = 0; i < count; ++i) {
      positions[i] = {dist(rng), dist(rng), seedDist(rng)};  // z = color seed [0,1]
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
  static BandPowers smooth{0, 0, 0, 0, 0};
  size_t last_feature_idx = 0;
  bool announced_wait = false;
  bool have_features = false;
  float alpha_gain = 0.0f;
  float beta_gain = 0.0f;
  float red_noise = 0.0f;
  // Smoothed EEG-derived controls.
  auto smooth_val = [](float prev, float x) {
    return prev + 0.08f * (x - prev);
  };
  float calm = 0.0f, focus = 0.0f, instability = 0.0f, activation = 0.0f;
  // Clinical neurofeedback scores (alternative mode)
  NeurofeedbackScores nfScores{0, 0, 0, 0, 0};
  float nfCalm = 0.0f, nfFocus = 0.0f, nfEngagement = 0.0f, nfMeditation = 0.0f, nfArousal = 0.0f;
  bool useClinicalMode = false; // toggle: false=original, true=clinical ratios
  float alphaAsymmetry = 0.0f;
  struct ParamSet {
    float noiseResolution;
    float noiseResponsiveness;
    float noiseFade;
    float particleSpeed;
    float speedRandomness;
    float dampingScale;
    float downwardBias;
    float noiseMapContrast;
    float coherence;      // 0=chaotic, 1=organized streams
    float microAmount;    // 0=smooth, 1=fine turbulence
    float noiseRandomness;
    float noiseOctaves;   // stored as float for smooth blending, cast to int when used
  };
  ParamSet simParams{userNoiseScale, userNoiseResponsiveness, userNoiseFade,
                     userSpeedScale, userSpeedJitter, userDampScale, userDirectionality, noisePreviewContrast,
                     0.5f, 0.0f, userNoiseRandomness, static_cast<float>(userNoiseOctaves)};
  float wFlow = 0.25f, wActive = 0.25f, wSerene = 0.25f, wTurbulent = 0.25f;
  // Preview mode: -1 = off (EEG-driven), 0-3 = force that state
  int previewState = -1;
  int lastPreviewState = -1; // tracks changes so we snap once
  // Slider ranges (live; used for EEG normalization).
  float speedMin = 0.1f, speedMax = 6.0f;
  float dampingMin = 0.0f, dampingMax = 2.5f;
  float noiseResMin = 0.1f, noiseResMax = 8.0f;
  float noiseRandMin = 0.0f, noiseRandMax = 6.0f;
  float noiseRespMin = 0.0f, noiseRespMax = 3.0f;
  float noiseFadeMin = 0.0f, noiseFadeMax = 30.0f;
  float noiseContrastMin = 0.1f, noiseContrastMax = 4.0f;
  float speedJitterMin = 0.0f, speedJitterMax = 3.0f;
  float biasMin = 0.0f, biasMax = 10.0f;
  float countMin = 1000.0f, countMax = 1000000.0f;
  float trailMin = 3.0f, trailMax = 32.0f;

  // Passive calibration: continuously accumulate band power stats
  enum class CalState { Collecting, Done };
  CalState calState = CalState::Collecting;
  int calFrames = 0;
  const int calMinFrames = 60;       // ~4s minimum before baseline kicks in
  BandPowers calSum{0, 0, 0, 0, 0};    // running sum for mean
  BandPowers calSq{0, 0, 0, 0, 0};     // running sum-of-squares for std
  bool baselineReady = false;
  BandPowers calmMean{0, 0, 0, 0, 0};
  BandPowers calmStd{1, 1, 1, 1, 1};
  int lastSaveFrames = 0;            // for periodic auto-save

  // Percentile-based normalization buffers (rolling ~20s window)
  // Large buffers (~3+ min at ~4 Hz) so normalization adapts slowly and
  // preserves real signal dynamics instead of collapsing everything to 0.5.
  PercentileBuffer pctCalm(3000), pctFocus(3000), pctInst(3000), pctAct(3000);
  PercentileBuffer pctNfCalm(3000), pctNfFocus(3000), pctNfEng(3000), pctNfMed(3000), pctNfArousal(3000);

  // Artifact rejection stats
  int artifactFramesRejected = 0;
  int artifactFramesTotal = 0;
  float artifactRejectionRate = 0.0f;  // rolling percentage
  // Thresholds (uV) — configurable from UI
  float artifactPeakThreshold = 100.0f;   // peak-to-peak in 200ms window
  float artifactGradThreshold = 50.0f;    // per-sample voltage jump

  // Adaptive difficulty
  bool adaptiveDifficulty = false;
  float adaptiveLoPct = 0.05f;   // lower percentile for normalization
  float adaptiveHiPct = 0.95f;   // upper percentile for normalization
  // Reward rate tracking (per NF score, 60s sliding window)
  static constexpr int REWARD_WINDOW = 900;  // ~60s at 15 Hz feature rate
  std::vector<int> rewardHistory(REWARD_WINDOW, 0);  // 1=rewarded, 0=not
  int rewardHead = 0, rewardCount = 0;
  float rewardRate = 0.0f;
  float lastDifficultyAdjust = 0.0f;  // seconds since last adjustment

  // Profile state
  std::string profileName = "default";
  char profileNameBuf[128] = "default";
  std::string profileDir;
  std::vector<std::string> profileList;
  int selectedProfileIdx = -1;
  std::string profileStatus;       // status message shown in UI
  bool profileDirty = false;       // true after recalibration; gates Save for existing profiles
  bool profileExists = false;      // true if current profile was loaded from disk
  float profileStatusTimer = 0.0f; // seconds remaining to show status
  {
    const char* home = std::getenv("HOME");
    profileDir = std::string(home ? home : ".") + "/.eegvis/profiles/";
    std::filesystem::create_directories(profileDir);
  }

  auto scan_profiles = [&]() {
    profileList.clear();
    selectedProfileIdx = -1;
    for (const auto& entry : std::filesystem::directory_iterator(profileDir)) {
      if (entry.is_regular_file() && entry.path().extension() == ".json") {
        std::string stem = entry.path().stem().string();
        profileList.push_back(stem);
      }
    }
    std::sort(profileList.begin(), profileList.end());
    for (int i = 0; i < static_cast<int>(profileList.size()); ++i) {
      if (profileList[i] == profileName) {
        selectedProfileIdx = i;
        break;
      }
    }
  };

  auto save_profile = [&]() {
    nlohmann::json j;
    j["name"] = profileName;
    j["calFrames"] = calFrames;
    j["calSum"] = {calSum.theta, calSum.alpha, calSum.smr, calSum.beta, calSum.gamma};
    j["calSq"] = {calSq.theta, calSq.alpha, calSq.smr, calSq.beta, calSq.gamma};
    j["calmMean"] = {calmMean.theta, calmMean.alpha, calmMean.smr, calmMean.beta, calmMean.gamma};
    j["calmStd"] = {calmStd.theta, calmStd.alpha, calmStd.smr, calmStd.beta, calmStd.gamma};
    j["useClinicalMode"] = useClinicalMode;
    j["adaptiveDifficulty"] = adaptiveDifficulty;
    j["adaptiveLoPct"] = adaptiveLoPct;
    j["adaptiveHiPct"] = adaptiveHiPct;
    // Save frozen baseline ranges so they persist across sessions
    j["frozenOrig"] = {
      {pctCalm.frozenLo, pctCalm.frozenHi},
      {pctFocus.frozenLo, pctFocus.frozenHi},
      {pctInst.frozenLo, pctInst.frozenHi},
      {pctAct.frozenLo, pctAct.frozenHi}
    };
    j["frozenNf"] = {
      {pctNfCalm.frozenLo, pctNfCalm.frozenHi},
      {pctNfFocus.frozenLo, pctNfFocus.frozenHi},
      {pctNfEng.frozenLo, pctNfEng.frozenHi},
      {pctNfMed.frozenLo, pctNfMed.frozenHi},
      {pctNfArousal.frozenLo, pctNfArousal.frozenHi}
    };
    std::ofstream f(profileDir + profileName + ".json");
    if (f) {
      f << j.dump(2);
      profileStatus = "Saved \"" + profileName + "\"";
      profileStatusTimer = 3.0f;
      scan_profiles(); // refresh list so new profile appears
    } else {
      profileStatus = "Failed to save!";
      profileStatusTimer = 3.0f;
    }
  };

  auto load_profile = [&](const std::string& name) -> bool {
    std::ifstream f(profileDir + name + ".json");
    if (!f) {
      profileStatus = "Profile \"" + name + "\" not found";
      profileStatusTimer = 3.0f;
      return false;
    }
    nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
    if (j.is_discarded()) {
      profileStatus = "Profile \"" + name + "\" has invalid JSON";
      profileStatusTimer = 3.0f;
      return false;
    }
    profileName = j.value("name", name);
    strncpy(profileNameBuf, profileName.c_str(), sizeof(profileNameBuf) - 1);
    profileNameBuf[sizeof(profileNameBuf) - 1] = '\0';
    calFrames = j.value("calFrames", 0);
    if (j.contains("calSum")) {
      auto s = j["calSum"];
      if (s.size() >= 5) calSum = {s[0], s[1], s[2], s[3], s[4]};
      else if (s.size() >= 4) calSum = {s[0], s[1], 0, s[2], s[3]};  // old format: no SMR
    }
    if (j.contains("calSq")) {
      auto s = j["calSq"];
      if (s.size() >= 5) calSq = {s[0], s[1], s[2], s[3], s[4]};
      else if (s.size() >= 4) calSq = {s[0], s[1], 0, s[2], s[3]};
    }
    if (j.contains("calmMean")) {
      auto cm = j["calmMean"];
      if (cm.size() >= 5) calmMean = {cm[0], cm[1], cm[2], cm[3], cm[4]};
      else if (cm.size() >= 4) calmMean = {cm[0], cm[1], 0, cm[2], cm[3]};
    }
    if (j.contains("calmStd")) {
      auto cs = j["calmStd"];
      if (cs.size() >= 5) calmStd = {cs[0], cs[1], cs[2], cs[3], cs[4]};
      else if (cs.size() >= 4) calmStd = {cs[0], cs[1], 1, cs[2], cs[3]};
    }
    useClinicalMode = j.value("useClinicalMode", false);
    adaptiveDifficulty = j.value("adaptiveDifficulty", false);
    adaptiveLoPct = j.value("adaptiveLoPct", 0.05f);
    adaptiveHiPct = j.value("adaptiveHiPct", 0.95f);
    // Restore frozen baseline ranges from saved profile
    auto restoreFrozen = [](PercentileBuffer &buf, const nlohmann::json &arr) {
      if (arr.size() >= 2) {
        buf.frozenLo = arr[0];
        buf.frozenHi = arr[1];
        if (buf.frozenHi - buf.frozenLo > 1e-6f) buf.frozen = true;
      }
    };
    if (j.contains("frozenOrig") && j["frozenOrig"].size() >= 4) {
      restoreFrozen(pctCalm, j["frozenOrig"][0]);
      restoreFrozen(pctFocus, j["frozenOrig"][1]);
      restoreFrozen(pctInst, j["frozenOrig"][2]);
      restoreFrozen(pctAct, j["frozenOrig"][3]);
    }
    if (j.contains("frozenNf") && j["frozenNf"].size() >= 5) {
      restoreFrozen(pctNfCalm, j["frozenNf"][0]);
      restoreFrozen(pctNfFocus, j["frozenNf"][1]);
      restoreFrozen(pctNfEng, j["frozenNf"][2]);
      restoreFrozen(pctNfMed, j["frozenNf"][3]);
      restoreFrozen(pctNfArousal, j["frozenNf"][4]);
    }
    if (calFrames >= calMinFrames) {
      calState = CalState::Done;
      baselineReady = true;
    } else {
      calState = CalState::Collecting;
      baselineReady = false;
    }
    lastSaveFrames = calFrames;
    profileExists = true;
    profileDirty = false;  // just loaded — no changes yet
    scan_profiles(); // update selected index
    profileStatus = "Loaded \"" + profileName + "\" (" + std::to_string(calFrames) + " frames)";
    profileStatusTimer = 3.0f;
    return true;
  };

  scan_profiles();
  if (load_profile(profileName)) {
    std::cout << "Profile \"" << profileName << "\" loaded: " << calFrames
              << " cal frames, baseline " << (baselineReady ? "ready" : "collecting")
              << ", mode " << (useClinicalMode ? "clinical" : "original") << std::endl;
    profileStatusTimer = 5.0f;  // show status longer on startup
  } else {
    std::cout << "No saved profile found — will calibrate from scratch." << std::endl;
  }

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
    colorTime += dt;  // steady ~1.0/sec for evolving color fields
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
    bool river_mode = true;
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

      // --- Per-channel artifact rejection ---
      // Continuously learn typical data range; only reject after enough samples seen.
      bool artifactDetected = false;
      {
        // Measure peak-to-peak and max gradient for this frame
        float framePP = 0.0f, frameGrad = 0.0f;
        for (int ch = 0; ch < channels; ++ch) {
          const int chOffset = ch * window;
          float chMin = latest[chOffset], chMax = chMin;
          for (int s = 1; s < window; ++s) {
            float v = latest[chOffset + s];
            if (v < chMin) chMin = v;
            if (v > chMax) chMax = v;
            frameGrad = std::max(frameGrad, std::abs(v - latest[chOffset + s - 1]));
          }
          framePP = std::max(framePP, chMax - chMin);
        }

        // Always learn typical range (EMA), even after calibration
        static float typicalPP = 0.0f, typicalGrad = 0.0f;
        static int artSamples = 0;
        if (artSamples == 0) {
          typicalPP = framePP;
          typicalGrad = frameGrad;
        } else {
          typicalPP = 0.95f * typicalPP + 0.05f * framePP;
          typicalGrad = 0.95f * typicalGrad + 0.05f * frameGrad;
        }
        artSamples++;
        // Update thresholds at 5x typical (generous)
        artifactPeakThreshold = typicalPP * 5.0f;
        artifactGradThreshold = typicalGrad * 5.0f;

        // Only reject after we've seen enough data to know what's normal
        if (artSamples > 30) {
          artifactFramesTotal++;
          if (framePP > artifactPeakThreshold || frameGrad > artifactGradThreshold) {
            artifactDetected = true;
            artifactFramesRejected++;
          }
          artifactRejectionRate = 0.99f * artifactRejectionRate + 0.01f * (artifactDetected ? 1.0f : 0.0f);
        }
      }

      // Skip feature computation if artifact detected
      if (!artifactDetected) {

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
      // Soft artifact gating (dampen gains on variance spikes that pass threshold)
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

      // Passive calibration: accumulate band power stats continuously
      calSum.theta += bp.theta;  calSq.theta += bp.theta * bp.theta;
      calSum.alpha += bp.alpha;  calSq.alpha += bp.alpha * bp.alpha;
      calSum.smr   += bp.smr;    calSq.smr   += bp.smr   * bp.smr;
      calSum.beta  += bp.beta;   calSq.beta  += bp.beta  * bp.beta;
      calSum.gamma += bp.gamma;  calSq.gamma += bp.gamma * bp.gamma;
      calFrames++;
      if (calState == CalState::Collecting && calFrames >= calMinFrames) {
        calState = CalState::Done;
        std::cout << "\nPassive calibration ready (" << calFrames << " frames)." << std::endl;
      }

      const float ema = 0.8f;
      smooth.theta = ema * smooth.theta + (1.0f - ema) * bp.theta;
      smooth.alpha = ema * smooth.alpha + (1.0f - ema) * bp.alpha;
      smooth.smr   = ema * smooth.smr   + (1.0f - ema) * bp.smr;
      smooth.beta  = ema * smooth.beta  + (1.0f - ema) * bp.beta;
      smooth.gamma = ema * smooth.gamma + (1.0f - ema) * bp.gamma;

      // Raw band ratios — clamped to sane range, percentile buffers handle normalization
      alpha_gain = std::clamp(smooth.alpha / (smooth.theta + 1e-3f), 0.0f, 20.0f);
      beta_gain = std::clamp(smooth.beta / (smooth.theta + 1e-3f), 0.0f, 20.0f);
      float activation_ratio = std::clamp(beta_gain / (alpha_gain + 1e-3f), 0.0f, 20.0f);

      if (calState == CalState::Done) {
        float n = static_cast<float>(calFrames);
        calmMean = {calSum.theta / n, calSum.alpha / n, calSum.smr / n, calSum.beta / n, calSum.gamma / n};
        calmStd = {
            std::sqrt(std::max(0.0f, calSq.theta / n - calmMean.theta * calmMean.theta)),
            std::sqrt(std::max(0.0f, calSq.alpha / n - calmMean.alpha * calmMean.alpha)),
            std::sqrt(std::max(0.0f, calSq.smr   / n - calmMean.smr   * calmMean.smr)),
            std::sqrt(std::max(0.0f, calSq.beta  / n - calmMean.beta  * calmMean.beta)),
            std::sqrt(std::max(0.0f, calSq.gamma / n - calmMean.gamma * calmMean.gamma))};
        if (!baselineReady) {
          baselineReady = true;
          // Freeze percentile bounds from calibration data — all future
          // normalization uses these fixed ranges for instant responsiveness.
          pctCalm.freeze(adaptiveLoPct, adaptiveHiPct);
          pctFocus.freeze(adaptiveLoPct, adaptiveHiPct);
          pctInst.freeze(adaptiveLoPct, adaptiveHiPct);
          pctAct.freeze(adaptiveLoPct, adaptiveHiPct);
          pctNfCalm.freeze(adaptiveLoPct, adaptiveHiPct);
          pctNfFocus.freeze(adaptiveLoPct, adaptiveHiPct);
          pctNfEng.freeze(adaptiveLoPct, adaptiveHiPct);
          pctNfMed.freeze(adaptiveLoPct, adaptiveHiPct);
          pctNfArousal.freeze(adaptiveLoPct, adaptiveHiPct);
          std::cout << "Baseline frozen — deviations now map instantly." << std::endl;
          profileDirty = true;
          save_profile();
        }
        if (profileDirty && calFrames - lastSaveFrames >= 300) {
          save_profile();
          lastSaveFrames = calFrames;
        }
      }

      alpha_gain *= artifactGate;
      beta_gain *= artifactGate;

      // Push raw ratios into percentile buffers (single normalization stage)
      {
        pctCalm.push(alpha_gain);
        pctFocus.push(beta_gain);
        pctInst.push(spike);
        pctAct.push(activation_ratio);
      }

      // Compute clinical neurofeedback ratios from smoothed band powers
      nfScores = compute_neurofeedback_scores(smooth);
      {
        // Push RAW ratios into percentile buffers (no pre-clamping — let
        // the percentile buffer capture the full dynamic range).
        pctNfCalm.push(nfScores.calm);
        pctNfFocus.push(nfScores.focus);
        pctNfEng.push(nfScores.engagement);
        pctNfMed.push(nfScores.meditation);
        pctNfArousal.push(nfScores.arousal);

        // Normalize each score to [0,1] using its own rolling percentiles
        float nfCalmRaw, nfFocusRaw, nfEngRaw, nfMedRaw, nfArousalRaw;
        if (baselineReady) {
          nfCalmRaw = pctNfCalm.normalize(nfScores.calm, adaptiveLoPct, adaptiveHiPct);
          nfFocusRaw = pctNfFocus.normalize(nfScores.focus, adaptiveLoPct, adaptiveHiPct);
          nfEngRaw = pctNfEng.normalize(nfScores.engagement, adaptiveLoPct, adaptiveHiPct);
          nfMedRaw = pctNfMed.normalize(nfScores.meditation, adaptiveLoPct, adaptiveHiPct);
          nfArousalRaw = pctNfArousal.normalize(nfScores.arousal, adaptiveLoPct, adaptiveHiPct);
        } else {
          // Before calibration: simple clamp so there's some movement
          nfCalmRaw = std::clamp(nfScores.calm / 3.0f, 0.0f, 1.0f);
          nfFocusRaw = std::clamp(nfScores.focus / 3.0f, 0.0f, 1.0f);
          nfEngRaw = std::clamp(nfScores.engagement / 3.0f, 0.0f, 1.0f);
          nfMedRaw = std::clamp(nfScores.meditation / 3.0f, 0.0f, 1.0f);
          nfArousalRaw = std::clamp(nfScores.arousal / 3.0f, 0.0f, 1.0f);
        }

        nfCalm = smooth_val(nfCalm, nfCalmRaw);
        nfFocus = smooth_val(nfFocus, nfFocusRaw);
        nfEngagement = smooth_val(nfEngagement, nfEngRaw);
        nfMeditation = smooth_val(nfMeditation, nfMedRaw);
        nfArousal = smooth_val(nfArousal, nfArousalRaw);
      }

      float rawAsym = compute_alpha_asymmetry(latest, channels, window);
      alphaAsymmetry = smooth_val(alphaAsymmetry, rawAsym);

      static int log_counter = 0;
      if (++log_counter % 30 == 0) { // log every ~30 feature updates (~2s)
        std::cout << "Features theta/alpha/smr/beta/gamma: " << smooth.theta << " / "
                  << smooth.alpha << " / " << smooth.smr << " / " << smooth.beta << " / " << smooth.gamma
                  << " | gains alpha/beta: " << alpha_gain << " / " << beta_gain
                  << " | calState: " << static_cast<int>(calState)
                  << " | artifactGate: " << artifactGate
                  << " | calm/focus/inst/act: " << calm << "/" << focus << "/" << instability << "/" << activation
                  << " | nf C/F/E/M/A: " << nfCalm << "/" << nfFocus << "/" << nfEngagement << "/" << nfMeditation << "/" << nfArousal
                  << " | mode: " << (useClinicalMode ? "clinical" : "original") << std::endl;
      }

      // EEG → motion/color mapping (smoothed).
      // Normalize using rolling percentiles for full dynamic range,
      // with simple clamp fallback before calibration completes.
      float calmRaw, focusRaw, instabilityRaw, activationRaw;
      if (baselineReady) {
        calmRaw = pctCalm.normalize(alpha_gain, adaptiveLoPct, adaptiveHiPct);
        focusRaw = pctFocus.normalize(beta_gain, adaptiveLoPct, adaptiveHiPct);
        instabilityRaw = pctInst.normalize(spike, adaptiveLoPct, adaptiveHiPct);
        activationRaw = pctAct.normalize(activation_ratio, adaptiveLoPct, adaptiveHiPct);
      } else {
        calmRaw = std::clamp(alpha_gain / 3.0f, 0.0f, 1.0f);
        focusRaw = std::clamp(beta_gain / 3.0f, 0.0f, 1.0f);
        instabilityRaw = std::clamp(spike * 0.5f, 0.0f, 1.0f);
        activationRaw = std::clamp(beta_gain / (alpha_gain + 1e-3f), 0.0f, 1.0f);
      }

      calm = smooth_val(calm, calmRaw);
      focus = smooth_val(focus, focusRaw);
      instability = smooth_val(instability, instabilityRaw);
      activation = smooth_val(activation, activationRaw);

      // Sharper state classification with more separation
      float relaxation = calm * (1.0f - activation);       // high alpha, low beta/alpha ratio
      float engagement = focus * activation * (1.0f - instability); // high beta, high activation, stable
      float arousal = activation * (1.0f - calm * 0.5f);   // high activation, not deeply calm
      float distress = instability * (1.0f - focus * 0.3f) + // instability + lack of focus
                       std::clamp(activation - 0.7f, 0.0f, 1.0f) * 0.5f; // very high activation

      // Power curve (^2) amplifies differences between states
      wSerene = relaxation * relaxation;
      wFlow = engagement * engagement;
      wActive = (arousal * (1.0f - relaxation)) * (arousal * (1.0f - relaxation));
      wTurbulent = distress * distress;

      float sumW = wSerene + wFlow + wActive + wTurbulent + 1e-6f;
      wSerene /= sumW; wFlow /= sumW; wActive /= sumW; wTurbulent /= sumW;

      } // end if (!artifactDetected)
    }

    // Build generic state weights array for n-way blending
    static constexpr int MAX_STATES = 5;
    int numStates = useClinicalMode ? 5 : 4;
    float stateWeights[MAX_STATES] = {0};

    // Clamp previewState if mode changed and it's now out of range
    if (previewState >= numStates) previewState = -1;

    if (useClinicalMode) {
      // Clinical mode: 5 states driven directly by neurofeedback scores.
      // Apply power curve (^3) to amplify differences — without this,
      // the 5 ratios hover near 20% each because they're correlated.
      float s[5] = {
        nfCalm * nfCalm * nfCalm,
        nfFocus * nfFocus * nfFocus,
        nfEngagement * nfEngagement * nfEngagement,
        nfMeditation * nfMeditation * nfMeditation,
        nfArousal * nfArousal * nfArousal,
      };
      float sum5 = s[0] + s[1] + s[2] + s[3] + s[4] + 1e-6f;
      stateWeights[0] = s[0] / sum5;
      stateWeights[1] = s[1] / sum5;
      stateWeights[2] = s[2] / sum5;
      stateWeights[3] = s[3] / sum5;
      stateWeights[4] = s[4] / sum5;
      activation = nfArousal;
      // Map 5 clinical → 4 color weights
      wSerene = stateWeights[0] + stateWeights[3]; // calm + meditation
      wFlow = stateWeights[1];                      // focus
      wActive = stateWeights[2];                    // engagement
      wTurbulent = stateWeights[4];                 // arousal
    } else {
      // Original mode: 4 states from ad-hoc classification (already computed above)
      stateWeights[0] = wSerene;
      stateWeights[1] = wFlow;
      stateWeights[2] = wActive;
      stateWeights[3] = wTurbulent;
    }

    // Adaptive difficulty: adjust percentile bounds to maintain ~65% reward rate
    if (adaptiveDifficulty && previewState < 0) {
      // A "reward" = dominant state weight > 0.4 (clear dominance)
      float maxW = 0.0f;
      for (int i = 0; i < numStates; ++i) maxW = std::max(maxW, stateWeights[i]);
      int rewarded = (maxW > 0.4f) ? 1 : 0;
      rewardHistory[rewardHead] = rewarded;
      rewardHead = (rewardHead + 1) % REWARD_WINDOW;
      if (rewardCount < REWARD_WINDOW) rewardCount++;
      // Compute rolling reward rate
      int rewardSum = 0;
      for (int i = 0; i < rewardCount; ++i) rewardSum += rewardHistory[i];
      rewardRate = static_cast<float>(rewardSum) / static_cast<float>(rewardCount);
      // Adjust every ~4 seconds (60 frames at ~15 Hz feature rate)
      lastDifficultyAdjust += dt;
      if (lastDifficultyAdjust > 4.0f && rewardCount >= 30) {
        lastDifficultyAdjust = 0.0f;
        if (rewardRate > 0.70f) {
          // Too easy — narrow the percentile range (harder)
          adaptiveLoPct = std::min(adaptiveLoPct + 0.02f, 0.30f);
          adaptiveHiPct = std::max(adaptiveHiPct - 0.02f, 0.70f);
        } else if (rewardRate < 0.60f) {
          // Too hard — widen the percentile range (easier)
          adaptiveLoPct = std::max(adaptiveLoPct - 0.02f, 0.02f);
          adaptiveHiPct = std::min(adaptiveHiPct + 0.02f, 0.98f);
        }
      }
    }

    // Preview mode: override weights to force a single state at 100%
    // Disabled when EEG drives controls — purely EEG-driven in that mode.
    if (eegControlsEnabled) previewState = -1;
    if (previewState >= 0 && previewState < numStates) {
      for (int i = 0; i < numStates; ++i)
        stateWeights[i] = (i == previewState) ? 1.0f : 0.0f;
      activation = (previewState >= 2) ? 0.8f : 0.3f;
      // Update color weights to match preview
      if (useClinicalMode) {
        wSerene = stateWeights[0] + stateWeights[3];
        wFlow = stateWeights[1];
        wActive = stateWeights[2];
        wTurbulent = stateWeights[4];
      } else {
        wSerene = stateWeights[0]; wFlow = stateWeights[1];
        wActive = stateWeights[2]; wTurbulent = stateWeights[3];
      }
    }

    // State presets — Original (4 user-tuned) and Clinical (5 neurofeedback-derived)
    //                              noiseRes  resp    fade    speed   rnd     damp    bias   contrast coh   micro  noiseRnd  octaves
    ParamSet origPresets[4] = {
      {0.4537f, 0.0224f, 0.5821f, 3.2983f, 0.4930f, 2.0522f, 0.0f, 3.714f, 0.80f, 0.00f, 0.153f,  3.0f},  // Serene
      {1.8097f, 0.0672f, 0.4830f, 3.8707f, 0.0000f, 0.0000f, 0.0f, 3.714f, 0.90f, 0.00f, 0.153f,  2.0f},  // Flow
      {5.2291f, 0.0448f, 3.9030f, 3.8707f, 0.7388f, 0.5970f, 0.0f, 3.714f, 0.30f, 0.20f, 0.153f,  4.0f},  // Active
      {8.0000f, 0.0895f, 30.00f,  3.8707f, 0.7388f, 0.8955f, 0.0f, 3.714f, 0.00f, 0.50f, 4.6306f, 8.0f},  // Turbulent
    };
    ParamSet clinPresets[5] = {
      {0.5f,  0.03f, 0.3f,  2.5f, 0.2f,  1.8f, 0.0f, 3.5f, 0.90f, 0.00f, 0.10f, 2.0f},  // Calm
      {2.0f,  0.08f, 0.5f,  3.5f, 0.0f,  0.3f, 0.0f, 3.7f, 0.95f, 0.00f, 0.10f, 3.0f},  // Focus
      {3.0f,  0.10f, 1.5f,  3.8f, 0.3f,  0.5f, 0.0f, 3.7f, 0.60f, 0.15f, 0.20f, 4.0f},  // Engagement
      {0.3f,  0.01f, 0.1f,  1.5f, 0.1f,  2.2f, 0.0f, 3.3f, 0.95f, 0.00f, 0.05f, 2.0f},  // Meditation
      {6.0f,  0.09f, 8.0f,  3.9f, 0.8f,  0.7f, 0.0f, 3.8f, 0.10f, 0.40f, 2.00f, 6.0f},  // Arousal
    };
    const ParamSet* activePresets = useClinicalMode ? clinPresets : origPresets;

    if (eegControlsEnabled) {
      // EEG mode: n-way weighted blend of presets
      ParamSet target{0,0,0,0,0,0,0,0,0,0,0,0};
      for (int s = 0; s < numStates; ++s) {
        float w = stateWeights[s];
        target.noiseResolution    += w * activePresets[s].noiseResolution;
        target.noiseResponsiveness += w * activePresets[s].noiseResponsiveness;
        target.noiseFade          += w * activePresets[s].noiseFade;
        target.particleSpeed      += w * activePresets[s].particleSpeed;
        target.speedRandomness    += w * activePresets[s].speedRandomness;
        target.dampingScale       += w * activePresets[s].dampingScale;
        target.downwardBias       += w * activePresets[s].downwardBias;
        target.noiseMapContrast   += w * activePresets[s].noiseMapContrast;
        target.coherence          += w * activePresets[s].coherence;
        target.microAmount        += w * activePresets[s].microAmount;
        target.noiseRandomness    += w * activePresets[s].noiseRandomness;
        target.noiseOctaves       += w * activePresets[s].noiseOctaves;
      }
      auto clamp_to_range = [](float v, float minv, float maxv) {
        float norm = (v - minv) / std::max(1e-5f, maxv - minv);
        norm = std::clamp(norm, 0.0f, 1.0f);
        return minv + norm * (maxv - minv);
      };
      auto blend_param = [](float current, float tgt) {
        return current + 0.02f * (tgt - current);
      };
      simParams.noiseResolution = blend_param(simParams.noiseResolution, clamp_to_range(target.noiseResolution, noiseResMin, noiseResMax));
      simParams.noiseResponsiveness = blend_param(simParams.noiseResponsiveness, clamp_to_range(target.noiseResponsiveness, noiseRespMin, noiseRespMax));
      simParams.noiseFade = blend_param(simParams.noiseFade, clamp_to_range(target.noiseFade, noiseFadeMin, noiseFadeMax));
      simParams.particleSpeed = blend_param(simParams.particleSpeed, clamp_to_range(target.particleSpeed, speedMin, speedMax));
      simParams.speedRandomness = blend_param(simParams.speedRandomness, clamp_to_range(target.speedRandomness, speedJitterMin, speedJitterMax));
      simParams.dampingScale = blend_param(simParams.dampingScale, clamp_to_range(target.dampingScale, dampingMin, dampingMax));
      simParams.downwardBias = blend_param(simParams.downwardBias, clamp_to_range(target.downwardBias, biasMin, biasMax));
      simParams.noiseMapContrast = blend_param(simParams.noiseMapContrast, clamp_to_range(target.noiseMapContrast, noiseContrastMin, noiseContrastMax));
      simParams.coherence = blend_param(simParams.coherence, std::clamp(target.coherence, 0.0f, 1.0f));
      simParams.microAmount = blend_param(simParams.microAmount, std::clamp(target.microAmount, 0.0f, 1.0f));
      simParams.noiseRandomness = blend_param(simParams.noiseRandomness, clamp_to_range(target.noiseRandomness, noiseRandMin, noiseRandMax));
      simParams.noiseOctaves = blend_param(simParams.noiseOctaves, std::clamp(target.noiseOctaves, 1.0f, 8.0f));

      userNoiseScale = simParams.noiseResolution;
      userNoiseResponsiveness = simParams.noiseResponsiveness;
      userNoiseFade = simParams.noiseFade;
      userSpeedScale = simParams.particleSpeed;
      userSpeedJitter = simParams.speedRandomness;
      userDampScale = simParams.dampingScale;
      userDirectionality = simParams.downwardBias;
      noisePreviewContrast = simParams.noiseMapContrast;
      userNoiseRandomness = simParams.noiseRandomness;
      userNoiseOctaves = std::clamp(static_cast<int>(simParams.noiseOctaves + 0.5f), 1, 8);
    } else if (previewState != lastPreviewState && previewState >= 0 && previewState < numStates) {
      // Preview button just clicked: snap sliders to that state's preset once
      const ParamSet &p = activePresets[previewState];
      userNoiseScale = p.noiseResolution;
      userNoiseResponsiveness = p.noiseResponsiveness;
      userNoiseFade = p.noiseFade;
      userSpeedScale = p.particleSpeed;
      userSpeedJitter = p.speedRandomness;
      userDampScale = p.dampingScale;
      userDirectionality = p.downwardBias;
      noisePreviewContrast = p.noiseMapContrast;
      userNoiseRandomness = p.noiseRandomness;
      userNoiseOctaves = std::clamp(static_cast<int>(p.noiseOctaves + 0.5f), 1, 8);
      simParams = p;
    }
    // else: EEG off, no new preview click — sliders stay where user put them
    lastPreviewState = previewState;

    // Update color weights every frame so slider changes take effect immediately.
#ifdef USE_OPENGL
    app.set_color_weights(wFlow, wActive, wSerene, wTurbulent, activation, colorBoost, manualAlpha, alphaAsymmetry, colorTime);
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
    ImGui::Text("Alpha gain: %.2f  Beta gain: %.2f", alpha_gain, beta_gain);
    ImGui::Text("Samples in buffer: %zu", written);
    {
      int noiseToggle = showNoiseMap ? 1 : 0;
      ImGui::RadioButton("Noise map preview", &noiseToggle, 1);
      ImGui::SameLine();
      ImGui::RadioButton("Hide noise map", &noiseToggle, 0);
      showNoiseMap = (noiseToggle == 1);
    }

    ImGui::SeparatorText("Profile");
    {
      // Profile list selector
      if (!profileList.empty()) {
        const char* preview = (selectedProfileIdx >= 0 && selectedProfileIdx < static_cast<int>(profileList.size()))
                              ? profileList[selectedProfileIdx].c_str() : "Select profile...";
        if (ImGui::BeginCombo("##profiles", preview)) {
          for (int i = 0; i < static_cast<int>(profileList.size()); ++i) {
            bool isSelected = (i == selectedProfileIdx);
            if (ImGui::Selectable(profileList[i].c_str(), isSelected)) {
              selectedProfileIdx = i;
              load_profile(profileList[i]);
            }
            if (isSelected) ImGui::SetItemDefaultFocus();
          }
          ImGui::EndCombo();
        }
      } else {
        ImGui::TextDisabled("No saved profiles");
      }
      // New profile name + save
      ImGui::InputText("Name", profileNameBuf, sizeof(profileNameBuf));
      ImGui::SameLine();
      {
        // For existing profiles, only allow save after recalibration.
        // New profile names can always be saved.
        bool isNewName = (std::string(profileNameBuf) != profileName) || !profileExists;
        bool canSave = isNewName || profileDirty;
        if (!canSave) ImGui::BeginDisabled();
        if (ImGui::Button("Save")) {
          profileName = std::string(profileNameBuf);
          profileDirty = false;
          profileExists = true;
          save_profile();
        }
        if (!canSave) ImGui::EndDisabled();
      }
      ImGui::SameLine();
      if (ImGui::Button("Refresh")) {
        scan_profiles();
      }
      // Delete button
      if (selectedProfileIdx >= 0 && selectedProfileIdx < static_cast<int>(profileList.size())) {
        ImGui::SameLine();
        if (ImGui::Button("Delete")) {
          ImGui::OpenPopup("ConfirmDelete");
        }
        if (ImGui::BeginPopup("ConfirmDelete")) {
          ImGui::Text("Delete \"%s\"?", profileList[selectedProfileIdx].c_str());
          if (ImGui::Button("Yes, delete")) {
            std::string path = profileDir + profileList[selectedProfileIdx] + ".json";
            std::filesystem::remove(path);
            profileStatus = "Deleted \"" + profileList[selectedProfileIdx] + "\"";
            profileStatusTimer = 3.0f;
            scan_profiles();
            ImGui::CloseCurrentPopup();
          }
          ImGui::SameLine();
          if (ImGui::Button("Cancel")) {
            ImGui::CloseCurrentPopup();
          }
          ImGui::EndPopup();
        }
      }
      // Status message
      if (profileStatusTimer > 0.0f) {
        profileStatusTimer -= dt;
        ImGui::TextColored(ImVec4(0.3f, 1.0f, 0.5f, std::min(1.0f, profileStatusTimer)), "%s", profileStatus.c_str());
      }

    ImGui::SeparatorText("Preview State");
    {
      // Auto-clear preview when EEG control is enabled or mode changes
      if (eegControlsEnabled && previewState >= 0) previewState = -1;
      if (previewState >= numStates) previewState = -1;

      const char* origLabels[] = {"Serene", "Flow", "Active", "Turbulent"};
      ImVec4 origColors[] = {
        ImVec4(0.10f, 0.35f, 0.80f, 1.0f),  // serene: blue
        ImVec4(0.80f, 0.65f, 0.10f, 1.0f),  // flow: gold
        ImVec4(0.45f, 0.20f, 0.80f, 1.0f),  // active: purple
        ImVec4(0.80f, 0.15f, 0.25f, 1.0f),  // turbulent: red
      };
      const char* clinLabels[] = {"Calm", "Focus", "Engage", "Meditate", "Arousal"};
      ImVec4 clinColors[] = {
        ImVec4(0.20f, 0.50f, 0.85f, 1.0f),  // calm: light blue
        ImVec4(0.85f, 0.70f, 0.10f, 1.0f),  // focus: amber
        ImVec4(0.15f, 0.70f, 0.35f, 1.0f),  // engagement: green
        ImVec4(0.20f, 0.15f, 0.70f, 1.0f),  // meditation: indigo
        ImVec4(0.85f, 0.25f, 0.15f, 1.0f),  // arousal: red-orange
      };
      const char** stateLabels = useClinicalMode ? clinLabels : origLabels;
      ImVec4* btnColors = useClinicalMode ? clinColors : origColors;

      bool disabled = eegControlsEnabled;
      if (disabled) ImGui::BeginDisabled();
      for (int s = 0; s < numStates; ++s) {
        if (s > 0) ImGui::SameLine();
        bool isActive = (previewState == s);
        if (isActive) {
          ImGui::PushStyleColor(ImGuiCol_Button, btnColors[s]);
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(btnColors[s].x * 1.2f, btnColors[s].y * 1.2f, btnColors[s].z * 1.2f, 1.0f));
          ImGui::PushStyleColor(ImGuiCol_ButtonActive, btnColors[s]);
        } else {
          ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(btnColors[s].x * 0.4f, btnColors[s].y * 0.4f, btnColors[s].z * 0.4f, 1.0f));
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(btnColors[s].x * 0.7f, btnColors[s].y * 0.7f, btnColors[s].z * 0.7f, 1.0f));
          ImGui::PushStyleColor(ImGuiCol_ButtonActive, btnColors[s]);
        }
        if (ImGui::Button(stateLabels[s])) {
          previewState = isActive ? -1 : s;
        }
        ImGui::PopStyleColor(3);
      }
      if (previewState >= 0) {
        ImGui::SameLine();
        if (ImGui::Button("X")) previewState = -1;
        if (previewState >= 0) {
          ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "Previewing %s", stateLabels[previewState]);
        }
      } else if (!disabled) {
        ImGui::TextDisabled("Uncheck EEG to preview states");
      }
      if (disabled) {
        ImGui::TextDisabled("Disable \"EEG drives controls\" to preview");
        ImGui::EndDisabled();
      }
    }

    ImGui::SeparatorText("Brain State");
      // Mode toggle
      {
        bool origMode = !useClinicalMode;
        if (ImGui::RadioButton("Original", origMode)) useClinicalMode = false;
        ImGui::SameLine();
        if (ImGui::RadioButton("Clinical", useClinicalMode)) useClinicalMode = true;
        if (useClinicalMode) {
          ImGui::TextDisabled("Using Neurosity/clinical neurofeedback ratios");
        } else {
          ImGui::TextDisabled("Using original ad-hoc state mapping");
        }
      }

      // Show clinical neurofeedback scores when in clinical mode
      if (useClinicalMode && have_features) {
        ImGui::Text("NF Calm: %.2f  Focus: %.2f", nfCalm, nfFocus);
        ImGui::Text("NF Engagement: %.2f  Meditation: %.2f", nfEngagement, nfMeditation);
        ImGui::Text("NF Arousal: %.2f", nfArousal);
      }

      // Calibration status / state display
      if (calState != CalState::Done) {
        float progress = static_cast<float>(calFrames) / static_cast<float>(calMinFrames);
        ImGui::TextColored(ImVec4(1.0f, 0.9f, 0.3f, 1.0f), "Learning your signal ranges...");
        ImGui::ProgressBar(std::min(progress, 1.0f), ImVec2(-1, 18));
        ImGui::TextDisabled("Just wear the headset normally (%d/%d)", calFrames, calMinFrames);
      } else {
        const char* origStateNames[] = {"Serene", "Flow", "Active", "Turbulent"};
        ImVec4 origStateColors[] = {
            ImVec4(0.10f, 0.45f, 1.00f, 1.0f),  // Serene: blue
            ImVec4(1.00f, 0.85f, 0.25f, 1.0f),  // Flow: gold
            ImVec4(0.55f, 0.30f, 1.00f, 1.0f),  // Active: purple
            ImVec4(1.00f, 0.20f, 0.35f, 1.0f),  // Turbulent: red
        };
        const char* clinStateNames[] = {"Calm", "Focus", "Engagement", "Meditation", "Arousal"};
        ImVec4 clinStateColors[] = {
            ImVec4(0.30f, 0.60f, 1.00f, 1.0f),  // Calm: light blue
            ImVec4(1.00f, 0.85f, 0.20f, 1.0f),  // Focus: amber
            ImVec4(0.20f, 0.85f, 0.40f, 1.0f),  // Engagement: green
            ImVec4(0.30f, 0.20f, 0.85f, 1.0f),  // Meditation: indigo
            ImVec4(1.00f, 0.35f, 0.20f, 1.0f),  // Arousal: red-orange
        };
        const char** dispNames = useClinicalMode ? clinStateNames : origStateNames;
        ImVec4* dispColors = useClinicalMode ? clinStateColors : origStateColors;
        int dispCount = numStates;

        for (int i = 0; i < dispCount; ++i) {
            char barLabel[64];
            snprintf(barLabel, sizeof(barLabel), "%s %.0f%%", dispNames[i], stateWeights[i] * 100.0f);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, dispColors[i]);
            ImGui::ProgressBar(stateWeights[i], ImVec2(-1, 14), barLabel);
            ImGui::PopStyleColor();
        }

        ImGui::Text("Valence: %.2f %s", alphaAsymmetry,
            alphaAsymmetry > 0.1f ? "(warm/approach)" :
            alphaAsymmetry < -0.1f ? "(cool/withdraw)" : "(neutral)");

        // Artifact rejection stats
        ImGui::TextDisabled("Artifacts: %.1f%% rejected (%d/%d)",
            artifactRejectionRate * 100.0f, artifactFramesRejected, artifactFramesTotal);

        // Adaptive difficulty toggle
        ImGui::Checkbox("Adaptive Difficulty", &adaptiveDifficulty);
        if (adaptiveDifficulty) {
          ImGui::SameLine();
          ImGui::TextDisabled("P%.0f-P%.0f | reward %.0f%%",
              adaptiveLoPct * 100.0f, adaptiveHiPct * 100.0f, rewardRate * 100.0f);
        }

        ImGui::TextDisabled("Calibrated on %d frames", calFrames);
        if (ImGui::Button("Recalibrate")) {
          calState = CalState::Collecting;
          calFrames = 0;
          baselineReady = false;
          calSum = {0,0,0,0,0}; calSq = {0,0,0,0,0};
          pctCalm.reset(); pctFocus.reset(); pctInst.reset(); pctAct.reset();
          pctNfCalm.reset(); pctNfFocus.reset(); pctNfEng.reset(); pctNfMed.reset(); pctNfArousal.reset();
          lastSaveFrames = 0;
        }
      }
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

    // Compute color region centers and radii from brain state weights.
    // 4 regions anchored at compass positions, drifting with slow noise + EEG.
    RegionInfo regions{};
    {
      // Base positions: serene=left, flow=top, active=right, turbulent=bottom
      float baseCx[4] = {-0.5f,  0.0f,  0.5f,  0.0f};
      float baseCy[4] = { 0.0f,  0.5f,  0.0f, -0.5f};
      // Slow drift from noise field so regions wander organically
      float driftScale = 0.3f;
      for (int r = 0; r < 4; ++r) {
        float driftX = (fbm_noise3(baseCx[r] * 2.0f + static_cast<float>(r) * 10.0f,
                                   baseCy[r] * 2.0f, colorTime * 0.15f) - 0.5f) * driftScale;
        float driftY = (fbm_noise3(baseCx[r] * 2.0f,
                                   baseCy[r] * 2.0f + static_cast<float>(r) * 10.0f, colorTime * 0.15f + 50.0f) - 0.5f) * driftScale;
        regions.cx[r] = std::clamp(baseCx[r] + driftX, -0.9f, 0.9f);
        regions.cy[r] = std::clamp(baseCy[r] + driftY, -0.9f, 0.9f);
      }
      // Radius proportional to state weight: dominant state covers more area
      float weights[4] = {wSerene, wFlow, wActive, wTurbulent};
      float baseRadius = 0.6f;
      for (int r = 0; r < 4; ++r) {
        regions.radius[r] = baseRadius * (0.3f + 1.4f * weights[r]); // range ~0.18 to ~1.02
      }
    }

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
      float coherence = std::clamp(simParams.coherence, 0.0f, 1.0f);
      float microAmt = std::clamp(simParams.microAmount, 0.0f, 1.0f);
      update_particles_gpu(mappedPos, d_vel, particleCount, dt, alpha_gain, beta_gain,
                           river_mode, speedScale, dampScale, noiseScale,
                           noiseRandomness, directionality, noiseResponsiveness,
                           noiseTime, coherence, microAmt, userNoiseOctaves, d_respawn,
                           regions);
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
      float coherence = std::clamp(simParams.coherence, 0.0f, 1.0f);
      float microAmt = std::clamp(simParams.microAmount, 0.0f, 1.0f);
      update_particles_cpu(positions, velocities, dt, alpha_gain, beta_gain,
                           river_mode, speedScale, dampScale, noiseScale,
                           noiseRandomness, directionality, noiseResponsiveness,
                           noiseTime, coherence, microAmt, userNoiseOctaves,
                           nullptr, regions);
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
        float alpha = 0.35f + 0.45f * intensity;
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
