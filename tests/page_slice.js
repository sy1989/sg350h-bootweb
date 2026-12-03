// Node harness for the browser-side slicing of a whole-flash dump.
//
// The page has to cut a 256 MiB (or 264 MiB with spare) dump into per-partition
// requests the device can take, skipping the blocks its write policy protects.
// That arithmetic is the only thing standing between a dump and a shifted
// image, so it is exercised here against the REAL partition table: the Python
// test writes /api/state's JSON to a temp file and compares the plan with the
// C table. No browser, no network, no DOM beyond a stub.
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const html = fs.readFileSync(path.join(__dirname, '..', 'web', 'index.html'), 'utf8');
const match = html.match(/<script>([\s\S]*)<\/script>/);
if (!match) throw new Error('no inline script found');

function stub() {
  return {
    textContent: '', className: '', hidden: false, value: '', disabled: false,
    checked: false, files: [], firstChild: null, scrollTop: 0, scrollHeight: 0,
    dataset: {}, classList: {toggle() {}, add() {}, remove() {}},
    appendChild() {}, removeChild() {}, set onclick(fn) {}, set onchange(fn) {},
    set oninput(fn) {}, set onerror(fn) {},
  };
}
const document = {
  getElementById: () => stub(), createElement: () => stub(),
  documentElement: {dataset: {}}, title: '', hidden: true, addEventListener() {},
};
const sandbox = {
  document,
  window: {matchMedia: () => ({matches: false})},
  localStorage: {getItem: () => null, setItem() {}},
  matchMedia: () => ({matches: false}),
  fetch: async () => { throw new Error('offline'); },
  console, Date, JSON, Math, Promise, Uint8Array, Error,
  setTimeout: () => 0, clearTimeout() {}, XMLHttpRequest: function () {},
};
sandbox.globalThis = sandbox;
vm.createContext(sandbox);
vm.runInContext(match[1] + `
;globalThis.__api = {wholeKind, writableRuns, buildPlan, geom, setState(v) { state = v; }};`,
  sandbox);

const api = sandbox.__api;
const state = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));
api.setState(state);
const g = api.geom();
const flash = state.flash_bytes;

const kinds = {
  pad: api.wholeKind(flash),
  oob64: api.wholeKind(flash / g.page * (g.page + 64)),
  oob128: api.wholeKind(flash / g.page * (g.page + 128)),
  partition: api.wholeKind(flash / 2),
};
const parts = state.partitions;
const pad = api.buildPlan(parts, kinds.pad, true);
const oob = api.buildPlan(parts, kinds.oob64, true);
const single = api.buildPlan([parts.find(p => p.name === 'kernel1')], {oob: 0, stride: g.page}, false);

function summary(plan) {
  return {
    count: plan.length,
    total: plan.reduce((a, q) => a + q.imgLen, 0),
    data: plan.reduce((a, q) => a + q.len, 0),
    maxLen: plan.reduce((a, q) => Math.max(a, q.len), 0),
    requests: plan,
  };
}
console.log(JSON.stringify({
  geometry: g, kinds,
  runs: Object.fromEntries(parts.map(p => [p.name, api.writableRuns(p)])),
  pad: summary(pad), oob: summary(oob), single: summary(single),
}));
