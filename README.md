# eegVis — Real-Time EEG-Driven Particle Visualization

A real-time neurofeedback visualization system that streams raw EEG data from a [Neurosity Crown](https://neurosity.co) brain-computer interface and renders hundreds of thousands of GPU-accelerated particles whose behavior is driven by your brain activity.

## How It Works

The system is split into two processes:

1. **Node.js ingest** (`ingest.js`) — Authenticates with the Neurosity Crown over Wi-Fi, subscribes to raw 256 Hz brainwave data (8 channels, 16-sample epochs at ~62.5 ms), and forwards each epoch as JSON over UDP to localhost.

2. **C++/CUDA/OpenGL visualizer** (`cpp/`) — Receives UDP packets on a background thread, parses them into a lock-free ring buffer, extracts spectral band powers via FFT (GPU-accelerated with cuFFT or CPU fallback), and drives a curl-noise particle simulation rendered with OpenGL 4.3.

### Brain States → Visuals

EEG frequency bands are extracted in real-time:

| Band | Range | Role |
|------|-------|------|
| Theta | 4–8 Hz | Drowsiness, meditation |
| Alpha | 7.5–12.5 Hz | Relaxed alertness (Neurosity calm) |
| SMR | 13–15 Hz | Sensorimotor rhythm |
| Beta | 13–30 Hz | Active thinking, focus |
| Gamma | 30–44 Hz | High-level cognition (Neurosity focus) |

These are combined into neurofeedback ratios (calm, focus, engagement, meditation, arousal) that control particle simulation parameters:

- **Serene** (high alpha, low activation) — smooth, coherent flow with cool blue tones
- **Flow** (high beta + focus, stable) — warm gold organized streams
- **Active** (high arousal) — electric purple with increased turbulence
- **Turbulent** (instability, high activation) — hot red, chaotic motion

Four color regions are spatially mapped across the viewport, with particles inheriting their region's color. An alpha asymmetry metric (left vs right hemisphere) adds warm/cool color shifting.

### Calibration

The system uses **passive calibration** — it continuously accumulates band power statistics during normal use. After ~60 feature frames (~4 seconds), a baseline is established using percentile-based normalization (P5/P95 bounds). These bounds are then frozen so that subsequent brain state changes produce instant, responsive visual shifts.

Calibration profiles are saved as JSON to `~/.eegvis/profiles/` and automatically loaded on startup, so the system remembers your baseline across sessions.

### Artifact Rejection

Raw EEG is sensitive to blinks, jaw clenches, and head motion. The system learns typical voltage ranges via exponential moving average and rejects frames where peak-to-peak amplitude or per-sample gradient exceeds 5x the typical value. A soft artifact gate further dampens feature gains during variance spikes.

## Architecture

```
┌─────────────────┐    UDP/JSON     ┌──────────────────────────────────┐
│  Node.js        │  ──────────►    │  C++ Visualizer                  │
│  ingest.js      │   port 9001     │                                  │
│                 │                 │  ┌─────────────┐                 │
│  Neurosity SDK  │                 │  │ UDP Receiver │ (background     │
│  Crown @ 256Hz  │                 │  │ + JSON parse │  thread)        │
└─────────────────┘                 │  └──────┬──────┘                 │
                                    │         │                        │
                                    │  ┌──────▼──────┐                 │
                                    │  │ Ring Buffer  │ lock-free       │
                                    │  │ 8ch × 2048   │ SPSC            │
                                    │  └──────┬──────┘                 │
                                    │         │                        │
                                    │  ┌──────▼──────┐                 │
                                    │  │ FFT Features │ cuFFT (GPU)     │
                                    │  │ Band Powers  │ or CPU DFT      │
                                    │  │ + NF Scores  │                 │
                                    │  └──────┬──────┘                 │
                                    │         │                        │
                                    │  ┌──────▼──────┐                 │
                                    │  │ Particle Sim │ CUDA kernel     │
                                    │  │ Curl noise   │ 600K particles  │
                                    │  │ flow field   │ or CPU fallback │
                                    │  └──────┬──────┘                 │
                                    │         │                        │
                                    │  ┌──────▼──────┐                 │
                                    │  │ OpenGL 4.3   │ CUDA/GL interop │
                                    │  │ Points+Trails│ ImGui controls  │
                                    │  │ GLSL shading │                 │
                                    │  └──────────────┘                 │
                                    └──────────────────────────────────┘
```

## Prerequisites

### Node.js Ingest
- Node.js 18+
- A [Neurosity Crown](https://neurosity.co) device on your local network
- Neurosity account credentials

### C++ Visualizer
- CMake 3.20+
- C++17 compiler (GCC 9+, Clang 10+, or MSVC 2019+)
- **CUDA Toolkit** (11.0+) with cuFFT — for GPU-accelerated FFT and particle simulation
- **OpenGL 4.3+** — for rendering
- **GLEW** — OpenGL extension loading
- **GLFW** — windowing (fetched automatically by CMake)
- **nlohmann/json** — JSON parsing (fetched automatically by CMake)
- **ImGui 1.90.8** — UI overlay (vendored in `cpp/third_party/`)

On Ubuntu/Debian:
```bash
sudo apt install cmake build-essential libglew-dev libglfw3-dev
# CUDA Toolkit: install from https://developer.nvidia.com/cuda-downloads
```

## Setup

### 1. Node.js Ingest

```bash
npm install
```

Set your Neurosity credentials via environment variables:
```bash
export NEUROSITY_DEVICE_ID="your-device-id"
export NEUROSITY_EMAIL="your-email"
export NEUROSITY_PASSWORD="your-password"
```

Optional:
- `EEG_UDP_PORT` (default: `9001`)
- `EEG_UDP_HOST` (default: `127.0.0.1`)

### 2. C++ Visualizer

```bash
cd cpp
cmake -S . -B build
cmake --build build
```

CMake options:
- `-DENABLE_CUDA=OFF` — Disable CUDA (uses CPU fallback for FFT and particles)
- `-DENABLE_OPENGL=OFF` — Disable OpenGL (headless mode for testing)

## Running

Start both processes (order doesn't matter — the visualizer waits for UDP data):

```bash
# Terminal 1: Start EEG streaming
npm run ingest

# Terminal 2: Start visualizer
./cpp/build/crown_viz
```

The visualizer window opens at 1280x720 with an ImGui control panel. It will display "Waiting for enough samples..." until it receives ~1 second of EEG data, then particles begin responding to your brain activity.

Set `EEG_FORCE_CPU=1` to force the CPU particle/FFT path (useful for debugging or systems without NVIDIA GPUs):
```bash
EEG_FORCE_CPU=1 ./cpp/build/crown_viz
```

## UI Controls

The ImGui panel provides real-time control over the visualization:

### View Modes
- **Particles** — Full particle visualization
- **Scopes** — Raw EEG waveform display (8 channels, color-coded)
- **Split** — Both side by side

### Particle Parameters
| Parameter | Description |
|-----------|-------------|
| Speed | Base particle velocity |
| Speed Jitter | Random variation in speed per-frame |
| Damping | Velocity blending (0 = instant response, 0.99 = very smooth) |
| Noise Resolution | Curl noise frequency (low = large swirls, high = fine detail) |
| Noise Randomness | Temporal variation in the noise field |
| Noise Responsiveness | How strongly particles follow the flow field |
| Noise Fade | Rate of 3D noise field evolution (z-axis movement) |
| Directionality | Downward bias (gravity-like effect) |
| Coherence | 0 = chaotic, 1 = organized parallel streams |
| Particle Count | 1K to 1M particles (reallocates GPU buffers) |
| Trail Segments | History length for motion trails (3–32) |

### EEG Controls
- **EEG Controls Enabled** — Toggle brain-driven parameter modulation
- **Clinical Mode** — Switch between original 4-state and clinical 5-state neurofeedback ratios
- **State Preview** — Force a specific brain state for visual tuning
- **Adaptive Difficulty** — Auto-adjust normalization percentiles based on reward rate

### Calibration
- **Recalibrate** — Reset baseline and collect new statistics
- **Profile management** — Save/load/switch calibration profiles

## Project Structure

```
eegVisGPT/
├── ingest.js              # Node.js EEG → UDP bridge
├── package.json           # Node dependencies (@neurosity/sdk, regl, rxjs)
├── vite.config.ts         # Vite dev server config
├── tsconfig.json          # TypeScript config
├── gptSpec.txt            # Original implementation spec/blueprint
├── .gitignore
│
└── cpp/                   # C++ visualizer
    ├── CMakeLists.txt     # Build config (CUDA, OpenGL, FetchContent deps)
    ├── src/
    │   ├── main.cpp           # Application entry, ImGui UI, render loop
    │   ├── udp_receiver.cpp   # UDP socket listener + JSON epoch parser
    │   ├── udp_receiver.h
    │   ├── ring_buffer.h      # Lock-free SPSC ring buffer (8ch × 2048)
    │   ├── cuda_features.cu   # Band power extraction (cuFFT GPU + CPU DFT)
    │   ├── cuda_features.cuh  # BandPowers/NeurofeedbackScores structs
    │   ├── particles.cu       # CUDA particle simulation kernel
    │   ├── particles.cuh      # Vec3, RegionInfo, HistoryConfig
    │   ├── gl_app.cpp         # OpenGL rendering (points, trails, shaders)
    │   └── gl_app.h
    │
    └── third_party/
        └── imgui-1.90.8/  # Vendored ImGui with GLFW+OpenGL3 backends
```

## Key Implementation Details

### Curl Noise Flow Field
Particles move through a 3D curl noise field computed via analytical derivatives of fBm (fractional Brownian motion) noise. The curl operation guarantees divergence-free flow, producing natural-looking streams without accumulation artifacts. EEG features modulate noise frequency, octave count, coherence, and micro-turbulence.

### CUDA/OpenGL Interop
The particle VBO and trail history SSBO are registered with CUDA for zero-copy GPU access. Each frame: map → run CUDA kernel → unmap → draw. This avoids CPU↔GPU transfers for 600K+ particles at 60+ FPS.

### Neurofeedback Scoring
Two modes are available:
- **Original (4-state):** Relaxation, engagement, arousal, and distress derived from alpha/beta/theta ratios
- **Clinical (5-state):** Standard neurofeedback ratios — calm (alpha/theta), focus (gamma/beta), engagement (beta/theta), meditation ((theta+alpha)/total), arousal (beta/alpha)

### Percentile Normalization
Rather than fixed thresholds, each neurofeedback score is normalized against a rolling percentile buffer (~3 minutes of data). After calibration, P5/P95 bounds are frozen so that the system responds instantly to deviations from your personal baseline.

## Neurosity Crown Specifics

- **Sampling rate:** 256 Hz
- **Channels (8):** CP3, C3, F5, PO3, PO4, F6, C4, CP4
- **Epoch size:** 16 samples (~62.5 ms per epoch)
- **Raw data:** `brainwaves("raw")` stream via the Neurosity SDK

## License

MIT
