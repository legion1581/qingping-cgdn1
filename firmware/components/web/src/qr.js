function qrMatrix(text){
  const data = Array.from(new TextEncoder().encode(text));
  // per version: EC codewords per block, [[blocks, data codewords per block]] (level M)
  const V = [null, [10,[[1,16]]], [16,[[1,28]]], [26,[[1,44]]], [18,[[2,32]]], [24,[[2,43]]], [16,[[4,27]]]];
  const ALIGN = [null, [], [6,18], [6,22], [6,26], [6,30], [6,34]];
  let ver = 1;
  const cap = (v) => V[v][1].reduce((a,[n,d]) => a + n*d, 0);
  while (ver <= 6 && 4 + 8 + data.length*8 > cap(ver)*8) ver++;
  if (ver > 6) throw new Error("QR: text too long");
  const [ecLen, groups] = V[ver], nData = cap(ver);
  // bits
  const bits = [];
  const put = (v, n) => { for (let i = n-1; i >= 0; i--) bits.push((v >>> i) & 1); };
  put(4, 4); put(data.length, 8); data.forEach(b => put(b, 8));
  put(0, Math.min(4, nData*8 - bits.length));
  while (bits.length % 8) bits.push(0);
  const cw = [];
  for (let i = 0; i < bits.length; i += 8) cw.push(bits.slice(i, i+8).reduce((a,b) => a*2 + b, 0));
  for (let p = 0xEC; cw.length < nData; p ^= 0xEC ^ 0x11) cw.push(p);
  // Reed-Solomon over GF(256), polynomial 0x11D
  const mul = (x, y) => { let z = 0; for (let i = 7; i >= 0; i--) { z = (z << 1) ^ ((z >>> 7) * 0x11D); z ^= ((y >>> i) & 1) * x; } return z; };
  const div = new Array(ecLen).fill(0); div[ecLen-1] = 1;
  for (let i = 0, root = 1; i < ecLen; i++, root = mul(root, 2))
    for (let j = 0; j < ecLen; j++) { div[j] = mul(div[j], root); if (j+1 < ecLen) div[j] ^= div[j+1]; }
  const rs = (blk) => { const r = new Array(ecLen).fill(0);
    for (const b of blk) { const f = b ^ r.shift(); r.push(0); div.forEach((c, i) => r[i] ^= mul(c, f)); } return r; };
  const blocks = [], ecs = [];
  let off = 0;
  for (const [n, d] of groups) for (let i = 0; i < n; i++) { const b = cw.slice(off, off + d); off += d; blocks.push(b); ecs.push(rs(b)); }
  const out = [];
  for (let i = 0; i < Math.max(...blocks.map(b => b.length)); i++) blocks.forEach(b => { if (i < b.length) out.push(b[i]); });
  for (let i = 0; i < ecLen; i++) ecs.forEach(e => out.push(e[i]));
  // matrix: m[y][x]; fn marks function modules
  const size = 17 + 4*ver;
  const m = Array.from({length: size}, () => new Array(size).fill(false));
  const fn = Array.from({length: size}, () => new Array(size).fill(false));
  const set = (x, y, d) => { m[y][x] = d; fn[y][x] = true; };
  for (let i = 0; i < size; i++) { set(6, i, i % 2 === 0); set(i, 6, i % 2 === 0); }
  const finder = (cx, cy) => { for (let dy = -4; dy <= 4; dy++) for (let dx = -4; dx <= 4; dx++) {
    const x = cx + dx, y = cy + dy, d = Math.max(Math.abs(dx), Math.abs(dy));
    if (x >= 0 && x < size && y >= 0 && y < size) set(x, y, d !== 2 && d !== 4); } };
  finder(3, 3); finder(size-4, 3); finder(3, size-4);
  const al = ALIGN[ver];
  for (let i = 0; i < al.length; i++) for (let j = 0; j < al.length; j++) {
    if ((i === 0 && j === 0) || (i === 0 && j === al.length-1) || (i === al.length-1 && j === 0)) continue;
    for (let dy = -2; dy <= 2; dy++) for (let dx = -2; dx <= 2; dx++) set(al[i]+dx, al[j]+dy, Math.max(Math.abs(dx), Math.abs(dy)) !== 1);
  }
  const format = (mask) => {  // EC level M = 0b00
    const d = (0 << 3) | mask; let r = d;
    for (let i = 0; i < 10; i++) r = (r << 1) ^ ((r >>> 9) * 0x537);
    const b = ((d << 10) | r) ^ 0x5412, bit = (i) => ((b >>> i) & 1) === 1;
    for (let i = 0; i <= 5; i++) set(8, i, bit(i));
    set(8, 7, bit(6)); set(8, 8, bit(7)); set(7, 8, bit(8));
    for (let i = 9; i < 15; i++) set(14 - i, 8, bit(i));
    for (let i = 0; i < 8; i++) set(size - 1 - i, 8, bit(i));
    for (let i = 8; i < 15; i++) set(8, size - 15 + i, bit(i));
    set(8, size - 8, true);
  };
  format(0);  // reserves the format areas
  let k = 0;
  for (let right = size - 1; right >= 1; right -= 2) {
    if (right === 6) right = 5;
    for (let vert = 0; vert < size; vert++) for (let j = 0; j < 2; j++) {
      const x = right - j, y = ((right + 1) & 2) === 0 ? size - 1 - vert : vert;
      if (!fn[y][x] && k < out.length * 8) { m[y][x] = ((out[k >>> 3] >>> (7 - (k & 7))) & 1) === 1; k++; }
    }
  }
  const MASK = [(x,y)=>(x+y)%2===0, (x,y)=>y%2===0, (x,y)=>x%3===0, (x,y)=>(x+y)%3===0,
    (x,y)=>(Math.floor(x/3)+Math.floor(y/2))%2===0, (x,y)=>x*y%2+x*y%3===0,
    (x,y)=>(x*y%2+x*y%3)%2===0, (x,y)=>((x+y)%2+x*y%3)%2===0];
  const apply = (mask) => { for (let y = 0; y < size; y++) for (let x = 0; x < size; x++) if (!fn[y][x] && MASK[mask](x, y)) m[y][x] = !m[y][x]; };
  const penalty = () => {
    let p = 0, dark = 0;
    const line = (get) => { for (let a = 0; a < size; a++) { let run = 1;
      for (let b = 1; b <= size; b++) { if (b < size && get(a, b) === get(a, b-1)) run++; else { if (run >= 5) p += run - 2; run = 1; } } } };
    line((a, b) => m[a][b]); line((a, b) => m[b][a]);
    for (let y = 0; y < size-1; y++) for (let x = 0; x < size-1; x++) { const c = m[y][x];
      if (c === m[y][x+1] && c === m[y+1][x] && c === m[y+1][x+1]) p += 3; }
    const pat = [true,false,true,true,true,false,true,false,false,false,false], rev = pat.slice().reverse();
    const has = (get, a, b, pt) => pt.every((v, i) => get(a, b+i) === v);
    for (let a = 0; a < size; a++) for (let b = 0; b + 11 <= size; b++) {
      if (has((a,b)=>m[a][b], a, b, pat) || has((a,b)=>m[a][b], a, b, rev)) p += 40;
      if (has((a,b)=>m[b][a], a, b, pat) || has((a,b)=>m[b][a], a, b, rev)) p += 40; }
    for (const row of m) for (const c of row) if (c) dark++;
    p += Math.floor(Math.abs(dark * 20 - size * size * 10) / (size * size)) * 10;
    return p;
  };
  let best = 0, bestP = Infinity;
  for (let mask = 0; mask < 8; mask++) { apply(mask); format(mask); const p = penalty(); if (p < bestP) { bestP = p; best = mask; } apply(mask); }
  apply(best); format(best);
  return m;
}
