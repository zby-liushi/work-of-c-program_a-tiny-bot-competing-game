#ifndef BOTS_H
#define BOTS_H
#include "bot_api.h"
Action b0_execute(const WorldState*, void**);
void b0_cleanup(void*);
Action b1_execute(const WorldState*, void**);
void b1_cleanup(void*);
Action b2_execute(const WorldState*, void**);
void b2_cleanup(void*);
Action b3_execute(const WorldState*, void**);
void b3_cleanup(void*);
Action b4_execute(const WorldState*, void**);
void b4_cleanup(void*);
Action b5_execute(const WorldState*, void**);
void b5_cleanup(void*);
Action b6_execute(const WorldState*, void**);
void b6_cleanup(void*);
Action b7_execute(const WorldState*, void**);
void b7_cleanup(void*);
Action b8_execute(const WorldState*, void**);
void b8_cleanup(void*);
Action b9_execute(const WorldState*, void**);
void b9_cleanup(void*);
Action b10_execute(const WorldState*, void**);
void b10_cleanup(void*);
Action b11_execute(const WorldState*, void**);
void b11_cleanup(void*);
Action b12_execute(const WorldState*, void**);
void b12_cleanup(void*);
Action b13_execute(const WorldState*, void**);
void b13_cleanup(void*);
Action b14_execute(const WorldState*, void**);
void b14_cleanup(void*);
Action b15_execute(const WorldState*, void**);
void b15_cleanup(void*);
#define NB 16
static const char* BOT_NAMES[NB] = { "bot_deepseek_v14", "bot_deepseek_v10", "bot_deepseek_v8", "bot_deepseek_v6", "bot1qwfinal", "botzanshizuiqiang", "bot_kimi_v1", "bot_hunyuan_A1", "bot_hunyuan_A2", "bot_hunyuan_A3", "bot_hunyuan_A4", "bot_qw1", "bot_qw2", "bot_qw3", "bot_qw4", "bot_deepseek_v13" };
static Action (*STRATS[NB])(const WorldState*, void**) = { b0_execute, b1_execute, b2_execute, b3_execute, b4_execute, b5_execute, b6_execute, b7_execute, b8_execute, b9_execute, b10_execute, b11_execute, b12_execute, b13_execute, b14_execute, b15_execute };
static void (*CLEANS[NB])(void*) = { b0_cleanup, b1_cleanup, b2_cleanup, b3_cleanup, b4_cleanup, b5_cleanup, b6_cleanup, b7_cleanup, b8_cleanup, b9_cleanup, b10_cleanup, b11_cleanup, b12_cleanup, b13_cleanup, b14_cleanup, b15_cleanup };
#endif
