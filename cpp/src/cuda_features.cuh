#pragma once

#include <vector>

struct BandPowers {
  float theta;
  float alpha;
  float beta;
  float gamma;
};

#ifdef USE_CUDA
#include <cuda_runtime.h>

// Compute simple per-band power placeholder on GPU.
BandPowers compute_bandpowers_gpu(const std::vector<float> &window,
                                  int channels, int samples,
                                  cudaStream_t stream = nullptr);
#endif

// CPU fallback for testing without CUDA.
BandPowers compute_bandpowers_cpu(const std::vector<float> &window,
                                  int channels, int samples);
