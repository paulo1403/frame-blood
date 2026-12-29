#include "common.h"

uniform sampler2D g_Texture0;
uniform float u_Amount;
varying vec4 v_TexCoord;

void helper(out float v) {
    v = 0.5f;
}

void main() {
    float v = 0.0;
    helper(v);
    vec4 c = texture2D(g_Texture0, v_TexCoord.xy);
    gl_FragColor = vec4(c.rgb * u_Amount + v, c.a);
}