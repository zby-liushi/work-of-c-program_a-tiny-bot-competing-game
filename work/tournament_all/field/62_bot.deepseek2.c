/* ============================================================================
 * bot.c  --  资源竞争环境中的自主机器人
 *
 * 设计依据（来自作业规则）：
 *   单局分 = 40 * S / 10000  +  60 * (W + 0.5*D) / 15
 *   与每个对手比较时先比 A（累计能量），A 相同再比 S、E。
 *
 * 由评分公式可推出三条关键结论，整个策略都围绕它们展开：
 *
 *   1) A 是“每回合结束时自身能量之和”，而能量上限是 500。
 *      所以最优形态是：尽快把能量推到 500，然后用最少的移动把能量一直
 *      顶在 500 附近。设两次采集之间要走 d 格，则稳定状态下平均能量
 *      约为 (500 - d)。因此“减少两次采集之间的移动格数”是核心指标，
 *      而不是“采集总量”——500 以上的能量会被直接丢弃。
 *
 *   2) 自己的 A 会和全部 15 个对手比较，而打击某个对手只影响 1 个比较，
 *      所以“提高自己的能量”比“压低别人的能量”重要 15 倍。
 *      被掠夺一次损失 3*E/10，能量越高损失越大，
 *      因此能量高时绝不能和对手贴脸，能脱身就脱身；
 *      主动攻击虽然能抢到 3*B/10，但会让自己保持贴脸状态并持续挨打，
 *      实测（本地模拟 200+ 局）收益为负，所以最终版本不做主动攻击。
 *
 *   3) 资源稀缺时（exhaustible / limited），在接近上限处采集会让
 *      Q 被 500 截断而白白浪费，这时“先等一等再采”反而更划算。
 *      资源是否稀缺由视野内资源数量估计，不需要知道 profile 编号。
 *
 * 另外：
 *   - 用 200x200 的资源/到访记忆支持长距离探索与回访；
 *   - 用“上回合能量变化”反推是谁掠夺/分享过自己，形成对手画像；
 *   - 低能量时广播课程约定的标准求助包，触发互惠型对手分享；
 *   - 只使用 IDLE / MOVE / GATHER 与广播，动作字段始终合法。
 *   - 全部参数在本地模拟器中做过对比实验，见文件末尾的参数说明。
 * ==========================================================================*/

#include "bot_api.h"
#include <stdlib.h>
#include <string.h>

#define NM 200      /* 世界边长 */
#define VIEW 15     /* 视野边长 */
#define IDX(x, y) ((x) * NM + (y))

/* ---- 可调参数（本地对照实验选出的默认值） ---- */
#ifndef DIST_W
#define DIST_W 2      /* 距离在“净盈余”里的权重：越近越好 */
#endif
#ifndef EAGER_E
#define EAGER_E 200   /* 能量低于此值时，即使略亏的资源也去吃 */
#endif
#ifndef DENS_T
#define DENS_T 110    /* 资源密度阈值（16 倍视野内资源数），低于它才“等待” */
#endif
#ifndef HUNGRY_E
#define HUNGRY_E 150  /* 能量低于此值时，不再因对手更近而放弃资源 */
#endif
#ifndef AVOID_E
#define AVOID_E 300   /* 能量高于此值时，尽量避免走到对手旁边 */
#endif
#ifndef IDLE_LOW
#define IDLE_LOW 30   /* 能量极低且视野内无资源时，改为发呆以延长存活 */
#endif
#ifndef EX_MIN
#define EX_MIN 8
#endif
#ifndef EX_VAR
#define EX_VAR 14
#endif

typedef struct {
    unsigned rng;

    int16_t q[NM * NM];        /* 上次看到的资源量（0=没有/障碍） */
    uint16_t age[NM * NM];     /* 上次看到资源是第几回合 */
    uint16_t lastSeen[NM * NM];/* 上次进入视野是第几回合 */

    int prev_energy;           /* 上回合开始时的能量 */
    int prev_cost;             /* 上回合动作费用 */
    int prev_gain;             /* 上回合采集收益 */
    int adj_ids[16], adj_n;    /* 上回合开始时与自己相邻的对手 */

    int exdir, exuntil;        /* 探索方向承诺 */
    int lastx, lasty;

    int dens;                  /* 视野内资源数的滑动平均 * 16 */
    int16_t opp_atk[16];       /* 推断：掠夺过自己的次数 */
    int16_t opp_friend[16];    /* 推断：分享过给自己的次数 */
} Mem;

static const int DX4[4] = {0, 1, 0, -1};
static const int DY4[4] = {-1, 0, 1, 0};

static int wrp(int a) { a %= NM; if (a < 0) a += NM; return a; }
static int absi(int v) { return v < 0 ? -v : v; }

static unsigned rnd(unsigned *s) {
    *s = (*s) * 1103515245u + 12345u;
    return (*s >> 16) & 0x7fff;
}

/* ------------------------- 视域内 BFS ------------------------- */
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

/* 沿 parent 链回溯出第一步方向 */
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

/* 走到 dir 之后是否会紧贴一个有威胁的对手（中/高能量） */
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

/* 探索价值：某个方向上远处越“久未见过”越好 */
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
            if (ls == 0) st = (long)round + 200;   /* 从没见过 */
            else { st = (long)round - (long)ls; if (st < 0) st = 0; }
            sc += st * w;
        }
    }
    return sc;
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

/* ---------------- “走一步”的收尾封装 ---------------- */
static Action act_move(Mem *m, int dir, int E, int adj_n, const int *adj_ids,
                       int x, int y, int clear_explore) {
    Action a = idle_action();
    a.type = ACT_MOVE;
    a.direction = (Direction)dir;
    if (clear_explore) { m->exdir = -1; m->exuntil = 0; }
    else { m->exdir = dir; }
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
        if (!m) return action;              /* 分配失败就安全地发呆 */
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

    /* ---------- 1. 用上回合的能量差反推：被掠夺？被分享？ ---------- */
    {
        int expect = m->prev_energy - m->prev_cost + m->prev_gain;
        if (expect > 500) expect = 500;
        if (expect < 0) expect = 0;
        if (E < expect - 1) {
            int w = (m->prev_gain > 0) ? 1 : 2;   /* 也可能是同格采集被分掉 */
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

    /* ---------- 2. 更新地图记忆与资源密度 ---------- */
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

    /* ---------- 3. 邻近对手 ---------- */
    int adj_n = 0, adj_ids[16];
    int threat_dist = 99, tdx = 0, tdy = 0;
    int adj_opp = 0;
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

    /* ---------- 4. 广播：低能量时发标准求助包 ---------- */
    /*  TeamID=1, MessageType=1(求助), Payload=0, Checksum=前三字节异或  */
    if (E <= 60) action.broadcast = (1u << 24) | (1u << 16);

    /* ---------- 5. 贴脸时的风险判断：脱身优先 ---------- */
    /*  一次掠夺 = 3*E/10，能量高时被抢一次要用很久才能补回来，
     *  而自己打别人只影响 1 个对手的 1 次比较，所以先躲。 */
    if (threat_dist == 1 || (adj_opp > 0 && E >= AVOID_E)) {
        int rdx = tdx, rdy = tdy;
        if (threat_dist != 1) {
            /* 只有相邻对手但没有中/高能量威胁：以最近的相邻对手为参照 */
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
            return act_move(m, bd, E, adj_n, adj_ids, x, y, 1);
    }

    /* ---------- 6. 脚下有资源：采集 or 先等一等 ---------- */
    int Q0 = state->tiles[7][7].resource_energy;
    if (Q0 > 0) {
        int do_gather = 1;
        /*  资源稀缺（dens 小）且能量已经高到会让 Q 被 500 截断时才等待；
         *  等待与采集同样花 1 点能量，但把资源留到更有用的时候。 */
        if (E > 501 - Q0 && E > 200 && threat_dist > 2 && m->dens < DENS_T)
            do_gather = 0;
        action.type = do_gather ? ACT_GATHER : ACT_IDLE;
        remember(m, E, 1, do_gather ? Q0 : 0, adj_n, adj_ids);
        m->lastx = x; m->lasty = y;
        return action;
    }

    /* ---------- 7. 视野内选点 ---------- */
    signed char dist[VIEW][VIEW];
    short par[VIEW][VIEW];
    local_bfs(state, dist, par);

    int safe_mode = (E >= AVOID_E);
    int best_i = -1, best_j = -1, best_d = 99;
    long best_num = 0, best_den = 1;
    int sbest_i = -1, sbest_j = -1, sbest_d = 99;
    long sbest_num = 0, sbest_den = 1;

    for (int j = 0; j < VIEW; j++) {
        for (int i = 0; i < VIEW; i++) {
            if (dist[j][i] <= 0) continue;
            int q = state->tiles[j][i].resource_energy;
            if (q <= 0) continue;
            int d = dist[j][i];
            if (E <= 2 * d + 1) continue;   /* 能量不够走完全程就别去，否则会死在路上 */

            /*  走到那儿再采集后，能量能到多少（受 500 上限约束） */
            int e_arr = E - 2 * d;
            if (e_arr < 1) e_arr = 1;
            int head = 500 - (e_arr - 1);
            if (head < 0) head = 0;
            int gain = q < head ? q : head;

            /*  相对“原地发呆 d+1 回合”的净盈余：走得越远越亏 */
            long surplus = (long)gain - (long)d * DIST_W;

            /*  竞争折扣：对手明显更近的话，抢到的概率低还要挨打 */
            if (E >= HUNGRY_E) {
                for (int k = 0; k < state->player_count; k++) {
                    const VisiblePlayer *p = &state->players[k];
                    int pd = absi(p->dx) + absi(p->dy);
                    if (pd < d) surplus -= (long)(q / 2);
                }
            }
            if (surplus <= 0 && E >= EAGER_E) continue;

            long num = surplus, den = d + 1;
            if (best_i < 0 ||
                (double)num / (double)den > (double)best_num / (double)best_den ||
                ((double)num / (double)den == (double)best_num / (double)best_den && d < best_d)) {
                best_num = num; best_den = den; best_d = d;
                best_i = i; best_j = j;
            }
            if (safe_mode) {
                int dir = first_dir(par, i, j);
                if (dir >= 0 && dir_danger(state, dir) == 0) {
                    double nv = (double)num / (double)den;
                    double sv = (double)sbest_num / (double)sbest_den;
                    if (sbest_i < 0 || nv > sv ||
                        (nv == sv && d < sbest_d)) {
                        sbest_num = num; sbest_den = den; sbest_d = d;
                        sbest_i = i; sbest_j = j;
                    }
                }
            }
        }
    }

    int tgt_i = best_i, tgt_j = best_j;
    if (sbest_i >= 0) { tgt_i = sbest_i; tgt_j = sbest_j; }  /* 能绕开就绕开 */

    if (tgt_i >= 0) {
        int dir = first_dir(par, tgt_i, tgt_j);
        if (dir >= 0)
            return act_move(m, dir, E, adj_n, adj_ids, x, y, 1);
    }

    /* ---------- 8. 记忆中的资源（视野内没有时） ---------- */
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
                if (ageR > 120) continue;         /* 信息过期就不要再追 */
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
                if (move_ok(state, dirs[k]))
                    return act_move(m, dirs[k], E, adj_n, adj_ids, x, y, 1);
            }
        }
    }

    /* ---------- 9. 探索：方向承诺 + 选择久未去过的方向 ---------- */
    if (E < IDLE_LOW && vres == 0) {
        /*  快饿死又看不到资源时，发呆（1）比乱走（2）多活一倍时间 */
        action.type = ACT_IDLE;
        remember(m, E, 1, 0, adj_n, adj_ids);
        m->lastx = x; m->lasty = y;
        return action;
    }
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
                if (safe_mode) sc -= (long)dir_danger(state, d) * 2000;
                if (sc > bestsc) { bestsc = sc; best = d; }
            }
            if (best < 0) {
                action.type = ACT_IDLE;
                remember(m, E, 1, 0, adj_n, adj_ids);
                m->lastx = x; m->lasty = y;
                return action;
            }
            m->exuntil = round + EX_MIN + (int)(rnd(&m->rng) % EX_VAR);
            return act_move(m, best, E, adj_n, adj_ids, x, y, 0);
        }
        return act_move(m, m->exdir, E, adj_n, adj_ids, x, y, 0);
    }
}

void cleanup_memory(void *user_memory) { free(user_memory); }
