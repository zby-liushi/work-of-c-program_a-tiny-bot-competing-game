import io

p = 'arena.c'
s = io.open(p, encoding='utf-8').read()

# 1) 文件级临时数组
s = s.replace('static int g_popN = 0;', 'static int g_popN = 0;\nstatic int g_idx[4096];', 1)

# 2) 替换"分组"块 + 打开组循环
old = '''        {   /* 随机重新分组：每张图从人口池抽 NP 人 */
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
        }
        /* 同一张地图轮换 16 个席位 */
        for (int shift = 0; shift < NP; shift++) {'''
assert old in s, 'grouping block anchor'

new = '''        {   /* 随机重新分组：全池洗牌 */
            unsigned h = (unsigned)startSeed * 2654435761u + (unsigned)g * 40503u + 12345u;
            int i;
            for (i = 0; i < g_popN; i++) g_idx[i] = i;
            for (i = g_popN - 1; i > 0; i--) {
                int j, t;
                h = h * 1664525u + 1013904223u;
                j = (int)((h >> 8) % (unsigned)(i + 1));
                t = g_idx[i]; g_idx[i] = g_idx[j]; g_idx[j] = t;
            }
        }
        /* 每组并行：组内轮换全部席位，每人每图都参赛 */
        for (int gs = 0; gs + NP <= g_popN; gs += NP) {
        int gi;
        for (gi = 0; gi < NP; gi++) g_slot[gi] = g_pop[g_idx[gs + gi]];
        for (int shift = 0; shift < NP; shift++) {'''
s = s.replace(old, new, 1)

# 3) 关掉组循环（在 map 循环结束之前）
old2 = '''    }
    if (trace) fclose(trace);'''
assert old2 in s, 'map close anchor'
s = s.replace(old2, '''        }
    }
    if (trace) fclose(trace);''', 1)

io.open(p, 'w', encoding='utf-8').write(s)
print('patched: parallel groups')
