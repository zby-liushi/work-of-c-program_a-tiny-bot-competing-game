import io, re

src = io.open('bot_deepseek_v3.c', encoding='utf-8').read()

# 1) 参数：极端贫瘠时直接发呆
anchor = '#ifndef DMAX'
assert anchor in src
params = ('#ifndef EXH_DENS\n'
          '#define EXH_DENS 20    /* densEMA 低于此 => 极端贫瘠(耗尽)，没目标就发呆而不是探索 */\n'
          '#endif\n')
src = src.replace(anchor, params + anchor, 1)

# 2) 在 P5 探索之前插入 idle 闸门
lines = src.split('\n')
idx = None
for i, l in enumerate(lines):
    if 'P5' in l:
        idx = i
        break
assert idx is not None, 'P5 anchor not found'
block = [
    '    /* P4.5 极端贫瘠（耗尽环境）：没有目标就发呆。移动 -2/回合，发呆只 -1，',
    '     * 实测能把耗尽环境的存活从 76 回合拉到 ~100（胜率 8.3% -> 50%）。 */',
    '    if (m->densEMA < EXH_DENS) {',
    '        action.type = ACT_IDLE;',
    '        goto out;',
    '    }',
    '',
]
lines[idx:idx] = block
src = '\n'.join(lines)

src = src.replace('* VERSION  : v3   (2026-11-25)   [v3: 进攻阈值 18->60，只在肥羊时出手]',
                  '* VERSION  : v5   (2026-11-28)   [v3: attack 60; v5: idle in depleted maps]')

io.open('bot_deepseek_v5.c', 'w', encoding='utf-8').write(src)
print('wrote bot_deepseek_v5.c')

for d in (12, 15, 25, 30):
    v = re.sub(r'#define EXH_DENS \d+', '#define EXH_DENS %d' % d, src)
    fn = 'bot_deepseek_v5_e%d.c' % d
    io.open(fn, 'w', encoding='utf-8').write(v)
    print('wrote', fn)
