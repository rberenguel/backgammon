#include "bg_engine.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#define BG_EXPORT extern "C" EMSCRIPTEN_KEEPALIVE
#else
#define BG_EXPORT extern "C"
#endif

namespace {

bg::Board g_board;
bg::MoveList g_legal;
bg::SearchStats g_stats{};

} // namespace

BG_EXPORT void bg_init() {
    g_board.reset();
    g_legal.count = 0;
    g_stats = bg::SearchStats{};
}

BG_EXPORT int bg_get_point(int pt) {
    if (pt < 1 || pt > 24) return 0;
    return static_cast<int>(g_board.points[pt]);
}

BG_EXPORT void bg_set_point(int pt, int count) {
    if (pt >= 1 && pt <= 24) {
        g_board.points[pt] = static_cast<int8_t>(count);
    }
}

BG_EXPORT int bg_get_white_bar() { return g_board.white_bar; }
BG_EXPORT int bg_get_black_bar() { return g_board.black_bar; }
BG_EXPORT int bg_get_white_off() { return g_board.white_off; }
BG_EXPORT int bg_get_black_off() { return g_board.black_off; }
BG_EXPORT int bg_get_turn() { return static_cast<int>(g_board.turn); }

BG_EXPORT void bg_set_meta(int w_bar, int b_bar, int w_off, int b_off, int turn) {
    g_board.white_bar = static_cast<uint8_t>(w_bar);
    g_board.black_bar = static_cast<uint8_t>(b_bar);
    g_board.white_off = static_cast<uint8_t>(w_off);
    g_board.black_off = static_cast<uint8_t>(b_off);
    g_board.turn = (turn >= 0) ? bg::WHITE : bg::BLACK;
}

BG_EXPORT int bg_get_pip_count(int player) {
    return g_board.pip_count(player >= 0 ? bg::WHITE : bg::BLACK);
}

BG_EXPORT int bg_is_pure_race() {
    return g_board.is_pure_race() ? 1 : 0;
}

BG_EXPORT int bg_game_result() {
    return g_board.game_result();
}

BG_EXPORT int bg_gen_moves(int d1, int d2) {
    bg::generate_legal_moves(g_board, d1, d2, g_legal);
    return g_legal.count;
}

BG_EXPORT int bg_move_step_count(int m) {
    if (m < 0 || m >= g_legal.count) return 0;
    return g_legal.moves[m].count;
}

BG_EXPORT int bg_move_step_from(int m, int s) {
    if (m < 0 || m >= g_legal.count || s < 0 || s >= g_legal.moves[m].count) return -1;
    return g_legal.moves[m].steps[s].from;
}

BG_EXPORT int bg_move_step_to(int m, int s) {
    if (m < 0 || m >= g_legal.count || s < 0 || s >= g_legal.moves[m].count) return -1;
    return g_legal.moves[m].steps[s].to;
}

BG_EXPORT int bg_move_step_die(int m, int s) {
    if (m < 0 || m >= g_legal.count || s < 0 || s >= g_legal.moves[m].count) return 0;
    return g_legal.moves[m].steps[s].die;
}

BG_EXPORT int bg_move_step_hit(int m, int s) {
    if (m < 0 || m >= g_legal.count || s < 0 || s >= g_legal.moves[m].count) return 0;
    return g_legal.moves[m].steps[s].hit;
}

BG_EXPORT int bg_apply_move(int m) {
    if (m < 0 || m >= g_legal.count) return 0;
    g_board = g_legal.moves[m].result;
    g_legal.count = 0;
    return 1;
}

BG_EXPORT void bg_pass_turn() {
    g_board.turn = static_cast<int8_t>(bg::opponent(static_cast<bg::Player>(g_board.turn)));
    g_legal.count = 0;
}

BG_EXPORT int bg_search(int level, uint32_t seed) {
    g_stats = bg::search_best_move(g_board, g_legal, level, seed);
    return g_stats.best_move_index;
}

BG_EXPORT float bg_eval_move(int m) {
    if (m < 0 || m >= g_legal.count) return 0.0f;
    bg::Player me = static_cast<bg::Player>(g_board.turn);
    return bg::evaluate_board(g_legal.moves[m].result, me);
}

BG_EXPORT float bg_stat_equity() { return g_stats.best_equity; }
BG_EXPORT uint32_t bg_stat_evals() { return g_stats.evals_done; }
BG_EXPORT int bg_stat_top_count() { return g_stats.top_count; }
BG_EXPORT int bg_stat_top_move(int i) {
    return (i >= 0 && i < g_stats.top_count) ? g_stats.top_moves[i].move_index : -1;
}
BG_EXPORT float bg_stat_top_equity(int i) {
    return (i >= 0 && i < g_stats.top_count) ? g_stats.top_moves[i].equity : 0.0f;
}

BG_EXPORT uint32_t bg_board_sizeof() { return static_cast<uint32_t>(sizeof(bg::Board)); }
BG_EXPORT uint32_t bg_movelist_sizeof() { return static_cast<uint32_t>(sizeof(bg::MoveList)); }

// Match & Doubling Cube exports (for WASM + unit tests)
namespace { bg::MatchState g_match{}; }

BG_EXPORT void bg_match_reset(int target) { g_match.reset_match(target); }
BG_EXPORT int bg_match_can_double(int player) {
    return g_match.can_double(player >= 0 ? bg::WHITE : bg::BLACK) ? 1 : 0;
}
BG_EXPORT int bg_match_eval_should_double(int player) {
    return bg::evaluate_cube_decision(g_board, g_match, player >= 0 ? bg::WHITE : bg::BLACK).should_double ? 1 : 0;
}
BG_EXPORT int bg_match_eval_opp_takes(int player) {
    return bg::evaluate_cube_decision(g_board, g_match, player >= 0 ? bg::WHITE : bg::BLACK).opp_should_take ? 1 : 0;
}
BG_EXPORT void bg_match_accept_double(int doubler) {
    g_match.apply_double_accepted(doubler >= 0 ? bg::WHITE : bg::BLACK);
}
BG_EXPORT int bg_match_record_win(int winner, int pts) {
    return g_match.record_game_win(winner >= 0 ? bg::WHITE : bg::BLACK, pts);
}
BG_EXPORT void bg_match_next_game() { g_match.start_next_game(); }
BG_EXPORT int bg_match_is_crawford() { return g_match.is_crawford_game ? 1 : 0; }
BG_EXPORT int bg_match_cube_value() { return g_match.cube_value; }
