# Decision

## SUMMARY

The deliberation produced a single comprehensive analysis covering:

- **Neurosity SDK (`@neurosity/sdk`)** is the only viable connectivity path; it exposes RxJS Observables for `focus()`, `calm()`, and `brainwaves("powerByBand")` streams
- **High-level model outputs** (focus/calm scores) are more stable for driving visual parameters than raw EEG; band powers (alpha, beta, theta, gamma) add artistic depth
- **Smoothing is non-negotiable** — EMA per signal + rolling baseline normalization prevents per-user instability and visual flickering
- **Three.js + React Three Fiber** is the highest-ceiling rendering path for GPU-accelerated Perlin noise particles; Canvas2D + `simplex-noise` is viable but CPU-limited
- **EEG → visual mapping** was fully specified: focus → density, calm → speed/scale, alpha → hue, beta → brightness, theta/delta → trail persistence, gamma → turbulence
- **React integration** requires keeping EEG values in refs/external store to avoid rerender storms; the `useFrame()` loop in R3F reads refs each frame and updates shader uniforms directly

The one open question raised: browser vs Electron, and target particle count. No answer was provided, so the decision must choose a reasonable default.

---

## DECISION

**Library stack:**

| Layer | Package(s) |
|---|---|
| Crown connectivity | `@neurosity/sdk` |
| Stream composition | `rxjs` (bundled with SDK, use directly) |
| State bridge | `zustand` (hold smoothed EEG refs outside React render) |
| Rendering | `three` + `@react-three/fiber` + `@react-three/drei` |
| Perlin noise | GLSL simplex noise inlined in shader (no npm) |
| Performance monitoring | Drei's `<Perf />` helper |

**EEG streams to subscribe to:**
- `neurosity.focus()` — particle density + flow cohesion
- `neurosity.calm()` — motion speed + noise spatial scale
- `neurosity.brainwaves("powerByBand")` — alpha→hue, beta→brightness, theta→trail persistence, gamma→turbulence amplitude

**Default runtime assumption:** browser (Chrome/Edge), targeting ~20k–50k instanced particles.

---

## RATIONALE

**Three.js + R3F** was chosen over Canvas2D and p5.js because:
- Perlin noise must run per-particle per-frame; doing this on CPU with Canvas2D caps you at ~1–5k particles before frame budget is exhausted
- GPU shader-based noise + instanced mesh rendering scales to 50k+ particles trivially on any modern GPU
- R3F's `useFrame()` hook reads refs each frame without triggering React reconciliation — the cleanest solution to the rerender-storm problem
- GLSL simplex noise (Stefan Gustavson's implementation, public domain) is well-tested and eliminates an npm dependency that could go stale

**zustand** was chosen as the EEG state bridge because:
- It allows subscriptions to update store values at 60Hz without React rerenders
- The R3F render loop can read from zustand's `getState()` directly in `useFrame()` without subscribing the component

**`@neurosity/sdk` + `rxjs`** is unambiguous — there is no alternative for the Crown.

The analyst's request for browser-vs-Electron clarification is reasonable but not blocking. Browser-first is the correct default given the existing React/TypeScript web app context. 20–50k particles is achievable in Chrome with instanced rendering and is visually compelling without requiring desktop GPU assumptions.

---

## REJECTED

| Alternative | Reason rejected |
|---|---|
| **Canvas2D + `simplex-noise`** | CPU particle limit (~3–5k) is insufficient for "visually compelling" requirement; Perlin noise computed per particle in JS is too slow |
| **p5.js + `react-p5`** | React integration is awkward; performance ceiling same as Canvas2D; adds a large opinionated dependency for little gain |
| **Raw EEG stream (`brainwaves("raw")`)** | High data rate, computationally expensive, no additional visual value over band powers for this use case |
| **`@tanstack/react-query` for streaming** | Not designed for continuous data streams; `zustand` + RxJS is the correct pattern |
| **`gl-noise` / npm GLSL noise packages** | Fragile, often abandoned packages; inlining vetted GLSL is more reliable and performant |

---

## RISKS

| Risk | Mitigation |
|---|---|
| Neurosity cloud latency / dropouts | Hold last known value; decay toward baseline over 2–3 seconds on dropout |
| SDK API surface changes (it has historically had breaking versions) | Pin SDK version; abstract behind a `useNeurosity` hook so only one file needs updating |
| Browser tab throttling cuts rAF to 1fps | Detect visibility change and pause/resume gracefully |
| Observable subscription leaks | Enforce unsubscription in `useEffect` cleanup; use `takeUntil` pattern |
| Per-user EEG variability making visuals unstable | Rolling z-score normalization per stream is mandatory, not optional |
| CORS or auth token exposure | Keep credentials in memory only; use Neurosity's recommended auth flow; never commit device credentials |

---

## ACCEPTANCE CRITERIA

The work output (library recommendation → implementation) is correct when:

1. `@neurosity/sdk` connects, authenticates, and receives data from the Crown with no additional backend
2. `focus()`, `calm()`, and `brainwaves("powerByBand")` streams are active and values are demonstrably changing in response to headset state
3. All stream values pass through EMA smoothing before reaching the renderer
4. The visualization renders at ≥30fps sustained in Chrome on a mid-range laptop with 20k+ particles visible
5. Particle color, density, and motion visibly change in response to EEG input within <500ms of signal change
6. No React rerender is triggered by incoming EEG data (verified via React DevTools Profiler — only the canvas updates)
7. Unmounting the component leaves no active subscriptions (verified via Observable teardown logging)
8. Perlin/simplex noise is the actual source of particle flow-field direction — not random walk or simple sine curves

## Acceptance Criteria

The work output (library recommendation → implementation) is correct when: