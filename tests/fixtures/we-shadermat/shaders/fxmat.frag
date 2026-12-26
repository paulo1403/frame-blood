uniform sampler2D g_Texture0;
uniform float u_Angle;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    float cs = cos(u_Angle);
    float sn = sin(u_Angle);
    mat2 rot = mat2(cs, sn, -sn, cs);
    mat2 sc = mat2(vec2(2.0, 0.0), vec2(0.0, 0.5));
    mat2 m = rot * sc;
    vec2 p = vec2(1.0, 1.0);
    vec2 a = m * p;
    vec2 b = p * m;
    vec2 c0 = m[0];
    vec2 c1 = m[1];
    float factor = a.x + a.y + b.x + b.y + c0.x + c0.y + c1.x + c1.y;
    gl_FragColor = vec4(c.rgb * factor, c.a);
}