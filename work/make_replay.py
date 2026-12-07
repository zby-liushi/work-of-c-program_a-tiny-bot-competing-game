import base64, sys

def make(trace_path, template_path, out_path):
    tpl = open(template_path, encoding='utf-8').read()
    trace = open(trace_path, 'rb').read()
    b64 = base64.b64encode(trace).decode('ascii')
    if '__TRACE_B64__' not in tpl:
        raise SystemExit('template missing marker __TRACE_B64__')
    out = tpl.replace('__TRACE_B64__', b64)
    open(out_path, 'w', encoding='utf-8').write(out)
    print('wrote', out_path, len(out), 'bytes, trace', len(trace), 'bytes -> b64', len(b64))

if __name__ == '__main__':
    make('game.trace', 'view.html', 'replay.html')
