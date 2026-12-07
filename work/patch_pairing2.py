import io

p = 'arena.c'
s = io.open(p, encoding='utf-8').read()

s = s.replace('static int g_shift;          /* 本局席位轮换偏移 */',
              'static int g_shift;          /* 本局席位轮换偏移 */\n'
              'static int g_slot[NP];       /* 本图抽到的学生（bot 下标） */\n'
              'static int g_pop[4096];      /* 人口池 */\n'
              'static int g_popN = 0;', 1)

s = s.replace('ps[i].bot = (i + g_shift) % NP;   /* 席位轮换：席位 i 用 bot (i+shift)%NP */',
              'ps[i].bot = g_slot[(i + g_shift) % NP];   /* 席位 -> 抽中的学生 */', 1)

s = s.replace('SLOT_BOT[', 'g_slot[')

s = s.replace('int profile = 0, maps = 1, startSeed = 1, verbose = 0;',
              'int profile = 0, maps = 1, startSeed = 1, verbose = 0, popArg = 0;', 1)
s = s.replace('else if (!strcmp(argv[i], "-s") && i + 1 < argc) startSeed = atoi(argv[++i]);',
              'else if (!strcmp(argv[i], "-s") && i + 1 < argc) startSeed = atoi(argv[++i]);\n'
              '        else if (!strcmp(argv[i], "-pop") && i + 1 < argc) popArg = atoi(argv[++i]);', 1)

old_loop = '''    for (int g = 0; g < maps; g++) {
        int prof = (profile >= 0) ? profile : (g % 3);'''
new_loop = '''    g_popN = (popArg > 0) ? popArg : NP;
    if (g_popN > 4096) g_popN = 4096;
    for (int k = 0; k < g_popN; k++) g_pop[k] = k % NB;

    for (int g = 0; g < maps; g++) {
        int prof = (profile >= 0) ? profile : (g % 3);
        {   /* 随机重新分组：每张图从人口池抽 NP 人 */
            static int idx[4096];
            unsigned h = (unsigned)startSeed * 2654435761u + (unsigned)g * 40503u + 12345u;
            int i;
            for (i = 0; i < g_popN; i++) idx[i] = i;
            for (i = g_popN - 1; i > 0; i--) {
                int j, t;
                h = h * 1664525u + 1013904223u;
                j = (int)((h >> 8) % (unsigned)(i + 1));
                t = idx[i]; idx[i] = idx[j]; idx[j] = t;
            }
            for (i = 0; i < NP; i++) g_slot[i] = g_pop[idx[i % g_popN]];
        }'''
assert old_loop in s, 'map loop anchor'
s = s.replace(old_loop, new_loop, 1)

io.open(p, 'w', encoding='utf-8').write(s)
print('patched')
