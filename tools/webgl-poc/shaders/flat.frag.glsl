#version 300 es
precision highp float;
flat in vec3 shade; out vec4 result;
void main() { result = vec4(shade, 1.0); }
