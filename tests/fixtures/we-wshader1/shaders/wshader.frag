#include "common.h"

uniform sampler2D g_Texture0;
uniform float u_Amount;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
#if MODE == 1
    float l = dot(c.rgb, vec3(0.299, 0.587, 0.114));
    gl_FragColor = vec4(vec3(l), c.a);
#else
    gl_FragColor = vec4(c.rgb * u_Amount, c.a);
#endif
}