#version 300 es
precision highp float; precision highp int; precision highp usampler2D;
uniform sampler2D frame; uniform usampler2D under; uniform ivec4 box; uniform bool over; out vec4 result;
void main() {
    ivec2 at = ivec2(gl_FragCoord.x, float(box.w) - gl_FragCoord.y);
    vec4 cpu = texelFetch(frame, at, 0);
    if (over) {
        ivec2 inside = at - box.xy;
        uint word = texelFetch(under, inside, 0).r;
        uint r5 = word >> 11, g6 = (word >> 5) & 63u, b5 = word & 31u;
        ivec3 covered = ivec3((r5 << 3) | (r5 >> 2), (g6 << 2) | (g6 >> 4), (b5 << 3) | (b5 >> 2));
        if (all(equal(ivec3(cpu.rgb * 255.0 + 0.5), covered))) discard;
    }
    result = vec4(cpu.rgb, 1.0);
}
