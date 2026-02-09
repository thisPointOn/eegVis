# Decision

# DECISION SUMMARY

## SUMMARY: Key Positions and Arguments

The analysis provided a comprehensive examination of the EEG-driven visualization challenge, focusing on four critical dimensions:

**1. Latency & Integration Constraints**
- The Neurosity Crown's official SDK (`@neurosity/sdk`) is JavaScript/TypeScript-based, making web technologies the path of least resistance
- Any non-JS solution (Unity, Processing, openFrameworks) requires a bridge layer (WebSocket/OSC), adding complexity and latency risk
- Consumer EEG signals are inherently noisy; processed metrics are more stable than raw signals

**2. Rendering Performance**
- Perlin-flow particle systems become CPU-bound if particle updates happen in JavaScript
- GPU-driven simulation (shader-based) is essential for smooth, high-particle-count visuals
- WebGL2 is capable of "generative art scale" particle systems when implemented correctly

**3. Data Mapping Strategy**
- Band power (alpha/beta/theta/gamma) offers the best balance of interpretability and expressiveness
- Processed metrics (calm/focus) are stable but feel like "black boxes"
- Raw EEG requires heavy DSP and is not recommended for direct visual mapping
- Per-session calibration is critical due to user-to-user variability

**4. Platform Trade-offs**
- Web provides native SDK integration and easy sharing
- Electron wrapping provides desktop-app feel with the same codebase
- Native engines offer more power but break the seamless SDK integration

---

## DECISION: Recommended Technology Stack

### Platform
**Web application (TypeScript + WebGL2)** — with optional Electron wrapper for installable distribution

### Core Libraries

| Layer | Recommended Library | Rationale |
|-------|---------------------|-----------|
| **EEG Acquisition** | `@neurosity/sdk` | Official SDK, first-party support, stable subscription model |
| **Stream Processing** | RxJS | Excellent for managing async streams, smoothing, throttling, combining signals |
| **WebGL Rendering** | **regl** (primary) or **three.js** (if team prefers) | regl: minimal overhead, functional API, excellent for custom GPU pipelines; three.js: more ecosystem/examples but heavier |
| **Noise Implementation** | GLSL Simplex/Perlin noise | Shader-based for performance; well-documented implementations available |
| **State Management** | Zustand (if React) or reactive pipeline | Lightweight, minimal boilerplate |

### Data-to-Visual Mapping

| Visual Parameter | EEG Source | Smoothing | Mapping Logic |
|------------------|------------|-----------|---------------|
| **Color/Hue** | `calm` score | EMA (τ ≈ 1-2s) | High calm → cool hues; Low calm → warm hues |
| **Movement Speed** | `beta` band power (or `focus`) | EMA (τ ≈ 0.3-0.5s) | Higher β → faster particle velocity, tighter curls |
| **Particle Density** | `theta/alpha` ratio or `calm` | EMA (τ ≈ 0.5-1s) | Higher calm → fewer particles, longer trails |
| **Optional: Sparkle/Pulse** | `gamma` (gated) | Median filter + threshold | Rare brightness events |

### Architecture

```
┌─────────────────────────────────────────────────────────────────┐
│                     ACQUISITION LAYER                           │
│  @neurosity/sdk → authenticate → subscribe to:                  │
│    • calm(), focus(), brainwaves() (band power)                │
└──────────────────────────┬──────────────────────────────────────┘
                           │ RxJS Observables
                           ▼
┌─────────────────────────────────────────────────────────────────┐
│                   PROCESSING LAYER                              │
│  • Normalize to [0,1] ranges                                    │
│  • EMA smoothing (per-metric time constants)                    │
│  • Rolling percentile calibration (per-session)                 │
│  • Output: VisualControlState @ 30Hz                            │
│    { hue, speed, density, noiseScale, trail