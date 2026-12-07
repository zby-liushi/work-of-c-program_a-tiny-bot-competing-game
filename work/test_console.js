const fs = require('fs');
const vm = require('vm');

const html = fs.readFileSync('web/index.html', 'utf8');
const code = html.match(/<script>([\s\S]*?)<\/script>/)[1];

let sample = fs.readFileSync('out_sample.txt', 'utf16le');
sample = sample.replace(/^\uFEFF/, '');

const els = {};
const ctx2 = new Proxy({}, { get: () => () => {}, set: () => true });
function el(id) {
  if (!els[id]) {
    els[id] = {
      id, innerHTML: '', textContent: '', value: '0', max: 0, width: 480, children: [], style: {},
      classList: { toggle() {}, add() {} },
      querySelector() { return { style: {}, textContent: '' }; },
      appendChild() {}, getContext() { return ctx2; }, addEventListener() {}, click() {},
    };
  }
  return els[id];
}
const document = {
  getElementById: el,
  querySelectorAll: () => [],
  createElement: () => el('tmp'),
};
const sandbox = {
  document, window: { open() {} }, TextEncoder,
  atob: s => Buffer.from(s, 'base64').toString('binary'),
  FileReader: function () {}, setInterval: () => 0, clearInterval: () => {},
  console, fetch: async () => ({ text: async () => '', json: async () => [] }),
};
vm.createContext(sandbox);
vm.runInContext(code, sandbox);

sandbox.renderConsole(sample);
const out = els['out'].innerHTML;

console.log('sample chars:', sample.length);
console.log('rendered html length:', out.length);
console.log('has ranking title:', out.includes('最终排名'));
console.log('has map title:', out.includes('单图分'));
console.log('table count:', (out.match(/<table/g) || []).length);
console.log('row count:', (out.match(/<tr/g) || []).length);
const rows = out.match(/<tr style="border-top:1px solid #2a3142">[\s\S]*?<\/tr>/g) || [];
console.log('data rows:', rows.length);
if (rows.length) {
  const cells = rows[0].match(/>([^<]*)</g) || [];
  console.log('first row:', cells.map(s => s.replace(/[<>]/g, '')).filter(Boolean).join(' | '));
}
console.log('rank ok:', rows.length >= 4 && rows[0].includes('bot_deepseek_v6'));
