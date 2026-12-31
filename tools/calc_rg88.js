// M3.77 independent node oracle for tests/fixtures/we-rg88.
// Reads the fixture's RG88 .tex (format 8: R = luminance, G = alpha), replicates stock WE
// genericparticle.frag: color = v_Color * ConvertTextureFormat(RG88, sample) = (r, r, r, g),
// additive blend over clear "0.1 0.2 0.3" (premult rgb = rgb * alpha), and also computes the
// old broken raw decode (r, g, 0, 1) for comparison. The fixture's single sprite sits at
// world (32,18) at any time (zero velocity; evaluate at t=0.5 like we-pflags, rate 22 / maxcount 1).
// Usage: node tools/calc_rg88.js
const fs = require('fs');
const path = require('path');
const texPath = path.join(__dirname, '..', 'tests', 'fixtures', 'we-rg88', 'materials', 'rg88.tex');
const b = fs.readFileSync(texPath);
if (b.toString('ascii', 0, 8) !== 'TEXV0005' || b.toString('ascii', 9, 17) !== 'TEXI0001') throw new Error('bad tex header');
const u32 = (o) => b.readUInt32LE(o);
const format = u32(18), w = u32(26), h = u32(30);
if (format !== 8) throw new Error('expected RG88 format 8, got ' + format);
const magic = b.toString('ascii', 46, 54);
if (magic !== 'TEXB0001') throw new Error('unexpected TEXB ' + magic);
let pos = 46 + 9; // TEXB0001 + NUL, then image count
if (u32(pos) !== 1) throw new Error('expected 1 image');
pos += 4;
const mipCount = u32(pos); pos += 4;
if (mipCount < 1) throw new Error('no mips');
const mw = u32(pos), mh = u32(pos + 4); pos += 8;
const len = u32(pos); pos += 4;
if (mw !== w || mh !== h || len !== w * h * 2) throw new Error('bad mip dims/len');
const texel = (x, y) => [b[pos + (y * w + x) * 2], b[pos + (y * w + x) * 2 + 1]];
const clear = [0.1, 0.2, 0.3];
const clamp01 = (v) => Math.min(1, Math.max(0, v));
const to255 = (c) => c.map((v) => Math.round(clamp01(v) * 255));
// WE ConvertTextureFormat(RG88): _sample.rrrg -> rgb = r, alpha = g; additive premultiplies rgb by alpha.
function wePixel(r, g) {
  const c = [r / 255, r / 255, r / 255, g / 255];
  return to255(clear.map((cl, i) => cl + c[i] * c[3]));
}
// Old raw decode (r, g, 0, 1): opaque, rgb=(r,g,0).
function oldPixel(r, g) {
  const c = [r / 255, g / 255, 0, 1];
  return to255(clear.map((cl, i) => cl + c[i] * c[3]));
}
// Samples: world (28,18) -> texel (1,4) left half; world (36,18) -> texel (5,4) right half.
const L = texel(1, 4), R = texel(5, 4);
// Verify the fixture halves are uniform as documented.
for (let x = 0; x < 4; x++) for (let y = 0; y < 8; y++) { const t = texel(x, y); if (t[0] !== L[0] || t[1] !== L[1]) throw new Error('left half not uniform'); }
for (let x = 4; x < 8; x++) for (let y = 0; y < 8; y++) { const t = texel(x, y); if (t[0] !== R[0] || t[1] !== R[1]) throw new Error('right half not uniform'); }
const out = {
  format, w, h,
  left: { texel: L, we: wePixel(L[0], L[1]), old: oldPixel(L[0], L[1]) },
  right: { texel: R, we: wePixel(R[0], R[1]), old: oldPixel(R[0], R[1]) },
  bg: to255(clear),
};
console.log(JSON.stringify(out, null, 1));
