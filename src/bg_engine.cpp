#include "bg_engine.hpp"
#include "bg_td_encode.hpp"
#include "bg_td_weights.hpp"

#include <cmath>
#include <cstring>

namespace bg {

namespace {

// 21 distinct unordered dice rolls with their probability weights (out of 36)
struct DiceRoll {
    uint8_t d1;
    uint8_t d2;
    uint8_t weight; // 1 for doubles, 2 for non-doubles
};

constexpr DiceRoll ALL_21_ROLLS[21] = {
    {1, 1, 1}, {2, 2, 1}, {3, 3, 1}, {4, 4, 1}, {5, 5, 1}, {6, 6, 1},
    {1, 2, 2}, {1, 3, 2}, {1, 4, 2}, {1, 5, 2}, {1, 6, 2},
    {2, 3, 2}, {2, 4, 2}, {2, 5, 2}, {2, 6, 2},
    {3, 4, 2}, {3, 5, 2}, {3, 6, 2},
    {4, 5, 2}, {4, 6, 2},
    {5, 6, 2}
};

inline uint32_t xorshift32(uint32_t& s) {
    if (s == 0) s = 0x9E3779B9u;
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

inline bool boards_equal(const Board& a, const Board& b) {
    return a.white_bar == b.white_bar &&
           a.black_bar == b.black_bar &&
           a.white_off == b.white_off &&
           a.black_off == b.black_off &&
           std::memcmp(a.points + 1, b.points + 1, 24) == 0;
}

// Helper: highest occupied point in home board (distance from bear-off, 1..6), or 0 if none
int highest_home_point(const Board& b, Player p) {
    if (p == WHITE) {
        for (int pt = 6; pt >= 1; --pt) {
            if (b.points[pt] > 0) return pt;
        }
    } else {
        for (int pt = 19; pt <= 24; ++pt) {
            if (b.points[pt] < 0) return 25 - pt;
        }
    }
    return 0;
}

// Count how many of the 36 dice rolls allow `attacker` to hit a blot at `target_pt`
int direct_shot_count(const Board& b, int target_pt, Player attacker) {
    // Check distances 1..6 for direct shots
    int hits = 0;
    const int dir = (attacker == WHITE) ? 1 : -1; // where attacker comes FROM relative to target_pt
    const uint8_t att_bar = (attacker == WHITE) ? b.white_bar : b.black_bar;

    // If attacker has checkers on the bar, they can ONLY hit in defender's home board via entry
    if (att_bar > 0) {
        int entry_dist = (attacker == WHITE) ? (25 - target_pt) : target_pt;
        if (entry_dist >= 1 && entry_dist <= 6) {
            return 11; // 11 out of 36 rolls contain a specific die
        }
        return 0;
    }

    // Track which single dice (1..6) can directly hit target_pt
    bool die_hits[7] = {false};
    for (int d = 1; d <= 6; ++d) {
        int src = target_pt + dir * d;
        if (src >= 1 && src <= 24) {
            if ((attacker == WHITE && b.points[src] > 0) ||
                (attacker == BLACK && b.points[src] < 0)) {
                die_hits[d] = true;
            }
        }
    }

    // Count combinations out of 36
    for (int d1 = 1; d1 <= 6; ++d1) {
        for (int d2 = 1; d2 <= 6; ++d2) {
            if (die_hits[d1] || die_hits[d2]) {
                hits++;
            } else if (d1 + d2 <= 12) {
                // Simple indirect 2-die shot check
                int src = target_pt + dir * (d1 + d2);
                if (src >= 1 && src <= 24 &&
                    ((attacker == WHITE && b.points[src] > 0) ||
                     (attacker == BLACK && b.points[src] < 0))) {
                    int mid1 = src - dir * d1;
                    int mid2 = src - dir * d2;
                    bool ok1 = (mid1 >= 1 && mid1 <= 24) &&
                               ((attacker == WHITE) ? (b.points[mid1] >= -1) : (b.points[mid1] <= 1));
                    bool ok2 = (mid2 >= 1 && mid2 <= 24) &&
                               ((attacker == WHITE) ? (b.points[mid2] >= -1) : (b.points[mid2] <= 1));
                    if (ok1 || ok2) hits++;
                }
            }
        }
    }
    return hits;
}

// Recursive DFS to generate all full-turn sequences
struct GenContext {
    Player p;
    int max_steps_found;
    int max_single_die_used;
    MoveList* out;
    SubMove cur_steps[4];
};

void add_candidate(GenContext& ctx, const Board& end_board, int num_steps) {
    if (num_steps < ctx.max_steps_found) return;

    int single_die = (num_steps == 1) ? ctx.cur_steps[0].die : 0;

    if (num_steps > ctx.max_steps_found) {
        ctx.max_steps_found = num_steps;
        ctx.max_single_die_used = single_die;
        ctx.out->count = 0;
    } else if (num_steps == 1 && single_die > ctx.max_single_die_used) {
        // Must use higher die if only one die can be played
        ctx.max_single_die_used = single_die;
        ctx.out->count = 0;
    } else if (num_steps == 1 && single_die < ctx.max_single_die_used) {
        return;
    }

    // Deduplicate by resulting board state
    for (int i = 0; i < ctx.out->count; ++i) {
        if (boards_equal(ctx.out->moves[i].result, end_board)) {
            return;
        }
    }

    if (ctx.out->count < MAX_LEGAL_MOVES) {
        MoveSeq& seq = ctx.out->moves[ctx.out->count++];
        seq.count = static_cast<uint8_t>(num_steps);
        for (int i = 0; i < num_steps; ++i) {
            seq.steps[i] = ctx.cur_steps[i];
        }
        seq.result = end_board;
        seq.result.turn = static_cast<int8_t>(opponent(ctx.p));
    }
}

void dfs_moves(GenContext& ctx, const Board& b, const int* dice, int dice_count, int depth, int min_from_for_doubles) {
    if (depth == dice_count) {
        add_candidate(ctx, b, depth);
        return;
    }

    const int d = dice[depth];
    const Player p = ctx.p;
    bool moved_any = false;

    const uint8_t my_bar = (p == WHITE) ? b.white_bar : b.black_bar;
    if (my_bar > 0) {
        int from = (p == WHITE) ? 25 : 0;
        int to = (p == WHITE) ? (25 - d) : d;
        Board next = b;
        uint8_t hit = 0;
        if (apply_submove(next, p, from, to, d, &hit)) {
            moved_any = true;
            ctx.cur_steps[depth] = {static_cast<int8_t>(from), static_cast<int8_t>(to), static_cast<uint8_t>(d), hit};
            dfs_moves(ctx, next, dice, dice_count, depth + 1, min_from_for_doubles);
        }
    } else {
        const bool can_bear_off = b.all_in_home(p);
        const int highest = can_bear_off ? highest_home_point(b, p) : 0;

        for (int pt = 1; pt <= 24; ++pt) {
            if (min_from_for_doubles > 0 && pt < min_from_for_doubles) continue;
            if ((p == WHITE && b.points[pt] <= 0) || (p == BLACK && b.points[pt] >= 0)) continue;

            int to = (p == WHITE) ? (pt - d) : (pt + d);
            if (p == WHITE && to <= 0) {
                if (!can_bear_off) continue;
                if (to < 0 && pt != highest) continue; // oversize bear-off only from highest point
                to = 0;
            } else if (p == BLACK && to >= 25) {
                if (!can_bear_off) continue;
                int dist = 25 - pt;
                if (d > dist && dist != highest) continue;
                to = 25;
            }

            Board next = b;
            uint8_t hit = 0;
            if (apply_submove(next, p, pt, to, d, &hit)) {
                moved_any = true;
                ctx.cur_steps[depth] = {static_cast<int8_t>(pt), static_cast<int8_t>(to), static_cast<uint8_t>(d), hit};
                int next_min = (min_from_for_doubles > 0) ? pt : 0;
                dfs_moves(ctx, next, dice, dice_count, depth + 1, next_min);
            }
        }
    }

    if (!moved_any && depth > 0) {
        add_candidate(ctx, b, depth);
    }
}

} // namespace

// ============================================================================
// Board
// ============================================================================

void Board::reset() {
    std::memset(points, 0, sizeof(points));
    // Standard Backgammon setup:
    // WHITE (positive, moves 24 -> 1): 2@24, 5@13, 3@8, 5@6
    points[24] =  2;
    points[13] =  5;
    points[8]  =  3;
    points[6]  =  5;

    // BLACK (negative, moves 1 -> 24): 2@1, 5@12, 3@17, 5@19
    points[1]  = -2;
    points[12] = -5;
    points[17] = -3;
    points[19] = -5;

    white_bar = 0;
    black_bar = 0;
    white_off = 0;
    black_off = 0;
    turn = WHITE;
    _pad = 0;
}

int Board::pip_count(Player p) const {
    int pips = 0;
    if (p == WHITE) {
        pips += white_bar * 25;
        for (int i = 1; i <= 24; ++i) {
            if (points[i] > 0) pips += points[i] * i;
        }
    } else {
        pips += black_bar * 25;
        for (int i = 1; i <= 24; ++i) {
            if (points[i] < 0) pips += (-points[i]) * (25 - i);
        }
    }
    return pips;
}

bool Board::all_in_home(Player p) const {
    if (p == WHITE) {
        if (white_bar > 0) return false;
        for (int i = 7; i <= 24; ++i) {
            if (points[i] > 0) return false;
        }
        return true;
    } else {
        if (black_bar > 0) return false;
        for (int i = 1; i <= 18; ++i) {
            if (points[i] < 0) return false;
        }
        return true;
    }
}

bool Board::is_pure_race() const {
    if (white_bar > 0 || black_bar > 0) return false;
    int max_white = 0;
    int min_black = 25;
    for (int i = 1; i <= 24; ++i) {
        if (points[i] > 0 && i > max_white) max_white = i;
        if (points[i] < 0 && i < min_black) min_black = i;
    }
    return max_white < min_black;
}

int Board::game_result() const {
    if (white_off >= 15) {
        if (black_off > 0) return 1;
        if (black_bar > 0) return 3;
        for (int i = 1; i <= 6; ++i) {
            if (points[i] < 0) return 3; // backgammon
        }
        return 2; // gammon
    }
    if (black_off >= 15) {
        if (white_off > 0) return -1;
        if (white_bar > 0) return -3;
        for (int i = 19; i <= 24; ++i) {
            if (points[i] > 0) return -3; // backgammon
        }
        return -2; // gammon
    }
    return 0;
}

// ============================================================================
// Move Application & Generation
// ============================================================================

bool apply_submove(Board& b, Player p, int from, int to, int die, uint8_t* out_hit) {
    if (out_hit) *out_hit = 0;

    if (p == WHITE) {
        if (from == 25) {
            if (b.white_bar == 0) return false;
            if (to != 25 - die || to < 19 || to > 24) return false;
            if (b.points[to] <= -2) return false;
            b.white_bar--;
            if (b.points[to] == -1) {
                b.points[to] = 1;
                b.black_bar++;
                if (out_hit) *out_hit = 1;
            } else {
                b.points[to]++;
            }
            return true;
        } else {
            if (b.white_bar > 0) return false;
            if (from < 1 || from > 24 || b.points[from] <= 0) return false;
            if (to == 0) {
                if (!b.all_in_home(WHITE)) return false;
                if (die > from && from != highest_home_point(b, WHITE)) return false;
                if (die < from) return false;
                b.points[from]--;
                b.white_off++;
                return true;
            } else {
                if (to != from - die || to < 1 || to > 24) return false;
                if (b.points[to] <= -2) return false;
                b.points[from]--;
                if (b.points[to] == -1) {
                    b.points[to] = 1;
                    b.black_bar++;
                    if (out_hit) *out_hit = 1;
                } else {
                    b.points[to]++;
                }
                return true;
            }
        }
    } else {
        if (from == 0) {
            if (b.black_bar == 0) return false;
            if (to != die || to < 1 || to > 6) return false;
            if (b.points[to] >= 2) return false;
            b.black_bar--;
            if (b.points[to] == 1) {
                b.points[to] = -1;
                b.white_bar++;
                if (out_hit) *out_hit = 1;
            } else {
                b.points[to]--;
            }
            return true;
        } else {
            if (b.black_bar > 0) return false;
            if (from < 1 || from > 24 || b.points[from] >= 0) return false;
            if (to == 25) {
                if (!b.all_in_home(BLACK)) return false;
                int dist = 25 - from;
                if (die > dist && dist != highest_home_point(b, BLACK)) return false;
                if (die < dist) return false;
                b.points[from]++;
                b.black_off++;
                return true;
            } else {
                if (to != from + die || to < 1 || to > 24) return false;
                if (b.points[to] >= 2) return false;
                b.points[from]++;
                if (b.points[to] == 1) {
                    b.points[to] = -1;
                    b.white_bar++;
                    if (out_hit) *out_hit = 1;
                } else {
                    b.points[to]--;
                }
                return true;
            }
        }
    }
}

void generate_legal_moves(const Board& board, int d1, int d2, MoveList& out) {
    out.count = 0;
    GenContext ctx{};
    ctx.p = static_cast<Player>(board.turn);
    ctx.max_steps_found = 0;
    ctx.max_single_die_used = 0;
    ctx.out = &out;

    if (d1 == d2) {
        int dice[4] = {d1, d1, d1, d1};
        // Note: if bar has checkers, min_from_for_doubles starts at 0 so bar entries happen first,
        // then we use 0 (deduplication handles permutation equivalence cleanly).
        dfs_moves(ctx, board, dice, 4, 0, 0);
    } else {
        int diceA[2] = {d1, d2};
        dfs_moves(ctx, board, diceA, 2, 0, 0);
        int diceB[2] = {d2, d1};
        dfs_moves(ctx, board, diceB, 2, 0, 0);
    }
}

// ============================================================================
// Position Evaluation — MIT TD-Gammon (198 -> 80 -> 5, int8 quantized in flash)
// ============================================================================

namespace {

inline float td_sigmoid(float x) {
    if (x < -15.0f) return 3.059e-7f;
    if (x >  15.0f) return 0.9999997f;
    return 1.0f / (1.0f + std::exp(-x));
}

} // namespace

float evaluate_board(const Board& b, Player perspective) {
    int res = b.game_result();
    if (res != 0) {
        return static_cast<float>(res * static_cast<int>(perspective));
    }

    SparseFeatures feat;
    td_encode_board(b, feat);

    float acc[TD_HID];
    for (int j = 0; j < TD_HID; ++j) acc[j] = TD_B1[j];

    for (int i = 0; i < feat.count; ++i) {
        if (feat.idx[i] >= TD_IN) continue;
        const float vs = feat.val[i] * TD_W1_SCALE;
        const int8_t* row = TD_W1[feat.idx[i]];
        for (int j = 0; j < TD_HID; ++j) {
            acc[j] += vs * static_cast<float>(row[j]);
        }
    }

    float h[TD_HID];
    for (int j = 0; j < TD_HID; ++j) h[j] = td_sigmoid(acc[j]);

    float y[TD_OUT];
    for (int o = 0; o < TD_OUT; ++o) {
        float sum = TD_B2[o];
        for (int j = 0; j < TD_HID; ++j) sum += h[j] * TD_W2[j][o];
        y[o] = td_sigmoid(sum);
    }

    float eq_white = (2.0f * y[0] - 1.0f) + (y[1] - y[3]) + (y[2] - y[4]);
    return eq_white * static_cast<float>(perspective);
}

// ============================================================================
// Expectiminimax Search (0-ply, 1-ply, 2-ply)
// ============================================================================

namespace {

// 1-ply expectimax: given `after_my_move` (where it is now opponent's turn),
// average over all 21 opponent dice rolls, assuming opponent picks their best 0-ply reply.
// Uses static scratch MoveList to stay well under ESP32's 8 KB task stack!
float expectimax_1ply(const Board& after_my_move, Player my_color, uint32_t& evals_done) {
    int res = after_my_move.game_result();
    if (res != 0) {
        evals_done++;
        return static_cast<float>(res * static_cast<int>(my_color));
    }

    float weighted_sum = 0.0f;
    static MoveList opp_moves;

    for (int r = 0; r < 21; ++r) {
        const DiceRoll& dr = ALL_21_ROLLS[r];
        generate_legal_moves(after_my_move, dr.d1, dr.d2, opp_moves);

        float opp_best_for_me = 1e9f; // opponent minimizes `my_color`'s equity
        if (opp_moves.count == 0) {
            Board passed = after_my_move;
            passed.turn = static_cast<int8_t>(my_color);
            opp_best_for_me = evaluate_board(passed, my_color);
            evals_done++;
        } else {
            for (int i = 0; i < opp_moves.count; ++i) {
                float eq = evaluate_board(opp_moves.moves[i].result, my_color);
                evals_done++;
                if (eq < opp_best_for_me) {
                    opp_best_for_me = eq;
                }
            }
        }
        weighted_sum += opp_best_for_me * static_cast<float>(dr.weight);
    }

    return weighted_sum / 36.0f;
}

// 2-ply expectimax: after our move -> 21 opponent rolls -> opponent picks best 1-ply reply (filtered to top-3 0-ply).
float expectimax_2ply(const Board& after_my_move, Player my_color, uint32_t& evals_done) {
    int res = after_my_move.game_result();
    if (res != 0) {
        evals_done++;
        return static_cast<float>(res * static_cast<int>(my_color));
    }

    float weighted_sum = 0.0f;
    static MoveList opp_moves;

    for (int r = 0; r < 21; ++r) {
        const DiceRoll& dr = ALL_21_ROLLS[r];
        generate_legal_moves(after_my_move, dr.d1, dr.d2, opp_moves);

        if (opp_moves.count == 0) {
            Board passed = after_my_move;
            passed.turn = static_cast<int8_t>(my_color);
            // Our turn next: 1-ply from opponent's perspective = -expectimax_1ply
            float eq = -expectimax_1ply(passed, opponent(my_color), evals_done);
            weighted_sum += eq * static_cast<float>(dr.weight);
            continue;
        }

        // Pre-filter opponent's top 3 replies with 0-ply to keep 2-ply super fast
        constexpr int K = 3;
        int top_idx[K];
        float top_sc[K];
        int top_n = 0;
        for (int i = 0; i < opp_moves.count; ++i) {
            float eq = evaluate_board(opp_moves.moves[i].result, my_color);
            evals_done++;
            int pos = top_n;
            while (pos > 0 && eq < top_sc[pos - 1]) {
                if (pos < K) {
                    top_sc[pos] = top_sc[pos - 1];
                    top_idx[pos] = top_idx[pos - 1];
                }
                pos--;
            }
            if (pos < K) {
                top_sc[pos] = eq;
                top_idx[pos] = i;
                if (top_n < K) top_n++;
            }
        }

        float opp_best_for_me = 1e9f;
        for (int k = 0; k < top_n; ++k) {
            // Opponent wants to maximize opponent's equity = minimize my_color's equity
            float my_eq = -expectimax_1ply(opp_moves.moves[top_idx[k]].result, opponent(my_color), evals_done);
            if (my_eq < opp_best_for_me) {
                opp_best_for_me = my_eq;
            }
        }
        weighted_sum += opp_best_for_me * static_cast<float>(dr.weight);
    }

    return weighted_sum / 36.0f;
}

} // namespace

SearchStats search_best_move(const Board& board, const MoveList& legal, int level, uint32_t seed) {
    SearchStats stats{};
    stats.best_move_index = -1;
    stats.best_equity = 0.0f;
    stats.evals_done = 0;
    stats.top_count = 0;

    if (legal.count == 0) return stats;
    if (legal.count == 1) {
        Player me = static_cast<Player>(board.turn);
        float eq = evaluate_board(legal.moves[0].result, me);
        stats.best_move_index = 0;
        stats.best_equity = eq;
        stats.evals_done = 1;
        stats.top_count = 1;
        stats.top_moves[0] = {0, eq};
        return stats;
    }

    const Player me = static_cast<Player>(board.turn);
    uint32_t rng = seed ? seed : 1u;

    // Step 1: 0-ply evaluation of all legal moves (static scratch to keep stack tiny on ESP32)
    static float eq0[MAX_LEGAL_MOVES];
    static int order[MAX_LEGAL_MOVES];
    static float final_eq[MAX_LEGAL_MOVES];
    for (int i = 0; i < legal.count; ++i) {
        eq0[i] = evaluate_board(legal.moves[i].result, me);
        stats.evals_done++;
        order[i] = i;
    }

    // Simple insertion sort descending by 0-ply equity
    for (int i = 1; i < legal.count; ++i) {
        int key = order[i];
        float key_eq = eq0[key];
        int j = i - 1;
        while (j >= 0 && eq0[order[j]] < key_eq) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }

    for (int i = 0; i < legal.count; ++i) final_eq[i] = eq0[i];

    if (level <= 1) {
        // Level 1 (Novice): add Gaussian-like noise to 0-ply
        for (int i = 0; i < legal.count; ++i) {
            float n1 = static_cast<float>(xorshift32(rng) & 0xFFFFu) / 65536.0f;
            float n2 = static_cast<float>(xorshift32(rng) & 0xFFFFu) / 65536.0f;
            final_eq[i] += (n1 + n2 - 1.0f) * 0.45f;
        }
    } else if (level == 2) {
        // Level 2 (Casual): pure 0-ply greedy (already in final_eq)
    } else if (level == 3) {
        // Level 3 (Club / ESP32): 1-ply expectimax over top-8 0-ply candidates
        int limit = (legal.count < 8) ? legal.count : 8;
        for (int k = 0; k < limit; ++k) {
            int idx = order[k];
            final_eq[idx] = expectimax_1ply(legal.moves[idx].result, me, stats.evals_done);
        }
        // Keep unsearched moves below searched ones
        for (int k = limit; k < legal.count; ++k) {
            final_eq[order[k]] = -10.0f + eq0[order[k]];
        }
    } else if (level == 4) {
        // Level 4 (Strong / Browser): Full 1-ply expectimax over all legal moves (up to 32)
        int limit = (legal.count < 32) ? legal.count : 32;
        for (int k = 0; k < limit; ++k) {
            int idx = order[k];
            final_eq[idx] = expectimax_1ply(legal.moves[idx].result, me, stats.evals_done);
        }
        for (int k = limit; k < legal.count; ++k) {
            final_eq[order[k]] = -10.0f + eq0[order[k]];
        }
    } else {
        // Level 5 (Expert / WASM): 1-ply over top-16, then 2-ply refine over top-4!
        int limit1 = (legal.count < 16) ? legal.count : 16;
        for (int k = 0; k < limit1; ++k) {
            int idx = order[k];
            final_eq[idx] = expectimax_1ply(legal.moves[idx].result, me, stats.evals_done);
        }
        // Re-sort top limit1 by 1-ply equity
        for (int i = 1; i < limit1; ++i) {
            int key = order[i];
            float key_eq = final_eq[key];
            int j = i - 1;
            while (j >= 0 && final_eq[order[j]] < key_eq) {
                order[j + 1] = order[j];
                j--;
            }
            order[j + 1] = key;
        }
        int limit2 = (limit1 < 4) ? limit1 : 4;
        for (int k = 0; k < limit2; ++k) {
            int idx = order[k];
            final_eq[idx] = expectimax_2ply(legal.moves[idx].result, me, stats.evals_done);
        }
        for (int k = limit1; k < legal.count; ++k) {
            final_eq[order[k]] = -10.0f + eq0[order[k]];
        }
    }

    // Re-sort all moves by final_eq descending
    for (int i = 1; i < legal.count; ++i) {
        int key = order[i];
        float key_eq = final_eq[key];
        int j = i - 1;
        while (j >= 0 && final_eq[order[j]] < key_eq) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }

    stats.best_move_index = order[0];
    stats.best_equity = final_eq[order[0]];
    stats.top_count = (legal.count < 5) ? legal.count : 5;
    for (int i = 0; i < stats.top_count; ++i) {
        stats.top_moves[i] = {order[i], final_eq[order[i]]};
    }

    return stats;
}

// ============================================================================
// Doubling Cube & Match Play (with Crawford Rule)
// ============================================================================

void MatchState::reset_match(int target) {
    target_points = target;
    white_score = 0;
    black_score = 0;
    crawford_used = false;
    is_crawford_game = false;
    start_next_game();
}

void MatchState::start_next_game() {
    cube_value = 1;
    cube_owner = 0;
    is_crawford_game = false;
    if (target_points > 1 && !crawford_used) {
        bool w_away1 = (white_score == target_points - 1);
        bool b_away1 = (black_score == target_points - 1);
        if (w_away1 != b_away1) {
            is_crawford_game = true;
            crawford_used = true;
        }
    }
}

bool MatchState::can_double(Player p) const {
    if (is_crawford_game) return false;
    if (cube_value >= 64) return false;
    if (cube_owner != 0 && cube_owner != static_cast<int8_t>(p)) return false;
    if (target_points > 0) {
        int my_score = (p == WHITE) ? white_score : black_score;
        int opp_score = (p == WHITE) ? black_score : white_score;
        if (my_score >= target_points || opp_score >= target_points) return false;
        // Dead cube check: if current cube already wins the match for doubler, doubling is pointless
        if (my_score + cube_value >= target_points) return false;
    }
    return true;
}

void MatchState::apply_double_accepted(Player doubler) {
    cube_value *= 2;
    cube_owner = static_cast<int8_t>(opponent(doubler));
}

int MatchState::record_game_win(Player winner, int points) {
    if (winner == WHITE) white_score += points;
    else black_score += points;

    if (target_points > 0) {
        if (white_score >= target_points) return 1;
        if (black_score >= target_points) return -1;
    }
    return 0;
}

CubeDecision evaluate_cube_decision(const Board& board, const MatchState& match, Player doubler) {
    CubeDecision dec{};
    dec.cubeless_equity = evaluate_board(board, doubler);
    dec.should_double = false;
    dec.opp_should_take = true;
    dec.too_good = false;

    if (!match.can_double(doubler)) {
        return dec;
    }

    const bool race = board.is_pure_race();

    // Base money-game thresholds (in cubeless equity [-2.2 .. +2.2], where 0.50 ≈ 75% win rate):
    //   Contact positions have higher volatility -> double slightly earlier & take slightly deeper.
    //   Pure races have lower volatility -> double around ~71% (eq 0.42), drop past ~76% (eq 0.54).
    float double_thresh = race ? 0.42f : 0.36f;
    float pass_thresh   = race ? 0.54f : 0.60f;
    float too_good_thresh = 1.15f;

    // Match score adjustments (Janowski-style)
    if (match.target_points > 0) {
        int my_away  = match.target_points - ((doubler == WHITE) ? match.white_score : match.black_score);
        int opp_away = match.target_points - ((doubler == WHITE) ? match.black_score : match.white_score);

        // Trailing in the match -> double more aggressively
        if (my_away > opp_away) {
            double_thresh -= 0.08f;
        }
        // Leading in the match -> double more conservatively, opponent takes more aggressively
        if (my_away < opp_away) {
            double_thresh += 0.06f;
            pass_thresh += 0.06f;
        }
        // Post-Crawford trailer (opp_away == 1): free drop doesn't exist, trailer doubles ASAP
        if (opp_away == 1 && my_away > 1) {
            double_thresh = -0.15f;
        }
        // If accepting the double puts opponent at/past match win, never "too good"
        if (match.cube_value * 2 >= my_away) {
            too_good_thresh = 99.0f;
        }
    }

    dec.opp_should_take = (dec.cubeless_equity <= pass_thresh);
    dec.too_good = (!dec.opp_should_take && dec.cubeless_equity >= too_good_thresh);
    dec.should_double = (dec.cubeless_equity >= double_thresh) && !dec.too_good;
    return dec;
}

} // namespace bg
