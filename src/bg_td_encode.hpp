#pragma once

#include "bg_engine.hpp"
#include <cstdint>

namespace bg {

// Shared 206-feature encoder (Tesauro 198 sparse board features + 8 compact race/contact features)
// Used identically by both the MIT TD-Gammon trainer and ESP32/WASM inference.
constexpr int TD_FEAT_COUNT = 206;

struct SparseFeatures {
    uint8_t idx[60];
    float val[60];
    int count;
};

inline void td_encode_board(const Board& b, SparseFeatures& out) {
    int k = 0;
    int w_pips = b.white_bar * 25;
    int b_pips = b.black_bar * 25;
    int w_home = 0, b_home = 0;
    int w_pr = 0, w_max_pr = 0;
    int b_pr = 0, b_max_pr = 0;

    for (int pt = 1; pt <= 24; ++pt) {
        int v = b.points[pt];
        if (v > 0) {
            w_pips += v * pt;
            if (pt <= 6 && v >= 2) w_home++;
            if (pt >= 2 && pt <= 12 && v >= 2) {
                if (++w_pr > w_max_pr) w_max_pr = w_pr;
            } else if (pt >= 2 && pt <= 12) {
                w_pr = 0;
            }
            if (pt >= 13 && pt <= 23) b_pr = 0;

            int base = (pt - 1) * 4;
            out.idx[k] = static_cast<uint8_t>(base + 0); out.val[k++] = 1.0f;
            if (v >= 2) { out.idx[k] = static_cast<uint8_t>(base + 1); out.val[k++] = 1.0f; }
            if (v >= 3) { out.idx[k] = static_cast<uint8_t>(base + 2); out.val[k++] = 1.0f; }
            if (v > 3)  { out.idx[k] = static_cast<uint8_t>(base + 3); out.val[k++] = (v - 3) * 0.5f; }
        } else if (v < 0) {
            int n = -v;
            b_pips += n * (25 - pt);
            if (pt >= 19 && n >= 2) b_home++;
            if (pt >= 13 && pt <= 23 && n >= 2) {
                if (++b_pr > b_max_pr) b_max_pr = b_pr;
            } else if (pt >= 13 && pt <= 23) {
                b_pr = 0;
            }
            if (pt >= 2 && pt <= 12) w_pr = 0;

            int base = 96 + (pt - 1) * 4;
            out.idx[k] = static_cast<uint8_t>(base + 0); out.val[k++] = 1.0f;
            if (n >= 2) { out.idx[k] = static_cast<uint8_t>(base + 1); out.val[k++] = 1.0f; }
            if (n >= 3) { out.idx[k] = static_cast<uint8_t>(base + 2); out.val[k++] = 1.0f; }
            if (n > 3)  { out.idx[k] = static_cast<uint8_t>(base + 3); out.val[k++] = (n - 3) * 0.5f; }
        } else {
            if (pt >= 2 && pt <= 12) w_pr = 0;
            if (pt >= 13 && pt <= 23) b_pr = 0;
        }
    }

    if (b.white_bar > 0) { out.idx[k] = 192; out.val[k++] = b.white_bar * 0.5f; }
    if (b.black_bar > 0) { out.idx[k] = 193; out.val[k++] = b.black_bar * 0.5f; }
    if (b.white_off > 0) { out.idx[k] = 194; out.val[k++] = b.white_off / 15.0f; }
    if (b.black_off > 0) { out.idx[k] = 195; out.val[k++] = b.black_off / 15.0f; }
    if (b.turn == WHITE) { out.idx[k] = 196; out.val[k++] = 1.0f; }
    else                 { out.idx[k] = 197; out.val[k++] = 1.0f; }

    // 8 compact TD-Gammon 2.0 domain features (indices 198..205)
    out.idx[k] = 198; out.val[k++] = w_pips / 167.0f;
    out.idx[k] = 199; out.val[k++] = b_pips / 167.0f;
    if (w_home > 0) { out.idx[k] = 200; out.val[k++] = w_home / 6.0f; }
    if (b_home > 0) { out.idx[k] = 201; out.val[k++] = b_home / 6.0f; }
    if (w_max_pr >= 2) { out.idx[k] = 202; out.val[k++] = w_max_pr / 6.0f; }
    if (b_max_pr >= 2) { out.idx[k] = 203; out.val[k++] = b_max_pr / 6.0f; }
    if (b.is_pure_race()) { out.idx[k] = 204; out.val[k++] = 1.0f; }
    float pip_diff = static_cast<float>(b_pips - w_pips) / 50.0f;
    if (pip_diff >  2.0f) pip_diff =  2.0f;
    if (pip_diff < -2.0f) pip_diff = -2.0f;
    out.idx[k] = 205; out.val[k++] = pip_diff;

    out.count = k;
}

} // namespace bg
