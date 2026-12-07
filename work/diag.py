import base64, re, os

def report(path):
    print('=' * 50)
    print('FILE:', path)
    if not os.path.exists(path):
        print('  MISSING')
        return
    html = open(path, encoding='utf-8', errors='replace').read()
    print('  size:', len(html), 'bytes')
    print('  has marker __TRACE_B64__:', '__TRACE_B64__' in html)
    m = re.search(r'const EMBEDDED = "([A-Za-z0-9+/=]*)";', html)
    if not m:
        print('  EMBEDDED literal not found')
        return
    b64 = m.group(1)
    print('  embedded b64 length:', len(b64))
    if len(b64) < 100:
        print('  -> EMPTY (no trace embedded): this is the TEMPLATE, not a replay')
        return
    raw = base64.b64decode(b64)
    text = raw.decode('utf-8', errors='replace')
    lines = text.split('\n')
    print('  decoded:', len(raw), 'bytes, lines:', len(lines))
    print('  line0:', repr(lines[0][:40]))
    print('  walls line len:', len(lines[1].strip()) if len(lines) > 1 else 'n/a')
    print('  names:', lines[2].strip()[:100] if len(lines) > 2 else 'n/a')
    nf = sum(1 for l in lines if l.startswith('F '))
    np_ = sum(1 for l in lines if l.startswith('p '))
    nr = sum(1 for l in lines if l.startswith('r'))
    print('  F lines:', nf, ' p lines:', np_, ' r lines:', nr)
    # 解析第一帧
    for i, l in enumerate(lines):
        if l.startswith('F '):
            print('  first frame:', repr(l))
            for j in range(i + 1, min(i + 5, len(lines))):
                print('     ', repr(lines[j]))
            break

report('replay.html')
report('view.html')
