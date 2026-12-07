import io

src = io.open('bot_deepseek_v6.c', encoding='utf-8').read()

BC_OLD = '''    action.broadcast = 0;
    if (action.type == ACT_MOVE && m->tgtKind == 1)
        action.broadcast = bc_pack(BC_RESOURCE_TARGET, BC_ALL, m->tgtX, m->tgtY);
    else if (action.type == ACT_GATHER)
        action.broadcast = bc_pack(BC_RESOURCE_TARGET, BC_ALL, x, y);'''
assert BC_OLD in src, 'bc anchor'

ATK_OLD = '''            if (absi(p->dx) + absi(p->dy) != 1) continue;
            int estB = p->energy_level == 3 ? 320 : (p->energy_level == 2 ? 100 : 30);'''
assert ATK_OLD in src, 'atk anchor'

ATK_NEW = '''            if (absi(p->dx) + absi(p->dy) != 1) continue;
            if ((p->last_broadcast >> 24) == 0xA5u) continue;   /* never attack an ally */
            int estB = p->energy_level == 3 ? 320 : (p->energy_level == 2 ? 100 : 30);'''

def ally_base(bc_block, atk_rule=None):
    s = src.replace(BC_OLD, bc_block, 1)
    s = s.replace(ATK_OLD, ATK_NEW if atk_rule is None else atk_rule, 1)
    return s

# ---------------- A1 铁盟：标准结盟 ----------------
bc_a1 = '''    action.broadcast = 0;
    (void)bc_pack;
    /* A1: ver=0xA5 | x | y | tag=0x5A  (invisible to official-unpack bots) */
    if (action.type == ACT_MOVE && m->tgtKind == 1)
        action.broadcast = (0xA5u << 24) | ((uint32_t)m->tgtX << 16) | ((uint32_t)m->tgtY << 8) | 0x5Au;
    else if (action.type == ACT_GATHER)
        action.broadcast = (0xA5u << 24) | ((uint32_t)x << 16) | ((uint32_t)y << 8) | 0x5Au;'''
io.open('bot_a1_iron.c', 'w', encoding='utf-8').write(ally_base(bc_a1))
print('wrote bot_a1_iron.c')

# ---------------- A2 猎盟：对非盟友更凶（阈值 45） ----------------
s = ally_base(bc_a1)
old_attack = 'int attack = (atk_target >= 0) && (atk_gain >= (hard ? HARD_ATK : 60));'
if old_attack not in s:
    old_attack = 'int attack = (atk_target >= 0) && (atk_gain >= 60);'
assert old_attack in s, 'attack rule anchor'
s = s.replace(old_attack,
              'int attack = (atk_target >= 0) && (atk_gain >= 45);   /* A2: hunt outsiders harder */', 1)
io.open('bot_a2_hunter.c', 'w', encoding='utf-8').write(s)
print('wrote bot_a2_hunter.c')

# ---------------- A3 隐盟：只在采集时发一次，减少情报泄露 ----------------
bc_a3 = '''    action.broadcast = 0;
    (void)bc_pack;
    /* A3: 只在采集那一刻发（消息数减半，减少被侦测） */
    if (action.type == ACT_GATHER)
        action.broadcast = (0xA5u << 24) | ((uint32_t)x << 16) | ((uint32_t)y << 8) | 0x5Au;'''
io.open('bot_a3_stealth.c', 'w', encoding='utf-8').write(ally_base(bc_a3))
print('wrote bot_a3_stealth.c')

# ---------------- A4 诱盟：广播假目标，诱导读广播的对手绕路 ----------------
bc_a4 = '''    action.broadcast = 0;
    (void)bc_pack;
    /* A4: 诱饵模式 —— 广播的不是我要去的地方，而是它的对角诱饵 */
    if (action.type == ACT_MOVE && m->tgtKind == 1) {
        int dx0 = (m->tgtX + 18) % NM, dy0 = (m->tgtY + 18) % NM;
        action.broadcast = (0xA5u << 24) | ((uint32_t)dx0 << 16) | ((uint32_t)dy0 << 8) | 0x5Au;
    } else if (action.type == ACT_GATHER)
        action.broadcast = (0xA5u << 24) | ((uint32_t)x << 16) | ((uint32_t)y << 8) | 0x5Au;'''
io.open('bot_a4_decoy.c', 'w', encoding='utf-8').write(ally_base(bc_a4))
print('wrote bot_a4_decoy.c')
