#include "bot_api.h"
#include <stdlib.h>
#include <string.h>

/*
 * 攻击收益型 Bot：
 *   1. 把 ATTACK 视为核心收益动作（6 费换目标 30% 能量），只打大概率不移动的目标。
 *   2. 按对手 id 记忆侵略性：被谁打过就标记，富时逃离侵略者，穷时主动对拼（劫富济贫）。
 *   3. 站在资源上的固定 Bot 本回合必然不移动（采集/攻击都停留），是精准猎物。
 *   4. 耗尽局停止长途游走（2 费/步），改为原地待机（1 费/回合）并攻击路过者。
 */

#define CELLS (MAP_SIZE * MAP_SIZE)
#ifndef NOISE_SEED
#define NOISE_SEED 0xa5c31e27u
#endif
#define HELP_MSG 0x01010000u
#define COOP_MSG 0x01020003u

#define COST_IDLE 1
#define COST_MOVE 2
#define COST_GATHER 1
#define COST_ATTACK 6

#define AGGR_UNK 0
#define REST_ENERGY 20
#define SCARCITY_AGE 70
#define SWING_WEIGHT_NUM 3
#define SWING_WEIGHT_DEN 10

enum { CELL_UNKNOWN = 0, CELL_FREE = 1, CELL_WALL = 2 };

typedef struct {
    signed char aggr;          /* >0 侵略者, <0 互惠者 */
    signed char stat;          /* 连续静止回合数 */
    unsigned char level;
    short wx, wy;              /* 上次出现的世界坐标 */
    unsigned short seen_round;
} Foe;

typedef struct {
    uint32_t rng;
    unsigned char cell[CELLS];
    unsigned short res[CELLS];
    unsigned short seen[CELLS];
    unsigned char occupancy[CELLS];
    Foe foes[MAX_PLAYERS];
    int prev_energy, prev_round, prev_cost;
    int prev_attack_id;
    int last_dir;
    int lock_index;
    int last_find_round;
    int prev_adj[MAX_PLAYERS];
    int prev_adj_n;
    int previous[CELLS];
    unsigned short dist[CELLS];
    int queue[CELLS];
} BotMemory;

static const int DX[4] = {0, 1, 0, -1};
static const int DY[4] = {-1, 0, 1, 0};

static int wrap_coord(int value) {
    value %= MAP_SIZE;
    return value < 0 ? value + MAP_SIZE : value;
}

static int cell_index(int x, int y) {
    return wrap_coord(y) * MAP_SIZE + wrap_coord(x);
}

static int abs_i(int value) {
    return value < 0 ? -value : value;
}

static int manhattan(int dx, int dy) {
    return abs_i(dx) + abs_i(dy);
}

static uint32_t hash_value(uint32_t value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

static int level_estimate(int level) {
    /* 用档位下界：对拼决策宁可少赚，不打没把握的消耗战 */
    if (level >= 3) return 155;
    if (level == 2) return 55;
    if (level == 1) return 30;
    return 0;
}

static uint32_t broadcast_for_energy(int energy) {
    return energy <= 50 ? HELP_MSG : COOP_MSG;
}

static int adjacent_players(const WorldState *state, int dx, int dy) {
    /* 目标 (dx,dy) 周围的可见机器人数（含自己若相邻） */
    int count = 1; /* 我自己就在其旁边才会攻击 */
    for (int i = 0; i < state->player_count; ++i) {
        int ox = state->players[i].dx;
        int oy = state->players[i].dy;
        if (manhattan(ox - dx, oy - dy) == 1) ++count;
    }
    return count;
}

static void remember_view(BotMemory *memory, const WorldState *state) {
    memset(memory->occupancy, 0, sizeof(memory->occupancy));

    for (int vy = 0; vy < VIEW_SIZE; ++vy) {
        for (int vx = 0; vx < VIEW_SIZE; ++vx) {
            int x = wrap_coord(state->x + vx - VIEW_SIZE / 2);
            int y = wrap_coord(state->y + vy - VIEW_SIZE / 2);
            int index = y * MAP_SIZE + x;
            const Tile *tile = &state->tiles[vy][vx];
            int amount = tile->wall ? 0 : tile->resource_energy;
            if (amount < 0) amount = 0;
            if (amount > 32767) amount = 32767;
            memory->cell[index] = tile->wall ? CELL_WALL : CELL_FREE;
            memory->res[index] = (unsigned short)amount;
            memory->seen[index] = (unsigned short)state->round;
        }
    }

    for (int i = 0; i < state->player_count; ++i) {
        const VisiblePlayer *player = &state->players[i];
        int index = cell_index(state->x + player->dx, state->y + player->dy);
        if (memory->occupancy[index] < 255) ++memory->occupancy[index];
    }

    for (int i = 0; i < state->player_count; ++i) {
        const VisiblePlayer *player = &state->players[i];
        int id = player->id;
        Foe *foe;
        int x, y;
        if (id < 0 || id >= MAX_PLAYERS || id == state->self_id) continue;
        foe = &memory->foes[id];
        x = wrap_coord(state->x + player->dx);
        y = wrap_coord(state->y + player->dy);
        if (foe->seen_round != 0) {
            if (foe->wx == x && foe->wy == y) {
                if (foe->stat < 100) ++foe->stat;
            } else if (foe->stat > 0) {
                --foe->stat;
            }
        }
        foe->wx = (short)x;
        foe->wy = (short)y;
        foe->level = (unsigned char)player->energy_level;
        foe->seen_round = (unsigned short)state->round;
    }
}

static void collect_adjacent(const WorldState *state, int *ids, int *count) {
    *count = 0;
    for (int i = 0; i < state->player_count; ++i) {
        int dx = state->players[i].dx;
        int dy = state->players[i].dy;
        int id = state->players[i].id;
        if (id < 0 || id >= MAX_PLAYERS || id == state->self_id) continue;
        if (manhattan(dx, dy) == 1) ids[(*count)++] = id;
    }
}

static void detect_encounters(BotMemory *memory, const WorldState *state) {
    int cur[MAX_PLAYERS];
    int cur_n = 0;
    int delta;
    int hit = 0;
    int gift = 0;
    if (state->round != memory->prev_round + 1) return;

    delta = state->energy - memory->prev_energy;
    collect_adjacent(state, cur, &cur_n);

    if (memory->prev_cost == COST_ATTACK) {
        /* 对拼/扑空都会使能量低于 -6+收益预期；净亏即视为受击 */
        hit = delta < -3;
    } else if (memory->prev_cost == COST_GATHER) {
        /* 采集收入应覆盖费用，明显下滑说明被偷 */
        hit = delta < -5;
    } else {
        hit = delta < -memory->prev_cost - 5;
        gift = delta > 12 + memory->prev_cost;
    }

    if (hit && memory->prev_energy > 30) {
        for (int i = 0; i < memory->prev_adj_n; ++i) {
            int id = memory->prev_adj[i];
            int shared = 0;
            for (int j = 0; j < cur_n; ++j) if (cur[j] == id) shared = 1;
            if (memory->prev_adj_n == 1 && shared) memory->foes[id].aggr += 4;
            else memory->foes[id].aggr += 2;
            if (memory->foes[id].aggr > 20) memory->foes[id].aggr = 20;
        }
        if (memory->prev_cost == COST_ATTACK &&
            memory->prev_attack_id >= 0 && memory->prev_attack_id < MAX_PLAYERS) {
            memory->foes[memory->prev_attack_id].aggr += 2;
            if (memory->foes[memory->prev_attack_id].aggr > 20)
                memory->foes[memory->prev_attack_id].aggr = 20;
        }
    } else if (gift) {
        for (int i = 0; i < memory->prev_adj_n; ++i) {
            int id = memory->prev_adj[i];
            memory->foes[id].aggr -= 2;
            if (memory->foes[id].aggr < -10) memory->foes[id].aggr = -10;
        }
    } else {
        /* 无异常：相邻者是和平方的证据 */
        for (int i = 0; i < memory->prev_adj_n; ++i) {
            int id = memory->prev_adj[i];
            if (memory->foes[id].aggr > -10) --memory->foes[id].aggr;
        }
    }

    memory->prev_adj_n = 0;
    for (int i = 0; i < cur_n; ++i) memory->prev_adj[memory->prev_adj_n++] = cur[i];
}

static void build_distances(BotMemory *memory, const WorldState *state) {
    int head = 0;
    int tail = 0;
    int start = cell_index(state->x, state->y);
    memset(memory->previous, 0xff, sizeof(memory->previous));
    memory->previous[start] = start;
    memory->dist[start] = 0;
    memory->queue[tail++] = start;

    while (head < tail) {
        int current = memory->queue[head++];
        int x = current % MAP_SIZE;
        int y = current / MAP_SIZE;
        for (int direction = 0; direction < 4; ++direction) {
            int nx = wrap_coord(x + DX[direction]);
            int ny = wrap_coord(y + DY[direction]);
            int next = ny * MAP_SIZE + nx;
            if (memory->previous[next] != -1 ||
                memory->cell[next] == CELL_WALL) continue;
            memory->previous[next] = current;
            memory->dist[next] = (unsigned short)(memory->dist[current] + 1);
            memory->queue[tail++] = next;
        }
    }
}

static Action make_action(ActionType type, Direction direction, int target,
                          const WorldState *state) {
    Action action;
    action.type = type;
    action.direction = direction;
    action.target_id = target;
    action.broadcast = broadcast_for_energy(state->energy);
    return action;
}

static Action waiting_action(const WorldState *state) {
    return make_action(ACT_IDLE, DIR_UP, -1, state);
}

static Action path_action(BotMemory *memory, const WorldState *state, int goal) {
    Action action = waiting_action(state);
    int start = cell_index(state->x, state->y);
    int current = goal;
    int guard = 0;
    int x, y;

    if (goal < 0 || goal >= CELLS || goal == start ||
        memory->previous[goal] == -1 || state->energy <= COST_MOVE)
        return action;
    while (current != start && memory->previous[current] != start &&
           guard++ < CELLS) {
        current = memory->previous[current];
        if (current < 0) return action;
    }
    if (current == start || current < 0 || memory->previous[current] != start)
        return action;

    x = current % MAP_SIZE;
    y = current / MAP_SIZE;
    if (x == state->x && y == wrap_coord(state->y - 1))
        action.direction = DIR_UP;
    else if (x == wrap_coord(state->x + 1) && y == state->y)
        action.direction = DIR_RIGHT;
    else if (x == state->x && y == wrap_coord(state->y + 1))
        action.direction = DIR_DOWN;
    else if (x == wrap_coord(state->x - 1) && y == state->y)
        action.direction = DIR_LEFT;
    else
        return action;

    action.type = ACT_MOVE;
    memory->last_dir = (int)action.direction;
    return action;
}

/* ---------- 攻击评估 ---------- */

typedef struct {
    double ev;       /* 期望自身能量变化 */
    double swing;    /* 期望相对对手的净摆动 */
    int id;
} AttackEval;

static AttackEval evaluate_attack(BotMemory *memory, const WorldState *state,
                                  const VisiblePlayer *player) {
    AttackEval result;
    int estimate = level_estimate(player->energy_level);
    int n_hat = adjacent_players(state, player->dx, player->dy);
    double p;          /* 对手本回合攻击我的概率 */
    double stay;       /* 对手不移动的概率 */
    double base = 0.3 * estimate - COST_ATTACK;
    double mutual = 0.3 * (estimate - state->energy) - COST_ATTACK;
    double ev, swing;
    int tile_res = state->tiles[player->dy + VIEW_SIZE / 2]
                             [player->dx + VIEW_SIZE / 2].resource_energy;
    const Foe *foe = &memory->foes[player->id];

    if (foe->aggr > AGGR_UNK) p = 1.0 / n_hat;
    else if (foe->aggr < AGGR_UNK) p = 0.0;
    else p = 0.35 / n_hat;

    if (tile_res > 0) stay = 1.0;
    else if (foe->aggr > AGGR_UNK) stay = 1.0;
    else if (foe->stat >= 2) stay = 0.75;
    else stay = 0.35;

    ev = stay * ((1.0 - p) * base + p * mutual) + (1.0 - stay) * (-COST_ATTACK);
    swing = stay * ((1.0 - p) * (0.6 * estimate - COST_ATTACK) +
                    p * 0.6 * (estimate - state->energy)) +
            (1.0 - stay) * (-COST_ATTACK);
    result.ev = ev + (double)SWING_WEIGHT_NUM / SWING_WEIGHT_DEN * swing;
    result.swing = swing;
    result.id = player->id;
    return result;
}

static double threat_probability_ex(const BotMemory *memory,
                                    const WorldState *state) {
    double miss_all = 1.0;
    for (int i = 0; i < state->player_count; ++i) {
        const VisiblePlayer *player = &state->players[i];
        int id = player->id;
        double p;
        int n_hat;
        if (id < 0 || id >= MAX_PLAYERS || id == state->self_id) continue;
        if (manhattan(player->dx, player->dy) != 1) continue;
        /* 只有确认过的侵略者才触发避险；陌生 Bot 不改变导航 */
        if (memory->foes[id].aggr <= AGGR_UNK) continue;
        n_hat = adjacent_players(state, player->dx, player->dy);
        p = 1.0 / n_hat;
        miss_all *= (1.0 - p);
    }
    return 1.0 - miss_all;
}

static Action flee_action(BotMemory *memory, const WorldState *state) {
    Action action = waiting_action(state);
    int best_direction = -1;
    double best_score = -1e18;

    if (state->energy <= COST_MOVE) return action;
    for (int direction = 0; direction < 4; ++direction) {
        int row = VIEW_SIZE / 2 + DY[direction];
        int col = VIEW_SIZE / 2 + DX[direction];
        double score = 0.0;
        if (state->tiles[row][col].wall) continue;
        for (int i = 0; i < state->player_count; ++i) {
            const VisiblePlayer *player = &state->players[i];
            int id = player->id;
            int nx, ny;
            if (id < 0 || id >= MAX_PLAYERS || id == state->self_id) continue;
            if (memory->foes[id].aggr < AGGR_UNK) continue;
            nx = player->dx - DX[direction];
            ny = player->dy - DY[direction];
            score += manhattan(nx, ny) * (memory->foes[id].aggr > AGGR_UNK ? 12 : 4);
        }
        score += (double)(hash_value(memory->rng + (uint32_t)direction) & 31u);
        if (score > best_score) {
            best_score = score;
            best_direction = direction;
        }
    }
    if (best_direction >= 0) {
        action.type = ACT_MOVE;
        action.direction = (Direction)best_direction;
        memory->last_dir = best_direction;
    }
    return action;
}

static int best_resource(BotMemory *memory, const WorldState *state) {
    double best_score = 0.0;
    int best = -1;
    for (int index = 0; index < CELLS; ++index) {
        int amount = memory->res[index];
        int distance, age, effective;
        double score;
        if (amount <= 0 || memory->previous[index] == -1) continue;
        distance = memory->dist[index];
        if (distance == 0) continue;
        if (state->energy <= 2 * distance + 1) continue;

        age = state->round - (int)memory->seen[index];
        if (age < 0) age = 0;
        /* 尾声阶段不再相信旧情报，避免追逐早已被采走的资源 */
        if (state->round > 300 && age > 50) continue;
        effective = (int)((long long)amount * 1000 / (1000 + 4 * age));
        if (age == 0 && memory->occupancy[index] > 0)
            effective /= 1 + (int)memory->occupancy[index];
        if (effective <= 0) continue;

        if (state->energy < 100) {
            score = (double)effective * 8192.0 / (distance + 1) -
                    (double)distance * 128.0;
        } else {
            int net = effective - 2 * distance - 1;
            if (net <= 0) continue;
            score = (double)net * 8192.0 / (distance + 2);
        }
        if (memory->lock_index == index) score += score / 5;
        if (best < 0 || score > best_score) {
            best_score = score;
            best = index;
        }
    }
    return best;
}

static int best_exploration(BotMemory *memory, const WorldState *state) {
    double best_score = -1e18;
    int best = -1;
    for (int index = 0; index < CELLS; ++index) {
        int distance, age;
        double score;
        uint32_t noise;
        if (memory->previous[index] == -1 ||
            memory->cell[index] == CELL_WALL) continue;
        distance = memory->dist[index];
        if (distance == 0) continue;
        if (state->energy <= 2 * distance + 4) continue;

        age = memory->seen[index] == 0 ? state->round + 64 :
              state->round - (int)memory->seen[index];
        if (age < 0) age = 0;
        if (age > 1000) age = 1000;
        if (age == 0) continue;

        noise = hash_value((uint32_t)index * 0x9e3779b1u ^ memory->rng);
        score = (double)age * 2048.0 / (distance + 4) - (double)distance * 4.0;
        score += (double)(noise & 2047u);
        if (memory->last_dir >= 0) {
            int rx = (index % MAP_SIZE) - state->x;
            int ry = (index / MAP_SIZE) - state->y;
            if (rx > MAP_SIZE / 2) rx -= MAP_SIZE;
            if (rx < -MAP_SIZE / 2) rx += MAP_SIZE;
            if (ry > MAP_SIZE / 2) ry -= MAP_SIZE;
            if (ry < -MAP_SIZE / 2) ry += MAP_SIZE;
            score += (double)(rx * DX[memory->last_dir] +
                              ry * DY[memory->last_dir]) * 96.0;
        }
        if (memory->lock_index == index) score += score / 10;
        if (best < 0 || score > best_score) {
            best_score = score;
            best = index;
        }
    }
    return best;
}

static Action commit_round(BotMemory *memory, const WorldState *state,
                           Action action, int cost) {
    memory->prev_cost = cost;
    memory->prev_energy = state->energy;
    memory->prev_round = state->round;
    memory->prev_attack_id = action.type == ACT_ATTACK ? action.target_id : -1;
    return action;
}

static Action fallback_move(BotMemory *memory, const WorldState *state) {
    Action action = waiting_action(state);
    int best_direction = -1;
    int best_score = -1000000;
    if (state->energy <= COST_MOVE) return action;

    for (int direction = 0; direction < 4; ++direction) {
        int row = VIEW_SIZE / 2 + DY[direction];
        int col = VIEW_SIZE / 2 + DX[direction];
        int score;
        if (state->tiles[row][col].wall) continue;
        score = state->tiles[row][col].resource_energy * 100;
        score += (int)(hash_value(memory->rng + (uint32_t)direction) & 15u);
        if (score > best_score) {
            best_score = score;
            best_direction = direction;
        }
    }
    if (best_direction >= 0) {
        action.type = ACT_MOVE;
        action.direction = (Direction)best_direction;
        memory->last_dir = best_direction;
    }
    return action;
}

/* 尾声跟住互惠者：能量 ≤50 且广播 HELP 时，对方每 12 回合赠 20 能量 */
static int generous_goal(BotMemory *memory, const WorldState *state) {
    int best_player = -1;
    int best_distance = 99;
    for (int i = 0; i < state->player_count; ++i) {
        const VisiblePlayer *player = &state->players[i];
        int id = player->id;
        int distance;
        if (id < 0 || id >= MAX_PLAYERS || id == state->self_id) continue;
        if (id < 11 && memory->foes[id].aggr >= 0) continue;
        distance = manhattan(player->dx, player->dy);
        if (distance > 0 && distance < best_distance) {
            best_distance = distance;
            best_player = i;
        }
    }
    if (best_player < 0 || best_distance > 8) return -1;

    /* 已经相邻就原地等待 */
    if (best_distance == 1) return -2;

    /* 否则走向其相邻格 */
    {
        const VisiblePlayer *player = &state->players[best_player];
        int wx = wrap_coord(state->x + player->dx);
        int wy = wrap_coord(state->y + player->dy);
        int best_cell = -1;
        int best_cost = 1 << 30;
        for (int direction = 0; direction < 4; ++direction) {
            int nx = wrap_coord(wx + DX[direction]);
            int ny = wrap_coord(wy + DY[direction]);
            int index = ny * MAP_SIZE + nx;
            int cost;
            if (memory->cell[index] == CELL_WALL) continue;
            if (memory->previous[index] == -1) continue;
            cost = memory->dist[index];
            if (cost > 0 && cost < best_cost) {
                best_cost = cost;
                best_cell = index;
            }
        }
        return best_cell;
    }
}

Action execute_strategy(const WorldState *state, void **user_memory) {
    BotMemory *memory;
    AttackEval best_attack;
    Action action;
    double best_u, gather_u, flee_u, idle_u, p_any;
    int on_tile, goal, has_attack;
    int used_cost = COST_IDLE;

    if (!state || !user_memory) return idle_action();
    if (!*user_memory) {
        *user_memory = calloc(1, sizeof(BotMemory));
        if (!*user_memory) return idle_action();
        memory = (BotMemory *)*user_memory;
        memory->rng = state->bot_seed ^ NOISE_SEED;
        memory->last_dir = -1;
        memory->lock_index = -1;
        memory->last_find_round = state->round;
        memory->prev_energy = state->energy;
        memory->prev_round = state->round;
        memory->prev_attack_id = -1;
    }
    memory = (BotMemory *)*user_memory;

    detect_encounters(memory, state);
    remember_view(memory, state);

    on_tile = state->tiles[VIEW_SIZE / 2][VIEW_SIZE / 2].resource_energy;
    if (on_tile > 0) {
        memory->last_find_round = state->round;
    } else {
        for (int vy = 0; vy < VIEW_SIZE; ++vy) {
            for (int vx = 0; vx < VIEW_SIZE; ++vx) {
                if (state->tiles[vy][vx].resource_energy > 0) {
                    memory->last_find_round = state->round;
                    vy = VIEW_SIZE;
                    break;
                }
            }
        }
    }

    /* ---- 紧急：付不起任何费用时只求活 ---- */
    if (state->energy <= COST_IDLE)
        return commit_round(memory, state, waiting_action(state), COST_IDLE);
    if (state->energy <= COST_GATHER)
        return commit_round(memory, state, waiting_action(state), COST_IDLE);

    /* ---- 攻击候选 ---- */
    best_attack.ev = -1e18;
    best_attack.id = -1;
    has_attack = 0;
    if (state->energy > COST_ATTACK) {
        for (int i = 0; i < state->player_count; ++i) {
            const VisiblePlayer *player = &state->players[i];
            AttackEval eval;
            if (player->id < 0 || player->id >= MAX_PLAYERS ||
                player->id == state->self_id) continue;
            if (manhattan(player->dx, player->dy) != 1) continue;
            eval = evaluate_attack(memory, state, player);
            if (!has_attack || eval.ev > best_attack.ev) {
                best_attack = eval;
                has_attack = 1;
            }
        }
    }

    p_any = threat_probability_ex(memory, state);

    /* ---- 静止动作期望 ---- */
    {
        double delta_g = (double)((state->energy - COST_GATHER + on_tile < 500 ?
                                   state->energy - COST_GATHER + on_tile : 500) -
                                  state->energy);
        double loss = p_any * 0.3 * (state->energy - 1);
        gather_u = delta_g - 1.3 * loss;
        idle_u = -1.0 - 1.3 * loss;
        flee_u = -2.0 + 0.3 * loss;
    }

    best_u = idle_u;
    action = waiting_action(state);
    used_cost = COST_IDLE;

    if (has_attack && best_attack.ev > best_u) {
        best_u = best_attack.ev;
        action = make_action(ACT_ATTACK, DIR_UP, best_attack.id, state);
        used_cost = COST_ATTACK;
    }
    if (gather_u > best_u && state->energy > COST_GATHER) {
        best_u = gather_u;
        action = make_action(ACT_GATHER, DIR_UP, -1, state);
        used_cost = COST_GATHER;
    }
    if (flee_u > best_u && state->energy > COST_MOVE) {
        best_u = flee_u;
        action = flee_action(memory, state);
        used_cost = action.type == ACT_MOVE ? COST_MOVE : COST_IDLE;
    }

    /* 选了攻击/采集/逃跑就直接执行 */
    if (action.type == ACT_ATTACK || action.type == ACT_GATHER ||
        action.type == ACT_MOVE)
        return commit_round(memory, state, action, used_cost);

    /* ---- 导航：先找资源（低能量也要走过去采），再扫描 / 待机 ---- */
    build_distances(memory, state);

    goal = best_resource(memory, state);
    if (goal >= 0) {
        memory->lock_index = goal;
        action = path_action(memory, state, goal);
        if (action.type == ACT_MOVE)
            return commit_round(memory, state, action, COST_MOVE);
    }

    if (on_tile > 0)
        return commit_round(memory, state,
                            make_action(ACT_GATHER, DIR_UP, -1, state),
                            COST_GATHER);

    if (state->energy <= REST_ENERGY)
        return commit_round(memory, state, waiting_action(state), COST_IDLE);

    /* 尾声地图已采空：原地待机保存体力与累计值；低能量时贴住互惠者领赠能 */
    if (state->round > 300 &&
        state->round - memory->last_find_round > SCARCITY_AGE) {
        if (state->energy <= 50) {
            int goal = generous_goal(memory, state);
            if (goal == -2)
                return commit_round(memory, state, waiting_action(state),
                                    COST_IDLE);
            if (goal >= 0) {
                action = path_action(memory, state, goal);
                if (action.type == ACT_MOVE)
                    return commit_round(memory, state, action, COST_MOVE);
            }
        }
        return commit_round(memory, state, waiting_action(state), COST_IDLE);
    }

    goal = best_exploration(memory, state);
    if (goal >= 0) {
        memory->lock_index = goal;
        action = path_action(memory, state, goal);
        if (action.type == ACT_MOVE)
            return commit_round(memory, state, action, COST_MOVE);
    }
    action = fallback_move(memory, state);
    return commit_round(memory, state, action,
                        action.type == ACT_MOVE ? COST_MOVE : COST_IDLE);
}

void cleanup_memory(void *user_memory) {
    free(user_memory);
}
