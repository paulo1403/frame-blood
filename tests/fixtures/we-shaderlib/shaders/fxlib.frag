uniform sampler2D g_Texture0;
uniform float u_Kernel[3];
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    float k = 0.0;
    for (int i = 0; i < 3; i++) {
        k += u_Kernel[i] * float(i + 1);
    }
    float at1 = atan(1.0, 1.0) * 4.0 / 3.14159265358979;
    float at2 = atan(1.0) * 4.0 / 3.14159265358979;
    vec3 n = normalize(vec3(3.0, 4.0, 0.0));
    float dist = distance(vec3(0.0, 0.0, 0.0), n);
    vec3 rf = reflect(vec3(1.0, -1.0, 0.0), vec3(0.0, 1.0, 0.0));
    float ex = exp(0.0) * exp2(2.0) / 4.0;
    float lg = log(1.0) + log2(8.0) / 3.0;
    float md = mod(7.5, 2.0) / 1.5;
    float sg = sign(-3.0) * sign(-3.0);
    float rd = round(1.6) / 2.0;
    float tn = cos(tan(0.0)) + sin(0.0);
    float ac = acos(1.0) + asin(0.0) + 1.0;
    float factor = k * at1 * at2 * n.x / 0.6 * dist * rf.x * ex * lg * md * sg * rd * tn * ac;
    gl_FragColor = vec4(c.rgb * factor, c.a);
}