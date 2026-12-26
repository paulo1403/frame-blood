uniform sampler2D g_Texture0;
uniform float u_Cutoff;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    if (v_TexCoord.x < u_Cutoff) {
        discard;
    }
    float k = 0.0;
    int n = 0;
    while (n < 5) {
        n++;
        if (n == 2) {
            continue;
        }
        k += 0.25;
        if (n == 4) {
            break;
        }
    }
    float frac = gl_FragCoord.x - floor(gl_FragCoord.x);
    gl_FragColor = vec4(c.rgb * k * (frac * 2.0), c.a);
}