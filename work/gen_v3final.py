import io

src = io.open('bot_deepseek_v2.c', encoding='utf-8').read()

old = 'int attack = (atk_target >= 0) && (atk_gain > loss_risk + 12) && (atk_gain >= 18);'
new = ('/* v3: 只在"肥羊"（预估可得 >= 60 能量，即目标约 200+ 能量）时才进攻。\n'
       '     * 阈值降到 45 会频繁招致反击（实测 robbed 29 -> 377），直接崩盘；\n'
       '     * 提到 60 后 avgS +39 回合、sdA -31%，因为它给"坏局"提供了保底能量。 */\n'
       '    int attack = (atk_target >= 0) && (atk_gain >= 60);\n'
       '    (void)loss_risk;')
assert old in src, 'attack line not found'
src = src.replace(old, new)

src = src.replace('* VERSION  : v2   (2026-11-25)',
                  '* VERSION  : v3   (2026-11-25)   [v3: 进攻阈值 18->60，只在肥羊时出手]')

io.open('bot_deepseek_v3.c', 'w', encoding='utf-8').write(src)
print('wrote bot_deepseek_v3.c')
print('header ok:', 'VERSION  : v3' in src)
