import io

SRC = 'bot_deepseek_v6.c'
src = io.open(SRC, encoding='utf-8').read()

# ============ A) 结盟者 ============
old_bc = '''    action.broadcast = 0;
    if (action.type == ACT_MOVE && m->tgtKind == 1)
        action.broadcast = bc_pack(BC_RESOURCE_TARGET, BC_ALL, m->tgtX, m->tgtY);
    else if (action.type == ACT_GATHER)
        action.broadcast = bc_pack(BC_RESOURCE_TARGET, BC_ALL, x, y);'''
assert old_bc in src, 'ally bc anchor'
ally_bc = '''    action.broadcast = 0;
    (void)bc_pack;   /* not used in custom format */
    /* [ALLY] ver=0xA5 | x | y | tag=0x5A  (official unpack rejects -> invisible) */
    if (action.type == ACT_MOVE && m->tgtKind == 1)
        action.broadcast = (0xA5u << 24) | ((uint32_t)m->tgtX << 16) | ((uint32_t)m->tgtY << 8) | 0x5Au;
    else if (action.type == ACT_GATHER)
        action.broadcast = (0xA5u << 24) | ((uint32_t)x << 16) | ((uint32_t)y << 8) | 0x5Au;'''
ally = src.replace(old_bc, ally_bc, 1)

old_atk = '''            if (absi(p->dx) + absi(p->dy) != 1) continue;
            int estB = p->energy_level == 3 ? 320 : (p->energy_level == 2 ? 100 : 30);'''
assert old_atk in src, 'ally atk anchor'
new_atk = '''            if (absi(p->dx) + absi(p->dy) != 1) continue;
            if ((p->last_broadcast >> 24) == 0xA5u) continue;   /* [ALLY] never attack allies */
            int estB = p->energy_level == 3 ? 320 : (p->energy_level == 2 ? 100 : 30);'''
ally = ally.replace(old_atk, new_atk, 1)
io.open('bot_ally_v1.c', 'w', encoding='utf-8').write(ally)
print('wrote bot_ally_v1.c')

# ============ B) 套利者 ============
spy = src

old_mem = '    int8_t  lastDir;\n} Mem;'
assert old_mem in spy, 'mem anchor'
new_mem = ('    int8_t  lastDir;\n'
           '    /* ---- v7 spy ---- */\n'
           '    uint8_t  obsTag[16];\n'
           '    uint8_t  spyHaveTag;\n'
           '    uint32_t spyRaw;\n'
           '    uint8_t  intelX[8], intelY[8], intelN;\n'
           '} Mem;')
spy = spy.replace(old_mem, new_mem, 1)

helpers = '''
/* ================= v7 spy: alliance-leech modules ================= */
/* M5: decode coordinates without knowing the format */
static int spy_probe(uint32_t v, int *ox, int *oy) {
    int sh, type, rcpt, bx, by;
    if (bc_unpack(v, &type, &rcpt, &bx, &by) && bx < NM && by < NM) {
        *ox = bx; *oy = by; return 2;
    }
    for (sh = 0; sh <= 16; sh += 8) {
        bx = (int)((v >> (sh + 8)) & 0xFF);
        by = (int)((v >> sh) & 0xFF);
        if (bx < NM && by < NM) { *ox = bx; *oy = by; return 1; }
    }
    return 0;
}

/* M1+M2+M5: scan every visible player's broadcast */
static void spy_scan(const WorldState *s, Mem *m, int round) {
    int i;
    m->intelN = 0;
    for (i = 0; i < 16; i++) m->obsTag[i] = 0xFF;
    for (i = 0; i < s->player_count; i++) {
        const VisiblePlayer *p = &s->players[i];
        uint32_t v = p->last_broadcast;
        int bx, by;
        if (!v) continue;
        if (((v >> 28) & 0xF) != 2) {          /* non-official format => likely ally */
            m->obsTag[p->id] = (uint8_t)(v & 0xFF);
            m->spyRaw = v;
            m->spyHaveTag = 1;
        }
        if (spy_probe(v, &bx, &by) && m->intelN < 8) {
            int idx = by * NM + bx;
            if (m->res[idx] == 0 && round - (int)m->resSeen[idx] > 3) {
                m->intelX[m->intelN] = (uint8_t)bx;
                m->intelY[m->intelN] = (uint8_t)by;
                m->intelN++;
                m->res[idx] = 10;              /* low-confidence intel */
                m->resSeen[idx] = (uint16_t)round;
            }
        }
    }
}

'''
anchor = 'Action execute_strategy(const WorldState *s, void **user_memory) {'
assert anchor in spy, 'exec anchor'
spy = spy.replace(anchor, helpers + anchor, 1)

anchor2 = '    /* ---------- 5. attack value ---------- */'
if anchor2 not in spy:
    anchor2 = '    /* ---------- 5. '
    idx = spy.find(anchor2)
    assert idx > 0, 'section5 anchor'
spy = spy.replace(anchor2, '    spy_scan(s, m, round);\n\n' + anchor2, 1)

old_bc2 = '''    else if (action.type == ACT_GATHER)
        action.broadcast = bc_pack(BC_RESOURCE_TARGET, BC_ALL, x, y);'''
assert old_bc2 in spy, 'spy bc anchor'
new_bc2 = old_bc2 + '''
    /* [SPY] reuse observed alliance format (keep its version/tag, inject my coords) */
    if (m->spyHaveTag && action.type != ACT_IDLE)
        action.broadcast = (m->spyRaw & 0xFF000000u) | ((uint32_t)x << 16)
                         | ((uint32_t)y << 8) | (m->spyRaw & 0xFFu);'''
spy = spy.replace(old_bc2, new_bc2, 1)

io.open('bot_spy_v1.c', 'w', encoding='utf-8').write(spy)
print('wrote bot_spy_v1.c')
