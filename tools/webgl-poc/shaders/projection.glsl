uniform ivec4 cam0;   // cos sin pitchSin pitchCos
uniform ivec4 cam1;   // kx kd kz _
uniform ivec4 cam2;   // originX originY shadowU shadowD
uniform ivec4 cam3;   // lightU lightD lightZ _
uniform ivec4 box;    // content x y, screen width height
uniform int debugMode;
/* s3_project(): integer arithmetic, so a corner lands on the pixel the CPU puts it on. */
ivec3 project(ivec3 w, bool shadowed) {
    int u = (w.x * cam0.x + w.y * cam0.y) >> 15;
    int d = (w.y * cam0.x - w.x * cam0.y) >> 15;
    int z = w.z;
    int nearness = (d * cam0.w + z * cam0.z) >> 15;
    if (shadowed) { u += (z * cam2.z) >> 8; d += (z * cam2.w) >> 8; z = 0; }
    int px = cam2.x + ((u * cam1.x) >> 8);
    int py = cam2.y + ((d * cam1.y - z * cam1.z) >> 8);
    return ivec3((px + 128) >> 8, (py + 128) >> 8, nearness);
}
vec4 clip(ivec3 p, float bias) {
    vec2 screen = vec2(p.xy + box.xy);
    return vec4(screen.x / float(box.z) * 2.0 - 1.0, 1.0 - screen.y / float(box.w) * 2.0, clamp(-float(p.z) / 98304.0 - bias, -1.0, 1.0), 1.0);
}
/* a face seen from the camera: s3_shade()'s test */
bool seen(ivec3 n) {
    int depth = (n.y * cam0.x - n.x * cam0.y) >> 15;
    return depth * cam0.w + n.z * cam0.z > 0;
}
