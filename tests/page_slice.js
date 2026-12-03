// Node harness for the browser-side arithmetic of the restore page.
//
// The page has to recognise a whole-flash dump (256 MiB, or 256 MiB plus one
// spare per page), cut it into per-partition requests the device can take, and
// skip the blocks its write policy protects. That arithmetic is the only thing
// standing between a dump and a shifted image, so it is exercised here against
// the REAL partition table: the Python test writes /api/state's JSON to a temp
// file and compares the plan with the C table. No browser, no DOM.
const fs = require('fs');
const path = require('path');

const api = require(path.join(__dirname, '..', 'web', 'core.js'));
const state = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));
const g = api.geom(state);
const cap = Math.min(state.upload_capacity || 16 * 1024 * 1024, 16 * 1024 * 1024);
const flash = state.flash_bytes;

const kinds = {
  pad: api.wholeKind(flash, g),
  oob64: api.wholeKind(flash / g.page * (g.page + 64), g),
  oob128: api.wholeKind(flash / g.page * (g.page + 128), g),
  partition: api.wholeKind(flash / 2, g),
};
const parts = state.partitions;
const pad = api.plan(parts, kinds.pad, true, g, cap);
const oobKind = kinds.oob64 || kinds.oob128;
const oob = oobKind ? api.plan(parts, oobKind, true, g, cap) : [];
const single = api.plan([parts.find(p => p.name === 'kernel1')], {oob: 0, stride: g.page}, false, g, cap);
// A custom firmware that stops part-way into its last block (the field kernel
// FIT, 0x6ea800): the page must ask for exactly the bytes that exist and mark
// that last request "_pad" so the device is allowed to fill the block tail.
const firmware = api.plan([parts.find(p => p.name === 'kernel1')], {oob: 0, stride: g.page},
                          false, g, cap, 0x6ea800);

function summary(plan) {
  return {
    count: plan.length,
    total: plan.reduce((a, q) => a + q.imgLen, 0),
    data: plan.reduce((a, q) => a + q.len, 0),
    maxLen: plan.reduce((a, q) => Math.max(a, q.len), 0),
    requests: plan,
  };
}

// The size table the page shows the user, for the shapes a file can take.
const kernel1 = parts.find(p => p.name === 'kernel1');
const boot = parts.find(p => p.name === 'boot');
const env = parts.find(p => p.name === 'env');
const files = {
  padbad: api.fileKind(kernel1.size, kernel1, g, cap),
  skipbad: api.fileKind(env.size - g.erase, env, g, cap),
  oob: api.fileKind(kernel1.size / g.page * (g.page + g.oob), kernel1, g, cap),
  oobOther: api.fileKind(kernel1.size / g.page * (g.page + (g.oob === 128 ? 64 : 128)),
                         kernel1, g, cap),
  rawSkipbad: api.fileKind(boot.size - g.erase, boot, g, cap),
  short: api.fileKind(kernel1.size - 1, kernel1, g, cap),
  firmware: api.fileKind(0x6ea800, kernel1, g, cap),
};

console.log(JSON.stringify({
  geometry: g, kinds, files,
  runs: Object.fromEntries(parts.map(p => [p.name, api.writableRuns(p, g)])),
  pad: summary(pad), oob: summary(oob), single: summary(single),
  firmware: Object.assign(summary(firmware), {last: firmware[firmware.length - 1]}),
}));
