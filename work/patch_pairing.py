import io

p = 'arena.c'
s = io.open(p, encoding='utf-8').read()

# 1) 每局使用的席位表 + 人口池
anchor = 'static int g_shift = 0;'
if anchor not in s:
    raise SystemExit('g_shift anchor missing')
s = s.replace(anchor, anchor + '''
static int g_slot[NP];          /* 本图抽到的 16 个"学生"（指向 BOT_NAMES 下标） */
static int g_pop[4096];         /* 人口池：每个元素是一个 bot 下标 */
static int g_popN = 0;''', 1)

# 2) 所有 SLOT_BOT[...] 改成 g_slot[...]
n = s.count('SLOT_BOT[')
s = s.replace('SLOT_BOT[', 'g_slot[')
print('replaced SLOT_BOT uses:', n)

# 3) 解析 -pop
old_p = 'else if (!strcmp(argv[i], "-s") && i + 1 < argc) startSeed = atoi(argv[++i]);'
if old_p not in s:
    raise SystemExit('arg anchor missing')
s = s.replace(old_p, old_p + '\n        else if (!strcmp(argv[i], "-pop") && i + 1 < argc) popArg = atoi(argv[++i]);', 1)
s = s.replace('int profile = 0, maps = 1, startSeed = 1, verbose = 0;',
              'int profile = 0, maps = 1, startSeed = 1, verbose = 0, popArg = 0;', 1)

# 4) 建池 + 每图随机抽组
old_loop = '''    for (int g = 0; g < maps; g++) {
        int prof = (profile >= 0) ? profile : (g % 3);'''
if old_loop not in s:
    raise SystemExit('map loop anchor missing')
new_loop = '''    /* 建人口池：把 NB 个 bot 反复铺到 popArg 个"学生" */
    g_popN = (popArg > 0) ? popArg : NP;
    if (g_popN > 4096) g_popN = 4096;
    for (int k = 0; k < g_popN; k++) g_pop[k] = k % NB;

    for (int g = 0; g < maps; g++) {
        int prof = (profile >= 0) ? profile : (g % 3);
        /* ---- 随机重新分组：从人口池抽 NP 个不同下标 ---- */
        {
            static int idx[4096];
            unsigned h = (unsigned)(startSeed * 2654435761u + (unsigned)g * 40503u + 12345u);
            int i;
            for (i = 0; i < g_popN; i++) idx[i] = i;
            for (i = g_popN - 1; i > 0; i--) {
                int j;
                h = h * 1664525u + 1013904223u;
                j = (int)((h >> 8) % (unsigned)(i + 1));
                { int t = idx[i]; idx[i] = idx[j]; idx[j] = t; }
            }
            for (i = 0; i < NP; i++) g_slot[i] = g_pop[idx[i % g_popN]];
        }'''
s = s.replace(old_loop, new_loop, 1)

io.open(p, 'w', encoding='utf-8').write(s)
print('arena.c patched for random regrouping')
