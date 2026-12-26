export const BASE = 0.5;

function scale2(v) {
    return v * 2;
}

export function half(v) {
    return scale2(v) * 0.25;
}

export function factor(t) {
    const c = Math.cos(t);
    return BASE * c * c + 0.5;
}