'use strict';
/* Geometry, format detection and request slicing for the restore page.
 *
 * Pure functions only -- no DOM, no fetch, no timers. app.js owns the UI and
 * the uploads; this file owns the arithmetic that decides WHICH bytes go to
 * which partition offset. tests/page_slice.js requires it directly and runs it
 * against the real C partition table, so a wrong offset fails a test instead
 * of shifting an image on the device.
 *
 * Everything here follows the device, not a hard-coded chip: page, erase and
 * spare sizes come from /api/state (the live mtd_info). The spare size is a
 * property of the NAND part (64 B parallel, 128 B SPI-NAND); an OOB dump is
 * only accepted for the carrier it was taken from.
 */
(function (root) {
  const DEFAULTS = {flash: 0x10000000, page: 2048, erase: 0x20000};

  /* /api/state -> the numbers every other function needs. */
  function geom(state) {
    const s = state || {};
    return {
      flash: s.flash_bytes || DEFAULTS.flash,
      page: s.page_bytes || DEFAULTS.page,
      erase: s.erase_bytes || DEFAULTS.erase,
      /* 0 = the device did not report the chip's spare size (older firmware
       * or a host test). Only then are 64 and 128 both probed. */
      oob: s.oob_bytes || 0,
    };
  }

  function spares(g) { return g.oob ? [g.oob] : [64, 128]; }

  /* Whole-flash dump: exactly the flash, or the same with a spare area on
   * every page. Anything else is one partition's backup. */
  function wholeKind(size, g) {
    if (!size) return null;
    if (size === g.flash) return {oob: 0, stride: g.page};
    const pages = g.flash / g.page;
    for (const oob of spares(g))
      if (size === pages * (g.page + oob)) return {oob: oob, stride: g.page + oob};
    return null;
  }

  /* Erase-block runs of a partition the write policy allows. The running image
   * protects the U-Boot code and its own flash window, so those are holes. */
  function writableRuns(p, g) {
    const es = g.erase, out = [];
    let at = 0;
    const cuts = (p.protected || []).slice().sort((a, b) => a.offset - b.offset);
    for (const c of cuts) {
      if (c.offset > at) out.push({start: at, size: c.offset - at});
      if (c.offset + c.size > at) at = c.offset + c.size;
    }
    if (at < p.size) out.push({start: at, size: p.size - at});
    return out.filter(r => r.size >= es && r.start % es === 0 && r.size % es === 0);
  }

  /* Cut a dump into the requests the device can take: per writable run, per
   * upload buffer, never overlapping and never across a protected hole.
   * abs addresses are flash-relative; the FILE offset equals them only for a
   * whole dump -- a single-partition file starts at its own partition. */
  function plan(parts, kind, whole, g, cap) {
    const es = g.erase;
    const maxBlocks = Math.max(1, Math.floor(cap / es));
    const used = new Uint8Array(Math.ceil(g.flash / es)), out = [];
    for (const p of parts.slice().sort((a, b) => a.offset - b.offset)) {
      for (const r of writableRuns(p, g)) {
        let i = 0;
        while (i < r.size) {
          const abs = p.offset + r.start + i;
          const off = whole ? abs : (r.start + i);
          const b0 = Math.floor(abs / es);
          let n = 0;
          while (i + n * es < r.size && n < maxBlocks && !used[b0 + n]) n++;
          if (!n) { i += es; continue; }
          for (let k = 0; k < n; k++) used[b0 + k] = 1;
          const len = n * es;
          out.push({name: p.name, mode: kind.oob ? 'oob' : 'padbad',
                    offset: r.start + i, len: len,
                    imgStart: kind.oob ? Math.floor(off / g.page) * kind.stride : off,
                    imgLen: kind.oob ? (len / g.page) * kind.stride : len});
          i += len;
        }
      }
    }
    return out;
  }

  /* One partition's backup -> how it must be written. Same size table the
   * firmware applies in bw_restore_validate(), so the page can explain the
   * decision before a byte is uploaded; the device still re-checks it. */
  function fileKind(size, part, g, cap) {
    const page = g.page, es = g.erase;
    if (!size || !part) return {ok: false, mode: '', note: ''};
    const head = part.name + '：' + size + ' 字节，分区 ' + part.size + ' 字节 → ';
    if (size === part.size)
      return {ok: true, mode: 'padbad', oob: 0, stride: page,
              note: head + '相等：padbad（绝对偏移写，超过单包上限自动切片）'};
    if (size < part.size) {
      if (size % es)
        return {ok: false, mode: '',
                note: head + '更小且未按 ' + (es / 1024) + ' KiB 对齐（差 ' +
                      (es - size % es) + ' 字节到整块边界）：备份必须整块对齐，请重新 dump 整个分区'};
      if (size > cap)
        return {ok: false, mode: 'skipbad',
                note: head + '紧凑（skipbad）备份超过单包上限，紧凑写不能切片：请改用 padbad 或整片备份'};
      if (part.raw)
        return {ok: false, mode: 'skipbad',
                note: head + '更小且块对齐：skipbad，但该分区按固定偏移读，紧凑写会移动内容：服务端会拒绝'};
      return {ok: true, mode: 'skipbad', oob: 0, stride: page,
              note: head + '更小且块对齐：skipbad（紧凑写，' + (size / es) + ' 块）'};
    }
    const pages = part.size / page;
    for (const oob of spares(g))
      if (size === pages * (page + oob))
        return {ok: true, mode: 'oob', oob: oob, stride: page + oob,
                note: head + '逐页 ' + page + '+' + oob + '：oob（OOB 只作坏块名册，超过单包上限自动切片）'};
    return {ok: false, mode: '',
            note: head + '更大但不是本芯片的整片 OOB（页数×(' + page + '+' +
                  spares(g).join('/') + ')），也不是整片 dump：服务端会拒绝'};
  }

  const api = {geom: geom, spares: spares, wholeKind: wholeKind,
               writableRuns: writableRuns, plan: plan, fileKind: fileKind};
  root.BWCore = api;
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
})(typeof globalThis !== 'undefined' ? globalThis : this);
