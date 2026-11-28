// Clean-room MIT TD-Gammon 2.0 (TD-lambda) self-play trainer
// Architecture: 206 sparse inputs -> 128 sigmoid hidden -> 5 sigmoid outputs
// Supports periodic checkpointing & resuming for multi-million-game runs!
//
// Compile (Apple Silicon):
//   clang++ -O3 -ffast-math -std=c++17 -pthread -mcpu=native \
//     backgammon/trainer/train_td.cpp backgammon/src/bg_engine.cpp -Ibackgammon/src -o /tmp/train_td
//
// Usage:
//   /tmp/train_td <total_games> <threads> <header_out> <ckpt_bin> [resume:0|1]

#include "bg_engine.hpp"
#include "bg_td_encode.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {

constexpr int N_IN  = bg::TD_FEAT_COUNT; // 206
constexpr int N_HID = 128;
constexpr int N_OUT = 5;

inline float sigmoid(float x) {
    if (x < -15.0f) return 3.059e-7f;
    if (x >  15.0f) return 0.9999997f;
    return 1.0f / (1.0f + std::exp(-x));
}

inline float equity_white(const float y[N_OUT]) {
    return (2.0f * y[0] - 1.0f) + (y[1] - y[3]) + (y[2] - y[4]);
}

struct Net {
    alignas(16) float w1[N_IN][N_HID];
    alignas(16) float b1[N_HID];
    alignas(16) float w2[N_HID][N_OUT];
    alignas(16) float b2[N_OUT];

    void init(uint32_t seed) {
        auto next_f = [&]() -> float {
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
            return (static_cast<float>(seed & 0xFFFFu) / 32768.0f) - 1.0f;
        };
        for (int i = 0; i < N_IN; ++i)
            for (int j = 0; j < N_HID; ++j)
                w1[i][j] = next_f() * 0.08f;
        for (int j = 0; j < N_HID; ++j) {
            b1[j] = next_f() * 0.08f;
            for (int o = 0; o < N_OUT; ++o)
                w2[j][o] = next_f() * 0.08f;
        }
        for (int o = 0; o < N_OUT; ++o) b2[o] = 0.0f;
    }

    bool save_ckpt(const char* path, int games_trained) const {
        FILE* fp = std::fopen(path, "wb");
        if (!fp) return false;
        int hdr[4] = {N_IN, N_HID, N_OUT, games_trained};
        std::fwrite(hdr, sizeof(int), 4, fp);
        std::fwrite(w1, sizeof(w1), 1, fp);
        std::fwrite(b1, sizeof(b1), 1, fp);
        std::fwrite(w2, sizeof(w2), 1, fp);
        std::fwrite(b2, sizeof(b2), 1, fp);
        std::fclose(fp);
        return true;
    }

    bool load_ckpt(const char* path, int& games_trained) {
        FILE* fp = std::fopen(path, "rb");
        if (!fp) return false;
        int hdr[4] = {0};
        if (std::fread(hdr, sizeof(int), 4, fp) != 4 ||
            hdr[0] != N_IN || hdr[1] != N_HID || hdr[2] != N_OUT) {
            std::fclose(fp);
            return false;
        }
        games_trained = hdr[3];
        bool ok = (std::fread(w1, sizeof(w1), 1, fp) == 1 &&
                   std::fread(b1, sizeof(b1), 1, fp) == 1 &&
                   std::fread(w2, sizeof(w2), 1, fp) == 1 &&
                   std::fread(b2, sizeof(b2), 1, fp) == 1);
        std::fclose(fp);
        return ok;
    }

    void forward(const bg::SparseFeatures& in, float h[N_HID], float y[N_OUT]) const {
        alignas(16) float acc[N_HID];
        for (int j = 0; j < N_HID; ++j) acc[j] = b1[j];
        for (int k = 0; k < in.count; ++k) {
            const float v = in.val[k];
            const float* row = w1[in.idx[k]];
            for (int j = 0; j < N_HID; ++j) acc[j] += v * row[j];
        }
        for (int j = 0; j < N_HID; ++j) h[j] = sigmoid(acc[j]);

        for (int o = 0; o < N_OUT; ++o) {
            float sum = b2[o];
            for (int j = 0; j < N_HID; ++j) sum += h[j] * w2[j][o];
            y[o] = sigmoid(sum);
        }
    }

    float eval_white(const bg::Board& b) const {
        int res = b.game_result();
        if (res != 0) return static_cast<float>(res);
        bg::SparseFeatures in;
        bg::td_encode_board(b, in);
        float h[N_HID], y[N_OUT];
        forward(in, h, y);
        return equity_white(y);
    }
};

Net g_net;
std::mutex g_export_mu;

void export_header(const Net& net, const char* path, int total_games) {
    float max_abs = 1e-6f;
    for (int i = 0; i < N_IN; ++i)
        for (int j = 0; j < N_HID; ++j)
            max_abs = std::max(max_abs, std::abs(net.w1[i][j]));
    float w1_scale = max_abs / 127.0f;

    char tmp_path[512];
    std::snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    FILE* fp = std::fopen(tmp_path, "w");
    if (!fp) { std::perror("fopen"); return; }

    std::fprintf(fp, "// Auto-generated MIT-licensed TD-Gammon 2.0 weights (%d self-play games)\n", total_games);
    std::fprintf(fp, "// Architecture: 206 sparse inputs -> 128 sigmoid hidden -> 5 sigmoid outputs\n");
    std::fprintf(fp, "#pragma once\n#include <cstdint>\n\nnamespace bg {\n\n");
    std::fprintf(fp, "constexpr int TD_IN  = %d;\n", N_IN);
    std::fprintf(fp, "constexpr int TD_HID = %d;\n", N_HID);
    std::fprintf(fp, "constexpr int TD_OUT = %d;\n", N_OUT);
    std::fprintf(fp, "constexpr float TD_W1_SCALE = %.9gf;\n\n", w1_scale);

    std::fprintf(fp, "alignas(4) constexpr int8_t TD_W1[TD_IN][TD_HID] = {\n");
    for (int i = 0; i < N_IN; ++i) {
        std::fprintf(fp, "  {");
        for (int j = 0; j < N_HID; ++j) {
            int q = static_cast<int>(std::lround(net.w1[i][j] / w1_scale));
            if (q < -127) q = -127;
            if (q >  127) q =  127;
            std::fprintf(fp, "%d%s", q, (j + 1 < N_HID) ? "," : "");
        }
        std::fprintf(fp, "}%s\n", (i + 1 < N_IN) ? "," : "");
    }
    std::fprintf(fp, "};\n\n");

    std::fprintf(fp, "constexpr float TD_B1[TD_HID] = {\n  ");
    for (int j = 0; j < N_HID; ++j)
        std::fprintf(fp, "%.6gf%s", net.b1[j], (j + 1 < N_HID) ? ((j % 8 == 7) ? ",\n  " : ",") : "");
    std::fprintf(fp, "\n};\n\n");

    std::fprintf(fp, "constexpr float TD_W2[TD_HID][TD_OUT] = {\n");
    for (int j = 0; j < N_HID; ++j) {
        std::fprintf(fp, "  {");
        for (int o = 0; o < N_OUT; ++o)
            std::fprintf(fp, "%.6gf%s", net.w2[j][o], (o + 1 < N_OUT) ? "," : "");
        std::fprintf(fp, "}%s\n", (j + 1 < N_HID) ? "," : "");
    }
    std::fprintf(fp, "};\n\n");

    std::fprintf(fp, "constexpr float TD_B2[TD_OUT] = {");
    for (int o = 0; o < N_OUT; ++o)
        std::fprintf(fp, "%.6gf%s", net.b2[o], (o + 1 < N_OUT) ? "," : "");
    std::fprintf(fp, "};\n\n} // namespace bg\n");
    std::fclose(fp);
    std::rename(tmp_path, path);
}

struct WorkerState {
    alignas(16) float e_w1[N_OUT][N_IN][N_HID];
    alignas(16) float e_b1[N_OUT][N_HID];
    alignas(16) float e_w2[N_OUT][N_HID];
    float e_b2[N_OUT];
    bg::MoveList legal;
};

} // namespace

int main(int argc, char** argv) {
    int total_games = (argc > 1) ? std::atoi(argv[1]) : 2000000;
    int num_threads = (argc > 2) ? std::atoi(argv[2]) : 8;
    const char* out_path = (argc > 3) ? argv[3] : "backgammon/src/bg_td_weights.hpp";
    const char* ckpt_path = (argc > 4) ? argv[4] : "backgammon/trainer/td_ckpt.bin";
    bool resume = (argc > 5) ? (std::atoi(argv[5]) != 0) : false;

    int start_games = 0;
    if (resume && g_net.load_ckpt(ckpt_path, start_games)) {
        std::printf("Resumed checkpoint %s at %d games!\n", ckpt_path, start_games);
    } else {
        g_net.init(0x5EED2026u);
        std::printf("Starting fresh MIT TD-Gammon 2.0 (206->128->5) for %d games on %d threads...\n",
                    total_games, num_threads);
    }
    std::fflush(stdout);

    std::atomic<int> games_done{start_games};
    std::atomic<int> next_ckpt{((start_games / 250000) + 1) * 250000};
    auto t_start = std::chrono::steady_clock::now();

    auto worker_fn = [&](int tid) {
        auto st = std::make_unique<WorkerState>();
        uint32_t rng = 0x9E3779B9u ^ static_cast<uint32_t>(tid * 2654435761u + 17u + start_games);
        auto next_die = [&]() -> int {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            return 1 + static_cast<int>(rng % 6u);
        };

        constexpr float LAMBDA = 0.7f;

        while (true) {
            int g = games_done.fetch_add(1, std::memory_order_relaxed);
            if (g >= total_games) break;

            // Smooth cosine-like LR decay: 0.08 -> 0.004 over total_games
            float progress = static_cast<float>(g) / static_cast<float>(total_games);
            float alpha = 0.004f + 0.076f * 0.5f * (1.0f + std::cos(3.14159265f * progress));

            std::memset(st->e_w1, 0, sizeof(st->e_w1));
            std::memset(st->e_b1, 0, sizeof(st->e_b1));
            std::memset(st->e_w2, 0, sizeof(st->e_w2));
            std::memset(st->e_b2, 0, sizeof(st->e_b2));

            bg::Board b;
            b.reset();
            b.turn = (g % 2 == 0) ? bg::WHITE : bg::BLACK;

            bg::SparseFeatures in_prev;
            float h_prev[N_HID], y_prev[N_OUT];
            bg::td_encode_board(b, in_prev);
            g_net.forward(in_prev, h_prev, y_prev);

            int plies = 0;
            while (plies < 400) {
                int d1 = next_die();
                int d2 = next_die();
                bg::generate_legal_moves(b, d1, d2, st->legal);

                if (st->legal.count == 0) {
                    b.turn = static_cast<int8_t>(bg::opponent(static_cast<bg::Player>(b.turn)));
                } else {
                    int best_i = 0;
                    float best_val = (b.turn == bg::WHITE) ? -1e9f : 1e9f;
                    for (int i = 0; i < st->legal.count; ++i) {
                        float eq = g_net.eval_white(st->legal.moves[i].result);
                        if ((b.turn == bg::WHITE && eq > best_val) ||
                            (b.turn == bg::BLACK && eq < best_val)) {
                            best_val = eq;
                            best_i = i;
                        }
                    }
                    b = st->legal.moves[best_i].result;
                }

                // Exact TD(lambda) trace update
                for (int o = 0; o < N_OUT; ++o) {
                    float dy = y_prev[o] * (1.0f - y_prev[o]);
                    st->e_b2[o] = LAMBDA * st->e_b2[o] + dy;
                    for (int i = 0; i < N_IN; ++i) {
                        float* erow = st->e_w1[o][i];
                        for (int j = 0; j < N_HID; ++j) erow[j] *= LAMBDA;
                    }
                    for (int j = 0; j < N_HID; ++j) {
                        st->e_w2[o][j] = LAMBDA * st->e_w2[o][j] + dy * h_prev[j];
                        float dh = dy * g_net.w2[j][o] * h_prev[j] * (1.0f - h_prev[j]);
                        st->e_b1[o][j] = LAMBDA * st->e_b1[o][j] + dh;
                        for (int k = 0; k < in_prev.count; ++k) {
                            st->e_w1[o][in_prev.idx[k]][j] += dh * in_prev.val[k];
                        }
                    }
                }

                int res = b.game_result();
                float target[N_OUT];
                bg::SparseFeatures in_cur;
                float h_cur[N_HID], y_cur[N_OUT];

                if (res != 0) {
                    target[0] = (res > 0) ? 1.0f : 0.0f;
                    target[1] = (res >= 2) ? 1.0f : 0.0f;
                    target[2] = (res >= 3) ? 1.0f : 0.0f;
                    target[3] = (res <= -2) ? 1.0f : 0.0f;
                    target[4] = (res <= -3) ? 1.0f : 0.0f;
                } else {
                    bg::td_encode_board(b, in_cur);
                    g_net.forward(in_cur, h_cur, y_cur);
                    for (int o = 0; o < N_OUT; ++o) target[o] = y_cur[o];
                }

                for (int o = 0; o < N_OUT; ++o) {
                    float err = alpha * (target[o] - y_prev[o]);
                    if (std::abs(err) < 1e-7f) continue;
                    g_net.b2[o] += err * st->e_b2[o];
                    for (int j = 0; j < N_HID; ++j) {
                        g_net.w2[j][o] += err * st->e_w2[o][j];
                        g_net.b1[j]    += err * st->e_b1[o][j];
                    }
                    for (int i = 0; i < N_IN; ++i) {
                        float* wrow = g_net.w1[i];
                        float* erow = st->e_w1[o][i];
                        for (int j = 0; j < N_HID; ++j) wrow[j] += err * erow[j];
                    }
                }

                if (res != 0) break;

                in_prev = in_cur;
                std::memcpy(h_prev, h_cur, sizeof(h_cur));
                std::memcpy(y_prev, y_cur, sizeof(y_cur));
                plies++;
            }

            // Periodic checkpoint every 250,000 games
            int ck = next_ckpt.load(std::memory_order_relaxed);
            if (g + 1 >= ck && next_ckpt.compare_exchange_strong(ck, ck + 250000)) {
                std::lock_guard<std::mutex> lk(g_export_mu);
                auto now = std::chrono::steady_clock::now();
                double sec = std::chrono::duration<double>(now - t_start).count();
                bg::Board start;
                start.reset();
                float eq = g_net.eval_white(start);
                g_net.save_ckpt(ckpt_path, ck);
                export_header(g_net, out_path, ck);
                std::printf("  [CKPT] games=%d/%d  (%.0f games/s)  alpha=%.4f  start_eq=%+.3f\n",
                            ck, total_games, (ck - start_games) / sec, alpha, eq);
                std::fflush(stdout);
            }
        }
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < num_threads; ++t) threads.emplace_back(worker_fn, t);
    for (auto& th : threads) th.join();

    auto t_end = std::chrono::steady_clock::now();
    double sec = std::chrono::duration<double>(t_end - t_start).count();
    g_net.save_ckpt(ckpt_path, total_games);
    export_header(g_net, out_path, total_games);
    std::printf("Done! Trained %d games in %.1fs (%.0f games/s). Saved %s and %s\n",
                total_games, sec, (total_games - start_games) / sec, ckpt_path, out_path);
    return 0;
}
