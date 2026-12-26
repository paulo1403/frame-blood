uniform sampler2D g_Texture0;
uniform float u_Strength;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    vec2 d = v_TexCoord - vec2(0.5, 0.5);
    float r = length(d) * 2.8 * u_Strength;
    float v = clamp(1.0 - r, 0.15, 1.0);
    if (c.a > 0.01) {
        gl_FragColor = vec4(c.rgb * v, c.a);
    } else {
        gl_FragColor = c;
    }
}