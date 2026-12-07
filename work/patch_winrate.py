import io

p = 'arena.c'
s = io.open(p, encoding='utf-8').read()

old = '''        printf("=== FINAL (official format) ===\\n");
        printf("  rank  bot                       final   maps   games\\n");
        for (i = 0; i < n; i++) {
            int b = order[i], mc = 0;
            for (j = 0; j < maps && j < 64; j++) if (g_mcnt[b][j]) mc++;
            printf("  %4d  %-24s %7.2f %6d %7d\\n",
                   i + 1, BOT_NAMES[b], botTot[b] / botCnt[b], mc, botCnt[b]);
        }'''

new = '''        printf("=== FINAL (official format) ===\\n");
        printf("  rank  bot                       final   win%%  top2%%   maps   games\\n");
        for (i = 0; i < n; i++) {
            int b = order[i], mc = 0, tg = 0, tw = 0, t2 = 0, k;
            for (j = 0; j < maps && j < 64; j++) if (g_mcnt[b][j]) mc++;
            for (k = 0; k < 3; k++) { tg += dGames[b][k]; tw += dWin[b][k]; t2 += dTop2[b][k]; }
            printf("  %4d  %-24s %7.2f %5.1f%% %5.1f%% %6d %7d\\n",
                   i + 1, BOT_NAMES[b], botTot[b] / botCnt[b],
                   tg ? 100.0 * tw / tg : 0.0, tg ? 100.0 * t2 / tg : 0.0,
                   mc, botCnt[b]);
        }'''

assert old in s, 'final table anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8').write(s)
print('patched: FINAL table now shows win% and top2%')
