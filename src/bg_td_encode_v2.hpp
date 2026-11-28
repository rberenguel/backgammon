#pragma once

#include "bg_engine.hpp"
#include "bg_bearoff.hpp"
#include <cstdint>

namespace bg {

// V2 Side-to-Move Symmetric Encoders:
//   - Contact Net: 220 sparse inputs -> 128 hidden -> 5 outputs
//   - Race Net:    204 sparse inputs -> 128 hidden -> 5 outputs
//   - Exact Bear-Off Table: <=6 checkers in home board for both sides -> exact PR 0.0!
//
// In both encoders, indices 0..95 are ALWAYS the player ON ROLL (points 1..24 in their own
// movement direction, where 1 is their ace-point and 24 is their furthest back point),
// and indices 96..191 are ALWAYS the opponent (points 1..24 in opponent's own direction).

constexpr int TD2_CONTACT_IN = 220;
constexpr int TD2_RACE_IN    = 204;
constexpr int TD2_HID        = 128;
constexpr int TD2_OUT        = 5;

struct SparseFeatV2 {
    uint8_t idx[76];
    float val[76];
    int count;
};

// Returns true and writes exact cubeless equity (from `perspective`) if both players
// have <=6 checkers left and all in home board.
inline bool try_exact_bearoff(const Board& b, Player perspective, float& out_eq) {
    if (b.white_bar > 0 || b.black_bar > 0) return false;
    if (b.white_off < 9 || b.black_off < 9) return false;
    if (!b.all_in_home(WHITE) || !b.all_in_home(BLACK)) return false;

    int wc[6], bc[6];
    for (int i = 0; i < 6; ++i) {
        wc[i] = (b.points[i + 1] > 0) ? b.points[i + 1] : 0;
        bc[i] = (b.points[24 - i] < 0) ? (-b.points[24 - i]) : 0;
    }
    int id_w = bearoff_pos_id(wc);
    int id_b = bearoff_pos_id(bc);
    if (id_w < 0 || id_b < 0) return false;

    float pw_on_roll = (b.turn == WHITE)
        ? bearoff_win_prob(id_w, id_b)
        : (1.0f - bearoff_win_prob(id_b, id_w));

    float eq_white = 2.0f * pw_on_roll - 1.0f;
    out_eq = eq_white * static_cast<float>(perspective);
    return true;
}

// Helper: encode symmetric 196 base board features (0..195) for player on roll (`me`)
inline void encode_base_sym(const Board& b, SparseFeatV2& out,
                            int my_pts[25], int opp_pts[25],
                            int& my_bar, int& opp_bar,
                            int& my_off, int& opp_off) {
    const bool w_turn = (b.turn == WHITE);
    my_bar  = w_turn ? b.white_bar : b.black_bar;
    opp_bar = w_turn ? b.black_bar : b.white_bar;
    my_off  = w_turn ? b.white_off : b.black_off;
    opp_off = w_turn ? b.black_off : b.white_off;

    int k = 0;
    for (int p = 1; p <= 24; ++p) {
        // For WHITE: my pt p is board.points[p] (>0), opp pt p is -board.points[25-p] (>0)
        // For BLACK: my pt p is -board.points[25-p] (>0), opp pt p is board.points[p] (>0)
        int mv = w_turn ? b.points[p] : -b.points[25 - p];
        int ov = w_turn ? -b.points[25 - p] : b.points[p];
        my_pts[p]  = (mv > 0) ? mv : 0;
        opp_pts[p] = (ov > 0) ? ov : 0;

        if (my_pts[p] > 0) {
            int n = my_pts[p];
            int base = (p - 1) * 4;
            out.idx[k] = static_cast<uint8_t>(base + 0); out.val[k++] = 1.0f;
            if (n >= 2) { out.idx[k] = static_cast<uint8_t>(base + 1); out.val[k++] = 1.0f; }
            if (n >= 3) { out.idx[k] = static_cast<uint8_t>(base + 2); out.val[k++] = 1.0f; }
            if (n > 3)  { out.idx[k] = static_cast<uint8_t>(base + 3); out.val[k++] = (n - 3) * 0.5f; }
        }
        if (opp_pts[p] > 0) {
            int n = opp_pts[p];
            int base = 96 + (p - 1) * 4;
            out.idx[k] = static_cast<uint8_t>(base + 0); out.val[k++] = 1.0f;
            if (n >= 2) { out.idx[k] = static_cast<uint8_t>(base + 1); out.val[k++] = 1.0f; }
            if (n >= 3) { out.idx[k] = static_cast<uint8_t>(base + 2); out.val[k++] = 1.0f; }
            if (n > 3)  { out.idx[k] = static_cast<uint8_t>(base + 3); out.val[k++] = (n - 3) * 0.5f; }
        }
    }

    if (my_bar > 0)  { out.idx[k] = 192; out.val[k++] = my_bar * 0.5f; }
    if (opp_bar > 0) { out.idx[k] = 193; out.val[k++] = opp_bar * 0.5f; }
    if (my_off > 0)  { out.idx[k] = 194; out.val[k++] = my_off / 15.0f; }
    if (opp_off > 0) { out.idx[k] = 195; out.val[k++] = opp_off / 15.0f; }
    out.count = k;
}

inline void td2_encode_race(const Board& b, SparseFeatV2& out) {
    int my_pts[25], opp_pts[25];
    int my_bar, opp_bar, my_off, opp_off;
    encode_base_sym(b, out, my_pts, opp_pts, my_bar, opp_bar, my_off, opp_off);
    int k = out.count;

    int my_pips = 0, opp_pips = 0;
    for (int p = 1; p <= 24; ++p) {
        my_pips  += my_pts[p] * p;
        opp_pips += opp_pts[p] * p;
    }

    // 8 race-specific features (196..203)
    out.idx[k] = 196; out.val[k++] = my_pips / 167.0f;
    out.idx[k] = 197; out.val[k++] = opp_pips / 167.0f;
    float pd = static_cast<float>(opp_pips - my_pips) / 30.0f;
    if (pd >  2.5f) pd =  2.5f;
    if (pd < -2.5f) pd = -2.5f;
    out.idx[k] = 198; out.val[k++] = pd;
    out.idx[k] = 199; out.val[k++] = (15 - my_off) / 15.0f;
    out.idx[k] = 200; out.val[k++] = (15 - opp_off) / 15.0f;

    // Bear-off wastage (heavy 1-pt/2-pt stacks)
    float mw = (my_pts[1] > 2 ? (my_pts[1] - 2) * 0.4f : 0.0f) + (my_pts[2] > 3 ? (my_pts[2] - 3) * 0.25f : 0.0f);
    float ow = (opp_pts[1] > 2 ? (opp_pts[1] - 2) * 0.4f : 0.0f) + (opp_pts[2] > 3 ? (opp_pts[2] - 3) * 0.25f : 0.0f);
    if (mw > 0.0f) { out.idx[k] = 201; out.val[k++] = mw; }
    if (ow > 0.0f) { out.idx[k] = 202; out.val[k++] = ow; }
    // Gammon race indicator (opponent has 0 borne off while we have borne off checkers)
    if (opp_off == 0 && my_off > 0) { out.idx[k] = 203; out.val[k++] = my_off / 15.0f; }
    else if (my_off == 0 && opp_off > 0) { out.idx[k] = 203; out.val[k++] = -opp_off / 15.0f; }

    out.count = k;
}

inline void td2_encode_contact(const Board& b, SparseFeatV2& out) {
    int my_pts[25], opp_pts[25];
    int my_bar, opp_bar, my_off, opp_off;
    encode_base_sym(b, out, my_pts, opp_pts, my_bar, opp_bar, my_off, opp_off);
    int k = out.count;

    int my_pips = my_bar * 25, opp_pips = opp_bar * 25;
    int my_home = 0, opp_home = 0;
    int my_blots = 0, opp_blots = 0;
    int my_anchors = 0, opp_anchors = 0;
    int my_back = 0, opp_back = 0;
    int my_furthest = my_bar > 0 ? 25 : 0;
    int opp_furthest = opp_bar > 0 ? 25 : 0;

    for (int p = 1; p <= 24; ++p) {
        if (my_pts[p] > 0) {
            my_pips += my_pts[p] * p;
            if (p <= 6 && my_pts[p] >= 2) my_home++;
            if (my_pts[p] == 1) my_blots++;
            if (p >= 19) {
                my_back += my_pts[p];
                if (my_pts[p] >= 2) my_anchors++;
            }
            if (p > my_furthest) my_furthest = p;
        }
        if (opp_pts[p] > 0) {
            opp_pips += opp_pts[p] * p;
            if (p <= 6 && opp_pts[p] >= 2) opp_home++;
            if (opp_pts[p] == 1) opp_blots++;
            if (p >= 19) {
                opp_back += opp_pts[p];
                if (opp_pts[p] >= 2) opp_anchors++;
            }
            if (p > opp_furthest) opp_furthest = p;
        }
    }

    // Prime lengths & trapped checkers
    int my_pr = 0, my_max_pr = 0, my_pr_end = 0;
    int opp_pr = 0, opp_max_pr = 0, opp_pr_end = 0;
    for (int p = 2; p <= 12; ++p) {
        if (my_pts[p] >= 2) {
            if (++my_pr > my_max_pr) { my_max_pr = my_pr; my_pr_end = p; }
        } else my_pr = 0;
        if (opp_pts[p] >= 2) {
            if (++opp_pr > opp_max_pr) { opp_max_pr = opp_pr; opp_pr_end = p; }
        } else opp_pr = 0;
    }

    // Count opponent checkers behind my prime (my pt < my_pr_end => opp pt > 25 - my_pr_end)
    int opp_trapped = opp_bar;
    if (my_max_pr >= 3) {
        int cut = 25 - my_pr_end;
        for (int p = cut; p <= 24; ++p) opp_trapped += opp_pts[p];
    }
    int my_trapped = my_bar;
    if (opp_max_pr >= 3) {
        int cut = 25 - opp_pr_end;
        for (int p = cut; p <= 24; ++p) my_trapped += my_pts[p];
    }

    // Count direct single-die shots against my blots & opp blots
    int shots_on_me = 0, shots_on_opp = 0;
    for (int p = 1; p <= 24; ++p) {
        if (my_pts[p] == 1) {
            // Opponent moves from higher opp_pt -> lower opp_pt; my pt p is opp pt (25 - p).
            int op = 25 - p;
            if (opp_bar > 0) {
                if (op >= 19) shots_on_me++;
            } else {
                for (int d = 1; d <= 6; ++d) {
                    if (op + d <= 24 && opp_pts[op + d] > 0) shots_on_me++;
                }
            }
        }
        if (opp_pts[p] == 1) {
            int mp = 25 - p;
            if (my_bar > 0) {
                if (mp >= 19) shots_on_opp++;
            } else {
                for (int d = 1; d <= 6; ++d) {
                    if (mp + d <= 24 && my_pts[mp + d] > 0) shots_on_opp++;
                }
            }
        }
    }

    // 24 rich contact features (196..219)
    out.idx[k] = 196; out.val[k++] = my_pips / 167.0f;
    out.idx[k] = 197; out.val[k++] = opp_pips / 167.0f;
    float pd = static_cast<float>(opp_pips - my_pips) / 50.0f;
    if (pd >  2.0f) pd =  2.0f;
    if (pd < -2.0f) pd = -2.0f;
    out.idx[k] = 198; out.val[k++] = pd;
    if (my_home > 0)  { out.idx[k] = 199; out.val[k++] = my_home / 6.0f; }
    if (opp_home > 0) { out.idx[k] = 200; out.val[k++] = opp_home / 6.0f; }
    if (my_pts[5] >= 2)  { out.idx[k] = 201; out.val[k++] = 1.0f; }
    if (opp_pts[5] >= 2) { out.idx[k] = 202; out.val[k++] = 1.0f; }
    if (my_pts[7] >= 2)  { out.idx[k] = 203; out.val[k++] = 1.0f; }
    if (opp_pts[7] >= 2) { out.idx[k] = 204; out.val[k++] = 1.0f; }
    if (my_max_pr >= 2)  { out.idx[k] = 205; out.val[k++] = my_max_pr / 6.0f; }
    if (opp_max_pr >= 2) { out.idx[k] = 206; out.val[k++] = opp_max_pr / 6.0f; }
    if (my_trapped > 0)  { out.idx[k] = 207; out.val[k++] = my_trapped / 5.0f; }
    if (opp_trapped > 0) { out.idx[k] = 208; out.val[k++] = opp_trapped / 5.0f; }
    if (my_blots > 0)    { out.idx[k] = 209; out.val[k++] = my_blots / 5.0f; }
    if (opp_blots > 0)   { out.idx[k] = 210; out.val[k++] = opp_blots / 5.0f; }
    if (shots_on_me > 0)  { out.idx[k] = 211; out.val[k++] = shots_on_me / 12.0f; }
    if (shots_on_opp > 0) { out.idx[k] = 212; out.val[k++] = shots_on_opp / 12.0f; }
    if (my_anchors > 0)  { out.idx[k] = 213; out.val[k++] = my_anchors / 3.0f; }
    if (opp_anchors > 0) { out.idx[k] = 214; out.val[k++] = opp_anchors / 3.0f; }
    if (my_pts[20] >= 2 || my_pts[21] >= 2)   { out.idx[k] = 215; out.val[k++] = 1.0f; }
    if (opp_pts[20] >= 2 || opp_pts[21] >= 2) { out.idx[k] = 216; out.val[k++] = 1.0f; }
    if (my_back > 0)  { out.idx[k] = 217; out.val[k++] = my_back / 5.0f; }
    if (opp_back > 0) { out.idx[k] = 218; out.val[k++] = opp_back / 5.0f; }
    out.idx[k] = 219; out.val[k++] = (my_furthest - opp_furthest) / 25.0f;

    out.count = k;
}

} // namespace bg
