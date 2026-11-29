#pragma once

#include "bg_engine.hpp"
#include <Arduino.h>
#include <SdFat.h>
#include <SPI.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace bg_coach {

constexpr uint8_t X4_SD_CS = 12;
constexpr uint32_t PROFILE_MAGIC = 0x42474332u; // "BGC2"
constexpr int MAX_PROFILES = 4;
constexpr int MAX_GAMES = 48;
constexpr int CAT_COUNT = 9;
constexpr int CAT_HIST_MAX = 32;
constexpr int SUB_COUNT = 14;

enum Category : uint8_t {
    CAT_OPENING = 0,
    CAT_MISSED_HIT = 1,
    CAT_RECKLESS_HIT = 2,
    CAT_BLOT_EXPOSURE = 3,
    CAT_KEY_POINTS = 4,
    CAT_BACK_CHECKERS = 5,
    CAT_BEAROFF = 6,
    CAT_CUBE = 7,
    CAT_GENERAL = 8
};

enum SubPattern : uint8_t {
    SUB_PASS_HIT = 0,
    SUB_UNNEC_HIT = 1,
    SUB_MISS_5PT = 2,
    SUB_MISS_BARPT = 3,
    SUB_MISS_HOMEPT = 4,
    SUB_MISS_PRIME = 5,
    SUB_EXTRA_BLOTS = 6,
    SUB_MISS_BEAROFF = 7,
    SUB_RACE_WASTAGE = 8,
    SUB_ESCAPE_BACK = 9,
    SUB_HOLD_ANCHOR = 10,
    SUB_OPENING_DEV = 11,
    SUB_FLEXIBILITY = 12,
    SUB_CUBE_ERROR = 13
};

inline const char* cat_name(int c) {
    static const char* NAMES[CAT_COUNT] = {
        "Opening Play", "Passing Up Hits", "Over-Aggressive Hits",
        "Leaving Extra Blots", "Missing Key Points", "Back-Checker Timing",
        "Bear-Off & Race", "Doubling Cube", "Positional Play"
    };
    return (c >= 0 && c < CAT_COUNT) ? NAMES[c] : "General";
}

inline const char* cat_default_drill(int c) {
    static const char* DRILLS[CAT_COUNT] = {
        "Focus on 5-pt, bar-pt, or clean back splits.",
        "Check legal hits first; tempo usually beats risk.",
        "Skip loose hits when leading race or weak home.",
        "Count direct shots (1-6) before leaving blots.",
        "Scan for 5-pt, 7-pt, and home points every turn.",
        "Escape before primes; hold high anchor if behind.",
        "Keep points 6-4 even; avoid piling on 1/2-pts.",
        "Double ~70-75% win; take up to ~75% (adj gammon).",
        "Unstack heavy points and diversify builders."
    };
    return (c >= 0 && c < CAT_COUNT) ? DRILLS[c] : "";
}

inline const char* sub_label(int s) {
    static const char* LABELS[SUB_COUNT] = {
        "passing up hits", "unnecessary hits", "missing golden 5-pt",
        "missing bar-pt (7)", "missing home points", "missing prime build",
        "leaving extra blots", "delaying bear-off", "pip wastage in race",
        "late back escape", "breaking anchor early", "opening deviation",
        "builder flexibility", "cube threshold error"
    };
    return (s >= 0 && s < SUB_COUNT) ? LABELS[s] : "";
}

inline const char* sub_drill(int s) {
    static const char* DRILLS[SUB_COUNT] = {
        "Check every hit first; sending back costs ~20 pips.",
        "Play quiet when ahead in race or weaker home board.",
        "Prioritize making your 5-pt over minor safety.",
        "Make the 7-pt to extend prime & block enemy 6s.",
        "Build home-board points to turn hits into attacks.",
        "Extend 3/4/5-primes to trap enemy back checkers.",
        "Count direct return shots before leaving extra blots.",
        "Take checkers off cleanly unless gaps waste pips.",
        "Avoid stacking 1/2-pts; keep high points smooth.",
        "Run back checkers before opponent closes a prime.",
        "Keep your high anchor alive when behind in race.",
        "Review standard opening rolls to plug early leaks.",
        "Keep builders active and connected within 6 pips.",
        "Re-check 25% take point adjusted for gammon risk."
    };
    return (s >= 0 && s < SUB_COUNT) ? DRILLS[s] : "";
}

struct GameRecord {
    uint16_t pr_x10;
    uint16_t decisions;
    uint8_t blunders;
    int8_t result; // >0 win, <0 loss
};

struct CatStats {
    uint16_t count;
    uint16_t blunders;
    float total_loss;
    uint16_t hist_count;
    uint16_t hist_x1000[CAT_HIST_MAX]; // rolling last 32 equity losses * 1000
    uint16_t sub_count[SUB_COUNT];
};

struct CoachProfile {
    uint32_t magic;
    uint16_t game_count;
    uint16_t reserved;
    GameRecord games[MAX_GAMES];
    CatStats cats[CAT_COUNT];

    void clear() {
        std::memset(this, 0, sizeof(CoachProfile));
        magic = PROFILE_MAGIC;
    }

    void record_decision(Category cat, float loss, int sub_idx) {
        if (cat >= CAT_COUNT) return;
        CatStats& c = cats[cat];
        c.count++;
        c.total_loss += loss;
        if (loss >= 0.08f) c.blunders++;
        uint16_t lx = static_cast<uint16_t>(loss * 1000.0f + 0.5f);
        if (c.hist_count < CAT_HIST_MAX) {
            c.hist_x1000[c.hist_count++] = lx;
        } else {
            std::memmove(c.hist_x1000, c.hist_x1000 + 1, (CAT_HIST_MAX - 1) * sizeof(uint16_t));
            c.hist_x1000[CAT_HIST_MAX - 1] = lx;
        }
        if (loss >= 0.035f && sub_idx >= 0 && sub_idx < SUB_COUNT) {
            c.sub_count[sub_idx]++;
        }
    }

    void record_game(float pr, int decisions, int blunders, int result) {
        if (decisions <= 0) return;
        GameRecord rec{};
        rec.pr_x10 = static_cast<uint16_t>(pr * 10.0f + 0.5f);
        rec.decisions = static_cast<uint16_t>(decisions);
        rec.blunders = static_cast<uint8_t>(blunders > 255 ? 255 : blunders);
        rec.result = static_cast<int8_t>(result > 0 ? 1 : -1);
        if (game_count < MAX_GAMES) {
            games[game_count++] = rec;
        } else {
            std::memmove(games, games + 1, (MAX_GAMES - 1) * sizeof(GameRecord));
            games[MAX_GAMES - 1] = rec;
        }
    }

    float weighted_avg_pr(int* out_total_dec = nullptr) const {
        float num = 0.0f;
        int den = 0;
        for (int i = 0; i < game_count; ++i) {
            int w = games[i].decisions > 0 ? games[i].decisions : 10;
            num += (games[i].pr_x10 * 0.1f) * static_cast<float>(w);
            den += w;
        }
        if (out_total_dec) *out_total_dec = den;
        return (den > 0) ? (num / static_cast<float>(den)) : -1.0f;
    }

    void compute_ema(float out_ema[MAX_GAMES]) const {
        float cur = -1.0f;
        for (int i = 0; i < game_count; ++i) {
            float pr = games[i].pr_x10 * 0.1f;
            float w = static_cast<float>(games[i].decisions > 0 ? games[i].decisions : 10);
            if (cur < 0.0f) {
                cur = pr;
            } else {
                float alpha = 0.35f * (w / 18.0f);
                if (alpha < 0.14f) alpha = 0.14f;
                if (alpha > 0.55f) alpha = 0.55f;
                cur = alpha * pr + (1.0f - alpha) * cur;
            }
            out_ema[i] = cur;
        }
    }

    int top_subpattern(int cat, int* out_count = nullptr) const {
        if (cat < 0 || cat >= CAT_COUNT) return -1;
        int best = -1, bestC = 0;
        for (int s = 0; s < SUB_COUNT; ++s) {
            if (cats[cat].sub_count[s] > bestC) {
                bestC = cats[cat].sub_count[s];
                best = s;
            }
        }
        if (out_count) *out_count = bestC;
        return best;
    }
};

struct TrendInfo {
    const char* badge;
    char phrase[72];
    int tone; // 0=neutral, 1=good, -1=warn
};

inline TrendInfo analyze_curve(const float* vals, int n) {
    TrendInfo t{};
    if (n < 6) {
        t.badge = "collecting";
        std::snprintf(t.phrase, sizeof(t.phrase), "need %d+ decisions for trend", 6);
        t.tone = 0;
        return t;
    }
    int t1 = (n / 3 > 2) ? (n / 3) : 2;
    int t2 = ((2 * n) / 3 > t1 + 2) ? ((2 * n) / 3) : (t1 + 2);
    auto mean = [&](int a, int b) {
        float s = 0.0f;
        for (int i = a; i < b; ++i) s += vals[i];
        return (b > a) ? (s / static_cast<float>(b - a)) : 0.0f;
    };
    float early = mean(0, t1);
    float mid = mean(t1, t2);
    float recent = mean(t2, n);
    float overall = mean(0, n);

    float var = 0.0f;
    for (int i = 0; i < n; ++i) {
        float d = vals[i] - overall;
        var += d * d;
    }
    float sd = std::sqrt(var / static_cast<float>(n));
    float d1 = mid - early;
    float d2 = recent - mid;
    float tot = recent - early;

    if (d1 <= -2.0f && d2 >= 2.0f) {
        t.badge = "improved, regressing";
        std::snprintf(t.phrase, sizeof(t.phrase), "%.1f->%.1f then back to %.1f", early, mid, recent);
        t.tone = -1;
    } else if (d1 >= 2.0f && d2 <= -2.0f) {
        t.badge = "recovering";
        std::snprintf(t.phrase, sizeof(t.phrase), "bounced back (%.1f->%.1f)", mid, recent);
        t.tone = 1;
    } else if (tot <= -3.5f && d2 <= 0.8f) {
        t.badge = "strong gain";
        std::snprintf(t.phrase, sizeof(t.phrase), "dropped %.1f -> %.1f PR", early, recent);
        t.tone = 1;
    } else if (tot <= -1.5f && d2 <= 1.0f) {
        t.badge = "improving slightly";
        std::snprintf(t.phrase, sizeof(t.phrase), "gradual gain %.1f -> %.1f", early, recent);
        t.tone = 1;
    } else if (tot >= 3.5f && d2 >= -0.8f) {
        t.badge = "slipping lately";
        std::snprintf(t.phrase, sizeof(t.phrase), "crept up %.1f -> %.1f PR", early, recent);
        t.tone = -1;
    } else if (tot >= 1.5f && d2 >= -1.0f) {
        t.badge = "drifting slightly";
        std::snprintf(t.phrase, sizeof(t.phrase), "looser lately %.1f -> %.1f", early, recent);
        t.tone = -1;
    } else if (sd > ((overall * 0.9f > 8.0f) ? overall * 0.9f : 8.0f)) {
        t.badge = "inconsistent";
        std::snprintf(t.phrase, sizeof(t.phrase), "big swings around %.1f PR", overall);
        t.tone = -1;
    } else if (overall <= 6.5f) {
        t.badge = "consistently strong";
        std::snprintf(t.phrase, sizeof(t.phrase), "steady around %.1f PR", recent);
        t.tone = 1;
    } else {
        t.badge = "plateaued";
        std::snprintf(t.phrase, sizeof(t.phrase), "flat around %.1f PR", recent);
        t.tone = 0;
    }
    return t;
}

// Classify human move vs engine #1 move into Category + specific SubPattern + short why text
inline void classify_move(const bg::Board& before, int plyCount,
                          const bg::MoveSeq& played, const bg::MoveSeq& best,
                          Category& outCat, int& outSub, char* outWhy, size_t whyLen) {
    outWhy[0] = '\0';
    outSub = SUB_FLEXIBILITY;

    auto count_blots = [](const bg::Board& b) {
        int n = 0;
        for (int i = 1; i <= 24; ++i) if (b.points[i] == 1) n++;
        return n;
    };
    auto count_key = [](const bg::Board& b) {
        int k = 0;
        for (int i = 1; i <= 7; ++i) if (b.points[i] >= 2) k++;
        if (b.points[5] >= 2) k++;
        return k;
    };
    auto count_back = [](const bg::Board& b) {
        int c = 0;
        for (int i = 19; i <= 24; ++i) if (b.points[i] > 0) c += b.points[i];
        return c;
    };
    auto max_prime = [](const bg::Board& b) {
        int cur = 0, mx = 0;
        for (int i = 2; i <= 12; ++i) {
            if (b.points[i] >= 2) { if (++cur > mx) mx = cur; }
            else cur = 0;
        }
        return mx;
    };

    bool playedHit = false, bestHit = false;
    for (int i = 0; i < played.count; ++i) if (played.steps[i].hit) playedHit = true;
    for (int i = 0; i < best.count; ++i) if (best.steps[i].hit) bestHit = true;

    const bg::Board& ap = played.result;
    const bg::Board& ab = best.result;
    int blotsP = count_blots(ap), blotsB = count_blots(ab);
    int keyP = count_key(ap), keyB = count_key(ab);
    int prP = max_prime(ap), prB = max_prime(ab);
    bool isRace = before.is_pure_race() || before.all_in_home(bg::WHITE);

    // Primary category
    if (plyCount <= 3) outCat = CAT_OPENING;
    else if (isRace) outCat = CAT_BEAROFF;
    else if (bestHit && !playedHit) outCat = CAT_MISSED_HIT;
    else if (playedHit && !bestHit) outCat = CAT_RECKLESS_HIT;
    else if (blotsP > blotsB) outCat = CAT_BLOT_EXPOSURE;
    else if (keyB > keyP) outCat = CAT_KEY_POINTS;
    else if (count_back(before) > 0 && count_back(ap) != count_back(ab)) outCat = CAT_BACK_CHECKERS;
    else outCat = CAT_GENERAL;

    // Specific sub-pattern & short explanation
    if (bestHit && !playedHit) {
        outSub = SUB_PASS_HIT;
        std::snprintf(outWhy, whyLen, "passes up hit");
    } else if (playedHit && !bestHit) {
        outSub = SUB_UNNEC_HIT;
        std::snprintf(outWhy, whyLen, "quiet play stronger");
    } else if (ab.points[5] >= 2 && ap.points[5] < 2) {
        outSub = SUB_MISS_5PT;
        std::snprintf(outWhy, whyLen, "misses 5-pt");
    } else if (ab.points[7] >= 2 && ap.points[7] < 2) {
        outSub = SUB_MISS_BARPT;
        std::snprintf(outWhy, whyLen, "misses bar-pt");
    } else if (prB >= 3 && prB > prP) {
        outSub = SUB_MISS_PRIME;
        std::snprintf(outWhy, whyLen, "misses %d-prime", prB);
    } else if (blotsP > blotsB) {
        outSub = SUB_EXTRA_BLOTS;
        std::snprintf(outWhy, whyLen, "+%d blot%s", blotsP - blotsB, (blotsP - blotsB > 1) ? "s" : "");
    } else if (isRace && ab.white_off > ap.white_off) {
        outSub = SUB_MISS_BEAROFF;
        std::snprintf(outWhy, whyLen, "misses bear-off");
    } else if (isRace) {
        outSub = SUB_RACE_WASTAGE;
        std::snprintf(outWhy, whyLen, "pip wastage");
    } else if (keyB > keyP) {
        outSub = SUB_MISS_HOMEPT;
        std::snprintf(outWhy, whyLen, "misses home pt");
    } else if (count_back(before) > 0 && count_back(ab) < count_back(ap)) {
        outSub = SUB_ESCAPE_BACK;
        std::snprintf(outWhy, whyLen, "escape back");
    } else if (count_back(before) > 0 && count_back(ab) > count_back(ap)) {
        outSub = SUB_HOLD_ANCHOR;
        std::snprintf(outWhy, whyLen, "hold anchor");
    } else if (plyCount <= 3) {
        outSub = SUB_OPENING_DEV;
        std::snprintf(outWhy, whyLen, "opening dev");
    } else {
        outSub = SUB_FLEXIBILITY;
        std::snprintf(outWhy, whyLen, "better flexibility");
    }
}

// ============================================================================
// SD Card Persistence for Multiple Player Profiles (Xteink X4, CS = GPIO 12)
// ============================================================================

class SDProfileStore {
public:
    bool sdReady = false;
    int activeIdx = 0;
    char names[MAX_PROFILES][16] = {"Player 1", "Player 2", "Player 3", "Guest"};
    CoachProfile profile;
    SdFat sd;

    void begin() {
        profile.clear();
        pinMode(21, OUTPUT);
        digitalWrite(21, HIGH); // Deassert EPD_CS before SD init on shared SPI bus
        pinMode(X4_SD_CS, OUTPUT);
        digitalWrite(X4_SD_CS, HIGH);
        // Use proven SdFat SHARED_SPI config (matches microslate-firmware on Xteink X4!)
        sdReady = sd.begin(SdSpiConfig(X4_SD_CS, SHARED_SPI, SD_SCK_MHZ(16)));
        Serial.printf("[SD] SdFat begin -> %s\n", sdReady ? "OK" : "NO_CARD");
        if (sdReady) {
            if (!sd.exists("/backgammon")) sd.mkdir("/backgammon");
            load_custom_names();
            load_profile(0);
        }
    }

    const char* active_name() const {
        return names[activeIdx % MAX_PROFILES];
    }

    void switch_profile(int newIdx) {
        save_active();
        activeIdx = ((newIdx % MAX_PROFILES) + MAX_PROFILES) % MAX_PROFILES;
        load_profile(activeIdx);
    }

    void profile_path(int idx, char* out, size_t n) const {
        // Use clean lowercase filename based on profile name (e.g. /backgammon/ruben.bin)
        char slug[16];
        int k = 0;
        const char* src = names[idx % MAX_PROFILES];
        for (int i = 0; src[i] && k < 14; ++i) {
            char c = src[i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
                slug[k++] = c;
            }
        }
        slug[k] = '\0';
        if (k == 0) std::snprintf(out, n, "/backgammon/p%d.bin", idx % MAX_PROFILES);
        else std::snprintf(out, n, "/backgammon/%s.bin", slug);
    }

    void save_active() {
        if (!sdReady) return;
        digitalWrite(21, HIGH);
        char path[40];
        profile_path(activeIdx, path, sizeof(path));
        FsFile f = sd.open(path, O_WRONLY | O_CREAT | O_TRUNC);
        if (!f) {
            Serial.printf("[SD] save_active open failed: %s\n", path);
            return;
        }
        size_t wr = f.write(reinterpret_cast<const uint8_t*>(&profile), sizeof(CoachProfile));
        f.close();
        Serial.printf("[SD] saved %s (%u bytes)\n", path, static_cast<unsigned>(wr));
    }

    void load_profile(int idx) {
        activeIdx = ((idx % MAX_PROFILES) + MAX_PROFILES) % MAX_PROFILES;
        profile.clear();
        if (!sdReady) return;
        digitalWrite(21, HIGH);
        char path[40];
        profile_path(activeIdx, path, sizeof(path));
        if (!sd.exists(path)) return;
        FsFile f = sd.open(path, O_RDONLY);
        if (!f) return;
        static CoachProfile tmp;
        int got = f.read(reinterpret_cast<uint8_t*>(&tmp), sizeof(CoachProfile));
        f.close();
        if (got == static_cast<int>(sizeof(CoachProfile)) && tmp.magic == PROFILE_MAGIC) {
            profile = tmp;
            Serial.printf("[SD] loaded %s (%u games)\n", path, static_cast<unsigned>(profile.game_count));
        }
    }

    void reset_active() {
        profile.clear();
        save_active();
    }

private:
    // Optional /backgammon/players.txt (one player name per line, up to 4 lines)
    void load_custom_names() {
        if (!sd.exists("/backgammon/players.txt")) return;
        FsFile f = sd.open("/backgammon/players.txt", O_RDONLY);
        if (!f) return;
        static char buf[256];
        int n = f.read(buf, sizeof(buf) - 1);
        f.close();
        if (n <= 0) return;
        buf[n] = '\0';
        int idx = 0;
        char* p = buf;
        while (*p && idx < MAX_PROFILES) {
            while (*p == ' ' || *p == '\r' || *p == '\n' || *p == '\t') p++;
            if (!*p) break;
            char* start = p;
            while (*p && *p != '\r' && *p != '\n') p++;
            int len = static_cast<int>(p - start);
            while (len > 0 && (start[len - 1] == ' ' || start[len - 1] == '\t')) len--;
            if (len > 0) {
                if (len >= static_cast<int>(sizeof(names[idx]))) len = sizeof(names[idx]) - 1;
                std::memcpy(names[idx], start, len);
                names[idx][len] = '\0';
                idx++;
            }
        }
    }
};

} // namespace bg_coach
