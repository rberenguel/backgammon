# Backgammon — MIT TD-Gammon Engine for WebAssembly (iOS PWA) & Xteink X4 (ESP32-C3)

A portable, zero-allocation **C++17 Backgammon engine** powered by a clean-room, **MIT-licensed TD-Gammon v3 3-net specialist evaluator** (side-to-move symmetric Contact `220 → 256 → 5` + Crashed `220 → 128 → 5` + Race `204 → 128 → 5` with per-row `int8` scales + exact 1-sided 6-checker Bear-Off table + exact 5-output Janowski / Rockwell-Kazaross MET cubeful equity, ~120 KB total in flash). The exact same engine compiles to:

- **WebAssembly (Offline iOS/Mobile/Desktop PWA):** Full-bleed flat minimalist landscape UI, Doubling Cube, Match Play (Crawford rule), Smart Auto-Roll, live Equity Coach with interactive post-game review board, inline concept diagrams, and persistent over-time PR & curve-shape insights.
- **Xteink X4 (ESP32-C3 E-Ink):** Standalone 800×480 landscape firmware with ergonomic 6-button controls, numeric left bear-off, Doubling Cube & Matches, live on-screen equity/PR, multi-player SD card Super Coach profiles, and randomized procedural Persian/Turkish Tavla marquetry sleep screens.
- *(Future)* **Native iOS App:** The C++17 core (`src/bg_engine.*`, `src/bg_td_encode_v2.hpp`, `src/bg_td_weights_v3.hpp`, `src/bg_bearoff.hpp`) has zero external dependencies and drops cleanly into Swift/Obj-C++ or C-interop once ready for native iOS packaging.

---

## Architecture & Footprint

| Component | Footprint | Notes |
| :--- | :--- | :--- |
| `bg::Board` | **32 bytes** | Full 24-point board, bars, bear-offs, turn |
| `bg::MoveList` | **12.3 KB** | Static deduplicated legal move list (bar entry, hits, doubles, must-use-higher-die, bear-off) |
| TD-Gammon v3 3-net weights | **~112 KB (`int8`)** | Contact (`220×256→5`) + Crashed (`220×128→5`) + Race (`204×128→5`), per-row `int8` scaled in flash (0 B RAM) |
| Exact Bear-Off table | **9.2 KB** | Exact 1-sided 6-point, ≤6-checker bear-off win probabilities (924 positions, PR 0.0 in endgames) |
| WebAssembly binary | **~158 KB** | `web/wasm/bg_engine.wasm` (runs in a Web Worker) |
| Xteink X4 firmware | **33.7% RAM / 9.7% Flash** | Includes 48 KB 800×480 e-ink framebuffer + fonts + SD profile coach + full 3-net AI |

---

## 1. WebAssembly PWA (iPhone / Desktop)

### Features
- **Flat minimalist landscape UI:** Crisp monochrome geometry, smooth **step-by-step AI checker slide animations** (including hit-to-bar slides and configurable `slow` / `normal` / `fast` speed), 1-tap direct moves when a column has one legal option, combined multi-die moves (including doubles `2× / 3× / 4×`), AI last-move markers, and Smart Auto-Roll (pauses automatically when you have a live doubling opportunity).
- **Doubling Cube, Match Play & Resign:** Money games or 3/5/7-point matches with automatic Crawford rule, dead-cube handling, tap-cube-to-double, tap-dice-to-roll/confirm, and single/gammon/backgammon-aware **Resign**.
- **Standalone Super Coach & Curve-Shape Insights (`web/tutor.js`):**
  - Grades every non-forced move (`best`, `great`, `good`, `inaccuracy`, `mistake`, `blunder`) and tracks per-game & **decision-weighted rolling PR** (`avg_equity_loss × 500`) in `localStorage`, plotted with per-game dots + bold weighted EMA trendline.
  - Explains *why* the NN preferred its top move (e.g., missed hit, golden 5-pt, bar-pt, prime building, extra blots, bear-off efficiency).
  - Breaks down 9 skill categories with **3-segment curve-shape analysis** (*strong improvement*, *improving slightly*, *improved, now regressing*, *recovering*, *slipping lately*, *inconsistent*, *consistently strong*, *plateaued*), inline mini sparklines, top recurring sub-patterns, tailored improvement drills, and recent mistake examples.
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

### Features & Landscape Controls
- **Super Coach & Multi-Player SD Profiles (`src/bg_coach_sd.hpp`):**
  - Persists up to **4 player profiles** on the microSD card (`/backgammon/p0.bin`..`p3.bin`, graceful RAM fallback if no SD card is inserted). Drop an optional `/backgammon/players.txt` (one name per line) on the SD card to customize profile names.
  - Full-screen **800×480 Coach Insights** dashboard (via Menu → `Coach Insights`): displays your decision-weighted PR sparkline + EMA trendline, top leaks & actionable drills, and 3-page scrollable **Category Coach Cards** with mini sparklines and 3-segment curve-shape verdicts.
  - Live on-screen equity coach bar explains *why* the engine preferred its top move, plus **Resign Game** (exact single/gammon/backgammon × cube stakes).
- **Top/side rocker (`BTN_UP` / `BTN_DOWN`):** Open / close the centered Overlay Menu (`Resume`, `Coach Insights`, `Player Profile`, `AI Level 1–4`, `Match Length`, `Equity Coach ON/OFF`, `Resign Game`, `New Match`, `Sleep`).
- **Right 4-click edge (top → bottom, labeled vertically on-screen):**
  1. `OK` (`ROLL` / `OK` / `DONE` / `TAKE` / `NEXT` / `NEW`)
  2. `BACK` (`BACK` / `UNDO` / `DBL` / `DROP`)
  3. `PREV` (`UP` in menu / previous Insights page)
  4. `NEXT` (`DOWN` in menu / next Insights page)
- **Hold `POWER` (>1.2 s):** Saves the active player profile to SD, renders a freshly randomized procedural Persian/Turkish Tavla marquetry rosette, and enters deep sleep.

### Build & Flash
Requires [PlatformIO](https://platformio.org/):
```bash
pio run -d backgammon/x4-firmware
pio run -d backgammon/x4-firmware -t upload
```

---

## 3. Local MIT TD-Gammon Self-Play Training

Instead of embedding GPL-licensed third-party weights, the neural networks are trained from scratch via **multi-threaded C++ TD($\lambda$) self-play** (`trainer/train_td_v2.cpp`) — keeping the entire project **100% MIT-licensed**.

### Architecture & Training Setup
- **Exact Bear-Off Table (`src/bg_bearoff.hpp`, generated by `trainer/gen_bearoff.cpp`):** Exact 1-sided 6-point, ≤6-checker bear-off probability table (924 positions, 9.2 KB). Used both at inference and as an exact terminal oracle during self-play training.
- **Dual Side-to-Move Symmetric Networks (`src/bg_td_encode_v2.hpp`):**
  - **Contact Net (`220 → 128 → 5`):** 196 symmetric board features + 24 backgammon structure features (pip counts/diff, home-board points, 5-pt/bar-pt, prime length, trapped checkers, blots, direct shots, anchors, back checkers).
  - **Race Net (`204 → 128 → 5`):** 196 symmetric board features + 8 racing & bear-off wastage/gammon features.
- **Algorithm:** Exact TD($\lambda=0.7$) with perspective-flipped eligibility traces, Contact→Race transition bootstrapping, 8-thread Hogwild self-play (612 games/s on Apple Silicon), and cosine learning-rate decay (`0.08 → 0.003`), exporting quantized `int8` weights (`src/bg_td_weights_v2.hpp`) and float32 checkpoints (`trainer/td_v2_ckpt.bin`) every 500,000 games.

### Measured Strength (Scored by GNU Backgammon `gnubg-nn`)

| Model / Checkpoint | Level 2 (0-ply) | Level 3 (X4 1-ply top-8) | Level 4 (Full 1-ply) |
| :--- | :---: | :---: | :---: |
| Hand-tuned heuristic baseline | PR 22.1 | PR 15.6 | PR 17.9 |
| MIT TD-Gammon v1 (`198→80`, 250k games) | PR 11.9 | PR 7.7 | PR 10.7 |
| MIT TD-Gammon v1 (`206→128`, 5.0M games) | PR 5.1 | PR 4.9 | PR 5.9 |
| MIT TD-Gammon v2 (Dual `220/204→128` + Bear-Off, 10M games, per-row `int8`) | PR 3.2 (78% best, 1% blunders) | PR 3.1 (78% best, 1% blunders) | PR 2.4 (76% best, 0% blunders) |
| **MIT TD-Gammon v3 (3-Net `256/128/128` + Bear-Off, 15M games)** | **PR 2.9** (76% best, 1% blunders) | **PR 3.1** (75% best, 1% blunders) | **PR 1.9** (**80% best**, **0% blunders**) |

### Train / Resume Locally (Apple Silicon / Native C++)
```bash
clang++ -O3 -ffast-math -std=c++17 -pthread -mcpu=native \
  backgammon/trainer/train_td_v3.cpp backgammon/src/bg_engine.cpp \
  -Ibackgammon/src -o /tmp/train_td_v3

# Start fresh (e.g. 15M games on 8 threads):
/tmp/train_td_v3 15000000 8 backgammon/src/bg_td_weights_v3.hpp backgammon/trainer/td_v3_ckpt.bin 0

# Resume from checkpoint:
/tmp/train_td_v3 25000000 8 backgammon/src/bg_td_weights_v3.hpp backgammon/trainer/td_v3_ckpt.bin 1
```

### Benchmark PR Against GNUbg
```bash
node backgammon/tests/bench_pr.mjs
backgammon/.venv/bin/python backgammon/tests/score_gnubg.py
```

---

## License

MIT
