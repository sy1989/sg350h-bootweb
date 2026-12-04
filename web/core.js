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

  /* Protected byte ranges a file of n bytes would have to pass over, in
   * partition-relative offsets. The write path cuts them out (writableRuns)
   * and the device refuses any slice that touches them, so nothing is ever
   * written there -- but the page must SAY so before the first request. A 2 MiB
   * `boot` dump in the "code" tier is exactly this case: the U-Boot body
   * 0x20000..0x180000 and env 0x180000..0x200000 come from the file, the BTL
   * block 0x0..0x20000 stays whatever the device already has. */
  function skippedRuns(p, n) {
    const end = Math.min(n == null ? p.size : n, p.size), out = [];
    for (const c of (p.protected || []).slice().sort((a, b) => a.offset - b.offset))
      if (c.offset < end) out.push({offset: c.offset, size: Math.min(c.size, end - c.offset)});
    return out;
  }

  /* Cut a dump into the requests the device can take: per writable run, per
   * upload buffer, never overlapping and never across a protected hole.
   * abs addresses are flash-relative; the FILE offset equals them only for a
   * whole dump -- a single-partition file starts at its own partition.
   * fileBytes lets the LAST request end where the file ends: a raw firmware
   * blob need not fill its last erase block, and the device pads that block
   * with 0xFF only when the request says "_pad". Without the clamp the page
   * would ask for bytes that do not exist and the slice would fail the size
   * check. */
  function plan(parts, kind, whole, g, cap, fileBytes) {
    const es = g.erase;
    /* The device limits the UPLOADED bytes, not the flash bytes. In oob mode
     * each erase block is sent as es/page * stride bytes (page + spare), so
     * sizing by es alone would push a slice past the buffer -- e.g. 120 MiB
     * cap with 128-byte spare sends 127.5 MiB. Size by the wire length. */
    const wirePerBlock = kind.oob ? (es / g.page) * kind.stride : es;
    const maxBlocks = Math.max(1, Math.floor(cap / wirePerBlock));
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
          let len = n * es, pad = 0;
          if (!kind.oob && fileBytes != null) {
            const left = fileBytes - off;
            if (left <= 0) { i += len; continue; }
            if (left < len) { len = left; pad = (es - len % es) % es; }
          }
          out.push({name: p.name, mode: kind.oob ? 'oob' : (pad ? 'padbad_pad' : 'padbad'),
                    offset: r.start + i, len: len + pad, pad: pad,
                    imgStart: kind.oob ? Math.floor(off / g.page) * kind.stride : off,
                    imgLen: kind.oob ? (len / g.page) * kind.stride : len});
          i += len + pad;
        }
      }
    }
    return out;
  }

  /* Whole dump through the absolute-address route. Unlike plan() this does
   * NOT split at partition boundaries: the device writes [addr, addr+len) by
   * flash address, so the whole writable tail of the chip is ONE run cut only
   * by the upload buffer (and the OOB wire stride). At 144 MiB that is two
   * requests for a 270 MiB OOB dump instead of one per partition.
   * floor is the first byte the page is willing to write: 0x200000 by default
   * (the whole boot partition, including env, is left alone), 0x180000 only
   * when this build unlocked U-Boot and the operator ticked "include boot". */
  function wholeRawPlan(g, cap, fileBytes, oob, floor) {
    const es = g.erase, stride = oob ? g.page + oob : g.page;
    const wire = (es / g.page) * stride;
    const maxBlocks = Math.max(1, Math.floor(cap / wire));
    const out = [];
    for (let abs = floor || 0; abs < g.flash; ) {
      const blocks = Math.min(maxBlocks, (g.flash - abs) / es);
      let len = blocks * es;
      const imgStart = oob ? Math.floor(abs / g.page) * stride : abs;
      let imgLen = blocks * wire, pad = 0;
      if (!oob && fileBytes != null && fileBytes - abs < len) {
        const left = fileBytes - abs;
        if (left <= 0) break;
        len = left; imgLen = left; pad = (es - len % es) % es;
      }
      out.push({addr: abs, len: len + pad, pad: pad, imgStart: imgStart,
                imgLen: imgLen,
                mode: oob ? 'oob' : (pad ? 'padbad_pad' : 'padbad')});
      abs += len + pad;
    }
    return out;
  }

  /* A window that is erased (0xFF) or zero-filled (0x00) carries no content.
   * Used for the bootweb window inside "others": writing a dump whose 4 MiB
   * there is empty erases bootweb and puts nothing back.
   * Spare bytes are skipped -- in an OOB dump the spare area holds bad-block
   * markers, and a page of 0xFF data next to a 0xFF marker is still empty. */
  function blankBytes(buf, stride, page) {
    let ff = true, zero = true;
    for (let i = 0; i < buf.length; i++) {
      if (i % stride >= page) continue;
      const b = buf[i];
      if (b !== 0xff) { ff = false; if (b !== 0) zero = false; }
      if (!ff && !zero) return false;
    }
    return true;
  }

  /* Where the bootweb window sits inside a file, or null when the file stops
   * before it (a short image cannot erase that window, so nothing to warn
   * about). rel is the window's offset INSIDE the file: 0x100000 for a
   * partition-sized "others" dump, 0x4300000 for a whole-flash dump, whose
   * offsets are absolute. stride is page+spare when the dump carries OOB, so
   * the byte position of a page depends on the shape of the file. */
  function windowSlice(rel, stride, page, fileBytes, win) {
    if (!(rel >= 0 && page > 0 && stride >= page && win > 0)) return null;
    const start = Math.floor(rel / page) * stride;
    if (start >= fileBytes) return null;
    const pages = Math.min(win / page, Math.floor((fileBytes - start) / stride));
    if (pages < 1) return null;
    return {start: start, len: pages * stride};
  }

  /* One partition's backup -> how it must be written. Same size table the
   * firmware applies in bw_restore_validate(), so the page can explain the
   * decision before a byte is uploaded; the device still re-checks it.
   *
   * A file that ends part-way into an erase block is NOT refused: a custom
   * firmware (the field kernel FIT is 0x6ea800) is page-aligned but rarely
   * block-aligned, and NAND pads the tail block with 0xFF for free. The page
   * returns pad = the bytes to append and asks the user once; the upload then
   * carries the "_pad" suffix, which is the only way the device accepts it. */
  function fileKind(size, part, g, cap) {
    const page = g.page, es = g.erase;
    if (!size || !part) return {ok: false, mode: '', pad: 0, note: ''};
    const head = part.name + '：' + size + ' 字节，分区 ' + part.size + ' 字节 → ';
    const pad = (es - size % es) % es;
    const tail = pad ? '，末尾补 ' + pad + ' 字节 0xFF 到 ' + (es / 1024) + ' KiB 整块' : '';
    if (size + pad === part.size)
      return {ok: true, mode: 'padbad', oob: 0, stride: page, pad: pad,
              note: head + (pad ? '差 ' + pad + ' 字节到分区末尾' : '相等') +
                    '：padbad（绝对偏移写' + tail + '；超过单包上限自动切片）'};
    if (size < part.size) {
      if (size > cap)
        return {ok: false, mode: 'skipbad', pad: pad,
                note: head + '紧凑（skipbad）备份超过单包上限，紧凑写不能切片：请改用 padbad 或整片备份'};
      if (part.raw)
        return {ok: false, mode: 'skipbad', pad: pad,
                note: head + '更小：skipbad，但该分区按固定偏移读，紧凑写会移动内容：服务端会拒绝'};
      return {ok: true, mode: 'skipbad', oob: 0, stride: page, pad: pad,
              note: head + '更小' + (pad ? '且未按 ' + (es / 1024) + ' KiB 对齐（差 ' + pad + ' 字节）' : '且块对齐') +
                    '：skipbad（紧凑写，' + Math.ceil(size / es) + ' 块' + tail + '）'};
    }
    const pages = part.size / page;
    for (const oob of spares(g))
      if (size === pages * (page + oob))
        return {ok: true, mode: 'oob', oob: oob, stride: page + oob, pad: 0,
                note: head + '逐页 ' + page + '+' + oob + '：oob（spare 仅前两字节作坏块标记；原厂备份不支持 dumpall，通常全 0xFF，超过单包上限自动切片）'};
    return {ok: false, mode: '', pad: 0,
            note: head + '更大但不是本芯片的整片 OOB（页数×(' + page + '+' +
                  spares(g).join('/') + ')），也不是整片 dump：服务端会拒绝'};
  }

  /* --- bootcmd chain for the bootweb image -------------------------------
   * The chain is `nand read 0x93000000 <addr> <len>; bootm 0x93000000`. Both
   * halves are required: a bare `nand read` only loads bytes into RAM and the
   * board never boots the image. READLEN follows the chosen image, not a fixed
   * 0x80000: tools/mk_sg350h_img.py pads the uImage to a 128 KiB multiple and
   * grows it past 512 KiB when the binary needs it, so a bigger image needs a
   * longer `nand read` or bootm starts on a truncated payload. */
  const UPG_START = 0x4300000, UPG_END = 0x4700000, UPG_BLOCK = 0x20000;
  const UPG_HDR = 64, READLEN_MIN = 0x80000;
  const CHAIN_RE = /(nand\s+read\s+0x93000000\s+)0x[0-9a-fA-F]+\s+0x[0-9a-fA-F]+/i;
  const BOOTM_RE = /bootm\s+0x93000000/i;
  const hex = n => '0x' + n.toString(16);

  /* Read length of the image at hand: at least 512 KiB, rounded UP to whole
   * erase blocks. The packed .img is already block aligned, so this matches
   * the length a self-upgrade writes (mk_sg350h_img.py grows it past 512 KiB
   * when the binary needs the room). */
  function readLength(fileBytes) {
    const n = Number(fileBytes) || 0;
    return Math.max(READLEN_MIN, Math.ceil(n / UPG_BLOCK) * UPG_BLOCK);
  }
  /* Parse the chain's address and read length. `addr` is null with no read;
   * `len` is null when absent or not a block-aligned length >= 512 KiB. */
  function chainParts(text) {
    const m = /(?:^|[;\s])nand\s+read\s+0x93000000\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)/i.exec(text || '');
    const addr = m ? Number.parseInt(m[1], 16) : null;
    const raw = m ? Number.parseInt(m[2], 16) : 0;
    return {addr: addr, len: raw >= READLEN_MIN && !(raw % UPG_BLOCK) ? raw : null,
            bootm: BOOTM_RE.test(text || '')};
  }
  /* Address the chain really loads, or null when there is no `nand read`. */
  function chainAddr(text) { return chainParts(text).addr; }
  /* Which length to write: a chosen image pins it exactly; with no file the
   * existing valid length survives (a big installed image must not be cut to
   * 512 KiB just because the operator never picked a file). */
  function chainLength(fileBytes, existing) {
    return (Number(fileBytes) || 0) > 0 ? readLength(fileBytes)
           : (existing || READLEN_MIN);
  }
  /* A chain counts only when it is complete and sane: address inside the
   * window, 128 KiB aligned, read length matching the current image, and a
   * bootm after the read. `want` pins the exact offset when given. */
  function hasChain(text, want, fileBytes) {
    const p = chainParts(text);
    return p.addr !== null && p.len !== null && p.bootm &&
           p.len === chainLength(fileBytes, p.len) &&
           p.addr >= UPG_START && p.addr <= UPG_END - UPG_BLOCK && !(p.addr % UPG_BLOCK) &&
           (want === undefined || p.addr === want);
  }
  /* Build or repair the chain. Complete chain -> replace address and length
   * in place, keep the rest of the command verbatim. Bare `nand read` (no
   * bootm) -> replace that segment with the full chain so the image actually
   * boots. No chain -> prepend it and keep the old command as fallback. */
  function chainText(cur, addr, fileBytes) {
    const t = (cur || '').trim(), p = chainParts(t);
    const len = chainLength(fileBytes, p.len);
    const full = 'nand read 0x93000000 ' + hex(addr) + ' ' + hex(len) + '; bootm 0x93000000';
    if (p.addr === null) return full + (t ? '; ' + t : '');
    if (!p.bootm) return t.replace(CHAIN_RE, full);
    return t.replace(CHAIN_RE, '$1' + hex(addr) + ' ' + hex(len));
  }

  const api = {geom: geom, spares: spares, wholeKind: wholeKind,
               writableRuns: writableRuns, skippedRuns: skippedRuns,
               plan: plan, wholeRawPlan: wholeRawPlan,
               fileKind: fileKind,
               blankBytes: blankBytes, windowSlice: windowSlice,
               readLength: readLength, chainAddr: chainAddr,
               chainParts: chainParts, chainLength: chainLength,
               hasChain: hasChain, chainText: chainText};
  root.BWCore = api;
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
})(typeof globalThis !== 'undefined' ? globalThis : this);
