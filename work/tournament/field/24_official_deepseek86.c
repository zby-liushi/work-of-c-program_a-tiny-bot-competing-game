/*
 * 程序设计期中作业 —— 资源竞争环境中的自主机器人
 *
 * 评分只看三个量：S（存活并完成结算的回合数）、A（每回合结算后能量之和）、
 * E（期末能量），再与 15 个固定对手依次比较 A、S、E。因此本策略的唯一目标是
 *
 *     尽早把能量顶到 500 上限，并且此后每一回合都留在上限附近。
 *
 * 由这个目标可以推出三条硬结论，整个 bot.c 都是围绕它们写的：
 *
 *   1) A 是"能量的时间积分"。能量从 100 爬到 500 的过程，平均每回合亏掉
 *      200 点左右的积分；一次"多走 8 步去捡 50 点"的远征表面上净赚 33，
 *      实际上把 16 回合的积分亏掉 100 上下，是净亏。所以挑选目标必须用
 *      "单位回合净收益"（rate），不能只用"这一趟的总净收益"。
 *
 *   2) 能量封顶 500 之后，多采的收益就浪费了：站着不动每回合也要交 1 点，
 *      所以满仓后仍然必须"每两回合走一步 + 采一次"，净 +27，才能一直停在 500。
 *      此时要优化的不再是收益，而是"下跌面积"：走一步亏 2，走十步亏 110
 *      （2+4+...+20）。因此满仓后只挑最近的、且价值 >= 2*d + 1 的资源，
 *      否则会永久掉一个档位。
 *
 *   3) 记忆里的资源会过期。丰足环境（每回合新增 12 点）里 16 个机器人一起
 *      消耗 2000 个资源点，单个点的半衰期约 300 回合；耗尽环境（0 新增）里
 *      信息几乎立刻失效。所以记忆中的资源要按环境丰度做时间折价，
 *      越贫瘠折得越狠，避免被早已被吃掉的残影牵着走完整个地图。
 *
 * 环境丰度用"视野内资源点数的滑动平均"在线估计：丰足约 8~11 个/视野、
 * 有限约 3~4 个、耗尽约 1 个，区分度足够，且不需要任何隐藏信息。
 *
 * 有两个动作是被实测证明值得的：
 *   - 贴脸时横移一步脱身：对方的攻击只对"移动后仍相邻"的人生效。被抢走的
 *     是余额的 30%（满仓时 150 点），而躲开只要 2 点。躲得稍早（对手进入
 *     两格内）比只躲贴脸更好，因为那也顺便避开了资源竞争最激烈的区域。
 *   - 低能量时的偷袭：只有"抢来的能量真的装得下"、并且自己能量不高
 *     （挨一下反击不疼）时才动手；满仓时抢来是溢出，纯亏一回合。
 *
 * 约束遵守：不写 main、不往 stdout 输出、没有可变全局/静态状态
 * （只读方向表是 const）、全部状态放在 *user_memory 里（约 430 KiB，
 * 远小于 1 MiB 的上限），cleanup_memory 可以接受 NULL。
 */

#include "bot_api.h"

#include <stdlib.h>
#include <string.h>

#define N MAP_SIZE
#define HV (VIEW_SIZE / 2)
#define CAP 500
#define CELLS (N * N)

/* BFS 深度上限：比视野再远的路费就不划算了，不必铺满整张图 */
#define MAXD 26

/* 标准求助广播：TeamID=1, MessageType=1, Payload=0, Checksum=0x01^0x01^0x00 */
#define SOS_BROADCAST 0x01010000u

/* 估计对手能量用的等级中位数（只使用公开的等级编码） */
#define EST_ENERGY_LOW 25
#define EST_ENERGY_MID 100
#define EST_ENERGY_HIGH 325

/* 偷袭：扣掉 6 点攻击费之后还要净赚这么多才动手，且只在自己能量不高时做 */
#define ATK_MIN_NET 10
#define ATK_ENERGY_MAX 60

/* 脱身：对手进入这个曼哈顿距离内、且自己能量不低于阈值时考虑躲开 */
#define DODGE_RADIUS 2
#define DODGE_MIN_ENERGY 60

typedef struct {
    unsigned char wall[N][N];  /* 0=未知 1=障碍 2=可通行 */
    unsigned char res[N][N];   /* 最近一次看到的资源量，0 表示该格无资源 */
    unsigned short resr[N][N]; /* 上述观测发生的回合 */
    unsigned char visit[N][N]; /* 观测次数 */
    unsigned short gen[N][N];  /* BFS 世代戳，免去每回合清空整张距离场 */
    unsigned char dist[N][N];  /* 仅在 gen == cur 时有效 */
    unsigned char fdir[N][N];  /* 从起点出发的第一步方向 */
    unsigned short q[CELLS];   /* BFS 队列（40000 < 65535） */
    unsigned short cur;        /* 当前 BFS 世代 */
    unsigned int rng;          /* 自己推进的随机状态 */
    int drift;                 /* 上一回合的移动方向，用于抑制来回抖动 */
    int dens100;               /* 视野资源点数滑动平均 * 100 */
    int tgt_x;                 /* 当前锁定的资源点，用于稳定航向 */
    int tgt_y;
    int tgt_ok;
} BotMemory;

/* 只读方向表：0=上 1=右 2=下 3=左 */
static const int STEP_X[4] = {0, 1, 0, -1};
static const int STEP_Y[4] = {-1, 0, 1, 0};

static int wrap_coord(int v) {
    v %= N;
    if (v < 0) {
        v += N;
    }
    return v;
}

static unsigned int next_rand(BotMemory *m) {
    unsigned int x = m->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    m->rng = x;
    return x;
}

static int rnd_below(BotMemory *m, int n) {
    if (n <= 1) {
        return 0;
    }
    return (int)(next_rand(m) % (unsigned int)n);
}

/* 环形网格上的曼哈顿距离 */
static int torus_dist(int ax, int ay, int bx, int by) {
    int dx = ax - bx;
    int dy = ay - by;
    if (dx < 0) {
        dx = -dx;
    }
    if (dy < 0) {
        dy = -dy;
    }
    if (dx > N / 2) {
        dx = N - dx;
    }
    if (dy > N / 2) {
        dy = N - dy;
    }
    return dx + dy;
}

/* 攻击一个等级为 level 的目标，估计掠夺量 = floor(3*B/10)，按 k=1 估 */
static int est_loot(int level) {
    int b;
    switch (level) {
    case 1:
        b = EST_ENERGY_LOW;
        break;
    case 2:
        b = EST_ENERGY_MID;
        break;
    case 3:
        b = EST_ENERGY_HIGH;
        break;
    default:
        b = EST_ENERGY_MID;
        break;
    }
    return (3 * b) / 10;
}

/* 把 15x15 视野并入长期记忆 */
static void observe(BotMemory *m, const WorldState *s) {
    int dy;
    int dx;
    int cnt = 0;
    for (dy = 0; dy < VIEW_SIZE; dy++) {
        int ay = wrap_coord(s->y + dy - HV);
        for (dx = 0; dx < VIEW_SIZE; dx++) {
            int ax = wrap_coord(s->x + dx - HV);
            const Tile *t = &s->tiles[dy][dx];
            m->wall[ay][ax] = (unsigned char)(t->wall ? 1 : 2);
            if (m->visit[ay][ax] < 255) {
                m->visit[ay][ax]++;
            }
            if (t->resource_energy > 0) {
                int v = t->resource_energy;
                if (v > 250) {
                    v = 250;
                }
                m->res[ay][ax] = (unsigned char)v;
                m->resr[ay][ax] = (unsigned short)s->round;
                cnt++;
            } else {
                /* 视野内没有资源就是真的没有，立刻把旧记忆清掉 */
                m->res[ay][ax] = 0;
            }
        }
    }
    /* 丰度估计：收敛后约等于"每视野的资源点数 * 100" */
    m->dens100 = (m->dens100 * 7 + cnt * 100) / 8;
}

/* 开一代新的 BFS 标记，避免每回合 memset 两张 40KB 的表 */
static unsigned short new_gen(BotMemory *m) {
    if (m->cur == 0xFFFFu) {
        memset(m->gen, 0, sizeof(m->gen));
        m->cur = 1;
    } else {
        m->cur++;
    }
    return m->cur;
}

/*
 * 广度优先搜索，环形边界，深度上限 maxd。
 * unknown_ok=1 时把未知格当作可通行，用于"记忆里没有已知通路也要出发"的情况。
 * 起点四邻格一定在视野内（视野半径 7），所以"撞墙空耗 2 点"实际很少发生。
 */
static void bfs(BotMemory *m, int sx, int sy, int unknown_ok, int maxd) {
    int head = 0;
    int tail = 0;
    int start = sy * N + sx;
    unsigned short g = new_gen(m);
    int dir;

    m->gen[sy][sx] = g;
    m->dist[sy][sx] = 0;
    m->fdir[sy][sx] = 0;
    m->q[tail++] = (unsigned short)start;

    while (head < tail) {
        int cur = (int)m->q[head++];
        int cy = cur / N;
        int cx = cur - cy * N;
        int d = (int)m->dist[cy][cx];
        if (d >= maxd) {
            continue;
        }
        for (dir = 0; dir < 4; dir++) {
            int nx = wrap_coord(cx + STEP_X[dir]);
            int ny = wrap_coord(cy + STEP_Y[dir]);
            int w = (int)m->wall[ny][nx];
            if (w == 1) {
                continue;
            }
            if (w == 0 && !unknown_ok) {
                continue;
            }
            if (m->gen[ny][nx] == g) {
                continue;
            }
            m->gen[ny][nx] = g;
            m->dist[ny][nx] = (unsigned char)(d + 1);
            m->fdir[ny][nx] = (cur == start) ? (unsigned char)dir : m->fdir[cy][cx];
            m->q[tail++] = (unsigned short)(ny * N + nx);
        }
    }
}

/*
 * 在当前的 BFS 距离场上给所有"记得的资源点"打分，返回最优的第一步方向。
 *
 * 评分 = 单位回合净收益
 *      = (到达时还装得下的收益 - 2*d - 1) / (d + 1)
 * 用 rate 而不是总额，是因为 A 是能量的时间积分：多花 1 回合就多亏 1 回合。
 *
 * "到达时还装得下的收益" 用 room 裁剪：满仓时 room 很小，各目标 rate 都趋近 0，
 * 次级排序（距离更短优先）自动把它变成"捡最近的那一个"，正好对应结论 2。
 *
 * 另外锁定上一回合选中的目标：只有新目标"严格更好"才改道，同分时保持航向，
 * 避免在几个价值相近的资源之间来回横跳、把同一段路走好几遍。
 */
static int best_resource_dir(BotMemory *m, const WorldState *s, int energy, int *worth_out) {
    int ax;
    int ay;
    int best_dir = -1;
    int best_score = -1000000;
    int best_d = 0;
    int best_x = -1;
    int best_y = -1;
    int tgt_dir = -1;
    int tgt_score = -1000000;
    int scale;

    if (m->dens100 >= 600) {
        scale = 400; /* 丰足：资源很难被别人吃掉，信息贬值慢 */
    } else if (m->dens100 >= 250) {
        scale = 150;
    } else {
        scale = 50; /* 耗尽：信息几乎立刻过期 */
    }

    for (ay = 0; ay < N; ay++) {
        for (ax = 0; ax < N; ax++) {
            int d;
            int age;
            int val;
            int room;
            int eff;
            int num;
            int score;

            if (m->res[ay][ax] == 0 || m->gen[ay][ax] != m->cur) {
                continue;
            }
            d = (int)m->dist[ay][ax];
            if (d <= 0) {
                continue; /* 脚下那格由主流程单独处理 */
            }
            /* 先确认走得过去，再确认走完还活着：2*d 路费 + 1 采集费 */
            if (energy <= 2 * d + 1) {
                continue;
            }

            val = (int)m->res[ay][ax];
            age = (int)s->round - (int)m->resr[ay][ax];
            if (age < 0) {
                age = 0;
            }
            if (age > 1200) {
                continue; /* 太旧的信息直接丢弃 */
            }
            val = val * scale / (scale + age);
            if (val <= 0) {
                continue;
            }

            /* 到达并采集之后，能量最多只能停在上限，溢出的部分拿不到 */
            room = CAP - energy + 2 * d + 1;
            if (room < 0) {
                room = 0;
            }
            eff = (val < room) ? val : room;
            num = eff - 2 * d - 1;
            score = num * 100 / (d + 1);

            if (score > best_score || (score == best_score && d < best_d)) {
                best_score = score;
                best_dir = (int)m->fdir[ay][ax];
                best_d = d;
                best_x = ax;
                best_y = ay;
            }
            if (m->tgt_ok && ax == m->tgt_x && ay == m->tgt_y) {
                tgt_score = score;
                tgt_dir = (int)m->fdir[ay][ax];
            }
        }
    }

    /* 同分时保持原目标，避免来回改道 */
    if (tgt_dir >= 0 && tgt_score > 0 && tgt_score >= best_score) {
        best_dir = tgt_dir;
        best_score = tgt_score;
        best_x = m->tgt_x;
        best_y = m->tgt_y;
    }

    if (worth_out != NULL) {
        *worth_out = best_score;
    }
    if (best_dir >= 0 && best_dir < 4) {
        m->tgt_ok = 1;
        m->tgt_x = best_x;
        m->tgt_y = best_y;
        return best_dir;
    }
    return -1;
}

/*
 * 找不到任何已知资源时的探索：走向最近的"已知可通行格旁边的未知格"，
 * 也就是前沿（frontier）。比随机游走快得多，也不会反复走已看过的地方。
 */
static int explore_dir(BotMemory *m, int sx, int sy) {
    int head = 0;
    int tail = 0;
    int start = sy * N + sx;
    int best_dir = -1;
    int best_d = 1000000;
    int best_tie = -1000000;
    unsigned short g = new_gen(m);
    int dir;

    m->gen[sy][sx] = g;
    m->dist[sy][sx] = 0;
    m->fdir[sy][sx] = 0;
    m->q[tail++] = (unsigned short)start;

    while (head < tail) {
        int cur = (int)m->q[head++];
        int cy = cur / N;
        int cx = cur - cy * N;
        int d = (int)m->dist[cy][cx];
        if (d + 1 > best_d) {
            break; /* BFS 距离非降，后面的前沿不会更近 */
        }
        if (d >= 60) {
            continue;
        }
        for (dir = 0; dir < 4; dir++) {
            int nx = wrap_coord(cx + STEP_X[dir]);
            int ny = wrap_coord(cy + STEP_Y[dir]);
            int w = (int)m->wall[ny][nx];
            if (w == 0) {
                int dd = d + 1;
                int step = (cur == start) ? dir : (int)m->fdir[cy][cx];
                int tie = rnd_below(m, 6);
                if (step == m->drift) {
                    tie += 3; /* 轻微惯性，避免原地左右横跳 */
                }
                if (dd < best_d || (dd == best_d && tie > best_tie)) {
                    best_d = dd;
                    best_tie = tie;
                    best_dir = step;
                }
            } else if (w == 2) {
                if (m->gen[ny][nx] == g) {
                    continue;
                }
                m->gen[ny][nx] = g;
                m->dist[ny][nx] = (unsigned char)(d + 1);
                m->fdir[ny][nx] = (cur == start) ? (unsigned char)dir : m->fdir[cy][cx];
                m->q[tail++] = (unsigned short)(ny * N + nx);
            }
        }
    }

    if (best_dir >= 0) {
        return best_dir;
    }
    /* 全图都看过了：挑一个能走的方向 */
    for (dir = 0; dir < 4; dir++) {
        if (m->wall[wrap_coord(sy + STEP_Y[dir])][wrap_coord(sx + STEP_X[dir])] != 1) {
            return dir;
        }
    }
    return -1;
}

/*
 * 脱身方向：离最近的对手越远越好；顺路踩到资源更好（下一回合可以直接采）；
 * 未知格有撞墙风险，稍微扣一点。
 */
static int dodge_dir(BotMemory *m, const WorldState *s, int sx, int sy) {
    int dir;
    int best = -1;
    int best_score = -1000000;

    for (dir = 0; dir < 4; dir++) {
        int nx = wrap_coord(sx + STEP_X[dir]);
        int ny = wrap_coord(sy + STEP_Y[dir]);
        int sc = 0;
        int mind = 9999;
        int i;

        if (m->wall[ny][nx] == 1) {
            continue;
        }
        if (m->wall[ny][nx] == 0) {
            sc -= 8;
        }
        if (m->res[ny][nx] > 0) {
            sc += 30;
        }
        for (i = 0; i < s->player_count && i < MAX_PLAYERS - 1; i++) {
            const VisiblePlayer *p = &s->players[i];
            int rx;
            int ry;
            int md;
            if (p->id == s->self_id) {
                continue;
            }
            rx = wrap_coord(sx + p->dx);
            ry = wrap_coord(sy + p->dy);
            md = torus_dist(nx, ny, rx, ry);
            if (md < mind) {
                mind = md;
            }
        }
        if (mind > 9000) {
            mind = 0;
        }
        sc += mind * 12;
        if (dir == m->drift) {
            sc += 2;
        }
        sc += rnd_below(m, 5);
        if (sc > best_score) {
            best_score = sc;
            best = dir;
        }
    }
    return best;
}

/* 统一收尾：低能量时附带标准求助广播（对互惠型对手有效，不花自己能量） */
static Action finish(Action a, int low_energy) {
    a.broadcast = low_energy ? SOS_BROADCAST : 0u;
    return a;
}

Action execute_strategy(const WorldState *state, void **user_memory) {
    Action act = idle_action();
    BotMemory *m;
    int sx;
    int sy;
    int energy;
    int low;
    int tile_res;
    int opp_min = 999;
    int best_adj = -1;
    int best_loot = 0;
    int dir = -1;
    int worth = 0;
    int i;

    if (state == NULL || user_memory == NULL) {
        return act;
    }

    if (*user_memory == NULL) {
        BotMemory *fresh = (BotMemory *)calloc(1, sizeof(BotMemory));
        if (fresh == NULL) {
            return act; /* 分配失败就安全待机，绝不崩 */
        }
        fresh->rng = (state->bot_seed != 0u) ? state->bot_seed : 0x9E3779B9u;
        if (fresh->rng == 0u) {
            fresh->rng = 0x9E3779B9u;
        }
        *user_memory = fresh;
    }
    m = (BotMemory *)*user_memory;
    if (m->rng == 0u) {
        m->rng = 0x9E3779B9u;
    }

    sx = wrap_coord(state->x);
    sy = wrap_coord(state->y);
    energy = state->energy;
    low = (energy <= 50);

    observe(m, state);
    tile_res = state->tiles[HV][HV].resource_energy;

    /* 统计视野内的对手：最近距离用于脱身判断，正交相邻且可攻击的取最大掠夺值 */
    for (i = 0; i < state->player_count && i < MAX_PLAYERS - 1; i++) {
        const VisiblePlayer *p = &state->players[i];
        int md;
        int loot;
        if (p->id < 0 || p->id >= MAX_PLAYERS || p->id == state->self_id) {
            continue;
        }
        md = (p->dx < 0 ? -p->dx : p->dx) + (p->dy < 0 ? -p->dy : p->dy);
        if (md < opp_min) {
            opp_min = md;
        }
        if (p->dx == 0 && p->dy == 0) {
            continue; /* 同格不算相邻 */
        }
        if (p->dx != 0 && p->dy != 0) {
            continue; /* 对角也不算相邻 */
        }
        loot = est_loot(p->energy_level);
        if (loot > best_loot) {
            best_loot = loot;
            best_adj = p->id;
        }
    }

    /* 1) 对手进了两格以内：对方的攻击只对"移动后仍相邻"的人生效，提前横移一步
     *    让那 6 点攻击费落空。能量越高越该躲——被抢走的是余额的 30%（顶格 150 点），
     *    而躲开只要 2 点；能量很低时躲不躲都亏不多，优先攒能量。 */
    if (opp_min <= DODGE_RADIUS && energy >= DODGE_MIN_ENERGY) {
        int dd = dodge_dir(m, state, sx, sy);
        if (dd >= 0) {
            act.type = ACT_MOVE;
            act.direction = (Direction)dd;
            m->drift = dd;
            return finish(act, low);
        }
    }

    /* 2) 脚下有资源：花 1 点换 10~50 点，任何情况的边际收益都最高 */
    if (tile_res > 0) {
        act.type = ACT_GATHER;
        return finish(act, low);
    }

    /* 3) 偷袭：只有"抢来的能量真的装得下"、而且自己能量不高（挨反击不疼）
     *    时才划算。满仓时抢来也是溢出，还白亏一回合的采集机会。 */
    if (best_adj >= 0 && energy > 8 && energy <= ATK_ENERGY_MAX) {
        int room = CAP - energy;
        int netg = (best_loot < room + 6) ? best_loot : (room + 6);
        netg -= 6;
        if (netg >= ATK_MIN_NET) {
            act.type = ACT_ATTACK;
            act.target_id = best_adj;
            return finish(act, low);
        }
    }

    /* 4) 沿已知通路走向净收益最高的资源；没有已知通路再允许穿过未知格 */
    bfs(m, sx, sy, 0, MAXD);
    dir = best_resource_dir(m, state, energy, &worth);
    if (dir < 0) {
        bfs(m, sx, sy, 1, MAXD);
        dir = best_resource_dir(m, state, energy, &worth);
    }
    if (dir >= 0) {
        act.type = ACT_MOVE;
        act.direction = (Direction)dir;
        m->drift = dir;
        return finish(act, low);
    }

    /* 5) 视野和记忆里都没有资源：走向最近的未知区域 */
    dir = explore_dir(m, sx, sy);
    if (dir >= 0) {
        act.type = ACT_MOVE;
        act.direction = (Direction)dir;
        m->drift = dir;
    }
    return finish(act, low);
}

void cleanup_memory(void *user_memory) { free(user_memory); }
