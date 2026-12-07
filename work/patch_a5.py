import io

src = io.open('bot_a1_iron.c', encoding='utf-8').read()

OLD = '''    action.broadcast = 0;
    (void)bc_pack;
    /* A1: ver=0xA5 | x | y | tag=0x5A  (invisible to official-unpack bots) */
    if (action.type == ACT_MOVE && m->tgtKind == 1)
        action.broadcast = (0xA5u << 24) | ((uint32_t)m->tgtX << 16) | ((uint32_t)m->tgtY << 8) | 0x5Au;
    else if (action.type == ACT_GATHER)
        action.broadcast = (0xA5u << 24) | ((uint32_t)x << 16) | ((uint32_t)y << 8) | 0x5Au;'''
assert OLD in src, 'a1 bc anchor'

NEW = '''    action.broadcast = 0;
    /* A5: 奇数回合发官方 claim（让所有对手避让），偶数回合发盟友标识（只给盟友看） */
    if (round & 1) {
        if (action.type == ACT_MOVE && m->tgtKind == 1)
            action.broadcast = bc_pack(BC_RESOURCE_TARGET, BC_ALL, m->tgtX, m->tgtY);
        else if (action.type == ACT_GATHER)
            action.broadcast = bc_pack(BC_RESOURCE_TARGET, BC_ALL, x, y);
    } else {
        if (action.type == ACT_MOVE && m->tgtKind == 1)
            action.broadcast = (0xA5u << 24) | ((uint32_t)m->tgtX << 16) | ((uint32_t)m->tgtY << 8) | 0x5Au;
        else if (action.type == ACT_GATHER)
            action.broadcast = (0xA5u << 24) | ((uint32_t)x << 16) | ((uint32_t)y << 8) | 0x5Au;
    }'''

out = src.replace(OLD, NEW, 1)
io.open('bot_a5_hybrid.c', 'w', encoding='utf-8').write(out)
print('wrote bot_a5_hybrid.c')
