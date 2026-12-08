/* Optimized GPT strategy. Compatible with 60x60 and 200x200 public APIs.
 * Original resource-memory strategy retained; no hidden information.
 * Public course protocol only; no prearranged alliance.
 * Independent self-interested play. */
#include "bot_api.h"
#include <stdlib.h>
#include <string.h>

#define NM MAP_SIZE          /* ����߳����¹��� 60���ɹ��� 200 */
#define V  VIEW_SIZE         /* ��Ұ�߳���15 */
#define C  (NM * NM)

/* ---------------- v2 �㲥Э�飨�԰�����������ٷ� helper ������ ---------------- */
#define BC_VER 2
#define BC_RESOURCE_TARGET 1
#define BC_THREAT 2
#define BC_RESOURCE_HINT  3
#define BC_ALL 255

_Static_assert(C <= 65535, "map must fit in queue");

/* ---------------- �ɵ����� ---------------- */
#ifndef DIST_W
#define DIST_W 2      /* �����ڡ���ӯ�ࡱ���Ȩ�� */
#endif
#ifndef EAGER_E
#define EAGER_E 200   /* �������ڴ�ֵ���Կ�����ԴҲȥ�� */
#endif
#ifndef HUNGRY_E
#define HUNGRY_E 150  /* �������ڴ�ֵ����������/�㲥��������Դ */
#endif
#ifndef AVOID_E
#define AVOID_E 300   /* �������ڴ�ֵ���������ߵ������Ա� */
#endif
#ifndef IDLE_LOW
#define IDLE_LOW 30   /* ������ҿ�������Դ������ʡһ�뿪�� */
#endif
#ifndef STARVE_E
#define STARVE_E 50   /* �������ڴ�ֵ�����Թ㲥������ֻ���������� */
#endif
#ifndef DENS_SCARCE
#define DENS_SCARCE 48   /* densEMA ���ڴ� �� ��Դϡȱ������/�ľ��� */
#endif
#ifndef EXH_DENS
#ifndef EXH_E
#define EXH_E 150      /* ��������ֵ���ľ������������ںܵ� */
#endif
#define EXH_DENS 40    /* densEMA ���ڴ� => ����ƶ�(�ľ�)��ûĿ��ͷ���������̽�� */
#endif
#ifndef DMAX
#define DMAX 99          /* ֻ���Ǿ��� <= DMAX ��Ŀ�꣨�������ܻ��Ͽ������� */
#endif
#ifndef RESERVE_E
#define RESERVE_E 0      /* ���ڴ��������뱣��ģʽ��0 = �رգ� */
#endif
#ifndef RESERVE_D
#define RESERVE_D 2      /* ����ģʽ��ֻ���� d<=��ֵ����Դ */
#endif

typedef struct {
    uint32_t rng;

    uint8_t  wall[C];      /* 0 ��ͨ�� / 1 ǽ / 2 δ֪������ͨ�д����� */
    uint8_t  res[C];       /* �ϴο�������Դ�� */
    uint16_t resSeen[C];   /* �ϴο�����Դ�Ļغ� */
    uint16_t visited[C];   /* �ϴν�����Ұ�Ļغϣ�0 = ��û���� */

    uint8_t  dist[C];      /* BFS ���볡��0xFF δ���� */
    uint16_t queue[C];

    uint16_t prevE, prevCost, prevGain;
    uint8_t  nearIds[16]; uint8_t nearN;   /* �ϻغ������ң�����/ͬ�񣩵��� */

    uint16_t densEMA;      /* ��Ұ��Դ�� ��16 �Ļ���ƽ�� */

    uint8_t claimX[16], claimY[16], claimW[16], claimN;  /* ���غ϶����Ĺ㲥Ŀ�� */
    int8_t  cred[16];      /* ����ÿϯλ���Ŷȣ�Խ��Խ���ţ� */
    uint8_t raidScore[16]; /* �����ҵ��� */

    uint8_t tgtX, tgtY;    /* ��ǰĿ�꣨���ڹ㲥 + ������ */
    uint16_t tgtUntil;
    uint8_t tgtKind;       /* 0 �� / 1 ��Դ / 2 ̽�� */
    int8_t  lastDir;
    int reached;
} Mem;
_Static_assert(sizeof(Mem) <= 1024u*1024u, "per-game memory limit");

static const int DX4[4] = {0, 1, 0, -1};
static const int DY4[4] = {-1, 0, 1, 0};

static int wrp(int a) { a %= NM; if (a < 0) a += NM; return a; }
static int absi(int v) { return v < 0 ? -v : v; }
static int mini(int a, int b) { return a < b ? a : b; }

static int axis_distance(int a, int b) {
    int delta = absi(wrp(a) - b);
    return mini(delta, NM - delta);
}

static unsigned rnd(unsigned *s) {
    *s = (*s) * 1103515245u + 12345u;
    return (*s >> 16) & 0x7fff;
}
static unsigned hash32(unsigned v) {
    v ^= v >> 16; v *= 0x7feb352du;
    v ^= v >> 15; v *= 0x846ca68bu;
    return v ^ (v >> 16);
}

/* ---------------- v2 �㲥��� / ��� ---------------- */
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

/* ---------------- ȫͼ�н� BFS ---------------- */
static void bfs(Mem *m, int sx, int sy) {
    memset(m->dist, 0xFF, sizeof(m->dist));
    int cap = mini(NM, 24);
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
    m->reached = t;
}

/* �ؾ��볡�½����� tgt �߳��ĵ�һ������ */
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

/* �㲥���Ҵ���ȥ/�ɼ���� */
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

/* ============================ ������ ============================ */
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

    /* ---------- 1. �����ϻغϱ��Ӷ� / ������ ---------- */
    {
        int expect = (int)m->prevE - (int)m->prevCost + (int)m->prevGain;
        if (expect > 500) expect = 500;
        if (expect < 0) expect = 0;
        if (E < expect - 1) {
            for (int i = 0; i < m->nearN; i++) {
                int id = m->nearIds[i];
                if (id < 16) m->raidScore[id] = (uint8_t)mini(255, m->raidScore[id] + 2);
            }
        } else if (E > expect + 1) {
            for (int i = 0; i < m->nearN; i++) {
                int id = m->nearIds[i];
                if (id < 16 && m->cred[id] < 100) m->cred[id]++;
            }
        }
    }

    /* ---------- 2. ��֪д�� + �����ƶ� ---------- */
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

    /* ---------- 3. ʶ����Ѽ�������в ---------- */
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

    /* ---------- 4. ���㲥��ֻ�����źţ�����ʱ������ԣ� ---------- */
    m->claimN = 0;
    if (E > STARVE_E) {
        for (int i = 0; i < s->player_count; i++) {
            const VisiblePlayer *p = &s->players[i];
            int type, rcpt, bx, by;
            if (!bc_unpack(p->last_broadcast, &type, &rcpt, &bx, &by)) continue;
            if (rcpt != BC_ALL && rcpt != s->self_id) continue;
            int w = 1 + m->cred[p->id] / 4;      /* Խ���ţ��õ�Խ�� */
            if (type == BC_RESOURCE_TARGET) add_claim(m, bx, by, w);
            /* HINT ֻ��Ŀ��ȷʵ���ܾ�û������ʱ������һ������ѡ�ǽ� res */
            /* ���ѿ�α�����Դ��ʾд����ʵ�۲���䡣 */
            /* THREAT�����ǣ���α�죬�Ҷ��Լ����ã� */
        }
    }

    /* ---------- 5. ������ֵ�������Ŵ� ---------- */
    int atk_target = -1, atk_gain = 0;
    if (E > 6 && round > 1) {
        for (int i = 0; i < s->player_count; i++) {
            const VisiblePlayer *p = &s->players[i];

            if (absi(p->dx) + absi(p->dy) != 1) continue;
            int estB = p->energy_level == 3 ? 320 : (p->energy_level == 2 ? 100 : 30);
            int g = 3 * estB / 10;
            int head = 500 - (E - 6); if (head < 0) head = 0;
            if (g > head) g = head;
            /* Ŀ��վ����Դ�ϴ���ʻ�ɼ���������������ܵ� �� �۰� */
            if (s->tiles[p->dy + 7][p->dx + 7].resource_energy <= 0) g /= 2;
            if (g > atk_gain) { atk_gain = g; atk_target = p->id; }
        }
    }
    int loss_risk = 3 * E / 10;
    /* v3: ֻ��"����"��Ԥ���ɵ� >= 60 ��������Ŀ��Լ 200+ ������ʱ�Ž�����
     * ��ֵ���� 45 ��Ƶ�����·�����ʵ�� robbed 29 -> 377����ֱ�ӱ��̣�
     * �ᵽ 60 �� avgS +39 �غϡ�sdA -31%����Ϊ����"����"�ṩ�˱��������� */
    int attack = (atk_target >= 0) && (atk_gain >= (E <= 50 ? 25 : 60));
    (void)loss_risk;

    /* ---------- 6. �ٲ� ---------- */

    /* P0 ���� */
    if (E <= 6) {
        action.type = (m->res[y * NM + x] > 0) ? ACT_GATHER : ACT_IDLE;
        if (E >= 4 && action.type == ACT_IDLE) {
            int best = 0;
            for (int d = 0; d < 4; ++d) {
                int q = s->tiles[7+DY4[d]][7+DX4[d]].resource_energy;
                if (move_ok(s,d) && q > best) {
                    best = q; action.type = ACT_MOVE; action.direction=(Direction)d;
                }
            }
        }
        goto out;
    }

    /* P1 �������� or �� */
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

    /* P2 ��������Դ���ɼ� / �ȵ�һ�� */
    if (m->res[y * NM + x] > 0) {
        int q = m->res[y * NM + x];
        int do_gather = 1;
        if (E > 501 - q && E > 200 && scarce && threat_dist > 2 && round < MAX_ROUNDS-1) do_gather = 0;
        action.type = do_gather ? ACT_GATHER : ACT_IDLE;
        if (do_gather) m->tgtKind = 1;   /* �㲥�����ڲɼ����� */
        goto out;
    }

    /* P3/P4 ȫͼ BFS + ѡ�� */
    bfs(m, x, y);
    m->tgtKind = 0;

    {
        int best = -1, bestv = 0;
        for (int kidx = 0; kidx < (NM <= 60 ? C : m->reached); ++kidx) {
            int idx = NM <= 60 ? kidx : m->queue[kidx];
            int d = m->dist[idx];
            if (d == 0xFF || d < 1) continue;
            int q = m->res[idx];
            if (q <= 0) continue;
            if (E <= 2 * d + 1) continue;
            if (d > DMAX) continue;                              /* ��Ϊ�˱�����̫Զ */
            if (RESERVE_E > 0 && E < RESERVE_E && d > RESERVE_D) continue;  /* ����������ֻ�Խ��� */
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
                    if (axis_distance(x + p->dx, cx) + axis_distance(y + p->dy, cy) < d)
                        rivals++;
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

    /* P4.5 ����ƶ񤣨�ľ���������û��Ŀ��ͷ������ƶ� -2/�غϣ�����ֻ -1��
     * ʵ���ܰѺľ������Ĵ��� 76 �غ����� ~100��ʤ�� 8.3% -> 50%���� */
    if (E < EXH_E && m->densEMA < EXH_DENS && (NM <= 60 || round > 20 || E < 35)) {
        action.type = ACT_IDLE;
        goto out;
    }

    /* P5 ̽������������ġ�û��������ȫͼ�����˲Ű������ûȥ���� */
    {
        int best = -1, bestd = 1 << 30;
        for (int kidx = 0; kidx < (NM <= 60 ? C : m->reached); ++kidx) {
            int idx = NM <= 60 ? kidx : m->queue[kidx];
            if (m->visited[idx] != 0) continue;
            if (m->dist[idx] == 0xFF) continue;
            if (m->wall[idx] == 1) continue;
            if (m->dist[idx] < bestd) { bestd = m->dist[idx]; best = idx; }
        }
        if (best < 0) {
            long bestsc = -1;
            for (int kidx = 0; kidx < (NM <= 60 ? C : m->reached); ++kidx) {
            int idx = NM <= 60 ? kidx : m->queue[kidx];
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

    /* P6 ���� */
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
    action.broadcast = 0;
    if (action.type == ACT_MOVE && m->tgtKind == 1)
        action.broadcast = pack_broadcast(MSG_RESOURCE_TARGET, BROADCAST_ALL, m->tgtX, m->tgtY);
    else if (action.type == ACT_GATHER)
        action.broadcast = pack_broadcast(MSG_RESOURCE_TARGET, BROADCAST_ALL, x, y);

    /* ---------- 8. ���ˣ����»غϹ��� ---------- */
    {
        int gain = (action.type == ACT_GATHER) ? (int)m->res[y * NM + x] : 0;
        int cost = cost_of((int)action.type);
        if (action.type == ACT_SHARE) cost += 20;
        remember(m, E, cost, gain, nearN, nearIds);
    }
    return action;
}

void cleanup_memory(void *user_memory) { free(user_memory); }
