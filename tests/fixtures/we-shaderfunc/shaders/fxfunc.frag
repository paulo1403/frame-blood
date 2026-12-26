uniform sampler2D g_Texture0;
uniform float u_Amount;
varying vec2 v_TexCoord;

float luma(vec3 c) {
    return dot(c, vec3(0.299, 0.587, 0.114));
}

vec3 tint(vec3 c, float k) {
    float l = luma(c);
    return mix(vec3(l), c, k);
}

mat2 rot2(float a) {
    float cs = cos(a);
    float sn = sin(a);
    return mat2(cs, sn, -sn, cs);
}

float accum(float base) {
    float s = base;
    for (int i = 1; i <= 3; i++) {
        s += float(i) * 0.1;
    }
    return s;
}

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    vec3 t = tint(c.rgb, u_Amount);
    mat2 r = rot2(0.5235988);
    vec2 p = r * vec2(1.0, 0.0);
    float a = accum(0.5);
    float f = (t.r + t.g + t.b) * 0.5 + p.x + p.y + a;
    gl_FragColor = vec4(c.rgb * f, c.a);
}