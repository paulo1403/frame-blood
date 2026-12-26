uniform sampler2D g_Texture0;
uniform float u_Spread;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    vec3 sum = vec3(0.0, 0.0, 0.0);
    float weights[3];
    weights[0] = 0.25;
    weights[1] = 0.5;
    weights[2] = 0.25;
    for (int i = -1; i <= 1; i++) {
        float w = weights[i + 1];
        vec2 off = vec2(float(i) * u_Spread, 0.0);
        sum = sum + texture2D(g_Texture0, v_TexCoord + off).rgb * w;
    }
    gl_FragColor = vec4(sum, c.a);
}