#pragma once

#include <vector>

struct BandPowers {
  float theta;   // 4-8 Hz
  float alpha;   // 7.5-12.5 Hz (Neurosity calm band)
  float smr;     // 13-15 Hz (sensorimotor rhythm)
  float beta;    // 13-30 Hz
  float gamma;   // 30-44 Hz (Neurosity focus band)
};

// Standard neurofeedback ratios computed from band powers.
// Each is a raw ratio (not normalized to 0-1 yet — calibration does that).
struct NeurofeedbackScores {
  float calm;        // alpha / (theta + eps) — relaxed alertness
  float focus;       // gamma / (beta + eps) — Neurosity-style focus
  float engagement;  // beta / (theta + eps) — sustained attention
  float meditation;  // (theta + alpha) / total — meditative states show both
  float arousal;     // beta / (alpha + eps) — mental activation
};

// Compute scores from band powers using standard clinical ratios.
NeurofeedbackScores compute_neurofeedback_scores(const BandPowers &bp);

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

// Alpha asymmetry: log(right_alpha) - log(left_alpha), clamped to [-1,1].
float compute_alpha_asymmetry(const std::vector<float> &window, int channels, int samples);
