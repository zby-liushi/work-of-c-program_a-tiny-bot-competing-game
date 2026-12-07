/* ============================================================================
 * arena.c —— 新规则 PvP 模拟器
 *
 * 规则：60×60 环面 / 2–16 人 / 最多 1000 回合 / 广播 v2
 * 资源：充足 180+3/回合，有限 75+1/回合，耗尽 30+0/回合
 * 计分：生存分 40*S/1000；竞争分 30 + 0.6*mean(clamp(平均能量差,±50))；
 *       平均能量 = A/1000。失格者该局 0 分，别人对它权重为 1。
 *
 * 席位轮换：同一张地图每席位跑一局，把 bot 们整体轮换到不同席位。
 * bot 由 bots.h 提供（run.ps1 生成），直接链接进本引擎。
 * ==========================================================================*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "bot_api.h"
#include "bots.h"

#define N  MAP_SIZE
static int g_player_count = MAX_PLAYERS;
#define MR MAX_ROUNDS

static uint64_t rs;
static void seedr(uint64_t s) { rs = s ? s : 88172645463325252ULL; }
static uint32_t r32(void) {
    rs ^= rs >> 12; rs ^= rs << 25; rs ^= rs >> 27;
    return (uint32_t)((rs * 2685821657736338717ULL) >> 32);
}
static int rr(int n) { return n <= 0 ? 0 : (int)(r32() % (uint32_t)n); }
static int rrange(int a, int b) { return a + rr(b - a + 1); }

static uint8_t  gwall[N][N];
static int16_t  gres[N][N];
static int g_spawnMax;

static const int DX4[4] = {0, 1, 0, -1};
static const int DY4[4] = {-1, 0, 1, 0};
static int wrapi(int a) { a %= N; if (a < 0) a += N; return a; }
static int costOf(int t) { static const int c[5] = {1, 2, 1, 6, 1}; return c[t]; }
static int levelOf(int e) { return e <= 50 ? 1 : (e <= 150 ? 2 : 3); }

static uint8_t reach[N][N];
static int qx[N * N], qy[N * N];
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
static void ensure_connected(void) {
    for (int it = 0; it < 300; it++) {
        int sx = -1, sy = -1;
        for (int y = 0; y < N && sx < 0; y++) for (int x = 0; x < N; x++)
            if (!gwall[y][x]) { sx = x; sy = y; break; }
        if (sx < 0) return;
        bfs_reach(sx, sy);
        int ux = -1, uy = -1;
        for (int y = 0; y < N && ux < 0; y++) for (int x = 0; x < N; x++)
            if (!gwall[y][x] && !reach[y][x]) { ux = x; uy = y; break; }
        if (ux < 0) return;
        int x = ux, y = uy, g = 0;
        while (!reach[y][x] && g++ < 4 * N) {
            gwall[y][x] = 0;
            int ddx = sx - x, ddy = sy - y;
            if (abs(ddx) >= abs(ddy)) x = wrapi(x + (ddx > 0 ? 1 : -1));
            else y = wrapi(y + (ddy > 0 ? 1 : -1));
        }
    }
}
static void place_points(int n) {
    int placed = 0, tries = 0;
    while (placed < n && tries < n * 60 + 2000) {
        tries++;
        int x = rr(N), y = rr(N);
        if (gwall[y][x] || gres[y][x]) continue;
        gres[y][x] = (int16_t)rrange(10, 50);
        placed++;
    }
}

typedef struct {
    int x, y, energy, alive, dq;
    long long A; int S;
    uint32_t bc;
    void *mem;
    int bot;                 /* 本局该席位用的是哪个 bot 槽位 */
} P;
static P ps[MAX_PLAYERS];
static int g_shift;          /* 本局席位轮换偏移 */
static int g_slot[MAX_PLAYERS];       /* 本图抽到的学生（bot 下标） */
static int g_pop[4096];      /* 人口池 */
static int g_popN = 0;
static int g_idx[4096];
static double g_msum[16][64];   /* [bot][map] score sum  */
static int    g_mcnt[16][64];   /* [bot][map] game count  */

static void build_state(WorldState *s, int me, uint32_t bot_seed, int round) {
    memset(s, 0, sizeof(*s));
    s->round = round; s->self_id = me;
    s->x = ps[me].x; s->y = ps[me].y;
    s->energy = ps[me].energy;
    s->bot_seed = bot_seed;
    for (int dy = -7; dy <= 7; dy++) for (int dx = -7; dx <= 7; dx++) {
        int X = wrapi(ps[me].x + dx), Y = wrapi(ps[me].y + dy);
        s->tiles[dy + 7][dx + 7].wall = gwall[Y][X];
        s->tiles[dy + 7][dx + 7].resource_energy = gres[Y][X];
    }
    int n = 0;
    for (int i = 0; i < g_player_count; i++) {
        if (i == me || !ps[i].alive) continue;
        int dx = ps[i].x - ps[me].x, dy = ps[i].y - ps[me].y;
        dx = ((dx % N) + N) % N; if (dx > N / 2) dx -= N;
        dy = ((dy % N) + N) % N; if (dy > N / 2) dy -= N;
        if (dx < -7 || dx > 7 || dy < -7 || dy > 7) continue;
        VisiblePlayer *p = &s->players[n++];
        p->id = i; p->dx = dx; p->dy = dy;
        p->energy_level = levelOf(ps[i].energy);
        p->last_broadcast = ps[i].bc;
    }
    s->player_count = n;
}

static int adj(int a, int b) {
    int dx = ps[b].x - ps[a].x, dy = ps[b].y - ps[a].y;
    dx = ((dx % N) + N) % N; if (dx > N / 2) dx -= N;
    dy = ((dy % N) + N) % N; if (dy > N / 2) dy -= N;
    return (abs(dx) + abs(dy)) == 1;
}

typedef struct {
    long long A; int S; int E; int dq;
    int mv, ga, idl, atk;      /* action counts */
    long long gsum;            /* energy obtained from gathering */
    long long robbed;          /* energy lost to attacks */
    long long vrsum;           /* sum of visible-resource counts over rounds */
} Stat;

static int g_traceOne = 0;
static long long g_verCnt[16];   /* broadcast version-byte histogram */   /* 只 trace 第一局 */
static int g_traceDone = 0;  /* 第一局 trace 结束后停止 */

static void run_game(uint64_t map_seed, int nInitial, int spawnMax, Stat out[MAX_PLAYERS], FILE *trace) {
    seedr(map_seed * 6364136223846793005ULL + 1442695040888963407ULL);
    memset(gres, 0, sizeof(gres));
    for (int y = 0; y < N; y++) for (int x = 0; x < N; x++)
        gwall[y][x] = (uint8_t)(rr(1000) < 80);
    ensure_connected();
    place_points(nInitial);
    g_spawnMax = spawnMax;

    int usedx[MAX_PLAYERS], usedy[MAX_PLAYERS];
    for (int i = 0; i < g_player_count; i++) {
        int x, y, ok, g = 0;
        do {
            x = rr(N); y = rr(N); ok = !gwall[y][x];
            for (int j = 0; j < i && ok; j++) if (usedx[j] == x && usedy[j] == y) ok = 0;
        } while (!ok && g++ < 20000);
        usedx[i] = x; usedy[i] = y;
        ps[i].x = x; ps[i].y = y; ps[i].energy = 100; ps[i].alive = 1;
        ps[i].dq = 0; ps[i].A = 0; ps[i].S = 0; ps[i].bc = 0; ps[i].mem = NULL;
        ps[i].bot = g_slot[(i + g_shift) % g_player_count];   /* 席位 -> 抽中的学生 */
    }

    uint32_t botSeed[MAX_PLAYERS];
    for (int i = 0; i < g_player_count; i++)
        botSeed[i] = (uint32_t)(map_seed * 2654435761u + (uint32_t)i * 40503u + 12345u);

    if (trace && g_traceOne) {
        fprintf(trace, "T %d %d\n", N, g_player_count);
        for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) fputc(gwall[y][x] ? '1' : '0', trace);
        fputc('\n', trace);
        for (int i = 0; i < g_player_count; i++) fprintf(trace, "%s%c", BOT_NAMES[ps[i].bot], i + 1 < g_player_count ? '|' : '\n');
        g_traceOne = 0;
    }
    static Action acts[MAX_PLAYERS];
    int mvc[MAX_PLAYERS], gac[MAX_PLAYERS], idlc[MAX_PLAYERS], atkc[MAX_PLAYERS];
    long long gsumc[MAX_PLAYERS], robbc[MAX_PLAYERS];
    memset(mvc, 0, sizeof(mvc)); memset(gac, 0, sizeof(gac));
    memset(idlc, 0, sizeof(idlc)); memset(atkc, 0, sizeof(atkc));
    memset(gsumc, 0, sizeof(gsumc)); memset(robbc, 0, sizeof(robbc));
    long long vrs[MAX_PLAYERS]; memset(vrs, 0, sizeof(vrs));
    int round;
    for (round = 1; round <= MR; round++) {
        int alive = 0;
        for (int i = 0; i < g_player_count; i++) if (ps[i].alive) alive++;
        if (alive == 0) break;

        for (int i = 0; i < g_player_count; i++) {
            if (!ps[i].alive) continue;
            WorldState st;
            build_state(&st, i, botSeed[i], round);
            acts[i] = STRATS[ps[i].bot](&st, &ps[i].mem);
        }

        for (int i = 0; i < g_player_count; i++) {
            if (!ps[i].alive) continue;
            switch ((int)acts[i].type) {
            case ACT_MOVE: mvc[i]++; break;
            case ACT_GATHER: gac[i]++; break;
            case ACT_IDLE: idlc[i]++; break;
            case ACT_ATTACK: atkc[i]++; break;
            default: break;
            }
            g_verCnt[((unsigned)acts[i].broadcast >> 28) & 0xF]++;
        }
        /* 视野内资源数（用来校准 bot 的稀缺阈值） */
        for (int i = 0; i < g_player_count; i++) {
            WorldState st2;
            int vc = 0;
            if (!ps[i].alive) continue;
            build_state(&st2, i, botSeed[i], round);
            for (int a = 0; a < VIEW_SIZE; a++)
                for (int b = 0; b < VIEW_SIZE; b++)
                    if (!st2.tiles[a][b].wall && st2.tiles[a][b].resource_energy > 0) vc++;
            vrs[i] += vc;
        }

        for (int i = 0; i < g_player_count; i++) {
            if (!ps[i].alive) continue;
            int c = costOf((int)acts[i].type);
            ps[i].energy -= c;
            if (ps[i].energy <= 0) { ps[i].alive = 0; ps[i].energy = 0; }
        }
        for (int i = 0; i < g_player_count; i++) if (ps[i].alive) ps[i].S++;

        for (int i = 0; i < g_player_count; i++) {
            if (!ps[i].alive) continue;
            int t = (int)acts[i].type, d = (int)acts[i].direction, tg = acts[i].target_id;
            if (t < 0 || t > 4 || d < 0 || d > 3) { ps[i].dq = 1; ps[i].alive = 0; continue; }
            if ((t == ACT_ATTACK || t == ACT_SHARE) && (tg < 0 || tg >= g_player_count || tg == i)) { ps[i].dq = 1; ps[i].alive = 0; }
        }

        for (int i = 0; i < g_player_count; i++) {
            if (!ps[i].alive || acts[i].type != ACT_MOVE) continue;
            int d = (int)acts[i].direction;
            if (d < 0 || d > 3) d = 0;
            int nx = wrapi(ps[i].x + DX4[d]), ny = wrapi(ps[i].y + DY4[d]);
            if (!gwall[ny][nx]) { ps[i].x = nx; ps[i].y = ny; }
        }

        int validAtk[MAX_PLAYERS], validShr[MAX_PLAYERS];
        memset(validAtk, 0, sizeof(validAtk));
        memset(validShr, 0, sizeof(validShr));
        for (int i = 0; i < g_player_count; i++) {
            if (!ps[i].alive) continue;
            int t = acts[i].target_id;
            if (acts[i].type == ACT_ATTACK || acts[i].type == ACT_SHARE) {
                if (t < 0 || t >= g_player_count || t == i || !ps[t].alive) continue;
                if (!adj(i, t)) continue;
                if (acts[i].type == ACT_SHARE && ps[i].energy < 21) continue;
                if (acts[i].type == ACT_ATTACK) validAtk[i] = 1; else validShr[i] = 1;
            }
        }
        long long gain[MAX_PLAYERS];
        memset(gain, 0, sizeof(gain));
        for (int i = 0; i < g_player_count; i++) if (validShr[i]) {
            ps[i].energy -= 20;
            gain[acts[i].target_id] += 20;
        }
        for (int i = 0; i < g_player_count; i++)
            if (ps[i].alive && ps[i].energy <= 0) { ps[i].alive = 0; ps[i].energy = 0; ps[i].S--; }

        int kcnt[MAX_PLAYERS];
        memset(kcnt, 0, sizeof(kcnt));
        for (int i = 0; i < g_player_count; i++) if (validAtk[i] && ps[i].alive) kcnt[acts[i].target_id]++;
        for (int t = 0; t < g_player_count; t++) {
            if (!kcnt[t]) continue;
            long long B = ps[t].alive ? ps[t].energy : 0;
            if (B < 0) B = 0;
            long long per = (3 * B) / (10LL * kcnt[t]);
            long long tot = per * kcnt[t];
            for (int i = 0; i < g_player_count; i++)
                if (validAtk[i] && ps[i].alive && acts[i].target_id == t) gain[i] += per;
            if (ps[t].alive) { ps[t].energy -= (int)tot; robbc[t] += tot; if (ps[t].energy < 0) ps[t].energy = 0; }
        }

        {
            int done[MAX_PLAYERS];
            memset(done, 0, sizeof(done));
            for (int i = 0; i < g_player_count; i++) {
                if (done[i] || !ps[i].alive || acts[i].type != ACT_GATHER) continue;
                int gx = ps[i].x, gy = ps[i].y, grp[MAX_PLAYERS], n = 0;
                for (int j = i; j < g_player_count; j++) {
                    if (done[j] || !ps[j].alive || acts[j].type != ACT_GATHER) continue;
                    if (ps[j].x == gx && ps[j].y == gy) { grp[n++] = j; done[j] = 1; }
                }
                if (!n) continue;
                int Q = gres[gy][gx];
                if (Q <= 0) continue;
                int base = Q / n, rem = Q - base * n;
                int ord[MAX_PLAYERS];
                for (int q = 0; q < n; q++) ord[q] = q;
                uint32_t h = (uint32_t)(gx * 73856093u ^ gy * 19349663u ^ (uint32_t)round * 83492791u);
                for (int q = n - 1; q > 0; q--) {
                    h = h * 1664525u + 1013904223u;
                    int j2 = (int)((h >> 8) % (uint32_t)(q + 1));
                    int tmp = ord[q]; ord[q] = ord[j2]; ord[j2] = tmp;
                }
                for (int q = 0; q < n; q++) {
                    int who = grp[ord[q]];
                    int got = base + (q < rem ? 1 : 0);
                    gain[who] += got;
                    gsumc[who] += got;
                }
                gres[gy][gx] = 0;
            }
        }

        for (int i = 0; i < g_player_count; i++) {
            if (!ps[i].alive) continue;
            long long e = ps[i].energy + gain[i];
            if (e > 500) e = 500;
            ps[i].energy = (int)e;
            ps[i].A += e;
        }

        for (int i = 0; i < g_player_count; i++) if (ps[i].alive) ps[i].bc = acts[i].broadcast;

        if (g_spawnMax > 0) place_points(g_spawnMax);

        if (trace && !g_traceDone) {
            fprintf(trace, "F %d\n", round);
            for (int i = 0; i < g_player_count; i++)
                fprintf(trace, "p %d %d %d %d %d\n", i, ps[i].x, ps[i].y, ps[i].energy, ps[i].alive);
            if (round % 10 == 0) {
                fprintf(trace, "r");
                for (int y = 0; y < N; y++) for (int x = 0; x < N; x++)
                    if (gres[y][x] > 0) fprintf(trace, " %d:%d", y * N + x, gres[y][x]);
                fprintf(trace, "\n");
            }
        }
    }

    if (trace) g_traceDone = 1;

    for (int i = 0; i < g_player_count; i++) {
        out[i].A = ps[i].A; out[i].S = ps[i].S;
        out[i].E = ps[i].alive ? ps[i].energy : 0;
        out[i].dq = ps[i].dq;
        out[i].mv = mvc[i]; out[i].ga = gac[i]; out[i].idl = idlc[i]; out[i].atk = atkc[i];
        out[i].gsum = gsumc[i]; out[i].robbed = robbc[i]; out[i].vrsum = vrs[i];
        CLEANS[ps[i].bot](ps[i].mem);
        ps[i].mem = NULL;
    }
}

/* ---- per-game records for percentile / tail analysis ---- */
#define MAXG 512
typedef struct { double A; int S, mv, ga; } GRec;
static GRec gRec[16][3][MAXG];
static int  gN[16][3];
static int cmpGRec(const void *a, const void *b) {
    double x = ((const GRec *)a)->A, y = ((const GRec *)b)->A;
    if (x < y) return -1;
    if (x > y) return 1;
    return 0;
}

static double clampd(double v, double lo, double hi) {    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}
static double game_score(const Stat *st, int me) {
    if (st[me].dq) return 0.0;
    double myAvg = st[me].A / 1000.0;
    double sumW = 0;
    for (int j = 0; j < g_player_count; j++) {
        if (j == me) continue;
        if (st[j].dq) { sumW += 1.0; continue; }
        double d = myAvg - st[j].A / 1000.0;
        sumW += 0.5 + clampd(d, -50.0, 50.0) / 100.0;
    }
    return 40.0 * st[me].S / 1000.0 + 60.0 * sumW / (g_player_count - 1);
}

int main(int argc, char **argv) {
    int profile = 0, maps = 1, startSeed = 1, verbose = 0, popArg = 0;
    const char *tracePath = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) profile = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-m") && i + 1 < argc) maps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) startSeed = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-pop") && i + 1 < argc) popArg = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-players")) {
            char *end;
            if (++i == argc) {
                fprintf(stderr, "-players requires a seat count\n");
                return 2;
            }
            long count = strtol(argv[i], &end, 10);
            if (*end || count < 2 || count > MAX_PLAYERS) {
                fprintf(stderr, "seat count must be between 2 and %d\n", MAX_PLAYERS);
                return 2;
            }
            g_player_count = (int)count;
        }
        else if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (!strcmp(argv[i], "-trace") && i + 1 < argc) tracePath = argv[++i];
    }

    if (popArg > 0 && popArg < g_player_count) {
        fprintf(stderr, "population must be at least the seat count\n");
        return 2;
    }
    FILE *trace = tracePath ? fopen(tracePath, "w") : NULL;
    g_traceOne = (trace != NULL);

    double botTot[16] = {0};
    int botCnt[16] = {0};
    double byProfile[3] = {0}; int cntByProfile[3] = {0};

    /* detail: per (bot, profile) averages, and pairwise avg-A differences */
    static double dA[16][3], dS[16][3];
    static int    dN[16][3];
    static double dMV[16][3], dGA[16][3], dIDL[16][3], dGS[16][3], dRB[16][3], dVR[16][3];
    static double dA2[16][3];
    static int    dDq[16][3];
    static int    dWin[16][3], dTop2[16][3], dGames[16][3];
    static double pD[3][16][16];
    static int    pC[3][16][16];

    g_popN = (popArg > 0) ? popArg : g_player_count;
    if (g_popN > 4096) g_popN = 4096;
    for (int k = 0; k < g_popN; k++) g_pop[k] = k % NB;

    for (int g = 0; g < maps; g++) {
        int prof = (profile >= 0) ? profile : (g % 3);
        {   /* 随机重新分组：每张图从人口池抽 g_player_count 人 */
            unsigned h = (unsigned)startSeed * 2654435761u + (unsigned)g * 40503u + 12345u;
            int i;
            for (i = 0; i < g_popN; i++) g_idx[i] = i;
            for (i = g_popN - 1; i > 0; i--) {
                int j, t;
                h = h * 1664525u + 1013904223u;
                j = (int)((h >> 8) % (unsigned)(i + 1));
                t = g_idx[i]; g_idx[i] = g_idx[j]; g_idx[j] = t;
            }
        }
        /* 每组并行：按洗好的顺序按席位人数分组 */
        for (int gs = 0; gs + g_player_count <= g_popN; gs += g_player_count) {
            for (int gi = 0; gi < g_player_count; gi++) g_slot[gi] = g_pop[g_idx[gs + gi]];
        int ni = (prof == 0) ? 180 : (prof == 1) ? 75 : 30;
        int sm = (prof == 0) ? 3 : (prof == 1) ? 1 : 0;
        uint64_t seed = (uint64_t)(startSeed + g);

        /* 同一张地图轮换所有席位 */
        for (int shift = 0; shift < g_player_count; shift++) {
            g_shift = shift;
            Stat st[MAX_PLAYERS];
            double scArr[MAX_PLAYERS];
            run_game(seed, ni, sm, st, trace);
            for (int i = 0; i < g_player_count; i++) {
                double sc = game_score(st, i);
                scArr[i] = sc;
                int botIdx = g_slot[(i + shift) % g_player_count];
                botTot[botIdx] += sc; botCnt[botIdx]++;
                if (g < 64) { g_msum[botIdx][g] += sc; g_mcnt[botIdx][g]++; }
                byProfile[prof] += sc; cntByProfile[prof]++;
                dA[botIdx][prof] += (double)st[i].A;
                dA2[botIdx][prof] += (double)st[i].A * (double)st[i].A;
                dS[botIdx][prof] += (double)st[i].S;
                dMV[botIdx][prof] += st[i].mv;
                dGA[botIdx][prof] += st[i].ga;
                dIDL[botIdx][prof] += st[i].idl;
                dGS[botIdx][prof] += (double)st[i].gsum;
                dRB[botIdx][prof] += (double)st[i].robbed;
                dVR[botIdx][prof] += (double)st[i].vrsum;
                if (st[i].dq) dDq[botIdx][prof]++;
                if (gN[botIdx][prof] < MAXG) {
                    GRec *gr = &gRec[botIdx][prof][gN[botIdx][prof]];
                    gr->A = (double)st[i].A; gr->S = st[i].S;
                    gr->mv = st[i].mv; gr->ga = st[i].ga;
                }
                gN[botIdx][prof]++;
                dN[botIdx][prof]++;
                if (verbose)
                    printf("map=%d shift=%d seat=%d bot=%s S=%d E=%d A=%lld dq=%d score=%.2f\n",
                           g, shift, i, BOT_NAMES[botIdx], st[i].S, st[i].E, (long long)st[i].A, st[i].dq, sc);
            }
            /* per-game ranking among distinct bots (by mean score of their seats) */
            {
                double bsum[16]; int bcnt[16];
                for (int b = 0; b < NB; b++) { bsum[b] = 0; bcnt[b] = 0; }
                for (int i = 0; i < g_player_count; i++) {
                    int b = g_slot[(i + shift) % g_player_count];
                    bsum[b] += scArr[i]; bcnt[b]++;
                }
                {
                    double mx = -1e18, second = -1e18;
                    for (int b = 0; b < NB; b++) {
                        double v;
                        if (!bcnt[b]) continue;
                        v = bsum[b] / bcnt[b];
                        if (v > mx) { second = mx; mx = v; }
                        else if (v > second) second = v;
                    }
                    for (int b = 0; b < NB; b++) {
                        double v;
                        if (!bcnt[b]) continue;
                        v = bsum[b] / bcnt[b];
                        dGames[b][prof]++;
                        if (v >= mx - 1e-9) dWin[b][prof]++;
                        if (v >= second - 1e-9) dTop2[b][prof]++;
                    }
                }
            }
            /* pairwise cumulative-energy difference inside this game */
            for (int a = 0; a < g_player_count; a++) {                for (int b = a + 1; b < g_player_count; b++) {
                    int bi = g_slot[(a + shift) % g_player_count];
                    int bj = g_slot[(b + shift) % g_player_count];
                    double d;
                    if (bi == bj) continue;
                    d = (double)st[a].A - (double)st[b].A;
                    pD[prof][bi][bj] += d; pC[prof][bi][bj]++;
                    pD[prof][bj][bi] -= d; pC[prof][bj][bi]++;
                }
            }
        }
        }
    }
    if (trace) fclose(trace);

    /* ================= 正式格式报表 ================= */
    {
        int order[16], i, j, n = 0;
        for (i = 0; i < NB; i++) if (botCnt[i]) order[n++] = i;
        for (i = 0; i < n; i++)            /* 按最终分降序 */
            for (j = i + 1; j < n; j++)
                if (botTot[order[j]] / botCnt[order[j]] > botTot[order[i]] / botCnt[order[i]]) {
                    int t = order[i]; order[i] = order[j]; order[j] = t;
                }

        printf("=== FINAL (official format) ===\n");
        printf("  rank  bot                       final   win%%  top2%%   maps   games\n");
        for (i = 0; i < n; i++) {
            int b = order[i], mc = 0, tg = 0, tw = 0, t2 = 0, k;
            for (j = 0; j < maps && j < 64; j++) if (g_mcnt[b][j]) mc++;
            for (k = 0; k < 3; k++) { tg += dGames[b][k]; tw += dWin[b][k]; t2 += dTop2[b][k]; }
            printf("  %4d  %-24s %7.2f %5.1f%% %5.1f%% %6d %7d\n",
                   i + 1, BOT_NAMES[b], botTot[b] / botCnt[b],
                   tg ? 100.0 * tw / tg : 0.0, tg ? 100.0 * t2 / tg : 0.0,
                   mc, botCnt[b]);
        }

        printf("\n=== single-map score (mean of that map's rotations) ===\n");
        printf("  map  env   ");
        for (i = 0; i < n; i++) printf(" %-8.8s", BOT_NAMES[order[i]]);
        printf("\n");
        for (j = 0; j < maps && j < 64; j++) {
            int prof2 = (profile >= 0) ? profile : (j % 3);
            printf("  %3d  %-5s ", j, prof2 == 0 ? "abund" : (prof2 == 1 ? "limit" : "exhau"));
            for (i = 0; i < n; i++) {
                int b = order[i];
                if (g_mcnt[b][j]) printf(" %8.2f", g_msum[b][j] / g_mcnt[b][j]);
                else printf(" %8s", "-");
            }
            printf("\n");
        }
    }

    printf("=== field summary ===\n");
    double tot = 0; int n = 0;
    for (int p = 0; p < 3; p++) if (cntByProfile[p]) {
        printf("  profile %d: %.4f (%d games)\n", p, byProfile[p] / cntByProfile[p], cntByProfile[p]);
        tot += byProfile[p]; n += cntByProfile[p];
    }
    if (n) printf("  OVERALL: %.4f\n", tot / n);

    printf("\n=== broadcast version-byte census ===\n");
    for (int v = 0; v < 16; v++)
        if (g_verCnt[v]) printf("  ver %2d : %lld\n", v, g_verCnt[v]);

    /* ---- detail report: avgA / avgS per profile + pairwise A diff ---- */
    printf("\n=== detail (avgA = avg cumulative energy, avgS = avg survival rounds) ===\n");
    for (int p = 0; p < 3; p++) {
        int any = 0;
        for (int b = 0; b < NB; b++) if (dN[b][p]) any = 1;
        if (!any) continue;
        printf("profile %d (%s):\n", p, p == 0 ? "abundant" : (p == 1 ? "limited" : "exhaustible"));
        printf("  %-18s %7s %12s %8s %9s %5s %5s %5s %9s %8s %5s %4s\n", "bot", "games", "avgA", "sdA", "avgS", "mv", "ga", "idl", "gsum", "robbed", "vres", "dq");
        for (int b = 0; b < NB; b++) {
            double n = (double)dN[b][p];
            double mean, var;
            if (!dN[b][p]) continue;
            mean = dA[b][p] / n;
            var = dA2[b][p] / n - mean * mean;
            if (var < 0) var = 0;
            printf("  %-18s %7d %12.0f %8.0f %9.1f %5.0f %5.0f %5.0f %9.0f %8.0f %5.1f %4d\n",
                   BOT_NAMES[b], dN[b][p], mean, sqrt(var), dS[b][p] / n,
                   dMV[b][p] / n, dGA[b][p] / n, dIDL[b][p] / n,
                   dGS[b][p] / n, dRB[b][p] / n,
                   dS[b][p] > 0 ? dVR[b][p] / dS[b][p] : 0.0, dDq[b][p]);
            if (gN[b][p] > 4) {
                int n2 = gN[b][p] < MAXG ? gN[b][p] : MAXG;
                GRec tmp[MAXG];
                int i10;
                double wA = 0, wS = 0, wmv = 0, wga = 0;
                memcpy(tmp, gRec[b][p], sizeof(GRec) * (size_t)n2);
                qsort(tmp, (size_t)n2, sizeof(GRec), cmpGRec);
                i10 = n2 / 10; if (i10 < 1) i10 = 1;
                for (int k = 0; k < i10; k++) {
                    wA += tmp[k].A; wS += tmp[k].S; wmv += tmp[k].mv; wga += tmp[k].ga;
                }
                printf("    tail: P10=%8.0f P50=%8.0f P90=%8.0f | worst10%%: avgA=%8.0f avgS=%6.1f mv=%5.1f ga=%5.1f\n",
                       tmp[n2 / 10].A, tmp[n2 / 2].A, tmp[(n2 * 9) / 10].A,
                       wA / i10, wS / i10, wmv / i10, wga / i10);
            }
        }
        if (NB > 1) {
            printf("  pairwise avgA diff (row minus col, + means row is better):\n");
            printf("  %-14s", "");
            for (int b = 0; b < NB; b++) printf("%10.10s", BOT_NAMES[b]);
            printf("\n");
            for (int i = 0; i < NB; i++) {
                printf("  %-14.14s", BOT_NAMES[i]);
                for (int j = 0; j < NB; j++) {
                    if (i == j) printf("%10s", "--");
                    else if (pC[p][i][j] > 0) printf("%10.0f", pD[p][i][j] / pC[p][i][j]);
                    else printf("%10s", "?");
                }
                printf("\n");
            }
        }
        {
            int any = 0;
            for (int b = 0; b < NB; b++) if (dGames[b][p]) any = 1;
            if (any) {
                printf("  win rate:\n");
                printf("  %-18s %7s %8s %8s\n", "bot", "games", "win%", "top2%");
                for (int b = 0; b < NB; b++) {
                    if (!dGames[b][p]) continue;
                    printf("  %-18s %7d %7.1f%% %7.1f%%\n", BOT_NAMES[b], dGames[b][p],
                           100.0 * dWin[b][p] / dGames[b][p],
                           100.0 * dTop2[b][p] / dGames[b][p]);
                }
            }
        }
    }
    return 0;
}
