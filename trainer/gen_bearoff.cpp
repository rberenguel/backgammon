// Generates an exact 1-sided 6-point, <=6-checker Backgammon bear-off table (924 positions)
// as a compact ~9.2 KB C++ header (backgammon/src/bg_bearoff.hpp).
// MIT License.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

constexpr int MAX_CHECKERS = 6;
constexpr int NUM_POINTS = 6;
constexpr int MAX_ROLLS = 10; // probability of bearing off in 0..9 rolls (index 9 = >=9)

// Combinatorial index of a 6-point position with <=6 checkers using stars-and-bars:
// C(n+k, k) where n = sum of checkers on points 1..6.
int comb(int n, int k) {
    if (k < 0 || k > n) return 0;
    int r = 1;
    for (int i = 1; i <= k; ++i) r = r * (n - k + i) / i;
    return r;
}

// Unique index in [0..923] for c[0..5] (checkers on points 1..6) with sum <= 6
int pos_to_id(const std::array<int, 6>& c) {
    int total = 0;
    for (int i = 0; i < 6; ++i) total += c[i];
    // Offset for all positions with fewer total checkers
    int id = 0;
    for (int s = 0; s < total; ++s) id += comb(s + 5, 5);

    // Lexicographical rank within fixed sum `total`
    int rem = total;
    for (int i = 0; i < 5; ++i) {
        for (int v = 0; v < c[i]; ++v) {
            id += comb((rem - v) + (4 - i), 4 - i);
        }
        rem -= c[i];
    }
    return id;
}

void gen_all(int idx, int rem, std::array<int, 6>& cur, std::vector<std::array<int, 6>>& out) {
    if (idx == 6) {
        out.push_back(cur);
        return;
    }
    for (int v = 0; v <= rem; ++v) {
        cur[idx] = v;
        gen_all(idx + 1, rem - v, cur, out);
    }
}

void gen_1sided_moves(const std::array<int, 6>& pos, const int* dice, int nDice, int depth,
                      std::vector<std::array<int, 6>>& results, int& maxDepth) {
    if (depth == nDice) {
        if (depth > maxDepth) { maxDepth = depth; results.clear(); }
        if (depth == maxDepth) results.push_back(pos);
        return;
    }
    int d = dice[depth];
    int highest = -1;
    for (int p = 5; p >= 0; --p) { if (pos[p] > 0) { highest = p; break; } }
    if (highest < 0) {
        if (depth > maxDepth) { maxDepth = depth; results.clear(); }
        if (depth == maxDepth) results.push_back(pos);
        return;
    }

    bool moved = false;
    for (int p = 0; p < 6; ++p) {
        if (pos[p] == 0) continue;
        int pt = p + 1;
        if (pt == d || (d > pt && p == highest)) {
            auto next = pos;
            next[p]--;
            moved = true;
            gen_1sided_moves(next, dice, nDice, depth + 1, results, maxDepth);
        } else if (pt > d) {
            auto next = pos;
            next[p]--;
            next[p - d]++;
            moved = true;
            gen_1sided_moves(next, dice, nDice, depth + 1, results, maxDepth);
        }
    }
    if (!moved) {
        if (depth > maxDepth) { maxDepth = depth; results.clear(); }
        if (depth == maxDepth) results.push_back(pos);
    }
}

} // namespace

int main(int argc, char** argv) {
    const char* out_path = (argc > 1) ? argv[1] : "backgammon/src/bg_bearoff.hpp";

    std::vector<std::array<int, 6>> positions;
    std::array<int, 6> cur{};
    gen_all(0, MAX_CHECKERS, cur, positions);

    // Sort by pos_to_id so positions[id] has id == pos_to_id(positions[id])
    std::vector<std::array<int, 6>> by_id(positions.size());
    for (const auto& p : positions) by_id[pos_to_id(p)] = p;
    const int N = static_cast<int>(by_id.size()); // 924

    // dist[id][k] = probability of bearing off in exactly k rolls (k = 0..9)
    std::vector<std::array<double, MAX_ROLLS>> dist(N);
    for (auto& d : dist) d.fill(0.0);
    dist[0][0] = 1.0; // 0 checkers -> 0 rolls!

    // Compute bottom-up by id (since every move strictly decreases checker count or pip sum -> strictly smaller id!)
    // Actually moving 6->5 keeps total checkers same, decreases c[5] and increases c[4]:
    // To guarantee topological order, sort by (total_checkers, total_pips)!
    std::vector<int> topo(N);
    for (int i = 0; i < N; ++i) topo[i] = i;
    std::sort(topo.begin(), topo.end(), [&](int a, int b) {
        int ca = 0, cb = 0, pa = 0, pb = 0;
        for (int i = 0; i < 6; ++i) {
            ca += by_id[a][i]; cb += by_id[b][i];
            pa += by_id[a][i] * (i + 1); pb += by_id[b][i] * (i + 1);
        }
        if (ca != cb) return ca < cb;
        return pa < pb;
    });

    auto expected_rolls = [&](const std::array<double, MAX_ROLLS>& d) {
        double e = 0.0;
        for (int k = 0; k < MAX_ROLLS; ++k) e += k * d[k];
        return e;
    };

    for (int id : topo) {
        if (id == 0) continue;
        const auto& pos = by_id[id];

        for (int d1 = 1; d1 <= 6; ++d1) {
            for (int d2 = 1; d2 <= 6; ++d2) {
                std::vector<std::array<int, 6>> res;
                int maxD = -1;
                if (d1 == d2) {
                    int dice[4] = {d1, d1, d1, d1};
                    gen_1sided_moves(pos, dice, 4, 0, res, maxD);
                } else {
                    int da[2] = {d1, d2};
                    gen_1sided_moves(pos, da, 2, 0, res, maxD);
                    int db[2] = {d2, d1};
                    gen_1sided_moves(pos, db, 2, 0, res, maxD);
                }

                // Pick the move minimizing expected remaining rolls
                int best_next = 0;
                double best_e = 1e9;
                for (const auto& np : res) {
                    int nid = pos_to_id(np);
                    double e = expected_rolls(dist[nid]);
                    if (e < best_e) { best_e = e; best_next = nid; }
                }

                for (int k = 0; k < MAX_ROLLS - 1; ++k) {
                    dist[id][k + 1] += dist[best_next][k] / 36.0;
                }
                dist[id][MAX_ROLLS - 1] += dist[best_next][MAX_ROLLS - 1] / 36.0;
            }
        }
    }

    FILE* fp = std::fopen(out_path, "w");
    if (!fp) { std::perror("fopen"); return 1; }

    std::fprintf(fp, "// Exact 1-sided 6-point, <=6-checker Backgammon bear-off table (924 positions, ~9.2 KB)\n");
    std::fprintf(fp, "// MIT License — generated by backgammon/trainer/gen_bearoff.cpp\n");
    std::fprintf(fp, "#pragma once\n#include <cstdint>\n\nnamespace bg {\n\n");
    std::fprintf(fp, "constexpr int BEAROFF_POSITIONS = %d;\n", N);
    std::fprintf(fp, "constexpr int BEAROFF_MAX_ROLLS = %d;\n\n", MAX_ROLLS);

    std::fprintf(fp, "inline int bearoff_comb(int n, int k) {\n");
    std::fprintf(fp, "    if (k < 0 || k > n) return 0;\n");
    std::fprintf(fp, "    int r = 1;\n");
    std::fprintf(fp, "    for (int i = 1; i <= k; ++i) r = r * (n - k + i) / i;\n");
    std::fprintf(fp, "    return r;\n");
    std::fprintf(fp, "}\n\n");

    std::fprintf(fp, "inline int bearoff_pos_id(const int c[6]) {\n");
    std::fprintf(fp, "    int total = c[0] + c[1] + c[2] + c[3] + c[4] + c[5];\n");
    std::fprintf(fp, "    if (total > 6) return -1;\n");
    std::fprintf(fp, "    int id = 0;\n");
    std::fprintf(fp, "    for (int s = 0; s < total; ++s) id += bearoff_comb(s + 5, 5);\n");
    std::fprintf(fp, "    int rem = total;\n");
    std::fprintf(fp, "    for (int i = 0; i < 5; ++i) {\n");
    std::fprintf(fp, "        for (int v = 0; v < c[i]; ++v) id += bearoff_comb((rem - v) + (4 - i), 4 - i);\n");
    std::fprintf(fp, "        rem -= c[i];\n");
    std::fprintf(fp, "    }\n");
    std::fprintf(fp, "    return id;\n");
    std::fprintf(fp, "}\n\n");

    // Store uint8_t probabilities scaled to 255 (~9.2 KB total in flash!)
    std::fprintf(fp, "constexpr uint8_t BEAROFF_DIST[BEAROFF_POSITIONS][BEAROFF_MAX_ROLLS] = {\n");
    for (int i = 0; i < N; ++i) {
        std::fprintf(fp, "  {");
        for (int k = 0; k < MAX_ROLLS; ++k) {
            int q = static_cast<int>(std::lround(dist[i][k] * 255.0));
            if (q < 0) q = 0;
            if (q > 255) q = 255;
            std::fprintf(fp, "%d%s", q, (k + 1 < MAX_ROLLS) ? "," : "");
        }
        std::fprintf(fp, "}%s\n", (i + 1 < N) ? "," : "");
    }
    std::fprintf(fp, "};\n\n");

    std::fprintf(fp, "// Exact win probability for side-to-move (id_me) vs opponent (id_opp) when both have <=6 checkers in home.\n");
    std::fprintf(fp, "inline float bearoff_win_prob(int id_me, int id_opp) {\n");
    std::fprintf(fp, "    if (id_me == 0) return 1.0f;\n");
    std::fprintf(fp, "    if (id_opp == 0) return 0.0f;\n");
    std::fprintf(fp, "    float win = 0.0f;\n");
    std::fprintf(fp, "    float opp_done = 0.0f;\n");
    std::fprintf(fp, "    for (int k = 1; k < BEAROFF_MAX_ROLLS; ++k) {\n");
    std::fprintf(fp, "        opp_done += static_cast<float>(BEAROFF_DIST[id_opp][k - 1]) / 255.0f;\n");
    std::fprintf(fp, "        float p_me = static_cast<float>(BEAROFF_DIST[id_me][k]) / 255.0f;\n");
    std::fprintf(fp, "        float opp_not_done = 1.0f - opp_done;\n");
    std::fprintf(fp, "        if (opp_not_done > 0.0f) win += p_me * opp_not_done;\n");
    std::fprintf(fp, "    }\n");
    std::fprintf(fp, "    return (win < 0.0f) ? 0.0f : (win > 1.0f ? 1.0f : win);\n");
    std::fprintf(fp, "}\n\n} // namespace bg\n");
    std::fclose(fp);
    std::printf("Generated %s (%d positions, %d bytes in flash)\n", out_path, N, N * MAX_ROLLS);
    return 0;
}
