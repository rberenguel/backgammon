// Clean-room MIT TD-Gammon v2 (Dual Contact + Race Networks + Exact 6-Checker Bear-Off Oracle)
// Side-to-move symmetric TD(lambda=0.7) trainer with 8-thread Hogwild self-play.
//
// Compile (Apple Silicon):
//   clang++ -O3 -ffast-math -std=c++17 -pthread -mcpu=native \
//     backgammon/trainer/train_td_v2.cpp backgammon/src/bg_engine.cpp \
//     -Ibackgammon/src -o /tmp/train_td_v2
//
// Usage:
//   /tmp/train_td_v2 <total_games> <threads> <header_out> <ckpt_bin> [resume:0|1]

#include "bg_engine.hpp"
#include "bg_td_encode_v2.hpp"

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

constexpr int C_IN = bg::TD2_CONTACT_IN; // 220
constexpr int R_IN = bg::TD2_RACE_IN;    // 204
constexpr int HID  = bg::TD2_HID;        // 128
constexpr int OUT  = bg::TD2_OUT;        // 5

inline float sigmoid(float x) {
    if (x < -15.0f) return 3.059e-7f;
    if (x >  15.0f) return 0.9999997f;
    return 1.0f / (1.0f + std::exp(-x));
}

inline float equity_on_roll(const float y[OUT]) {
    return (2.0f * y[0] - 1.0f) + (y[1] - y[3]) + (y[2] - y[4]);
}

template <int N_IN>
struct MlpNet {
    alignas(16) float w1[N_IN][HID];
    alignas(16) float b1[HID];
    alignas(16) float w2[HID][OUT];
    alignas(16) float b2[OUT];

    void init(uint32_t seed) {
        auto next_f = [&]() -> float {
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
            return (static_cast<float>(seed & 0xFFFFu) / 32768.0f) - 1.0f;
        };
        for (int i = 0; i < N_IN; ++i)
            for (int j = 0; j < HID; ++j)
                w1[i][j] = next_f() * 0.08f;
        for (int j = 0; j < HID; ++j) {
            b1[j] = next_f() * 0.08f;
            for (int o = 0; o < OUT; ++o) w2[j][o] = next_f() * 0.08f;
        }
        for (int o = 0; o < OUT; ++o) b2[o] = 0.0f;
    }

    void forward(const bg::SparseFeatV2& in, float h[HID], float y[OUT]) const {
        alignas(16) float acc[HID];
        for (int j = 0; j < HID; ++j) acc[j] = b1[j];
        for (int k = 0; k < in.count; ++k) {
            const float v = in.val[k];
            const float* row = w1[in.idx[k]];
            for (int j = 0; j < HID; ++j) acc[j] += v * row[j];
        }
        for (int j = 0; j < HID; ++j) h[j] = sigmoid(acc[j]);

        for (int o = 0; o < OUT; ++o) {
            float sum = b2[o];
            for (int j = 0; j < HID; ++j) sum += h[j] * w2[j][o];
            y[o] = sigmoid(sum);
        }
    }
};

struct DualNet {
    MlpNet<C_IN> contact;
    MlpNet<R_IN> race;

    void init(uint32_t seed) {
        contact.init(seed);
        race.init(seed ^ 0xA5A55A5Au);
    }

    bool save_ckpt(const char* path, int games) const {
        FILE* fp = std::fopen(path, "wb");
        if (!fp) return false;
        int hdr[5] = {2, C_IN, R_IN, HID, games};
        std::fwrite(hdr, sizeof(int), 5, fp);
        std::fwrite(&contact, sizeof(contact), 1, fp);
        std::fwrite(&race, sizeof(race), 1, fp);
        std::fclose(fp);
        return true;
    }

    bool load_ckpt(const char* path, int& games) {
        FILE* fp = std::fopen(path, "rb");
        if (!fp) return false;
        int hdr[5] = {0};
        if (std::fread(hdr, sizeof(int), 5, fp) != 5 ||
            hdr[0] != 2 || hdr[1] != C_IN || hdr[2] != R_IN || hdr[3] != HID) {
            std::fclose(fp);
            return false;
        }
        games = hdr[4];
        bool ok = (std::fread(&contact, sizeof(contact), 1, fp) == 1 &&
                   std::fread(&race, sizeof(race), 1, fp) == 1);
        std::fclose(fp);
        return ok;
    }

    // Evaluates board from player-on-roll's perspective (uses exact bearoff -> race -> contact)
    void eval_probs_on_roll(const bg::Board& b, float y[OUT]) const {
        int res = b.game_result();
        if (res != 0) {
            int my_res = res * static_cast<int>(b.turn);
            y[0] = (my_res > 0) ? 1.0f : 0.0f;
            y[1] = (my_res >= 2) ? 1.0f : 0.0f;
            y[2] = (my_res >= 3) ? 1.0f : 0.0f;
            y[3] = (my_res <= -2) ? 1.0f : 0.0f;
            y[4] = (my_res <= -3) ? 1.0f : 0.0f;
            return;
        }
        float bo_eq = 0.0f;
        if (bg::try_exact_bearoff(b, static_cast<bg::Player>(b.turn), bo_eq)) {
            y[0] = 0.5f * (bo_eq + 1.0f);
            y[1] = y[2] = y[3] = y[4] = 0.0f; // both have >=9 borne off -> gammons impossible
            return;
        }
        bg::SparseFeatV2 feat;
        float h[HID];
        if (b.is_pure_race()) {
            bg::td2_encode_race(b, feat);
            race.forward(feat, h, y);
        } else {
            bg::td2_encode_contact(b, feat);
            contact.forward(feat, h, y);
        }
    }

    float eval_eq_on_roll(const bg::Board& b) const {
        float y[OUT];
        eval_probs_on_roll(b, y);
        return equity_on_roll(y);
    }
};

DualNet g_net;
std::mutex g_export_mu;

template <int N_IN>
void write_net_arrays(FILE* fp, const MlpNet<N_IN>& net, const char* prefix) {
    float row_scale[N_IN];
    for (int i = 0; i < N_IN; ++i) {
        float max_abs = 1e-6f;
        for (int j = 0; j < HID; ++j)
            max_abs = std::max(max_abs, std::abs(net.w1[i][j]));
        row_scale[i] = max_abs / 127.0f;
    }

    std::fprintf(fp, "constexpr float %s_W1_SCALE[%d] = {\n  ", prefix, N_IN);
    for (int i = 0; i < N_IN; ++i)
        std::fprintf(fp, "%.7gf%s", row_scale[i], (i + 1 < N_IN) ? ((i % 8 == 7) ? ",\n  " : ",") : "");
    std::fprintf(fp, "\n};\n\n");

    std::fprintf(fp, "alignas(4) constexpr int8_t %s_W1[%d][%d] = {\n", prefix, N_IN, HID);
    for (int i = 0; i < N_IN; ++i) {
        std::fprintf(fp, "  {");
        for (int j = 0; j < HID; ++j) {
            int q = static_cast<int>(std::lround(net.w1[i][j] / row_scale[i]));
            if (q < -127) q = -127;
            if (q >  127) q =  127;
            std::fprintf(fp, "%d%s", q, (j + 1 < HID) ? "," : "");
        }
        std::fprintf(fp, "}%s\n", (i + 1 < N_IN) ? "," : "");
    }
    std::fprintf(fp, "};\n\n");

    std::fprintf(fp, "constexpr float %s_B1[%d] = {\n  ", prefix, HID);
    for (int j = 0; j < HID; ++j)
        std::fprintf(fp, "%.6gf%s", net.b1[j], (j + 1 < HID) ? ((j % 8 == 7) ? ",\n  " : ",") : "");
    std::fprintf(fp, "\n};\n\n");

    std::fprintf(fp, "constexpr float %s_W2[%d][%d] = {\n", prefix, HID, OUT);
    for (int j = 0; j < HID; ++j) {
        std::fprintf(fp, "  {");
        for (int o = 0; o < OUT; ++o)
            std::fprintf(fp, "%.6gf%s", net.w2[j][o], (o + 1 < OUT) ? "," : "");
        std::fprintf(fp, "}%s\n", (j + 1 < HID) ? "," : "");
    }
    std::fprintf(fp, "};\n\n");

    std::fprintf(fp, "constexpr float %s_B2[%d] = {", prefix, OUT);
    for (int o = 0; o < OUT; ++o)
        std::fprintf(fp, "%.6gf%s", net.b2[o], (o + 1 < OUT) ? "," : "");
    std::fprintf(fp, "};\n\n");
}

void export_header_v2(const DualNet& net, const char* path, int total_games) {
    char tmp_path[512];
    std::snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    FILE* fp = std::fopen(tmp_path, "w");
    if (!fp) { std::perror("fopen"); return; }

    std::fprintf(fp, "// Auto-generated MIT-licensed TD-Gammon v2 Dual-Net weights (%d self-play games)\n", total_games);
    std::fprintf(fp, "// Side-to-move symmetric Contact (220->128->5) + Race (204->128->5) in int8 (~55 KB)\n");
    std::fprintf(fp, "#pragma once\n#include <cstdint>\n\nnamespace bg {\n\n");
    write_net_arrays<C_IN>(fp, net.contact, "TD2_C");
    write_net_arrays<R_IN>(fp, net.race, "TD2_R");
    std::fprintf(fp, "} // namespace bg\n");
    std::fclose(fp);
    std::rename(tmp_path, path);
}

template <int N_IN>
struct TraceBuf {
    alignas(16) float e_w1[OUT][N_IN][HID];
    alignas(16) float e_b1[OUT][HID];
    alignas(16) float e_w2[OUT][HID];
    float e_b2[OUT];

    void zero() {
        std::memset(e_w1, 0, sizeof(e_w1));
        std::memset(e_b1, 0, sizeof(e_b1));
        std::memset(e_w2, 0, sizeof(e_w2));
        std::memset(e_b2, 0, sizeof(e_b2));
    }

    // Perspective-flipped TD(lambda) decay when turn flips between consecutive plies:
    //   output 0 (pWin) flips sign (-lambda)
    //   outputs 1 <-> 3 (pWinG <-> pLoseG) swap with +lambda
    //   outputs 2 <-> 4 (pWinBG <-> pLoseBG) swap with +lambda
    void flip_and_decay(float lambda) {
        e_b2[0] = -lambda * e_b2[0];
        float tb13 = e_b2[1]; e_b2[1] = lambda * e_b2[3]; e_b2[3] = lambda * tb13;
        float tb24 = e_b2[2]; e_b2[2] = lambda * e_b2[4]; e_b2[4] = lambda * tb24;

        for (int j = 0; j < HID; ++j) {
            e_w2[0][j] = -lambda * e_w2[0][j];
            float t13 = e_w2[1][j]; e_w2[1][j] = lambda * e_w2[3][j]; e_w2[3][j] = lambda * t13;
            float t24 = e_w2[2][j]; e_w2[2][j] = lambda * e_w2[4][j]; e_w2[4][j] = lambda * t24;

            e_b1[0][j] = -lambda * e_b1[0][j];
            float b13 = e_b1[1][j]; e_b1[1][j] = lambda * e_b1[3][j]; e_b1[3][j] = lambda * b13;
            float b24 = e_b1[2][j]; e_b1[2][j] = lambda * e_b1[4][j]; e_b1[4][j] = lambda * b24;
        }

        for (int i = 0; i < N_IN; ++i) {
            float* r0 = e_w1[0][i];
            float* r1 = e_w1[1][i];
            float* r2 = e_w1[2][i];
            float* r3 = e_w1[3][i];
            float* r4 = e_w1[4][i];
            for (int j = 0; j < HID; ++j) {
                r0[j] = -lambda * r0[j];
                float v1 = r1[j]; r1[j] = lambda * r3[j]; r3[j] = lambda * v1;
                float v2 = r2[j]; r2[j] = lambda * r4[j]; r4[j] = lambda * v2;
            }
        }
    }

    void add_grad(const MlpNet<N_IN>& net, const bg::SparseFeatV2& in, const float h[HID], const float y[OUT]) {
        for (int o = 0; o < OUT; ++o) {
            float dy = y[o] * (1.0f - y[o]);
            e_b2[o] += dy;
            for (int j = 0; j < HID; ++j) {
                e_w2[o][j] += dy * h[j];
                float dh = dy * net.w2[j][o] * h[j] * (1.0f - h[j]);
                e_b1[o][j] += dh;
                for (int k = 0; k < in.count; ++k) {
                    e_w1[o][in.idx[k]][j] += dh * in.val[k];
                }
            }
        }
    }

    void apply_update(MlpNet<N_IN>& net, const float delta[OUT], float alpha) const {
        for (int o = 0; o < OUT; ++o) {
            float err = alpha * delta[o];
            if (std::abs(err) < 1e-7f) continue;
            net.b2[o] += err * e_b2[o];
            for (int j = 0; j < HID; ++j) {
                net.w2[j][o] += err * e_w2[o][j];
                net.b1[j]    += err * e_b1[o][j];
            }
            for (int i = 0; i < N_IN; ++i) {
                float* wrow = net.w1[i];
                const float* erow = e_w1[o][i];
                for (int j = 0; j < HID; ++j) wrow[j] += err * erow[j];
            }
        }
    }
};

struct WorkerV2 {
    TraceBuf<C_IN> tr_c;
    TraceBuf<R_IN> tr_r;
    bg::MoveList legal;
};

} // namespace

int main(int argc, char** argv) {
    int total_games = (argc > 1) ? std::atoi(argv[1]) : 10000000;
    int num_threads = (argc > 2) ? std::atoi(argv[2]) : 8;
    const char* out_path = (argc > 3) ? argv[3] : "backgammon/src/bg_td_weights_v2.hpp";
    const char* ckpt_path = (argc > 4) ? argv[4] : "backgammon/trainer/td_v2_ckpt.bin";
    bool resume = (argc > 5) ? (std::atoi(argv[5]) != 0) : false;

    int start_games = 0;
    if (resume && g_net.load_ckpt(ckpt_path, start_games)) {
        std::printf("Resumed v2 checkpoint %s at %d games!\n", ckpt_path, start_games);
    } else {
        g_net.init(0x2026B677u);
        std::printf("Starting MIT TD-Gammon v2 (Contact 220->128 + Race 204->128 + BearOff) for %d games on %d threads...\n",
                    total_games, num_threads);
    }
    std::fflush(stdout);

    const int ckpt_interval = (total_games >= 1000000) ? 500000 : 25000;
    std::atomic<int> games_done{start_games};
    std::atomic<int> next_ckpt{((start_games / ckpt_interval) + 1) * ckpt_interval};
    auto t_start = std::chrono::steady_clock::now();

    auto worker_fn = [&](int tid) {
        auto st = std::make_unique<WorkerV2>();
        uint32_t rng = 0x9E3779B9u ^ static_cast<uint32_t>(tid * 2654435761u + 31u + start_games);
        auto next_die = [&]() -> int {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            return 1 + static_cast<int>(rng % 6u);
        };

        constexpr float LAMBDA = 0.7f;

        while (true) {
            int g = games_done.fetch_add(1, std::memory_order_relaxed);
            if (g >= total_games) break;

            float progress = static_cast<float>(g) / static_cast<float>(total_games);
            float alpha = 0.003f + 0.077f * 0.5f * (1.0f + std::cos(3.14159265f * progress));

            st->tr_c.zero();
            st->tr_r.zero();

            bg::Board b;
            b.reset();
            b.turn = (g % 2 == 0) ? bg::WHITE : bg::BLACK;

            bool prev_is_race = false;
            bg::SparseFeatV2 in_prev;
            float h_prev[HID], y_prev[OUT];
            bg::td2_encode_contact(b, in_prev);
            g_net.contact.forward(in_prev, h_prev, y_prev);

            int plies = 0;
            while (plies < 400) {
                int d1 = next_die();
                int d2 = next_die();
                if (plies == 0) while (d2 == d1) d2 = next_die();

                bg::generate_legal_moves(b, d1, d2, st->legal);
                if (st->legal.count == 0) {
                    b.turn = static_cast<int8_t>(bg::opponent(static_cast<bg::Player>(b.turn)));
                } else {
                    // Resulting boards have turn flipped to opponent, so mover's equity = -eval_eq_on_roll(res)
                    int best_i = 0;
                    float best_eq = -1e9f;
                    for (int i = 0; i < st->legal.count; ++i) {
                        float eq = -g_net.eval_eq_on_roll(st->legal.moves[i].result);
                        if (eq > best_eq) { best_eq = eq; best_i = i; }
                    }
                    b = st->legal.moves[best_i].result;
                }

                // Evaluate new state `b` from the NEW player-on-roll's perspective
                int res = b.game_result();
                float bo_eq = 0.0f;
                bool is_exact_bo = (res == 0) && bg::try_exact_bearoff(b, static_cast<bg::Player>(b.turn), bo_eq);
                bool cur_is_race = (res == 0 && !is_exact_bo && b.is_pure_race());

                float y_cur[OUT], h_cur[HID];
                bg::SparseFeatV2 in_cur;

                if (res != 0 || is_exact_bo) {
                    g_net.eval_probs_on_roll(b, y_cur);
                } else if (cur_is_race) {
                    bg::td2_encode_race(b, in_cur);
                    g_net.race.forward(in_cur, h_cur, y_cur);
                } else {
                    bg::td2_encode_contact(b, in_cur);
                    g_net.contact.forward(in_cur, h_cur, y_cur);
                }

                // Target for prev_state (whose player is OPPONENT of `b.turn`): flip y_cur!
                float target_prev[OUT] = {
                    1.0f - y_cur[0],
                    y_cur[3],
                    y_cur[4],
                    y_cur[1],
                    y_cur[2]
                };
                float delta[OUT];
                for (int o = 0; o < OUT; ++o) delta[o] = target_prev[o] - y_prev[o];

                if (!prev_is_race) {
                    st->tr_c.add_grad(g_net.contact, in_prev, h_prev, y_prev);
                    st->tr_c.apply_update(g_net.contact, delta, alpha);
                    if (cur_is_race || res != 0 || is_exact_bo) {
                        st->tr_c.zero(); // transitioned out of Contact!
                    } else {
                        st->tr_c.flip_and_decay(LAMBDA);
                    }
                } else {
                    st->tr_r.add_grad(g_net.race, in_prev, h_prev, y_prev);
                    st->tr_r.apply_update(g_net.race, delta, alpha);
                    if (res != 0 || is_exact_bo) {
                        st->tr_r.zero();
                    } else {
                        st->tr_r.flip_and_decay(LAMBDA);
                    }
                }

                // Exact bear-off table is PR 0.0 oracle — no need to play out noisy last 6 checkers!
                if (res != 0 || is_exact_bo) break;

                prev_is_race = cur_is_race;
                in_prev = in_cur;
                std::memcpy(h_prev, h_cur, sizeof(h_cur));
                std::memcpy(y_prev, y_cur, sizeof(y_cur));
                plies++;
            }

            int ck = next_ckpt.load(std::memory_order_relaxed);
            if (g + 1 >= ck && next_ckpt.compare_exchange_strong(ck, ck + ckpt_interval)) {
                std::lock_guard<std::mutex> lk(g_export_mu);
                auto now = std::chrono::steady_clock::now();
                double sec = std::chrono::duration<double>(now - t_start).count();
                bg::Board start;
                start.reset();
                float eq = g_net.eval_eq_on_roll(start);
                g_net.save_ckpt(ckpt_path, ck);
                export_header_v2(g_net, out_path, ck);
                std::printf("  [CKPT v2] games=%d/%d  (%.0f games/s)  alpha=%.4f  start_eq=%+.3f\n",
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
    export_header_v2(g_net, out_path, total_games);
    std::printf("Done! Trained %d games in %.1fs (%.0f games/s). Saved %s\n",
                total_games, sec, (total_games - start_games) / sec, out_path);
    return 0;
}
