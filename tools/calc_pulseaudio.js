// M3.76 independent node oracle for tests/fixtures/we-pulseaudio.
// Replicates the stock pulse.vert/frag math (time branch, audio branch, opacity mask mix,
// chained stages) with our engine's audio band mapping and mask mapping.
// Usage: node tools/calc_pulseaudio.js [bass] [mid] [treble]
// Prints expected RGB pixels (0..255) for the left sample (x=30,y=18, 64x36) and
// right sample (x=34,y=18) and background (x=2,y=2); audio branch uses bands supplied.
const bass = +(process.argv[2] ?? 0.0);
const mid = +(process.argv[3] ?? 0.0);
const treble = +(process.argv[4] ?? 0.0);
const clamp = (x, a, b) => Math.min(b, Math.max(a, x));
function smoothstep(e0, e1, x) {
  const d = e1 - e0;
  if (Math.abs(d) < 1e-9) return x >= e0 ? 1 : 0;
  const t = clamp((x - e0) / d, 0, 1);
  return t * t * (3 - 2 * t);
}
function blendAdd(A, B, k) {
  // stock ApplyBlending BLENDMODE 9 (add): mix(A, A+B, k), saturate.
  return clamp(A + (A + B - A) * k, 0, 1);
}
// Layer solid colour (200,80,40).
let rgb = [200 / 255, 80 / 255, 40 / 255];

// Stage 1: time pulse, t=0, phase=pi, speed=1, amount=1, power=1, bounds 0..1,
// tintlow (0.5,1,1), tinthigh (1,1,1), mask left-white/right-black.
const s01 = Math.sin(0 * 1 + (Math.PI - Math.PI / 2)) * 0.5 + 0.5;
const k1 = Math.pow(smoothstep(0, 1, s01) * 1, 1);
const albedo1 = rgb.map((v, i) => blendAdd(v * [0.5, 1, 1][i], v * [1, 1, 1][i], k1));
// Stage 2: audio pulse, AUDIOPROCESSING 3, freq 0..5 (all map to bass band), bounds 0..0.25,
// exponent 1.5, amount 1, tintlow (1,1,1), tinthigh (0.1,0.1,1), mask left-black/right-white.
// (power/noise are not applied in the stock AUDIOPROCESSING branch.)
const resp = bass; // bins 0..5: a/15 <= 0.3333 < 0.34 -> bass
const k2 = clamp(Math.pow(smoothstep(0, 0.25, resp), 1.5), 0, 1) * 1;
function stage2(sample, mask) {
  const albedo = sample.map((v, i) => blendAdd(v * 1, v * [0.1, 0.1, 1][i], k2));
  return sample.map((v, i) => sample[i] * (1 - mask) + albedo[i] * mask);
}
// masks: left half white / right half black, sampled at layer uv (stretched 0..1).
const leftPixel = stage2(albedo1, 0); // mask2 = 0 (left)
const rightPixel = stage2(rgb, 1);    // mask1 = 0 -> base; mask2 = 1
const to255 = (c) => c.map((v) => Math.round(v * 255));
const bg = [26, 51, 77];
console.log(JSON.stringify({ k1, k2, left: to255(leftPixel), right: to255(rightPixel), bg }));
