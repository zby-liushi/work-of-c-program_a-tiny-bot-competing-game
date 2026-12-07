#include "bot_api.h"
#include <stdlib.h>
#include <string.h>

#define CELLS (MAP_SIZE * MAP_SIZE)
#define UNKNOWN_CELL 0
#define FREE_CELL 1
#define WALL_CELL 2
#define TARGET_NONE 0
#define TARGET_RESOURCE 1
#define TARGET_EXPLORE 2
#define BROADCAST_HELP 0x01010000u
#define BROADCAST_COOP 0x01020003u
#define REST_ENERGY 20
#define RESOURCE_AGE_DECAY 4
#define EXPLORATION_NOISE 2047
#define DIRECTION_BONUS 96

typedef struct {
    uint32_t rng;
    unsigned char cell_state[CELLS];
    short resource[CELLS];
    unsigned short seen_round[CELLS];
    unsigned char occupancy[CELLS];
    int previous[CELLS];
    unsigned short distance[CELLS];
    int queue[CELLS];
    int target_index;
    int target_kind;
    int last_direction;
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

static uint32_t hash_value(uint32_t value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

static uint32_t broadcast_for_energy(int energy) {
    return energy <= 50 ? BROADCAST_HELP : BROADCAST_COOP;
}

static void remember_view(BotMemory *memory, const WorldState *state) {
    int vy, vx;
    memset(memory->occupancy, 0, sizeof(memory->occupancy));

    for (vy = 0; vy < VIEW_SIZE; ++vy) {
        for (vx = 0; vx < VIEW_SIZE; ++vx) {
            int x = wrap_coord(state->x + vx - VIEW_SIZE / 2);
            int y = wrap_coord(state->y + vy - VIEW_SIZE / 2);
            int index = y * MAP_SIZE + x;
            const Tile *tile = &state->tiles[vy][vx];
            int amount = tile->wall ? 0 : tile->resource_energy;
            if (amount < 0) amount = 0;
            if (amount > 32767) amount = 32767;
            memory->cell_state[index] = tile->wall ? WALL_CELL : FREE_CELL;
            memory->resource[index] = (short)amount;
            memory->seen_round[index] = (unsigned short)state->round;
        }
    }

    for (vx = 0; vx < state->player_count; ++vx) {
        const VisiblePlayer *player = &state->players[vx];
        int index = cell_index(state->x + player->dx, state->y + player->dy);
        if (memory->occupancy[index] < 255) ++memory->occupancy[index];
    }
}

static int adjacent_count(const WorldState *state) {
    int count = 0;
    for (int i = 0; i < state->player_count; ++i) {
        int dx = state->players[i].dx;
        int dy = state->players[i].dy;
        if ((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy) == 1) ++count;
    }
    return count;
}

static Action gathering_action(const WorldState *state) {
    Action action = idle_action();
    action.type = ACT_GATHER;
    action.broadcast = broadcast_for_energy(state->energy);
    return action;
}

static Action waiting_action(const WorldState *state) {
    Action action = idle_action();
    action.broadcast = broadcast_for_energy(state->energy);
    return action;
}

/*
 * Attack only a probably stationary, profitable target. If our energy is much
 * higher than the target's, moving away is worth more than a mutual attack.
 */
static Action attack_action(const WorldState *state) {
    Action action = idle_action();
    action.broadcast = broadcast_for_energy(state->energy);
    if (state->energy <= 12 || adjacent_count(state) != 1) return action;

    for (int i = 0; i < state->player_count; ++i) {
        const VisiblePlayer *player = &state->players[i];
        int dx = player->dx;
        int dy = player->dy;
        int distance = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
        int estimate = player->energy_level == 3 ? 300 :
                       (player->energy_level == 2 ? 100 : 30);
        if (distance != 1 || player->id == state->self_id ||
            player->id < 0 || player->id >= MAX_PLAYERS) continue;
        if (state->tiles[dy + VIEW_SIZE / 2][dx + VIEW_SIZE / 2].resource_energy <= 0)
            continue;
        if (player->energy_level < 2) continue;
        if (player->energy_level < 3 && state->energy > 160) continue;
        if (estimate * 4 < state->energy * 3) continue;

        action.type = ACT_ATTACK;
        action.target_id = player->id;
        return action;
    }
    return action;
}

static void build_distances(BotMemory *memory, const WorldState *state) {
    int head = 0;
    int tail = 0;
    int start = cell_index(state->x, state->y);
    memset(memory->previous, 0xff, sizeof(memory->previous));
    memory->previous[start] = start;
    memory->distance[start] = 0;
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
                memory->cell_state[next] == WALL_CELL) continue;
            memory->previous[next] = current;
            memory->distance[next] = (unsigned short)(memory->distance[current] + 1);
            memory->queue[tail++] = next;
        }
    }
}

static int best_resource(BotMemory *memory, const WorldState *state) {
    long long best_score = 0;
    int best = -1;
    int low_energy = state->energy < 100;

    for (int index = 0; index < CELLS; ++index) {
        int amount = memory->resource[index];
        int distance, age, effective;
        long long score;
        if (amount <= 0 || memory->previous[index] == -1) continue;
        distance = memory->distance[index];
        if (distance == 0 || state->energy <= 2 * distance + 1) continue;

        age = state->round - (int)memory->seen_round[index];
        if (age < 0) age = 0;
        effective = amount;
        if (age == 0 && memory->occupancy[index] > 0)
            effective /= 1 + (int)memory->occupancy[index];
        effective = (int)((long long)effective * 1000 /
                          (1000 + RESOURCE_AGE_DECAY * age));
        if (effective <= 0) continue;

        if (low_energy) {
            score = (long long)effective * 8192 / (distance + 1) - distance * 128;
        } else {
            int net = effective - 2 * distance - 1;
            if (net <= 0) continue;
            score = (long long)net * 8192 / (distance + 2);
        }
        if (memory->target_kind == TARGET_RESOURCE &&
            memory->target_index == index) score += score / 5;

        if (best < 0 || score > best_score) {
            best_score = score;
            best = index;
        }
    }
    return best;
}

static int best_exploration(BotMemory *memory, const WorldState *state) {
    long long best_score = 0;
    int best = -1;

    for (int index = 0; index < CELLS; ++index) {
        int distance, age;
        long long score;
        uint32_t noise;
        if (memory->previous[index] == -1 ||
            memory->cell_state[index] == WALL_CELL) continue;
        distance = memory->distance[index];
        if (distance == 0) continue;

        age = memory->seen_round[index] == 0 ? state->round + 64 :
              state->round - (int)memory->seen_round[index];
        if (age < 0) age = 0;
        if (age > 1000) age = 1000;
        if (age == 0) continue;

        noise = hash_value((uint32_t)index * 0x9e3779b1u ^ memory->rng);
        score = (long long)age * 2048 / (distance + 4) - distance * 4;
        score += (long long)(noise & EXPLORATION_NOISE);
        if (memory->last_direction >= 0) {
            int rx = (index % MAP_SIZE) - state->x;
            int ry = (index / MAP_SIZE) - state->y;
            if (rx > MAP_SIZE / 2) rx -= MAP_SIZE;
            if (rx < -MAP_SIZE / 2) rx += MAP_SIZE;
            if (ry > MAP_SIZE / 2) ry -= MAP_SIZE;
            if (ry < -MAP_SIZE / 2) ry += MAP_SIZE;
            score += (long long)(rx * DX[memory->last_direction] +
                                 ry * DY[memory->last_direction]) * DIRECTION_BONUS;
        }
        if (memory->target_kind == TARGET_EXPLORE &&
            memory->target_index == index) score += score / 10;

        if (best < 0 || score > best_score) {
            best_score = score;
            best = index;
        }
    }
    return best;
}

static Action path_action(BotMemory *memory, const WorldState *state, int goal) {
    Action action = waiting_action(state);
    int start = cell_index(state->x, state->y);
    int current = goal;
    int guard = 0;
    int x, y;

    if (goal < 0 || goal >= CELLS || goal == start ||
        memory->previous[goal] == -1 || state->energy <= 2) return action;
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
        return waiting_action(state);

    action.type = ACT_MOVE;
    memory->last_direction = (int)action.direction;
    return action;
}

static Action fallback_move(BotMemory *memory, const WorldState *state) {
    Action action = waiting_action(state);
    int best_direction = -1;
    int best_score = -1000000;
    if (state->energy <= 2) return action;

    for (int direction = 0; direction < 4; ++direction) {
        int row = VIEW_SIZE / 2 + DY[direction];
        int col = VIEW_SIZE / 2 + DX[direction];
        int x, y, index, score;
        if (state->tiles[row][col].wall) continue;
        x = wrap_coord(state->x + DX[direction]);
        y = wrap_coord(state->y + DY[direction]);
        index = y * MAP_SIZE + x;
        score = state->tiles[row][col].resource_energy * 100;
        score -= memory->occupancy[index] * 20;
        score += (int)(hash_value(memory->rng + (uint32_t)direction) & 15u);
        if (score > best_score) {
            best_score = score;
            best_direction = direction;
        }
    }
    if (best_direction >= 0) {
        action.type = ACT_MOVE;
        action.direction = (Direction)best_direction;
        memory->last_direction = best_direction;
    }
    return action;
}

Action execute_strategy(const WorldState *state, void **user_memory) {
    BotMemory *memory;
    Action action;
    int start_resource, adjacent, goal;

    if (!state || !user_memory) return idle_action();
    if (!*user_memory) {
        *user_memory = calloc(1, sizeof(BotMemory));
        if (!*user_memory) return idle_action();
        memory = (BotMemory *)*user_memory;
        memory->rng = state->bot_seed ^ 0xa5c31e27u;
        memory->target_index = -1;
        memory->target_kind = TARGET_NONE;
        memory->last_direction = -1;
    }
    memory = (BotMemory *)*user_memory;
    remember_view(memory, state);
    start_resource = state->tiles[VIEW_SIZE / 2][VIEW_SIZE / 2].resource_energy;
    adjacent = adjacent_count(state);

    /* At low energy, gathering also gives the best chance to survive an attack. */
    if (start_resource > 0 && (state->energy <= 12 || adjacent == 0))
        return gathering_action(state);

    action = attack_action(state);
    if (action.type == ACT_ATTACK) return action;
    if (start_resource > 0 && state->energy <= 2) return gathering_action(state);
    if (state->energy <= 2) return waiting_action(state);

    build_distances(memory, state);
    goal = best_resource(memory, state);
    if (goal >= 0) {
        memory->target_index = goal;
        memory->target_kind = TARGET_RESOURCE;
        action = path_action(memory, state, goal);
        if (action.type == ACT_MOVE) return action;
    }

    /* With no reachable resource, conserve the last few points instead of
       dying on a long trip that cannot possibly reach a new frontier. */
    if (state->energy <= REST_ENERGY) {
        if (start_resource > 0) return gathering_action(state);
        return waiting_action(state);
    }

    goal = best_exploration(memory, state);
    if (goal >= 0) {
        memory->target_index = goal;
        memory->target_kind = TARGET_EXPLORE;
        action = path_action(memory, state, goal);
        if (action.type == ACT_MOVE) return action;
    }

    if (start_resource > 0) return gathering_action(state);
    return fallback_move(memory, state);
}

void cleanup_memory(void *user_memory) {
    free(user_memory);
}
