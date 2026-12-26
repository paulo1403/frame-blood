uniform sampler2D g_Texture0;
uniform float u_Amount;
uniform float u_Scale;
uniform vec4 u_Tint;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    float l = dot(c.rgb, vec3(0.299, 0.587, 0.114));
    float a = clamp(u_Amount, 0.0, 1.0);
    vec3 col = mix(c.rgb, vec3(l), a);
    col = col * u_Scale;
    col = mix(col, u_Tint.rgb, (1.0 - a) * 0.25);
    gl_FragColor = vec4(col, c.a);
}