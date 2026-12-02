#version 300 es
#define ROUND_OFFSET 0u   // LV_COLOR_MIX_ROUND_OFS of the 32-bit build
precision highp float; precision highp int;
in vec3 position; in vec3 normal; in vec3 seenNormal; in float paint; in vec3 extra;   // extra: ramp, bias, cast
uniform ivec4 rampCount[4]; uniform ivec4 rampColour[32]; uniform ivec4 rampKnot[32];
flat out vec3 shade;
#include projection
int colourOf(int ramp, int level) { return rampColour[ramp * 2 + (level >> 2)][level & 3]; }
int knotOf(int ramp, int level) { return rampKnot[ramp * 2 + (level >> 2)][level & 3]; }
/* lumim_share_of_255() */
uint share255(uint part, uint whole) {
    uint quotient = 0u, rest = part;
    for (int bit = 0; bit < 8; bit++) { rest <<= 1; quotient <<= 1; if (rest >= whole) { rest -= whole; quotient |= 1u; } }
    return quotient - (rest < part ? 1u : 0u);
}
/* s3_ramp_col(): the colour at normal . light L, mixed as lv_color_mix() does */
int rampAt(int ramp, int L) {
    int n = rampCount[ramp >> 2][ramp & 3], k = 0;
    while (k + 1 < n && L >= knotOf(ramp, k + 1)) k++;
    int low = colourOf(ramp, k);
    if (k + 1 >= n || L <= knotOf(ramp, k)) return low;
    uint share = share255(uint(L) - uint(knotOf(ramp, k)), uint(knotOf(ramp, k + 1)) - uint(knotOf(ramp, k)));
    int high = colourOf(ramp, k + 1), mixed = 0;
    for (int channel = 0; channel < 3; channel++) {
        uint a = uint((high >> (channel * 8)) & 255), b = uint((low >> (channel * 8)) & 255);
        uint sum = a * share + b * (255u - share) + ROUND_OFFSET;
        mixed |= int(((sum * 32897u) >> 23) & 255u) << (channel * 8);
    }
    return mixed;
}
void main() {
    bool shadowed = extra.z > 0.5;
    if (debugMode != 2 && !shadowed && dot(seenNormal, seenNormal) > 0.5 && !seen(ivec3(seenNormal))) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); shade = vec3(0.0); return; }
    ivec3 p = project(ivec3(position), shadowed);
    gl_Position = clip(p, extra.y);
    int rgb = int(paint), ramp = int(extra.x) - 1;
    if (ramp >= 0) {
        ivec3 n = ivec3(normal);
        int nu = (n.x * cam0.x + n.y * cam0.y) >> 15, nd = (n.y * cam0.x - n.x * cam0.y) >> 15;
        rgb = rampAt(ramp, nu * cam3.x + nd * cam3.y + n.z * cam3.z);
    }
    /* the 565 panel: lv_color_to_u16(), then the harness's widening */
    int r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    int r5 = r >> 3, g6 = g >> 2, b5 = b >> 3;
    shade = vec3(float((r5 << 3) | (r5 >> 2)), float((g6 << 2) | (g6 >> 4)), float((b5 << 3) | (b5 >> 2))) / 255.0;
    if (debugMode == 1) shade = vec3(float(ramp + 1) / 8.0, extra.y * 1000.0, 0.5);
}
