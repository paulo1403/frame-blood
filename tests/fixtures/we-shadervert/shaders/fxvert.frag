uniform sampler2D g_Texture0;
uniform float u_Amount;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    gl_FragColor = vec4(c.rgb * u_Amount, c.a);
}