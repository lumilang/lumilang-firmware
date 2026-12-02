#version 300 es
precision highp float; precision highp int;
in vec3 startAt; in vec3 endAt; in vec3 seenNormal; in vec3 corner; in float paint; in float width;   // corner: ring point, 0, bias
flat out vec3 shade;
#include projection
const float PI = 3.14159265358979;
/* outline_q(): a round-capped stroke is one convex polygon; A + n, the cap round A, A - n, B - n, the cap round B, B + n, n the half width across. */
void main() {
    if (dot(seenNormal, seenNormal) > 0.5 && !seen(ivec3(seenNormal))) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); shade = vec3(0.0); return; }
    ivec3 a3 = project(ivec3(startAt), false), b3 = project(ivec3(endAt), false);
    float odd = mod(width, 2.0) > 0.5 ? 0.5 : 0.0;   /* an odd width centres on the pixel */
    vec2 start = vec2(a3.xy) + odd, end = vec2(b3.xy) + odd;
    vec2 along = end - start;
    float span = length(along);
    vec2 tangent = span > 0.0 ? along / span : vec2(1.0, 0.0);
    float half_width = width * 0.5;
    vec2 normal = vec2(-tangent.y, tangent.x) * half_width;
    int steps = width < 2.0 ? 1 : width < 4.0 ? 2 : width < 8.0 ? 3 : width < 16.0 ? 5 : 7;   /* stroke_cap_steps() */
    int ring = int(corner.x + 0.5);
    vec2 at;
    if (ring == 0) at = start + normal;
    else if (ring <= steps) {
        float angle = float(ring) * PI / float(steps + 1);
        at = start + cos(angle) * normal - tangent * sin(angle) * half_width;
    } else if (ring == steps + 1) at = start - normal;
    else if (ring == steps + 2) at = end - normal;
    else if (ring <= 2 * steps + 2) {
        float angle = float(ring - steps - 2) * PI / float(steps + 1);
        at = end - cos(angle) * normal + tangent * sin(angle) * half_width;
    } else at = end + normal;
    ivec3 nearer = ring <= steps + 1 ? a3 : b3;
    gl_Position = clip(ivec3(0, 0, nearer.z), corner.z);
    gl_Position.xy = vec2((at.x + float(box.x)) / float(box.z) * 2.0 - 1.0, 1.0 - (at.y + float(box.y)) / float(box.w) * 2.0);
    int rgb = int(paint);   /* the 565 panel: lv_color_to_u16(), then the harness's widening, as face.vert.glsl */
    int r5 = ((rgb >> 16) & 255) >> 3, g6 = ((rgb >> 8) & 255) >> 2, b5 = (rgb & 255) >> 3;
    shade = vec3(float((r5 << 3) | (r5 >> 2)), float((g6 << 2) | (g6 >> 4)), float((b5 << 3) | (b5 >> 2))) / 255.0;
}
