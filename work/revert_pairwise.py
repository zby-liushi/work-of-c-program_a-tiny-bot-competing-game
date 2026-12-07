import io

p = 'arena.c'
s = io.open(p, encoding='utf-8').read()

# 1) 删掉成对数组
s = s.replace('\nstatic int    dPW[16][16];   /* pairwise wins: dPW[a][b] = games a beat b */'
              '\nstatic int    dPN[16][16];   /* pairwise game count */', '', 1)

# 2) 删掉成对计数块
old_cnt = '''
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
assert old_cnt in s, 'counter block not found'
s = s.replace(old_cnt, '', 1)

# 3) 删掉成对输出块
i = s.find('    printf("\\n=== pairwise ranking')
j = s.find('    printf("=== field summary ===\\n");')
assert i > 0 and j > i, 'print block not found'
s = s[:i] + s[j:]

io.open(p, 'w', encoding='utf-8').write(s)
print('reverted pairwise patch')
