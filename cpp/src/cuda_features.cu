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

float compute_alpha_asymmetry(const std::vector<float> &window,
                               int channels, int samples) {
  if (channels < 8 || static_cast<int>(window.size()) < channels * samples)
    return 0.0f;

  const int freqBins = samples / 2 + 1;
  const int leftCh[] = {0, 1, 2, 3};
  const int rightCh[] = {4, 5, 6, 7};

  auto alpha_power = [&](int ch) {
    float accum = 0.0f;
    for (int k = 0; k < freqBins; ++k) {
      float re = 0.0f, im = 0.0f;
      for (int n = 0; n < samples; ++n) {
        float angle = -2.0f * static_cast<float>(M_PI) * k * n / samples;
        float x = window[ch * samples + n];
        re += x * std::cos(angle);
        im += x * std::sin(angle);
      }
      float f = (SAMPLE_RATE * k) / samples;
      if (f >= 8.0f && f < 12.0f)
        accum += re * re + im * im;
    }
    return accum;
  };

  float leftAlpha = 0.0f, rightAlpha = 0.0f;
  for (int i = 0; i < 4; ++i) {
    leftAlpha += alpha_power(leftCh[i]);
    rightAlpha += alpha_power(rightCh[i]);
  }
  leftAlpha /= 4.0f;
  rightAlpha /= 4.0f;

  constexpr float eps = 1e-10f;
  float asymmetry = std::log(rightAlpha + eps) - std::log(leftAlpha + eps);
  return std::max(-1.0f, std::min(1.0f, asymmetry));
}

BandPowers compute_bandpowers_cpu(const std::vector<float> &window,
                                  int channels, int samples) {
  if (static_cast<int>(window.size()) < channels * samples) {
    throw std::runtime_error("window too small for bandpower computation");
  }
  const int freqBins = samples / 2 + 1;
  // naive DFT magnitude squared per channel; O(n^2) but only used as fallback.
  BandPowers bp{0, 0, 0, 0, 0};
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
    bp.alpha += sum_band(7.5f, 12.5f);   // Neurosity calm band
    bp.smr   += sum_band(13.0f, 15.0f);  // sensorimotor rhythm
    bp.beta  += sum_band(13.0f, 30.0f);
    bp.gamma += sum_band(30.0f, 44.0f);  // Neurosity focus band
  }
  float norm = static_cast<float>(channels);
  bp.theta /= norm;
  bp.alpha /= norm;
  bp.smr   /= norm;
  bp.beta  /= norm;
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

  BandPowers bp{0, 0, 0, 0, 0};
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
    bp.alpha += sum_band(7.5f, 12.5f);   // Neurosity calm band
    bp.smr   += sum_band(13.0f, 15.0f);  // sensorimotor rhythm
    bp.beta  += sum_band(13.0f, 30.0f);
    bp.gamma += sum_band(30.0f, 44.0f);  // Neurosity focus band
  }
  float norm = static_cast<float>(channels);
  bp.theta /= norm;
  bp.alpha /= norm;
  bp.smr   /= norm;
  bp.beta  /= norm;
  bp.gamma /= norm;
  return bp;
}
#endif

NeurofeedbackScores compute_neurofeedback_scores(const BandPowers &bp) {
  constexpr float eps = 1e-6f;
  float total = bp.theta + bp.alpha + bp.smr + bp.beta + bp.gamma + eps;
  NeurofeedbackScores s;
  s.calm       = bp.alpha / (bp.theta + eps);            // relaxed alertness
  s.focus      = bp.gamma / (bp.beta + eps);              // Neurosity-style focus
  s.engagement = bp.beta  / (bp.theta + eps);             // sustained attention
  s.meditation = (bp.theta + bp.alpha) / (total);         // theta+alpha dominance (meditative states show both)
  s.arousal    = bp.beta  / (bp.alpha + eps);             // mental activation
  return s;
}
