import io

p = 'arena.c'
s = io.open(p, encoding='utf-8').read()

# 1) 成对胜负表
s = s.replace('static int    dWin[16][3], dTop2[16][3], dGames[16][3];',
              'static int    dWin[16][3], dTop2[16][3], dGames[16][3];\n'
              'static int    dPW[16][16];   /* pairwise wins: dPW[a][b] = games a beat b */\n'
              'static int    dPN[16][16];   /* pairwise game count */', 1)

# 2) 在排名块里加成对比较
old = '''                    for (int b = 0; b < NB; b++) {
                        double v;
                        if (!bcnt[b]) continue;
                        v = bsum[b] / bcnt[b];
                        dGames[b][prof]++;
                        if (v >= mx - 1e-9) dWin[b][prof]++;
                        if (v >= second - 1e-9) dTop2[b][prof]++;
                    }'''
new = '''                    for (int b = 0; b < NB; b++) {
                        double v;
                        if (!bcnt[b]) continue;
                        v = bsum[b] / bcnt[b];
                        dGames[b][prof]++;
                        if (v >= mx - 1e-9) dWin[b][prof]++;
                        if (v >= second - 1e-9) dTop2[b][prof]++;
                    }
                    for (int a = 0; a < NB; a++) {
                        int c;
                        if (!bcnt[a]) continue;
                        for (c = a + 1; c < NB; c++) {
                            double va, vc;
                            if (!bcnt[c]) continue;
                            va = bsum[a] / bcnt[a];
                            vc = bsum[c] / bcnt[c];
                            dPN[a][c]++; dPN[c][a]++;
                            if (va > vc) dPW[a][c]++;
                            else if (vc > va) dPW[c][a]++;
                        }
                    }'''
assert old in s, 'ranking block anchor'
s = s.replace(old, new, 1)

# 3) 输出成对排名（插在 FINAL 表之后）
old2 = '''    printf("=== field summary ===\\n");'''
new2 = '''    printf("\\n=== pairwise ranking (head-to-head, most precise) ===\\n");
    printf("  bot                       vs-others   games\\n");
    {
        int ord[16], i2, j2, nn = 0;
        for (i2 = 0; i2 < NB; i2++) if (botCnt[i2]) ord[nn++] = i2;
        for (i2 = 0; i2 < nn; i2++)
            for (j2 = i2 + 1; j2 < nn; j2++) {
                int wa = dPW[ord[i2]][ord[j2]], wb = dPW[ord[j2]][ord[i2]];
                if (wb > wa) { int t = ord[i2]; ord[i2] = ord[j2]; ord[j2] = t; }
            }
        for (i2 = 0; i2 < nn; i2++) {
            int b = ord[i2], w = 0, n2 = 0, k2;
            for (k2 = 0; k2 < NB; k2++) if (k2 != b) { w += dPW[b][k2]; n2 += dPN[b][k2]; }
            printf("  %-24s %6.2f%% %7d\\n", BOT_NAMES[b], n2 ? 100.0 * w / n2 : 0.0, n2);
        }
    }

    printf("=== field summary ===\\n");'''
assert old2 in s, 'summary anchor'
s = s.replace(old2, new2, 1)

io.open(p, 'w', encoding='utf-8').write(s)
print('patched: pairwise ranking added')
