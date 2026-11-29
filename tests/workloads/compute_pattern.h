// compute_pattern.h — shared deterministic input generator for the
// S4 compute workloads (saxpy.c, reduce.c).
//
// value(stream, i) is a pure hash of (stream, i): a splitmix64 mix
// whose output bits are reinterpreted as an IEEE-754 float with a
// random sign, a random 23-bit mantissa, and an exponent field of
// 126 or 127, so magnitudes cover [0.5, 2) with full mantissa
// variety (not just dyadic values) and results lie in [-2, 2).
// Every consumer that asks for the same (stream, i) gets the exact
// same bits, on CPU and in test expectations alike.
#ifndef COMPUTE_PATTERN_H
#define COMPUTE_PATTERN_H

#include <stdint.h>
#include <string.h>

static inline uint64_t compute_pattern_mix(uint64_t z) {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z = z ^ (z >> 31);
    return z;
}

static inline float compute_pattern_value(uint32_t stream, uint32_t index) {
    uint64_t z = 0x9E3779B97F4A7C15ULL * (uint64_t)(index + 1u)
               + 0xD1B54A32D192ED03ULL * (uint64_t)(stream + 1u);
    z = compute_pattern_mix(z);
    uint32_t sign = (uint32_t)(z >> 63) << 31;
    uint32_t expo = 126u + (uint32_t)((z >> 62) & 1u);  // [0.5,1) or [1,2)
    uint32_t mant = (uint32_t)(z & 0x7FFFFFu);
    uint32_t bits = sign | (expo << 23) | mant;
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

// Stream assignments: SAXPY's x and the reduction input share
// stream 1 so reduce.c sees exactly SAXPY's x values.
static inline float compute_pattern_x(uint32_t index) {
    return compute_pattern_value(1u, index);
}
static inline float compute_pattern_y(uint32_t index) {
    return compute_pattern_value(2u, index);
}

#endif // COMPUTE_PATTERN_H
