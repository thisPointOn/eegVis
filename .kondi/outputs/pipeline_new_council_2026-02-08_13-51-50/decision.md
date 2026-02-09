# Decision

# Decision Summary

## SUMMARY

The analysis provided a comprehensive evaluation of the technology landscape for building an EEG-driven generative visualization system with the Neurosity Crown. Key positions:

1. **Data Acquisition**: The official `@neurosity/sdk` (JavaScript/Node.js) is the only well-supported path for Crown integration. Python alternatives exist but require unofficial wrappers and additional glue code.

2. **Visualization**: Two strong paths emerged:
   - **Web-based (Three.js + WebGL shaders)**: Best portability, clean WebSocket integration, GPU-accelerated particles
   - **Desktop (TouchDesigner/Unity)**: More powerful tooling but heavier setup

3. **Architecture**: A decoupled pipeline with Node.js acquisition service pushing normalized data via WebSocket at 30-60Hz to a continuously-rendering visualization client was recommended as optimal.

4. **Mapping Strategy**: Use high-level metrics (calm/focus) for stable global controls and band power ratios for expressive energy metrics, with EMA smoothing and session-based normalization.

## DECISION

**Adopt the JavaScript/TypeScript full-stack web approach:**

- **Data Acquisition**: Node.js with `@neurosity/sdk`
- **Transport**: WebSocket server (Node) → WebSocket client (browser)
- **Visualization**: Three.js with custom GLSL shaders for GPU-accelerated Perlin noise particle system
- **Smoothing**: Two-stage EMA (acquisition side + renderer-side lerp)
- **EEG Streams**: Primarily `calm` and `focus` metrics, with optional `brainwaves` (band powers) for activation proxy

## RATIONALE

1. **Official SDK support is non-negotiable**: The Neurosity Crown's official SDK is JavaScript-only. Any other language requires unofficial bridges that add fragility and maintenance burden. This constraint essentially mandates the JS ecosystem for acquisition.

2. **Three.js provides the optimal balance**: It offers GPU-accelerated WebGL rendering (critical for 100k+ particles at 60fps), excellent shader support for Perlin noise implementation, and seamless WebSocket integration—all in the same language ecosystem as the acquisition layer.

3. **Web deployment wins for developer accessibility**: A single codebase that runs in any browser, shareable via URL, meets the "implementable by a developer" constraint better than TouchDesigner or Unity setups.

4. **The decoupled architecture is essential**: Separating acquisition from rendering via WebSocket ensures the Crown connection stays stable even if the renderer hiccups, and allows future flexibility (multiple visualization clients, recording, etc.).

5. **The mapping strategy is pragmatic**: Using `calm`/`focus` for primary controls avoids requiring neuroscience expertise while still being expressive. The EMA smoothing approach prevents visual jitter without sacrificing responsiveness.

## REJECTED

1. **Python acquisition + Processing/TouchDesigner visualization**
   - Rejected because: No official Neurosity Python SDK; requires bridge maintenance; fragments the codebase across languages

2. **p5.js for visualization**
   - Rejected because: CPU-bound particle systems hit performance ceilings at ~30k particles; would require switching to WebGL mode anyway for adequate particle counts

3. **Unity/TouchDesigner desktop approach**
   - Rejected because: Heavier toolchain, less portable, higher barrier to entry despite excellent GPU particle capabilities

4. **Direct browser-to-Crown connection**
   - Rejected because: Crown doesn't support standard WebBluetooth workflows; the SDK expects Node.js environment

5. **HTTP polling for data transport**
   - Rejected because: Adds unacceptable latency and jitter vs WebSocket streaming

## RISKS

1. **Signal artifacts affecting visuals**: EEG signals contain noise from movement, jaw clenching, and blinks. We accept this risk, mitigated by EMA smoothing and clamping.

2. **Cross-user variability**: Without per-session calibration, mappings may feel inconsistent across users. We accept this risk with the recommendation for baseline normalization (15-30s calibration phase).

3. **Shader complexity**: Custom GLSL Perlin noise requires shader programming knowledge. We accept this risk as necessary for performance at target particle counts.

4. **WebSocket reliability**: Network hiccups between acquisition service and browser could cause visual stuttering. We accept this risk, mitigated by renderer-side interpolation.

5. **Neurosity SDK changes**: As a third-party