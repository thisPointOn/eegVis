#include "cuda_features.cuh"
#ifdef USE_CUDA
#include <cuda_runtime.h>
#include <cufft.h>
#include <cufftXt.h>
#endif
#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <vector>

namespace {
constexpr float SAMPLE_RATE = 256.0f; // Hz
}

BandPowers compute_bandpowers_cpu(const std::vector<float> &window,
                                  int channels, int samples) {
  if (static_cast<int>(window.size()) < channels * samples) {
    throw std::runtime_error("window too small for bandpower computation");
  }
  const int freqBins = samples / 2 + 1;
  // naive DFT magnitude squared per channel; O(n^2) but only used as fallback.
  BandPowers bp{0, 0, 0, 0};
  for (int ch = 0; ch < channels; ++ch) {
    std::vector<float> mag(freqBins, 0.0f);
    for (int k = 0; k < freqBins; ++k) {
      float re = 0.0f, im = 0.0f;
      for (int n = 0; n < samples; ++n) {
        float angle = -2.0f * static_cast<float>(M_PI) * k * n / samples;
        float x = window[ch * samples + n];
        re += x * std::cos(angle);
        im += x * std::sin(angle);
      }
      mag[k] = re * re + im * im;
    }
    auto sum_band = [&](float f0, float f1) {
      float accum = 0.0f;
      for (int k = 0; k < freqBins; ++k) {
        float f = (SAMPLE_RATE * k) / samples;
        if (f >= f0 && f < f1) accum += mag[k];
      }
      return accum;
    };
    bp.theta += sum_band(4.0f, 8.0f);
    bp.alpha += sum_band(8.0f, 12.0f);
    bp.beta += sum_band(13.0f, 30.0f);
    bp.gamma += sum_band(30.0f, 45.0f);
  }
  float norm = static_cast<float>(channels);
  bp.theta /= norm;
  bp.alpha /= norm;
  bp.beta /= norm;
  bp.gamma /= norm;
  return bp;
}

#ifdef USE_CUDA
__global__ void apply_hann(float *samples, int channels, int samplesPerCh) {
  int idx = blockIdx.x * blockDim.x + threadIdx.x;
  int total = channels * samplesPerCh;
  if (idx >= total) return;
  int n = idx % samplesPerCh;
  float w = 0.5f * (1.0f - cosf(2.0f * M_PI * n / (samplesPerCh - 1)));
  samples[idx] *= w;
}

BandPowers compute_bandpowers_gpu(const std::vector<float> &window,
                                  int channels, int samples,
                                  cudaStream_t stream) {
  const int freqBins = samples / 2 + 1;
  const size_t count = static_cast<size_t>(channels * samples);
  float *d_samples = nullptr;
  cufftComplex *d_freq = nullptr;
  cudaMalloc(&d_samples, count * sizeof(float));
  cudaMalloc(&d_freq, static_cast<size_t>(channels * freqBins) * sizeof(cufftComplex));
  cudaMemcpyAsync(d_samples, window.data(), count * sizeof(float),
                  cudaMemcpyHostToDevice, stream);

  int threads = 256;
  int blocks = (count + threads - 1) / threads;
  apply_hann<<<blocks, threads, 0, stream>>>(d_samples, channels, samples);

  cufftHandle plan;
  size_t workSize = 0;
  if (cufftPlanMany(&plan, 1, &samples,
                    nullptr, 1, samples,
                    nullptr, 1, freqBins,
                    CUFFT_R2C, channels) != CUFFT_SUCCESS) {
    cudaFree(d_samples);
    cudaFree(d_freq);
    throw std::runtime_error("cufftPlanMany failed");
  }
  cufftSetStream(plan, stream);
  if (cufftExecR2C(plan, d_samples, d_freq) != CUFFT_SUCCESS) {
    cufftDestroy(plan);
    cudaFree(d_samples);
    cudaFree(d_freq);
    throw std::runtime_error("cufftExecR2C failed");
  }

  std::vector<cufftComplex> h_freq(static_cast<size_t>(channels * freqBins));
  cudaMemcpyAsync(h_freq.data(), d_freq,
                  static_cast<size_t>(channels * freqBins) * sizeof(cufftComplex),
                  cudaMemcpyDeviceToHost, stream);
  cudaStreamSynchronize(stream);

  cufftDestroy(plan);
  cudaFree(d_samples);
  cudaFree(d_freq);

  BandPowers bp{0, 0, 0, 0};
  for (int ch = 0; ch < channels; ++ch) {
    auto sum_band = [&](float f0, float f1) {
      float accum = 0.0f;
      for (int k = 0; k < freqBins; ++k) {
        float f = (SAMPLE_RATE * k) / samples;
        if (f >= f0 && f < f1) {
          auto c = h_freq[ch * freqBins + k];
          accum += c.x * c.x + c.y * c.y;
        }
      }
      return accum;
    };
    bp.theta += sum_band(4.0f, 8.0f);
    bp.alpha += sum_band(8.0f, 12.0f);
    bp.beta += sum_band(13.0f, 30.0f);
    bp.gamma += sum_band(30.0f, 45.0f);
  }
  float norm = static_cast<float>(channels);
  bp.theta /= norm;
  bp.alpha /= norm;
  bp.beta /= norm;
  bp.gamma /= norm;
  return bp;
}
#endif
