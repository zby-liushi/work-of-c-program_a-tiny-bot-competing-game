import random

random.seed(2026)
N = 400
lines = []

for i in range(N):
    if i < 20:
        energy = i % 6                      # 0..5 极端低能量
    elif i < 30:
        energy = 500                        # 满能量
    else:
        energy = random.choice([20, 50, 100, 150, 200, 300, 400, 500])

    allwall = 20 <= i < 26                  # 全墙
    pc = 0 if 26 <= i < 36 else random.randint(0, 15)
    rnd = random.choice([1, 2, 50, 499, 500, 999, 1000])
    x = random.randint(0, 59)
    y = random.randint(0, 59)

    lines.append('STATE')
    lines.append('%d %d %d %d %d %d %d' % (rnd, i % 16, x, y, energy, 12345 + i, pc))

    for ty in range(15):
        for tx in range(15):
            if allwall:
                w, r = 1, 0
            else:
                if random.random() < 0.08:
                    w, r = 1, 0
                else:
                    w = 0
                    r = random.choice([0] * 9 + [10, 20, 30, 40, 50])
            lines.append('%d %d' % (w, r))

    for k in range(pc):
        dx = random.randint(-7, 7)
        dy = random.randint(-7, 7)
        if random.random() < 0.4:           # 相当一部分贴脸
            dx = random.choice([-1, 0, 1])
            dy = random.choice([-1, 0, 1])
            if dx == 0 and dy == 0:
                dx = 1
        lines.append('%d %d %d %d %d' % (k, dx, dy, random.randint(1, 3), 0))

lines.append('END')
open('states.txt', 'w').write('\n'.join(lines) + '\n')
print('generated states:', N)
