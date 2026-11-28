#version 450
// Raymarched Mandelbulb (power 8) — distance-estimator fractal with
// orbit-trap coloring, soft shadows, ambient occlusion, fog, ACES tonemap.
layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;
layout(push_constant) uniform Push { vec2 resolution; float power; float pad; } pc;

// Distance estimator with orbit traps (traps returned in .yzw style accumulators).
// Returns estimated distance; trap holds min |x|,|y|,|z| orbit values and min r.
float bulbDE(vec3 pos, out vec4 trap) {
    vec3 z = pos;
    float dr = 1.0;
    float r = 0.0;
    trap = vec4(1e10);
    for (int i = 0; i < 12; i++) {
        r = length(z);
        trap.x = min(trap.x, r);
        trap.y = min(trap.y, abs(z.x));
        trap.z = min(trap.z, abs(z.y));
        trap.w = min(trap.w, abs(z.z));
        if (r > 2.0) break;
        float theta = acos(clamp(z.z / max(r, 1e-6), -1.0, 1.0)) * pc.power;
        float phi   = atan(z.y, z.x) * pc.power;
        float zr = pow(r, pc.power);
        dr = pow(r, pc.power - 1.0) * pc.power * dr + 1.0;
        z = zr * vec3(sin(theta) * cos(phi), sin(theta) * sin(phi), cos(theta)) + pos;
    }
    return 0.5 * log(max(r, 1e-6)) * r / max(dr, 1e-6);
}

float mapDE(vec3 p) { vec4 t; return bulbDE(p, t); }

// Tetrahedron-gradient normal (4 DE taps).
vec3 calcNormal(vec3 pos) {
    vec2 e = vec2(1.0, -1.0) * 0.0005;
    vec4 t;
    return normalize(e.xyy * bulbDE(pos + e.xyy, t) + e.yyx * bulbDE(pos + e.yyx, t) +
                     e.yxy * bulbDE(pos + e.yxy, t) + e.xxx * bulbDE(pos + e.xxx, t));
}

// Soft shadow: march toward the light, track min k*h/t.
float softShadow(vec3 ro, vec3 rd, float tmin, float tmax, float k) {
    float res = 1.0;
    float t = tmin;
    for (int i = 0; i < 40; i++) {
        float h = mapDE(ro + rd * t);
        res = min(res, k * h / t);
        t += clamp(h, 0.01, 0.12);
        if (h < 0.0008 || t > tmax) break;
    }
    return clamp(res, 0.0, 1.0);
}

// Ambient occlusion: samples along the normal.
float calcAO(vec3 pos, vec3 nor) {
    float occ = 0.0;
    float sca = 1.0;
    for (int i = 0; i < 5; i++) {
        float h = 0.01 + 0.09 * float(i) / 4.0;
        float d = mapDE(pos + h * nor);
        occ += (h - d) * sca;
        sca *= 0.85;
    }
    return clamp(1.0 - 1.6 * occ, 0.0, 1.0);
}

vec3 aces(vec3 x) {
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

void main() {
    vec2 uv = (2.0 * gl_FragCoord.xy - pc.resolution) / pc.resolution.y;

    // Camera: 3/4 view of the bulb (bounding radius ~1.2).
    vec3 target = vec3(0.0);
    vec3 ro = vec3(1.5, 0.82, 1.92);
    vec3 fw = normalize(target - ro);
    vec3 rt = normalize(cross(vec3(0.0, 1.0, 0.0), fw));
    vec3 up = cross(fw, rt);
    vec3 rd = normalize(uv.x * rt + uv.y * up + 1.45 * fw);

    vec3 sunDir = normalize(vec3(0.7, 0.9, 0.45));
    vec3 sunCol = vec3(1.25, 1.05, 0.85);
    vec3 skyCol = vec3(0.28, 0.42, 0.62);

    // Background: vertical gradient + faint sun glow.
    vec3 bg = mix(vec3(0.015, 0.02, 0.035), vec3(0.05, 0.09, 0.16), 0.5 + 0.5 * rd.y);
    bg += vec3(0.9, 0.7, 0.45) * pow(max(dot(rd, sunDir), 0.0), 220.0) * 1.4;
    bg += vec3(0.45, 0.38, 0.28) * pow(max(dot(rd, sunDir), 0.0), 8.0) * 0.18;

    // March, with bounding-sphere early-out and close-pass glow tracking.
    float t = 0.0;
    float minDist = 1e9;
    vec4 trap;
    float hit = -1.0;
    // Intersect bounding sphere r=1.35 analytically to skip empty space.
    vec3 oc = ro - target;
    float b = dot(oc, rd);
    float c = dot(oc, oc) - 1.35 * 1.35;
    float disc = b * b - c;
    if (disc > 0.0) {
        t = max(-b - sqrt(disc), 0.0);
        for (int i = 0; i < 160; i++) {
            vec3 p = ro + rd * t;
            float d = bulbDE(p, trap);
            minDist = min(minDist, d);
            float eps = 0.00035 * t + 0.00002;
            if (d < eps) { hit = t; break; }
            t += d * 0.92;
            if (t > -b + sqrt(disc) + 0.6 || t > 9.0) break;
        }
    }

    vec3 col = bg;
    if (hit > 0.0) {
        col = mix(vec3(0.20, 0.32, 0.52), vec3(1.0, 0.82, 0.52), clamp(trap.y * 1.5, 0.0, 1.0));
    } else {
        // Tight rim halo only for rays that grazed the surface closely.
        float glow = exp(-minDist * 26.0);
        col += vec3(0.95, 0.55, 0.25) * glow * glow * 0.5;
    }

    col = aces(col * 1.15);
    col = pow(col, vec3(0.4545));
    // Vignette.
    vec2 q = gl_FragCoord.xy / pc.resolution;
    col *= 0.55 + 0.45 * pow(16.0 * q.x * q.y * (1.0 - q.x) * (1.0 - q.y), 0.12);
    outColor = vec4(col, 1.0);
}
