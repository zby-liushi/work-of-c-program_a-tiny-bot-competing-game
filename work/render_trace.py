import sys, os
from PIL import Image, ImageDraw

PALETTE = ['#e6194b','#3cb44b','#ffe119','#4363d8','#f58231','#911eb4','#46f0f0','#f032e6',
           '#bcf60c','#fabebe','#008080','#e6beff','#9a6324','#fffac8','#800000','#aaffc3']

def parse(path):
    lines = open(path, encoding='utf-8', errors='replace').read().split('\n')
    li = 0
    size, np = (int(x) for x in lines[li].split()[1:3]); li += 1
    walls = lines[li].strip(); li += 1
    names = lines[li].strip().split('|'); li += 1
    frames = []
    cur = None
    for ln in lines[li:]:
        if not ln:
            continue
        if ln[0] == 'F':
            cur = {'round': int(ln.split()[1]), 'players': [None]*np, 'res': None}
            frames.append(cur)
        elif ln[0] == 'p':
            a = ln.split()
            cur['players'][int(a[1])] = (int(a[2]), int(a[3]), int(a[4]), int(a[5]))
        elif ln[0] == 'r':
            cur['res'] = {}
            for p in ln[2:].split():
                i, q = p.split(':')
                cur['res'][int(i)] = int(q)
    return size, np, walls, names, frames

def render(frames, walls, size, np, round_no, out):
    # 找最接近的快照资源
    f = None
    for fr in frames:
        if fr['round'] == round_no:
            f = fr
            break
    if f is None:
        return
    res = f['res']
    if res is None:
        for fr in frames:
            if fr['round'] <= round_no and fr['res'] is not None:
                res = fr['res']
    cell = 8
    W = H = size * cell
    img = Image.new('RGB', (W, H), '#1a1a1a')
    d = ImageDraw.Draw(img)
    for y in range(size):
        for x in range(size):
            idx = y * size + x
            if walls[idx] == '1':
                d.rectangle([x*cell, y*cell, x*cell+cell, y*cell+cell], fill='#000000')
            elif res is not None and idx in res:
                q = res[idx]
                g = 60 + min(190, q * 4)
                d.rectangle([x*cell, y*cell, x*cell+cell, y*cell+cell], fill=(0, g, 0))
            else:
                d.rectangle([x*cell, y*cell, x*cell+cell, y*cell+cell], fill='#151515')
    for i, p in enumerate(f['players']):
        if p is None:
            continue
        x, y, e, alive = p
        cx = x * cell + cell // 2
        cy = y * cell + cell // 2
        r = max(2, cell // 2 - 1)
        col = PALETTE[i % 16] if alive else '#555555'
        d.ellipse([cx-r, cy-r, cx+r, cy+r], fill=col, outline='#ffffff' if alive else '#111111')
    img.save(out)
    print('saved', out, 'round', round_no)

if __name__ == '__main__':
    size, np, walls, names, frames = parse('game.trace')
    print('size', size, 'players', np, 'frames', len(frames))
    os.makedirs('frames', exist_ok=True)
    rounds = sorted(set(f['round'] for f in frames))
    picks = [rounds[0], rounds[len(rounds)//4], rounds[len(rounds)//2],
             rounds[3*len(rounds)//4], rounds[-1]]
    for r in picks:
        render(frames, walls, size, np, r, f'frames/round_{r:04d}.png')
    # 名字图例
    print('names:', ' | '.join(names[:16]))
