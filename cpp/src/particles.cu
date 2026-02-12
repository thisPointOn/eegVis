#include "particles.cuh"
#include <cmath>
#include <random>

void update_particles_cpu(std::vector<Vec3> &pos, std::vector<Vec3> &vel,
                          float dt, float alpha_gain, float beta_gain,
                          bool river_mode, float speedScale, float dampScale,
                          float noiseResolution, float noiseRandomness, float directionality,
                          float noiseResponsiveness, float noiseTime,
                          float coherence, float microAmount,
                          int noiseOctaves,
                          unsigned char *respawnFlags,
                          RegionInfo regions) {
  auto value_noise = [](float x, float y, float z) {
    auto frac = [](float v) { return v - floorf(v); };
    auto hash = [&](float xi, float yi, float zi) {
      float n = sinf(xi * 17.0f + yi * 59.0f + zi * 113.0f) * 43758.5453f;
      return frac(n);
    };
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
    float n000 = hash(xi, yi, zi);
    float n100 = hash(xi + 1.0f, yi, zi);
    float n010 = hash(xi, yi + 1.0f, zi);
    float n110 = hash(xi + 1.0f, yi + 1.0f, zi);
    float nx00 = n000 * (1.0f - u) + n100 * u;
    float nx10 = n010 * (1.0f - u) + n110 * u;
    float slice0 = nx00 * (1.0f - v) + nx10 * v;
    float n001 = hash(xi, yi, zi + 1.0f);
    float n101 = hash(xi + 1.0f, yi, zi + 1.0f);
    float n011 = hash(xi, yi + 1.0f, zi + 1.0f);
    float n111 = hash(xi + 1.0f, yi + 1.0f, zi + 1.0f);
    float nx01 = n001 * (1.0f - u) + n101 * u;
    float nx11 = n011 * (1.0f - u) + n111 * u;
    float slice1 = nx01 * (1.0f - v) + nx11 * v;
    return slice0 * (1.0f - w) + slice1 * w;
  };
  auto fbm_noise = [&](float x, float y, float z) {
    float sum = 0.0f;
    float ampOct = 1.0f;
    float freqOct = 1.0f;
    float norm = 0.0f;
    for (int o = 0; o < noiseOctaves; ++o) {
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
  auto flow_dir_curl = [&](float x, float y, float t, float f) {
    const float eps = 0.01f;
    auto sample = [&](float sx, float sy) {
      return fbm_noise(sx * f, sy * f, t);
    };
    float nx = sample(x + eps, y) - sample(x - eps, y);
    float ny = sample(x, y + eps) - sample(x, y - eps);
    float cx = ny;
    float cy = -nx;
    float len = sqrtf(cx * cx + cy * cy) + 1e-6f;
    return std::pair<float, float>(cx / len, cy / len);
  };
  float t_accum = noiseTime;
  for (size_t i = 0; i < pos.size(); ++i) {
    float tPhase = noiseTime * (0.5f + randomness);
    auto raw = flow_dir_curl(pos[i].x, pos[i].y, tPhase, freq);
    // Smoothed version via neighborhood average.
    const float blur = 0.04f;
    auto n1 = flow_dir_curl(pos[i].x + blur, pos[i].y, tPhase, freq);
    auto n2 = flow_dir_curl(pos[i].x - blur, pos[i].y, tPhase, freq);
    auto n3 = flow_dir_curl(pos[i].x, pos[i].y + blur, tPhase, freq);
    auto n4 = flow_dir_curl(pos[i].x, pos[i].y - blur, tPhase, freq);
    float sx = raw.first + n1.first + n2.first + n3.first + n4.first;
    float sy = raw.second + n1.second + n2.second + n3.second + n4.second;
    float slen = sqrtf(sx * sx + sy * sy) + 1e-6f;
    sx /= slen; sy /= slen;
    float coh = fminf(1.0f, fmaxf(0.0f, coherence));
    float dirx = raw.first * (1.0f - coh) + sx * coh;
    float diry = raw.second * (1.0f - coh) + sy * coh;
    // Microstructure perturbation (higher-frequency curl noise).
    float microFreq = freq * 4.0f;
    auto micro = flow_dir_curl(pos[i].x, pos[i].y, noiseTime * 3.0f, microFreq);
    float microAmt = fminf(1.0f, fmaxf(0.0f, microAmount));
    dirx += microAmt * micro.first;
    diry += microAmt * micro.second;
    float dlen = sqrtf(dirx * dirx + diry * diry) + 1e-6f;
    dirx = (dirx / dlen) * turnGain;
    diry = (diry / dlen) * turnGain;
    float fx = dirx;
    float fy = diry;
    float speedStep = accel;
    // Direct position step (Shiffman-style) with blending of previous velocity.
    vel[i].x = vel[i].x * visc + fx * speedStep * (1.0f - visc);
    vel[i].y = vel[i].y * visc + fy * speedStep * (1.0f - visc) + biasY;
    vel[i].z = 0.0f;
    pos[i].x += vel[i].x * dt;
    pos[i].y += vel[i].y * dt;
    // pos[i].z carries color seed — don't clear it during normal movement
    // Respawn off-screen particles at random positions.
    if (pos[i].x > 1.05f || pos[i].x < -1.05f || pos[i].y > 1.05f || pos[i].y < -1.05f) {
      float r1 = fmodf(fabsf(sinf((static_cast<float>(i) + t_accum) * 12.9898f) * 43758.5453f), 1.0f);
      float r2 = fmodf(fabsf(sinf((static_cast<float>(i) + 1.0f + t_accum) * 78.233f) * 24634.6345f), 1.0f);
      pos[i].x = r1 * 2.0f - 1.0f;
      pos[i].y = r2 * 2.0f - 1.0f;
      // Assign to nearest/strongest color region
      float bestScore = -1e10f;
      int bestRegion = 0;
      for (int r = 0; r < 4; ++r) {
        float dx = pos[i].x - regions.cx[r];
        float dy = pos[i].y - regions.cy[r];
        float d = sqrtf(dx * dx + dy * dy);
        float score = regions.radius[r] - d;  // positive = inside region
        if (score > bestScore) { bestScore = score; bestRegion = r; }
      }
      pos[i].z = static_cast<float>(bestRegion) * 0.25f;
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
  float zf = t - zi;
  auto fade = [](float t) { return t * t * (3.0f - 2.0f * t); };
  float u = fade(xf);
  float v = fade(yf);
  float w = fade(zf);
  // Bilinear interpolation at z = zi
  float n000 = d_hash(xi, yi, zi);
  float n100 = d_hash(xi + 1.0f, yi, zi);
  float n010 = d_hash(xi, yi + 1.0f, zi);
  float n110 = d_hash(xi + 1.0f, yi + 1.0f, zi);
  float nx00 = n000 * (1.0f - u) + n100 * u;
  float nx10 = n010 * (1.0f - u) + n110 * u;
  float slice0 = nx00 * (1.0f - v) + nx10 * v;
  // Bilinear interpolation at z = zi + 1
  float n001 = d_hash(xi, yi, zi + 1.0f);
  float n101 = d_hash(xi + 1.0f, yi, zi + 1.0f);
  float n011 = d_hash(xi, yi + 1.0f, zi + 1.0f);
  float n111 = d_hash(xi + 1.0f, yi + 1.0f, zi + 1.0f);
  float nx01 = n001 * (1.0f - u) + n101 * u;
  float nx11 = n011 * (1.0f - u) + n111 * u;
  float slice1 = nx01 * (1.0f - v) + nx11 * v;
  // Trilinear: lerp between the two z-slices
  return slice0 * (1.0f - w) + slice1 * w;
}
__device__ inline float d_fbm_noise(float x, float y, float z, int octaves = 4) {
  float sum = 0.0f;
  float ampOct = 1.0f;
  float freqOct = 1.0f;
  float norm = 0.0f;
  for (int o = 0; o < octaves; ++o) {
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
                              float coherence, float microAmount,
                              int noiseOctaves,
                              unsigned char *respawnFlags,
                              RegionInfo regions) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= count) return;
  Vec3 p = pos[i];
  Vec3 v = vel[i];
  float tPhase = noiseTime * (0.5f + randomness);
  const float eps = 0.01f;
  auto flow_dir = [&](float x, float y, float f) {
    float nx = d_fbm_noise(x + eps, y, tPhase, noiseOctaves) - d_fbm_noise(x - eps, y, tPhase, noiseOctaves);
    float ny = d_fbm_noise(x, y + eps, tPhase, noiseOctaves) - d_fbm_noise(x, y - eps, tPhase, noiseOctaves);
    float cx = ny;
    float cy = -nx;
    float len = sqrtf(cx * cx + cy * cy) + 1e-6f;
    return make_float2(cx / len, cy / len);
  };
  auto raw = flow_dir(p.x * freq, p.y * freq, freq);
  const float blur = 0.04f;
  auto n1 = flow_dir((p.x + blur) * freq, p.y * freq, freq);
  auto n2 = flow_dir((p.x - blur) * freq, p.y * freq, freq);
  auto n3 = flow_dir(p.x * freq, (p.y + blur) * freq, freq);
  auto n4 = flow_dir(p.x * freq, (p.y - blur) * freq, freq);
  float sx = raw.x + n1.x + n2.x + n3.x + n4.x;
  float sy = raw.y + n1.y + n2.y + n3.y + n4.y;
  float slen = sqrtf(sx * sx + sy * sy) + 1e-6f;
  sx /= slen; sy /= slen;
  float coh = fminf(1.0f, fmaxf(0.0f, coherence));
  float dirx = raw.x * (1.0f - coh) + sx * coh;
  float diry = raw.y * (1.0f - coh) + sy * coh;
  // Microstructure (higher-frequency curl noise).
  float microFreq = freq * 4.0f;
  float mx = d_fbm_noise(p.x * microFreq + eps, p.y * microFreq, noiseTime * 3.0f, noiseOctaves) -
             d_fbm_noise(p.x * microFreq - eps, p.y * microFreq, noiseTime * 3.0f, noiseOctaves);
  float my = d_fbm_noise(p.x * microFreq, p.y * microFreq + eps, noiseTime * 3.0f, noiseOctaves) -
             d_fbm_noise(p.x * microFreq, p.y * microFreq - eps, noiseTime * 3.0f, noiseOctaves);
  float mcx = my;
  float mcy = -mx;
  float mlen = sqrtf(mcx * mcx + mcy * mcy) + 1e-6f;
  mcx /= mlen; mcy /= mlen;
  float mAmt = fminf(1.0f, fmaxf(0.0f, microAmount));
  dirx += mAmt * mcx;
  diry += mAmt * mcy;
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
  // p.z carries color seed — don't clear it during normal movement
  bool respawn = (p.x > 1.05f || p.x < -1.05f || p.y > 1.05f || p.y < -1.05f);
  if (respawn) {
    float r1 = d_frac(sinf((static_cast<float>(i) + noiseTime) * 12.9898f) * 43758.5453f);
    float r2 = d_frac(sinf((static_cast<float>(i) + 1.0f + noiseTime) * 78.233f) * 24634.6345f);
    p.x = r1 * 2.0f - 1.0f;
    p.y = r2 * 2.0f - 1.0f;
    // Assign to nearest/strongest color region
    float bestScore = -1e10f;
    int bestRegion = 0;
    for (int r = 0; r < 4; ++r) {
      float dx = p.x - regions.cx[r];
      float dy = p.y - regions.cy[r];
      float d = sqrtf(dx * dx + dy * dy);
      float score = regions.radius[r] - d;
      if (score > bestScore) { bestScore = score; bestRegion = r; }
    }
    p.z = static_cast<float>(bestRegion) * 0.25f;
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
                          float coherence, float microAmount,
                          int noiseOctaves,
                          unsigned char *respawnFlags,
                          RegionInfo regions,
                          cudaStream_t stream) {
  const float visc = fminf(0.99f, fmaxf(0.0f, dampScale));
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
                                                noiseTime, coherence, microAmount,
                                                noiseOctaves,
                                                respawnFlags, regions);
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
