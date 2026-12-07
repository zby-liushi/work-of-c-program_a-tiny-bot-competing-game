import sys

def check(path):
    bad = 0
    n = 0
    types = {}
    dirs = {}
    for line in open(path, 'r', encoding='ascii', errors='replace'):
        parts = line.split()
        if not parts:
            continue
        if len(parts) != 4:
            print('BAD FIELD COUNT:', line.strip())
            bad += 1
            continue
        try:
            t, d, tgt, bc = (int(parts[0]), int(parts[1]), int(parts[2]), int(parts[3]))
        except ValueError:
            print('NON NUMERIC:', line.strip())
            bad += 1
            continue
        n += 1
        types[t] = types.get(t, 0) + 1
        dirs[d] = dirs.get(d, 0) + 1
        if t < 0 or t > 4:
            print('ILLEGAL ACTION TYPE', t); bad += 1
        if d < 0 or d > 3:
            print('ILLEGAL DIRECTION', d); bad += 1
        if t in (3, 4):     # ATTACK / SHARE
            if tgt < 0 or tgt > 15:
                print('ILLEGAL TARGET', tgt); bad += 1
        if bc < 0 or bc > 0xFFFFFFFF:
            print('ILLEGAL BROADCAST', bc); bad += 1
    print('%s: %d actions, types=%s dirs=%s, violations=%d' % (path, n, types, dirs, bad))
    return bad

total = 0
for p in sys.argv[1:]:
    total += check(p)
print('TOTAL VIOLATIONS:', total)
