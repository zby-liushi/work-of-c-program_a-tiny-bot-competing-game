// server.js —— 本地 PvP Arena 服务（网页选 bot -> 编译 -> 跑 -> 出分/回放）
// 用法: node server.js [--no-open] [--port 8731]
const http = require('http');
const fs = require('fs');
const path = require('path');
const { spawn } = require('child_process');

const WORK = __dirname;
const BOTS_DIR = path.join(WORK, 'bots');
const WEB_DIR = path.join(WORK, 'web');

let PORT = 8731;
let OPEN = true;
for (let i = 2; i < process.argv.length; i++) {
  if (process.argv[i] === '--no-open') OPEN = false;
  else if (process.argv[i] === '--port' && process.argv[i + 1]) PORT = parseInt(process.argv[++i], 10);
}

function looksLikeBot(abs) {
  try {
    const t = fs.readFileSync(abs, 'utf8');
    if (/(^|\n)\s*(int|void)\s+main\s*\(/.test(t)) return false;
    if (t.indexOf('execute_strategy') < 0) return false;
    return true;
  } catch (e) {
    return false;
  }
}

function listBots() {
  const out = [];
  const add = (rel) => {
    const abs = path.join(WORK, rel);
    if (fs.existsSync(abs) && looksLikeBot(abs)) out.push(rel);
  };
  add('bot_deepseek_v6.c');
  add('bot_kimi_v1.c');
  add('new_api/starter_bot.c');
  add('../代码/bot_gpt.c');
  if (fs.existsSync(BOTS_DIR)) {
    for (const f of fs.readdirSync(BOTS_DIR)) {
      if (/\.c$/i.test(f)) add('bots/' + f);
    }
  }
  return Array.from(new Set(out));
}

function contentType(p) {
  if (p.endsWith('.html')) return 'text/html; charset=utf-8';
  if (p.endsWith('.js')) return 'application/javascript; charset=utf-8';
  if (p.endsWith('.css')) return 'text/css; charset=utf-8';
  return 'application/octet-stream';
}

function send(res, code, type, body) {
  res.writeHead(code, { 'Content-Type': type, 'Cache-Control': 'no-store' });
  res.end(body);
}

function buildReplay() {
  const tplPath = path.join(WORK, 'view.html');
  const tracePath = path.join(WORK, 'game.trace');
  if (!fs.existsSync(tplPath) || !fs.existsSync(tracePath)) return false;
  const tpl = fs.readFileSync(tplPath, 'utf8');
  const b64 = fs.readFileSync(tracePath).toString('base64');
  fs.writeFileSync(path.join(WORK, 'replay.html'), tpl.split('__TRACE_B64__').join(b64));
  return true;
}

function runMatch(q, res) {
  const bots = (q.get('bots') || '').split(',').map(s => s.trim()).filter(Boolean);
  if (bots.length === 0) return send(res, 400, 'text/plain; charset=utf-8', 'no bots selected');
  const players = Number(q.get('players') ?? bots.length);
  if (!Number.isInteger(players) || players < 2 || players > 16 || bots.length > players) {
    return send(res, 400, 'text/plain; charset=utf-8', '请选择 2–16 个席位，且席位数不能少于所选 bot 数。');
  }
  const profile = q.get('p') || '-1';
  const maps = q.get('m') || '3';
  const seed = q.get('s') || '1';
  const wantReplay = q.get('replay') === '1';

  const args = ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', path.join(WORK, 'run.ps1'),
                '-p', profile, '-m', maps, '-s', seed, '-players', String(players)];
  if (wantReplay) args.push('-trace');
  args.push(...bots);

  const outFile = path.join(WORK, '_run_out.txt');
  const errFile = path.join(WORK, '_run_err.txt');
  const fdOut = fs.openSync(outFile, 'w');
  const fdErr = fs.openSync(errFile, 'w');

  const child = spawn('powershell', args, { cwd: WORK, stdio: ['ignore', fdOut, fdErr] });

  child.on('error', (e) => {
    try { fs.closeSync(fdOut); } catch (_) {}
    try { fs.closeSync(fdErr); } catch (_) {}
    send(res, 500, 'text/plain; charset=utf-8', 'spawn failed: ' + e.message);
  });

  child.on('close', (code) => {
    try { fs.closeSync(fdOut); } catch (_) {}
    try { fs.closeSync(fdErr); } catch (_) {}
    let out = '';
    try { out += fs.readFileSync(outFile, 'utf8'); } catch (_) {}
    try {
      const e = fs.readFileSync(errFile, 'utf8');
      if (e.trim()) out += '\n[stderr]\n' + e;
    } catch (_) {}
    let replayOk = false;
    if (wantReplay && code === 0) replayOk = buildReplay();
    const head = 'exit=' + code + (replayOk ? ' replay=ok' : '') + '\n\n';
    send(res, 200, 'text/plain; charset=utf-8', head + out);
  });
}

function upload(req, q, res) {
  const rawName = q.get('name') || 'upload.c';
  let name = path.basename(rawName);
  if (!/\.c$/i.test(name)) name += '.c';
  const chunks = [];
  req.on('data', (c) => chunks.push(c));
  req.on('end', () => {
    try {
      fs.mkdirSync(BOTS_DIR, { recursive: true });
      fs.writeFileSync(path.join(BOTS_DIR, name), Buffer.concat(chunks));
      send(res, 200, 'application/json; charset=utf-8', JSON.stringify({ ok: true, file: 'bots/' + name }));
    } catch (e) {
      send(res, 500, 'application/json; charset=utf-8', JSON.stringify({ ok: false, error: e.message }));
    }
  });
}

const server = http.createServer((req, res) => {
  const u = new URL(req.url, 'http://localhost:' + PORT);
  const p = u.pathname;
  try {
    if (p === '/' || p === '/index.html') {
      const html = fs.readFileSync(path.join(WEB_DIR, 'index.html'));
      return send(res, 200, 'text/html; charset=utf-8', html);
    }
    if (p === '/api/bots') {
      return send(res, 200, 'application/json; charset=utf-8', JSON.stringify(listBots()));
    }
    if (p === '/api/upload' && req.method === 'POST') return upload(req, u.searchParams, res);
    if (p === '/api/run') return runMatch(u.searchParams, res);
    if (p === '/replay.html') {
      const f = path.join(WORK, 'replay.html');
      if (!fs.existsSync(f)) return send(res, 404, 'text/plain; charset=utf-8', 'no replay yet, run a match with replay first');
      return send(res, 200, 'text/html; charset=utf-8', fs.readFileSync(f));
    }
    if (p === '/game.trace') {
      const f = path.join(WORK, 'game.trace');
      if (!fs.existsSync(f)) return send(res, 404, 'text/plain; charset=utf-8', 'no trace');
      return send(res, 200, 'text/plain; charset=utf-8', fs.readFileSync(f));
    }
    send(res, 404, 'text/plain; charset=utf-8', 'not found: ' + p);
  } catch (e) {
    send(res, 500, 'text/plain; charset=utf-8', String(e && e.stack || e));
  }
});

server.listen(PORT, '127.0.0.1', () => {
  const url = 'http://127.0.0.1:' + PORT + '/';
  console.log('PvP Arena server listening on ' + url);
  console.log('press Ctrl+C to stop');
  if (OPEN) {
    try {
      spawn('cmd', ['/c', 'start', '', url], { stdio: 'ignore', detached: false });
    } catch (_) {}
  }
});

server.on('error', (e) => {
  if (e && e.code === 'EADDRINUSE') {
    console.error('port ' + PORT + ' busy, try: node server.js --port 8732');
  } else {
    console.error(e);
  }
  process.exit(1);
});
