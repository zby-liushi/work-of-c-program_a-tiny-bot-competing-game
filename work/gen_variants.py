import io, re

src = io.open('bot_v2.c', encoding='utf-8').read()
if not re.search(r'#define DENS_SCARCE \d+', src):
    raise SystemExit('DENS_SCARCE not found')

for v in (120, 160, 200):
    out = re.sub(r'#define DENS_SCARCE \d+', '#define DENS_SCARCE %d' % v, src)
    fn = 'bot_v2_ds%d.c' % v
    io.open(fn, 'w', encoding='utf-8').write(out)
    print('wrote', fn)
print('baseline stays bot_v2.c (DENS_SCARCE 48)')
