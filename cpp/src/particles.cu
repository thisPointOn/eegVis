#include "particles.cuh"
#include <cmath>
#include <random>

void update_particles_cpu(std::vector<Vec3> &pos, std::vector<Vec3> &vel,
                          float dt, float alpha_gain, float beta_gain,
                          bool river_mode, float speedScale, float dampScale,
                          float noiseResolution, float noiseRandomness, float directionality,
                          float noiseResponsiveness, float noiseTime,
                          unsigned char *respawnFlags) {
  auto value_noise = [](float x, float y, float z) {
    auto frac = [](float v) { return v - floorf(v); };
    auto hash = [&](float xi, float yi, float zi) {
      // Simple integer hash with sine scramble.
      float n = sinf(xi * 17.0f + yi * 59.0f + zi * 113.0f) * 43758.5453f;
      return frac(n);
    };
    float xi = floorf(x);
    float yi = floorf(y);
    float zi = floorf(z);
    float xf = x - xi;
    float yf = y - yi;
    auto fade = [](float t) { return t * t * (3.0f - 2.0f * t); };
    float u = fade(xf);
    float v = fade(yf);
    float n00 = hash(xi, yi, zi);
    float n10 = hash(xi + 1.0f, yi, zi);
    float n01 = hash(xi, yi + 1.0f, zi);
    float n11 = hash(xi + 1.0f, yi + 1.0f, zi);
    float nx0 = n00 * (1.0f - u) + n10 * u;
    float nx1 = n01 * (1.0f - u) + n11 * u;
    return nx0 * (1.0f - v) + nx1 * v;
  };
  auto fbm_noise = [&](float x, float y, float z) {
    float sum = 0.0f;
    float ampOct = 1.0f;
    float freqOct = 1.0f;
    float norm = 0.0f;
    for (int o = 0; o < 4; ++o) {
      sum += ampOct * value_noise(x * freqOct, y * freqOct, z * freqOct);
      norm += ampOct;
      ampOct *= 0.5f;
      freqOct *= 2.0f;
    }
    return sum / norm;
  };
  // river_mode now shares the same flow field but still uses trails.
  const float visc = fmaxf(0.0f, fminf(0.99f, dampScale)); // blend factor; 0.99 still lets some flow through
  const float accel = speedScale;
  const float freq = fmaxf(0.05f, noiseResolution);
  const float randomness = fmaxf(0.0f, noiseRandomness);
  const float biasY = -directionality * 0.005f * speedScale;
  const float turnGain = fmaxf(0.0f, noiseResponsiveness);
  float t_accum = noiseTime;
  for (size_t i = 0; i < pos.size(); ++i) {
    float tPhase = noiseTime * (0.5f + randomness);
    auto sample = [&](float x, float y) { return fbm_noise(x * freq, y * freq, tPhase); };
    const float eps = 0.01f;
    float nx = sample(pos[i].x + eps, pos[i].y) - sample(pos[i].x - eps, pos[i].y);
    float ny = sample(pos[i].x, pos[i].y + eps) - sample(pos[i].x, pos[i].y - eps);
    float curlx = ny;
    float curly = -nx;
    float len = sqrtf(curlx * curlx + curly * curly) + 1e-6f;
    curlx /= len;
    curly /= len;
    float dirScale = turnGain;
    float fx = curlx * dirScale;
    float fy = curly * dirScale;
    float speedStep = accel;
    // Direct position step (Shiffman-style) with blending of previous velocity.
    vel[i].x = vel[i].x * visc + fx * speedStep * (1.0f - visc);
    vel[i].y = vel[i].y * visc + fy * speedStep * (1.0f - visc) + biasY;
    vel[i].z = 0.0f;
    pos[i].x += vel[i].x * dt;
    pos[i].y += vel[i].y * dt;
    pos[i].z = 0.0f;
    // Respawn off-screen particles at random positions.
    if (pos[i].x > 1.05f || pos[i].x < -1.05f || pos[i].y > 1.05f || pos[i].y < -1.05f) {
      float r1 = fmodf(fabsf(sinf((static_cast<float>(i) + t_accum) * 12.9898f) * 43758.5453f), 1.0f);
      float r2 = fmodf(fabsf(sinf((static_cast<float>(i) + 1.0f + t_accum) * 78.233f) * 24634.6345f), 1.0f);
      pos[i].x = r1 * 2.0f - 1.0f;
      pos[i].y = r2 * 2.0f - 1.0f;
      vel[i] = {0.0f, 0.0f, 0.0f};
      if (respawnFlags) respawnFlags[i] = 1;
    } else {
      if (respawnFlags) respawnFlags[i] = 0;
    }
  }
}

#ifdef USE_CUDA
#include <cuda_runtime.h>

__device__ inline float d_frac(float v) { return v - floorf(v); }
__device__ inline float d_hash(float xi, float yi, float ti) {
  return d_frac(sinf(xi * 127.1f + yi * 311.7f + ti * 74.7f) * 43758.5453f);
}
__device__ inline float d_value_noise(float x, float y, float t) {
  float xi = floorf(x);
  float yi = floorf(y);
  float zi = floorf(t);
  float xf = x - xi;
  float yf = y - yi;
  float n00 = d_hash(xi, yi, zi);
  float n10 = d_hash(xi + 1.0f, yi, zi);
  float n01 = d_hash(xi, yi + 1.0f, zi);
  float n11 = d_hash(xi + 1.0f, yi + 1.0f, zi);
  auto fade = [](float t) { return t * t * (3.0f - 2.0f * t); };
  float u = fade(xf);
  float v = fade(yf);
  float nx0 = n00 * (1.0f - u) + n10 * u;
  float nx1 = n01 * (1.0f - u) + n11 * u;
  return nx0 * (1.0f - v) + nx1 * v;
}
__device__ inline float d_fbm_noise(float x, float y, float z) {
  float sum = 0.0f;
  float ampOct = 1.0f;
  float freqOct = 1.0f;
  float norm = 0.0f;
  for (int o = 0; o < 4; ++o) {
    sum += ampOct * d_value_noise(x * freqOct, y * freqOct, z * freqOct);
    norm += ampOct;
    ampOct *= 0.5f;
    freqOct *= 2.0f;
  }
  return sum / norm;
}

__global__ void particle_step(Vec3 *pos, Vec3 *vel, int count, float dt,
                              float visc, float accel, bool river_mode,
                              float freq, float randomness, float biasY,
                              float turnGain, float noiseTime,
                              unsigned char *respawnFlags) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= count) return;
  Vec3 p = pos[i];
  Vec3 v = vel[i];
  float tPhase = noiseTime * (0.5f + randomness);
  const float eps = 0.01f;
  auto sample = [&](float x, float y) { return d_fbm_noise(x * freq, y * freq, tPhase); };
  float nx = sample(p.x + eps, p.y) - sample(p.x - eps, p.y);
  float ny = sample(p.x, p.y + eps) - sample(p.x, p.y - eps);
  float dirx = ny;
  float diry = -nx;
  float len = sqrtf(dirx * dirx + diry * diry) + 1e-6f;
  dirx = (dirx / len) * turnGain;
  diry = (diry / len) * turnGain;
  float flow = accel;
  float viscBlend = fminf(0.99f, fmaxf(0.0f, visc));
  v.x = viscBlend * v.x + flow * dirx * (1.0f - viscBlend);
  v.y = viscBlend * v.y + flow * diry * (1.0f - viscBlend) + biasY;
  v.z = 0.0f;
  p.x += v.x * dt;
  p.y += v.y * dt;
  p.z = 0.0f;
  bool respawn = (p.x > 1.05f || p.x < -1.05f || p.y > 1.05f || p.y < -1.05f);
  if (respawn) {
    float r1 = d_frac(sinf((static_cast<float>(i) + noiseTime) * 12.9898f) * 43758.5453f);
    float r2 = d_frac(sinf((static_cast<float>(i) + 1.0f + noiseTime) * 78.233f) * 24634.6345f);
    p.x = r1 * 2.0f - 1.0f;
    p.y = r2 * 2.0f - 1.0f;
    v.x = 0.0f;
    v.y = 0.0f;
    v.z = 0.0f;
  }
  if (respawnFlags) respawnFlags[i] = respawn ? 1 : 0;
  pos[i] = p;
  vel[i] = v;
}

void update_particles_gpu(Vec3 *d_pos, Vec3 *d_vel, int count, float dt,
                          float alpha_gain, float beta_gain, bool river_mode,
                          float speedScale, float dampScale, float noiseScale,
                          float noiseRandomness, float directionality,
                          float noiseResponsiveness, float noiseTime,
                          unsigned char *respawnFlags,
                          cudaStream_t stream) {
  const float baseVisc = river_mode ? 0.995f : 0.98f;
  const float visc_pre = baseVisc - (river_mode ? 0.15f : 0.3f) * alpha_gain;
  const float visc =
      fminf(0.9999f, fmaxf(0.2f, 1.0f - (1.0f - visc_pre) * fmaxf(0.1f, dampScale)));
  const float accelBase =
      (river_mode ? 0.4f : 0.5f) + beta_gain * (river_mode ? 2.0f : 1.5f);
  const float accel = accelBase * speedScale * speedScale;
  const float freq = fmaxf(0.05f, noiseScale);
  const float randomness = fmaxf(0.0f, noiseRandomness);
  const float turnGain = fmaxf(0.0f, noiseResponsiveness);
  const float biasY = -directionality * 0.005f * speedScale;
  int threads = 256;
  int blocks = (count + threads - 1) / threads;
  particle_step<<<blocks, threads, 0, stream>>>(d_pos, d_vel, count, dt, visc,
                                                accel, river_mode, freq,
                                                randomness, biasY, turnGain,
                                                noiseTime, respawnFlags);
}

__global__ void write_history_kernel(const Vec3 *pos, float4 *hist, HistoryConfig cfg,
                                     const unsigned char *respawnFlags) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= cfg.count) return;
  bool reset = respawnFlags && respawnFlags[i];
  if (reset) {
    for (int k = 0; k < cfg.length; ++k) {
      int idx = i * cfg.length + k;
      hist[idx] = make_float4(pos[i].x, pos[i].y, pos[i].z, 1.0f);
    }
  } else {
    int idx = cfg.head + i * cfg.length;
    hist[idx] = make_float4(pos[i].x, pos[i].y, pos[i].z, 1.0f);
  }
}

void write_history_gpu(const Vec3 *d_pos, float4 *d_hist, const HistoryConfig &cfg,
                       const unsigned char *respawnFlags, cudaStream_t stream) {
  int threads = 256;
  int blocks = (cfg.count + threads - 1) / threads;
  write_history_kernel<<<blocks, threads, 0, stream>>>(d_pos, d_hist, cfg, respawnFlags);
}
#endif
