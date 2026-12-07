import io

src = io.open('bot_a5_hybrid.c', encoding='utf-8').read()

# 1) Mem: 盟友攻击目标掩码
old_mem = '    int8_t  lastDir;\n} Mem;'
assert old_mem in src
src = src.replace(old_mem, '    int8_t  lastDir;\n    uint16_t allyAtkMask;   /* seats allies said they are attacking */\n} Mem;', 1)

# 2) 扫描函数
helper = '''
/* A6: 读盟友的"我在打 seat X"声明 */
static void ally_scan(const WorldState *s, Mem *m) {
    int i;
    m->allyAtkMask = 0;
    for (i = 0; i < s->player_count; i++) {
        const VisiblePlayer *p = &s->players[i];
        uint32_t v = p->last_broadcast;
        int seat;
        if ((v >> 24) != 0xA5u) continue;
        seat = (int)((v >> 16) & 0xFF);
        if (seat < 16) m->allyAtkMask |= (uint16_t)(1u << seat);
    }
}

'''
anchor = 'Action execute_strategy(const WorldState *s, void **user_memory) {'
assert anchor in src
src = src.replace(anchor, helper + anchor, 1)

# 3) 在读广播之后调用
anchor2 = '    /* ---------- 5. '
i = src.find(anchor2)
assert i > 0
src = src[:i] + '    ally_scan(s, m);\n\n' + src[i:]

# 4) 选攻击目标时跳过盟友已声明的名额
old_atk = '''            if (absi(p->dx) + absi(p->dy) != 1) continue;
            if ((p->last_broadcast >> 24) == 0xA5u) continue;   /* never attack an ally */'''
assert old_atk in src
new_atk = '''            if (absi(p->dx) + absi(p->dy) != 1) continue;
            if ((p->last_broadcast >> 24) == 0xA5u) continue;   /* never attack an ally */
            if (m->allyAtkMask & (1u << p->id)) continue;       /* A6: ally already on him */'''
src = src.replace(old_atk, new_atk, 1)

# 5) 偶数回合广播改成"我正在打谁"
old_bc = '''        if (action.type == ACT_MOVE && m->tgtKind == 1)
            action.broadcast = (0xA5u << 24) | ((uint32_t)m->tgtX << 16) | ((uint32_t)m->tgtY << 8) | 0x5Au;
        else if (action.type == ACT_GATHER)
            action.broadcast = (0xA5u << 24) | ((uint32_t)x << 16) | ((uint32_t)y << 8) | 0x5Au;'''
assert old_bc in src
new_bc = '''        {
            int seat = 0xFF;
            if (action.type == ACT_ATTACK && action.target_id >= 0) seat = action.target_id;
            action.broadcast = (0xA5u << 24) | ((uint32_t)seat << 16) | ((uint32_t)x << 8) | 0x5Au;
        }'''
src = src.replace(old_bc, new_bc, 1)

io.open('bot_a6_allyatk.c', 'w', encoding='utf-8').write(src)
print('wrote bot_a6_allyatk.c')
