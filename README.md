# Backgammon — MIT TD-Gammon Engine for WebAssembly (iOS PWA) & Xteink X4 (ESP32-C3)

A portable, zero-allocation **C++17 Backgammon engine** powered by a clean-room, **MIT-licensed TD-Gammon 2.0 neural network** (`206 → 128 → 5`, ~26 KB quantized `int8` weights). The exact same engine compiles to:

- **WebAssembly (Offline iOS/Mobile/Desktop PWA):** Full-bleed flat minimalist landscape UI, Doubling Cube, Match Play (Crawford rule), Smart Auto-Roll, live Equity Coach with concrete mistake explainability, and persistent over-time PR & pattern insights.
- **Xteink X4 (ESP32-C3 E-Ink):** Standalone 800×480 landscape firmware with ergonomic 6-button controls, numeric left bear-off, Doubling Cube & Matches, live on-screen equity/PR, and randomized procedural Persian/Turkish Tavla marquetry sleep screens.
- *(Future)* **Native iOS App:** The C++17 core (`src/bg_engine.*`, `src/bg_td_encode.hpp`, `src/bg_td_weights.hpp`) has zero external dependencies and drops cleanly into Swift/Obj-C++ or C-interop once ready for native iOS packaging.

---

## Architecture & Footprint

| Component | Footprint | Notes |
| :--- | :--- | :--- |
| `bg::Board` | **32 bytes** | Full 24-point board, bars, bear-offs, turn |
| `bg::MoveList` | **12.3 KB** | Static deduplicated legal move list (bar entry, hits, doubles, must-use-higher-die, bear-off) |
| TD-Gammon 2.0 weights | **~26 KB (`int8`)** | `206 × 128` sparse input layer + `128 × 5` output layer (`pWin, pWinG, pWinBG, pLoseG, pLoseBG`), lives in flash (0 B RAM) |
| WebAssembly binary | **~44 KB** | `web/wasm/bg_engine.wasm` (runs in a Web Worker) |
| Xteink X4 firmware | **33.1% RAM / 7.0% Flash** | Includes 48 KB 800×480 e-ink framebuffer + fonts + full AI |

---

## 1. WebAssembly PWA (iPhone / Desktop)

### Features
- **Flat minimalist landscape UI:** Crisp monochrome geometry, 1-tap direct moves when a column has one legal option, combined multi-die moves (including doubles `2× / 3× / 4×`), AI last-move markers, and Smart Auto-Roll (pauses automatically when you have a live doubling opportunity).
- **Doubling Cube & Match Play:** Money games or 3/5/7-point matches with automatic Crawford rule and dead-cube handling.
- **Equity Coach & Pattern Tutor (`web/tutor.js`):**
  - Grades every non-forced move (`best`, `great`, `good`, `inaccuracy`, `mistake`, `blunder`) and tracks live & historical **PR** (`avg_equity_loss × 500`) in `localStorage`.
  - Explains *why* the NN preferred its top move (e.g., missed hit, golden 5-pt, bar-pt, prime building, extra blots, bear-off efficiency).
  - Summarizes recurring error patterns over time in the `insights` tab.
- **Offline iOS PWA:** Precaches all assets + `.wasm` via `web/sw.js`, enforces landscape on mobile portrait, prompts iOS Safari users to Add to Home Screen, and surfaces an inline reload banner when a new cache version deploys.

### Build & Run Locally
Requires [Emscripten](https://emscripten.org/) (`em++`):
```bash
bash backgammon/build.sh
python3 -m http.server 8080 -d backgammon/web
```
Open `http://localhost:8080` (or serve over HTTPS to install on iPhone via **Share → Add to Home Screen**).

### Run Engine Tests
```bash
node backgammon/tests/test_bg.mjs
```

---

## 2. Xteink X4 Firmware (ESP32-C3, 800×480 E-Ink)

Built with PlatformIO (`esp32-c3-devkitm-1`, Arduino framework) using the X4's SSD1677 800×480 monochrome e-ink driver and ADC button ladder.

### Landscape Controls
- **Top/side rocker (`BTN_UP` / `BTN_DOWN`):** Open / close the centered Overlay Menu (`Resume`, `AI Level 1–4`, `Match Length`, `Equity Coach ON/OFF`, `New Match`, `Sleep`).
- **Right 4-click edge (top → bottom, labeled vertically on-screen):**
  1. `OK` (`ROLL` / `OK` / `DONE` / `TAKE` / `NEXT` / `NEW`)
  2. `BACK` (`BACK` / `UNDO` / `DBL` / `DROP`)
  3. `PREV` (`UP` in menu)
  4. `NEXT` (`DOWN` in menu)
- **Hold `POWER` (>1.2 s):** Renders a freshly randomized procedural Persian/Turkish Tavla marquetry rosette and enters deep sleep.

### Build & Flash
Requires [PlatformIO](https://platformio.org/):
```bash
pio run -d backgammon/x4-firmware
pio run -d backgammon/x4-firmware -t upload
```

---

## 3. Local MIT TD-Gammon Self-Play Training

Instead of embedding GPL-licensed third-party weights, the neural network is trained from scratch via **multi-threaded C++ TD($\lambda$) self-play** (`trainer/train_td.cpp`) — keeping the entire project **100% MIT-licensed**.

### Architecture & Training Setup
- **Inputs (`206` sparse features, `src/bg_td_encode.hpp`):** Classic 198 Tesauro board features + 8 compact domain features (pip counts, pip difference, home-board points made, max prime length, pure-race flag). Only ~20–28 inputs are active per board, making inference fast even on an ESP32-C3.
- **Network:** `206 → 128` (sigmoid) `→ 5` (sigmoid outputs for White win / gammon / backgammon and Black gammon / backgammon).
- **Algorithm:** Exact TD($\lambda=0.7$) eligibility traces with 8-thread Hogwild self-play and cosine learning-rate decay (`0.08 → 0.004`), exporting quantized `int8` weights (`src/bg_td_weights.hpp`) and float32 checkpoints (`trainer/td_ckpt.bin`) every 250,000 games.

### Measured Strength (Scored by GNU Backgammon `gnubg-nn`)

| Model / Checkpoint | Level 2 (0-ply) | Level 3 (X4 1-ply top-8) | Level 4 (Full 1-ply) |
| :--- | :---: | :---: | :---: |
| Hand-tuned heuristic baseline | PR 22.1 | PR 15.6 | PR 17.9 |
| MIT TD-Gammon (`198→80`, 250k games) | PR 11.9 | PR 7.7 | PR 10.7 |
| MIT TD-Gammon 2.0 (`206→128`, 1.5M games) | PR 6.4 | PR 4.6 | PR 4.3 |
| **MIT TD-Gammon 2.0 (`206→128`, 5.0M games)** | **PR 5.1** (74% best, 3% blunders) | **PR 4.9** (73% best, 3% blunders) | **PR 5.9** (79% best, 2% blunders) |

### Train / Resume Locally (Apple Silicon / Native C++)
```bash
clang++ -O3 -ffast-math -std=c++17 -pthread -mcpu=native \
  backgammon/trainer/train_td.cpp backgammon/src/bg_engine.cpp \
  -Ibackgammon/src -o /tmp/train_td

# Start fresh (e.g. 5M games on 8 threads):
/tmp/train_td 5000000 8 backgammon/src/bg_td_weights.hpp backgammon/trainer/td_ckpt.bin 0

# Resume from checkpoint (e.g. push to 10M games):
/tmp/train_td 10000000 8 backgammon/src/bg_td_weights.hpp backgammon/trainer/td_ckpt.bin 1
```

### Benchmark PR Against GNUbg
```bash
node backgammon/tests/bench_pr.mjs
backgammon/.venv/bin/python backgammon/tests/score_gnubg.py
```

---

## License

MIT
