#include "bot_api.h"
#include <stdlib.h>

typedef struct {
    unsigned calls;

} BotMemory;

Action execute_strategy(const WorldState *state, void **user_memory) {

    Action action = idle_action();
    if (!state || !user_memory) return action;

    if (!*user_memory) {
        *user_memory = calloc(1, sizeof(BotMemory));
        if (!*user_memory) return action;
    }

    BotMemory *memory = *user_memory;
    memory->calls++;
    if (state->tiles[7][7].resource_energy > 0) action.type = ACT_GATHER;

    return action;
}

void cleanup_memory(void *user_memory) { free(user_memory); }
