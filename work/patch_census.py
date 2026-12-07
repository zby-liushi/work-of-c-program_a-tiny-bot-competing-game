import io

p = 'arena.c'
s = io.open(p, encoding='utf-8').read()

anchor = 'static int g_traceOne = 0;'
assert anchor in s, 'anchor1'
s = s.replace(anchor, anchor + '\nstatic long long g_verCnt[16];   /* broadcast version-byte histogram */', 1)

old = '''            case ACT_ATTACK: atkc[i]++; break;
            default: break;
            }
        }'''
new = '''            case ACT_ATTACK: atkc[i]++; break;
            default: break;
            }
            g_verCnt[((unsigned)acts[i].broadcast >> 28) & 0xF]++;
        }'''
assert old in s, 'anchor2'
s = s.replace(old, new, 1)

old2 = '    /* ---- detail report: avgA / avgS per profile + pairwise A diff ---- */'
new2 = ('    printf("\\n=== broadcast version-byte census ===\\n");\n'
        '    for (int v = 0; v < 16; v++)\n'
        '        if (g_verCnt[v]) printf("  ver %2d : %lld\\n", v, g_verCnt[v]);\n'
        '\n' + old2)
assert old2 in s, 'anchor3'
s = s.replace(old2, new2, 1)

io.open(p, 'w', encoding='utf-8').write(s)
print('arena.c patched')
