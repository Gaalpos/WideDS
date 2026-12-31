#version 140

uniform int uScaleFactor;
uniform int uWideMargin;

in vec2 vPosition;

smooth out vec4 fTexcoord;

void main()
{
    gl_Position = vec4((vPosition * 2.0) - 1.0, 0, 1);
    // xy: DS screen coordinates (X goes from -margin to 256+margin)
    // zw: coordinates within the wide framebuffers
    vec2 pos = vPosition * vec2(256 + (uWideMargin * 2), 192);
    fTexcoord.xy = pos - vec2(uWideMargin, 0);
    fTexcoord.zw = pos * float(uScaleFactor);
}
