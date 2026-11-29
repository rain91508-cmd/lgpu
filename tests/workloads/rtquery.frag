#version 460
#extension GL_EXT_ray_query : require
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform accelerationStructureEXT topAS;
layout(set = 0, binding = 1, std430) readonly buffer Verts { float v[]; } verts;
layout(push_constant) uniform Cam {
    vec3 origin; float tanHalf;
    vec3 fwd;    float aspect;
    vec3 right;  float pad0;
    vec3 up;     float pad1;
} cam;

vec3 palette(int i) {
    if (i == 0) return vec3(0.95, 0.45, 0.25);
    if (i == 1) return vec3(0.35, 0.55, 0.85);
    if (i == 2) return vec3(0.30, 0.80, 0.45);
    return vec3(0.90, 0.80, 0.30);
}

void main() {
    vec2 ndc = (gl_FragCoord.xy / vec2(800.0, 600.0)) * 2.0 - 1.0;
    vec3 dir = normalize(cam.fwd + cam.right * (ndc.x * cam.tanHalf * cam.aspect)
                                - cam.up * (ndc.y * cam.tanHalf));
    vec3 bg = mix(vec3(0.10, 0.12, 0.20), vec3(0.45, 0.55, 0.75), 0.5 - 0.5 * ndc.y);
    rayQueryEXT rq;
    rayQueryInitializeEXT(rq, topAS, gl_RayFlagsOpaqueEXT, 0xFF, cam.origin, 0.01, dir, 100.0);
    while (rayQueryProceedEXT(rq)) { }
    if (rayQueryGetIntersectionTypeEXT(rq, true) != gl_RayQueryCommittedIntersectionTriangleEXT) {
        outColor = vec4(bg, 1.0);
        return;
    }
    float t = rayQueryGetIntersectionTEXT(rq, true);
    vec2 bary = rayQueryGetIntersectionBarycentricsEXT(rq, true);
    int inst = rayQueryGetIntersectionInstanceCustomIndexEXT(rq, true);
    int prim = rayQueryGetIntersectionPrimitiveIndexEXT(rq, true);
    int base = (inst == 0 || inst == 3) ? 0 : 9;   /* float offset of the BLAS verts */
    int vi = base + prim * 9;
    vec3 p0 = vec3(verts.v[vi+0], verts.v[vi+1], verts.v[vi+2]);
    vec3 p1 = vec3(verts.v[vi+3], verts.v[vi+4], verts.v[vi+5]);
    vec3 p2 = vec3(verts.v[vi+6], verts.v[vi+7], verts.v[vi+8]);
    vec3 nobj = normalize(cross(p1 - p0, p2 - p0));
    mat4x3 otw = rayQueryGetIntersectionObjectToWorldEXT(rq, true);
    vec3 n = normalize(vec3(otw * vec4(nobj, 0.0)));
    if (dot(n, dir) > 0.0) n = -n;
    vec3 hitPos = cam.origin + dir * t;
    vec3 L = normalize(vec3(0.45, 0.8, 0.35));
    float diff = max(dot(n, L), 0.0);
    float shadow = 1.0;
    rayQueryEXT sq;
    rayQueryInitializeEXT(sq, topAS,
                          gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT,
                          0xFF, hitPos + n * 0.01, 0.01, L, 30.0);
    while (rayQueryProceedEXT(sq)) { }
    if (rayQueryGetIntersectionTypeEXT(sq, true) != gl_RayQueryCommittedIntersectionNoneEXT)
        shadow = 0.35;
    vec3 col = palette(inst) * (0.30 + 0.70 * diff) * shadow;
    col *= 1.0 - 0.25 * clamp(t / 14.0, 0.0, 1.0);
    col = mix(col, vec3(bary.x, bary.y, 1.0 - bary.x - bary.y), 0.18);
    outColor = vec4(col, 1.0);
}
