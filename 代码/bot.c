/* Independent resource-competition strategy, revision 5G. Independent strategy with coordinated-attack escape guard.
 * Bounded BFS, age-discounted resource memory, observed opponent motion,
 * risk-adjusted resource ranking, threat avoidance, and public broadcasts. */
#include "bot_api.h"
#include <stdlib.h>
#include <string.h>

#define NM MAP_SIZE
#define V  VIEW_SIZE
#define C  (NM * NM)

#define BC_VER 2
#define BC_RESOURCE_TARGET 1
#define BC_THREAT 2
#define BC_RESOURCE_HINT  3
#define BC_ALL 255

_Static_assert(C <= 65535, "map must fit in queue");

#ifndef DIST_W
#define DIST_W 2
#endif
#ifndef EAGER_E
#define EAGER_E 200
#endif
#ifndef AVOID_E
#define AVOID_E 300
#endif
#ifndef IDLE_LOW
#define IDLE_LOW 30
#endif
#ifndef STARVE_E
#define STARVE_E 50
#endif
#ifndef DENS_SCARCE
#define DENS_SCARCE 48
#endif
#ifndef EXH_DENS
#ifndef EXH_E
#define EXH_E 150
#endif
#define EXH_DENS 40
#endif
#ifndef DMAX
#define DMAX 99
#endif
#ifndef RESERVE_E
#define RESERVE_E 0
#endif
#ifndef RESERVE_D
#define RESERVE_D 2
#endif

/* Persistent memory belongs exclusively to the current game. */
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
    uint32_t exposure, spawns;
    uint16_t explored;
    uint16_t opponent_mask;
    uint8_t opponent_count;
    uint8_t initial_count;

    uint8_t claimX[16], claimY[16], claimW[16], claimN;
    int8_t  cred[16];
    uint8_t raidScore[16];

    uint8_t tgtX, tgtY;
    uint16_t tgtUntil;
    uint8_t tgtKind;
    int8_t  lastDir;
    int reached;
    uint16_t foeSeen[MAX_PLAYERS];
    uint8_t foeX[MAX_PLAYERS], foeY[MAX_PLAYERS];
    int8_t foeDX[MAX_PLAYERS], foeDY[MAX_PLAYERS];
    uint8_t foeStill[MAX_PLAYERS];
    uint8_t hostile[MAX_PLAYERS];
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

static int signed_delta(int a, int b) {
    int d = a - b;
    if (d > NM/2) d -= NM;
    if (d < -NM/2) d += NM;
    return d;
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

/* Bounded breadth-first search over the toroidal map. */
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

/* Recover a legal cardinal step from the distance field. */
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
    /* Never advertise a stale target following an emergency action. */
    m->tgtKind = 0;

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

/* Refresh visible tiles, including disappearance of harvested resources. */
    /* Loss below the known action cost is evidence of external attack. */
    if (round>1 && E < (int)m->prevE - m->prevCost - 2) {
        for (int i=0;i<m->nearN;i++) {
            int id=m->nearIds[i];
            int inc=m->nearN==1?5:2;
            m->hostile[id]=(uint8_t)mini(24,m->hostile[id]+inc);
        }
    }
    int vres = 0;
    for (int dy = -7; dy <= 7; dy++) {
        for (int dx = -7; dx <= 7; dx++) {
            int idx = wrp(y + dy) * NM + wrp(x + dx);
            const Tile *t = &s->tiles[dy + 7][dx + 7];
            m->wall[idx] = t->wall ? 1 : 0;
            int r = t->wall ? 0 : t->resource_energy;
            if (!m->visited[idx]) {
                m->explored++;

            } else if (m->visited[idx]==round-1 && !t->wall && !m->res[idx]) {
                m->exposure++;
                if (r>0) m->spawns++;
            }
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
    if (round==1) m->initial_count=(uint8_t)vres;
    /* Infer regeneration only from consecutive, directly observed empty cells. */
    int finite = !m->spawns && (m->exposure>=11000 ||
                     (m->initial_count<=3 && round<=60));
    /* Observed distinct players proxy for competition; no hidden state is used. */
    for (int j=0;j<s->player_count;j++) {
        unsigned bit=1u<<s->players[j].id;
        if (!(m->opponent_mask&bit)) {
            m->opponent_mask=(uint16_t)(m->opponent_mask|bit);
            m->opponent_count++;
        }
    }
    int crowded=m->opponent_count>=4;
    int poor = finite || (m->densEMA<40 && m->exposure>=6000 &&
                         m->spawns*6000u<m->exposure);
    if (crowded && finite) { poor=0; finite=0; }

    int adjN = 0, nearN = 0;
    uint8_t nearIds[16];
    int threat_dist = 99;
    int rich_adj = 0;

    for (int i = 0; i < s->player_count; i++) {
        const VisiblePlayer *p = &s->players[i];
        int d = absi(p->dx) + absi(p->dy);
        int id = p->id, fx = wrp(x + p->dx), fy = wrp(y + p->dy);
        int mx = 0, my = 0;
        if (m->foeSeen[id] && m->foeSeen[id] == round - 1) {
            mx = signed_delta(fx, m->foeX[id]);
            my = signed_delta(fy, m->foeY[id]);
            if (mx == 0 && my == 0) m->foeStill[id] = (uint8_t)mini(20, m->foeStill[id]+1);
            else m->foeStill[id] = 0;
        } else m->foeStill[id] = 0;
        m->foeDX[id] = (int8_t)mx;
        m->foeDY[id] = (int8_t)my;
        m->foeX[id] = (uint8_t)fx;
        m->foeY[id] = (uint8_t)fy;
        m->foeSeen[id] = (uint16_t)round;
        if (d <= 1) { nearIds[nearN++] = (uint8_t)p->id; }
        if (d == 1) {
            adjN++;
            if (p->energy_level >= 2) rich_adj = 1;
        }
        if (p->energy_level >= 2 && d < threat_dist) {
            threat_dist = d;
        }
    }

    m->claimN = 0;
    if (E > STARVE_E) {
        for (int i = 0; i < s->player_count; i++) {
            const VisiblePlayer *p = &s->players[i];
            int type, rcpt, bx, by;
            if (!bc_unpack(p->last_broadcast, &type, &rcpt, &bx, &by)) continue;
            if (rcpt != BC_ALL && rcpt != s->self_id) continue;
            int w = 1 + m->cred[p->id] / 4;
            if (type == BC_RESOURCE_TARGET) add_claim(m, bx, by, w);

        }
    }

/* Estimate expected loot, accounting for movement of the target. */
    int atk_target = -1, atk_gain = 0;
    if (E > 6 && round > 1) {
        for (int i = 0; i < s->player_count; i++) {
            const VisiblePlayer *p = &s->players[i];

            if (absi(p->dx) + absi(p->dy) != 1) continue;
            int estB = p->energy_level == 3 ? 320 : (p->energy_level == 2 ? 100 : 30);
            int g = 3 * estB / 10;
            int head = 500 - (E - 6); if (head < 0) head = 0;
            if (g > head) g = head;

            if (s->tiles[p->dy + 7][p->dx + 7].resource_energy <= 0) {
                if (m->foeStill[p->id] >= 2) g = 3*g/4;
                else g /= 2;
            }
            if (g > atk_gain) { atk_gain = g; atk_target = p->id; }
        }
    }
    int attack = (atk_target >= 0) && (atk_gain >= (E <= 50 ? 25 : 60));
    if (finite && E<130 && atk_target>=0 &&
        m->foeStill[atk_target]>=2 && atk_gain>=12 &&
        atk_gain-5>m->res[y*NM+x]) attack=1;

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

    /* Escape coordinated pressure before the attack phase, if a safer move exists. */
    if (adjN>0 && E>=20) {
        int attackers=0, hostile=0, q=m->res[y*NM+x];
        int danger[5]={0};
        for(int j=0;j<s->player_count;j++) {
            const VisiblePlayer *p=&s->players[j];
            int id=p->id, curr=absi(p->dx)+absi(p->dy);
            if(p->energy_level<2 && m->hostile[id]<5)continue;
            if(curr==1){attackers++;if(m->hostile[id]>=5)hostile++;}
            int weight=8+2*m->hostile[id]+(p->energy_level==3?6:0);
            for(int d=0;d<5;d++) {
                int tx=d==4?0:DX4[d], ty=d==4?0:DY4[d];
                int nd=absi(p->dx-tx)+absi(p->dy-ty);
                int pd=absi(p->dx+m->foeDX[id]-tx)+absi(p->dy+m->foeDY[id]-ty);
                if(nd==1) danger[d]+=3*weight;
                else if(nd==0) danger[d]+=weight;
                if(pd<=1) danger[d]+=weight;
                else if(pd==2) danger[d]+=weight/3;
            }
        }
        int trigger=attackers>=2 || hostile>0;
        int best=-1, bs=100000;
        if(trigger && (q<25 || attackers>=2 || hostile>0) &&
           (!attack || atk_gain< E/3+q+8 || attackers>=2)) {
            for(int d=0;d<4;d++) {
                if(!move_ok(s,d))continue;
                int r=s->tiles[7+DY4[d]][7+DX4[d]].resource_energy;
                int sc=4*danger[d]-mini(30,r);
                if(sc<bs){bs=sc;best=d;}
            }
            if(best>=0 && danger[best]+12<danger[4]) {
                action.type=ACT_MOVE; action.direction=(Direction)best;
                m->lastDir=best; goto out;
            }
        }
    }
    if (adjN > 0) {
        if (attack) {
            action.type = ACT_ATTACK;
            action.target_id = atk_target;
            goto out;
        }
        if (E >= 170 && rich_adj) {
            int bd = -1, bdist = -1;
            for (int dd = 0; dd < 4; dd++) {
                if (!move_ok(s, dd)) continue;
                int nd = 99;
                    for (int j=0;j<s->player_count;j++) {
                        const VisiblePlayer *p=&s->players[j];
                        if (p->energy_level < 2) continue;
                        nd=mini(nd,absi(p->dx-DX4[dd])+absi(p->dy-DY4[dd]));
                    }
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

    if (m->res[y * NM + x] > 0) {
        int q = m->res[y * NM + x];
        int do_gather = 1;
        if (E > 501 - q && E > 200 && scarce && threat_dist > 2 && round < MAX_ROUNDS-1 && s->player_count == 0) do_gather = 0;
        action.type = do_gather ? ACT_GATHER : ACT_IDLE;
        if (do_gather) {
            m->tgtKind = 1;
        }
        goto out;
    }

/* Rank reachable resources by expected energy gain per unit of travel. */
    bfs(m, x, y);
    m->tgtKind = 0;

    {
        int best = -1, bestv = 0;
        int count=0;
        uint16_t nodes[C]; int32_t values[C]; int16_t effective[C];
        for (int kidx = 0; kidx < (NM <= 60 ? C : m->reached); ++kidx) {
            int idx = NM <= 60 ? kidx : m->queue[kidx];
            int d = m->dist[idx];
            if (d == 0xFF || d < 1) continue;
            int q = m->res[idx];
            if (q <= 0) continue;
            if (E <= 2 * d + 1 || d > MAX_ROUNDS - round) continue;
            if (d > DMAX) continue;
            if (RESERVE_E > 0 && E < RESERVE_E && d > RESERVE_D) continue;
            int age = round - (int)m->resSeen[idx];
            if (age < 0) age = 0;
            if (age > 250) continue;
            q = q * 1000 / (1000 + 4 * age);
            if (q <= 0) continue;

            int e_arr = E - 2 * d; if (e_arr < 1) e_arr = 1;
            int head = 500 - (e_arr - 1); if (head < 0) head = 0;
            int gain = mini(q, head);

            int cx = idx % NM, cy = idx / NM;
            /* Predict an opponent's one-step motion, without treating public claims as facts. */
            int risk = 0;
            for (int i=0; i<s->player_count; i++) {
                const VisiblePlayer *p = &s->players[i];
                int id = p->id;
                int curr = axis_distance(x+p->dx, cx)+axis_distance(y+p->dy, cy);
                int ahead = axis_distance(x+p->dx+m->foeDX[id], cx)+axis_distance(y+p->dy+m->foeDY[id], cy);
                if (curr == 0) risk += 160;
                else if (curr < d) risk += (ahead <= curr ? 65 : 28);
                else if (curr == d && ahead < curr) risk += 35;
                if (E >= 170 && p->energy_level >= 2 && curr <= 1) risk += 14;

            }
            int eff = (gain*100)/(100+risk) - mini(5,claim_weight(m,cx,cy));

            long surplus = (long)eff - (long)d * DIST_W;
            if (poor && eff<=d && E>=15) continue;
            if (surplus <= 0 && E >= EAGER_E) continue;
            int v = (int)(surplus * 1000 / (d + 1));
            if (E<=460 && d<=12 && eff>0) {
                nodes[count]=(uint16_t)idx; values[count]=v;
                effective[count++]=(int16_t)eff;
            }
            if (best < 0 || v > bestv) { bestv = v; best = idx; }
        }
        /* Compare greedy single-stop and two-stop expected net gain rates. */
        if (count>=2 && bestv>0) {
            int bs=bestv, maxd=E<60?5:8;
            for(int i=0;i<count;i++) {
                int k=nodes[i], d=m->dist[k], v=values[i];
                if (v*3<bestv || v<=0) continue;
                int follow=0;
                for(int j=0;j<count;j++) {
                    if(i==j)continue;
                    int z=nodes[j];
                    int dd=axis_distance(k%NM,z%NM)+axis_distance(k/NM,z/NM);
                    if(dd>maxd || dd<1 || d+dd+2>MAX_ROUNDS-round)continue;
                    /* Discount the second stop for uncertainty, and respect capacity. */
                    int g=effective[i]+effective[j]*85/100;
                    g=mini(g,500-E+2*(d+dd)+2);
                    int next=1000*(g-2*(d+dd))/(d+dd+2);
                    if(next>follow)follow=next;
                }
                int score=follow>v?follow:v;
                if(score>bs){bs=score;best=k;}
            }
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

    if (round>=MAX_ROUNDS-2) goto out;
    /* Sparse maps: choose a reachable observation frontier, not a blind walk. */
    if (poor && m->densEMA<EXH_DENS) {
        if (E<=10 || (finite && m->explored>=C)) goto out;
        if (E>=MAX_ROUNDS-round+1) goto out;
        uint16_t prefix[NM+15][NM+15] = {{0}};
        for (int yy=0; yy<NM+14; yy++) {
            unsigned row=0;
            for (int xx=0; xx<NM+14; xx++) {
                int k=wrp(yy-7)*NM+wrp(xx-7);
                row += m->visited[k]==0;
                prefix[yy+1][xx+1]=(uint16_t)(prefix[yy][xx+1]+row);
            }
        }
        int best=-1, bestscore=0;
        int limit=mini(12,(E-5)/2);
        limit=mini(limit,MAX_ROUNDS-round-1);
        for (int i=1;i<m->reached;i++) {
            int k=m->queue[i], d=m->dist[k];
            if (d>limit) break;
            int cx=k%NM, cy=k/NM;
            int unseen=prefix[cy+15][cx+15]-prefix[cy][cx+15]
                      -prefix[cy+15][cx]+prefix[cy][cx];
            if (unseen<3) continue;
            int sc=100*unseen/(d+1);
            if (m->lastDir>=0) {
                int rx=signed_delta(cx,x), ry=signed_delta(cy,y);
                sc+=3*(rx*DX4[m->lastDir]+ry*DY4[m->lastDir]);
            }
            for (int j=0;j<s->player_count;j++) {
                const VisiblePlayer *p=&s->players[j];
                int ad=axis_distance(x+p->dx,cx)+axis_distance(y+p->dy,cy);
                if (ad<=2 && p->energy_level>=2) sc-=100;
            }
            if(sc>bestscore){bestscore=sc;best=k;}
        }
        if (best>=0) {
            int dir=step_toward(m,best,x,y);
            if (dir>=0) {
                action.type=ACT_MOVE; action.direction=(Direction)dir;
                m->lastDir=dir; m->tgtKind=2; goto out;
            }
        }
        if (finite || E<EXH_E) goto out;
    }
    if (E < EXH_E && m->densEMA < EXH_DENS
        && (NM <= 60 || round > 20 || E < 35)) {
        action.type = ACT_IDLE;
        goto out;
    }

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

/* Broadcast only through the course protocol. */
out:
    action.broadcast = 0;
    if (action.type == ACT_MOVE && m->tgtKind == 1)
        action.broadcast = pack_broadcast(MSG_RESOURCE_TARGET, BROADCAST_ALL, m->tgtX, m->tgtY);
    else if (action.type == ACT_GATHER)
        action.broadcast = pack_broadcast(MSG_RESOURCE_TARGET, BROADCAST_ALL, x, y);

    {
        int gain = (action.type == ACT_GATHER) ? (int)m->res[y * NM + x] : 0;
        int cost = cost_of((int)action.type);
        if (action.type == ACT_SHARE) cost += 20;
        remember(m, E, cost, gain, nearN, nearIds);
    }
    return action;
}

void cleanup_memory(void *user_memory) { free(user_memory); }
