#include "bot_api.h"
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

static int read_state(WorldState *s) {
    memset(s,0,sizeof(*s));

    if(scanf("%d%d%d%d%d%" SCNu32 "%d",&s->round,&s->self_id,&s->x,&s->y,
             &s->energy,&s->bot_seed,&s->player_count)!=7)return 0;
    if(s->player_count<0 || s->player_count>15)return 0;

    for(int y=0;y<VIEW_SIZE;y++)for(int x=0;x<VIEW_SIZE;x++)
        if(scanf("%d%d",&s->tiles[y][x].wall,&s->tiles[y][x].resource_energy)!=2)return 0;
    for(int i=0;i<s->player_count;i++) {
        VisiblePlayer *p=&s->players[i];
        if(scanf("%d%d%d%d%" SCNu32,&p->id,&p->dx,&p->dy,&p->energy_level,&p->last_broadcast)!=5)return 0;
        if(p->id<0 || p->id>=MAX_PLAYERS)return 0;
    }
    return 1;
}

int main(void) {
    void *memory=NULL;char command[16];int status=0;
    while(scanf("%15s",command)==1) {
        if(!strcmp(command,"END"))break;
        WorldState state;
        if(strcmp(command,"STATE") || !read_state(&state)){status=2;break;}

        Action a=execute_strategy(&state,&memory);
        printf("%d %d %d %" PRIu32 "\n",(int)a.type,(int)a.direction,a.target_id,a.broadcast);
        if(fflush(stdout)){status=2;break;}
    }
    cleanup_memory(memory);
    return status;
}
