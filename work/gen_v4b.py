import io, re

src = io.open('bot_deepseek_v3.c', encoding='utf-8').read()

def rep(old, new, tag):
    global src
    if old not in src:
        raise SystemExit('ANCHOR NOT FOUND: ' + tag + ' -> ' + repr(old[:60]))
    src = src.replace(old, new, 1)
    print('ok:', tag)

# 1) Mem 加累计能量
rep('    int8_t  lastDir;\n} Mem;',
    '    int8_t  lastDir;\n    long long sumE;   /* cumulative energy this game (hard-mode detection) */\n} Mem;',
    'Mem.sumE')

# 2) 每回合累计 + 困难模式判定
rep('const int E = s->energy, round = s->round;',
    'const int E = s->energy, round = s->round;\n'
    '    m->sumE += (long long)E;\n'
    '    int avgSoFar = (int)(m->sumE / (round > 0 ? round : 1));\n'
    '    int hard = (round > HARD_AFTER && avgSoFar < HARD_AVG);',
    'sumE/hard')

# 3) 困难局降进攻阈值
rep('int attack = (atk_target >= 0) && (atk_gain >= 60);',
    'int attack = (atk_target >= 0) && (atk_gain >= (hard ? HARD_ATK : 60));',
    'attack')

# 4) 参数
rep('#ifndef DMAX',
    '#ifndef HARD_AFTER\n#define HARD_AFTER 200\n#endif\n'
    '#ifndef HARD_AVG\n#define HARD_AVG 320\n#endif\n'
    '#ifndef HARD_ATK\n#define HARD_ATK 40\n#endif\n'
    '#ifndef DMAX',
    'params')

# 5) 版本头
src = src.replace('* VERSION  : v3   (2026-11-25)   [v3: 进攻阈值 18->60，只在肥羊时出手]',
                  '* VERSION  : v4   (2026-11-25)   [v3: attack 60; v4: hard-mode lowers it]')

io.open('bot_deepseek_v4.c', 'w', encoding='utf-8').write(src)
print('wrote bot_deepseek_v4.c')

for tag, atk, avg in (('v4_h45a360', 45, 360), ('v4_h35a320', 35, 320)):
    v = src
    v = re.sub(r'#define HARD_ATK \d+', '#define HARD_ATK %d' % atk, v)
    v = re.sub(r'#define HARD_AVG \d+', '#define HARD_AVG %d' % avg, v)
    fn = 'bot_deepseek_%s.c' % tag
    io.open(fn, 'w', encoding='utf-8').write(v)
    print('wrote', fn)
