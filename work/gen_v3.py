import io, re

src = io.open('bot_deepseek_v2.c', encoding='utf-8').read()
old = 'int attack = (atk_target >= 0) && (atk_gain > loss_risk + 12) && (atk_gain >= 18);'
if old not in src:
    raise SystemExit('attack line not found')

for thr in (30, 60, 90):
    new = 'int attack = (atk_target >= 0) && (atk_gain >= %d); (void)loss_risk;' % thr
    open('bot_deepseek_v2_a%d.c' % thr, 'w', encoding='utf-8').write(src.replace(old, new))
    print('wrote bot_deepseek_v2_a%d.c' % thr)
