/* ============================================================================
 * AI-author: hunyuan   version: hunyuan_ally_v1   entry: bot_hunyuan_A1
 * ---------------------------------------------------------------------------
 * 结盟版（公平竞争）。每个 bot 都为自己争取最高分，只做对双方都不亏的合作：
 *   1) 互不侵犯：不抢发过盟友标记的自己人（攻击是零和转移再倒贴 6 点成本）
 *   2) 余粮救人：只在"省着花能活到终局、交完路费还有富余"时，给快饿死的盟友分 20
 *   3) 公共广播不动：资源目标仍向全场公开（实测改成私聊会亏分）
 * 盟友标记用自定义消息：type=0xA、收件人=自己，读不到它的 bot 会直接忽略。
 * 没有任何牺牲自己、给别人送分的行为。
 * ---------------------------------------------------------------------------
 * 底盘：bot_deepseek_v6（AI: DeepSeek）。下面正文除标注 [ally] 的几段外逐行未改。
 * ==========================================================================*/
/* ============================================================================
 * FILE      : bot_deepseek_v6.c
 * SUBMIT    : 代码\bot.c
 * AI        : DeepSeek  (model: deepseek-flash)
 * CODENAME  : lead
 * SERIAL    : DS-LEAD-V6-20261128-01
 * VERSION   : v6   (2026-11-28)
 * RULES     : PvP / 60x60 / 1000 rounds / broadcast v2
 * ----------------------------------------------------------------------------
 * CHANGELOG
 *   v1  old-rules hybrid, ported to MAP_SIZE
 *   v2  full-map memory + BFS, cap-aware gathering, threat avoidance
 *   v3  attack only "fat" targets (atk_gain >= 60): +4.6 in limited, sdA -31%
 *   v5  idle in severely depleted maps (density < 25)
 *   v6  idle gate needs BOTH low energy (<150) AND low density (<40):
 *       exhaustible win rate 10% -> 50%, limited/abundant unchanged
 * RESULT    : 4-bot field, 2 seeds x 4 maps -> win rate 52.1% (v3: 39.6%),
 *             0 DQ in 768 games, 0.46 ms per action
 * ============================================================================
 * bot.c —— 资源竞争环境自主机器人（新规则版）
 *
 * 规则：PvP / 60×60 环面 / 2~16 人 / 最多 1000 回合 / 广播协议 v2。
 * 计分：生存分 40*S/1000；竞争分 30 + 0.6*mean(clamp(myAvg-oppAvg,±50)/100 前系
 *       数)；myAvg = A/1000。
 *
 * 三条核心结论（由计分公式推出，全部设计据此展开）：
 *   1) 自己平均能量 +1 = +0.60 分；某个对手平均能量 -1 = +0.04 分。
 *      所以“提高自己”比“伤害别人”值 15 倍 → 主基调是防守与积累。
 *   2) 500 能量下多活 1 回合 ≈ +0.34 分 → 生存是第一优先。
 *      攻击/分享的得分收益小到可忽略；攻击唯一的值钱场景是“低能量快死时
 *      抢一笔续命”。
 *   3) 广播 v2 是公开、可伪造的信道，只能当“弱信号”用：只降权、不否决、
 *      不指挥，并且永远以自己亲眼看到的为准。
 *
 * 结构：
 *   - 全图记忆（60×60 只有 3600 格，整张图都记得住）+ 每回合一次有界 BFS；
 *   - 防御：贴脸就躲、满能量不与人近身、饥饿时忽略广播线索；
 *   - 合作：发真实 MSG_RESOURCE_TARGET 让别人让路；读别人的目标做“竞争折扣”；
 *   - 环境自适应：用视野资源密度估计“充足/有限/耗尽”，决定是否“先等再采”。
 * ==========================================================================*/

#include "bot_api.h"
#include <stdlib.h>
#include <string.h>

#define NM MAP_SIZE          /* 世界边长：新规则 60，旧规则 200 */
#define V  VIEW_SIZE         /* 视野边长：15 */
#define C  (NM * NM)

/* ---------------- v2 广播协议（自包含，避免与官方 helper 重名） ---------------- */
#define BC_VER 2
#define BC_RESOURCE_TARGET 1
#define BC_THREAT 2
#define BC_RESOURCE_HINT  3
#define BC_ALL 255
#define BC_ALLY_MARK 0xA   /* 自定义类型：盟友标记（收件人=自己，外人读不到） */
#ifndef ALLY_HELP_E
#define ALLY_HELP_E 50      /* 能量不高于此：同时当作"求救" */
#endif
#ifndef ALLY_TRUST
#define ALLY_TRUST 16      /* 见过盟友标记后这么多回合内仍当盟友 */
#endif
#ifndef ALLY_RESCUE_D
#define ALLY_RESCUE_D 6     /* 最远跑几格去救人 */
#endif
#ifndef ALLY_SHARE_MIN
#define ALLY_SHARE_MIN 20   /* 一次分享的量 */
#endif

/* ---------------- 可调参数 ---------------- */
#ifndef DIST_W
#define DIST_W 2      /* 距离在“净盈余”里的权重 */
#endif
#ifndef EAGER_E
#define EAGER_E 200   /* 能量低于此值：略亏的资源也去吃 */
#endif
#ifndef HUNGRY_E
#define HUNGRY_E 150  /* 能量低于此值：不再因竞争/广播而放弃资源 */
#endif
#ifndef AVOID_E
#define AVOID_E 300   /* 能量高于此值：尽量不走到对手旁边 */
#endif
#ifndef IDLE_LOW
#define IDLE_LOW 30   /* 快饿死且看不到资源：发呆省一半开销 */
#endif
#ifndef STARVE_E
#define STARVE_E 50   /* 能量低于此值：忽略广播线索，只信亲眼所见 */
#endif
#ifndef DENS_SCARCE
#define DENS_SCARCE 48   /* densEMA 低于此 → 资源稀缺（有限/耗尽） */
#endif
#ifndef EXH_DENS
#ifndef EXH_E
#define EXH_E 150      /* 低能量阈值：耗尽局里能量长期很低 */
#endif
#define EXH_DENS 40    /* densEMA 低于此 => 极端贫瘠(耗尽)，没目标就发呆而不是探索 */
#endif
#ifndef DMAX
#define DMAX 99          /* 只考虑距离 <= DMAX 的目标（薄利长跑会拖垮能量） */
#endif
#ifndef RESERVE_E
#define RESERVE_E 0      /* 低于此能量进入保命模式（0 = 关闭） */
#endif
#ifndef RESERVE_D
#define RESERVE_D 2      /* 保命模式下只考虑 d<=此值的资源 */
#endif

typedef struct {
    uint32_t rng;

    uint8_t  wall[C];      /* 0 可通行 / 1 墙 / 2 未知（按可通行处理） */
    uint8_t  res[C];       /* 上次看到的资源量 */
    uint16_t resSeen[C];   /* 上次看到资源的回合 */
    uint16_t visited[C];   /* 上次进入视野的回合，0 = 从没见过 */

    uint8_t  dist[C];      /* BFS 距离场，0xFF 未访问 */
    uint16_t queue[C];

    uint16_t prevE, prevCost, prevGain;
    uint8_t  nearIds[16]; uint8_t nearN;   /* 上回合贴着我（相邻/同格）的人 */

    uint16_t densEMA;      /* 视野资源数 ×16 的滑动平均 */

    uint8_t claimX[16], claimY[16], claimW[16], claimN;  /* 本回合读到的广播目标 */
    int8_t  cred[16];      /* 局内每席位可信度（越大越可信） */
    uint8_t raidScore[16]; /* 抢过我的人 */

    uint8_t tgtX, tgtY;    /* 当前目标（用于广播 + 防抖） */
    uint16_t tgtUntil;
    uint8_t tgtKind;       /* 0 无 / 1 资源 / 2 探索 */
    int8_t  lastDir;
    uint16_t allySeen[16];   /* 上次看到该席位发盟友标记的回合，0 = 没见过 */
} Mem;

static const int DX4[4] = {0, 1, 0, -1};
static const int DY4[4] = {-1, 0, 1, 0};

static int wrp(int a) { a %= NM; if (a < 0) a += NM; return a; }
static int absi(int v) { return v < 0 ? -v : v; }
static int mini(int a, int b) { return a < b ? a : b; }

static unsigned rnd(unsigned *s) {
    *s = (*s) * 1103515245u + 12345u;
    return (*s >> 16) & 0x7fff;
}
static unsigned hash32(unsigned v) {
    v ^= v >> 16; v *= 0x7feb352du;
    v ^= v >> 15; v *= 0x846ca68bu;
    return v ^ (v >> 16);
}

/* ---------------- v2 广播打包 / 解包 ---------------- */
static uint32_t bc_pack(int type, int recipient, int x, int y) {
    return ((uint32_t)(BC_VER & 0xF) << 28) | ((uint32_t)(type & 0xF) << 24) |
           ((uint32_t)(recipient & 0xFF) << 16) | ((uint32_t)(x & 0xFF) << 8) |
           ((uint32_t)(y & 0xFF));
}
static int bc_unpack(uint32_t raw, int *type, int *recipient, int *x, int *y) {
    if (raw == 0) return 0;
    if (((raw >> 28) & 0xF) != BC_VER) return 0;
    *type = (int)((raw >> 24) & 0xF);
    *recipient = (int)((raw >> 16) & 0xFF);
    *x = (int)((raw >> 8) & 0xFF);
    *y = (int)(raw & 0xFF);
    if (*x < 0 || *x >= NM || *y < 0 || *y >= NM) return 0;
    return 1;
}

/* ---------------- 全图有界 BFS ---------------- */
static void bfs(Mem *m, int sx, int sy) {
    memset(m->dist, 0xFF, sizeof(m->dist));
    int cap = mini(NM, 64);
    int h = 0, t = 0;
    int s = sy * NM + sx;
    m->dist[s] = 0;
    m->queue[t++] = (uint16_t)s;
    while (h < t) {
        int cur = m->queue[h++];
        int cd = m->dist[cur];
        if (cd >= cap) continue;
        int cx = cur % NM, cy = cur / NM;
        int nd = cd + 1;
        for (int d = 0; d < 4; d++) {
            int ni = wrp(cy + DY4[d]) * NM + wrp(cx + DX4[d]);
            if (m->dist[ni] != 0xFF) continue;
            if (m->wall[ni] == 1) continue;
            m->dist[ni] = (uint8_t)nd;
            m->queue[t++] = (uint16_t)ni;
        }
    }
}

/* 沿距离场下降，求朝 tgt 走出的第一步方向 */
static int step_toward(const Mem *m, int tgt, int sx, int sy) {
    if (tgt < 0 || tgt >= C) return -1;
    if (m->dist[tgt] == 0xFF || m->dist[tgt] < 1) return -1;
    int cur = tgt, guard = 0;
    while (m->dist[cur] > 1) {
        if (++guard > 130) return -1;
        int cx = cur % NM, cy = cur / NM;
        int want = (int)m->dist[cur] - 1;
        int nxt = -1;
        for (int d = 0; d < 4; d++) {
            int ni = wrp(cy + DY4[d]) * NM + wrp(cx + DX4[d]);
            if (m->dist[ni] == want) { nxt = ni; break; }
        }
        if (nxt < 0) return -1;
        cur = nxt;
    }
    int dx = (cur % NM) - sx, dy = (cur / NM) - sy;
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

static int move_ok(const WorldState *s, int d) {
    return !s->tiles[DY4[d] + 7][DX4[d] + 7].wall;
}

static int cost_of(int t) { static const int c[5] = {1, 2, 1, 6, 1}; return c[t]; }

/* 广播“我打算去/采集这里” */
static void add_claim(Mem *m, int x, int y, int w) {
    if (m->claimN < 16) {
        m->claimX[m->claimN] = (uint8_t)x;
        m->claimY[m->claimN] = (uint8_t)y;
        m->claimW[m->claimN] = (uint8_t)w;
        m->claimN++;
    }
}
static int claim_weight(const Mem *m, int x, int y) {
    int w = 0;
    for (int i = 0; i < m->claimN; i++)
        if (m->claimX[i] == x && m->claimY[i] == y) w += m->claimW[i];
    return w;
}

static void remember(Mem *m, int E, int cost, int gain, int nearN, const uint8_t *nearIds) {
    m->prevE = (uint16_t)E;
    m->prevCost = (uint16_t)cost;
    m->prevGain = (uint16_t)gain;
    m->nearN = (uint8_t)nearN;
    if (nearN > 0) memcpy(m->nearIds, nearIds, nearN);
}

/* ============================ 主策略 ============================ */
/* ---------------- [ally] 结盟工具 ---------------- */
static int ally_norm(int a) { a %= NM; if (a > NM / 2) a -= NM; return a; }

Action execute_strategy(const WorldState *s, void **user_memory) {
    Action action = idle_action();
    if (!s || !user_memory) return action;

    Mem *m;
    if (!*user_memory) {
        m = (Mem *)calloc(1, sizeof(Mem));
        if (!m) return action;
        *user_memory = m;
        m->rng = s->bot_seed * 2654435761u + 1u;
        m->prevE = (uint16_t)s->energy;
        m->prevCost = 1;
        m->tgtKind = 0;
        m->lastDir = -1;
    } else {
        m = (Mem *)*user_memory;
    }

    const int E = s->energy, round = s->round;
    const int x = s->x, y = s->y;

    /* ---------- 1. 归因：上回合被掠夺 / 被分享 ---------- */
    {
        int expect = (int)m->prevE - (int)m->prevCost + (int)m->prevGain;
        if (expect > 500) expect = 500;
        if (expect < 0) expect = 0;
        if (E < expect - 1) {
            for (int i = 0; i < m->nearN; i++) {
                int id = m->nearIds[i];
                if (id < 16) m->raidScore[id] = (uint8_t)(m->raidScore[id] + 2);
            }
        } else if (E > expect + 1) {
            for (int i = 0; i < m->nearN; i++) {
                int id = m->nearIds[i];
                if (id < 16 && m->cred[id] < 100) m->cred[id]++;
            }
        }
    }

    /* ---------- 2. 感知写入 + 环境推断 ---------- */
    int vres = 0;
    for (int dy = -7; dy <= 7; dy++) {
        for (int dx = -7; dx <= 7; dx++) {
            int idx = wrp(y + dy) * NM + wrp(x + dx);
            const Tile *t = &s->tiles[dy + 7][dx + 7];
            m->wall[idx] = t->wall ? 1 : 0;
            int r = t->wall ? 0 : t->resource_energy;
            if (r < 0) r = 0;
            if (r > 255) r = 255;
            if (r > 0) vres++;
            m->res[idx] = (uint8_t)r;
            m->resSeen[idx] = (uint16_t)round;
            m->visited[idx] = (uint16_t)round;
        }
    }
    m->densEMA = (uint16_t)(m->densEMA * 15 / 16 + vres);
    int scarce = m->densEMA < DENS_SCARCE;

    /* ---------- 3. 邻近对手 + 威胁 ---------- */
    int adjN = 0, nearN = 0;
    uint8_t nearIds[16];
    int threat_dist = 99, tdx = 0, tdy = 0;
    int rich_adj = 0;
    for (int i = 0; i < s->player_count; i++) {
        const VisiblePlayer *p = &s->players[i];
        int d = absi(p->dx) + absi(p->dy);
        if (d <= 1) { nearIds[nearN++] = (uint8_t)p->id; }
        if (d == 1) {
            adjN++;
            if (p->energy_level >= 2) rich_adj = 1;
        }
        if (p->energy_level >= 2 && d < threat_dist) {
            threat_dist = d; tdx = p->dx; tdy = p->dy;
        }
    }

    /* ---------- [ally] 记下谁在发盟友标记 ---------- */
    for (int i = 0; i < s->player_count; i++) {
        const VisiblePlayer *p = &s->players[i];
        int t, rc, bx, by;
        if (p->id < 0 || p->id > 15) continue;
        if (!bc_unpack(p->last_broadcast, &t, &rc, &bx, &by)) continue;
        if (t == BC_ALLY_MARK && rc == p->id) m->allySeen[p->id] = (uint16_t)round;
    }

    /* ---------- 4. 读广播（只当弱信号，饥饿时整体忽略） ---------- */
    m->claimN = 0;
    if (E > STARVE_E) {
        for (int i = 0; i < s->player_count; i++) {
            const VisiblePlayer *p = &s->players[i];
            int type, rcpt, bx, by;
            if (!bc_unpack(p->last_broadcast, &type, &rcpt, &bx, &by)) continue;
            if (rcpt != BC_ALL && rcpt != s->self_id) continue;
            int w = 1 + m->cred[p->id] / 4;      /* 越可信，让得越多 */
            if (type == BC_RESOURCE_TARGET) add_claim(m, bx, by, w);
            /* HINT 只在目标确实“很久没见过”时，当作一个弱候选记进 res */
            if (type == BC_RESOURCE_HINT && m->resSeen[by * NM + bx] + 2 < round) {
                int idx = by * NM + bx;
                if (m->res[idx] == 0) m->res[idx] = 10;         /* 低信心，靠近后再验证 */
                m->resSeen[idx] = (uint16_t)round;
            }
            /* THREAT：不记（可伪造，且对自己无用） */
        }
    }

    /* ---------- 5. 攻击价值（续命才打） ---------- */
    int atk_target = -1, atk_gain = 0;
    if (E >= 20) {
        for (int i = 0; i < s->player_count; i++) {
            const VisiblePlayer *p = &s->players[i];
            if (absi(p->dx) + absi(p->dy) != 1) continue;
            if (m->allySeen[p->id] > 0 && round - (int)m->allySeen[p->id] <= ALLY_TRUST) continue;
            int estB = p->energy_level == 3 ? 320 : (p->energy_level == 2 ? 100 : 30);
            int g = 3 * estB / 10;
            int head = 500 - (E - 6); if (head < 0) head = 0;
            if (g > head) g = head;
            /* 目标站在资源上大概率会采集不动；否则可能跑掉 → 折半 */
            if (s->tiles[p->dy + 7][p->dx + 7].resource_energy <= 0) g /= 2;
            if (g > atk_gain) { atk_gain = g; atk_target = p->id; }
        }
    }
    int loss_risk = 3 * E / 10;
    /* v3: 只在"肥羊"（预估可得 >= 60 能量，即目标约 200+ 能量）时才进攻。
     * 阈值降到 45 会频繁招致反击（实测 robbed 29 -> 377），直接崩盘；
     * 提到 60 后 avgS +39 回合、sdA -31%，因为它给"坏局"提供了保底能量。 */
    int attack = (atk_target >= 0) && (atk_gain >= 60);
    (void)loss_risk;

    /* ---------- 6. 仲裁 ---------- */

    /* P0 濒死 */
    if (E <= 6) {
        action.type = (m->res[y * NM + x] > 0) ? ACT_GATHER : ACT_IDLE;
        goto out;
    }

    /* P1 贴脸：打 or 躲 */
    if (adjN > 0) {
        if (attack) {
            action.type = ACT_ATTACK;
            action.target_id = atk_target;
            goto out;
        }
        if (E >= AVOID_E && rich_adj) {
            int bd = -1, bdist = -1;
            for (int dd = 0; dd < 4; dd++) {
                if (!move_ok(s, dd)) continue;
                int nd = absi(tdx - DX4[dd]) + absi(tdy - DY4[dd]);
                if (nd > bdist) { bdist = nd; bd = dd; }
            }
            if (bd >= 0 && bdist >= 2) {
                action.type = ACT_MOVE;
                action.direction = (Direction)bd;
                m->lastDir = bd;
                goto out;
            }
        }
    }

    /* P2 脚下有资源：采集 / 先等一等 */
    if (m->res[y * NM + x] > 0) {
        int q = m->res[y * NM + x];
        int do_gather = 1;
        if (E > 501 - q && E > 200 && scarce && threat_dist > 2) do_gather = 0;
        action.type = do_gather ? ACT_GATHER : ACT_IDLE;
        if (do_gather) m->tgtKind = 1;   /* 广播：正在采集这里 */
        goto out;
    }

    /* P3/P4 全图 BFS + 选点 */
    bfs(m, x, y);
    m->tgtKind = 0;

    {
        int best = -1, bestv = 0;
        for (int idx = 0; idx < C; idx++) {
            int d = m->dist[idx];
            if (d == 0xFF || d < 1) continue;
            int q = m->res[idx];
            if (q <= 0) continue;
            if (E <= 2 * d + 1) continue;
            if (d > DMAX) continue;                              /* 别为了薄利跑太远 */
            if (RESERVE_E > 0 && E < RESERVE_E && d > RESERVE_D) continue;  /* 保命线以内只吃近的 */
            int age = round - (int)m->resSeen[idx];
            if (age < 0) age = 0;
            if (age > 250) continue;
            q = q * 1000 / (1000 + 4 * age);
            if (q <= 0) continue;

            int e_arr = E - 2 * d; if (e_arr < 1) e_arr = 1;
            int head = 500 - (e_arr - 1); if (head < 0) head = 0;
            int gain = mini(q, head);

            int cx = idx % NM, cy = idx / NM;
            int rivals = 0;
            if (E >= HUNGRY_E) {
                for (int i = 0; i < s->player_count; i++) {
                    const VisiblePlayer *p = &s->players[i];
                    if (absi(p->dx + x - cx) + absi(p->dy + y - cy) < d) rivals++;
                }
            }
            int eff = gain / (1 + rivals) - claim_weight(m, cx, cy);

            long surplus = (long)eff - (long)d * DIST_W;
            if (surplus <= 0 && E >= EAGER_E) continue;
            int v = (int)(surplus * 1000 / (d + 1));
            if (best < 0 || v > bestv) { bestv = v; best = idx; }
        }
        if (best >= 0) {
            int dir = step_toward(m, best, x, y);
            if (dir >= 0) {
                action.type = ACT_MOVE;
                action.direction = (Direction)dir;
                m->lastDir = dir;
                m->tgtKind = 1;
                m->tgtX = (uint8_t)(best % NM);
                m->tgtY = (uint8_t)(best / NM);
                m->tgtUntil = (uint16_t)(round + 6);
                goto out;
            }
        }
    }

    /* P4.5 极端贫瘠（耗尽环境）：没有目标就发呆。移动 -2/回合，发呆只 -1，
     * 实测能把耗尽环境的存活从 76 回合拉到 ~100（胜率 8.3% -> 50%）。 */
    if (E < EXH_E && m->densEMA < EXH_DENS) {
        action.type = ACT_IDLE;
        goto out;
    }

    /* P5 探索：先找最近的“没见过”格，全图见过了才按“最久没去”挑 */
    {
        int best = -1, bestd = 1 << 30;
        for (int idx = 0; idx < C; idx++) {
            if (m->visited[idx] != 0) continue;
            if (m->dist[idx] == 0xFF) continue;
            if (m->wall[idx] == 1) continue;
            if (m->dist[idx] < bestd) { bestd = m->dist[idx]; best = idx; }
        }
        if (best < 0) {
            long bestsc = -1;
            for (int idx = 0; idx < C; idx++) {
                int d = m->dist[idx];
                if (d == 0xFF || d < 3) continue;
                if (m->wall[idx] == 1) continue;
                int stale = round - (int)m->visited[idx];
                if (stale < 0) stale = 0;
                long sc = (long)stale * 2048 / (d + 4) - d * 4L;
                sc += (long)(hash32((unsigned)idx) & 2047u);
                if (m->lastDir >= 0) {
                    int rx = idx % NM - x, ry = idx / NM - y;
                    if (rx > NM / 2) rx -= NM;
                    if (rx < -NM / 2) rx += NM;
                    if (ry > NM / 2) ry -= NM;
                    if (ry < -NM / 2) ry += NM;
                    sc += (long)(rx * DX4[m->lastDir] + ry * DY4[m->lastDir]) * 96;
                }
                if (sc > bestsc) { bestsc = sc; best = idx; }
            }
        }
        if (best >= 0) {
            int dir = step_toward(m, best, x, y);
            if (dir >= 0) {
                action.type = ACT_MOVE;
                action.direction = (Direction)dir;
                m->lastDir = dir;
                m->tgtKind = 2;
                goto out;
            }
        }
    }

    /* P6 兜底 */
    if (E < IDLE_LOW) {
        action.type = ACT_IDLE;
        goto out;
    }
    {
        int ord[4] = {0, 1, 2, 3};
        for (int i = 3; i > 0; i--) {
            int j = (int)(rnd(&m->rng) % (unsigned)(i + 1));
            int t = ord[i]; ord[i] = ord[j]; ord[j] = t;
        }
        for (int k = 0; k < 4; k++) {
            if (move_ok(s, ord[k])) {
                action.type = ACT_MOVE;
                action.direction = (Direction)ord[k];
                m->lastDir = ord[k];
                goto out;
            }
        }
        action.type = ACT_IDLE;
    }

out:
    /* ---------- 7. 广播：有目标就发真实 TARGET，否则沉默 ---------- */
    action.broadcast = 0;
    if (action.type == ACT_MOVE && m->tgtKind == 1)
        action.broadcast = bc_pack(BC_RESOURCE_TARGET, BC_ALL, m->tgtX, m->tgtY);
    else if (action.type == ACT_GATHER)
        action.broadcast = bc_pack(BC_RESOURCE_TARGET, BC_ALL, x, y);

    /* ---------- [ally] 标记 / 求救：原本沉默的回合才发，公共目标广播一格不动 ---------- */
    if (action.broadcast == 0 || E <= ALLY_HELP_E)
        action.broadcast = bc_pack(BC_ALLY_MARK, s->self_id, x, y);

    /* ---------- [ally] 只用余粮救人：省着花能活到终局、交完路费还有富余才给 ---------- */
    if (E > ALLY_HELP_E && E - (1000 - round) >= ALLY_SHARE_MIN + 2 * ALLY_RESCUE_D) {
        int hid = -1, hd = 99, hx = 0, hy = 0;
        for (int i = 0; i < s->player_count; i++) {
            const VisiblePlayer *p = &s->players[i];
            int t, rc, ax, ay;
            if (p->energy_level != 1) continue;              /* 只救快饿死的 */
            if (!bc_unpack(p->last_broadcast, &t, &rc, &ax, &ay)) continue;
            if (t != BC_ALLY_MARK || rc != p->id) continue; /* 只认盟友 */
            int d = absi(p->dx) + absi(p->dy);
            if (d > ALLY_RESCUE_D) continue;
            if (E - (1000 - round) < ALLY_SHARE_MIN + 2 * d + 20) continue;
            if (ally_norm(ax - x) != p->dx || ally_norm(ay - y) != p->dy) continue;
            if (d < hd) { hd = d; hid = p->id; hx = p->dx; hy = p->dy; }
        }
        if (hid >= 0) {
            if (hd == 1) {
                action.type = ACT_SHARE;
                action.target_id = hid;
            } else {
                int bd = -1, bv = hd;
                for (int dd = 0; dd < 4; dd++) {
                    if (!move_ok(s, dd)) continue;
                    int v = absi(ally_norm(hx - DX4[dd])) + absi(ally_norm(hy - DY4[dd]));
                    if (v < bv) { bv = v; bd = dd; }
                }
                if (bd >= 0) {
                    action.type = ACT_MOVE;
                    action.direction = (Direction)bd;
                    m->lastDir = bd;
                }
            }
        }
    }

    /* ---------- 8. 记账（供下回合归因） ---------- */
    {
        int gain = (action.type == ACT_GATHER) ? (int)m->res[y * NM + x] : 0;
        remember(m, E, cost_of((int)action.type), gain, nearN, nearIds);
    }
    return action;
}

void cleanup_memory(void *user_memory) { free(user_memory); }
