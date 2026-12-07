/* bot.c -- 资源竞争环境自主机器人
 *
 * 计分：单局分 = 40*S/10000 + 60*(W+0.5*D)/15；A（累计能量）是第一比较量。
 * 能量上限 500，所以核心是：
 *   1) 尽快把能量推到 500；
 *   2) 之后尽量每回合都站在资源上（采集会把能量补回 500），
 *      即“两次采集之间走的格数”越少越好，平均能量就越接近 500；
 *   3) 能量高时绝不能和对手贴脸——被进攻型对手掠夺 3*E/10 的损失
 *      远超一次采集收益；能量低时反而应该主动贴上去抢对方。
 */
#include "bot_api.h"
#include <stdlib.h>
#include <string.h>

#define NM 200
#define VIEW 15
#define IDX(x, y) ((x) * NM + (y))

#ifndef ATK_MIN
#define ATK_MIN 16
#endif
#ifndef WAIT_ON
#define WAIT_ON 1
#endif
#ifndef DENS_T
#define DENS_T 110
#endif
#ifndef EAGER_E
#define EAGER_E 200
#endif
#ifndef DIST_W
#define DIST_W 2
#endif
#ifndef AVOID_E
#define AVOID_E 300
#endif
#ifndef COMP_DISC
#define COMP_DISC 2 /* 0=不扣, 1=扣 q/4, 2=扣 q/2, 3=直接跳过 */
#endif
#ifndef SAFE_PEN
#define SAFE_PEN 40
#endif

typedef struct {
    unsigned rng;
    int16_t q[NM * NM];
    uint16_t age[NM * NM];
    uint16_t lastSeen[NM * NM];

    int prev_energy;
    int prev_cost;
    int prev_gain;
    int adj_ids[16], adj_n;

    int exdir, exuntil;
    int lastx, lasty;

    int dens;
    int16_t opp_atk[16];
    int16_t opp_friend[16];
} Mem;

static int wrp(int a) { a %= NM; if (a < 0) a += NM; return a; }

static const int DX4[4] = {0, 1, 0, -1};
static const int DY4[4] = {-1, 0, 1, 0};

static unsigned rnd(unsigned *s) {
    *s = (*s) * 1103515245u + 12345u;
    return (*s >> 16) & 0x7fff;
}

static int est_energy(int level) {
    if (level <= 1) return 25;
    if (level == 2) return 95;
    return 300;
}

static int absi(int v) { return v < 0 ? -v : v; }

/* ---------------- 视域 BFS ---------------- */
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

/* 走 dir 之后是否贴近一个“有威胁”的对手（能量等级>=2） */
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

static long ray_stale(const Mem *m, int dir, int x, int y, int round) {
    long sc = 0;
    for (int r = 6; r <= 26; r += 2) {
        int w = 30 - r;
        for (int lat = -3; lat <= 3; lat += 3) {
            int cx, cy;
            if (dir == DIR_UP || dir == DIR_DOWN) {
                cx = x + lat;
                cy = y + (dir == DIR_UP ? -r : r);
            } else {
                cy = y + lat;
                cx = x + (dir == DIR_LEFT ? -r : r);
            }
            int idx = IDX(wrp(cx), wrp(cy));
            int ls = m->lastSeen[idx];
            long st;
            if (ls == 0) st = round > 0 ? (long)round + 200 : 200;
            else { st = (long)round - (long)ls; if (st < 0) st = 0; }
            sc += st * w;
        }
    }
    return sc;
}

static int move_ok(const WorldState *s, int d) { return !s->tiles[DY4[d] + 7][DX4[d] + 7].wall; }

static void remember_action(Mem *m, int E, int cost, int gain, int adj_n, const int *adj_ids) {
    m->prev_energy = E;
    m->prev_cost = cost;
    m->prev_gain = gain;
    m->adj_n = adj_n;
    if (adj_n > 0) memcpy(m->adj_ids, adj_ids, sizeof(int) * (size_t)adj_n);
}

/* ---------------- 主策略 ---------------- */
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
        m->exdir = -1;
    } else {
        m = (Mem *)*user_memory;
    }

    const int E = state->energy;
    const int round = state->round;
    const int x = state->x, y = state->y;

    /* ---- 1. 行为推断：上回合被掠夺 / 被分享 ---- */
    {
        int expect = m->prev_energy - m->prev_cost + m->prev_gain;
        if (expect > 500) expect = 500;
        if (expect < 0) expect = 0;
        if (E < expect - 1) {
            int w = (m->prev_gain > 0) ? 1 : 2;
            for (int i = 0; i < m->adj_n; i++) {
                int id = m->adj_ids[i];
                if (id < 0 || id > 15) continue;
                m->opp_atk[id] = (int16_t)(m->opp_atk[id] + w);
            }
        } else if (E > expect + 1) {
            for (int i = 0; i < m->adj_n; i++) {
                int id = m->adj_ids[i];
                if (id < 0 || id > 15) continue;
                m->opp_friend[id] = (int16_t)(m->opp_friend[id] + 1);
            }
        }
    }

    /* ---- 2. 更新地图记忆 ---- */
    int vres = 0;
    for (int dy = -7; dy <= 7; dy++) {
        for (int dx = -7; dx <= 7; dx++) {
            int idx = IDX(wrp(x + dx), wrp(y + dy));
            const Tile *t = &state->tiles[dy + 7][dx + 7];
            if (!t->wall && t->resource_energy > 0) vres++;
            m->q[idx] = (int16_t)(t->wall ? 0 : t->resource_energy);
            m->age[idx] = (uint16_t)round;
            m->lastSeen[idx] = (uint16_t)round;
        }
    }
    m->dens = m->dens * 15 / 16 + vres;

    /* ---- 3. 邻近对手统计 ---- */
    int adj_n = 0, adj_ids[16];
    int threat = 0;
    for (int i = 0; i < state->player_count; i++) {
        const VisiblePlayer *p = &state->players[i];
        int d = absi(p->dx) + absi(p->dy);
        if (d <= 2) threat = 1;
        if (d == 1 && adj_n < 16) adj_ids[adj_n++] = p->id;
    }

    /* ---- 4. 广播：低能量时发标准求助（TeamID=1,Type=1,Payload=0） ---- */
    if (E <= 60) action.broadcast = (1u << 24) | (1u << 16);

    /* ---- 5. 评价相邻对手：攻击收益 vs 被掠夺风险 ---- */
    int atk_target = -1, atk_gain = 0;
    int threat_dist = 99, threat_dx = 0, threat_dy = 0;
    {
        for (int i = 0; i < state->player_count; i++) {
            const VisiblePlayer *p = &state->players[i];
            int d = absi(p->dx) + absi(p->dy);
            if (p->energy_level >= 2 && d < threat_dist) {
                threat_dist = d; threat_dx = p->dx; threat_dy = p->dy;
            }
            if (d != 1) continue;
            int gain = 3 * est_energy(p->energy_level) / 10;
            int head = 500 - (E - 6);
            if (head < 0) head = 0;
            if (gain > head) gain = head;
            if (m->opp_friend[p->id] > m->opp_atk[p->id]) gain = gain * 3 / 4;
            if (gain > atk_gain) { atk_gain = gain; atk_target = p->id; }
        }
    }

    /* 贴着对手时：被掠夺的期望损失（1/3 概率是进攻型，掠夺 3E/10） */
    int loss_risk = E / 10;

    /* ---- 6. 贴脸时的取舍：抢还是躲 ---- */
    if (threat_dist <= 1 && atk_target >= 0) {
        if (atk_gain >= loss_risk + 8 && atk_gain >= ATK_MIN && E >= 20) {
            action.type = ACT_ATTACK;
            action.target_id = atk_target;
            remember_action(m, E, 6, 0, adj_n, adj_ids);
            m->lastx = x; m->lasty = y;
            return action;
        }
        /* 收益不够就脱身：朝远离威胁的方向走 */
        int bd = -1, bdist = -1;
        for (int dd = 0; dd < 4; dd++) {
            if (!move_ok(state, dd)) continue;
            int nd = absi(threat_dx - DX4[dd]) + absi(threat_dy - DY4[dd]);
            if (nd > bdist) { bdist = nd; bd = dd; }
        }
        if (bd >= 0 && bdist >= 2) {
            action.type = ACT_MOVE;
            action.direction = (Direction)bd;
            m->exdir = -1; m->exuntil = 0;
            remember_action(m, E, 2, 0, adj_n, adj_ids);
            m->lastx = x; m->lasty = y;
            return action;
        }
    } else if (atk_target >= 0 && atk_gain >= ATK_MIN && E >= 20) {
        action.type = ACT_ATTACK;
        action.target_id = atk_target;
        remember_action(m, E, 6, 0, adj_n, adj_ids);
        m->lastx = x; m->lasty = y;
        return action;
    }

    /* ---- 7. 脚下有资源 ---- */
    int Q0 = state->tiles[7][7].resource_energy;
    if (Q0 > 0) {
        int do_gather = 1;
        /* 资源很稀薄时，接近上限就等一等，免得 Q 被 500 截断浪费掉 */
        if (WAIT_ON && E > 501 - Q0 && !threat && E > 200 && m->dens < DENS_T) do_gather = 0;
        action.type = do_gather ? ACT_GATHER : ACT_IDLE;
        remember_action(m, E, 1, do_gather ? Q0 : 0, adj_n, adj_ids);
        m->lastx = x; m->lasty = y;
        return action;
    }

    /* ---- 8. 选点：视域内 BFS ---- */
    signed char dist[VIEW][VIEW];
    short par[VIEW][VIEW];
    local_bfs(state, dist, par);

    int safe_dir = E >= AVOID_E ? 1 : 0;
    int best_i = -1, best_j = -1, best_d = 99;
    long best_num = -1000000, best_den = 1;
    int sbest_i = -1, sbest_j = -1, sbest_d = 99;
    long sbest_num = -1000000, sbest_den = 1;

    for (int j = 0; j < VIEW; j++) {
        for (int i = 0; i < VIEW; i++) {
            if (dist[j][i] <= 0) continue;
            int q = state->tiles[j][i].resource_energy;
            if (q <= 0) continue;
            int d = dist[j][i];
            int e_arr = E - 2 * d;
            if (e_arr < 1) e_arr = 1;
            int head = 500 - (e_arr - 1);
            if (head < 0) head = 0;
            int gain = q < head ? q : head;
            long surplus = (long)gain - (long)d * DIST_W;
            /* 竞争折扣：对手离得更近就别去抢 */
            for (int k = 0; k < state->player_count; k++) {
                const VisiblePlayer *p = &state->players[k];
                int pd = absi(p->dx) + absi(p->dy);
                if (pd < d) {
#if COMP_DISC == 0
                    (void)pd;
#elif COMP_DISC == 1
                    surplus -= (long)(q / 4);
#elif COMP_DISC == 2
                    surplus -= (long)(q / 2);
#else
                    surplus -= (long)q;
#endif
                }
            }
            if (surplus <= 0 && E >= EAGER_E) continue;
            long num = surplus, den = d + 1;
            if (best_i < 0 || (double)num / (double)den > (double)best_num / (double)best_den ||
                ((double)num / (double)den == (double)best_num / (double)best_den && d < best_d)) {
                best_num = num; best_den = den; best_d = d;
                best_i = i; best_j = j;
            }
            if (safe_dir) {
                int dir = first_dir(par, i, j);
                if (dir >= 0 && dir_danger(state, dir) == 0) {
                    if (sbest_i < 0 || (double)num / (double)den > (double)sbest_num / (double)sbest_den ||
                        ((double)num / (double)den == (double)sbest_num / (double)sbest_den && d < sbest_d)) {
                        sbest_num = num; sbest_den = den; sbest_d = d;
                        sbest_i = i; sbest_j = j;
                    }
                }
            }
        }
    }

    int tgt_i = -1, tgt_j = -1;
    if (best_i < 0) {
        tgt_i = sbest_i; tgt_j = sbest_j;
    } else if (safe_dir && sbest_i >= 0) {
        /* 有“不贴脸”且价值损失可接受的选项时优先它 */
        double bv = (double)best_num / (double)best_den;
        double sv = (double)sbest_num / (double)sbest_den;
        if (sv * 100.0 >= bv * (double)SAFE_PEN) { tgt_i = sbest_i; tgt_j = sbest_j; }
        else { tgt_i = best_i; tgt_j = best_j; }
    } else {
        tgt_i = best_i; tgt_j = best_j;
    }

    if (tgt_i >= 0) {
        int dir = first_dir(par, tgt_i, tgt_j);
        if (dir >= 0) {
            action.type = ACT_MOVE;
            action.direction = (Direction)dir;
            m->exdir = -1; m->exuntil = 0;
            remember_action(m, E, 2, 0, adj_n, adj_ids);
            m->lastx = x; m->lasty = y;
            return action;
        }
    }

    /* ---- 9. 记忆中的资源 ---- */
    {
        int best = -1;
        long bestsc = 0;
        for (int dy = -45; dy <= 45; dy++) {
            for (int dx = -45; dx <= 45; dx++) {
                if (dx >= -7 && dx <= 7 && dy >= -7 && dy <= 7) continue;
                int idx = IDX(wrp(x + dx), wrp(y + dy));
                int q = m->q[idx];
                if (q <= 0) continue;
                int ageR = round - (int)m->age[idx];
                if (ageR < 0) ageR = 0;
                if (ageR > 120) continue;
                int d = absi(dx) + absi(dy);
                long sc = (long)q - 2L * d - ageR / 3;
                if (sc > bestsc) { bestsc = sc; best = idx; }
            }
        }
        if (best >= 0) {
            int tx = best / NM, ty = best % NM;
            int ddx = tx - x, ddy = ty - y;
            if (ddx > NM / 2) ddx -= NM;
            if (ddx < -NM / 2) ddx += NM;
            if (ddy > NM / 2) ddy -= NM;
            if (ddy < -NM / 2) ddy += NM;
            int c0, c1;
            if (absi(ddx) >= absi(ddy)) { c0 = ddx >= 0 ? DIR_RIGHT : DIR_LEFT; c1 = ddy >= 0 ? DIR_DOWN : DIR_UP; }
            else { c0 = ddy >= 0 ? DIR_DOWN : DIR_UP; c1 = ddx >= 0 ? DIR_RIGHT : DIR_LEFT; }
            int dirs[2]; dirs[0] = c0; dirs[1] = c1;
            for (int k = 0; k < 2; k++) {
                int d = dirs[k];
                if (move_ok(state, d)) {
                    action.type = ACT_MOVE;
                    action.direction = (Direction)d;
                    m->exdir = -1; m->exuntil = 0;
                    remember_action(m, E, 2, 0, adj_n, adj_ids);
                    m->lastx = x; m->lasty = y;
                    return action;
                }
            }
        }
    }

    /* ---- 10. 探索（带方向承诺 + 尽量避开对手） ---- */
    {
        int need = (m->exdir < 0) || (round >= m->exuntil) || !move_ok(state, m->exdir);
        if (need) {
            int best = -1;
            long bestsc = -1;
            for (int d = 0; d < 4; d++) {
                if (!move_ok(state, d)) continue;
                long sc = ray_stale(m, d, x, y, round);
                sc += (long)(rnd(&m->rng) % 400);
                if (d == m->exdir) sc += 300;
                if (safe_dir) sc -= (long)dir_danger(state, d) * 2000;
                if (sc > bestsc) { bestsc = sc; best = d; }
            }
            if (best < 0) {
                action.type = ACT_IDLE;
                remember_action(m, E, 1, 0, adj_n, adj_ids);
                m->lastx = x; m->lasty = y;
                return action;
            }
            m->exdir = best;
            m->exuntil = round + 8 + (int)(rnd(&m->rng) % 14);
        }
        action.type = ACT_MOVE;
        action.direction = (Direction)m->exdir;
        remember_action(m, E, 2, 0, adj_n, adj_ids);
        m->lastx = x; m->lasty = y;
        return action;
    }
}

void cleanup_memory(void *user_memory) { free(user_memory); }
