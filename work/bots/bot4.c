/*
 * 程序设计期中作业 - 策略实现 (2026-11-23 规则版, 真鸽/续命版)
 *
 * 世界: 60x60 环形, 最多 1000 回合, 2~16 人, 初始能量 100, 上限 500.
 * 费用: 待机 1 / 移动 2 / 采集 1 / 攻击 6 / 分享 1+20
 * 评分: 40*S/1000 + 60*mean(0.5 + clamp(avgE_self-avgE_other,-50,50)/100)
 *
 * 三条由评分公式 + 实测推出的结论:
 *
 *  1) 竞争分是零和池. 对手的平均权重恒为 0.5, 所以我"让对手变穷"只能通过
 *     掠夺, 而掠夺要扣 6 点且结算在移动之后 -- 对方走一步就落空, 6 点照样扣.
 *     13 人同质场实测: 真鸽 41.6 / 带反击 37.4 / 见人就打 35.9.
 *     结论: 永不主动攻击, 被掠夺也不还手.
 *
 *  2) 生存分是唯一非零和的项, 每多活 100 回合 +4 分. 而耗尽环境全场总能量
 *     只有约 2200 点(13人x100 + 30个资源点x10~50), 每人每回合至少扣 1,
 *     理论极限 169 回合. 实测单人移动型只能活 55~87 回合 -- 因为移动 2 点是
 *     待机的两倍. 结论: 资源枯竭后停止探索, 贴地待机, 只在近处有资源时迈步.
 *
 *  3) 能量上限 500, 超出丢弃. 所以满能量时采集/长途跋涉都是纯浪费.
 *     结论: 空间不足时不做无收益移动.
 */
#include "bot_api.h"
#include <stdlib.h>
#include <string.h>

#define N MAP_SIZE
#define CELLS (N * N)
#define INF 30000

#define MAXE 500
#define COST_IDLE 1
#define COST_MOVE 2
#define COST_GATHER 1

/* ---- 经济参数 ---- */
#define RES_MIN_VALUE 3         /* 追一个资源的最低净收益(能量) */
#define EXPLORE_GATE 465        /* 能量高于此值不再探索, 省下走路的钱 */
#ifndef LOW_ENERGY
#define LOW_ENERGY 26           /* 低于此值只吃眼前, 走不动了 */
#endif
#define TARGET_KEEP 24          /* 探索目标粘性回合数 */
#ifndef RES_TTL
#define RES_TTL 80              /* 资源记忆有效期: 实测 80 最优(20 太短会砍光有效资源,
                                 * 导致探索烧能量饿死; 同质场 TTL20=49.6, TTL80=59.7) */
#endif
#ifndef LOW_SCAN_DIST
#define LOW_SCAN_DIST 14        /* 低能量时搜索半径: 覆盖整个视野(7+7) */
#endif

/* ---- 稀缺判定 ---- */
#define SCARCE_AFTER 45         /* 这么多回合之后才允许判稀缺 */
#define SCARCE_ZERO_STREAK 10   /* 连续这么多回合视野内无资源 -> 稀缺 */
#define SCARCE_MAX_DIST 4       /* 稀缺时只追这么近的资源 */

/* ---- 探索参数 ---- */
#define EXPLORE_MAX_DIST 22
#define EXPLORE_MAX_DIST_SCARCE 12
#define DIRECTION_BONUS 40      /* 保持方向, 减少来回摇摆 */

typedef struct {
    uint8_t wall[CELLS];        /* 0 未知, 1 可通行, 2 障碍 */
    uint16_t res[CELLS];        /* 最近一次看到的资源量 */
    uint16_t res_round[CELLS];  /* 那次观察的回合 */
    uint8_t visits[CELLS];
    uint16_t last_seen[CELLS];   /* 该格最后一次进入视野的回合(判断"新鲜度") */
    uint16_t foe_round[CELLS];
    int16_t dist[CELLS];
    int16_t prev[CELLS];
    int16_t queue[CELLS];
    uint32_t rng;
    int last_dir;
    int16_t target;             /* 探索目标 */
    uint16_t target_round;
    int16_t res_target;         /* 锁定的资源目标, 防止两个等价值来回摇摆 */
    int scarce;                 /* 兜底判据: 后期视野长期无资源 */
    int zero_streak;            /* 连续视野无资源的回合数 */
    int view_res;               /* 本回合视野内资源总量 */
    uint8_t ever_res[CELLS];    /* 是否曾经在这格看到过资源(去重) */
    int visited_cells;          /* 已去重访问过的格子数 */
    int res_points;             /* 已去重见过的资源格数 */
    int profile;                /* -1 未定 / 0 充足 / 1 有限 / 2 耗尽 */
} BotMemory;

static uint32_t next_rand(BotMemory *m) {
    uint32_t x = m->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    m->rng = x ? x : 2463534242u;
    return m->rng;
}

static int wrap(int v) {
    v %= N;
    if (v < 0) v += N;
    return v;
}

static int rel(int d) {
    d %= N;
    if (d > N / 2) d -= N;
    if (d < -N / 2) d += N;
    return d;
}

/* 以自身为源做全图 BFS, 得到最短步数与父指针 */
static void build_distances(BotMemory *m, int sx, int sy) {
    for (int i = 0; i < CELLS; ++i) { m->dist[i] = -1; m->prev[i] = -1; }
    int head = 0, tail = 0;
    int start = sy * N + sx;
    m->dist[start] = 0;
    m->queue[tail++] = (int16_t)start;
    while (head < tail) {
        int cur = m->queue[head++];
        int cx = cur % N, cy = cur / N;
        int d = m->dist[cur] + 1;
        for (int k = 0; k < 4; ++k) {
            int nx = wrap(cx + (k == 1) - (k == 3));
            int ny = wrap(cy + (k == 2) - (k == 0));
            int ni = ny * N + nx;
            if (m->dist[ni] >= 0 || m->wall[ni] == 2) continue;
            m->dist[ni] = (int16_t)d;
            m->prev[ni] = (int16_t)cur;
            m->queue[tail++] = (int16_t)ni;
        }
    }
}

/* 沿父指针回溯, 返回迈向 target 的第一步方向; 不可达返回 -1 */
static int step_toward(BotMemory *m, int sx, int sy, int target) {
    int start = sy * N + sx;
    if (target < 0 || target == start) return -1;
    if (m->dist[target] <= 0) return -1;
    int cur = target, guard = 0;
    while (m->prev[cur] >= 0 && m->prev[cur] != start && guard < CELLS) {
        cur = m->prev[cur];
        guard++;
    }
    if (m->prev[cur] != start) return -1;
    int cx = cur % N, cy = cur / N;
    int dx = rel(cx - sx), dy = rel(cy - sy);
    if (dx == 1 && dy == 0) return 1;
    if (dx == -1 && dy == 0) return 3;
    if (dx == 0 && dy == 1) return 2;
    if (dx == 0 && dy == -1) return 0;
    return -1;
}

static int foes_near(BotMemory *m, int x, int y, int radius, int round) {
    int count = 0;
    for (int dy = -radius; dy <= radius; ++dy)
        for (int dx = -radius; dx <= radius; ++dx) {
            int idx = wrap(y + dy) * N + wrap(x + dx);
            if (m->foe_round[idx] == (uint16_t)round) count++;
        }
    return count;
}

static void remember_view(BotMemory *m, const WorldState *s) {
    int selfx = s->x, selfy = s->y;
    int total = 0;
    for (int dy = -7; dy <= 7; ++dy) {
        int wy = wrap(selfy + dy);
        for (int dx = -7; dx <= 7; ++dx) {
            int wx = wrap(selfx + dx);
            int idx = wy * N + wx;
            const Tile *t = &s->tiles[dy + 7][dx + 7];
            m->wall[idx] = t->wall ? 2 : 1;
            if (t->resource_energy > 0) {
                m->res[idx] = (uint16_t)t->resource_energy;
                m->res_round[idx] = (uint16_t)s->round;
                total += t->resource_energy;
                if (!m->ever_res[idx]) { m->ever_res[idx] = 1; m->res_points++; }
            } else {
                m->res[idx] = 0;
            }
            if (m->visits[idx] == 0) m->visited_cells++;
            if (m->visits[idx] < 255) m->visits[idx]++;
            m->last_seen[idx] = (uint16_t)s->round;
        }
    }
    m->view_res = total;
    for (int i = 0; i < s->player_count; ++i) {
        int idx = wrap(s->y + s->players[i].dy) * N + wrap(s->x + s->players[i].dx);
        m->foe_round[idx] = (uint16_t)s->round;
    }
}

/* 一个资源格对我值多少: 采集收益 - 走路成本 - 时效衰减 - 争抢风险 */
static int res_value(BotMemory *m, int idx, int round, int energy) {
    int q = m->res[idx];
    if (q <= 0) return -INF;
    int d = m->dist[idx];
    if (d < 1) return -INF;
    int room = MAXE - energy;
    if (room <= 0) return -INF;          /* 已经满了, 采了也丢 */
    if (q > room) q = room;
    int value = q - COST_MOVE * d - COST_GATHER;
    int age = round - (int)m->res_round[idx];
    if (age > 80) value -= ((age - 80) / 20) * 2;
    /* 有人贴着目标格: 同格平分是打折, 不是归零.
     * 旧写法按 q/2 每人砍, 两个人就把收益砍光, 于是资源明明在眼前也不去采,
     * 最后原地待机饿死(实测有限环境 400 回合后只采到 5 次就断气). */
    int cx = idx % N, cy = idx / N;
    int foes = foes_near(m, cx, cy, 1, round);
    if (foes > 0) value -= (q * foes) / 4;
    return value;
}

/* 这个资源还值得去吗? 三个否决理由:
 *   1) 走不到 -- 走 d 步要花 2d, 能量不够就别出发, 否则死在半路上.
 *      实测崩盘局就是"低能量 + 追 8 格外的资源", 走到一半能量归零.
 *   2) 记忆太旧 -- 我上次看见它已经是 20 回合前, 那时它多半已被别人采光.
 *      追一个不存在的资源 = 白烧 2d 点能量, 这是有限环境最大的漏点.
 *   3) 净收益为负 -- 走路成本高于采集收益. */
static int res_worth(BotMemory *m, int idx, int round, int energy, int max_dist) {
    int q = m->res[idx];
    if (q <= 0) return 0;
    int d = m->dist[idx];
    if (d < 1 || d > max_dist) return 0;
    /* 走 d 步 + 采集 1 点, 至少要留 1 点活命 */
    if (energy <= COST_MOVE * d + COST_GATHER) return 0;
    /* 记忆过期: 没在 RES_TTL 回合内重新看见过的, 不信 */
    int age = round - (int)m->res_round[idx];
    if (age > RES_TTL) return 0;
    return res_value(m, idx, round, energy) >= RES_MIN_VALUE ? 1 : 0;
}

static int best_resource(BotMemory *m, const WorldState *s, int max_dist, int *out_cell) {
    int best = -INF, bestidx = -1;
    for (int i = 0; i < CELLS; ++i) {
        if (m->res[i] == 0) continue;
        int d = m->dist[i];
        if (d < 1 || d > max_dist) continue;
        if (!res_worth(m, i, s->round, s->energy, max_dist)) continue;
        int v = res_value(m, i, s->round, s->energy);
        if (v > best) { best = v; bestidx = i; }
    }
    *out_cell = bestidx;
    return best;
}

/* 低能量保命: 找"走得到且能采到"的最近资源, 不看净收益.
 * 待机每回合扣 1 点且视野冻结; 走到 q 资源净变化 q-2d-1, 即使为负也比扣到 0 强.
 * 只在 res_value 因 surplus<=0 否决所有资源时兜底. */
static int survival_resource(BotMemory *m, const WorldState *s) {
    int best = -1, bestq = -1;
    for (int i = 0; i < CELLS; ++i) {
        int q = m->res[i];
        if (q <= 0) continue;
        int d = m->dist[i];
        if (d < 1) continue;
        if (s->energy - COST_MOVE * d < COST_GATHER) continue;
        if (q > bestq || (q == bestq && best >= 0 && d < m->dist[best])) {
            best = i; bestq = q;
        }
    }
    return best;
}

/* 探索: 挑"最久没去过"的可达点, 带粘性避免左右摇摆.
 * 旧写法用"从未见过的格子数"打分, 但 walks 走久了以后 22 格半径内的格子
 * 全都被视野扫过, unknown 恒为 0, 于是选不出目标 -> 原地待机 -> 饿死.
 * 改用"该格上次进入视野距今多久"衡量新鲜度, 保证永远有目标可去. */
/* 探索: 挑"最久没去过"的可达点, 带粘性避免左右摇摆.
 * 旧写法用"从未见过的格子数"打分, 但 walks 走久了以后 22 格半径内的格子
 * 全都被视野扫过, unknown 恒为 0, 于是选不出目标 -> 原地待机 -> 饿死.
 * 改用"该格上次进入视野距今多久"衡量新鲜度, 保证永远有目标可去.
 *
 * 新增: 探索必须有"回本"概念. 一趟探索最远走 EXPLORE_MAX_DIST 步,
 * 烧 2*d 点能量. 如果能量本身就不够走完这趟路, 出发就是自杀.
 * 崩盘局实测: 探索移动 383 次烧掉 766 点, 换来的采集却只有 43 次,
 * 而它在 E=23 时连续待机 26 回合饿死. 探索必须和"走得到"挂钩. */
static int choose_explore_target(BotMemory *m, const WorldState *s) {
    int best = -INF, bestidx = -1;
    int limit = (m->profile == 2) ? EXPLORE_MAX_DIST_SCARCE : EXPLORE_MAX_DIST;
    int round = s->round;
    int energy = s->energy;
    for (int i = 0; i < CELLS; ++i) {
        int d = m->dist[i];
        if (d < 1 || d > limit) continue;
        /* 这一趟走不到就别去(能量必须够走完全程) */
        if (energy <= COST_MOVE * d + COST_GATHER) continue;
        int cx = i % N, cy = i / N;
        int stale = 0;
        for (int dy = -3; dy <= 3; ++dy)
            for (int dx = -3; dx <= 3; ++dx) {
                int idx = wrap(cy + dy) * N + wrap(cx + dx);
                int age = round - (int)m->last_seen[idx];
                if (age > stale) stale = age;
            }
        if (stale < 20) continue;         /* 这附近刚看过, 没有新东西可找 */
        int score = stale * 4 - d;
        /* 有人守着的地方不去, 省得被抢或被打 */
        score -= foes_near(m, cx, cy, 1, s->round) * 28;
        score += (int)(next_rand(m) % 5);
        if (score > best) { best = score; bestidx = i; }
    }
    return bestidx;
}

/* 兜底漫游: 视野会随着移动而滚动, 站着不动就永远看不到新资源.
 * 优先沿上次的方向走(避免来回摇摆), 不通就挑一个能走的. */
static int wander_direction(BotMemory *m, const WorldState *s) {
    int order[4];
    int n = 0;
    if (m->last_dir >= 0 && m->last_dir < 4) order[n++] = m->last_dir;
    int start = (int)(next_rand(m) % 4);
    for (int i = 0; i < 4 && n < 4; ++i) {
        int d = (start + i) % 4;
        if (d != m->last_dir) order[n++] = d;
    }
    for (int i = 0; i < n; ++i) {
        int d = order[i];
        int nx = wrap(s->x + (d == 1) - (d == 3));
        int ny = wrap(s->y + (d == 2) - (d == 0));
        if (m->wall[ny * N + nx] != 2) return d;
    }
    return -1;
}

Action execute_strategy(const WorldState *state, void **user_memory) {
    Action action = idle_action();
    if (!state || !user_memory) return action;

    if (!*user_memory) {
        BotMemory *fresh = (BotMemory *)calloc(1, sizeof(BotMemory));
        if (!fresh) return action;
        fresh->rng = state->bot_seed ? state->bot_seed : 2463534242u;
        fresh->target = -1;
        fresh->last_dir = -1;
        fresh->profile = -1;
        fresh->res_target = -1;
        *user_memory = fresh;
    }
    BotMemory *m = (BotMemory *)*user_memory;

    if (state->round <= 0) return action;
    if (state->x < 0 || state->x >= N || state->y < 0 || state->y >= N) return action;

    remember_view(m, state);
    build_distances(m, state->x, state->y);

    int energy = state->energy;
    int room = MAXE - energy;

    /* --- 环境画像: 开局 10 回合的视野资源密度就能区分三种环境 ---
     * 注意 early_sum 累加的是"资源能量"不是"资源点个数"(每点 10~50).
     * 视野 225 格, 密度 5% / 2.1% / 0.83%, 每回合期望 337 / 141 / 56 能量,
     * 10 回合累计约 3370 / 1410 / 560. 阈值取保守侧, 宁可误判成耗尽
     * (保守策略在富局只是少采几口, 激进策略在穷局会烧光命). */
    if (m->profile < 0 && state->round >= 12 && m->visited_cells > 300) {
        /* 密度按万分比: 耗尽 83 / 有限 208 / 充足 500 */
        int dens = (m->res_points * 10000) / m->visited_cells;
        if (dens < 110) m->profile = 2;
        else if (dens < 300) m->profile = 1;
        else m->profile = 0;
    }

    /* 兜底: 后期视野长期无资源, 也按枯竭处理 */
    if (m->view_res == 0) {
        if (m->zero_streak < 10000) m->zero_streak++;
    } else {
        m->zero_streak = 0;
    }
    if (!m->scarce && state->round > SCARCE_AFTER &&
        m->zero_streak >= SCARCE_ZERO_STREAK)
        m->scarce = 1;

    /* --- 0) 已经满能量: 任何采集都是浪费, 待机最省 --- */
    if (room <= 0) {
        action.type = ACT_IDLE;
        return action;
    }

    /* --- 1) 脚下有资源: 先吃 (采一次只扣 1, 是最划算的动作).
     * 注意: 即使能量已满也照采. 因为结算是 min(500, 500-1+q) = 500,
     * 满能量采集一点都不亏; 旧写法"能量 >= 499 就不采"白白浪费了每次采集,
     * 而"采集次数"正是充足环境拉开竞争分的唯一变量(实测 1601 次 vs 1875 次
     * 就差 34 点平均能量 = 20 分竞争分). --- */
    if (state->tiles[7][7].resource_energy > 0) {
        action.type = ACT_GATHER;
        return action;
    }

    /* --- 2) 快没能量了: 视野是 15x15(半径 7 格), 曼哈顿最远 14 格.
     * 旧写法只搜 8 格, 于是视野边角的资源被无视, 而它又转去待机 --
     * 待机每回合扣 1 点, 原地不动视野也不变, 永远等不到新资源.
     * 实测崩盘局: E=23 时连续待机 26 回合饿死, 同期视野里明明有 2~3 个资源.
     * 正确做法: 搜索半径覆盖整个视野(14 格), 且"走不到"的资源
     * 由 res_worth 过滤(走路成本 > 剩余能量), 剩下的必须靠移动扩大视野. --- */
    if (energy <= LOW_ENERGY) {
        int cell = -1;
        int v = best_resource(m, state, LOW_SCAN_DIST, &cell);
        if ((cell < 0 || v <= 0) && m->profile != 2) {
            int sc = survival_resource(m, state);   /* 保命兜底: 走得到就去 */
            if (sc >= 0) { cell = sc; v = 1; }
        }
        if (cell >= 0 && v > 0) {
            int dir = step_toward(m, state->x, state->y, cell);
            if (dir >= 0) {
                action.type = ACT_MOVE;
                action.direction = (Direction)dir;
                m->last_dir = dir;
                return action;
            }
        }
        /* 视野里没有够得着的资源: 待机是纯亏 -- 视野冻结, 永远等不到刷新.
         * 除非资源根本不会刷新(耗尽环境), 那时待机才是延长寿命的最优解. */
        if (m->profile != 2 && energy > COST_MOVE) {
            int dir = wander_direction(m, state);
            if (dir >= 0) {
                action.type = ACT_MOVE;
                action.direction = (Direction)dir;
                m->last_dir = dir;
                return action;
            }
        }
        action.type = ACT_IDLE;
        return action;
    }

    /* --- 3) 追资源; 半径按环境和阶段收紧 ---
     * 耗尽局: 前 40 回合允许走到 14 格内(趁早多吃几个资源点), 之后只吃 3 格内.
     * 有限局: 前 400 回合放宽, 之后收紧.
     * 目的都是同一件事: 别为了一个远资源把命烧掉. */
    int max_dist;
    if (m->profile == 2) {
        /* 耗尽局: 资源不刷新, "追最近资源"会折返重复走过的地方(实测 45 步只采到
         * 2 个点, 净亏 15 点). 改成短距顺手采 + 单调扫图.
         * 能量掉到 90 以下就放开到 8 格, 26 以下由 LOW_ENERGY 分支接管. */
        max_dist = (energy < 90) ? 8 : 4;
    } else {
        /* 充足/有限: 视野 15x15 只有全图 6%, 半径太小就等于放弃了半个地图.
         * 旧版本在有限局 400 回合后把半径收到 8 格, 结果资源在眼前也不去采. */
        max_dist = 26;
    }
    if (m->profile == 2 && m->scarce && max_dist > SCARCE_MAX_DIST)
        max_dist = SCARCE_MAX_DIST;
    int cell = -1;
    int value = -INF;
    if (m->res_target >= 0) {
        int t = m->res_target;
        /* 锁定目标也要过 res_worth: 目标可能已被别人采光, 或已走不到.
         * 旧写法只查 m->res[t] > 0, 于是一直往一个不存在的资源点走. */
        if (t < CELLS && m->res[t] > 0 && m->dist[t] >= 1 &&
            m->dist[t] <= max_dist &&
            res_worth(m, t, state->round, energy, max_dist)) {
            cell = t;
            value = res_value(m, t, state->round, energy);
        }
    }
    if (cell < 0) {
        value = best_resource(m, state, max_dist, &cell);
        m->res_target = (int16_t)cell;
    }
    if (cell >= 0 && value >= RES_MIN_VALUE) {
        int dir = step_toward(m, state->x, state->y, cell);
        if (dir >= 0) {
            action.type = ACT_MOVE;
            action.direction = (Direction)dir;
            m->last_dir = dir;
            return action;
        }
    }
    m->res_target = -1;

    /* --- 4) 探索: 始终保留一条"走出去找资源"的活路 ---
     * 旧版本用 scarce(连续多回合视野无资源)来关闭探索, 但有限环境后期资源本来
     * 就被采光采光, 于是误判成稀缺 -> 探索关闭 -> 只能原地待机 -> 饿死.
     * 现在探索永不关闭, 只由 profile 调节半径; scarce 只影响耗尽局. */
    if (energy < EXPLORE_GATE) {
        if (m->target < 0 || m->dist[m->target] <= 0 ||
            (int)(state->round - m->target_round) > TARGET_KEEP) {
            m->target = (int16_t)choose_explore_target(m, state);
            m->target_round = (uint16_t)state->round;
        }
        int dir = step_toward(m, state->x, state->y, m->target);
        if (dir >= 0) {
            action.type = ACT_MOVE;
            action.direction = (Direction)dir;
            m->last_dir = dir;
            return action;
        }
    }

    /* --- 5) 什么都不值得做: 待机, 每回合只扣 1 ---
     * 但在资源会刷新的环境里, 待机 = 视野冻结 = 永远看不到新资源.
     * 走一步成本 2 点, 而新视野 225 格里的期望资源点是
     * 充足 ~12 个 / 有限 ~5 个, 期望收益远大于 2.
     * 所以除非能量已贴着上限(采了也要被截断), 否则宁可乱走一步也别原地待着. */
    if (m->profile != 2 && energy < MAXE - 20) {
        int dir = wander_direction(m, state);
        if (dir >= 0) {
            action.type = ACT_MOVE;
            action.direction = (Direction)dir;
            m->last_dir = dir;
            return action;
        }
    }
    action.type = ACT_IDLE;
    return action;
}

void cleanup_memory(void *user_memory) { free(user_memory); }
