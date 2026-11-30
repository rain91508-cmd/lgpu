#version 460
#extension GL_EXT_ray_query : require
// rtrays.frag — directed-ray oracle shader for the M5 RT checker.
// One fragment per ray (framebuffer is N_RAYS x 1); the fragment's
// ray index is gl_FragCoord.x. The committed hit record goes to
// the output SSBO in the checker's 32-byte format:
//   type, t bits, bary.u bits, bary.v bits, primitive id,
//   geometry id, instance custom index, instance id | front<<24.
// Traversal here is lavapipe's own compiled ray query on the
// STOCK reference build — the independent oracle for gate (d).
layout(set = 0, binding = 0) uniform accelerationStructureEXT tlas;
struct Ray {
    vec3 origin; float tmin;
    vec3 dir;    float tmax;
    uint flags;  uint mask; uint pad0; uint pad1;
};
layout(set = 0, binding = 1) readonly buffer Rays { Ray rays[]; };
struct Rec {
    uint type_; uint t; uint bu; uint bv;
    uint prim; uint geom; uint custom; uint instid_ff;
};
layout(set = 0, binding = 2) buffer Recs { Rec recs[]; };
layout(location = 0) out vec4 color;
void main() {
    uint i = uint(gl_FragCoord.x);
    if (i >= 14u || gl_FragCoord.y >= 1.0) {
        color = vec4(0.0);
        return;
    }
    Ray r = rays[i];
    rayQueryEXT rq;
    rayQueryInitializeEXT(rq, tlas, r.flags, r.mask, r.origin, r.tmin,
                          r.dir, r.tmax);
    while (rayQueryProceedEXT(rq)) {
    }
    Rec o;
    o.type_ = rayQueryGetIntersectionTypeEXT(rq, true);
    o.t = floatBitsToUint(rayQueryGetIntersectionTEXT(rq, true));
    o.bu = 0u; o.bv = 0u; o.prim = 0u; o.geom = 0u; o.custom = 0u;
    o.instid_ff = 0u;
    if (o.type_ == gl_RayQueryCommittedIntersectionTriangleEXT) {
        // The payload getters are only defined on a committed hit:
        // the custom-index / instance-id getters dereference the
        // hit's instance node. Same guard rtquery.frag uses.
        vec2 bc = rayQueryGetIntersectionBarycentricsEXT(rq, true);
        o.bu = floatBitsToUint(bc.x);
        o.bv = floatBitsToUint(bc.y);
        o.prim = rayQueryGetIntersectionPrimitiveIndexEXT(rq, true);
        o.geom = rayQueryGetIntersectionGeometryIndexEXT(rq, true);
        o.custom = rayQueryGetIntersectionInstanceCustomIndexEXT(rq, true);
        uint iid = rayQueryGetIntersectionInstanceIdEXT(rq, true);
        uint ff = rayQueryGetIntersectionFrontFaceEXT(rq, true) ? 1u : 0u;
        o.instid_ff = iid | (ff << 24);
    }
    recs[i] = o;
    color = vec4(0.0);
}
