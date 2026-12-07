import base64, re

html = open('replay.html', encoding='utf-8').read()
m = re.search(r'const EMBEDDED = "([A-Za-z0-9+/=]+)";', html)
assert m, 'marker not found'
b64 = m.group(1)
decoded = base64.b64decode(b64)
orig = open('game.trace', 'rb').read()
print('embedded b64 chars:', len(b64))
print('round-trip matches game.trace:', decoded == orig)

s = re.search(r'<script>(.*)</script>', html, re.S).group(1)
open('_check.js', 'w', encoding='utf-8').write(s)
print('script extracted:', len(s), 'chars')
