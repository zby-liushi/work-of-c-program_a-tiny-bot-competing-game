#ifndef BOT_API_H
#define BOT_API_H

#include <stdint.h>
#define MAP_SIZE 60
#define VIEW_SIZE 15
#define MAX_PLAYERS 16
#define MAX_ROUNDS 1000

#define BROADCAST_VERSION 2u
#define BROADCAST_ALL 255

typedef enum {
    MSG_RESOURCE_TARGET = 1,
    MSG_THREAT = 2,
    MSG_RESOURCE_HINT = 3
} MessageType;

typedef struct { MessageType type; int recipient, x, y; } BroadcastMessage;

static inline uint32_t pack_broadcast(MessageType type, int recipient, int x, int y) {
    if ((type != MSG_RESOURCE_TARGET && type != MSG_THREAT && type != MSG_RESOURCE_HINT)
        || (recipient != BROADCAST_ALL && (recipient < 0 || recipient >= MAX_PLAYERS))
        || x < 0 || x >= MAP_SIZE || y < 0 || y >= MAP_SIZE) return 0;
    return (BROADCAST_VERSION << 28) | ((uint32_t)type << 24)
         | ((uint32_t)recipient << 16) | ((uint32_t)x << 8) | (uint32_t)y;
}

static inline int unpack_broadcast(uint32_t value, BroadcastMessage *out) {
    if (!out || (value >> 28) != BROADCAST_VERSION) return 0;
    BroadcastMessage message = {
        (MessageType)((value >> 24) & 15u),
        (int)((value >> 16) & 255u),
        (int)((value >> 8) & 255u),
        (int)(value & 255u)
    };
    if (pack_broadcast(message.type, message.recipient, message.x, message.y) != value) return 0;
    *out = message;
    return 1;
}

typedef enum { ACT_IDLE, ACT_MOVE, ACT_GATHER, ACT_ATTACK, ACT_SHARE } ActionType;

typedef enum { DIR_UP, DIR_RIGHT, DIR_DOWN, DIR_LEFT } Direction;

typedef struct { ActionType type; Direction direction; int target_id; uint32_t broadcast; } Action;

typedef struct { int wall, resource_energy; } Tile;

typedef struct { int id, dx, dy, energy_level; uint32_t last_broadcast; } VisiblePlayer;

typedef struct {
    int round, self_id, x, y, energy;
    Tile tiles[VIEW_SIZE][VIEW_SIZE];
    VisiblePlayer players[MAX_PLAYERS-1];
    int player_count;
    uint32_t bot_seed;
} WorldState;

Action execute_strategy(const WorldState *state, void **user_memory);

void cleanup_memory(void *user_memory);

static inline Action idle_action(void) { Action a = {ACT_IDLE, DIR_UP, -1, 0}; return a; }
#endif
