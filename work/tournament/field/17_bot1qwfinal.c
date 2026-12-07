/*
 * bot.c — 资源竞争机器人 v1
 *
 * 设计: 以"不死"为硬约束, 候选动作(采集/攻击/移动/待机)统一按"净能量期望(×10)"打分取最大。
 *   - 15×15 视野内 Dijkstra, 入格代价 = 2 + 危险期望 + 威胁广播惩罚
 *   - 危险期望 = Σ 0.3·E·P_atk(对手): 相邻全额, 同格半额(下回合会被贴身), 两格 1/8, 更远忽略
 *   - 攻击只对"此刻相邻"的目标评估; 对手静止/在采集 → 命中率上调
 *   - 广播: 只有自己是最近者时才发 RESOURCE_TARGET; 收到的 TARGET 按"言行一致率"加权
 *   - 记忆全部在 Mem(≈11KB), 无全局/静态可变状态
 */
#include "bot_api.h"
#include <stdlib.h>
#ifdef BOT_DEBUG
#include <stdio.h>
#endif

#define N       MAP_SIZE
#define VN      VIEW_SIZE
#define CELLS   (VN * VN)
#define START   ((VN / 2) * VN + VN / 2)
#define INF     0x3fffffff
#define CAP     500

typedef struct {
    int16_t x, y, round;             /* 上次看到的绝对位置与回合 */
    uint8_t msg_ok, msg_total;       /* 广播言行一致计数 */
    uint8_t hostile, still;          /* 贴身攻击过 / 上回合未移动 */
} OppMem;

typedef struct { int8_t x, y; int16_t round; } Note;

typedef struct {
    uint8_t  wall[N][N];
    uint16_t seen[N][N];             /* 上次观察回合, 0 = 从未 */
    OppMem   opp[MAX_PLAYERS];
    Note     hint[16];   int nhint;
    Note     threat[16]; int nthreat;
    int res_ema;                    /* 视野内资源格数 ×10 的 EMA */
    int res_peak;                   /* 前 40 回合视野内资源格数峰值 ×10 */
    int profile;                    /* 0 充足 1 有限 2 耗尽 */
    int expected_min;               /* 本回合若无收入, 下回合最低能量 */
    int explore_dir;                /* 上次探索方向, 防来回抖动 */
} Mem;

typedef struct {
    int dist[CELLS], steps[CELLS], first[CELLS];
    unsigned char done[CELLS];
} Path;

static const int DX[4] = { 0, 1, 0, -1 };   /* 与 Direction 枚举同序 */
static const int DY[4] = { -1, 0, 1, 0 };

static int iabs(int v) { return v < 0 ? -v : v; }
static int mini(int a, int b) { return a < b ? a : b; }
static int maxi(int a, int b) { return a > b ? a : b; }
static int mod60(int v) { v %= N; return v < 0 ? v + N : v; }
static int td1(int a, int b) { int d = iabs(a - b); return d > N / 2 ? N - d : d; }
static int tdist(int ax, int ay, int bx, int by) { return td1(ax, bx) + td1(ay, by); }
static int sdelta(int from, int to) { int d = (to - from) % N; if (d < 0) d += N; if (d > N / 2) d -= N; return d; }

/* 对手发起攻击的先验概率 ×10 */
static int p_atk10(const Mem *m, const VisiblePlayer *p) {
    if (m->opp[p->id].hostile) return 9;
    return p->energy_level >= 2 ? 4 : 2;
}

/* 站到 (ax,ay) 后的期望被攻击损失 ×10
 *   d==1: 对方可直接命中, 全额          d==0: 同格本回合免疫, 但下回合大概率被贴身, 半额
 *   d==2: 对方须先贴近, 我有一回合反应时间, 低额   d>=3: 忽略 */
static int danger10(const WorldState *s, const Mem *m, int ax, int ay) {
    int loss = 0;
    for (int i = 0; i < s->player_count; i++) {
        const VisiblePlayer *p = &s->players[i];
        int px = mod60(s->x + p->dx), py = mod60(s->y + p->dy);
        int d = tdist(ax, ay, px, py);
        int base = 3 * s->energy * p_atk10(m, p) / 10;     /* 0.3·E·P ×10 */
        if (d == 1) loss += base;
        else if (d == 0) loss += base / 2;
        else if (d == 2) loss += base / 8;
    }
    return loss;
}

static int threat_pen(const Mem *m, int ax, int ay) {
    int pen = 0;
    for (int i = 0; i < m->nthreat; i++)
        if (tdist(ax, ay, m->threat[i].x, m->threat[i].y) <= 3) pen += 60;
    return pen;
}

static void build_paths(const WorldState *s, const Mem *m, Path *pp) {
    for (int i = 0; i < CELLS; i++) { pp->dist[i] = INF; pp->steps[i] = INF; pp->first[i] = -1; pp->done[i] = 0; }
    pp->dist[START] = 0; pp->steps[START] = 0;
    for (int it = 0; it < CELLS; it++) {
        int u = -1, best = INF;
        for (int i = 0; i < CELLS; i++) if (!pp->done[i] && pp->dist[i] < best) { best = pp->dist[i]; u = i; }
        if (u < 0) break;
        pp->done[u] = 1;
        int ux = u % VN, uy = u / VN;
        for (int k = 0; k < 4; k++) {
            int vx = ux + DX[k], vy = uy + DY[k];
            if (vx < 0 || vy < 0 || vx >= VN || vy >= VN || s->tiles[vy][vx].wall) continue;
            int v = vy * VN + vx;
            int ax = mod60(s->x + vx - VN / 2), ay = mod60(s->y + vy - VN / 2);
            int nd = pp->dist[u] + 20 + danger10(s, m, ax, ay) + threat_pen(m, ax, ay);
            if (nd < pp->dist[v]) {
                pp->dist[v] = nd; pp->steps[v] = pp->steps[u] + 1;
                pp->first[v] = (u == START) ? k : pp->first[u];
            }
        }
    }
}

static void add_note(Note *list, int *n, int x, int y, int round) {
    for (int i = 0; i < *n; i++)
        if (list[i].x == x && list[i].y == y) { list[i].round = (int16_t)round; return; }
    if (*n < 16) { list[*n].x = (int8_t)x; list[*n].y = (int8_t)y; list[*n].round = (int16_t)round; (*n)++; }
}

static void expire_notes(Note *list, int *n, int round, int ttl) {
    int w = 0;
    for (int i = 0; i < *n; i++) if (round - list[i].round <= ttl) list[w++] = list[i];
    *n = w;
}

Action execute_strategy(const WorldState *state, void **user_memory) {
    Action action = idle_action();
    if (!state || !user_memory) return action;

    if (!*user_memory) {
        Mem *fresh = calloc(1, sizeof(Mem));
        if (!fresh) return action;
        *user_memory = fresh;
    }
    Mem *m = *(Mem **)user_memory;

    const int round = state->round, E = state->energy, hx = state->x, hy = state->y;
    const int attacked = (m->expected_min > 0 && E < m->expected_min);

    /* ================= 1 感知: 地图 ================= */
    int age[VN][VN];
    int res_cnt = 0;
    for (int dy = 0; dy < VN; dy++) for (int dx = 0; dx < VN; dx++) {
        int ax = mod60(hx + dx - VN / 2), ay = mod60(hy + dy - VN / 2);
        const Tile *t = &state->tiles[dy][dx];
        age[dy][dx] = m->seen[ay][ax] ? round - m->seen[ay][ax] : 10000;
        m->wall[ay][ax] = (uint8_t)t->wall;
        m->seen[ay][ax] = (uint16_t)round;
        if (t->resource_energy > 0) res_cnt++;
    }
    m->res_ema = (m->res_ema * 9 + res_cnt * 10) / 10;
    if (res_cnt * 10 > m->res_peak) m->res_peak = res_cnt * 10;
    if (round == 40) m->profile = m->res_peak >= 80 ? 0 : m->res_peak >= 40 ? 1 : 2;

    /* ================= 被攻击归因 ================= */
    if (attacked) {
        int cnt = 0, who = -1;
        for (int i = 0; i < state->player_count; i++) {
            const VisiblePlayer *p = &state->players[i];
            if (iabs(p->dx) + iabs(p->dy) == 1) { cnt++; who = p->id; }
        }
        if (cnt == 1 && who >= 0 && who < MAX_PLAYERS) m->opp[who].hostile = 1;
    }

    /* ================= 感知: 玩家与广播 ================= */
    struct { int x, y, id; } claims[MAX_PLAYERS];
    int ncl = 0;
    for (int i = 0; i < state->player_count; i++) {
        const VisiblePlayer *p = &state->players[i];
        if (p->id < 0 || p->id >= MAX_PLAYERS) continue;
        int px = mod60(hx + p->dx), py = mod60(hy + p->dy);
        OppMem *o = &m->opp[p->id];
        int pvx = o->x, pvy = o->y, pvr = o->round;

        BroadcastMessage msg;
        int has = unpack_broadcast(p->last_broadcast, &msg) &&
                  (msg.recipient == BROADCAST_ALL || msg.recipient == state->self_id);
        if (has && msg.type == MSG_RESOURCE_TARGET) {
            /* 言行一致: 他这回合的位置比上回合更接近他声明的目标 */
            int toward = (pvr == round - 1) && (tdist(px, py, msg.x, msg.y) < tdist(pvx, pvy, msg.x, msg.y));
            if (o->msg_total < 255) o->msg_total++;
            if (toward && o->msg_ok < 255) o->msg_ok++;
            claims[ncl].x = msg.x; claims[ncl].y = msg.y; claims[ncl].id = p->id; ncl++;
        } else if (has && msg.type == MSG_RESOURCE_HINT) {
            add_note(m->hint, &m->nhint, msg.x, msg.y, round);
        } else if (has && msg.type == MSG_THREAT) {
            add_note(m->threat, &m->nthreat, msg.x, msg.y, round);
        }
        o->x = (int16_t)px; o->y = (int16_t)py; o->round = (int16_t)round;
        o->still = (uint8_t)(pvr == round - 1 && pvx == px && pvy == py);
    }
    expire_notes(m->hint, &m->nhint, round, 15);
    expire_notes(m->threat, &m->nthreat, round, 10);

    /* ================= 硬约束: 濒死 ================= */
    if (E <= 2) {
        if (state->tiles[VN / 2][VN / 2].resource_energy > 0) action.type = ACT_GATHER;
        m->expected_min = E - 1;
        return action;
    }

    /* ================= 2 评估 ================= */
    Path pp;
    build_paths(state, m, &pp);
    const int d_here = danger10(state, m, hx, hy);

    /* 候选统一单位: 净能量 ×10 */
    int best = -10 - d_here;                 /* IDLE */
    int move_dir = -1, move_cell = -1;

    /* --- (a) 脚下采集 --- */
    int Q0 = state->tiles[VN / 2][VN / 2].resource_energy;
    if (Q0 > 0) {
        int co = 0;
        for (int i = 0; i < state->player_count; i++)
            if (state->players[i].dx == 0 && state->players[i].dy == 0) co++;
        int qe = mini(Q0, maxi(0, CAP - E));
        int ev = 10 * qe / (co + 1) - 10 - d_here;
        if (ev > best) { best = ev; action.type = ACT_GATHER; action.target_id = -1; move_dir = -1; }
    }

    /* --- (b) 攻击: 只打此刻相邻且不同格 --- */
    if (E >= 12) {
        for (int i = 0; i < state->player_count; i++) {
            const VisiblePlayer *p = &state->players[i];
            if (iabs(p->dx) + iabs(p->dy) != 1) continue;
            int B = p->energy_level == 3 ? 300 : p->energy_level == 2 ? 100 : 30;
            int on_res = state->tiles[p->dy + VN / 2][p->dx + VN / 2].resource_energy > 0;
            int phit = (m->opp[p->id].still && on_res) ? 8 : m->opp[p->id].still ? 6 : 4;
            /* 我攻击时不移动, 对方若反击必中 → 风险 = 0.3·E·P_atk */
            int ev = 3 * B * phit / 10 - 60 - 3 * E * p_atk10(m, p) / 10;
            if (ev > best) { best = ev; action.type = ACT_ATTACK; action.target_id = p->id; move_dir = -1; }
        }
    }

    /* --- (c) 走向视野内资源 --- */
    if (E >= 3) {
        for (int vy = 0; vy < VN; vy++) for (int vx = 0; vx < VN; vx++) {
            int Q = state->tiles[vy][vx].resource_energy;
            if (Q <= 0) continue;
            int c = vy * VN + vx;
            if (c == START || pp.dist[c] >= INF) continue;
            int ax = mod60(hx + vx - VN / 2), ay = mod60(hy + vy - VN / 2);
            int steps = pp.steps[c];
            int contest = 0;
            for (int i = 0; i < state->player_count; i++) {
                const VisiblePlayer *p = &state->players[i];
                int pd = tdist(mod60(hx + p->dx), mod60(hy + p->dy), ax, ay);
                if (pd == 0) contest += 2;            /* 他站在资源上, 这回合就会采走 */
                else if (pd <= steps) contest++;      /* 同时到达 → 平分 */
            }
            for (int i = 0; i < ncl; i++) {
                const OppMem *o = &m->opp[claims[i].id];
                int trust = 10 * (o->msg_ok + 1) / (o->msg_total + 2);
                if (claims[i].x == ax && claims[i].y == ay && trust >= 5 &&
                    tdist(o->x, o->y, ax, ay) < steps) contest++;
            }
            int qe = mini(Q, maxi(0, CAP - E));
            int ev = 10 * qe / (contest + 1) - 10 - pp.dist[c] - 3 * steps;
            if (ev > best) { best = ev; action.type = ACT_MOVE; action.target_id = -1; move_dir = pp.first[c]; move_cell = c; }
        }

        /* --- (c2) 避险: 没有资源值得去, 但原地危险高 → 走到最便宜的非相邻格 --- */
        {
            int fc = -1, fd = INF;
            for (int c = 0; c < CELLS; c++) {
                if (c == START || pp.dist[c] >= INF || pp.steps[c] > 2) continue;
                if (pp.dist[c] < fd) { fd = pp.dist[c]; fc = c; }
            }
            int ev = -10 - fd;
            if (fc >= 0 && ev > best) { best = ev; action.type = ACT_MOVE; action.target_id = -1; move_dir = pp.first[fc]; move_cell = -1; }
        }

        /* --- (d) 线索: 视野外, 可信度减半 --- */
        for (int i = 0; i < m->nhint; i++) {
            int hxp = m->hint[i].x, hyp = m->hint[i].y;
            if (iabs(sdelta(hx, hxp)) <= VN / 2 && iabs(sdelta(hy, hyp)) <= VN / 2) continue;
            int bc = -1, bd = INF;
            for (int vy = 0; vy < VN; vy++) for (int vx = 0; vx < VN; vx++) {
                if (vx != 0 && vy != 0 && vx != VN - 1 && vy != VN - 1) continue;
                int c = vy * VN + vx;
                if (pp.dist[c] >= INF) continue;
                int ax = mod60(hx + vx - VN / 2), ay = mod60(hy + vy - VN / 2);
                int d = tdist(ax, ay, hxp, hyp);
                if (d < bd) { bd = d; bc = c; }
            }
            if (bc < 0) continue;
            int ev = 150 - 10 - 20 * tdist(hx, hy, hxp, hyp);
            if (ev > best) { best = ev; action.type = ACT_MOVE; action.target_id = -1; move_dir = pp.first[bc]; move_cell = -1; }
        }
    }

    /* ================= 探索 / 待机 ================= */
    if (action.type == ACT_IDLE && E >= 3) {
        int depleted = (m->profile == 2) && (m->res_ema < 20) && (E < 250);
        if (!depleted) {
            /* 视野边界格中"最久没看"的方向; 与上次探索方向相同则加成防抖动(0 表示尚无方向) */
            int bc = -1; long bs = -1;
            for (int vy = 0; vy < VN; vy++) for (int vx = 0; vx < VN; vx++) {
                if (vx != 0 && vy != 0 && vx != VN - 1 && vy != VN - 1) continue;
                int c = vy * VN + vx;
                if (pp.dist[c] >= INF || pp.first[c] < 0) continue;
                long sc = (long)age[vy][vx] * 1000 + (pp.first[c] + 1 == m->explore_dir ? 500 : 0) - pp.dist[c];
                if (sc > bs) { bs = sc; bc = c; }
            }
            if (bc >= 0) {
                action.type = ACT_MOVE; action.target_id = -1; move_dir = pp.first[bc]; move_cell = -1;
                m->explore_dir = move_dir + 1;
            }
        }
    }

    /* ================= 4 广播 ================= */
    if (action.type == ACT_MOVE) {
        action.direction = (Direction)move_dir;
        if (move_cell >= 0) {
            int vx = move_cell % VN, vy = move_cell / VN;
            int ax = mod60(hx + vx - VN / 2), ay = mod60(hy + vy - VN / 2);
            int steps = pp.steps[move_cell], closest = 1;
            for (int i = 0; i < state->player_count; i++) {
                const VisiblePlayer *p = &state->players[i];
                if (tdist(mod60(hx + p->dx), mod60(hy + p->dy), ax, ay) < steps) closest = 0;
            }
            if (closest) action.broadcast = pack_broadcast(MSG_RESOURCE_TARGET, BROADCAST_ALL, ax, ay);
        }
    }

    int cost = action.type == ACT_MOVE ? 2 : action.type == ACT_ATTACK ? 6 : 1;
    m->expected_min = E - cost;
#ifdef BOT_DEBUG
    fprintf(stderr, "r%d E=%d pos=(%d,%d) act=%d dir=%d tgt=%d ev=%d idle=%d flee=%d here=%d\n",
            round, E, hx, hy, (int)action.type, (int)action.direction, action.target_id, best, -10 - d_here, 0, d_here);
#endif
    return action;
}

void cleanup_memory(void *user_memory) { free(user_memory); }
