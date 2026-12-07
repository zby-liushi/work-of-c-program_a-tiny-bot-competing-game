import io

src = io.open('bot_deepseek_v6.c', encoding='utf-8').read()

# ---------- A) 完全不广播：测试"信息结盟"渠道有没有用 ----------
old_bc = '''    action.broadcast = 0;
    if (action.type == ACT_MOVE && m->tgtKind == 1)
        action.broadcast = bc_pack(BC_RESOURCE_TARGET, BC_ALL, m->tgtX, m->tgtY);
    else if (action.type == ACT_GATHER)
        action.broadcast = bc_pack(BC_RESOURCE_TARGET, BC_ALL, x, y);'''
assert old_bc in src, 'broadcast block not found'
nobc = src.replace(old_bc, '    action.broadcast = 0;   /* [nobc] 完全不广播 */')
io.open('bot_deepseek_v6_nobc.c', 'w', encoding='utf-8').write(nobc)
print('wrote bot_deepseek_v6_nobc.c')

# ---------- B) 物资结盟：能量充裕时给邻近的穷人分享 20 ----------
assert src.count('\nout:\n') == 1, 'out label not unique'
coop_block = '''out:
    /* [coop] 结盟演示：能量充裕且本来要发呆时，给邻近的穷玩家分享 20 */
    if (action.type == ACT_IDLE && E > 450) {
        int coopId = -1;
        for (int i = 0; i < s->player_count; i++) {
            const VisiblePlayer *p = &s->players[i];
            if (absi(p->dx) + absi(p->dy) != 1) continue;
            if (p->energy_level == 1) { coopId = p->id; break; }
        }
        if (coopId >= 0) {
            action.type = ACT_SHARE;
            action.target_id = coopId;
        }
    }
'''
coop = src.replace('\nout:\n', coop_block, 1)
io.open('bot_deepseek_v6_coop.c', 'w', encoding='utf-8').write(coop)
print('wrote bot_deepseek_v6_coop.c')
