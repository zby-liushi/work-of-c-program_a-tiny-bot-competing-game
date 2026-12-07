import io, re

src = io.open('bot_deepseek_v5.c', encoding='utf-8').read()

old = '    if (m->densEMA < EXH_DENS) {'
assert old in src, 'gate not found'
new = '    if (E < EXH_E && m->densEMA < EXH_DENS) {'
src = src.replace(old, new, 1)

# 参数：EXH_E（低能量）与 EXH_DENS（低密度）同时满足才发呆
src = src.replace('#define EXH_DENS 25    /* densEMA',
                  '#ifndef EXH_E\n'
                  '#define EXH_E 120      /* 低能量阈值：耗尽局里能量长期很低 */\n'
                  '#endif\n'
                  '#define EXH_DENS 50    /* densEMA')

src = src.replace('* VERSION  : v5   (2026-11-28)   [v3: attack 60; v5: idle in depleted maps]',
                  '* VERSION  : v6   (2026-11-28)   [v3: attack 60; v6: idle only when both E and density are low]')

io.open('bot_deepseek_v6.c', 'w', encoding='utf-8').write(src)
print('wrote bot_deepseek_v6.c')

for e, d in ((100, 60), (150, 40)):
    v = src
    v = re.sub(r'#define EXH_E \d+', '#define EXH_E %d' % e, v)
    v = re.sub(r'#define EXH_DENS \d+', '#define EXH_DENS %d' % d, v)
    fn = 'bot_deepseek_v6_e%dd%d.c' % (e, d)
    io.open(fn, 'w', encoding='utf-8').write(v)
    print('wrote', fn)
