import io

p = 'arena.c'
s = io.open(p, encoding='utf-8').read()

# 1) 每图累计表
s = s.replace('static int g_idx[4096];',
              'static int g_idx[4096];\n'
              'static double g_msum[16][64];   /* [bot][map] score sum  */\n'
              'static int    g_mcnt[16][64];   /* [bot][map] game count  */', 1)

# 2) 累计
old = '                botTot[botIdx] += sc; botCnt[botIdx]++;'
assert old in s, 'acc anchor'
s = s.replace(old, old + '''
                if (g < 64) { g_msum[botIdx][g] += sc; g_mcnt[botIdx][g]++; }''', 1)

# 3) 用正式格式替换旧报表
old_rep = '''    printf("=== per-bot average score ===\\n");'''
assert old_rep in s, 'report anchor'
new_rep = '''    /* ================= 正式格式报表 ================= */
    {
        int order[16], i, j, n = 0;
        for (i = 0; i < NB; i++) if (botCnt[i]) order[n++] = i;
        for (i = 0; i < n; i++)            /* 按最终分降序 */
            for (j = i + 1; j < n; j++)
                if (botTot[order[j]] / botCnt[order[j]] > botTot[order[i]] / botCnt[order[i]]) {
                    int t = order[i]; order[i] = order[j]; order[j] = t;
                }

        printf("=== FINAL (official format) ===\\n");
        printf("  rank  bot                       final   maps   games\\n");
        for (i = 0; i < n; i++) {
            int b = order[i], mc = 0;
            for (j = 0; j < maps && j < 64; j++) if (g_mcnt[b][j]) mc++;
            printf("  %4d  %-24s %7.2f %6d %7d\\n",
                   i + 1, BOT_NAMES[b], botTot[b] / botCnt[b], mc, botCnt[b]);
        }

        printf("\\n=== single-map score (mean of that map's rotations) ===\\n");
        printf("  map  env   ");
        for (i = 0; i < n; i++) printf(" %-8.8s", BOT_NAMES[order[i]]);
        printf("\\n");
        for (j = 0; j < maps && j < 64; j++) {
            int prof2 = (profile >= 0) ? profile : (j % 3);
            printf("  %3d  %-5s ", j, prof2 == 0 ? "abund" : (prof2 == 1 ? "limit" : "exhau"));
            for (i = 0; i < n; i++) {
                int b = order[i];
                if (g_mcnt[b][j]) printf(" %8.2f", g_msum[b][j] / g_mcnt[b][j]);
                else printf(" %8s", "-");
            }
            printf("\\n");
        }
    }

    printf("=== per-bot average score ===\\n");'''
s = s.replace(old_rep, new_rep, 1)
io.open(p, 'w', encoding='utf-8').write(s)
print('console report rewritten')
