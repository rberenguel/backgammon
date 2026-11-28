#pragma once

#include <cstdint>
#include <cstddef>

namespace bg {

// Board representation:
//   points[1..24]: positive = WHITE checkers, negative = BLACK checkers
//   WHITE moves from 24 -> 1 (bears off past 1 to 0); WHITE home board is 1..6.
//   BLACK moves from 1 -> 24 (bears off past 24 to 25); BLACK home board is 19..24.
//   white_bar, black_bar: checkers on the bar.
//   white_off, black_off: checkers borne off (0..15).
//
// Total struct size: 32 bytes! Fits in a single cache line / tiny ESP32 stack.

enum Player : int8_t {
    WHITE = 1,
    BLACK = -1
};

inline Player opponent(Player p) {
    return (p == WHITE) ? BLACK : WHITE;
}

struct Board {
    int8_t points[26]; // index 1..24 used; 0 and 25 unused padding
    uint8_t white_bar;
    uint8_t black_bar;
    uint8_t white_off;
    uint8_t black_off;
    int8_t turn;       // WHITE (1) or BLACK (-1)
    uint8_t _pad;

    void reset();
    int pip_count(Player p) const;
    bool all_in_home(Player p) const;
    bool is_pure_race() const;

    // Returns 0 if ongoing, >0 if WHITE won (1=normal, 2=gammon, 3=backgammon),
    // <0 if BLACK won (-1=normal, -2=gammon, -3=backgammon).
    int game_result() const;
};

static_assert(sizeof(Board) == 32, "Board should stay 32 bytes for ESP32 efficiency");

struct SubMove {
    int8_t from; // 25 = WHITE bar, 0 = BLACK bar, 1..24 = board point
    int8_t to;   // 0 = WHITE bear-off, 25 = BLACK bear-off, 1..24 = board point
    uint8_t die; // die value used (1..6)
    uint8_t hit; // 1 if this submove hit an opponent blot
};

struct MoveSeq {
    SubMove steps[4];
    uint8_t count; // 0..4 submoves
    Board result;  // resulting board state (with turn flipped to opponent)
};

constexpr int MAX_LEGAL_MOVES = 256;

struct MoveList {
    MoveSeq moves[MAX_LEGAL_MOVES];
    int count;
};

struct MoveEval {
    int move_index;
    float equity; // expected points [-3..+3] from side-to-move's perspective
};

struct SearchStats {
    int best_move_index; // index into MoveList, or -1 if no legal moves
    float best_equity;
    uint32_t evals_done;
    int top_count;
    MoveEval top_moves[5];
};

// Generates all distinct legal full-turn moves for board.turn given dice (d1, d2).
// Enforces bar entry, hitting, bearing off, must-use-both-dice, and must-use-higher-die.
void generate_legal_moves(const Board& board, int d1, int d2, MoveList& out);

// Applies a single submove to `b` for `p` (does not flip turn). Returns true if legal.
bool apply_submove(Board& b, Player p, int from, int to, int die, uint8_t* out_hit = nullptr);

// Evaluates `board` from `perspective`'s point of view in expected points [-3.0 .. +3.0].
float evaluate_board(const Board& board, Player perspective);

struct MatchState {
    int target_points;     // 0 = money game (unlimited), or 3, 5, 7, ...
    int white_score;
    int black_score;
    int cube_value;        // 1, 2, 4, 8, 16, 32, 64
    int8_t cube_owner;     // 0 = centered, 1 = WHITE, -1 = BLACK
    bool crawford_used;
    bool is_crawford_game;

    void reset_match(int target = 5);
    void start_next_game();
    bool can_double(Player p) const;
    void apply_double_accepted(Player doubler);
    // Awards points for winner (game_result magnitude 1..3 * cube_value, or cube_value on drop).
    // Returns 1 if WHITE won the match, -1 if BLACK won the match, 0 if match continues.
    int record_game_win(Player winner, int points);
};

struct CubeDecision {
    bool should_double;
    bool opp_should_take;
    bool too_good;
    float cubeless_equity; // from `doubler`'s perspective
};

// Evaluates whether `doubler` should offer the cube and whether opponent should take or drop.
CubeDecision evaluate_cube_decision(const Board& board, const MatchState& match, Player doubler);

// Chooses the best move index in `legal` according to difficulty level 1..5:
//   1: Novice (0-ply + noise)
//   2: Casual (0-ply greedy)
//   3: Club / ESP32 (1-ply expectimax over top-8 candidates, ~150ms on ESP32)
//   4: Strong / Browser (full 1-ply expectimax over all legal moves)
//   5: Expert / WASM (2-ply expectimax on top-5 candidates)
SearchStats search_best_move(const Board& board, const MoveList& legal, int level, uint32_t seed = 1);

} // namespace bg
