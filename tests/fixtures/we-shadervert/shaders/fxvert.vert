attribute vec2 a_Position;
attribute vec2 a_TexCoord;
uniform vec2 u_PosScale;
uniform vec2 u_PosBias;
uniform vec2 u_UVScale;
uniform vec2 u_UVBias;
varying vec2 v_TexCoord;

void main() {
    gl_Position = vec4(a_Position * u_PosScale + u_PosBias, 0.0, 1.0);
    v_TexCoord = a_TexCoord * u_UVScale + u_UVBias;
}