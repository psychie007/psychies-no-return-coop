// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
// CO-OP DIFFICULTY (host's MULTIPLAYER / CO-OP OPTIONS row; works in both solo and 2-PC co-op,
// excluding solo Daily Run). Raises ss-wave-manager-1's 'encounter intensity' (CEF93DF859F605EA) in state
// 'setup-encounter-intensity before 'select-wave-composition, and breaks past retail's solo caps on engagers,
// ASSAULT waves, CAPTURE defenders, HOLDOUT concurrent/quota, HUNTED concurrent/pacing, and HARDEST wave movement speed.
// Both PCs apply the exact same deterministic transforms from the synced host level (0 NORMAL, 1 HARDER, 2 HARDEST).

namespace coop::coopdiff {

// native difficulty tier of the run, 0 Very Light .. 5 Grounded (co-op: the host's START index,
// g_coopNrDiff, on both PCs). Anything else counts as Moderate.
constexpr int Tier(int tier) { return tier >= 0 && tier <= 5 ? tier : 2; }

// most enemies alive at once we may cause (<= 8 HARDER, <= 10 HARDEST from Hard up, never > 10).
constexpr int AliveCap(int level, int tier) { return level >= 2 ? (Tier(tier) >= 3 ? 10 : 9) : 8; }

// Steps added per menu level (the wire keeps 0..2). HARDEST is +3 (reaches the top step at depth 2).
// HARDER is +2 from Moderate up (+1 on Very Light / Light), so it sits clearly above NORMAL.
constexpr int Steps(int level, int tier) { return level >= 2 ? 3 : level == 1 ? (Tier(tier) >= 2 ? 2 : 1) : 0; }

// The raised value, capped like the script's own clamp.
constexpr int Raised(int base, int level, int tier) { const int v = base + Steps(level, tier); return v > 6 ? 6 : v < 1 ? 1 : v; }

// What to write this frame while the wave manager is in 'setup-encounter-intensity (0 = nothing). `written` is
// what we wrote since that state was entered (0 = nothing yet): the script's value differs from it only when the
// script (re)computed its base, and a raised value never equals its own base unless capped.
constexpr int ToWrite(int seen, int written, int level, int tier)
{
    if (level <= 0 || seen < 1 || seen > 6 || seen == written) return 0;
    const int v = Raised(seen, level, tier);
    return v == seen ? 0 : v;
}

// Engager budget past retail's cap of 3 (npc-override-engager-count, exe+644230; engine buffer holds 32).
// HARDER = base + 1 (cap 4), HARDEST = base + 2 (cap 5). Returns 0 for NORMAL (no override).
// Hard and above add one more (HARDER cap 5, HARDEST cap 6); a cap never lowers the script's own base.
constexpr int EngagerTarget(int base, int level, int tier)
{
    if (level <= 0) return 0;
    const int b = (base < 1 || base > 12) ? 3 : base;
    const int hi = Tier(tier) >= 3 ? 1 : 0;
    const int bonus = (level >= 2 ? 2 : 1) + hi;
    const int cap = (level >= 2 ? 5 : 4) + hi;
    const int v = b + bonus;
    return v > cap ? (cap > b ? cap : b) : v;
}

// ASSAULT total wave count override (0 = leave retail 3 waves). HARDEST adds a 4th wave unless Time Limit is active.
constexpr int AssaultWaves(int level, bool hasTimeLimit)
{
    return (level >= 2 && !hasTimeLimit) ? 4 : 0;
}

// ASSAULT wave plan. ss-wave-manager 'select-wave-npcs (7C98) builds wave w from intensity group
// A2DAF2B622A5ECFD: template = unused[rng % count] while 'randomize (5F89BCA42A4FC333) is set, else unused[0], then
// removes it. One group's templates differ in size (infected i4 = 4,6,7,4), so retail itself can play 6 then 4.
// We clear 'randomize and write the unused list in play order; above NORMAL also the group per wave.
constexpr bool kAssaultOrderNormal = true;   // NORMAL: retail's own picks (same rng draws), smallest first
constexpr int kAssaultMaxWaves = 4, kAssaultMaxTemplates = 8;
struct AssaultTable { int n[6]; int count[6][kAssaultMaxTemplates]; };   // templates per group i1..i6 and their sizes
struct AssaultPick { int group, index, count; };

// a template's real wave size = its entries that pass wave-manager-npc-safe-to-spawn? (wave-manager-npc-spawn-tags
// lambda 278; ss-wave-manager 7C40 spawns only those). Entry tags: 0/1 skip on enemies difficulty 1/0, 2 skip with the
// invisible-enemies modifier, 3 skip with it on difficulty <= 2; an entry with any tag >= 4 spawns ONLY if 5 (diff 0),
// 4 (diff 1), 6 (modifier) or 7 (modifier, diff <= 2) holds. Infected i4 #1 lists 6 but spawns 5 on Moderate (log).
constexpr bool WaveNpcSpawns(const int* tags, int n, int diff, bool inv)
{
    bool has[8] = {}, only = false;
    for (int i = 0; i < n; ++i) { if (tags[i] >= 0 && tags[i] < 8) has[tags[i]] = true; if (tags[i] >= 4) only = true; }
    const bool skip = (has[1] && diff == 0) || (has[0] && diff == 1) || (has[2] && inv) || (has[3] && inv && diff <= 2);
    const bool keep = !only || (has[5] && diff == 0) || (has[4] && diff == 1) || (has[6] && inv) || (has[7] && inv && diff <= 2);
    return keep && !skip;
}

constexpr int AssaultTierStep(int tier) { return tier >= 4 ? 2 : tier >= 2 ? 1 : 0; }   // VL/Light 0, Mod/Hard 1, Surv/Grounded 2
// Wave size caps. alive at once <= 8 HARDER, <= 10 HARDEST (10 only on tiers 3-5). A wave spawns only once the
// last one is dead (ss-assault-manager 'assault-wave-active waits for wave-manager-get-npc-alive-count == 0).
constexpr int AssaultAliveMax(int level) { return level >= 2 ? 10 : 8; }
constexpr int AssaultCap(int level, int tier)   // HARDER 6,6,7,7,8,8; HARDEST 7,7,8,9,10,10 (VL .. Grounded)
{
    const int t = tier >= 0 && tier <= 5 ? tier : 2;
    return level >= 2 ? 7 + AssaultTierStep(t) + (t >= 3) : 6 + AssaultTierStep(t);
}

// Retail's own k picks: `avail` = the game's unused list, rnd[w] = draw w + 1 of 'rng-wave-composition.
constexpr void AssaultRetail(const int* avail, int m, const unsigned* rnd, int k, int* out)
{
    int left[kAssaultMaxTemplates] = {};
    int c = 0;
    for (int w = 0; w < k; ++w) {
        if (c == 0) { for (int i = 0; i < m; ++i) left[i] = avail[i]; c = m; }   // ready-waiting refills from the full list
        const int p = static_cast<int>(rnd[w] % static_cast<unsigned>(c));
        out[w] = left[p];
        for (int i = p; i + 1 < c; ++i) left[i] = left[i + 1];
        --c;
    }
}

// HARDER (lv 1) / HARDEST (lv 2) ladder: wave w may use any template of groups i1 .. b + lv + step + w whose index exists
// in every group, sized <= cap; it takes the smallest size >= its target (else the largest), never below the last wave.
// Target = max(retail's best wave w + lv + tier step, HARDER's wave w + 1 for HARDEST, last wave + 1).
constexpr void AssaultLadder(const AssaultTable& t, int b, int k, int lv, int step, int cap0, int minN, const unsigned* rnd,
                             const AssaultPick* floor, int floorK, AssaultPick* out)
{
    int sorted[kAssaultMaxTemplates] = {};
    const int n = t.n[b];
    for (int i = 0; i < n; ++i) {
        int j = i;
        for (; j > 0 && sorted[j - 1] > t.count[b][i]; --j) sorted[j] = sorted[j - 1];
        sorted[j] = t.count[b][i];
    }
    int best[kAssaultMaxWaves] = {};   // retail's best case: the k largest of group b, ascending
    for (int w = 0; w < k; ++w) best[w] = sorted[n - k + w < 0 ? 0 : n - k + w];
    const int cap1 = cap0 > best[k - 1] ? cap0 : best[k - 1];   // not below retail's largest wave,
    const int cap = cap1 < AssaultAliveMax(lv) ? cap1 : AssaultAliveMax(lv);   // but inside alive limit
    int prev = 0;
    for (int w = 0; w < k; ++w) {
        int want = best[w] + lv + step;
        if (w < floorK && floor[w].count + 1 > want) want = floor[w].count + 1;
        if (prev + 1 > want) want = prev + 1;
        const int top = b + lv + step + w < 5 ? b + lv + step + w : 5;
        int bk = 0, bu = 0, bg = -1, ties = 0, relax = 0;
        for (int pass = 0; pass < 3; ++pass) {   // 0: best key, 1: count its ties, 2: take tie rnd % ties
            int seen = 0;
            for (int g = 0; g <= top; ++g) {
                for (int i = 0; i < minN; ++i) {
                    const int c = t.count[g][i];
                    if (!relax && (c > cap || c < prev)) continue;
                    const int key = relax ? -c : c >= want ? 100 - c : c - 100;   // reach the target with the smallest, else the largest
                    int unused = 1;
                    for (int u = 0; u < w; ++u) if (out[u].group == g && out[u].index == i) unused = 0;
                    if (pass == 0) {
                        if (bg < 0 || key > bk || (key == bk && (unused > bu || (unused == bu && g > bg)))) { bk = key; bu = unused; bg = g; }
                    } else if (key == bk && unused == bu && g == bg) {
                        if (pass == 1) ++ties;
                        else if (seen++ == static_cast<int>(rnd[w] % static_cast<unsigned>(ties))) out[w] = {g, i, c};
                    }
                }
            }
            if (pass == 0 && bg < 0) { relax = 1; pass = -1; }   // nothing fits the cap: the smallest template instead
        }
        prev = out[w].count;
    }
}

// The play order for k waves (0 = leave retail alone). g0 = the game's group (A2DAF2B622A5ECFD), whose templates `avail`
// lists; b = the retail group (before the co-op intensity raise). mix = templates of other groups allowed (no dog blacklist).
constexpr int PlanAssault(const AssaultTable& t, int b, int g0, const int* avail, int m, const unsigned* rnd,
                          int k, int level, int tier, bool mix, AssaultPick* out)
{
    if (b < 0 || b > 5 || g0 < 0 || g0 > 5 || k < 1 || k > kAssaultMaxWaves || m < 1 || m > kAssaultMaxTemplates) return 0;
    int minN = kAssaultMaxTemplates;
    for (int g = 0; g < 6; ++g) {
        if (t.n[g] < 1 || t.n[g] > kAssaultMaxTemplates) return 0;
        if (t.n[g] < minN) minN = t.n[g];
        for (int i = 0; i < t.n[g]; ++i) if (t.count[g][i] < 1 || t.count[g][i] > 12) return 0;
    }
    for (int i = 0; i < m; ++i) if (avail[i] < 0 || avail[i] >= t.n[g0]) return 0;
    if (level <= 0 || !mix) {
        int pick[kAssaultMaxWaves] = {};
        if (level <= 0) {
            AssaultRetail(avail, m, rnd, k, pick);
        } else {   // dog blacklist: no other groups, the game's group's k largest
            int s[kAssaultMaxTemplates] = {};
            for (int i = 0; i < m; ++i) s[i] = avail[i];
            for (int i = 1; i < m; ++i)
                for (int j = i; j > 0 && t.count[g0][s[j - 1]] < t.count[g0][s[j]]; --j) { const int x = s[j]; s[j] = s[j - 1]; s[j - 1] = x; }
            for (int w = 0; w < k; ++w) pick[w] = s[w < m ? w : m - 1];
        }
        for (int i = 1; i < k; ++i)   // stable: equal sizes keep their order
            for (int j = i; j > 0 && t.count[g0][pick[j - 1]] > t.count[g0][pick[j]]; --j) { const int x = pick[j]; pick[j] = pick[j - 1]; pick[j - 1] = x; }
        for (int w = 0; w < k; ++w) out[w] = {g0, pick[w], t.count[g0][pick[w]]};
        return k;
    }
    const int step = AssaultTierStep(tier >= 0 && tier <= 5 ? tier : 2);
    AssaultPick harder[kAssaultMaxWaves] = {};
    const int kh = k < 3 ? k : 3;
    AssaultLadder(t, b, kh, 1, step, AssaultCap(1, tier), minN, rnd, nullptr, 0, harder);
    if (level < 2) { for (int w = 0; w < kh; ++w) out[w] = harder[w]; return kh; }
    AssaultLadder(t, b, k, 2, step, AssaultCap(2, tier), minN, rnd, harder, kh, out);
    return k;
}

// CAPTURE / SIEGE extra initial defender sub-wave intensity index (0..5 -> i1..i6, -1 = none).
// Every Capture composition has 3 templates at every intensity 1..6: i1 (idx 0) = +4 defenders, i2 (idx 1) = +5 defenders.
// HARDER takes +5 on Survivor / Grounded. The default tier only serves the "armed?" (>= 0) test.
constexpr int CaptureExtraIntensityIdx(int level, int tier = 0)
{
    return level >= 2 ? 1 : level == 1 ? (Tier(tier) >= 4 ? 1 : 0) : -1;
}

// the extra sub-wave only if the defenders alive now plus its +4 / +5 stay within AliveCap (smaller one
// first if the preferred one does not fit); -1 = no extra defenders this encounter.
constexpr int CaptureExtraFor(int level, int tier, int alive)
{
    for (int idx = CaptureExtraIntensityIdx(level, tier); idx >= 0; --idx)
        if (alive >= 0 && alive + (idx == 0 ? 4 : 5) <= AliveCap(level, tier)) return idx;
    return -1;
}

// ss-hud-siege F30 switches to pips below 10. BBE58D6D7616724A disables
// (peak - alive) leading pips, so a peak from numeric mode hides live defenders.
// The widget skips repainting an unchanged count even when the peak resets.
struct CaptureHudPlan { bool send, resetPeak, invalidate; };
constexpr CaptureHudPlan PlanCaptureHud(int alive, int displayed, int peak, int previous)
{
    if (alive < 0 || alive > 99) return {};
    const bool reset = alive < 10 && (peak >= 10 || (peak <= 0 && previous >= 10));
    return {reset || displayed != alive, reset, reset && displayed == alive};
}

// HOLDOUT (ss-defense-manager-1) kill quota + normal/surge concurrent alive targets (written once in defense-preparation).
struct HoldoutTargets {
    int total = 0;
    int norm  = 0;
    int surge = 0;
};

//. ss-prep-defense-manager: quota 15/20/25/30/35/40 by intensity (9DBE153CB9088E9B), then -3 / -2 and
// targets 4/7 -> 3/5 on Very Light / Light (EFC1B797A499ABFE). `total` came from the RAISED intensity `raised`;
// the retail quota of this stage (`original`) is 5 kills per step lower. Both tiers add to retail, never cap it,
// and nothing is written below what the manager computed. Alive targets stay within AliveCap.
constexpr HoldoutTargets HoldoutScale(int total, int normal, int surge, int level, int tier, int raised, int original)
{
    if (level <= 0) return {total, normal, surge};
    constexpr int add[2][6] = {{2,2,3,4,5,6}, {4,5,6,8,10,12}};
    const int t = Tier(tier);
    const bool hardest = level >= 2;
    const int lift = original >= 1 && original <= raised && raised <= 6 ? 5 * (raised - original) : 0;
    const int retail = total - lift >= 10 ? total - lift : total;
    const int q = retail + add[hardest][t];
    const int extra = (hardest ? 2 : 1) + (t >= 4), cap = AliveCap(level, t);
    const int n = normal + extra > cap ? cap : normal + extra, s = surge + extra > cap ? cap : surge + extra;
    return {q > total ? q : total, n > normal ? n : normal, s > surge ? s : surge};
}

// HOLDOUT keeps fewer simultaneous attackers than the other modes (the buddy is the target): HARDER 4, HARDEST 5.
constexpr int HoldoutEngagers(int budget, int level, int base)
{
    if (budget <= 0) return budget;
    const int cap = level >= 2 ? 5 : 4;
    const int v = budget > cap ? cap : budget;
    return v < base ? base : v;
}

// HUNTED (ss-survival-manager-1) max concurrent alive (4E653451F97CC60F).
// Retail uses 6 on normal maps (5 on Light/VL) and 4 on small maps (3 on Light/VL). Small maps stay 2 lower to avoid LOS spawn starvation.
// Survivor / Grounded add one more (HARDER cap 8, HARDEST cap 9 on normal maps).
constexpr int HuntedMaxAlive(int curMax, int level, int tier)
{
    if (level <= 0 || curMax < 1 || curMax > 12) return curMax;
    const bool smallMap = curMax <= 4;
    const int add = (level >= 2 ? 2 : 1) + (smallMap ? 1 : 0) + (Tier(tier) >= 4 ? 1 : 0);
    const int cap = (level >= 2 ? 9 : 8) - (smallMap ? 2 : 0);   // <= AliveCap; small maps above 8 unproven
    const int v = curMax + add;
    return v > cap ? (cap > curMax ? cap : curMax) : v;
}

// HUNTED per-alive spawn delay (1CBBF65CE5371DD5, retail default 2 s). Lowered to 1 s (never 0, keeping 2-PC negative feedback).
constexpr int HuntedPerAliveDelay(int curPerAlive, int level)
{
    return (level > 0 && curPerAlive > 1) ? 1 : curPerAlive;
}

// retail base delay at intensity i: declared 6, survival-wave-active [6D08] -4 for infected (faction 3)
// below intensity 3, then [6940] +2 / 0 / -1 / -2 / -3 for intensity 1..5 (nothing at 6). 0 = unknown intensity.
constexpr int HuntedRetailDelay(int i, bool infected)
{
    constexpr int adj[6] = {2, 0, -1, -2, -3, 0};
    return i < 1 || i > 6 ? 0 : 6 + adj[i - 1] - (infected && i < 3 ? 4 : 0);
}

// HUNTED base spawn delay (256F0D15ED75453D), unified with the intensity-6 fill (-3 s) so I6 never double-subtracts.
// never above this stage's retail delay (raising an infected stage past intensity 2 loses [6D08]'s -4 s);
// Survivor / Grounded trim one second more. `curDelay` is read after [6940] has run.
constexpr int HuntedBaseDelay(int curDelay, bool fill6, int level, int tier, int original, bool infected)
{
    if (level <= 0 || curDelay <= 0 || curDelay >= 60) return curDelay;
    int v = fill6 ? (curDelay - 3) : curDelay;
    const int retail = HuntedRetailDelay(original, infected);
    if (retail > 0 && retail < v) v = retail;
    const int trim = (level >= 2 ? 2 : 1) + (Tier(tier) >= 4 ? 1 : 0);
    const int floorVal = level >= 2 ? 1 : 2;
    v -= trim;
    return v < floorVal ? floorVal : v;
}

// No health override. The level can also contain independently placed enemies.
constexpr bool WaveSpeedEligible(int level, bool boss, bool levelSpawner)
{
    return level == 2 && !boss && !levelSpawner;
}

// HARDEST movement speed scale for wave-mode enemies (bosses excluded; 0.0f = no override).
// Never downgrades retail's 1.1x speed skull (F4D6F495976A7027).
constexpr float EnemySpeedScale(int level, bool hasSpeedSkull, float skullScale)
{
    if (level < 2) return 0.0f;
    if (!hasSpeedSkull) return 1.08f;
    const float base = skullScale > 1.0f ? skullScale : 1.1f;
    const float v = base * 1.055f;
    return v > 1.16f ? 1.16f : v;
}


static_assert(ToWrite(1, 0, 1, 0) == 2 && ToWrite(1, 0, 1, 2) == 3 && ToWrite(1, 0, 2, 0) == 4, "depth 0 plays like depth 1 / 2 / 3");
static_assert(ToWrite(3, 0, 2, 5) == 6 && ToWrite(2, 0, 2, 2) == 5, "HARDEST reaches the top step at depth 2");
static_assert(ToWrite(5, 0, 2, 2) == 6 && ToWrite(6, 0, 1, 5) == 0 && ToWrite(5, 0, 1, 3) == 6, "capped at 6, nothing to write at the cap");
static_assert(ToWrite(3, 3, 1, 2) == 0 && ToWrite(1, 3, 1, 2) == 3, "our own value is left alone, a recomputed base is raised again");
static_assert(ToWrite(3, 0, 0, 5) == 0 && ToWrite(-1, 0, 1, 2) == 0, "NORMAL and a missing native write nothing");

static_assert(EngagerTarget(3, 0, 5) == 0 && EngagerTarget(2, 1, 2) == 3 && EngagerTarget(3, 1, 2) == 4 && EngagerTarget(3, 1, 3) == 5, "HARDER engager");
static_assert(EngagerTarget(3, 2, 2) == 5 && EngagerTarget(3, 2, 5) == 6 && EngagerTarget(1, 2, 0) == 3 && EngagerTarget(7, 1, 0) == 7, "HARDEST engager, cap never lowers");
static_assert(AssaultWaves(0, false) == 0 && AssaultWaves(1, false) == 0 && AssaultWaves(2, false) == 4 && AssaultWaves(2, true) == 0, "ASSAULT 4th wave HARDEST non-TimeLimit");
static_assert(CaptureExtraIntensityIdx(0, 5) == -1 && CaptureExtraIntensityIdx(1, 3) == 0 && CaptureExtraIntensityIdx(1, 4) == 1 && CaptureExtraIntensityIdx(2, 0) == 1, "CAPTURE extra defenders");
static_assert(HoldoutScale(25, 4, 7, 1, 2, 3, 2).total == 25 && HoldoutScale(25, 4, 7, 1, 2, 3, 2).surge == 8, "HARDER keeps the manager's 25 (not 23), surge 8 (not 6)");
static_assert(HoldoutScale(40, 4, 7, 1, 3, 6, 4).total == 40 && HoldoutScale(40, 4, 7, 2, 3, 6, 6).total == 48, "never below the manager; past the cap retail + add");
static_assert(HoldoutScale(40, 4, 7, 1, 5, 6, 6).surge == 8 && HoldoutScale(40, 4, 7, 2, 5, 6, 6).surge == 10, "alive caps 8 / 10");
static_assert(CaptureExtraFor(1, 2, 4) == 0 && CaptureExtraFor(1, 2, 5) == -1 && CaptureExtraFor(2, 3, 5) == 1 && CaptureExtraFor(2, 3, 6) == 0 && CaptureExtraFor(2, 2, 9) == -1, "CAPTURE extras within the alive cap");
static_assert(HoldoutEngagers(5, 1, 3) == 4 && HoldoutEngagers(6, 2, 3) == 5 && HoldoutEngagers(0, 1, 3) == 0 && HoldoutEngagers(5, 1, 5) == 5, "HOLDOUT attackers");
static_assert(HuntedMaxAlive(6, 1, 2) == 7 && HuntedMaxAlive(4, 1, 2) == 6 && HuntedMaxAlive(6, 2, 2) == 8 && HuntedMaxAlive(4, 2, 2) == 7, "HUNTED max alive");
static_assert(HuntedMaxAlive(6, 1, 5) == 8 && HuntedMaxAlive(6, 2, 5) == 9 && HuntedMaxAlive(4, 2, 5) == 7 && HuntedMaxAlive(5, 1, 0) == 6, "HUNTED max alive by tier");
static_assert(HuntedPerAliveDelay(2, 0) == 2 && HuntedPerAliveDelay(2, 1) == 1 && HuntedPerAliveDelay(2, 2) == 1 && HuntedPerAliveDelay(1, 2) == 1, "HUNTED per-alive >= 1");
static_assert(HuntedBaseDelay(6, true, 1, 2, 5, false) == 2 && HuntedBaseDelay(6, true, 2, 2, 4, false) == 1 && HuntedBaseDelay(4, false, 1, 2, 3, false) == 3, "HUNTED base delay unified with fill6");
static_assert(HuntedBaseDelay(5, false, 1, 2, 2, true) == 2 && HuntedRetailDelay(2, true) == 2 && HuntedRetailDelay(3, true) == 5, "infected stage 2 raised to 3 keeps the -4 s");
static_assert(EnemySpeedScale(1, false, 1.0f) == 0.0f && EnemySpeedScale(2, false, 1.0f) > 1.07f && EnemySpeedScale(2, true, 1.1f) > 1.15f, "HARDEST speed scale");

}
