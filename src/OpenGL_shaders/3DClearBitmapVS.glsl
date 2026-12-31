#version 140

in vec2 vPosition;

uniform float uWideScale;

smooth out vec2 fTexcoord;

void main()
{
    fTexcoord = (vPosition * vec2(uWideScale, 1.0) + 1.0) * vec2(0.5, 0.375);
    gl_Position = vec4(vPosition, 0.0, 1.0);
}
