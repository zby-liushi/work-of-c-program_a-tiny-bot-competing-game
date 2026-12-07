// test_view_js.js —— 用打桩 DOM 真跑 replay.html 里的脚本（补齐浏览器全局 atob/btoa）
const fs = require('fs');
const vm = require('vm');
const path = require('path');

const html = fs.readFileSync(path.join(__dirname, 'replay.html'), 'utf8');
const m = html.match(/<script>([\s\S]*?)<\/script>/);
if (!m) { console.log('NO SCRIPT FOUND'); process.exit(1); }
const code = m[1];
console.log('extracted code length:', code.length);
console.log('contains EMBEDDED:', code.indexOf('EMBEDDED') >= 0);
console.log('contains atob:', code.indexOf('atob') >= 0);
console.log('tail:', JSON.stringify(code.slice(-120)));

let fillRectCount = 0, arcCount = 0;

const ctx = {
  fillStyle: '', strokeStyle: '', lineWidth: 1,
  fillRect() { fillRectCount++; },
  beginPath() {}, arc() { arcCount++; }, fill() {}, stroke() {},
  moveTo() {}, lineTo() {},
};

function makeEl(id) {
  return {
    id, style: {}, textContent: '', innerHTML: '', value: 0, max: 0,
    width: 480, height: 480, children: [],
    classList: { toggle() {}, add() {} },
    querySelector() { return { style: {}, textContent: '' }; },
    appendChild() {}, getContext() { return ctx; },
    addEventListener() {}, click() {},
  };
}
const els = {};
const document = {
  getElementById(id) { return (els[id] = els[id] || makeEl(id)); },
  querySelectorAll() { return []; },
  createElement() { return makeEl('new'); },
};

const sandbox = {
  document,
  window: { open() {} },
  TextEncoder,
  atob: (s) => Buffer.from(s, 'base64').toString('binary'),
  btoa: (s) => Buffer.from(s, 'binary').toString('base64'),
  FileReader: function () {},
  setInterval: () => 0,
  clearInterval: () => {},
  console,
};
sandbox.globalThis = sandbox;

try {
  vm.createContext(sandbox);
  vm.runInContext(code, sandbox, { timeout: 30000 });
  console.log('script executed without throwing');
} catch (e) {
  console.log('RUNTIME ERROR:', e && e.message);
}

console.log('fillRect calls:', fillRectCount, '(expect >= 3600)');
console.log('arc calls:', arcCount, '(expect 16 for first frame)');
console.log('info:', JSON.stringify(els['info'] ? els['info'].textContent : undefined));
console.log('roundLabel:', JSON.stringify(els['roundLabel'] ? els['roundLabel'].textContent : undefined));
console.log('slider.max:', els['slider'] ? els['slider'].max : '(no slider)');
