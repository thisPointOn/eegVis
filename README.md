# EEG Crown → UDP ingest + visualization plan

## What’s here
- `ingest.js`: Node entrypoint that logs into Neurosity Crown and forwards raw EEG epochs over UDP to localhost by default.
- `package.json` script `npm run ingest` to launch the stream.
- `gptSpec.txt`: product spec describing the full pipeline (Node ingest → CUDA/OpenGL particle viz). Use this as the implementation blueprint.
- `cpp/`: C++ scaffold (UDP ingest + ring buffer + CUDA/GL hooks) with CMake configured for CUDA/cuFFT and GLFW/GLAD.

## Setup
1) Install deps: `npm install` (includes `@neurosity/sdk`).
2) Set env vars:
   - `NEUROSITY_DEVICE_ID`
   - `NEUROSITY_EMAIL`
   - `NEUROSITY_PASSWORD`
   - Optional: `EEG_UDP_PORT` (default 9001), `EEG_UDP_HOST` (default 127.0.0.1)
   - For local dev you can `source ./set-env.sh` to export provided creds.

## Run ingest
```bash
npm run ingest
```
On success, raw EEG epochs are emitted every ~62 ms over UDP to the configured host:port.

## C++ receiver skeleton
```
cd cpp
cmake -S . -B build
cmake --build build
./build/crown_viz   # listens on UDP 9001 and visualizes particles
```
Dependencies pulled via CMake FetchContent: `nlohmann_json`, `glfw`, `glad`. CUDA/cuFFT required for GPU paths (`ENABLE_CUDA` option, default ON). OpenGL rendering toggled via `ENABLE_OPENGL` (default ON). Both options can be disabled via `cmake -DENABLE_CUDA=OFF -DENABLE_OPENGL=OFF ...` for headless testing.

## Next steps (from spec)
- Optional: switch UDP to compact binary packets once JSON path is proven.
- Continue refining visuals: richer particle flow, trails/fog, UI for calibration/status per `gptSpec.txt`.
