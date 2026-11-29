#include <Arduino.h>
#include <HalDisplay.h>
#include <HalGPIO.h>
#include <GfxRenderer.h>
#include <EpdFont.h>
#include <EpdFontFamily.h>
#include <builtinFonts/notosans_8_regular.h>
#include <builtinFonts/ubuntu_10_regular.h>
#include <builtinFonts/ubuntu_10_bold.h>
#include <builtinFonts/ubuntu_12_regular.h>
#include <builtinFonts/ubuntu_12_bold.h>

#include "bg_engine.hpp"
#include "bg_coach_sd.hpp"

#include <cstdio>
#include <cstring>
#include <cmath>

namespace {

constexpr int FONT_XS = 0;
constexpr int FONT_SM = 1;
constexpr int FONT_MD = 2;

EpdFont g_fontXsReg(&notosans_8_regular);
EpdFont g_fontSmReg(&ubuntu_10_regular);
EpdFont g_fontSmBold(&ubuntu_10_bold);
EpdFont g_fontMdReg(&ubuntu_12_regular);
EpdFont g_fontMdBold(&ubuntu_12_bold);

HalDisplay g_display;
HalGPIO g_gpio;
GfxRenderer g_gfx(g_display);

// Static engine state (zero dynamic allocation!)
bg::Board g_board;
bg::Board g_preview;
bg::MoveList g_legal;
bg::SearchStats g_coachStats{};
float g_legalEq0[bg::MAX_LEGAL_MOVES];
bg::MatchState g_match{};
bg::CubeDecision g_pendingAiCube{};
int g_matchWinner = 0; // 0=ongoing, 1=White won match, -1=Black won match

enum Phase {
    PHASE_WAIT_ROLL,
    PHASE_HUMAN_MOVE,
    PHASE_AI_TURN,
    PHASE_CUBE_OFFER,
    PHASE_GAME_OVER
};

Phase g_phase = PHASE_WAIT_ROLL;
int g_d1 = 0, g_d2 = 0;
int g_aiLevel = 2; // Level 2 = 0-ply v3 (PR 2.9, ~50ms on ESP32-C3; Lv3 = 1-ply)
int g_matchTarget = 5; // 0=Money, 3, 5, 7
bool g_showEquity = true;
bool g_whiteTop = false; // You (White) always bear off on the BOTTOM-LEFT (clockwise)!
uint32_t g_lastAiDestMask = 0; // bitmask of points 1..24 where AI just landed checkers
bool g_isOpeningRoll = true;

// Overlay Menu & Super Coach Insights state
bool g_menuOpen = false;
bool g_insightsOpen = false;
int g_insightsPage = 0;
int g_menuCursor = 0;
constexpr int MENU_ITEM_COUNT = 9;

// Persistent SD Card Super Coach & Multi-Player Profile Store
bg_coach::SDProfileStore g_store;

// Landscape ergonomic button mapping (Xteink X4 held in LandscapeCounterClockwise):
//   Top/side rocker: BTN_UP or BTN_DOWN -> Menu Overlay
//   Right edge 4-click strip (top to bottom):
//     1 (topmost)  = BTN_RIGHT   -> OK / Confirm / Roll / Take
//     2            = BTN_LEFT    -> Back / Cancel / Undo / Double / Drop
//     3            = BTN_CONFIRM -> Prev (Left / Up in menu)
//     4 (bottom)   = BTN_BACK    -> Next (Right / Down in menu)
constexpr uint8_t KEY_OK     = HalGPIO::BTN_RIGHT;
constexpr uint8_t KEY_BACK   = HalGPIO::BTN_LEFT;
constexpr uint8_t KEY_PREV   = HalGPIO::BTN_CONFIRM;
constexpr uint8_t KEY_NEXT   = HalGPIO::BTN_BACK;
constexpr uint8_t KEY_MENU_A = HalGPIO::BTN_UP;
constexpr uint8_t KEY_MENU_B = HalGPIO::BTN_DOWN;

bg::SubMove g_chosenSteps[4];
int g_chosenCount = 0;
int g_selectedFrom = -1; // -1 = choosing source, else point (1..24 or 25=bar)
int g_cursorIdx = 0;

// Coach / PR tracking (separate per-game vs cumulative match!)
float g_gameEqLoss = 0.0f;
int g_gameDecisions = 0;
int g_gameBlunders = 0;
int g_gamePlyCount = 0;
float g_totalEqLoss = 0.0f;
int g_gradedDecisions = 0;
int g_blunders = 0;
char g_eqLine[128] = "EQ -- | OK:roll  L/R:move  UP:hint  DN:eq";

int g_fastRefreshCount = 0;
uint32_t g_rng = 0x12345678u;

uint32_t next_rand() {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

int roll_die() {
    return 1 + static_cast<int>(next_rand() % 6u);
}

// Drawing helpers (1-bit crisp geometry)
void fill_circle(int cx, int cy, int r, bool black) {
    for (int dy = -r; dy <= r; ++dy) {
        int dx = static_cast<int>(std::sqrt(static_cast<float>(r * r - dy * dy)));
        g_gfx.drawLine(cx - dx, cy + dy, cx + dx, cy + dy, black);
    }
}

void draw_circle(int cx, int cy, int r, int thickness, bool black) {
    for (int t = 0; t < thickness; ++t) {
        int rr = r - t;
        if (rr <= 0) break;
        int x = rr, y = 0, err = 1 - x;
        while (x >= y) {
            g_gfx.drawPixel(cx + x, cy + y, black);
            g_gfx.drawPixel(cx + y, cy + x, black);
            g_gfx.drawPixel(cx - y, cy + x, black);
            g_gfx.drawPixel(cx - x, cy + y, black);
            g_gfx.drawPixel(cx - x, cy - y, black);
            g_gfx.drawPixel(cx - y, cy - x, black);
            g_gfx.drawPixel(cx + y, cy - x, black);
            g_gfx.drawPixel(cx + x, cy - y, black);
            y++;
            if (err < 0) err += 2 * y + 1;
            else { x--; err += 2 * (y - x + 1); }
        }
    }
}

void draw_hatched_triangle(int x1, int x2, int yBase, int xTip, int yTip) {
    int yMin = (yBase < yTip) ? yBase : yTip;
    int yMax = (yBase > yTip) ? yBase : yTip;
    int h = yMax - yMin;
    if (h <= 0) return;

    for (int y = yMin; y <= yMax; y += 3) {
        float t = static_cast<float>(std::abs(y - yBase)) / static_cast<float>(h);
        int lx = static_cast<int>(x1 + (xTip - x1) * t);
        int rx = static_cast<int>(x2 + (xTip - x2) * t);
        if (lx > rx) { int tmp = lx; lx = rx; rx = tmp; }
        for (int x = lx; x <= rx; x += 3) {
            g_gfx.drawPixel(x, y, true);
        }
    }
    g_gfx.drawLine(x1, yBase, xTip, yTip, true);
    g_gfx.drawLine(x2, yBase, xTip, yTip, true);
    g_gfx.drawLine(x1, yBase, x2, yBase, true);
}

void format_pt(int pt, bg::Player p, char* out, size_t n) {
    if (p == bg::WHITE) {
        if (pt == 25) std::snprintf(out, n, "bar");
        else if (pt == 0) std::snprintf(out, n, "off");
        else std::snprintf(out, n, "%d", pt);
    } else {
        if (pt == 0) std::snprintf(out, n, "bar");
        else if (pt == 25) std::snprintf(out, n, "off");
        else std::snprintf(out, n, "%d", pt);
    }
}

void format_seq(const bg::MoveSeq& seq, bg::Player p, char* out, size_t n) {
    out[0] = '\0';
    size_t pos = 0;
    for (int i = 0; i < seq.count; ++i) {
        char a[8], b[8];
        format_pt(seq.steps[i].from, p, a, sizeof(a));
        format_pt(seq.steps[i].to, p, b, sizeof(b));
        pos += std::snprintf(out + pos, (pos < n) ? (n - pos) : 0, "%s%s/%s%s",
                             (i > 0) ? " " : "", a, b, seq.steps[i].hit ? "*" : "");
    }
}

bool boards_equal(const bg::Board& a, const bg::Board& b) {
    return a.white_bar == b.white_bar && a.black_bar == b.black_bar &&
           a.white_off == b.white_off && a.black_off == b.black_off &&
           std::memcmp(a.points + 1, b.points + 1, 24) == 0;
}

void recompute_preview() {
    g_preview = g_board;
    for (int i = 0; i < g_chosenCount; ++i) {
        bg::apply_submove(g_preview, bg::WHITE,
                          g_chosenSteps[i].from, g_chosenSteps[i].to, g_chosenSteps[i].die);
    }
}

// A destination option from a source point can chain 1..4 dice on the SAME checker
// (e.g. combined 5+3 = 8, or doubles 4+4+4 = 12 in one press!)
struct DestOption {
    int8_t to;
    uint8_t total_die;
    uint8_t step_count;
    bg::SubMove steps[4];
};

// Compute valid next single + combined same-checker options for White given g_preview & g_chosenSteps
struct NextStepInfo {
    int srcPoints[26];
    int srcCount;
    DestOption destsForSrc[26][6];
    int destCountForSrc[26];
    int completedMoveIndex;
};

static NextStepInfo g_stepInfo;

bool can_reach_legal_end(const bg::Board& cur, const int* remDice, int remCount) {
    for (int i = 0; i < g_legal.count; ++i) {
        if (boards_equal(cur, g_legal.moves[i].result)) return true;
    }
    if (remCount == 0) return false;

    int tried[7] = {0};
    for (int r = 0; r < remCount; ++r) {
        int d = remDice[r];
        if (tried[d]) continue;
        tried[d] = 1;

        int nextRem[4];
        int nr = 0;
        bool skipped = false;
        for (int k = 0; k < remCount; ++k) {
            if (!skipped && remDice[k] == d) { skipped = true; continue; }
            nextRem[nr++] = remDice[k];
        }

        if (cur.white_bar > 0) {
            bg::Board nb = cur;
            if (bg::apply_submove(nb, bg::WHITE, 25, 25 - d, d)) {
                if (can_reach_legal_end(nb, nextRem, nr)) return true;
            }
        } else {
            for (int pt = 1; pt <= 24; ++pt) {
                if (cur.points[pt] <= 0) continue;
                int to = (pt - d <= 0) ? 0 : (pt - d);
                bg::Board nb = cur;
                if (bg::apply_submove(nb, bg::WHITE, pt, to, d)) {
                    if (can_reach_legal_end(nb, nextRem, nr)) return true;
                }
            }
        }
    }
    return false;
}

void explore_same_checker_x4(NextStepInfo& info, int origFrom, int curPos,
                             const bg::Board& curB, const int* remDice, int remCount,
                             bg::SubMove* chain, int chainLen) {
    int triedDie[7] = {0};
    for (int r = 0; r < remCount; ++r) {
        int d = remDice[r];
        if (triedDie[d]) continue;
        triedDie[d] = 1;

        int nextRem[4];
        int nr = 0;
        bool skipped = false;
        for (int k = 0; k < remCount; ++k) {
            if (!skipped && remDice[k] == d) { skipped = true; continue; }
            nextRem[nr++] = remDice[k];
        }

        int to = (curPos == 25) ? (25 - d) : ((curPos - d <= 0) ? 0 : (curPos - d));
        bg::Board nb = curB;
        uint8_t hit = 0;
        if (!bg::apply_submove(nb, bg::WHITE, curPos, to, d, &hit)) continue;
        if (!can_reach_legal_end(nb, nextRem, nr)) continue;

        chain[chainLen] = {static_cast<int8_t>(curPos), static_cast<int8_t>(to), static_cast<uint8_t>(d), hit};
        int nextLen = chainLen + 1;

        bool dup = false;
        for (int k = 0; k < info.destCountForSrc[origFrom]; ++k) {
            if (info.destsForSrc[origFrom][k].to == to) { dup = true; break; }
        }
        if (!dup && info.destCountForSrc[origFrom] < 6) {
            if (info.destCountForSrc[origFrom] == 0) {
                info.srcPoints[info.srcCount++] = origFrom;
            }
            DestOption& opt = info.destsForSrc[origFrom][info.destCountForSrc[origFrom]++];
            opt.to = static_cast<int8_t>(to);
            opt.step_count = static_cast<uint8_t>(nextLen);
            uint8_t sum = 0;
            for (int k = 0; k < nextLen; ++k) {
                opt.steps[k] = chain[k];
                sum += chain[k].die;
            }
            opt.total_die = sum;
        }

        if (to > 0 && nr > 0 && nextLen < 4) {
            explore_same_checker_x4(info, origFrom, to, nb, nextRem, nr, chain, nextLen);
        }
    }
}

void compute_next_steps(NextStepInfo& info) {
    info.srcCount = 0;
    info.completedMoveIndex = -1;
    std::memset(info.destCountForSrc, 0, sizeof(info.destCountForSrc));

    for (int i = 0; i < g_legal.count; ++i) {
        if (boards_equal(g_preview, g_legal.moves[i].result) &&
            g_chosenCount == g_legal.moves[i].count) {
            info.completedMoveIndex = i;
            return;
        }
    }

    int allDice[4];
    int allCount = (g_d1 == g_d2) ? 4 : 2;
    if (g_d1 == g_d2) {
        allDice[0] = allDice[1] = allDice[2] = allDice[3] = g_d1;
    } else {
        allDice[0] = g_d1;
        allDice[1] = g_d2;
    }

    int remDice[4];
    int remCount = 0;
    bool usedMask[4] = {false};
    for (int i = 0; i < g_chosenCount; ++i) {
        for (int k = 0; k < allCount; ++k) {
            if (!usedMask[k] && allDice[k] == g_chosenSteps[i].die) {
                usedMask[k] = true;
                break;
            }
        }
    }
    for (int k = 0; k < allCount; ++k) {
        if (!usedMask[k]) remDice[remCount++] = allDice[k];
    }

    int startPt = (g_preview.white_bar > 0) ? 25 : 24;
    int endPt   = (g_preview.white_bar > 0) ? 25 : 1;
    bg::SubMove chain[4];

    for (int pt = startPt; pt >= endPt; --pt) {
        if (pt <= 24 && g_preview.points[pt] <= 0) continue;
        explore_same_checker_x4(info, pt, pt, g_preview, remDice, remCount, chain, 0);
    }
}

void draw_screen(bool forceFull = false) {
    g_gfx.clearScreen(0xFF); // white background

    const int W = 800;
    const int H = 480;
    const int hudH = 28;
    const int boardTop = hudH;
    const int boardBot = H - 4; // Respect X4 bottom bezel margin

    // 1. Top inverted HUD bar (always shows active player profile name clearly!)
    g_gfx.fillRect(0, 0, W, hudH, true);
    char hudLeft[80], hudMid[48], hudRight[64];
    if (g_match.target_points > 0) {
        std::snprintf(hudLeft, sizeof(hudLeft), "%s · M%d %d-%d  W:%d B:%d",
                      g_store.active_name(), g_match.target_points,
                      g_match.white_score, g_match.black_score,
                      g_preview.pip_count(bg::WHITE), g_preview.pip_count(bg::BLACK));
    } else {
        std::snprintf(hudLeft, sizeof(hudLeft), "%s · %d-%d  W:%d B:%d",
                      g_store.active_name(), g_match.white_score, g_match.black_score,
                      g_preview.pip_count(bg::WHITE), g_preview.pip_count(bg::BLACK));
    }
    if (g_match.is_crawford_game) {
        if (g_d1 > 0) std::snprintf(hudMid, sizeof(hudMid), "[%d][%d] CRAWF", g_d1, g_d2);
        else std::snprintf(hudMid, sizeof(hudMid), "CRAWFORD");
    } else {
        if (g_d1 > 0) std::snprintf(hudMid, sizeof(hudMid), "[%d][%d]", g_d1, g_d2);
        else std::snprintf(hudMid, sizeof(hudMid), "[--][--]");
    }

    if (g_gameDecisions > 0) {
        float pr = (g_gameEqLoss / static_cast<float>(g_gameDecisions)) * 500.0f;
        std::snprintf(hudRight, sizeof(hudRight), "Lv%d  |  PR %.1f  |  %d%%",
                      g_aiLevel, pr, g_gpio.getBatteryPercentage());
    } else {
        std::snprintf(hudRight, sizeof(hudRight), "Lv%d  |  PR --  |  %d%%",
                      g_aiLevel, g_gpio.getBatteryPercentage());
    }

    g_gfx.drawText(FONT_SM, 10, 4, hudLeft, false, EpdFontFamily::BOLD);
    g_gfx.drawCenteredText(FONT_SM, 4, hudMid, false, EpdFontFamily::BOLD);
    int rw = g_gfx.getTextWidth(FONT_SM, hudRight, EpdFontFamily::BOLD);
    g_gfx.drawText(FONT_SM, W - rw - 10, 4, hudRight, false, EpdFontFamily::BOLD);

    // 2. Board geometry:
    //    - Left bezel padding = 9px (matches X4 portrait VIEWABLE_MARGIN_TOP)
    //    - Compact numeric Left Bear-Off strip (26px, x=9..35)
    //    - Main board (leftX=40 .. rightEdge=760, halfW=342, ptW=57, barW=36)
    //    - Sleek Right Side-Button Legend Rail (25px, x=768..793)
    const int trayX = 9;
    const int trayW = 26;
    const int leftX = trayX + trayW + 5;            // 40
    const int barW = 36;
    const int ptW = 57;
    const int halfW = ptW * 6;                      // 342
    const int barX = leftX + halfW;                 // 382
    const int rightX = barX + barW;                 // 418 (ends at 760)
    const int railX = rightX + halfW + 8;           // 768
    const int railW = 25;                           // ends at 793 (7px right margin)
    const int yTop = boardTop + 24;                 // y = 52 (clear of 20px top labels at y=29)
    const int yBot = boardBot - 26;                 // y = 450 (leaves y=452..474 for bottom labels)
    const int triH = (yBot - yTop) * 40 / 100;      // ~159px (leaves ~80px open middle band)

    // Outer frame & bar
    g_gfx.drawRect(leftX - 2, yTop - 2, halfW * 2 + barW + 4, (yBot - yTop) + 4, 2, true);
    g_gfx.fillRect(barX, yTop, barW, yBot - yTop, true);

    auto point_geom = [&](int pt, int& cx, bool& isTop) {
        if (g_whiteTop) {
            if (pt >= 1 && pt <= 6)        { cx = leftX + (pt - 1) * ptW + ptW / 2; isTop = true; }
            else if (pt >= 7 && pt <= 12)  { cx = rightX + (pt - 7) * ptW + ptW / 2; isTop = true; }
            else if (pt >= 13 && pt <= 18) { cx = rightX + (18 - pt) * ptW + ptW / 2; isTop = false; }
            else                           { cx = leftX + (24 - pt) * ptW + ptW / 2; isTop = false; }
        } else {
            if (pt >= 19 && pt <= 24)      { cx = leftX + (24 - pt) * ptW + ptW / 2; isTop = true; }
            else if (pt >= 13 && pt <= 18) { cx = rightX + (18 - pt) * ptW + ptW / 2; isTop = true; }
            else if (pt >= 7 && pt <= 12)  { cx = rightX + (pt - 7) * ptW + ptW / 2; isTop = false; }
            else                           { cx = leftX + (pt - 1) * ptW + ptW / 2; isTop = false; }
        }
    };

    // Determine focused point & preview destinations (using static g_stepInfo to save stack!)
    int focusedPt = -1;
    const DestOption* previewDests = nullptr;
    int previewDestCount = 0;

    if (g_phase == PHASE_HUMAN_MOVE) {
        compute_next_steps(g_stepInfo);
        if (g_selectedFrom >= 0 && g_stepInfo.destCountForSrc[g_selectedFrom] > 0) {
            previewDests = g_stepInfo.destsForSrc[g_selectedFrom];
            previewDestCount = g_stepInfo.destCountForSrc[g_selectedFrom];
            focusedPt = previewDests[g_cursorIdx % previewDestCount].to;
        } else if (g_stepInfo.srcCount > 0) {
            focusedPt = g_stepInfo.srcPoints[g_cursorIdx % g_stepInfo.srcCount];
            previewDests = g_stepInfo.destsForSrc[focusedPt];
            previewDestCount = g_stepInfo.destCountForSrc[focusedPt];
        }
    }

    // Draw 24 triangles & point numbers
    for (int pt = 1; pt <= 24; ++pt) {
        int cx = 0;
        bool isTop = true;
        point_geom(pt, cx, isTop);
        int x1 = cx - ptW / 2 + 2;
        int x2 = cx + ptW / 2 - 2;
        int yBase = isTop ? yTop : yBot;
        int yTip = isTop ? (yTop + triH) : (yBot - triH);

        if (pt % 2 == 0) {
            draw_hatched_triangle(x1, x2, yBase, cx, yTip);
        } else {
            g_gfx.drawLine(x1, yBase, cx, yTip, true);
            g_gfx.drawLine(x2, yBase, cx, yTip, true);
        }

        // Focused source/dest highlight box
        if (pt == focusedPt || pt == g_selectedFrom) {
            int bx = cx - ptW / 2 + 1;
            int by = isTop ? yTop + 1 : (yBot - triH);
            g_gfx.drawRect(bx, by, ptW - 2, triH, (pt == focusedPt) ? 3 : 2, true);
        }

        // Point number label (crisp 8pt font centered cleanly in the 24px bands)
        char num[4];
        std::snprintf(num, sizeof(num), "%d", pt);
        int nw = g_gfx.getTextWidth(FONT_XS, num, EpdFontFamily::REGULAR);
        int ny = isTop ? (boardTop + 2) : (yBot + 3);
        g_gfx.drawText(FONT_XS, cx - nw / 2, ny, num, true, EpdFontFamily::REGULAR);
    }

    // Draw checkers on points 1..24
    const int R = 15;
    for (int pt = 1; pt <= 24; ++pt) {
        int val = g_preview.points[pt];
        if (val == 0) continue;
        int cnt = std::abs(val);
        bool isWhite = val > 0;
        int cx = 0;
        bool isTop = true;
        point_geom(pt, cx, isTop);
        int maxDraw = (cnt > 5) ? 5 : cnt;
        int stepY = (cnt > 5) ? 26 : 29;

        for (int i = 0; i < maxDraw; ++i) {
            int cy = isTop ? (yTop + R + 3 + i * stepY) : (yBot - R - 3 - i * stepY);
            if (isWhite) {
                fill_circle(cx, cy, R, false);
                draw_circle(cx, cy, R, 2, true);
            } else {
                fill_circle(cx, cy, R, true);
                draw_circle(cx, cy, R - 2, 1, false);
            }
            if (i == maxDraw - 1 && cnt > 5) {
                char cstr[4];
                std::snprintf(cstr, sizeof(cstr), "%d", cnt);
                int cw = g_gfx.getTextWidth(FONT_SM, cstr, EpdFontFamily::BOLD);
                g_gfx.drawText(FONT_SM, cx - cw / 2, cy - 8, cstr, isWhite, EpdFontFamily::BOLD);
            } else if (i == maxDraw - 1 && !isWhite && ((g_lastAiDestMask >> pt) & 1u)) {
                // Crisp white center dot showing where AI just landed
                fill_circle(cx, cy, 4, false);
            }
        }
    }

    // Draw Bar checkers + Doubling Cube on the Bar
    int barCx = barX + barW / 2;
    for (int i = 0; i < g_preview.white_bar && i < 4; ++i) {
        int cy = g_whiteTop ? (yBot - 60 - i * 30) : (yTop + 60 + i * 30);
        fill_circle(barCx, cy, 14, false);
        draw_circle(barCx, cy, 14, 2, true);
    }
    for (int i = 0; i < g_preview.black_bar && i < 4; ++i) {
        int cy = g_whiteTop ? (yTop + 60 + i * 30) : (yBot - 60 - i * 30);
        fill_circle(barCx, cy, 14, true);
        draw_circle(barCx, cy, 12, 1, false);
    }

    // Doubling Cube tile on the bar (centered when neutral, top/bottom when owned)
    if (!g_match.is_crawford_game) {
        int cubeSize = 28;
        int cubeX = barCx - cubeSize / 2;
        int cubeY = (yTop + yBot) / 2 - cubeSize / 2;
        if (g_match.cube_owner == bg::WHITE) {
            cubeY = g_whiteTop ? (yTop + 12) : (yBot - cubeSize - 12);
        } else if (g_match.cube_owner == bg::BLACK) {
            cubeY = g_whiteTop ? (yBot - cubeSize - 12) : (yTop + 12);
        }
        g_gfx.fillRect(cubeX, cubeY, cubeSize, cubeSize, false);
        g_gfx.drawRect(cubeX, cubeY, cubeSize, cubeSize, 2, true);
        char cnum[4];
        std::snprintf(cnum, sizeof(cnum), "%d", (g_match.cube_value == 1) ? 64 : g_match.cube_value);
        int cw = g_gfx.getTextWidth(FONT_XS, cnum, EpdFontFamily::REGULAR);
        g_gfx.drawText(FONT_XS, barCx - cw / 2, cubeY + 5, cnum, true, EpdFontFamily::REGULAR);
    }

    // Draw compact numeric Bear-Off boxes on LEFT strip (30px wide)
    const int midBoardY = (yTop + yBot) / 2;
    const int wBoxY = g_whiteTop ? yTop : (midBoardY + 4);
    const int bBoxY = g_whiteTop ? (midBoardY + 4) : yTop;
    const int boxH  = (yBot - yTop) / 2 - 4;

    // White bear-off box (outlined white with bold black count)
    g_gfx.drawRect(trayX, wBoxY, trayW, boxH, 2, true);
    {
        char woff[4];
        std::snprintf(woff, sizeof(woff), "%d", g_preview.white_off);
        int ww = g_gfx.getTextWidth(FONT_SM, woff, EpdFontFamily::BOLD);
        g_gfx.drawText(FONT_SM, trayX + (trayW - ww) / 2, wBoxY + boxH / 2 - 10, woff, true, EpdFontFamily::BOLD);
    }

    // Black bear-off box (solid black with bold white count)
    g_gfx.fillRect(trayX, bBoxY, trayW, boxH, true);
    {
        char boff[4];
        std::snprintf(boff, sizeof(boff), "%d", g_preview.black_off);
        int bw = g_gfx.getTextWidth(FONT_SM, boff, EpdFontFamily::BOLD);
        g_gfx.drawText(FONT_SM, trayX + (trayW - bw) / 2, bBoxY + boxH / 2 - 10, boff, false, EpdFontFamily::BOLD);
    }

    // Draw Right Side-Button Legend Rail (4 vertical labels matching the 4 physical edge click-areas)
    {
        const char* btnLabels[4];
        if (g_menuOpen) {
            btnLabels[0] = "OK";
            btnLabels[1] = "BACK";
            btnLabels[2] = "UP";
            btnLabels[3] = "DOWN";
        } else if (g_phase == PHASE_CUBE_OFFER) {
            btnLabels[0] = "TAKE";
            btnLabels[1] = "DROP";
            btnLabels[2] = "";
            btnLabels[3] = "";
        } else if (g_phase == PHASE_GAME_OVER) {
            btnLabels[0] = (g_matchWinner != 0) ? "NEW" : "NEXT";
            btnLabels[1] = "";
            btnLabels[2] = "";
            btnLabels[3] = "MENU";
        } else if (g_phase == PHASE_WAIT_ROLL) {
            btnLabels[0] = "ROLL";
            btnLabels[1] = g_match.can_double(bg::WHITE) ? "DBL" : "";
            btnLabels[2] = "";
            btnLabels[3] = "MENU";
        } else {
            btnLabels[0] = (g_stepInfo.completedMoveIndex >= 0) ? "DONE" : "OK";
            btnLabels[1] = (g_selectedFrom >= 0) ? "BACK" : ((g_chosenCount > 0) ? "UNDO" : "BACK");
            btnLabels[2] = "PREV";
            btnLabels[3] = "NEXT";
        }

        const int railTop = boardTop + 10;
        const int railH = (boardBot - 10) - railTop;
        const int slotH = railH / 4;
        const int pillH = 66; // Compact pill height centered on each physical click area

        for (int i = 0; i < 4; ++i) {
            if (btnLabels[i][0] == '\0') continue;
            int sy = railTop + i * slotH + (slotH - pillH) / 2;
            bool primary = (i == 0);
            if (primary) {
                g_gfx.fillRect(railX, sy, railW, pillH, true);
            } else {
                g_gfx.drawRect(railX, sy, railW, pillH, 1, true);
            }
            int tw = g_gfx.getTextWidth(FONT_XS, btnLabels[i], EpdFontFamily::REGULAR);
            int ty = sy + (pillH + tw) / 2;
            g_gfx.drawTextRotated90CW(FONT_XS, railX + 4, ty, btnLabels[i], !primary, EpdFontFamily::REGULAR);
        }
    }

    // Draw where-to destination beacons (with single or combined die sum!)
    if (previewDests && previewDestCount > 0) {
        for (int i = 0; i < previewDestCount; ++i) {
            int to = previewDests[i].to;
            int die = previewDests[i].total_die;
            bool strong = (g_selectedFrom >= 0 && to == focusedPt);

            int bx = 0, by = 0;
            if (to == 0) {
                bx = trayX + trayW / 2;
                by = g_whiteTop ? (yTop + 90) : (yBot - 90);
            } else {
                bool isTop = true;
                point_geom(to, bx, isTop);
                by = isTop ? (yTop + triH - 14) : (yBot - triH + 14);
            }

            fill_circle(bx, by, 12, strong);
            draw_circle(bx, by, 12, 2, !strong);
            char dstr[4];
            std::snprintf(dstr, sizeof(dstr), "%d", die);
            int dw = g_gfx.getTextWidth(FONT_SM, dstr, EpdFontFamily::BOLD);
            g_gfx.drawText(FONT_SM, bx - dw / 2, by - 8, dstr, !strong, EpdFontFamily::BOLD);
        }
    }

    // 3. On-screen Equity / Coach Bar rendered cleanly inside the open middle band of the board
    if (g_showEquity && !g_menuOpen && g_phase != PHASE_CUBE_OFFER) {
        int midY = (yTop + yBot) / 2 - 14;
        int boxX = leftX + 12;
        int boxW = halfW * 2 + barW - 24;
        g_gfx.fillRect(boxX, midY, boxW, 28, false);
        g_gfx.drawRect(boxX, midY, boxW, 28, 2, true);
        g_gfx.drawCenteredText(FONT_SM, midY + 4, g_eqLine, true, EpdFontFamily::BOLD);
    }

    // 4a. Centered Cube Offer Modal (when AI doubles you!)
    if (g_phase == PHASE_CUBE_OFFER && !g_menuOpen) {
        const int mw = 390;
        const int mh = 176;
        const int mx = (W - mw) / 2;
        const int my = (H - mh) / 2;

        g_gfx.fillRect(mx - 4, my - 4, mw + 8, mh + 8, false);
        g_gfx.drawRect(mx, my, mw, mh, 3, true);
        g_gfx.fillRect(mx, my, mw, 34, true);

        char hdr[48], l1[64], l2[64];
        std::snprintf(hdr, sizeof(hdr), "AI DOUBLES TO %d", g_match.cube_value * 2);
        g_gfx.drawCenteredText(FONT_MD, my + 4, hdr, false, EpdFontFamily::BOLD);

        if (g_match.target_points > 0) {
            std::snprintf(l1, sizeof(l1), "Match to %d:  You %d - %d AI",
                          g_match.target_points, g_match.white_score, g_match.black_score);
        } else {
            std::snprintf(l1, sizeof(l1), "Score:  You %d - %d AI",
                          g_match.white_score, g_match.black_score);
        }
        std::snprintf(l2, sizeof(l2), "Pips:  You %d  vs  AI %d",
                      g_board.pip_count(bg::WHITE), g_board.pip_count(bg::BLACK));

        g_gfx.drawCenteredText(FONT_SM, my + 52, l1, true, EpdFontFamily::BOLD);
        g_gfx.drawCenteredText(FONT_SM, my + 84, l2, true, EpdFontFamily::REGULAR);
        g_gfx.drawLine(mx + 14, my + 124, mx + mw - 14, my + 124, 1, true);
        g_gfx.drawCenteredText(FONT_SM, my + 136, "Top1: TAKE   |   Top2: DROP", true, EpdFontFamily::BOLD);
    }

    // 4b. Centered Modal Overlay Menu (9 items, crisp monochrome)
    if (g_menuOpen) {
        const int mw = 390;
        const int mh = 358;
        const int mx = (W - mw) / 2;
        const int my = (H - mh) / 2;

        g_gfx.fillRect(mx - 4, my - 4, mw + 8, mh + 8, false);
        g_gfx.drawRect(mx, my, mw, mh, 3, true);
        g_gfx.fillRect(mx, my, mw, 32, true);
        g_gfx.drawCenteredText(FONT_MD, my + 3, "BACKGAMMON MENU", false, EpdFontFamily::BOLD);

        char items[MENU_ITEM_COUNT][52];
        std::snprintf(items[0], sizeof(items[0]), "Resume Game");
        std::snprintf(items[1], sizeof(items[1]), "Coach Insights (%d games)", g_store.profile.game_count);
        std::snprintf(items[2], sizeof(items[2]), "Player: %s [%s]", g_store.active_name(), g_store.sdReady ? "SD" : "RAM");
        std::snprintf(items[3], sizeof(items[3]), "AI Level:  Lv%d", g_aiLevel);
        if (g_matchTarget == 0) std::snprintf(items[4], sizeof(items[4]), "Match:  Money (Unlimited)");
        else std::snprintf(items[4], sizeof(items[4]), "Match:  %d Points", g_matchTarget);
        std::snprintf(items[5], sizeof(items[5]), "Equity Coach:  %s", g_showEquity ? "ON" : "OFF");
        std::snprintf(items[6], sizeof(items[6]), "Resign Game");
        std::snprintf(items[7], sizeof(items[7]), "New Match");
        std::snprintf(items[8], sizeof(items[8]), "Sleep Device");

        for (int i = 0; i < MENU_ITEM_COUNT; ++i) {
            int iy = my + 38 + i * 32;
            bool sel = (i == g_menuCursor);
            if (sel) {
                g_gfx.fillRect(mx + 12, iy, mw - 24, 28, true);
            }
            g_gfx.drawText(FONT_SM, mx + 24, iy + 4, items[i], !sel, EpdFontFamily::BOLD);
        }

        g_gfx.drawLine(mx + 12, my + mh - 28, mx + mw - 12, my + mh - 28, 1, true);
        g_gfx.drawCenteredText(FONT_XS, my + mh - 20, "Side:Menu | OK/Back | Prev/Next", true, EpdFontFamily::REGULAR);
    }

    // Refresh display
    bool doFull = forceFull || (++g_fastRefreshCount >= 14);
    if (doFull) g_fastRefreshCount = 0;
    g_gfx.displayBuffer(doFull ? HalDisplay::FULL_REFRESH : HalDisplay::FAST_REFRESH);
}

// ============================================================================
// Full-Screen 800x480 E-Ink Super Coach Insights Screen
// ============================================================================
void draw_insights_screen(bool fullRefresh = true) {
    const int W = 800, H = 480;
    const auto& prof = g_store.profile;
    g_gfx.clearScreen(0xFF);

    // Header bar
    g_gfx.fillRect(0, 0, W, 34, true);
    int totalDec = 0;
    float wpr = prof.weighted_avg_pr(&totalDec);
    char hdr[96];
    if (wpr >= 0.0f) {
        std::snprintf(hdr, sizeof(hdr), "SUPER COACH · %s [%s] · Weighted PR %.1f (%dg / %d dec)",
                      g_store.active_name(), g_store.sdReady ? "SD" : "RAM", wpr, prof.game_count, totalDec);
    } else {
        std::snprintf(hdr, sizeof(hdr), "SUPER COACH · %s [%s] · Play games to build profile",
                      g_store.active_name(), g_store.sdReady ? "SD" : "RAM");
    }
    g_gfx.drawCenteredText(FONT_SM, 6, hdr, false, EpdFontFamily::BOLD);

    // Top-Left: Weighted PR Sparkline (x=14..394, y=44..216)
    const int sx = 14, sy = 44, sw = 380, sh = 172;
    g_gfx.drawRect(sx, sy, sw, sh, 2, true);
    g_gfx.drawText(FONT_SM, sx + 10, sy + 6, "PR Over Time (lower is better)", true, EpdFontFamily::BOLD);

    const int gx = sx + 34, gy = sy + 32, gw = sw - 46, gh = 104;
    g_gfx.drawRect(gx, gy, gw, gh, 1, true);

    if (prof.game_count > 0) {
        static float rawPr[bg_coach::MAX_GAMES];
        static float emaPr[bg_coach::MAX_GAMES];
        float maxPr = 20.0f;
        for (int i = 0; i < prof.game_count; ++i) {
            rawPr[i] = prof.games[i].pr_x10 * 0.1f;
            if (rawPr[i] > maxPr) maxPr = std::ceil(rawPr[i] / 5.0f) * 5.0f;
        }
        prof.compute_ema(emaPr);
        auto yOf = [&](float pr) {
            float c = (pr > maxPr) ? maxPr : pr;
            return gy + 6 + static_cast<int>((c / maxPr) * (gh - 12));
        };
        auto xOf = [&](int i) {
            if (prof.game_count == 1) return gx + gw / 2;
            return gx + 6 + (i * (gw - 12)) / (prof.game_count - 1);
        };

        // Y-axis labels (0, 5, maxPr) + dashed PR 5 line
        int y5 = yOf(5.0f);
        for (int x = gx + 2; x < gx + gw - 2; x += 6) g_gfx.drawLine(x, y5, x + 2, y5, true);
        char lbl[12];
        g_gfx.drawText(FONT_XS, sx + 10, gy + 2, "0", true);
        g_gfx.drawText(FONT_XS, sx + 10, y5 - 6, "5", true);
        std::snprintf(lbl, sizeof(lbl), "%.0f", maxPr);
        g_gfx.drawText(FONT_XS, sx + 6, gy + gh - 14, lbl, true);

        // Raw per-game dots + bold EMA line
        for (int i = 0; i < prof.game_count; ++i) {
            int cx = xOf(i), cy = yOf(rawPr[i]);
            if (prof.games[i].result > 0) fill_circle(cx, cy, 3, true);
            else draw_circle(cx, cy, 3, 1, true);
            if (i > 0) {
                int px = xOf(i - 1), py = yOf(emaPr[i - 1]);
                int nx = xOf(i), ny = yOf(emaPr[i]);
                g_gfx.drawLine(px, py, nx, ny, 2, true);
            }
        }

        auto ov = bg_coach::analyze_curve(rawPr, prof.game_count);
        char tr[96];
        std::snprintf(tr, sizeof(tr), "Trend: %s (%s)", ov.badge, ov.phrase);
        g_gfx.drawText(FONT_XS, sx + 10, sy + sh - 22, tr, true);
    } else {
        g_gfx.drawCenteredText(FONT_XS, gy + 44, "Finish a game to plot PR", true);
    }

    // Top-Right: Top Leaks & Actionable Drills (x=406..786, y=44..216)
    const int tx = 406, ty = 44, tw = 380, th = 172;
    g_gfx.drawRect(tx, ty, tw, th, 2, true);
    g_gfx.drawText(FONT_SM, tx + 10, ty + 6, "Top Leaks & How to Improve", true, EpdFontFamily::BOLD);

    // Rank categories by average loss
    int order[bg_coach::CAT_COUNT];
    int activeCats = 0;
    for (int c = 0; c < bg_coach::CAT_COUNT; ++c) {
        if (prof.cats[c].count >= 2) order[activeCats++] = c;
    }
    for (int i = 1; i < activeCats; ++i) {
        int key = order[i];
        float keyAvg = prof.cats[key].total_loss / prof.cats[key].count;
        int j = i - 1;
        while (j >= 0 && (prof.cats[order[j]].total_loss / prof.cats[order[j]].count) < keyAvg) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }

    if (activeCats == 0) {
        g_gfx.drawText(FONT_XS, tx + 12, ty + 46, "Play a few turns to detect recurring", true);
        g_gfx.drawText(FONT_XS, tx + 12, ty + 66, "weaknesses and per-section trend curves.", true);
    } else {
        int shown = (activeCats < 2) ? activeCats : 2;
        for (int k = 0; k < shown; ++k) {
            int c = order[k];
            const auto& cs = prof.cats[c];
            float pr = (cs.total_loss / cs.count) * 500.0f;
            float histPr[bg_coach::CAT_HIST_MAX];
            for (int h = 0; h < cs.hist_count; ++h) histPr[h] = cs.hist_x1000[h] * 0.5f;
            auto tr = bg_coach::analyze_curve(histPr, cs.hist_count);
            int subC = 0;
            int topS = prof.top_subpattern(c, &subC);

            int by = ty + 32 + k * 66;
            char l1[84], l2[84], l3[84];
            std::snprintf(l1, sizeof(l1), "%d. %s (PR %.1f) · %s", k + 1, bg_coach::cat_name(c), pr, tr.badge);
            if (topS >= 0 && subC > 0) {
                std::snprintf(l2, sizeof(l2), "   Fail: %s (%dx)", bg_coach::sub_label(topS), subC);
                std::snprintf(l3, sizeof(l3), "   Fix: %s", bg_coach::sub_drill(topS));
            } else {
                std::snprintf(l2, sizeof(l2), "   Trend: %s", tr.phrase);
                std::snprintf(l3, sizeof(l3), "   Fix: %s", bg_coach::cat_default_drill(c));
            }
            g_gfx.drawText(FONT_XS, tx + 10, by, l1, true);
            g_gfx.drawText(FONT_XS, tx + 10, by + 18, l2, true);
            g_gfx.drawText(FONT_XS, tx + 10, by + 36, l3, true);
        }
    }

    // Bottom Half: 3 Category Coach Cards per page (3 pages x 3 = 9 categories)
    const int page = g_insightsPage % 3;
    const int cardY = 226, cardH = 216, cardW = 248, gap = 14;
    for (int slot = 0; slot < 3; ++slot) {
        int c = page * 3 + slot;
        if (c >= bg_coach::CAT_COUNT) break;
        const auto& cs = prof.cats[c];
        int cx = 14 + slot * (cardW + gap);
        g_gfx.drawRect(cx, cardY, cardW, cardH, 2, true);
        g_gfx.fillRect(cx, cardY, cardW, 24, true);

        char chdr[48];
        if (cs.count > 0) {
            float pr = (cs.total_loss / cs.count) * 500.0f;
            std::snprintf(chdr, sizeof(chdr), "%s · %.1f", bg_coach::cat_name(c), pr);
        } else {
            std::snprintf(chdr, sizeof(chdr), "%s · --", bg_coach::cat_name(c));
        }
        g_gfx.drawText(FONT_XS, cx + 6, cardY + 4, chdr, false);

        if (cs.count == 0) {
            g_gfx.drawText(FONT_XS, cx + 8, cardY + 40, "No decisions yet.", true);
            g_gfx.drawText(FONT_XS, cx + 8, cardY + 64, bg_coach::cat_default_drill(c), true);
            continue;
        }

        // Mini sparkline inside card
        float histPr[bg_coach::CAT_HIST_MAX];
        float maxH = 18.0f;
        for (int h = 0; h < cs.hist_count; ++h) {
            histPr[h] = cs.hist_x1000[h] * 0.5f;
            if (histPr[h] > maxH) maxH = histPr[h];
        }
        const int mx0 = cx + 8, my0 = cardY + 32, mw0 = cardW - 16, mh0 = 36;
        g_gfx.drawRect(mx0, my0, mw0, mh0, 1, true);
        if (cs.hist_count >= 2) {
            for (int h = 1; h < cs.hist_count; ++h) {
                int x1 = mx0 + 3 + ((h - 1) * (mw0 - 6)) / (cs.hist_count - 1);
                int x2 = mx0 + 3 + (h * (mw0 - 6)) / (cs.hist_count - 1);
                int y1 = my0 + 4 + static_cast<int>((histPr[h - 1] / maxH) * (mh0 - 8));
                int y2 = my0 + 4 + static_cast<int>((histPr[h] / maxH) * (mh0 - 8));
                g_gfx.drawLine(x1, y1, x2, y2, 2, true);
            }
        }

        auto tr = bg_coach::analyze_curve(histPr, cs.hist_count);
        int subC = 0;
        int topS = prof.top_subpattern(c, &subC);

        char tline[64], fline[64];
        std::snprintf(tline, sizeof(tline), "%s (%d dec)", tr.badge, cs.count);
        g_gfx.drawText(FONT_XS, cx + 8, cardY + 76, tline, true);
        g_gfx.drawText(FONT_XS, cx + 8, cardY + 96, tr.phrase, true);

        if (topS >= 0 && subC > 0) {
            std::snprintf(fline, sizeof(fline), "Fail: %s (%dx)", bg_coach::sub_label(topS), subC);
        } else {
            std::snprintf(fline, sizeof(fline), "Fail: none recurring yet");
        }
        g_gfx.drawText(FONT_XS, cx + 8, cardY + 120, fline, true);

        // Two-line wrap for drill text
        const char* drill = (topS >= 0 && subC > 0) ? bg_coach::sub_drill(topS) : bg_coach::cat_default_drill(c);
        char d1[38], d2[44];
        int split = 32;
        int dlen = static_cast<int>(std::strlen(drill));
        if (dlen <= split) {
            std::snprintf(d1, sizeof(d1), "%s", drill);
            d2[0] = '\0';
        } else {
            while (split > 16 && drill[split] != ' ') split--;
            std::snprintf(d1, sizeof(d1), "%.*s", split, drill);
            std::snprintf(d2, sizeof(d2), "%s", drill + split + (drill[split] == ' ' ? 1 : 0));
        }
        g_gfx.drawText(FONT_XS, cx + 8, cardY + 144, "Improve:", true);
        g_gfx.drawText(FONT_XS, cx + 8, cardY + 164, d1, true);
        if (d2[0]) g_gfx.drawText(FONT_XS, cx + 8, cardY + 184, d2, true);
    }

    // Footer bar
    char ftr[80];
    std::snprintf(ftr, sizeof(ftr), "Page %d/3  |  PREV / NEXT: Categories  |  BACK / OK: Return to Board", page + 1);
    g_gfx.drawCenteredText(FONT_XS, H - 24, ftr, true);

    g_gfx.displayBuffer(fullRefresh ? HalDisplay::FULL_REFRESH : HalDisplay::FAST_REFRESH);
}

void start_next_game_in_match(bool fullRefresh = true) {
    g_board.reset();
    g_preview = g_board;
    g_match.start_next_game();
    g_d1 = g_d2 = 0;
    g_chosenCount = 0;
    g_selectedFrom = -1;
    g_cursorIdx = 0;
    g_lastAiDestMask = 0;
    g_isOpeningRoll = true;
    g_gameEqLoss = 0.0f;
    g_gameDecisions = 0;
    g_gameBlunders = 0;
    g_gamePlyCount = 0;
    g_phase = PHASE_WAIT_ROLL;
    if (g_match.is_crawford_game) {
        std::snprintf(g_eqLine, sizeof(g_eqLine), "Crawford game (no cube)! Press ROLL.");
    } else if (g_match.target_points > 0) {
        std::snprintf(g_eqLine, sizeof(g_eqLine), "Match to %d (%d-%d). Press ROLL.",
                      g_match.target_points, g_match.white_score, g_match.black_score);
    } else {
        std::snprintf(g_eqLine, sizeof(g_eqLine), "Score %d-%d. Press ROLL.",
                      g_match.white_score, g_match.black_score);
    }
    draw_screen(fullRefresh);
}

void start_new_game() {
    g_match.reset_match(g_matchTarget);
    g_matchWinner = 0;
    g_gameEqLoss = 0.0f;
    g_gameDecisions = 0;
    g_gameBlunders = 0;
    g_gamePlyCount = 0;
    g_totalEqLoss = 0.0f;
    g_gradedDecisions = 0;
    g_blunders = 0;
    start_next_game_in_match(true);
}

void finish_game(bg::Player winner, int basePoints, const char* reason) {
    int pts = basePoints * g_match.cube_value;
    g_matchWinner = g_match.record_game_win(winner, pts);
    g_phase = PHASE_GAME_OVER;
    float gamePr = (g_gameDecisions > 0) ? (g_gameEqLoss / g_gameDecisions) * 500.0f : 0.0f;
    if (g_gameDecisions > 0) {
        g_store.profile.record_game(gamePr, g_gameDecisions, g_gameBlunders, (winner == bg::WHITE) ? 1 : -1);
        g_store.save_active();
    }
    float matchPr = (g_gradedDecisions > 0) ? (g_totalEqLoss / g_gradedDecisions) * 500.0f : gamePr;
    if (g_matchWinner != 0) {
        std::snprintf(g_eqLine, sizeof(g_eqLine), "%s WINS MATCH %d-%d! PR %.1f",
                      (g_matchWinner > 0) ? "YOU" : "AI",
                      g_match.white_score, g_match.black_score, matchPr);
    } else {
        std::snprintf(g_eqLine, sizeof(g_eqLine), "%s +%d (%s) · %d-%d · PR %.1f · OK:next",
                      (winner == bg::WHITE) ? "You" : "AI", pts, reason,
                      g_match.white_score, g_match.black_score, gamePr);
    }
    draw_screen(true);
}

void offer_human_double() {
    if (!g_match.can_double(bg::WHITE)) return;
    bg::CubeDecision dec = bg::evaluate_cube_decision(g_board, g_match, bg::WHITE);
    if (dec.opp_should_take) {
        g_match.apply_double_accepted(bg::WHITE);
        if (g_showEquity) {
            const char* note = dec.should_double ? "Good double!" : (dec.too_good ? "Too good!" : "Early double");
            std::snprintf(g_eqLine, sizeof(g_eqLine), "AI TAKES (Cube %d) · %s · ROLL",
                          g_match.cube_value, note);
        } else {
            std::snprintf(g_eqLine, sizeof(g_eqLine), "AI TAKES (Cube %d)! Press ROLL.", g_match.cube_value);
        }
        draw_screen();
    } else {
        finish_game(bg::WHITE, 1, "AI dropped");
    }
}

void begin_human_roll() {
    g_d1 = roll_die();
    g_d2 = roll_die();
    if (g_isOpeningRoll) {
        while (g_d2 == g_d1) g_d2 = roll_die();
        g_isOpeningRoll = false;
    }
    g_chosenCount = 0;
    g_selectedFrom = -1;
    g_cursorIdx = 0;
    g_preview = g_board;

    bg::generate_legal_moves(g_board, g_d1, g_d2, g_legal);
    if (g_legal.count == 0) {
        std::snprintf(g_eqLine, sizeof(g_eqLine), "Rolled %d-%d: Danced! Passing to AI...", g_d1, g_d2);
        g_board.turn = bg::BLACK;
        g_preview = g_board;
        g_phase = PHASE_AI_TURN;
        draw_screen();
        return;
    }

    // Precompute Coach analysis (Level 2 = 0-ply v3, PR 2.9, ~50ms on ESP32-C3!)
    if (g_showEquity && g_legal.count > 1) {
        uint32_t ct0 = millis();
        g_coachStats = bg::search_best_move(g_board, g_legal, 2, next_rand());
        Serial.printf("[COACH] 0-ply %d moves in %lu ms\n", g_legal.count, static_cast<unsigned long>(millis() - ct0));
        for (int i = 0; i < g_legal.count; ++i) {
            g_legalEq0[i] = bg::evaluate_board(g_legal.moves[i].result, bg::WHITE);
            for (int t = 0; t < g_coachStats.top_count; ++t) {
                if (g_coachStats.top_moves[t].move_index == i) {
                    g_legalEq0[i] = g_coachStats.top_moves[t].equity;
                    break;
                }
            }
        }
    }

    g_phase = PHASE_HUMAN_MOVE;
    draw_screen();
}

void run_ai_turn(bool skipCubeCheck = false) {
    // Check if AI wants to offer a double before rolling!
    if (!skipCubeCheck && g_match.can_double(bg::BLACK)) {
        g_pendingAiCube = bg::evaluate_cube_decision(g_board, g_match, bg::BLACK);
        if (g_pendingAiCube.should_double) {
            g_phase = PHASE_CUBE_OFFER;
            draw_screen();
            return;
        }
    }

    int ai_d1 = roll_die();
    int ai_d2 = roll_die();
    g_d1 = ai_d1;
    g_d2 = ai_d2;
    g_lastAiDestMask = 0;
    bg::generate_legal_moves(g_board, ai_d1, ai_d2, g_legal);

    char aiSummary[80];
    if (g_legal.count == 0) {
        g_board.turn = bg::WHITE;
        g_preview = g_board;
        std::snprintf(aiSummary, sizeof(aiSummary), "AI %d-%d: danced", ai_d1, ai_d2);
    } else {
        uint32_t t0 = millis();
        bg::SearchStats st = bg::search_best_move(g_board, g_legal, g_aiLevel, next_rand());
        uint32_t dt = millis() - t0;
        const bg::MoveSeq& seq = g_legal.moves[st.best_move_index];
        for (int s = 0; s < seq.count; ++s) {
            if (seq.steps[s].to >= 1 && seq.steps[s].to <= 24) {
                g_lastAiDestMask |= (1u << seq.steps[s].to);
            }
        }
        char mstr[40];
        format_seq(seq, bg::BLACK, mstr, sizeof(mstr));
        g_board = seq.result;
        g_preview = g_board;
        std::snprintf(aiSummary, sizeof(aiSummary), "AI %d-%d: %s [%lums]",
                      ai_d1, ai_d2, mstr, static_cast<unsigned long>(dt));
    }

    int res = g_board.game_result();
    g_gamePlyCount++;
    if (res != 0) {
        const char* r = (std::abs(res) == 3) ? "BG" : (std::abs(res) == 2) ? "Gammon" : "Win";
        finish_game((res > 0) ? bg::WHITE : bg::BLACK, std::abs(res), r);
        return;
    }

    // Smart Auto-Roll: if White can't double OR isn't meaningfully ahead (< +0.15 eq),
    // roll White's dice immediately in the same e-ink refresh!
    float w_eq = bg::evaluate_board(g_board, bg::WHITE);
    bool pauseForCube = g_match.can_double(bg::WHITE) && (w_eq >= 0.15f);
    if (!pauseForCube) {
        std::snprintf(g_eqLine, sizeof(g_eqLine), "%s", aiSummary);
        begin_human_roll();
    } else {
        std::snprintf(g_eqLine, sizeof(g_eqLine), "%s | ROLL or DBL", aiSummary);
        g_phase = PHASE_WAIT_ROLL;
        draw_screen();
    }
}

void confirm_human_move(int moveIdx) {
    if (g_showEquity && g_legal.count > 1) {
        float bestEq = g_coachStats.best_equity;
        float playedEq = g_legalEq0[moveIdx];
        float loss = bestEq - playedEq;
        if (loss < 0.0f) loss = 0.0f;
        g_gameEqLoss += loss;
        g_gameDecisions++;
        if (loss >= 0.14f) g_gameBlunders++;
        g_totalEqLoss += loss;
        g_gradedDecisions++;
        if (loss >= 0.14f) g_blunders++;

        // Classify move into Super Coach category + sub-pattern & persist
        bg_coach::Category cat = bg_coach::CAT_GENERAL;
        int subIdx = bg_coach::SUB_FLEXIBILITY;
        char whyStr[32] = "";
        bg_coach::classify_move(g_board, g_gamePlyCount,
                                g_legal.moves[moveIdx],
                                g_legal.moves[g_coachStats.best_move_index],
                                cat, subIdx, whyStr, sizeof(whyStr));
        g_store.profile.record_decision(cat, loss, subIdx);

        char bestStr[40];
        format_seq(g_legal.moves[g_coachStats.best_move_index], bg::WHITE, bestStr, sizeof(bestStr));
        if (moveIdx == g_coachStats.best_move_index || loss < 0.015f) {
            std::snprintf(g_eqLine, sizeof(g_eqLine), "EQ %+.2f | Best play! (-0.00)", playedEq);
        } else {
            const char* grade = (loss < 0.045f) ? "Good" : (loss < 0.085f) ? "Inacc" : (loss < 0.14f) ? "Mistake" : "BLUNDER";
            if (loss >= 0.045f && whyStr[0]) {
                std::snprintf(g_eqLine, sizeof(g_eqLine), "%s (-%.2f) best %s · %s",
                              grade, loss, bestStr, whyStr);
            } else {
                std::snprintf(g_eqLine, sizeof(g_eqLine), "EQ %+.2f | %s (-%.2f) best: %s",
                              playedEq, grade, loss, bestStr);
            }
        }
    }

    g_board = g_legal.moves[moveIdx].result;
    g_preview = g_board;
    g_chosenCount = 0;
    g_selectedFrom = -1;
    g_cursorIdx = 0;

    int res = g_board.game_result();
    g_gamePlyCount++;
    if (res != 0) {
        const char* r = (std::abs(res) == 3) ? "BG" : (std::abs(res) == 2) ? "Gammon" : "Win";
        finish_game((res > 0) ? bg::WHITE : bg::BLACK, std::abs(res), r);
    } else {
        g_phase = PHASE_AI_TURN;
        draw_screen();
    }
}

} // namespace

void setup() {
    Serial.begin(115200);
    delay(150);
    Serial.println("[BOOT] 1 gpio.begin");
    g_gpio.begin();
    Serial.println("[BOOT] 2 display.begin");
    g_display.begin();

    Serial.println("[BOOT] 3 gfx fonts");
    g_gfx.setOrientation(GfxRenderer::LandscapeCounterClockwise);
    g_gfx.insertFont(FONT_XS, EpdFontFamily(&g_fontXsReg));
    g_gfx.insertFont(FONT_SM, EpdFontFamily(&g_fontSmReg, &g_fontSmBold));
    g_gfx.insertFont(FONT_MD, EpdFontFamily(&g_fontMdReg, &g_fontMdBold));

    // Seed RNG from hardware timer / ESP32 RNG
    g_rng = static_cast<uint32_t>(esp_random()) ^ static_cast<uint32_t>(micros());
    if (g_rng == 0) g_rng = 0xCAFEBABEu;

    // Initialize SD card multi-player Super Coach store (falls back cleanly to RAM if no SD)
    Serial.println("[BOOT] 4 sd store.begin");
    g_store.begin();

    Serial.println("[BOOT] 5 start_new_game");
    start_new_game();
    Serial.println("[BOOT] 6 ready");
}

// Procedural Persian / Turkish Tavla marquetry rosette sleep screen (800 x 480)
// Every sleep generates a fresh random Khatam / Tavla geometric composition!
void draw_rosette_star(int cx, int cy, int rOuter, int rInner, int points, bool invert, float rotOffset = 0.0f) {
    constexpr float PI_F = 3.14159265f;
    for (int i = 0; i < points; ++i) {
        float a0 = rotOffset + (2.0f * PI_F * i) / points;
        float aMid = rotOffset + (2.0f * PI_F * (i + 0.5f)) / points;
        float aPrev = rotOffset + (2.0f * PI_F * (i - 0.5f)) / points;

        int xTip = cx + static_cast<int>(rOuter * std::cos(a0));
        int yTip = cy + static_cast<int>(rOuter * std::sin(a0));
        int xL   = cx + static_cast<int>(rInner * std::cos(aPrev));
        int yL   = cy + static_cast<int>(rInner * std::sin(aPrev));
        int xR   = cx + static_cast<int>(rInner * std::cos(aMid));
        int yR   = cy + static_cast<int>(rInner * std::sin(aMid));

        int xs1[3] = {cx, xTip, xL};
        int ys1[3] = {cy, yTip, yL};
        g_gfx.fillPolygon(xs1, ys1, 3, !invert);

        int xs2[3] = {cx, xTip, xR};
        int ys2[3] = {cy, yTip, yR};
        g_gfx.fillPolygon(xs2, ys2, 3, invert);

        g_gfx.drawLine(xL, yL, xTip, yTip, true);
        g_gfx.drawLine(xR, yR, xTip, yTip, true);
        g_gfx.drawLine(cx, cy, xTip, yTip, true);
    }
}

void draw_marquetry_border(int W, int H, int borderStyle) {
    g_gfx.drawRect(8, 8, W - 16, H - 16, 3, true);
    g_gfx.drawRect(14, 14, W - 28, H - 28, 1, true);
    g_gfx.drawRect(30, 30, W - 60, H - 60, 1, true);
    g_gfx.drawRect(34, 34, W - 68, H - 68, 2, true);

    const int step = (borderStyle == 2) ? 12 : 16;
    for (int x = 14; x <= W - 30; x += step) {
        int xm = x + step / 2;
        if (borderStyle == 0) {
            // Classic Khatam diamonds
            int xsT[4] = {xm, x + step, xm, x};
            int ysT[4] = {15, 22, 29, 22};
            g_gfx.fillPolygon(xsT, ysT, 4, true);
            int ysB[4] = {H - 29, H - 22, H - 15, H - 22};
            g_gfx.fillPolygon(xsT, ysB, 4, true);
        } else if (borderStyle == 1) {
            // Alternating sawtooth / chevron triangles
            int xsT[3] = {x, x + step, xm};
            int ysT[3] = {15, 15, 29};
            g_gfx.fillPolygon(xsT, ysT, 3, true);
            int ysB[3] = {H - 15, H - 15, H - 29};
            g_gfx.fillPolygon(xsT, ysB, 3, true);
        } else {
            // Checkerboard marquetry inlay
            bool dark = ((x / step) % 2) == 0;
            g_gfx.fillRect(x, 15, step, 7, dark);
            g_gfx.fillRect(x, 22, step, 7, !dark);
            g_gfx.fillRect(x, H - 29, step, 7, !dark);
            g_gfx.fillRect(x, H - 22, step, 7, dark);
        }
    }
    for (int y = 30; y <= H - 46; y += step) {
        int ym = y + step / 2;
        if (borderStyle == 0) {
            int xsL[4] = {22, 29, 22, 15};
            int ysL[4] = {y, ym, y + step, ym};
            g_gfx.fillPolygon(xsL, ysL, 4, true);
            int xsR[4] = {W - 22, W - 15, W - 22, W - 29};
            g_gfx.fillPolygon(xsR, ysL, 4, true);
        } else if (borderStyle == 1) {
            int xsL[3] = {15, 15, 29};
            int ysL[3] = {y, y + step, ym};
            g_gfx.fillPolygon(xsL, ysL, 3, true);
            int xsR[3] = {W - 15, W - 15, W - 29};
            g_gfx.fillPolygon(xsR, ysL, 3, true);
        } else {
            bool dark = ((y / step) % 2) == 0;
            g_gfx.fillRect(15, y, 7, step, dark);
            g_gfx.fillRect(22, y, 7, step, !dark);
            g_gfx.fillRect(W - 29, y, 7, step, !dark);
            g_gfx.fillRect(W - 22, y, 7, step, dark);
        }
    }

    const int cPts[4][2] = {{36, 36}, {W - 36, 36}, {36, H - 36}, {W - 36, H - 36}};
    for (int i = 0; i < 4; ++i) {
        int sx = (cPts[i][0] < W / 2) ? 1 : -1;
        int sy = (cPts[i][1] < H / 2) ? 1 : -1;
        int x0 = cPts[i][0];
        int y0 = cPts[i][1];
        for (int k = 0; k < 5; ++k) {
            float a = (1.5707963f * k) / 4.0f;
            int x1 = x0 + static_cast<int>(sx * 54 * std::cos(a));
            int y1 = y0 + static_cast<int>(sy * 54 * std::sin(a));
            g_gfx.drawLine(x0, y0, x1, y1, true);
        }
        g_gfx.drawLine(x0 + sx * 42, y0, x0, y0 + sy * 42, true);
        int xs2[3] = {x0, x0 + sx * 24, x0};
        int ys2[3] = {y0, y0, y0 + sy * 24};
        g_gfx.fillPolygon(xs2, ys2, 3, true);
    }
}

void enter_sleep_with_marquetry() {
    const int W = 800;
    const int H = 480;
    const int cx = W / 2;
    const int cy = H / 2;

    // Seed fresh variation from hardware RNG every sleep!
    uint32_t s = static_cast<uint32_t>(esp_random()) ^ static_cast<uint32_t>(micros());
    auto pick = [&](uint32_t n) -> int {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        return static_cast<int>(s % n);
    };

    const int mainPtsChoices[4] = {8, 10, 12, 16};
    const int mainPts   = mainPtsChoices[pick(4)];
    const int outerPetals = mainPts * (pick(2) == 0 ? 2 : 1);
    const int innerPts  = (pick(2) == 0) ? mainPts : (mainPts / 2);
    const int sidePts   = (pick(2) == 0) ? 8 : 6;
    const int borderStyle = pick(3); // 0=diamonds, 1=chevrons, 2=checkerboard
    const bool invMain  = (pick(2) == 1);
    const bool invInner = !invMain;
    const float rotHalf = 3.14159265f / static_cast<float>(mainPts);
    const float mainRot = (pick(2) == 1) ? rotHalf : 0.0f;
    const int rInnerRatio = 58 + pick(24); // varies star sharpness!

    g_gfx.clearScreen(0xFF);
    draw_marquetry_border(W, H, borderStyle);

    // Flanking side medallions (either twin rosettes or elongated Persian diamonds)
    const bool diamondSides = (pick(2) == 1);
    const int sideX[2] = {142, W - 142};
    for (int i = 0; i < 2; ++i) {
        int sx = sideX[i];
        if (diamondSides) {
            int dx1[4] = {sx, sx + 64, sx, sx - 64};
            int dy1[4] = {cy - 92, cy, cy + 92, cy};
            g_gfx.drawLine(dx1[0], dy1[0], dx1[1], dy1[1], 2, true);
            g_gfx.drawLine(dx1[1], dy1[1], dx1[2], dy1[2], 2, true);
            g_gfx.drawLine(dx1[2], dy1[2], dx1[3], dy1[3], 2, true);
            g_gfx.drawLine(dx1[3], dy1[3], dx1[0], dy1[0], 2, true);
            draw_rosette_star(sx, cy, 48, 20, sidePts, invMain, mainRot);
            fill_circle(sx, cy, 14, false);
            draw_circle(sx, cy, 14, 2, true);
            fill_circle(sx, cy, 5, true);
        } else {
            draw_circle(sx, cy, 74, 2, true);
            draw_circle(sx, cy, 68, 1, true);
            draw_rosette_star(sx, cy, 66, 28, sidePts, invMain, mainRot);
            fill_circle(sx, cy, 24, false);
            draw_circle(sx, cy, 24, 2, true);
            draw_rosette_star(sx, cy, 22, 10, sidePts, invInner, 0.0f);
            fill_circle(sx, cy, 6, true);
        }
    }

    // Connecting marquetry spears between side medallions and center rosette
    for (int dir : {-1, 1}) {
        int x1 = cx + dir * 184;
        int x2 = cx + dir * 212;
        int x3 = cx + dir * 238;
        int xs[4] = {x1, x2, x3, x2};
        int ys[4] = {cy, cy - 12, cy, cy + 12};
        g_gfx.fillPolygon(xs, ys, 4, true);
    }

    // Grand Central Shamsa / Khatam Rosette
    draw_circle(cx, cy, 174, 3, true);
    draw_circle(cx, cy, 166, 1, true);

    draw_rosette_star(cx, cy, 164, 134, outerPetals, invInner, 0.0f);
    fill_circle(cx, cy, 132, false);
    draw_circle(cx, cy, 132, 2, true);

    draw_rosette_star(cx, cy, 128, rInnerRatio, mainPts, invMain, mainRot);
    fill_circle(cx, cy, 62, false);
    draw_circle(cx, cy, 62, 2, true);

    draw_rosette_star(cx, cy, 58, 26, innerPts, invInner, rotHalf);
    fill_circle(cx, cy, 24, false);
    draw_circle(cx, cy, 24, 2, true);

    draw_rosette_star(cx, cy, 20, 9, (innerPts >= 6) ? innerPts : 6, invMain, 0.0f);
    fill_circle(cx, cy, 5, true);

    g_gfx.displayBuffer(HalDisplay::FULL_REFRESH);
    delay(250);
    g_display.deepSleep();
    g_gpio.startDeepSleep();
}

void trigger_hint() {
    if (g_phase != PHASE_HUMAN_MOVE || g_coachStats.top_count <= 0) return;
    g_showEquity = true;
    char s1[36], s2[36];
    format_seq(g_legal.moves[g_coachStats.top_moves[0].move_index], bg::WHITE, s1, sizeof(s1));
    if (g_coachStats.top_count >= 2) {
        format_seq(g_legal.moves[g_coachStats.top_moves[1].move_index], bg::WHITE, s2, sizeof(s2));
        std::snprintf(g_eqLine, sizeof(g_eqLine), "HINT: #1 %s (%+.2f) | #2 %s (%+.2f)",
                      s1, g_coachStats.top_moves[0].equity, s2, g_coachStats.top_moves[1].equity);
    } else {
        std::snprintf(g_eqLine, sizeof(g_eqLine), "HINT: #1 %s (%+.2f)",
                      s1, g_coachStats.top_moves[0].equity);
    }
}

void loop() {
    g_gpio.update();

    static unsigned long lastHeartbeat = 0;
    if (millis() - lastHeartbeat >= 5000) {
        lastHeartbeat = millis();
        Serial.printf("[LOOP] alive ms=%lu phase=%d menu=%d ins=%d\n",
                      lastHeartbeat, static_cast<int>(g_phase), g_menuOpen ? 1 : 0, g_insightsOpen ? 1 : 0);
    }
    if (g_gpio.wasAnyPressed()) {
        for (uint8_t b = 0; b <= HalGPIO::BTN_POWER; ++b) {
            if (g_gpio.wasPressed(b)) {
                Serial.printf("[BTN] pressed id=%u phase=%d\n", b, static_cast<int>(g_phase));
            }
        }
    }

    // Long-press POWER -> save profile + marquetry lock screen + clean deep sleep
    if (g_gpio.isPressed(HalGPIO::BTN_POWER) && g_gpio.getHeldTime() > 1200) {
        Serial.println("[SLEEP] power long-press -> saving & sleeping");
        g_store.save_active();
        enter_sleep_with_marquetry();
    }

    // Super Coach Insights full-screen navigation
    const bool menuPressed = g_gpio.wasPressed(KEY_MENU_A) || g_gpio.wasPressed(KEY_MENU_B);
    if (g_insightsOpen) {
        if (g_gpio.wasPressed(KEY_PREV)) {
            g_insightsPage = (g_insightsPage + 2) % 3;
            draw_insights_screen(false);
        } else if (g_gpio.wasPressed(KEY_NEXT)) {
            g_insightsPage = (g_insightsPage + 1) % 3;
            draw_insights_screen(false);
        } else if (g_gpio.wasPressed(KEY_BACK) || g_gpio.wasPressed(KEY_OK) || menuPressed) {
            g_insightsOpen = false;
            draw_screen(true);
        }
        delay(15);
        return;
    }

    // Overlay Menu handling
    if (g_menuOpen) {
        if (g_gpio.wasPressed(KEY_PREV)) {
            g_menuCursor = (g_menuCursor + MENU_ITEM_COUNT - 1) % MENU_ITEM_COUNT;
            draw_screen();
        } else if (g_gpio.wasPressed(KEY_NEXT)) {
            g_menuCursor = (g_menuCursor + 1) % MENU_ITEM_COUNT;
            draw_screen();
        } else if (g_gpio.wasPressed(KEY_BACK) || menuPressed) {
            g_menuOpen = false;
            draw_screen();
        } else if (g_gpio.wasPressed(KEY_OK)) {
            switch (g_menuCursor) {
                case 0: // Resume
                    g_menuOpen = false;
                    draw_screen();
                    break;
                case 1: // Coach Insights
                    g_menuOpen = false;
                    g_insightsOpen = true;
                    g_insightsPage = 0;
                    draw_insights_screen(true);
                    break;
                case 2: // Switch Player Profile (SD)
                    g_store.switch_profile(g_store.activeIdx + 1);
                    draw_screen();
                    break;
                case 3: // Cycle AI Level 1..4
                    g_aiLevel = (g_aiLevel % 4) + 1;
                    draw_screen();
                    break;
                case 4: // Cycle Match target: 0 (Money) -> 3 -> 5 -> 7
                    if (g_matchTarget == 0) g_matchTarget = 3;
                    else if (g_matchTarget == 3) g_matchTarget = 5;
                    else if (g_matchTarget == 5) g_matchTarget = 7;
                    else g_matchTarget = 0;
                    g_menuOpen = false;
                    start_new_game();
                    break;
                case 5: // Toggle Equity Coach
                    g_showEquity = !g_showEquity;
                    draw_screen();
                    break;
                case 6: // Resign Game (exact single / gammon / backgammon stake)
                    g_menuOpen = false;
                    if (g_phase != PHASE_GAME_OVER) {
                        int stake = 1;
                        if (g_board.white_off == 0) {
                            bool inOpp = (g_board.white_bar > 0);
                            for (int pt = 19; pt <= 24; ++pt) {
                                if (g_board.points[pt] > 0) inOpp = true;
                            }
                            stake = inOpp ? 3 : 2;
                        }
                        const char* lbl = (stake == 3) ? "resigned BG" : (stake == 2) ? "resigned G" : "resigned";
                        finish_game(bg::BLACK, stake, lbl);
                    } else {
                        draw_screen();
                    }
                    break;
                case 7: // New Match
                    g_menuOpen = false;
                    start_new_game();
                    break;
                case 8: // Sleep
                    g_store.save_active();
                    enter_sleep_with_marquetry();
                    break;
            }
        }
        delay(15);
        return;
    }

    if (g_phase == PHASE_AI_TURN) {
        run_ai_turn(false);
        return;
    }

    // Open Overlay Menu via top/side rocker
    if (menuPressed) {
        g_menuOpen = true;
        g_menuCursor = 0;
        draw_screen();
        delay(15);
        return;
    }

    // AI Cube Offer: Top1 = TAKE, Top2 = DROP
    if (g_phase == PHASE_CUBE_OFFER) {
        if (g_gpio.wasPressed(KEY_OK)) {
            g_match.apply_double_accepted(bg::BLACK);
            g_store.profile.record_decision(bg_coach::CAT_CUBE, g_pendingAiCube.opp_should_take ? 0.0f : 0.12f, bg_coach::SUB_CUBE_ERROR);
            if (g_showEquity) {
                std::snprintf(g_eqLine, sizeof(g_eqLine), "You TOOK (%s) · Cube %d",
                              g_pendingAiCube.opp_should_take ? "Correct Take" : "Error: Drop!",
                              g_match.cube_value);
            }
            g_phase = PHASE_AI_TURN;
            run_ai_turn(true); // AI now rolls with the accepted cube!
        } else if (g_gpio.wasPressed(KEY_BACK)) {
            g_store.profile.record_decision(bg_coach::CAT_CUBE, g_pendingAiCube.opp_should_take ? 0.12f : 0.0f, bg_coach::SUB_CUBE_ERROR);
            const char* note = g_pendingAiCube.opp_should_take ? "Dropped (Takeable!)" : "Good Drop";
            finish_game(bg::BLACK, 1, note);
        }
        delay(15);
        return;
    }

    if (g_phase == PHASE_GAME_OVER) {
        if (g_gpio.wasPressed(KEY_OK)) {
            if (g_matchWinner != 0) start_new_game();
            else start_next_game_in_match(true);
        } else if (g_gpio.wasPressed(KEY_NEXT)) {
            g_menuOpen = true;
            g_menuCursor = 0;
            draw_screen();
        }
        delay(20);
        return;
    }

    if (g_phase == PHASE_WAIT_ROLL) {
        if (g_gpio.wasPressed(KEY_OK)) {
            begin_human_roll();
        } else if (g_gpio.wasPressed(KEY_BACK) && g_match.can_double(bg::WHITE)) {
            offer_human_double();
        } else if (g_gpio.wasPressed(KEY_NEXT)) {
            g_menuOpen = true;
            g_menuCursor = 0;
            draw_screen();
        }
        delay(20);
        return;
    }

    // PHASE_HUMAN_MOVE: Right-edge PREV/NEXT, Top1 (OK), Top2 (BACK/Undo)
    if (g_gpio.wasPressed(KEY_PREV) || g_gpio.wasPressed(KEY_NEXT)) {
        int delta = g_gpio.wasPressed(KEY_NEXT) ? 1 : -1;
        compute_next_steps(g_stepInfo);
        if (g_selectedFrom >= 0 && g_stepInfo.destCountForSrc[g_selectedFrom] > 0) {
            int n = g_stepInfo.destCountForSrc[g_selectedFrom];
            g_cursorIdx = (g_cursorIdx + delta + n) % n;
            draw_screen();
        } else if (g_stepInfo.srcCount > 0) {
            g_cursorIdx = (g_cursorIdx + delta + g_stepInfo.srcCount) % g_stepInfo.srcCount;
            draw_screen();
        }
    } else if (g_gpio.wasPressed(KEY_OK)) {
        compute_next_steps(g_stepInfo);
        if (g_stepInfo.completedMoveIndex >= 0) {
            confirm_human_move(g_stepInfo.completedMoveIndex);
        } else if (g_selectedFrom >= 0 && g_stepInfo.destCountForSrc[g_selectedFrom] > 0) {
            int n = g_stepInfo.destCountForSrc[g_selectedFrom];
            const DestOption& opt = g_stepInfo.destsForSrc[g_selectedFrom][g_cursorIdx % n];
            for (int k = 0; k < opt.step_count && g_chosenCount < 4; ++k) {
                g_chosenSteps[g_chosenCount++] = opt.steps[k];
            }
            recompute_preview();
            g_selectedFrom = -1;
            g_cursorIdx = 0;
            draw_screen();
        } else if (g_stepInfo.srcCount > 0) {
            int src = g_stepInfo.srcPoints[g_cursorIdx % g_stepInfo.srcCount];
            if (g_stepInfo.destCountForSrc[src] == 1) {
                const DestOption& opt = g_stepInfo.destsForSrc[src][0];
                for (int k = 0; k < opt.step_count && g_chosenCount < 4; ++k) {
                    g_chosenSteps[g_chosenCount++] = opt.steps[k];
                }
                recompute_preview();
                g_selectedFrom = -1;
                g_cursorIdx = 0;
                draw_screen();
            } else {
                g_selectedFrom = src;
                g_cursorIdx = 0;
                draw_screen();
            }
        }
    } else if (g_gpio.wasPressed(KEY_BACK)) {
        if (g_selectedFrom >= 0) {
            g_selectedFrom = -1;
            g_cursorIdx = 0;
            draw_screen();
        } else if (g_chosenCount > 0) {
            g_chosenCount--;
            recompute_preview();
            g_cursorIdx = 0;
            draw_screen();
        }
    }

    delay(15);
}
