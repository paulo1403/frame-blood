uniform sampler2D g_Texture0;
uniform mat3 u_Tint;
uniform mat4 u_UV;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    vec4 q = u_UV * vec4(1.0, 2.0, 0.0, 1.0);
    vec3 rgb = u_Tint * c.rgb;
    mat3 rot = mat3(0.0, 1.0, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 1.0);
    vec3 v = rot * c.rgb;
    vec3 w = c.rgb * rot;
    mat3 m = rot * u_Tint;
    mat3 s3 = mat3(0.5);
    mat3 id3 = mat3(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), vec3(0.0, 0.0, 1.0));
    vec3 vs = (s3 * id3) * vec3(4.0, 2.0, 0.0);
    mat4 t4 = mat4(1.0);
    mat4 s4 = mat4(0.5);
    mat4 p4 = t4 * s4;
    vec4 q2 = p4 * vec4(4.0, 2.0, 0.0, 0.0);
    float factor = q.x + q.y + v.y + w.x + m[2].y + m[2].z + vs.x + q2.x;
    gl_FragColor = vec4(rgb * factor, c.a);
}