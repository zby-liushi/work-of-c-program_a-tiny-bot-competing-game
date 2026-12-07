import io

src = io.open('bot_deepseek_v2.c', encoding='utf-8').read()
old = 'int attack = (atk_target >= 0) && (atk_gain > loss_risk + 12) && (atk_gain >= 18);'
if old not in src:
    raise SystemExit('attack line not found')

variants = {
    'bot_deepseek_v2_a75.c': 'int attack = (atk_target >= 0) && (atk_gain >= 75); (void)loss_risk;',
    'bot_deepseek_v2_ar.c':  'int attack = (atk_target >= 0) && (atk_gain >= 60 || (E < 220 && atk_gain >= 25)); (void)loss_risk;',
    'bot_deepseek_v2_a45.c': 'int attack = (atk_target >= 0) && (atk_gain >= 45); (void)loss_risk;',
}
for fn, new in variants.items():
    open(fn, 'w', encoding='utf-8').write(src.replace(old, new))
    print('wrote', fn)
