/* ============================================================================
 * bot_hybrid.c -- 混合版：全图寻路（借鉴 bot kimi）+ 上限感知采集 + 贴脸规避
 *
 * 相对 kimi 版省掉的代价：
 *   - BFS 改成"只在视野内没有可去资源时才做"，密集环境几乎零成本；
 *   - BFS 限制半径（GDEPTH），不用 parent 数组，目标首步用距离场下降求；
 *   - 全图扫描只在需要时做一次，队列用 uint16（40000 < 65536）。
 *
 * 相对我的原版新增：
 *   - 视野内没资源时，用全图距离场去够"记忆里的远处资源"，而不是只朝
 *     91x91 内的曼哈顿方向硬走（原版会被墙带偏）；
 *   - 探索目标改成"全图最久没去过且够得着的格子"，覆盖率更高。
 * ==========================================================================*/

#include "bot_api.h"
#include <stdlib.h>
#include <string.h>

#define NM MAP_SIZE   /* 世界边长跟随 bot_api.h（旧规则 200，新规则 60） */
#define VIEW VIEW_SIZE
#define CELLS (NM * NM)
#define IDX(x, y) ((x) * NM + (y))

#define GDEPTH 64    /* 全图 BFS 半径上限 */
#define GMAXAGE 250  /* 记忆资源的最长有效期 */

#ifndef DIST_W
#define DIST_W 2
#endif
#ifndef EAGER_E
#define EAGER_E 200
#endif
#ifndef DENS_T
#define DENS_T 110
#endif
#ifndef HUNGRY_E
#define HUNGRY_E 150
#endif
#ifndef AVOID_E
#define AVOID_E 300
#endif
#ifndef IDLE_LOW
#define IDLE_LOW 30
#endif

typedef struct {
    unsigned rng;

    int16_t q[CELLS];          /* 上次看到的资源量 */
    uint16_t age[CELLS];       /* 上次看到资源的回合 */
    uint16_t lastSeen[CELLS];  /* 上次进入视野的回合 */
    uint8_t wall[CELLS];       /* 已知障碍 */

    signed char gdist[CELLS];  /* 距离场：-1 未访问 */
    uint16_t gqueue[CELLS];

    int prev_energy, prev_cost, prev_gain;
    int adj_ids[16], adj_n;

    int lastx, lasty, lastdir;
    int dens;
} Mem;

static const int DX4[4] = {0, 1, 0, -1};
static const int DY4[4] = {-1, 0, 1, 0};

static int wrp(int a) { a %= NM; if (a < 0) a += NM; return a; }
static int absi(int v) { return v < 0 ? -v : v; }

static unsigned rnd(unsigned *s) {
    *s = (*s) * 1103515245u + 12345u;
    return (*s >> 16) & 0x7fff;
}

static unsigned hash32(unsigned v) {
    v ^= v >> 16; v *= 0x7feb352du;
    v ^= v >> 15; v *= 0x846ca68bu;
    return v ^ (v >> 16);
}

/* ---------------------- 视野内 BFS（精确、便宜） ---------------------- */
static void local_bfs(const WorldState *s, signed char dist[VIEW][VIEW], short par[VIEW][VIEW]) {
    int qx[VIEW * VIEW], qy[VIEW * VIEW];
    int head = 0, tail = 0;
    for (int j = 0; j < VIEW; j++)
        for (int i = 0; i < VIEW; i++) { dist[j][i] = -1; par[j][i] = -1; }
    dist[7][7] = 0;
    qx[tail] = 7; qy[tail] = 7; tail++;
    while (head < tail) {
        int cx = qx[head], cy = qy[head];
        head++;
        int nd = (int)dist[cy][cx] + 1;
        for (int d = 0; d < 4; d++) {
            int nx = cx + DX4[d], ny = cy + DY4[d];
            if (nx < 0 || nx >= VIEW || ny < 0 || ny >= VIEW) continue;
            if (dist[ny][nx] >= 0) continue;
            if (s->tiles[ny][nx].wall) continue;
            dist[ny][nx] = (signed char)nd;
            par[ny][nx] = (short)(cy * VIEW + cx);
            qx[tail] = nx; qy[tail] = ny; tail++;
        }
    }
}

static int first_dir(const short par[VIEW][VIEW], int ti, int tj) {
    int cur = tj * VIEW + ti;
    int guard = 0;
    while (par[cur / VIEW][cur % VIEW] != 7 * VIEW + 7) {
        if (++guard > VIEW * VIEW) return -1;
        int p = par[cur / VIEW][cur % VIEW];
        if (p < 0) return -1;
        cur = p;
    }
    int dx = cur % VIEW - 7, dy = cur / VIEW - 7;
    if (dx == 0 && dy == -1) return DIR_UP;
    if (dx == 1 && dy == 0) return DIR_RIGHT;
    if (dx == 0 && dy == 1) return DIR_DOWN;
    if (dx == -1 && dy == 0) return DIR_LEFT;
    return -1;
}

/* ---------------------- 全图距离场（按需） ---------------------- */
static void global_bfs(Mem *m, int sx, int sy) {
    memset(m->gdist, -1, sizeof(m->gdist));
    int head = 0, tail = 0;
    int s = IDX(sx, sy);
    m->gdist[s] = 0;
    m->gqueue[tail++] = (uint16_t)s;
    while (head < tail) {
        int cur = m->gqueue[head++];
        int cx = cur / NM, cy = cur % NM;
        int cd = (int)m->gdist[cur];
        if (cd >= GDEPTH) continue;
        int nd = cd + 1;
        for (int d = 0; d < 4; d++) {
            int nx = wrp(cx + DX4[d]), ny = wrp(cy + DY4[d]);
            int ni = IDX(nx, ny);
            if (m->gdist[ni] >= 0) continue;
            if (m->wall[ni]) continue;
            m->gdist[ni] = (signed char)nd;
            m->gqueue[tail++] = (uint16_t)ni;
        }
    }
}

/* 沿距离场下降，求出朝 target 走出的第一步方向 */
static int step_toward(const Mem *m, int target, int sx, int sy) {
    if (target < 0 || target >= CELLS) return -1;
    if (m->gdist[target] < 1) return -1;
    int cur = target;
    int guard = 0;
    while (m->gdist[cur] > 1) {
        if (++guard > 4 * GDEPTH) return -1;
        int cx = cur / NM, cy = cur % NM;
        int want = (int)m->gdist[cur] - 1;
        int next = -1;
        for (int d = 0; d < 4; d++) {
            int ni = IDX(wrp(cx + DX4[d]), wrp(cy + DY4[d]));
            if (m->gdist[ni] == want) { next = ni; break; }
        }
        if (next < 0) return -1;
        cur = next;
    }
    int cx = cur / NM, cy = cur % NM;
    int dx = cx - sx, dy = cy - sy;
    if (dx > NM / 2) dx -= NM;
    if (dx < -NM / 2) dx += NM;
    if (dy > NM / 2) dy -= NM;
    if (dy < -NM / 2) dy += NM;
    if (dx == 0 && dy == -1) return DIR_UP;
    if (dx == 1 && dy == 0) return DIR_RIGHT;
    if (dx == 0 && dy == 1) return DIR_DOWN;
    if (dx == -1 && dy == 0) return DIR_LEFT;
    return -1;
}

/* ---------------------- 杂项 ---------------------- */
static int dir_danger(const WorldState *s, int d) {
    int nx = DX4[d], ny = DY4[d];
    int cnt = 0;
    for (int i = 0; i < s->player_count; i++) {
        const VisiblePlayer *p = &s->players[i];
        if (p->energy_level < 2) continue;
        if (absi(p->dx - nx) + absi(p->dy - ny) == 1) cnt++;
    }
    return cnt;
}

static int move_ok(const WorldState *s, int d) {
    return !s->tiles[DY4[d] + 7][DX4[d] + 7].wall;
}

static void remember(Mem *m, int E, int cost, int gain, int adj_n, const int *adj_ids) {
    m->prev_energy = E;
    m->prev_cost = cost;
    m->prev_gain = gain;
    m->adj_n = adj_n;
    if (adj_n > 0) memcpy(m->adj_ids, adj_ids, sizeof(int) * (size_t)adj_n);
}

static Action act_move(Mem *m, int dir, int E, int adj_n, const int *adj_ids,
                       int x, int y) {
    Action a = idle_action();
    a.type = ACT_MOVE;
    a.direction = (Direction)dir;
    m->lastdir = dir;
    remember(m, E, 2, 0, adj_n, adj_ids);
    m->lastx = x; m->lasty = y;
    return a;
}

/* ============================== 主策略 ============================== */
Action execute_strategy(const WorldState *state, void **user_memory) {
    Action action = idle_action();
    if (!state || !user_memory) return action;

    Mem *m;
    if (!*user_memory) {
        m = (Mem *)calloc(1, sizeof(Mem));
        if (!m) return action;
        *user_memory = m;
        m->rng = state->bot_seed * 2654435761u + 1u;
        m->prev_energy = state->energy;
        m->prev_cost = 1;
        m->lastx = state->x;
        m->lasty = state->y;
        m->lastdir = -1;
    } else {
        m = (Mem *)*user_memory;
    }

    const int E = state->energy;
    const int round = state->round;
    const int x = state->x, y = state->y;

    /* ---------- 1. 更新记忆 ---------- */
    int vres = 0;
    for (int dy = -7; dy <= 7; dy++) {
        for (int dx = -7; dx <= 7; dx++) {
            int idx = IDX(wrp(x + dx), wrp(y + dy));
            const Tile *t = &state->tiles[dy + 7][dx + 7];
            m->wall[idx] = (uint8_t)(t->wall ? 1 : 0);
            if (!t->wall && t->resource_energy > 0) vres++;
            m->q[idx] = (int16_t)(t->wall ? 0 : t->resource_energy);
            m->age[idx] = (uint16_t)round;
            m->lastSeen[idx] = (uint16_t)round;
        }
    }
    m->dens = m->dens * 15 / 16 + vres;

    /* ---------- 3. 邻近对手 ---------- */
    int adj_n = 0, adj_ids[16];
    int threat_dist = 99, tdx = 0, tdy = 0, adj_opp = 0;
    for (int i = 0; i < state->player_count; i++) {
        const VisiblePlayer *p = &state->players[i];
        int d = absi(p->dx) + absi(p->dy);
        if (d == 1) {
            adj_opp++;
            if (adj_n < 16) adj_ids[adj_n++] = p->id;
        }
        if (p->energy_level >= 2 && d < threat_dist) {
            threat_dist = d; tdx = p->dx; tdy = p->dy;
        }
    }

    /* ---------- 4. 低能量广播标准求助包 ---------- */
    if (E <= 60) action.broadcast = (1u << 24) | (1u << 16);

    /* ---------- 5. 贴脸时先脱身 ---------- */
    if (threat_dist == 1 || (adj_opp > 0 && E >= AVOID_E)) {
        int rdx = tdx, rdy = tdy;
        if (threat_dist != 1) {
            for (int i = 0; i < state->player_count; i++) {
                const VisiblePlayer *p = &state->players[i];
                if (absi(p->dx) + absi(p->dy) == 1) { rdx = p->dx; rdy = p->dy; break; }
            }
        }
        int bd = -1, bdist = -1;
        for (int dd = 0; dd < 4; dd++) {
            if (!move_ok(state, dd)) continue;
            int nd = absi(rdx - DX4[dd]) + absi(rdy - DY4[dd]);
            if (nd > bdist) { bdist = nd; bd = dd; }
        }
        if (bd >= 0 && bdist >= 2)
            return act_move(m, bd, E, adj_n, adj_ids, x, y);
    }

    /* ---------- 6. 脚下有资源：采集 / 先等一等 ---------- */
    int Q0 = state->tiles[7][7].resource_energy;
    if (Q0 > 0) {
        int do_gather = 1;
        if (E > 501 - Q0 && E > 200 && threat_dist > 2 && m->dens < DENS_T)
            do_gather = 0;
        action.type = do_gather ? ACT_GATHER : ACT_IDLE;
        remember(m, E, 1, do_gather ? Q0 : 0, adj_n, adj_ids);
        m->lastx = x; m->lasty = y;
        return action;
    }

    /* ---------- 7. 视野内选点（精确代价最低） ---------- */
    signed char dist[VIEW][VIEW];
    short par[VIEW][VIEW];
    local_bfs(state, dist, par);

    int safe_mode = (E >= AVOID_E);
    int best_i = -1, best_j = -1, best_d = 99;
    double best_v = -1e30;
    int sbest_i = -1, sbest_j = -1, sbest_d = 99;
    double sbest_v = -1e30;

    for (int j = 0; j < VIEW; j++) {
        for (int i = 0; i < VIEW; i++) {
            if (dist[j][i] <= 0) continue;
            int q = state->tiles[j][i].resource_energy;
            if (q <= 0) continue;
            int d = dist[j][i];
            if (E <= 2 * d + 1) continue;

            int e_arr = E - 2 * d;
            if (e_arr < 1) e_arr = 1;
            int head = 500 - (e_arr - 1);
            if (head < 0) head = 0;
            int gain = q < head ? q : head;
            long surplus = (long)gain - (long)d * DIST_W;
            if (E >= HUNGRY_E) {
                for (int k = 0; k < state->player_count; k++) {
                    const VisiblePlayer *p = &state->players[k];
                    if (absi(p->dx) + absi(p->dy) < d) surplus -= (long)(q / 2);
                }
            }
            if (surplus <= 0 && E >= EAGER_E) continue;

            double v = (double)surplus / (double)(d + 1);
            if (best_i < 0 || v > best_v || (v == best_v && d < best_d)) {
                best_v = v; best_d = d; best_i = i; best_j = j;
            }
            if (safe_mode) {
                int dir = first_dir(par, i, j);
                if (dir >= 0 && dir_danger(state, dir) == 0) {
                    if (sbest_i < 0 || v > sbest_v || (v == sbest_v && d < sbest_d)) {
                        sbest_v = v; sbest_d = d; sbest_i = i; sbest_j = j;
                    }
                }
            }
        }
    }

    int tgt_i = best_i, tgt_j = best_j;
    if (sbest_i >= 0) { tgt_i = sbest_i; tgt_j = sbest_j; }

    if (tgt_i >= 0) {
        int dir = first_dir(par, tgt_i, tgt_j);
        if (dir >= 0) return act_move(m, dir, E, adj_n, adj_ids, x, y);
    }

    /* ---------- 8. 视野内没有可去的资源：起一次全图距离场 ---------- */
    global_bfs(m, x, y);

    /* 8a. 记忆里的资源（按距离/新鲜度/竞争折算后取单位时间回报最高的） */
    {
        int best = -1;
        double bestv = 0.0;
        for (int idx = 0; idx < CELLS; idx++) {
            int q = m->q[idx];
            int d;
            if (q <= 0) continue;
            d = m->gdist[idx];
            if (d < 1) continue;
            if (E <= 2 * d + 1) continue;
            int ageR = round - (int)m->age[idx];
            if (ageR < 0) ageR = 0;
            if (ageR > GMAXAGE) continue;
            /* 越久没复核，价值打折 */
            int eff = (int)((long)q * 1000 / (1000 + 4L * ageR));
            if (eff <= 0) continue;
            int e_arr = E - 2 * d;
            if (e_arr < 1) e_arr = 1;
            int head = 500 - (e_arr - 1);
            if (head < 0) head = 0;
            int gain = eff < head ? eff : head;
            long surplus = (long)gain - (long)d * DIST_W;
            if (surplus <= 0) continue;
            double v = (double)surplus / (double)(d + 1);
            if (best < 0 || v > bestv) { bestv = v; best = idx; }
        }
        if (best >= 0) {
            int dir = step_toward(m, best, x, y);
            if (dir >= 0 && (threat_dist != 1 || dir_danger(state, dir) == 0))
                return act_move(m, dir, E, adj_n, adj_ids, x, y);
            if (dir >= 0) return act_move(m, dir, E, adj_n, adj_ids, x, y);
        }
    }

    /* 8b. 探索：挑“够得着、且最久没去过”的格子 */
    {
        int best = -1;
        double bestv = -1e30;
        for (int idx = 0; idx < CELLS; idx++) {
            int d = m->gdist[idx];
            int ls, ageS;
            double v;
            if (d < 6) continue;
            if (m->wall[idx]) continue;
            ls = m->lastSeen[idx];
            ageS = (ls == 0) ? round + 200 : round - ls;
            if (ageS < 0) ageS = 0;
            if (ageS <= 0) continue;
            v = (double)ageS * 2048.0 / (double)(d + 4) - (double)d * 4.0;
            v += (double)(hash32((unsigned)idx ^ (unsigned)m->rng) & 2047u);
            if (m->lastdir >= 0) {
                int rx = idx / NM - x, ry = idx % NM - y;
                if (rx > NM / 2) rx -= NM;
                if (rx < -NM / 2) rx += NM;
                if (ry > NM / 2) ry -= NM;
                if (ry < -NM / 2) ry += NM;
                v += (double)(rx * DX4[m->lastdir] + ry * DY4[m->lastdir]) * 96.0;
            }
            if (v > bestv) { bestv = v; best = idx; }
        }
        if (best >= 0) {
            int dir = step_toward(m, best, x, y);
            if (dir >= 0) {
                if (safe_mode && dir_danger(state, dir) > 0) {
                    int alt = -1, altd = -1;
                    for (int dd = 0; dd < 4; dd++) {
                        if (!move_ok(state, dd) || dir_danger(state, dd) > 0) continue;
                        int nd = m->gdist[IDX(wrp(x + DX4[dd]), wrp(y + DY4[dd]))];
                        if (nd > altd) { altd = nd; alt = dd; }
                    }
                    if (alt >= 0) dir = alt;
                }
                return act_move(m, dir, E, adj_n, adj_ids, x, y);
            }
        }
    }

    /* ---------- 9. 兜底：极低能量就发呆，否则随便走一步能走的 ---------- */
    if (E < IDLE_LOW) {
        action.type = ACT_IDLE;
        remember(m, E, 1, 0, adj_n, adj_ids);
        m->lastx = x; m->lasty = y;
        return action;
    }
    {
        int order[4] = {0, 1, 2, 3};
        for (int i = 3; i > 0; i--) {
            int j = (int)(rnd(&m->rng) % (unsigned)(i + 1));
            int t = order[i]; order[i] = order[j]; order[j] = t;
        }
        for (int k = 0; k < 4; k++) {
            if (move_ok(state, order[k]))
                return act_move(m, order[k], E, adj_n, adj_ids, x, y);
        }
        action.type = ACT_IDLE;
        remember(m, E, 1, 0, adj_n, adj_ids);
        m->lastx = x; m->lasty = y;
        return action;
    }
}

void cleanup_memory(void *user_memory) { free(user_memory); }
