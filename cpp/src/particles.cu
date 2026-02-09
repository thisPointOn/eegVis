#include "particles.cuh"
#include <cmath>
#include <random>

void update_particles_cpu(std::vector<Vec3> &pos, std::vector<Vec3> &vel,
                          float dt, float alpha_gain, float beta_gain,
                          bool river_mode, float speedScale, float dampScale,
                          float noiseResolution, float noiseAmp,
                          float noiseRandomness, float directionality,
                          float noiseResponsiveness, float noiseTime) {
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
  auto flow_dir = [&](float x, float y, float t) {
    float n = perlin_noise(x, y, t);
    float angle = (n - 0.5f) * 6.283185f; // center around 0 to avoid bias
    return std::pair<float, float>(cosf(angle), sinf(angle));
  };
  // river_mode now shares the same flow field but still uses trails.
  const float visc = fmaxf(0.0f, fminf(0.99f, dampScale)); // blend factor; 0.99 still lets some flow through
  const float accel = speedScale;
  const float freq = fmaxf(0.05f, noiseResolution);
  const float amp = fmaxf(0.0f, noiseAmp);
  const float randomness = fmaxf(0.0f, noiseRandomness);
  const float biasY = -directionality * 0.005f * speedScale;
  const float turnGain = fmaxf(0.0f, noiseResponsiveness);
  float t_accum = noiseTime;
  for (size_t i = 0; i < pos.size(); ++i) {
    float tPhase = noiseTime * (0.5f + randomness);
    float noiseVal = amp > 1e-5f ? perlin_noise(pos[i].x * freq, pos[i].y * freq, tPhase) : 0.5f;
    float dirScale = turnGain * (amp > 1e-5f ? 1.0f : 0.0f) + 1e-4f;
    auto dir = flow_dir(pos[i].x * freq, pos[i].y * freq, tPhase);
    float fx = dir.first * dirScale;
    float fy = dir.second * dirScale;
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
  float xf = x - xi;
  float yf = y - yi;
  float n00 = d_hash(xi, yi, t);
  float n10 = d_hash(xi + 1.0f, yi, t);
  float n01 = d_hash(xi, yi + 1.0f, t);
  float n11 = d_hash(xi + 1.0f, yi + 1.0f, t);
  float u = xf * xf * (3.0f - 2.0f * xf);
  float v = yf * yf * (3.0f - 2.0f * yf);
  float nx0 = n00 * (1.0f - u) + n10 * u;
  float nx1 = n01 * (1.0f - u) + n11 * u;
  return nx0 * (1.0f - v) + nx1 * v;
}
__device__ inline float d_perlin_noise(float x, float y, float t) {
  return d_value_noise(x, y, t);
}

__global__ void particle_step(Vec3 *pos, Vec3 *vel, int count, float dt,
                              float visc, float accel, bool river_mode,
                              float freq, float amp, float randomness, float biasY,
                              float turnGain, float noiseTime) {
  int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= count) return;
  Vec3 p = pos[i];
  Vec3 v = vel[i];
  float tPhase = noiseTime * (0.5f + randomness);
  float noiseVal = amp > 1e-5f ? d_perlin_noise(p.x * freq, p.y * freq, tPhase) : 0.5f;
  float dirScale = turnGain * (amp > 1e-5f ? 1.0f : 0.0f) + 1e-4f;
  float angle = (noiseVal - 0.5f) * 6.283185f; // center around 0 to avoid bias
  float dirx = cosf(angle) * dirScale;
  float diry = sinf(angle) * dirScale;
  float flow = accel;
  float viscBlend = fminf(0.99f, fmaxf(0.0f, visc));
  v.x = viscBlend * v.x + flow * dirx * (1.0f - viscBlend);
  v.y = viscBlend * v.y + flow * diry * (1.0f - viscBlend) + biasY;
  v.z = 0.0f;
  p.x += v.x * dt;
  p.y += v.y * dt;
  p.z = 0.0f;
  if (p.x > 1 || p.x < -1) v.x *= -1;
  if (p.y > 1 || p.y < -1) v.y *= -1;
  pos[i] = p;
  vel[i] = v;
}

void update_particles_gpu(Vec3 *d_pos, Vec3 *d_vel, int count, float dt,
                          float alpha_gain, float beta_gain, bool river_mode,
                          float speedScale, float dampScale, float noiseScale,
                          float noiseAmp, float noiseRandomness, float directionality,
                          float noiseResponsiveness, float noiseTime,
                          cudaStream_t stream) {
  const float baseVisc = river_mode ? 0.995f : 0.98f;
  const float visc_pre = baseVisc - (river_mode ? 0.15f : 0.3f) * alpha_gain;
  const float visc =
      fminf(0.9999f, fmaxf(0.2f, 1.0f - (1.0f - visc_pre) * fmaxf(0.1f, dampScale)));
  const float accelBase =
      (river_mode ? 0.4f : 0.5f) + beta_gain * (river_mode ? 2.0f : 1.5f);
  const float accel = accelBase * speedScale * speedScale;
  const float freq = fmaxf(0.05f, noiseScale);
  const float amp = fmaxf(0.1f, noiseAmp);
  const float randomness = fmaxf(0.0f, noiseRandomness);
  const float turnGain = fmaxf(0.0f, noiseResponsiveness);
  const float biasY = -directionality * 0.005f * speedScale;
  int threads = 256;
  int blocks = (count + threads - 1) / threads;
  particle_step<<<blocks, threads, 0, stream>>>(d_pos, d_vel, count, dt, visc,
                                                accel, river_mode, freq, amp,
                                                randomness, biasY, turnGain,
                                                noiseTime);
}
#endif
