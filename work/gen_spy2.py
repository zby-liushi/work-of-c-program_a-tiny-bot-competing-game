import io

src = io.open('bot_deepseek_v6.c', encoding='utf-8').read()

old_mem = '    int8_t  lastDir;\n} Mem;'
assert old_mem in src, 'mem anchor'
new_mem = ('    int8_t  lastDir;\n'
           '    /* ---- spy v2 ---- */\n'
           '    uint8_t  obX[8], obY[8], obCnt[8];\n'
           '    uint8_t  spyHaveTag;\n'
           '    uint32_t spyRaw;\n'
           '} Mem;')
spy = src.replace(old_mem, new_mem, 1)

helpers = '''
/* ============ spy v2: repetition-filtered intel ============ */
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

/* count sightings per coordinate; accept only if seen in >= 2 rounds */
static int spy_observe(Mem *m, int bx, int by) {
    int i, slot = 0, low = 256;
    for (i = 0; i < 8; i++) {
        if (m->obCnt[i] && m->obX[i] == bx && m->obY[i] == by) {
            if (m->obCnt[i] < 255) m->obCnt[i]++;
            return m->obCnt[i] >= 2;
        }
        if (m->obCnt[i] < low) { low = m->obCnt[i]; slot = i; }
    }
    m->obX[slot] = (uint8_t)bx;
    m->obY[slot] = (uint8_t)by;
    m->obCnt[slot] = 1;
    return 0;
}

static void spy_scan(const WorldState *s, Mem *m, int round, int x0, int y0) {
    int i;
    for (i = 0; i < s->player_count; i++) {
        const VisiblePlayer *p = &s->players[i];
        uint32_t v = p->last_broadcast;
        int bx, by, d, idx;
        if (!v) continue;
        if (((v >> 28) & 0xF) != 2) { m->spyRaw = v; m->spyHaveTag = 1; }
        if (!spy_probe(v, &bx, &by)) continue;
        d = absi(bx - x0) + absi(by - y0);
        if (d > 12) continue;
        if (!spy_observe(m, bx, by)) continue;
        idx = by * NM + bx;
        if (m->res[idx] == 0) { m->res[idx] = 12; m->resSeen[idx] = (uint16_t)round; }
    }
}

'''
anchor = 'Action execute_strategy(const WorldState *s, void **user_memory) {'
assert anchor in spy, 'exec anchor'
spy = spy.replace(anchor, helpers + anchor, 1)

anchor2 = '    /* ---------- 5. '
idx = spy.find(anchor2)
assert idx > 0, 'section5 anchor'
spy = spy[:idx] + '    spy_scan(s, m, round, x, y);\n\n' + spy[idx:]

io.open('bot_spy_v2.c', 'w', encoding='utf-8').write(spy)
print('wrote bot_spy_v2.c (no piggyback)')

# 带复用 tag 的版本
old_bc2 = '''    else if (action.type == ACT_GATHER)
        action.broadcast = bc_pack(BC_RESOURCE_TARGET, BC_ALL, x, y);'''
assert old_bc2 in spy, 'bc anchor'
spy2 = spy.replace(old_bc2, old_bc2 + '''
    /* [SPY] piggyback observed alliance format */
    if (m->spyHaveTag && action.type != ACT_IDLE)
        action.broadcast = (m->spyRaw & 0xFF000000u) | ((uint32_t)x << 16)
                         | ((uint32_t)y << 8) | (m->spyRaw & 0xFFu);''', 1)
io.open('bot_spy_v2p.c', 'w', encoding='utf-8').write(spy2)
print('wrote bot_spy_v2p.c (with piggyback)')
