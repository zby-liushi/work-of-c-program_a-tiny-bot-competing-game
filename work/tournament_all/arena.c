/* ============================================================================
 * arena.c —— 正式规则 PvP 锦标赛引擎（本地测试用，不提交）
 *
 * 规则（作业说明 2026-12 版）：
 *   60x60 环面 / 每局 2–16 人 / 最多 1000 回合
 *   障碍约 8%，可通行区域连通；资源 10–50，三种环境：
 *     abundant   开局 180，每回合最多 +3
 *     limited    开局  75，每回合最多 +1
 *     exhaustible开局  30，每回合 +0
 *   同时结算：读观察 -> 扣费（<=0 死亡）-> 同时移动 -> 分享预扣 -> 攻击
 *             -> 同格采集平分（余数按种子/回合确定性分配）-> 结算收入/广播/刷资源
 *   计分（单局）：
 *     S = 扣费后存活并完成结算的回合数；A = 每回合结束能量之和（单回合上限 500）
 *     平均能量 = A / 1000
 *     对每个对手：权重 = 0.5 + clamp(我均能 - 他均能, -50, +50) / 100
 *                 对手失格时权重 = 1
 *     生存分 = 40 * S / 1000
 *     竞争分 = 60 * 平均权重
 *   正式赛程：15 张图（三种环境各 5 张）；>16 人时每张图重新分组，
 *   同图内组员固定，组内轮换全部席位；先对同一张图的轮换局取平均，
 *   再对 15 张图取平均，最终四舍五入保留两位。
 *
 * 本引擎把 bot 直接链接进来（bots.h），按席位轮换跑完 15 张图。
 * 输出机读行：RESULT "<name>" final=... ab=... li=... ex=... ...
 * ==========================================================================*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <time.h>

#include "bot_api.h"
#include "bots.h"

#ifndef MAXBOTS
#define MAXBOTS 128
#endif

#define MAPS_MAX 15

static int g_maxPlayers = MAX_PLAYERS;

/* ---------------- RNG ---------------- */
static uint64_t g_rs;
static void seedr(uint64_t s) { g_rs = s ? s : 88172645463325252ULL; }
static uint32_t r32(void) {
    g_rs ^= g_rs >> 12;
    g_rs ^= g_rs << 25;
    g_rs ^= g_rs >> 27;
    return (uint32_t)((g_rs * 2685821657736338717ULL) >> 32);
}
static int rr(int n) { return n <= 0 ? 0 : (int)(r32() % (uint32_t)n); }
static int rrange(int a, int b) { return a + rr(b - a + 1); }

/* ---------------- world ---------------- */
static uint8_t gwall[MAP_SIZE][MAP_SIZE];
static int16_t gres[MAP_SIZE][MAP_SIZE];
static uint32_t g_mapSeed;

static const int DX4[4] = {0, 1, 0, -1};
static const int DY4[4] = {-1, 0, 1, 0};
static int wrapi(int a) { a %= MAP_SIZE; if (a < 0) a += MAP_SIZE; return a; }
static int costOf(int t) { static const int c[5] = {1, 2, 1, 6, 1}; return c[t]; }
static int levelOf(int e) { return e <= 50 ? 1 : (e <= 150 ? 2 : 3); }

static uint8_t reach[MAP_SIZE][MAP_SIZE];
static int qx[MAP_SIZE * MAP_SIZE], qy[MAP_SIZE * MAP_SIZE];

static int bfs_reach(int sx, int sy) {
    memset(reach, 0, sizeof(reach));
    if (gwall[sy][sx]) return 0;
    int h = 0, t = 0, c = 0;
    qx[t] = sx; qy[t] = sy; t++; reach[sy][sx] = 1;
    while (h < t) {
        int x = qx[h], y = qy[h]; h++; c++;
        for (int d = 0; d < 4; d++) {
            int nx = wrapi(x + DX4[d]), ny = wrapi(y + DY4[d]);
            if (reach[ny][nx] || gwall[ny][nx]) continue;
            reach[ny][nx] = 1; qx[t] = nx; qy[t] = ny; t++;
        }
    }
    return c;
}

/* 作业要求可通行区域连通；随机 8% 墙后把孤立区域打通（会略微减少墙比例）。 */
static void ensure_connected(void) {
    for (int it = 0; it < 300; it++) {
        int sx = -1, sy = -1;
        for (int y = 0; y < MAP_SIZE && sx < 0; y++)
            for (int x = 0; x < MAP_SIZE; x++)
                if (!gwall[y][x]) { sx = x; sy = y; break; }
        if (sx < 0) return;
        bfs_reach(sx, sy);
        int ux = -1, uy = -1;
        for (int y = 0; y < MAP_SIZE && ux < 0; y++)
            for (int x = 0; x < MAP_SIZE; x++)
                if (!gwall[y][x] && !reach[y][x]) { ux = x; uy = y; break; }
        if (ux < 0) return;
        int x = ux, y = uy, g = 0;
        while (!reach[y][x] && g++ < 4 * MAP_SIZE) {
            gwall[y][x] = 0;
            int ddx = sx - x, ddy = sy - y;
            if (abs(ddx) >= abs(ddy)) x = wrapi(x + (ddx > 0 ? 1 : -1));
            else y = wrapi(y + (ddy > 0 ? 1 : -1));
        }
    }
}

/* 从“没有资源的可通行格”中均匀选点；可以与玩家同格；无空位则停止。 */
static void place_points(int n) {
    int cells[MAP_SIZE * MAP_SIZE];
    int m = 0;
    for (int y = 0; y < MAP_SIZE; y++)
        for (int x = 0; x < MAP_SIZE; x++)
            if (!gwall[y][x] && gres[y][x] == 0) cells[m++] = y * MAP_SIZE + x;
    for (int k = 0; k < n && m > 0; k++) {
        int j = rr(m);
        int idx = cells[j];
        cells[j] = cells[--m];
        gres[idx / MAP_SIZE][idx % MAP_SIZE] = (int16_t)rrange(10, 50);
    }
}

/* ---------------- players ---------------- */
typedef struct {
    int x, y, energy, alive, dq;
    long long A;
    int S;
    uint32_t bc;
    void *mem;
    int bot;
} P;

static P ps[MAX_PLAYERS];
static int g_count;

static void build_state(WorldState *s, int me, uint32_t bot_seed, int round) {
    memset(s, 0, sizeof(*s));
    s->round = round;
    s->self_id = me;
    s->x = ps[me].x;
    s->y = ps[me].y;
    s->energy = ps[me].energy;
    s->bot_seed = bot_seed;
    for (int dy = -7; dy <= 7; dy++)
        for (int dx = -7; dx <= 7; dx++) {
            int X = wrapi(ps[me].x + dx), Y = wrapi(ps[me].y + dy);
            s->tiles[dy + 7][dx + 7].wall = gwall[Y][X];
            s->tiles[dy + 7][dx + 7].resource_energy = gres[Y][X];
        }
    int n = 0;
    for (int i = 0; i < g_count; i++) {
        if (i == me || !ps[i].alive) continue;
        int dx = ps[i].x - ps[me].x, dy = ps[i].y - ps[me].y;
        dx = ((dx % MAP_SIZE) + MAP_SIZE) % MAP_SIZE;
        if (dx > MAP_SIZE / 2) dx -= MAP_SIZE;
        dy = ((dy % MAP_SIZE) + MAP_SIZE) % MAP_SIZE;
        if (dy > MAP_SIZE / 2) dy -= MAP_SIZE;
        if (dx < -7 || dx > 7 || dy < -7 || dy > 7) continue;
        VisiblePlayer *p = &s->players[n++];
        p->id = i;
        p->dx = dx;
        p->dy = dy;
        p->energy_level = levelOf(ps[i].energy);
        p->last_broadcast = ps[i].bc;
    }
    s->player_count = n;
}

static int adj(int a, int b) {
    int dx = ps[b].x - ps[a].x, dy = ps[b].y - ps[a].y;
    dx = ((dx % MAP_SIZE) + MAP_SIZE) % MAP_SIZE;
    if (dx > MAP_SIZE / 2) dx -= MAP_SIZE;
    dy = ((dy % MAP_SIZE) + MAP_SIZE) % MAP_SIZE;
    if (dy > MAP_SIZE / 2) dy -= MAP_SIZE;
    return (abs(dx) + abs(dy)) == 1;
}

typedef struct {
    long long A;
    int S;
    int dq;
} GameOut;

/* 一局。group/shift 决定每个席位坐哪个 bot。 */
static void run_game(uint64_t map_seed, int nInit, int spawnMax,
                     const int *group, int ngroup, int shift,
                     GameOut out[MAX_PLAYERS]) {
    g_mapSeed = (uint32_t)map_seed;
    seedr(map_seed * 6364136223846793005ULL + 1442695040888963407ULL);
    memset(gres, 0, sizeof(gres));
    for (int y = 0; y < MAP_SIZE; y++)
        for (int x = 0; x < MAP_SIZE; x++)
            gwall[y][x] = (uint8_t)(rr(1000) < 80);
    ensure_connected();
    place_points(nInit);

    g_count = ngroup;
    int usedx[MAX_PLAYERS], usedy[MAX_PLAYERS];
    for (int i = 0; i < g_count; i++) {
        int x, y, ok, g = 0;
        do {
            x = rr(MAP_SIZE); y = rr(MAP_SIZE); ok = !gwall[y][x];
            for (int j = 0; j < i && ok; j++)
                if (usedx[j] == x && usedy[j] == y) ok = 0;
        } while (!ok && g++ < 20000);
        if (!ok) { /* 极端情况：找第一个空格 */
            for (int yy = 0; yy < MAP_SIZE && !ok; yy++)
                for (int xx = 0; xx < MAP_SIZE && !ok; xx++)
                    if (!gwall[yy][xx]) { x = xx; y = yy; ok = 1; }
        }
        usedx[i] = x; usedy[i] = y;
        ps[i].x = x; ps[i].y = y; ps[i].energy = 100; ps[i].alive = 1;
        ps[i].dq = 0; ps[i].A = 0; ps[i].S = 0; ps[i].bc = 0; ps[i].mem = NULL;
        ps[i].bot = group[(i + shift) % ngroup];
    }

    uint32_t botSeed[MAX_PLAYERS];
    for (int i = 0; i < g_count; i++)
        botSeed[i] = (uint32_t)(map_seed * 2654435761u + (uint32_t)i * 40503u + 12345u);

    Action acts[MAX_PLAYERS];
    double callSec[MAX_PLAYERS];
    int round;
    for (round = 1; round <= MAX_ROUNDS; round++) {
        int alive = 0;
        for (int i = 0; i < g_count; i++) if (ps[i].alive) alive++;
        if (alive == 0) break;

        /* 1. 读取观察并返回动作（此阶段世界不变）。 */
        for (int i = 0; i < g_count; i++) {
            if (!ps[i].alive) continue;
            WorldState st;
            build_state(&st, i, botSeed[i], round);
            clock_t t0 = clock();
            acts[i] = STRATS[ps[i].bot](&st, &ps[i].mem);
            callSec[i] = (double)(clock() - t0) / (double)CLOCKS_PER_SEC;
        }

        /* 非法动作/超时：本局失格，动作不生效。 */
        for (int i = 0; i < g_count; i++) {
            if (!ps[i].alive) continue;
            int bad = 0;
            int t = (int)acts[i].type;
            int d = (int)acts[i].direction;
            if (t < 0 || t > 4) bad = 1;
            if (d < 0 || d > 3) bad = 1;
            if ((t == ACT_ATTACK || t == ACT_SHARE) &&
                (acts[i].target_id < 0 || acts[i].target_id >= g_count ||
                 acts[i].target_id == i)) bad = 1;
            if (callSec[i] > 2.0) bad = 1;
            if (bad) { ps[i].dq = 1; ps[i].alive = 0; }
        }

        /* 2. 统一扣费，扣费后 <=0 立即死亡（死亡回合不计 S）。 */
        for (int i = 0; i < g_count; i++) {
            if (!ps[i].alive) continue;
            ps[i].energy -= costOf((int)acts[i].type);
            if (ps[i].energy <= 0) { ps[i].alive = 0; ps[i].energy = 0; }
        }
        for (int i = 0; i < g_count; i++)
            if (ps[i].alive) ps[i].S++;

        /* 3. 同时移动。 */
        for (int i = 0; i < g_count; i++) {
            if (!ps[i].alive || acts[i].type != ACT_MOVE) continue;
            int d = (int)acts[i].direction;
            int nx = wrapi(ps[i].x + DX4[d]);
            int ny = wrapi(ps[i].y + DY4[d]);
            if (!gwall[ny][nx]) { ps[i].x = nx; ps[i].y = ny; }
        }

        long long pending[MAX_PLAYERS], gain[MAX_PLAYERS];
        memset(pending, 0, sizeof(pending));
        memset(gain, 0, sizeof(gain));

        /* 4. 有效分享先预扣，收入暂存（不参与本回合掠夺的 B）。 */
        for (int i = 0; i < g_count; i++) {
            if (!ps[i].alive || acts[i].type != ACT_SHARE) continue;
            int t = acts[i].target_id;
            if (t < 0 || t >= g_count || t == i || !ps[t].alive) continue;
            if (!adj(i, t)) continue;
            if (ps[i].energy < 21) continue;
            ps[i].energy -= 20;
            pending[t] += 20;
        }

        /* 5. 攻击：k 名攻击者，每人 floor(3B/(10k))；目标扣收益总和。 */
        int kcnt[MAX_PLAYERS];
        memset(kcnt, 0, sizeof(kcnt));
        for (int i = 0; i < g_count; i++) {
            if (!ps[i].alive || acts[i].type != ACT_ATTACK) continue;
            int t = acts[i].target_id;
            if (t < 0 || t >= g_count || t == i || !ps[t].alive) continue;
            if (!adj(i, t)) continue;
            kcnt[t]++;
        }
        for (int t = 0; t < g_count; t++) {
            if (!kcnt[t] || !ps[t].alive) continue;
            long long B = ps[t].energy;
            if (B < 0) B = 0;
            long long per = (3 * B) / (10LL * kcnt[t]);
            long long tot = per * kcnt[t];
            for (int i = 0; i < g_count; i++)
                if (ps[i].alive && acts[i].type == ACT_ATTACK &&
                    acts[i].target_id == t && adj(i, t))
                    gain[i] += per;
            ps[t].energy -= (int)tot;
            if (ps[t].energy < 0) ps[t].energy = 0;
        }

        /* 6. 同格采集者平分；余数按 (种子,回合,坐标) 派生顺序分配。 */
        {
            int done[MAX_PLAYERS];
            memset(done, 0, sizeof(done));
            for (int i = 0; i < g_count; i++) {
                if (done[i] || !ps[i].alive || acts[i].type != ACT_GATHER) continue;
                int gx = ps[i].x, gy = ps[i].y;
                int grp[MAX_PLAYERS], n = 0;
                for (int j = i; j < g_count; j++) {
                    if (done[j] || !ps[j].alive || acts[j].type != ACT_GATHER) continue;
                    if (ps[j].x == gx && ps[j].y == gy) { grp[n++] = j; done[j] = 1; }
                }
                if (!n) continue;
                int Q = gres[gy][gx];
                if (Q <= 0) continue;
                int base = Q / n, rem = Q - base * n;
                int ord[MAX_PLAYERS];
                for (int q = 0; q < n; q++) ord[q] = q;
                uint32_t h = (uint32_t)g_mapSeed * 2654435761u
                           ^ (uint32_t)round * 83492791u
                           ^ (uint32_t)(gy * MAP_SIZE + gx) * 19349663u;
                for (int q = n - 1; q > 0; q--) {
                    h = h * 1664525u + 1013904223u;
                    int j2 = (int)((h >> 8) % (uint32_t)(q + 1));
                    int tmp = ord[q]; ord[q] = ord[j2]; ord[j2] = tmp;
                }
                for (int q = 0; q < n; q++) {
                    int who = grp[ord[q]];
                    gain[who] += base + (q < rem ? 1 : 0);
                }
                gres[gy][gx] = 0;
            }
        }

        /* 7. 结算收入（上限 500）、广播、刷资源。 */
        for (int i = 0; i < g_count; i++) {
            if (!ps[i].alive) continue;
            long long e = ps[i].energy + pending[i] + gain[i];
            if (e > 500) e = 500;
            ps[i].energy = (int)e;
            ps[i].A += e;
        }
        for (int i = 0; i < g_count; i++)
            if (ps[i].alive) ps[i].bc = acts[i].broadcast;
        if (spawnMax > 0) place_points(spawnMax);
    }

    /* 局末清理也限时 2 秒；超时同样失格。 */
    for (int i = 0; i < g_count; i++) {
        clock_t t0 = clock();
        CLEANS[ps[i].bot](ps[i].mem);
        double dt = (double)(clock() - t0) / (double)CLOCKS_PER_SEC;
        if (dt > 2.0) ps[i].dq = 1;
        ps[i].mem = NULL;
        out[i].A = ps[i].A;
        out[i].S = ps[i].S;
        out[i].dq = ps[i].dq;
    }
}

/* ---------------- scoring ---------------- */
static double clampd(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static double game_score(const GameOut *st, int me, int n) {
    if (st[me].dq) return 0.0;
    double myAvg = st[me].A / 1000.0;
    double sumW = 0;
    for (int j = 0; j < n; j++) {
        if (j == me) continue;
        if (st[j].dq) { sumW += 1.0; continue; }
        double d = myAvg - st[j].A / 1000.0;
        sumW += 0.5 + clampd(d, -50.0, 50.0) / 100.0;
    }
    return 40.0 * st[me].S / 1000.0 + 60.0 * sumW / (double)(n - 1);
}

/* ---------------- aggregation ---------------- */
static double g_mapSum[MAPS_MAX][MAXBOTS];
static int    g_mapCnt[MAPS_MAX][MAXBOTS];
static double g_envSum[3][MAXBOTS];
static int    g_envCnt[3][MAXBOTS];
static long long g_aSum[3][MAXBOTS];
static long long g_sSum[3][MAXBOTS];
static int    g_dqCnt[3][MAXBOTS];
static int    g_games[3][MAXBOTS];

int main(int argc, char **argv) {
    int profile = -1;
    int maps = MAPS_MAX;
    unsigned startSeed = 20261207u;
    int verbose = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) profile = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-m") && i + 1 < argc) maps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) startSeed = (unsigned)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "-players") && i + 1 < argc) {
            int v = atoi(argv[++i]);
            if (v < 2 || v > MAX_PLAYERS) { fprintf(stderr, "-players 2..16\n"); return 2; }
            g_maxPlayers = v;
        } else if (!strcmp(argv[i], "-v")) verbose = 1;
    }
    if (maps < 1) maps = 1;
    if (maps > MAPS_MAX) maps = MAPS_MAX;

    if (NB > MAXBOTS) { fprintf(stderr, "too many bots (%d > %d)\n", NB, MAXBOTS); return 2; }
    if (maps > MAPS_MAX) maps = MAPS_MAX;

    /* 每张图：洗牌后按 <=16 人尽量均分；同图内组员固定，组内轮换席位。 */
    int order[MAXBOTS];
    for (int g = 0; g < maps; g++) {
        int prof = (profile >= 0) ? profile : (g % 3);
        if (prof < 0 || prof > 2) prof = 0;
        int nInit = (prof == 0) ? 180 : (prof == 1) ? 75 : 30;
        int spawnMax = (prof == 0) ? 3 : (prof == 1) ? 1 : 0;

        unsigned h = startSeed * 2654435761u + (unsigned)g * 40503u + 12345u;
        for (int i = 0; i < NB; i++) order[i] = i;
        for (int i = NB - 1; i > 0; i--) {
            h = h * 1664525u + 1013904223u;
            int j = (int)((h >> 8) % (unsigned)(i + 1));
            int t = order[i]; order[i] = order[j]; order[j] = t;
        }

        int ngroups = (NB + g_maxPlayers - 1) / g_maxPlayers;
        int base = NB / ngroups, rem = NB % ngroups;
        int pos = 0;
        uint64_t mapSeed = (uint64_t)startSeed * 100000ULL + (uint64_t)g * 7919ULL + 17ULL;

        for (int gi = 0; gi < ngroups; gi++) {
            int gs = base + (gi < rem ? 1 : 0);
            int group[MAX_PLAYERS];
            for (int k = 0; k < gs; k++) group[k] = order[pos + k];
            pos += gs;

            for (int shift = 0; shift < gs; shift++) {
                GameOut out[MAX_PLAYERS];
                run_game(mapSeed, nInit, spawnMax, group, gs, shift, out);
                for (int i = 0; i < gs; i++) {
                    int b = group[(i + shift) % gs];
                    double sc = game_score(out, i, gs);
                    g_mapSum[g][b] += sc;
                    g_mapCnt[g][b]++;
                    int pr = (profile >= 0) ? profile : (g % 3);
                    g_envSum[pr][b] += sc;
                    g_envCnt[pr][b]++;
                    g_aSum[pr][b] += out[i].A;
                    g_sSum[pr][b] += out[i].S;
                    g_dqCnt[pr][b] += out[i].dq;
                    g_games[pr][b]++;
                    if (verbose)
                        printf("map=%d env=%d group=%d shift=%d seat=%d bot=%s S=%d A=%lld dq=%d score=%.3f\n",
                               g, pr, gi, shift, i, BOT_NAMES[b], out[i].S,
                               out[i].A, out[i].dq, sc);
                }
            }
        }
    }

    /* 单图分 = 该图轮换局平均；最终分 = 15 张图等权平均。 */
    double finalScore[MAXBOTS];
    double envScore[3][MAXBOTS];
    int have[MAXBOTS];
    memset(have, 0, sizeof(have));
    memset(finalScore, 0, sizeof(finalScore));
    memset(envScore, 0, sizeof(envScore));

    for (int b = 0; b < NB; b++) {
        int mc = 0;
        for (int g = 0; g < maps; g++) {
            if (!g_mapCnt[g][b]) continue;
            mc++;
            if (g_mapCnt[g][b] > 0) finalScore[b] += g_mapSum[g][b] / g_mapCnt[g][b];
        }
        if (mc > 0) { finalScore[b] /= mc; have[b] = 1; }
        for (int p = 0; p < 3; p++) {
            double s = 0; int n = 0;
            for (int g = 0; g < maps; g++) {
                if ((profile >= 0 ? profile : (g % 3)) != p) continue;
                if (!g_mapCnt[g][b]) continue;
                s += g_mapSum[g][b] / g_mapCnt[g][b];
                n++;
            }
            envScore[p][b] = n ? s / n : 0.0;
        }
    }

    int idx[MAXBOTS], n = 0;
    for (int b = 0; b < NB; b++) if (have[b]) idx[n++] = b;
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (finalScore[idx[j]] > finalScore[idx[i]]) {
                int t = idx[i]; idx[i] = idx[j]; idx[j] = t;
            }

    printf("=== FINAL (official 15-map scoring) ===\n");
    printf("  rank  bot                          final  abundant  limited  exhaustible   games   dq\n");
    for (int i = 0; i < n; i++) {
        int b = idx[i];
        int games = g_games[0][b] + g_games[1][b] + g_games[2][b];
        int dq = g_dqCnt[0][b] + g_dqCnt[1][b] + g_dqCnt[2][b];
        printf("  %4d  %-28s %7.2f %9.2f %8.2f %12.2f %7d %4d\n",
               i + 1, BOT_NAMES[b], finalScore[b],
               envScore[0][b], envScore[1][b], envScore[2][b], games, dq);
    }

    printf("\n=== RESULT lines (machine readable) ===\n");
    for (int i = 0; i < n; i++) {
        int b = idx[i];
        long long A = g_aSum[0][b] + g_aSum[1][b] + g_aSum[2][b];
        long long S = g_sSum[0][b] + g_sSum[1][b] + g_sSum[2][b];
        int games = g_games[0][b] + g_games[1][b] + g_games[2][b];
        int dq = g_dqCnt[0][b] + g_dqCnt[1][b] + g_dqCnt[2][b];
        printf("RESULT \"%s\" final=%.4f ab=%.4f li=%.4f ex=%.4f avgA=%.1f avgS=%.1f games=%d dq=%d\n",
               BOT_NAMES[b], finalScore[b], envScore[0][b], envScore[1][b],
               envScore[2][b], games ? (double)A / games : 0.0,
               games ? (double)S / games : 0.0, games, dq);
    }
    return 0;
}
