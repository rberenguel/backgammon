#include "bg_engine.hpp"
#include "bg_td_encode_v2.hpp"
#include "bg_td_weights_v3.hpp"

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
// Position Evaluation — MIT TD-Gammon v3 (15M self-play games)
//   1. Exact 1-sided 6-checker Bear-Off table (PR 0.00 in endgames)
//   2. Side-to-move symmetric Race Net    (204 -> 128 -> 5, per-row int8)
//   3. Side-to-move symmetric Crashed Net (220 -> 128 -> 5, per-row int8)
//   4. Side-to-move symmetric Contact Net (220 -> 256 -> 5, per-row int8)
// ============================================================================

namespace {

inline float td_sigmoid(float x) {
    if (x < -15.0f) return 3.059e-7f;
    if (x >  15.0f) return 0.9999997f;
    return 1.0f / (1.0f + std::exp(-x));
}

template <int N_IN, int HID>
inline void td3_forward_probs_mover(const SparseFeatV2& feat,
                                    const int8_t (&w1)[N_IN][HID],
                                    const float (&w1_scale)[N_IN],
                                    const float (&b1)[HID],
                                    const float (&w2)[HID][TD2_OUT],
                                    const float (&b2)[TD2_OUT],
                                    float y[TD2_OUT]) {
    float acc[HID];
    for (int j = 0; j < HID; ++j) acc[j] = b1[j];

    for (int i = 0; i < feat.count; ++i) {
        const uint8_t idx = feat.idx[i];
        if (idx >= N_IN) continue;
        const float vs = feat.val[i] * w1_scale[idx];
        const int8_t* row = w1[idx];
        for (int j = 0; j < HID; ++j) {
            acc[j] += vs * static_cast<float>(row[j]);
        }
    }

    float h[HID];
    for (int j = 0; j < HID; ++j) h[j] = td_sigmoid(acc[j]);

    for (int o = 0; o < TD2_OUT; ++o) {
        float sum = b2[o];
        for (int j = 0; j < HID; ++j) sum += h[j] * w2[j][o];
        y[o] = td_sigmoid(sum);
    }
}

// Evaluate 5 probabilities (pWin, pWinG, pWinBG, pLoseG, pLoseBG) from `perspective`'s point of view
void evaluate_probs(const Board& b, Player perspective, float out[TD2_OUT]) {
    int res = b.game_result();
    if (res != 0) {
        int r = res * static_cast<int>(perspective);
        out[0] = (r > 0) ? 1.0f : 0.0f;
        out[1] = (r >= 2) ? 1.0f : 0.0f;
        out[2] = (r >= 3) ? 1.0f : 0.0f;
        out[3] = (r <= -2) ? 1.0f : 0.0f;
        out[4] = (r <= -3) ? 1.0f : 0.0f;
        return;
    }

    float exact_eq = 0.0f;
    if (try_exact_bearoff(b, perspective, exact_eq)) {
        out[0] = 0.5f * (exact_eq + 1.0f);
        out[1] = out[2] = out[3] = out[4] = 0.0f;
        return;
    }

    SparseFeatV2 feat;
    float y[TD2_OUT];
    if (b.is_pure_race()) {
        td2_encode_race(b, feat);
        td3_forward_probs_mover<TD2_RACE_IN, TD3_R_HID>(
            feat, TD3_R_W1, TD3_R_W1_SCALE, TD3_R_B1, TD3_R_W2, TD3_R_B2, y);
    } else if (b.white_off >= 9 || b.black_off >= 9) {
        td2_encode_contact(b, feat);
        td3_forward_probs_mover<TD2_CONTACT_IN, TD3_X_HID>(
            feat, TD3_X_W1, TD3_X_W1_SCALE, TD3_X_B1, TD3_X_W2, TD3_X_B2, y);
    } else {
        td2_encode_contact(b, feat);
        td3_forward_probs_mover<TD2_CONTACT_IN, TD3_C_HID>(
            feat, TD3_C_W1, TD3_C_W1_SCALE, TD3_C_B1, TD3_C_W2, TD3_C_B2, y);
    }

    if (static_cast<int>(perspective) == static_cast<int>(b.turn)) {
        for (int o = 0; o < TD2_OUT; ++o) out[o] = y[o];
    } else {
        out[0] = 1.0f - y[0];
        out[1] = y[3];
        out[2] = y[4];
        out[3] = y[1];
        out[4] = y[2];
    }
}

} // namespace

float evaluate_board(const Board& b, Player perspective) {
    float y[TD2_OUT];
    evaluate_probs(b, perspective, y);
    return (2.0f * y[0] - 1.0f) + (y[1] - y[3]) + (y[2] - y[4]);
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

namespace {

// Rockwell-Kazaross Match Equity Table (pre-Crawford MWC for [my_away][opp_away], 1..9 away)
// Value = probability [0..1] that player with `my_away` wins the match against `opp_away`.
constexpr float RK_MET[10][10] = {
    // 0     1       2       3       4       5       6       7       8       9
    {0.500f, 1.000f, 1.000f, 1.000f, 1.000f, 1.000f, 1.000f, 1.000f, 1.000f, 1.000f}, // 0 away (won)
    {0.000f, 0.500f, 0.677f, 0.751f, 0.814f, 0.842f, 0.887f, 0.907f, 0.931f, 0.945f}, // 1 away
    {0.000f, 0.323f, 0.500f, 0.600f, 0.677f, 0.728f, 0.779f, 0.814f, 0.850f, 0.874f}, // 2 away
    {0.000f, 0.249f, 0.400f, 0.500f, 0.576f, 0.648f, 0.699f, 0.746f, 0.785f, 0.819f}, // 3 away
    {0.000f, 0.186f, 0.323f, 0.424f, 0.500f, 0.577f, 0.635f, 0.684f, 0.729f, 0.766f}, // 4 away
    {0.000f, 0.158f, 0.272f, 0.352f, 0.423f, 0.500f, 0.562f, 0.616f, 0.664f, 0.706f}, // 5 away
    {0.000f, 0.113f, 0.221f, 0.301f, 0.365f, 0.438f, 0.500f, 0.556f, 0.606f, 0.651f}, // 6 away
    {0.000f, 0.093f, 0.186f, 0.254f, 0.316f, 0.384f, 0.444f, 0.500f, 0.552f, 0.599f}, // 7 away
    {0.000f, 0.069f, 0.150f, 0.215f, 0.271f, 0.336f, 0.394f, 0.448f, 0.500f, 0.548f}, // 8 away
    {0.000f, 0.055f, 0.126f, 0.181f, 0.234f, 0.294f, 0.349f, 0.401f, 0.452f, 0.500f}, // 9 away
};

inline float met_mwc(int my_away, int opp_away) {
    if (my_away <= 0) return 1.0f;
    if (opp_away <= 0) return 0.0f;
    if (my_away <= 9 && opp_away <= 9) return RK_MET[my_away][opp_away];
    // Smooth logistic approximation for >9-away matches
    float diff = static_cast<float>(opp_away - my_away);
    float scale = 0.22f / std::sqrt(static_cast<float>(my_away + opp_away) * 0.1f);
    return 1.0f / (1.0f + std::exp(-diff * scale));
}

// Compute expected MWC (or normalized money equity) for a given cube value using all 5 probabilities
float cubeless_value_for_cube(const float p[5], int cube, int my_away, int opp_away) {
    float pw = p[0], pwg = p[1], pwbg = p[2], plg = p[3], plbg = p[4];
    float p_w1 = pw - pwg;
    float p_w2 = pwg - pwbg;
    float p_w3 = pwbg;
    float p_l1 = (1.0f - pw) - plg;
    float p_l2 = plg - plbg;
    float p_l3 = plbg;

    if (my_away <= 0 || opp_away <= 0) {
        // Money game: expected points at this cube
        return cube * ((p_w1 + 2.0f * p_w2 + 3.0f * p_w3) - (p_l1 + 2.0f * p_l2 + 3.0f * p_l3));
    }

    // Match play: exact MWC from Rockwell-Kazaross MET
    return p_w1 * met_mwc(my_away - cube, opp_away)
         + p_w2 * met_mwc(my_away - 2 * cube, opp_away)
         + p_w3 * met_mwc(my_away - 3 * cube, opp_away)
         + p_l1 * met_mwc(my_away, opp_away - cube)
         + p_l2 * met_mwc(my_away, opp_away - 2 * cube)
         + p_l3 * met_mwc(my_away, opp_away - 3 * cube);
}

// Janowski cubeful equity model (dead-cube + live-cube blend with cube efficiency x)
// Works cleanly for both money game (my_away=0) and match play (via MET)!
float janowski_cubeful(const float p[5], int cube, int cube_owner, Player doubler,
                       int my_away, int opp_away, bool is_race) {
    const float x = is_race ? 0.72f : 0.66f; // cube life / efficiency
    float dead_eq = cubeless_value_for_cube(p, cube, my_away, opp_away);

    // If money game: normalize to [-1..+1] style live-cube formula
    if (my_away <= 0 || opp_away <= 0) {
        float pw = p[0];
        float g_win  = (pw > 1e-4f) ? (1.0f + (p[1] + p[2]) / pw) : 1.0f;
        float g_lose = (1.0f - pw > 1e-4f) ? (1.0f + (p[3] + p[4]) / (1.0f - pw)) : 1.0f;

        // Live-cube take/cash points
        float cp = (g_lose - 0.5f) / (g_win + g_lose - 0.5f); // cash point if we own
        float tp = (g_lose - 0.5f) / (g_win + g_lose + 0.5f); // take point if opp owns
        if (cp < 0.05f) cp = 0.05f;
        if (cp > 0.95f) cp = 0.95f;
        if (tp < 0.05f) tp = 0.05f;
        if (tp > 0.95f) tp = 0.95f;

        float live_eq = dead_eq / static_cast<float>(cube);
        if (cube_owner == 0) {
            // Centered cube: piecewise linear between (-g_lose, 0) -> (-1, tp) -> (+1, 1-tp) -> (+g_win, 1)
            if (pw < tp) live_eq = -g_lose + (pw / tp) * (g_lose - 1.0f);
            else if (pw > 1.0f - tp) live_eq = 1.0f + ((pw - (1.0f - tp)) / tp) * (g_win - 1.0f);
            else live_eq = -1.0f + 2.0f * (pw - tp) / (1.0f - 2.0f * tp);
        } else if (cube_owner == static_cast<int>(doubler)) {
            // We own the cube (only we can redouble)
            float cash_p = 1.0f - tp;
            if (pw >= cash_p) live_eq = 1.0f + ((pw - cash_p) / (1.0f - cash_p)) * (g_win - 1.0f);
            else live_eq = -g_lose + (pw / cash_p) * (g_lose + 1.0f);
        } else {
            // Opponent owns the cube (only opponent can redouble)
            if (pw <= tp) live_eq = -g_lose + (pw / tp) * (g_lose - 1.0f);
            else live_eq = -1.0f + ((pw - tp) / (1.0f - tp)) * (g_win + 1.0f);
        }
        return static_cast<float>(cube) * ((1.0f - x) * (dead_eq / static_cast<float>(cube)) + x * live_eq);
    }

    // Match play: dead-cube MWC already exact; adjust slightly for cube ownership life
    // when neither side is at 1-away (dead cube at cube >= my_away or opp_away)
    if (cube >= my_away && cube >= opp_away) return dead_eq;

    // Live-cube MWC interpolation using Janowski take-point in match equity
    float win_mwc  = met_mwc(my_away - cube, opp_away);
    float lose_mwc = met_mwc(my_away, opp_away - cube);
    float d_win_mwc  = met_mwc(my_away - 2 * cube, opp_away);
    float d_lose_mwc = met_mwc(my_away, opp_away - 2 * cube);
    float drop_mwc = win_mwc; // if opp drops our double
    float opp_drop_mwc = lose_mwc; // if we drop opp's double

    // Approximate live MWC gain from owning a live cube
    float live_mwc = dead_eq;
    float span = d_win_mwc - d_lose_mwc;
    if (span > 1e-4f) {
        float tp_mwc = (lose_mwc - d_lose_mwc) / span; // our take point when opp doubles
        float cp_mwc = (win_mwc - d_lose_mwc) / span;  // opp take point when we double
        if (tp_mwc < 0.05f) tp_mwc = 0.05f;
        if (tp_mwc > 0.95f) tp_mwc = 0.95f;
        if (cp_mwc < 0.05f) cp_mwc = 0.05f;
        if (cp_mwc > 0.95f) cp_mwc = 0.95f;
        float pw = p[0];

        if (cube_owner == static_cast<int>(doubler) && cube < my_away) {
            // We own the cube -> can cash at cp_mwc
            if (pw < cp_mwc) {
                live_mwc = lose_mwc + (pw / cp_mwc) * (drop_mwc - lose_mwc);
            }
        } else if (cube_owner == static_cast<int>(opponent(doubler)) && cube < opp_away) {
            // Opponent owns the cube -> can cash us out at tp_mwc
            if (pw > tp_mwc) {
                live_mwc = opp_drop_mwc + ((pw - tp_mwc) / (1.0f - tp_mwc)) * (win_mwc - opp_drop_mwc);
            }
        }
    }
    return (1.0f - x) * dead_eq + x * live_mwc;
}

} // namespace

CubeDecision evaluate_cube_decision(const Board& board, const MatchState& match, Player doubler) {
    CubeDecision dec{};
    float p[5];
    evaluate_probs(board, doubler, p);
    dec.cubeless_equity = (2.0f * p[0] - 1.0f) + (p[1] - p[3]) + (p[2] - p[4]);
    dec.should_double = false;
    dec.opp_should_take = true;
    dec.too_good = false;

    if (!match.can_double(doubler)) {
        return dec;
    }

    const bool race = board.is_pure_race();
    int my_away = 0, opp_away = 0;
    if (match.target_points > 0) {
        my_away  = match.target_points - ((doubler == WHITE) ? match.white_score : match.black_score);
        opp_away = match.target_points - ((doubler == WHITE) ? match.black_score : match.white_score);
        // Post-Crawford trailer (opp_away == 1, my_away > 1): free double! Always double if not completely dead
        if (opp_away == 1 && my_away > 1) {
            dec.should_double = true;
            dec.opp_should_take = true; // opp is 1-away -> auto-take
            dec.too_good = false;
            return dec;
        }
    }

    // Compare 3 exact Janowski cubeful values:
    //   1. eq_no_double: keep cube at `cube_value` (owned by `cube_owner`)
    //   2. eq_double_take: double to `2 * cube_value`, now owned by opponent
    //   3. eq_double_drop: opponent drops -> we immediately win `cube_value`
    float eq_no_double   = janowski_cubeful(p, match.cube_value, match.cube_owner, doubler, my_away, opp_away, race);
    float eq_double_take = janowski_cubeful(p, match.cube_value * 2, static_cast<int>(opponent(doubler)), doubler, my_away, opp_away, race);
    float eq_double_drop = (my_away > 0)
        ? met_mwc(my_away - match.cube_value, opp_away)
        : static_cast<float>(match.cube_value);

    // Opponent takes iff taking gives doubler <= dropping gives doubler
    dec.opp_should_take = (eq_double_take <= eq_double_drop);
    float eq_after_double = dec.opp_should_take ? eq_double_take : eq_double_drop;

    // Too good to double: opponent would drop, AND playing on without doubling beats the drop!
    dec.too_good = (!dec.opp_should_take && eq_no_double > eq_double_drop + 0.002f);
    dec.should_double = (eq_after_double > eq_no_double + 0.002f) && !dec.too_good;
    return dec;
}

} // namespace bg
