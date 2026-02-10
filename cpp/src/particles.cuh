#pragma once

#include <vector>

#ifdef USE_CUDA
#include <cuda_runtime.h>
using Vec3 = float3;
#else
struct Vec3 {
  float x;
  float y;
  float z;
};
#endif

struct HistoryConfig {
  int length;
  int head;
  int count;
};

#ifdef USE_CUDA
void update_particles_gpu(Vec3 *d_pos, Vec3 *d_vel, int count, float dt,
                          float alpha_gain, float beta_gain, bool river_mode,
                          float speedScale, float dampScale, float noiseScale,
                          float noiseRandomness, float directionality,
                          float noiseResponsiveness, float noiseTime,
                          float coherence, float microAmount,
                          int noiseOctaves = 4,
                          unsigned char *respawnFlags = nullptr,
                          cudaStream_t stream = nullptr);
void write_history_gpu(const Vec3 *d_pos, float4 *d_hist, const HistoryConfig &cfg,
                       const unsigned char *respawnFlags, cudaStream_t stream = nullptr);
#endif

void update_particles_cpu(std::vector<Vec3> &pos, std::vector<Vec3> &vel,
                          float dt, float alpha_gain, float beta_gain,
                          bool river_mode, float speedScale = 1.0f,
                          float dampScale = 1.0f, float noiseResolution = 1.0f,
                          float noiseRandomness = 1.0f,
                          float directionality = 0.0f, float noiseResponsiveness = 1.0f,
                          float noiseTime = 0.0f, float coherence = 0.0f, float microAmount = 0.0f,
                          int noiseOctaves = 4,
                          unsigned char *respawnFlags = nullptr);
