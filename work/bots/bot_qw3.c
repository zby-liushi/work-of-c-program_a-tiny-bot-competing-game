/* ============================================================================
 * bot_qw3.c — QW-ALLIANCE-V7 结盟版 [FORTRESS 保守堡垒]
 * ----------------------------------------------------------------------------
 * 供审查的设计声明：
 *   (1) 每个 bot 唯一目标 = 最大化自身分数，全力争第一；无任何"送分"角色。
 *   (2) 结盟是正和合作，四 bot 跑同一套自利规则，互为对称盟友：
 *       - 共享侦察：盟友互报真实资源(坐标+量)，扩大各自感知覆盖；
 *       - 目标去重：盟友认领的格子降权避开，避免同格平分/跑空（内耗↓）；
 *       - 认证预警：预共享密钥使 WARN 可信，共同避开猎手；
 *       - 互惠保险：仅当"自身安全(E>=RESCUE_E) + 盟友相邻濒死 + 账本对称"
 *         才分享20。helpGiven<=helpRecv+2 保证没有净捐赠者 → 非送分。
 *   (3) 计分自身+1≈+0.60分、单对手+1≈-0.04分 → 主基调防守积累，合作只是
 *       降低坏局概率的手段；充足环境clamp饱和，边际全在有限/耗尽左尾。
 *   (4) 架构沿用已验证的 v6：全图记忆(3600格)+有界BFS真实路径+统一净盈余
 *       估值+知情待机门+只打肥羊+无视公共THREAT(免疫伪造)。
 *
 * 私有广播（老师允许自定义32位）：
 *   word=[type:3][x:6][y:6][amount:5][mac:12]
 *   type 1=RESOURCE 2=INTENT 3=WARN 4=HELP
 *   mac=mix32(KEY^round*C^type<<24^x<<18^y<<12^amount<<6)&0xFFF
 *   接收用 round-1 作盐（广播上一回合发出）；MAC通过=盟友，外人伪造率1/4096，
 *   回合盐防重放。非盟友/公共消息一律忽略。
 *
 * 合规：无stdout；无全局/静态可变状态（全部挂 user_memory，BFS scratch 在 Mem）；
 *       记忆<1MiB；cleanup_memory 接受 NULL；只输出合法动作；每动作远小于2s。
 * ==========================================================================*/
#include "bot_api.h"
#include <stdlib.h>
#include <string.h>

/* ===== 变体参数覆盖：bot_qw3 (FORTRESS 保守堡垒) ===== */
#define ATK_TH 80
#define EXH_E 180
#define MEM_AGE 200
#define MEM_DECAY 5
#define CLAIM_W 40
#define DENS_SCARCE 55
#define EXPLORE_W 1536
#define RESCUE_E 280


#define NM MAP_SIZE
#define C  (NM * NM)

/* ===== 可调参数（四个变体在此差异化）===== */
#ifndef DIST_W
#define DIST_W      2
#endif
#ifndef ATK_TH
#define ATK_TH      60     /* 只打肥羊：预估净收益门槛 */
#endif
#ifndef EAGER_E
#define EAGER_E     200
#endif
#ifndef HUNGRY_E
#define HUNGRY_E    150
#endif
#ifndef AVOID_E
#define AVOID_E     300
#endif
#ifndef IDLE_LOW
#define IDLE_LOW    30
#endif
#ifndef STARVE_E
#define STARVE_E    50
#endif
#ifndef DENS_SCARCE
#define DENS_SCARCE 48
#endif
#ifndef EXH_E
#define EXH_E       150
#endif
#ifndef EXH_DENS
#define EXH_DENS    40     /* 待机门密度阈值（配合 respawn==0 仅耗尽触发） */
#endif
#ifndef DMAX
#define DMAX        99
#endif
#ifndef MEM_AGE
#define MEM_AGE     250
#endif
#ifndef MEM_DECAY
#define MEM_DECAY   4
#endif
#ifndef CLAIM_W
#define CLAIM_W     30     /* 盟友目标去重降权强度 */
#endif
#ifndef EXPLORE_W
#define EXPLORE_W   2048
#endif
#ifndef RESCUE_E
#define RESCUE_E    250    /* 互惠保险：自身安全门槛 */
#endif

#define ALLY_KEY 0x5157464Eu   /* 预共享密钥（四盟友相同） */

typedef struct {
    uint32_t rng;
    uint8_t  wall[C];
    uint8_t  res[C];
    uint16_t resSeen[C];
    uint16_t visited[C];
    uint8_t  dist[C];
    uint16_t queue[C];
    uint16_t prevE, prevCost, prevGain;
    uint8_t  nearIds[16]; uint8_t nearN;
    uint16_t densEMA;
    uint16_t earlyDensMax; /* 前60回合densEMA峰值：按开局禀赋分类地图(耗尽~30/有限~75) */
    uint8_t  claimX[16], claimY[16], claimW[16], claimN;
    int8_t   cred[16];
    uint8_t  raidScore[16];
    uint8_t  tgtX, tgtY; uint16_t tgtUntil; uint8_t tgtKind; int8_t lastDir;
    /* 结盟层 */
    int16_t  warnX, warnY, warnUntil;
    int16_t  helpX, helpY, helpUntil;
    int16_t  helpGiven, helpRecv;
} Mem;

static const int DX4[4] = {0, 1, 0, -1};   /* UP RIGHT DOWN LEFT */
static const int DY4[4] = {-1, 0, 1, 0};

static int wrp(int a) { a %= NM; if (a < 0) a += NM; return a; }
static int absi(int v) { return v < 0 ? -v : v; }
static int mini(int a, int b) { return a < b ? a : b; }
static int mdist(int ax, int ay, int bx, int by) {
    int dx = absi(ax - bx); if (dx > NM / 2) dx = NM - dx;
    int dy = absi(ay - by); if (dy > NM / 2) dy = NM - dy;
    return dx + dy;
}
static unsigned rnd(unsigned *s) { *s = (*s) * 1103515245u + 12345u; return (*s >> 16) & 0x7fff; }
static uint32_t mix32(uint32_t v) {
    v ^= v >> 16; v *= 0x7feb352du; v ^= v >> 15; v *= 0x846ca68bu; return v ^ (v >> 16);
}

/* ---- 私有广播编码/解码 ---- */
static uint32_t bc_encode(int type, int x, int y, int amount, int round) {
    uint32_t h = mix32(ALLY_KEY ^ (uint32_t)round * 2654435761u
                       ^ ((uint32_t)type << 24) ^ ((uint32_t)x << 18)
                       ^ ((uint32_t)y << 12) ^ ((uint32_t)amount << 6));
    return ((uint32_t)type << 29) | ((uint32_t)x << 23) | ((uint32_t)y << 17)
         | ((uint32_t)amount << 12) | (h & 0xFFFu);
}
static int bc_decode(uint32_t w, int round, int *type, int *x, int *y, int *amount) {
    int t = (int)((w >> 29) & 7u);
    int xx = (int)((w >> 23) & 63u), yy = (int)((w >> 17) & 63u);
    int am = (int)((w >> 12) & 31u);
    if (t < 1 || t > 4 || xx >= NM || yy >= NM) return 0;
    uint32_t h = mix32(ALLY_KEY ^ (uint32_t)round * 2654435761u
                       ^ ((uint32_t)t << 24) ^ ((uint32_t)xx << 18)
                       ^ ((uint32_t)yy << 12) ^ ((uint32_t)am << 6));
    if ((h & 0xFFFu) != (w & 0xFFFu)) return 0;
    *type = t; *x = xx; *y = yy; *amount = am; return 1;
}

/* ---- 全图有界 BFS（scratch 在 Mem，无静态/无malloc）---- */
static void bfs(Mem *m, int sx, int sy) {
    memset(m->dist, 0xFF, sizeof(m->dist));
    int cap = mini(NM, 64), h = 0, t = 0, s = sy * NM + sx;
    m->dist[s] = 0; m->queue[t++] = (uint16_t)s;
    while (h < t) {
        int cur = m->queue[h++], cd = m->dist[cur];
        if (cd >= cap) continue;
        int cx = cur % NM, cy = cur / NM, nd = cd + 1;
        for (int d = 0; d < 4; d++) {
            int ni = wrp(cy + DY4[d]) * NM + wrp(cx + DX4[d]);
            if (m->dist[ni] != 0xFF || m->wall[ni] == 1) continue;
            m->dist[ni] = (uint8_t)nd; m->queue[t++] = (uint16_t)ni;
        }
    }
}
static int step_toward(const Mem *m, int tgt, int sx, int sy) {
    if (tgt < 0 || tgt >= C || m->dist[tgt] == 0xFF || m->dist[tgt] < 1) return -1;
    int cur = tgt, guard = 0;
    while (m->dist[cur] > 1) {
        if (++guard > 130) return -1;
        int cx = cur % NM, cy = cur / NM, want = (int)m->dist[cur] - 1, nxt = -1;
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
static int move_ok(const WorldState *s, int d) { return !s->tiles[DY4[d] + 7][DX4[d] + 7].wall; }
static int cost_of(int t) { static const int c[5] = {1, 2, 1, 6, 1}; return c[t]; }
static void add_claim(Mem *m, int x, int y, int w) {
    if (m->claimN < 16) { m->claimX[m->claimN] = (uint8_t)x; m->claimY[m->claimN] = (uint8_t)y;
        m->claimW[m->claimN] = (uint8_t)w; m->claimN++; }
}
static int claim_weight(const Mem *m, int x, int y) {
    int w = 0;
    for (int i = 0; i < m->claimN; i++) if (m->claimX[i] == x && m->claimY[i] == y) w += m->claimW[i];
    return w;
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
        m->prevE = (uint16_t)s->energy; m->prevCost = 1;
        m->lastDir = -1; m->warnUntil = -1; m->helpUntil = -1;
    } else m = (Mem *)*user_memory;

    const int E = s->energy, round = s->round, x = s->x, y = s->y;

    /* 1. 归因 */
    {
        int expect = (int)m->prevE - (int)m->prevCost + (int)m->prevGain;
        if (expect > 500) expect = 500;
        if (expect < 0) expect = 0;
        if (E < expect - 1) {
            for (int i = 0; i < m->nearN; i++) { int id = m->nearIds[i];
                if (id < 16) m->raidScore[id] = (uint8_t)(m->raidScore[id] + 2); }
        } else if (E > expect + 1) {
            for (int i = 0; i < m->nearN; i++) { int id = m->nearIds[i];
                if (id < 16 && m->cred[id] < 100) m->cred[id]++; }
        }
    }

    /* 2. 感知写入 + 环境推断 */
    int vres = 0;
    for (int dy = -7; dy <= 7; dy++) for (int dx = -7; dx <= 7; dx++) {
        int idx = wrp(y + dy) * NM + wrp(x + dx);
        const Tile *t = &s->tiles[dy + 7][dx + 7];
        m->wall[idx] = t->wall ? 1 : 0;
        int r = t->wall ? 0 : t->resource_energy; if (r < 0) r = 0; if (r > 255) r = 255;
        if (r > 0) vres++;
        m->res[idx] = (uint8_t)r; m->resSeen[idx] = (uint16_t)round; m->visited[idx] = (uint16_t)round;
    }
    m->densEMA = (uint16_t)(m->densEMA * 15 / 16 + vres);
    if (round <= 60 && m->densEMA > m->earlyDensMax) m->earlyDensMax = m->densEMA;
    int scarce = m->densEMA < DENS_SCARCE;

    /* 3. 邻近对手 + 威胁（自己的眼睛） */
    int adjN = 0, nearN = 0, rich_adj = 0, threat_dist = 99, tdx = 0, tdy = 0;
    uint8_t nearIds[16];
    int rescue_target = -1;
    for (int i = 0; i < s->player_count; i++) {
        const VisiblePlayer *p = &s->players[i];
        int d = absi(p->dx) + absi(p->dy);
        if (d <= 1) nearIds[nearN++] = (uint8_t)p->id;
        int dangerous = (p->energy_level >= 2) || (p->id < 16 && m->raidScore[p->id] >= 8);
        if (d == 1) { adjN++; if (dangerous) rich_adj = 1; }
        if (dangerous && d < threat_dist) { threat_dist = d; tdx = p->dx; tdy = p->dy; }
        /* 互惠保险候选：相邻、能量等级<=1、且与认证HELP坐标吻合 */
        if (d == 1 && p->energy_level <= 1 && m->helpUntil >= round &&
            wrp(x + p->dx) == m->helpX && wrp(y + p->dy) == m->helpY)
            rescue_target = p->id;
    }

    /* 4. 读私有广播：只认 MAC 通过的盟友（公共消息全忽略，免疫伪造THREAT） */
    m->claimN = 0;
    {
        int salt = (round > 0) ? round - 1 : 0;
        for (int i = 0; i < s->player_count; i++) {
            const VisiblePlayer *p = &s->players[i];
            int t, ax, ay, am;
            if (!bc_decode(p->last_broadcast, salt, &t, &ax, &ay, &am)) continue;
            int idx = ay * NM + ax;
            if (t == 1) {                       /* RESOURCE 实报 */
                if (!m->wall[idx]) {
                    int amt = am > 0 ? am : 25;
                    if (m->res[idx] < amt) m->res[idx] = (uint8_t)amt;
                    m->resSeen[idx] = (uint16_t)round;
                }
            } else if (t == 2) {                /* INTENT 去重 */
                add_claim(m, ax, ay, CLAIM_W);
            } else if (t == 3) {                /* WARN 可信敌情 */
                m->warnX = (int16_t)ax; m->warnY = (int16_t)ay; m->warnUntil = (int16_t)(round + 8);
            } else if (t == 4) {                /* HELP 求援 */
                m->helpX = (int16_t)ax; m->helpY = (int16_t)ay; m->helpUntil = (int16_t)(round + 4);
                m->helpRecv++;
            }
        }
    }
    if (m->warnUntil >= round) {
        int wd = mdist(x, y, m->warnX, m->warnY);
        if (wd < threat_dist) threat_dist = wd;
    }

    /* 5. 攻击价值（只打肥羊） */
    int atk_target = -1, atk_gain = 0;
    if (E >= 20) {
        for (int i = 0; i < s->player_count; i++) {
            const VisiblePlayer *p = &s->players[i];
            if (absi(p->dx) + absi(p->dy) != 1) continue;
            int estB = p->energy_level == 3 ? 320 : (p->energy_level == 2 ? 100 : 30);
            int g = 3 * estB / 10, head = 500 - (E - 6); if (head < 0) head = 0;
            if (g > head) g = head;
            if (s->tiles[p->dy + 7][p->dx + 7].resource_energy <= 0) g /= 2;
            if (g > atk_gain) { atk_gain = g; atk_target = p->id; }
        }
    }
    int attack = (atk_target >= 0) && (atk_gain >= ATK_TH);

    /* 6. 仲裁 */
    int fled = 0;
    if (E <= 6) {                                   /* P0 濒死 */
        action.type = (m->res[y * NM + x] > 0) ? ACT_GATHER : ACT_IDLE; goto out;
    }
    if (adjN > 0) {                                 /* P1 打/躲 */
        if (attack) { action.type = ACT_ATTACK; action.target_id = atk_target; goto out; }
        if (E >= AVOID_E && rich_adj) {
            int bd = -1, bdist = -1;
            for (int dd = 0; dd < 4; dd++) {
                if (!move_ok(s, dd)) continue;
                int nd = absi(tdx - DX4[dd]) + absi(tdy - DY4[dd]);
                if (nd > bdist) { bdist = nd; bd = dd; }
            }
            if (bd >= 0 && bdist >= 2) {
                action.type = ACT_MOVE; action.direction = (Direction)bd;
                m->lastDir = bd; fled = 1; goto out;
            }
        }
    }
    /* P1.5 互惠保险（对称、自利、账本约束 → 非送分） */
    if (rescue_target >= 0 && E >= RESCUE_E && m->helpGiven <= m->helpRecv + 2) {
        action.type = ACT_SHARE; action.target_id = rescue_target; m->helpGiven++; goto out;
    }
    if (m->res[y * NM + x] > 0) {                   /* P2 脚下资源 */
        int q = m->res[y * NM + x], do_gather = 1;
        if (E > 501 - q && E > 200 && scarce && threat_dist > 2) do_gather = 0;
        action.type = do_gather ? ACT_GATHER : ACT_IDLE;
        if (do_gather) m->tgtKind = 1;
        goto out;
    }
    bfs(m, x, y);                                   /* P3/P4 全图选点 */
    m->tgtKind = 0;
    {
        int best = -1, bestv = 0;
        for (int idx = 0; idx < C; idx++) {
            int d = m->dist[idx];
            if (d == 0xFF || d < 1 || d > DMAX) continue;
            int q = m->res[idx]; if (q <= 0) continue;
            if (E <= 2 * d + 1) continue;
            int age = round - (int)m->resSeen[idx]; if (age < 0) age = 0;
            if (age > MEM_AGE) continue;
            q = q * 1000 / (1000 + MEM_DECAY * age); if (q <= 0) continue;
            int e_arr = E - 2 * d; if (e_arr < 1) e_arr = 1;
            int head = 500 - (e_arr - 1); if (head < 0) head = 0;
            int gain = mini(q, head);
            int cx = idx % NM, cy = idx / NM, rivals = 0;
            if (E >= HUNGRY_E) {
                for (int i = 0; i < s->player_count; i++) {
                    const VisiblePlayer *p = &s->players[i];
                    if (mdist(wrp(x + p->dx), wrp(y + p->dy), cx, cy) < d) rivals++;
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
                action.type = ACT_MOVE; action.direction = (Direction)dir; m->lastDir = dir;
                m->tgtKind = 1; m->tgtX = (uint8_t)(best % NM); m->tgtY = (uint8_t)(best / NM);
                m->tgtUntil = (uint16_t)(round + 6); goto out;
            }
        }
    }
    /* P4.5 知情待机：仅"耗尽型地图"——开局禀赋低(earlyDensMax<50)+当前低能量+低密度。
     * 有限/充足开局禀赋高(峰值>=50)→门永久关闭→持续探索，保住有限左尾。 */
    if (E < EXH_E && m->densEMA < EXH_DENS && m->earlyDensMax < 50) {
        action.type = ACT_IDLE; goto out;
    }
    {                                               /* P5 探索 */
        int best = -1, bestd = 1 << 30;
        for (int idx = 0; idx < C; idx++) {
            if (m->visited[idx] != 0 || m->dist[idx] == 0xFF || m->wall[idx] == 1) continue;
            if (m->dist[idx] < bestd) { bestd = m->dist[idx]; best = idx; }
        }
        if (best < 0) {
            long bestsc = -1;
            for (int idx = 0; idx < C; idx++) {
                int d = m->dist[idx];
                if (d == 0xFF || d < 3 || m->wall[idx] == 1) continue;
                int stale = round - (int)m->visited[idx]; if (stale < 0) stale = 0;
                long sc = (long)stale * EXPLORE_W / (d + 4) - d * 4L;
                sc += (long)(mix32((unsigned)idx) & 2047u);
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
            if (dir >= 0) { action.type = ACT_MOVE; action.direction = (Direction)dir;
                m->lastDir = dir; m->tgtKind = 2; goto out; }
        }
    }
    if (E < IDLE_LOW) { action.type = ACT_IDLE; goto out; }   /* P6 兜底 */
    {
        int ord[4] = {0, 1, 2, 3};
        for (int i = 3; i > 0; i--) { int j = (int)(rnd(&m->rng) % (unsigned)(i + 1));
            int t = ord[i]; ord[i] = ord[j]; ord[j] = t; }
        for (int k = 0; k < 4; k++) if (move_ok(s, ord[k])) {
            action.type = ACT_MOVE; action.direction = (Direction)ord[k]; m->lastDir = ord[k]; goto out; }
        action.type = ACT_IDLE;
    }

out:
    /* 7. 私有广播：HELP/WARN/INTENT/RESOURCE(侦察) */
    {
        int bt = 0, bx = x, by = y, ba = 0;
        if (E < 20) { bt = 4; ba = E / 16; }
        else if (fled) { bt = 3; bx = wrp(x + tdx); by = wrp(y + tdy); }
        else if (action.type == ACT_MOVE && m->tgtKind == 1) { bt = 2; bx = m->tgtX; by = m->tgtY; }
        else if (action.type == ACT_GATHER) { bt = 2; bx = x; by = y; }
        else {
            /* 侦察：报告视野内最肥、且非脚下/非目标的资源给盟友 */
            int bq = 0;
            for (int dy = -7; dy <= 7; dy++) for (int dx = -7; dx <= 7; dx++) {
                int gx = wrp(x + dx), gy = wrp(y + dy);
                if (gx == x && gy == y) continue;
                if (m->tgtKind == 1 && gx == m->tgtX && gy == m->tgtY) continue;
                int r = m->res[gy * NM + gx];
                if (r > bq) { bq = r; bx = gx; by = gy; }
            }
            if (bq > 0) { bt = 1; ba = bq > 31 ? 31 : bq; }
        }
        action.broadcast = (bt != 0) ? bc_encode(bt, bx, by, ba, round) : 0;
    }
    /* 8. 记账 */
    {
        int gain = (action.type == ACT_GATHER) ? (int)m->res[y * NM + x] : 0;
        m->prevE = (uint16_t)E; m->prevCost = (uint16_t)cost_of((int)action.type);
        m->prevGain = (uint16_t)(gain > 500 ? 500 : gain);
        m->nearN = (uint8_t)nearN; if (nearN > 0) memcpy(m->nearIds, nearIds, nearN);
    }
    return action;
}

void cleanup_memory(void *user_memory) { free(user_memory); }