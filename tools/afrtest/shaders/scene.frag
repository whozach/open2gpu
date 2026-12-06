// Open2GPU afrtest: procedural raymarched scene with a cost knob.
// SPDX-License-Identifier: MIT
//
// Cost is linear in 'steps': every pixel always runs exactly 'steps' march
// iterations (no early exit), so frame time does not depend on what is on
// screen. The image depends only on 'frame' (no data from earlier frames),
// so frame N looks the same whichever GPU renders it.
#version 450

layout(location = 0) out vec4 outColor;

layout(push_constant) uniform Push {
    uint frame;
    uint steps;
    uint width;
    uint height;
} pc;

mat2 rot(float a) {
    float c = cos(a), s = sin(a);
    return mat2(c, -s, s, c);
}

// Field of twisted, wobbling tori and spheres (domain repetition).
float sdf(vec3 p, float t) {
    p.xy *= rot(p.z * 0.15 + t * 0.2);
    vec3 cell = floor(p / 4.0);
    vec3 q = mod(p, 4.0) - 2.0;
    float h = fract(sin(dot(cell, vec3(12.9898, 78.233, 37.719))) * 43758.5453);
    q.xz *= rot(t * (0.5 + h));
    vec2 tq = vec2(length(q.xz) - 1.0 - 0.2 * sin(t + h * 6.283), q.y);
    float torus = length(tq) - 0.25;
    float sphere = length(q) - 0.55 - 0.15 * sin(3.0 * q.x + t) * sin(3.0 * q.y) * sin(3.0 * q.z);
    return min(torus, sphere);
}

void main() {
    vec2 res = vec2(float(pc.width), float(pc.height));
    vec2 uv = (gl_FragCoord.xy - 0.5 * res) / res.y;
    float t = float(pc.frame) / 60.0;

    vec3 ro = vec3(0.0, 0.0, t * 2.0);
    vec3 rd = normalize(vec3(uv, 1.4));
    rd.xz *= rot(0.3 * sin(t * 0.5));

    float dist = 0.0;
    float glow = 0.0;
    float hitDist = 1e9;
    for (uint i = 0u; i < pc.steps; ++i) {
        float d = sdf(ro + rd * dist, t);
        glow += exp(-12.0 * abs(d));
        if (d < 0.002 && hitDist > 1e8) hitDist = dist;
        dist += max(abs(d) * 0.6, 0.01);  // keeps moving after a hit: fixed cost
    }

    float fog = (hitDist < 1e8) ? exp(-0.04 * hitDist) : 0.0;
    float g = glow / float(max(pc.steps, 1u));
    vec3 col = vec3(0.9, 0.6, 0.3) * fog + vec3(0.2, 0.5, 1.0) * g * 4.0;
    col = pow(clamp(col, 0.0, 1.0), vec3(0.4545));
    outColor = vec4(col, 1.0);
}
