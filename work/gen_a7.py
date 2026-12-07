import io

src = io.open('bot_a5_hybrid.c', encoding='utf-8').read()

old_mem = '    int8_t  lastDir;\n} Mem;'
assert old_mem in src
src = src.replace(old_mem,
                  '    int8_t  lastDir;\n'
                  '    uint8_t  obX[8], obY[8], obCnt[8];\n'
                  '} Mem;', 1)

helper = '''
/* A7: 只接受"从没看过"的格子，避免覆盖已知空记忆 */
static int a7_probe(uint32_t v, int *ox, int *oy) {
    int sh, type, rcpt, bx, by;
    if (bc_unpack(v, &type, &rcpt, &bx, &by) && bx < NM && by < NM) { *ox = bx; *oy = by; return 2; }
    for (sh = 0; sh <= 16; sh += 8) {
        bx = (int)((v >> (sh + 8)) & 0xFF);
        by = (int)((v >> sh) & 0xFF);
        if (bx < NM && by < NM) { *ox = bx; *oy = by; return 1; }
    }
    return 0;
}

static void a7_scan(const WorldState *s, Mem *m, int round, int x0, int y0) {
    int i, k, slot, low;
    for (i = 0; i < s->player_count; i++) {
        const VisiblePlayer *p = &s->players[i];
        uint32_t v = p->last_broadcast;
        int bx, by, d, idx, cnt = -1;
        if (!v) continue;
        if (!a7_probe(v, &bx, &by)) continue;
        d = absi(bx - x0) + absi(by - y0);
        if (d > 10) continue;
        for (k = 0; k < 8; k++)
            if (m->obCnt[k] && m->obX[k] == bx && m->obY[k] == by) { cnt = k; break; }
        if (cnt >= 0) { if (m->obCnt[cnt] < 255) m->obCnt[cnt]++; continue; }
        slot = 0; low = 256;
        for (k = 0; k < 8; k++) if (m->obCnt[k] < low) { low = m->obCnt[k]; slot = k; }
        m->obX[slot] = (uint8_t)bx; m->obY[slot] = (uint8_t)by; m->obCnt[slot] = 1;
        idx = by * NM + bx;
        if (m->visited[idx] == 0 && m->res[idx] == 0) {
            m->res[idx] = 12;
            m->resSeen[idx] = (uint16_t)round;
        }
    }
}

'''
anchor = 'Action execute_strategy(const WorldState *s, void **user_memory) {'
assert anchor in src
src = src.replace(anchor, helper + anchor, 1)

anchor2 = '    /* ---------- 5. '
i = src.find(anchor2)
assert i > 0
src = src[:i] + '    a7_scan(s, m, round, x, y);\n\n' + src[i:]

io.open('bot_a7_allyleech.c', 'w', encoding='utf-8').write(src)
print('wrote bot_a7_allyleech.c')
