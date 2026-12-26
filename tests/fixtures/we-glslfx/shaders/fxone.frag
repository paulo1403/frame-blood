uniform sampler2D g_Texture0;
uniform vec4 u_Tint;
uniform float u_Amount;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    float l = dot(c.rgb, vec3(0.299, 0.587, 0.114));
    vec3 col = mix(c.rgb, vec3(l), u_Amount);
    col = mix(col, u_Tint.rgb * l, u_Amount * 0.5);
    gl_FragColor = vec4(col, c.a);
}