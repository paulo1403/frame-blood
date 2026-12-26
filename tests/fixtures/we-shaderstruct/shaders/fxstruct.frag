uniform sampler2D g_Texture0;
uniform float u_Amount;
varying vec2 v_TexCoord;

struct Pair {
    float a;
    float b;
};

struct ColorData {
    vec3 rgb;
    Pair gain;
};

ColorData makeData(vec3 c, float k) {
    ColorData d = ColorData(c, Pair(k, k * 0.5));
    return d;
}

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    ColorData d = makeData(c.rgb, u_Amount);
    d.gain.a += 0.25;
    d.rgb = d.rgb * (d.gain.a + d.gain.b);
    Pair p;
    p.a = 0.5;
    p.b = d.gain.b + 0.25;
    d.gain = p;
    float f = d.gain.a + d.gain.b;
    gl_FragColor = vec4(d.rgb * f, c.a);
}