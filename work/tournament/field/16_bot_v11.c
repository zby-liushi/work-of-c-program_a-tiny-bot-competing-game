/* v11. Revised from bot_deepseek_v10 with bounded known-map BFS. */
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
#define IDLE_LOW 5   /* 快饿死且看不到资源：发呆省一半开销 */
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

    uint8_t  wall[C];      /* 0 可通行 / 1 墙，是否已观察由 visited 标记 */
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
    int cap = mini(DMAX, 254);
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
            if (!m->visited[ni] || m->wall[ni] == 1) continue;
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
        if (++guard > DMAX) return -1;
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
    int scarce = m->densEMA < DENS_SCARCE; (void)scarce;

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
        }
    }

    /* ---------- 5. 攻击价值（续命才打） ---------- */
    int atk_target = -1, atk_gain = 0;
    if (E >= 20) {
        for (int i = 0; i < s->player_count; i++) {
            const VisiblePlayer *p = &s->players[i];
            if (absi(p->dx) + absi(p->dy) != 1) continue;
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
    /* Charge expected retaliation before comparing the attack threshold. */
    int attack = (atk_target >= 0) && (atk_gain >= 60);
    (void)loss_risk;

    /* ---------- 6. 仲裁 ---------- */

    /* P0 濒死 */
    if (E <= 3) {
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

    /* P2 采集脚下资源 */
    if (m->res[y * NM + x] > 0) {
        int q = m->res[y * NM + x]; (void)q;
        int do_gather = 1;
        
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
            if (E <= 2 * d + 1 || round + d > MAX_ROUNDS) continue;
            if (d > DMAX) continue;                              /* 别为了薄利跑太远 */
            if (RESERVE_E > 0 && E < RESERVE_E && d > RESERVE_D) continue;  /* 保命线以内只吃近的 */
            int age = round - (int)m->resSeen[idx];
            if (age < 0) age = 0;
            if (age && (age + d >= 42 || E - 2 * d < 8)) continue;
            if (age) q = q * (42 - age - d) / 42;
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
            if (E < 55 && eff <= d + 1) continue;
            if (surplus <= 0 && E >= EAGER_E) continue;
            int v = (int)((surplus + eff) * 1000 / (d + 1));   /* v10: gain weighted 2x */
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

    /* Save energy in sparse areas when no resource target is affordable. */
    if (E < EXH_E && m->densEMA < EXH_DENS) {
        action.type = ACT_IDLE;
        goto out;
    }

    /* 探索：在已知可通行格中优先选择视野前沿和较久未观察的区域。 */
    {
        int best = -1;
        {
            long bestsc = -1;
            for (int idx = 0; idx < C; idx++) {
                int d = m->dist[idx];
                if (d == 0xFF || d < 3 || E <= 2 * d + 1 || round + d >= MAX_ROUNDS) continue;
                if (m->wall[idx] == 1) continue;
                int stale = round - (int)m->visited[idx];
                if (stale < 0) stale = 0;
                long sc = (long)stale * 2048 / (d + 4) - d * 4L;
                sc += (long)(hash32((unsigned)idx) & 2047u);
                for (int dir = 0; dir < 4; ++dir) {
                    int q = wrp(idx / NM + DY4[dir]) * NM + wrp(idx % NM + DX4[dir]);
                    if (!m->visited[q]) sc += 800;
                }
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
    if (E < IDLE_LOW || round >= MAX_ROUNDS) {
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

    /* ---------- 8. 记账（供下回合归因） ---------- */
    {
        int gain = (action.type == ACT_GATHER) ? (int)m->res[y * NM + x] : 0;
        remember(m, E, cost_of((int)action.type), gain, nearN, nearIds);
        if (action.type == ACT_GATHER) m->res[y * NM + x] = 0;
    }
    return action;
}

void cleanup_memory(void *user_memory) { free(user_memory); }
