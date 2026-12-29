#include "common.h"

uniform sampler2D g_Texture0;
uniform sampler2D g_Texture1;
uniform float u_Amount;
varying vec2 v_TexCoord;

#define SCALE 2.0

float helper(float x) {
    return x * SCALE;
}

void main() {
    float a = 0.1, b = 0.1;
    ;
    float c0 = helper(0.5);
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    vec4 d = texture2D(g_Texture1, v_TexCoord);
    float r = c.r * u_Amount + d.r * 0.05 + a + b + c0 * 0.0;
    float g = c.g * u_Amount + d.g * 0.05 + a + b + c0 * 0.0;
    float bb = c.b * u_Amount + d.b * 0.05 + a + b + c0 * 0.0;
    gl_FragColor = vec4(r, g, bb, c.a);
}
