uniform sampler2D g_Texture0;
uniform sampler2D g_Texture1;
uniform float u_Mix;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    vec4 m = texture2D(g_Texture1, v_TexCoord);
    vec3 col = mix(c.rgb, m.rgb, u_Mix * m.a);
    gl_FragColor = vec4(col, c.a);
}