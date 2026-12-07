import io, re, sys

src = io.open('bot_deepseek_v2.c', encoding='utf-8').read()

variants = {
    'bot_deepseek_v2_d5.c':  {'DMAX': 5},
    'bot_deepseek_v2_d7.c':  {'DMAX': 7},
    'bot_deepseek_v2_d10.c': {'DMAX': 10},
    'bot_deepseek_v2_r150.c': {'RESERVE_E': 150, 'RESERVE_D': 2},
    'bot_deepseek_v2_d7r150.c': {'DMAX': 7, 'RESERVE_E': 150, 'RESERVE_D': 2},
}

for fn, over in variants.items():
    out = src
    for k, v in over.items():
        out = re.sub(r'#define %s \d+' % k, '#define %s %d' % (k, v), out)
    io.open(fn, 'w', encoding='utf-8').write(out)
    print('wrote', fn, over)
