#define USE_TINT 1
#define LEVEL 3
#define GAIN(x) ((x) * 2.0)
#define ADD(a, b) ((a) + (b))

uniform sampler2D g_Texture0;
uniform float u_Amount;
varying vec2 v_TexCoord;

#if defined(USE_TINT) && LEVEL >= 3
const float TINT = 0.5;
#else
const float TINT = 0.0;
#endif

#ifdef MISSING_FEATURE
const float K = 7.0;
#elif LEVEL >= 3
const float K = 1.25;
#else
const float K = 0.0;
#endif

#ifndef MISSING_FEATURE
float extra() {
    return 0.25;
}
#endif

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    float g = GAIN(0.5);
    float a = ADD(TINT, K);
    float e = 0.0;
#ifndef MISSING_FEATURE
    e = extra();
#endif
    float f = g + a + e + u_Amount;
    gl_FragColor = vec4(c.rgb * f, c.a);
}