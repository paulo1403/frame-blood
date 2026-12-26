#define TAU 6.2831853
#define HALF 0.5
#define GAIN 2.0

uniform sampler2D g_Texture0;
uniform float u_Phase;
varying vec2 v_TexCoord;

const float PI = 3.14159265;
const vec3 WEIGHTS = vec3(0.3, 0.5, 0.2);
const vec2 OFFSET = vec2(0.25, 1.0);

float weightSum(vec3 c) {
    return dot(c, WEIGHTS);
}

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    float ang = cos(PI * HALF) + sin(PI * HALF) + cos(TAU);
    float w = weightSum(c.rgb);
    float f = ang + OFFSET.x + OFFSET.y * 0.5 + w * GAIN + u_Phase * HALF;
    gl_FragColor = vec4(c.rgb * f, c.a);
}