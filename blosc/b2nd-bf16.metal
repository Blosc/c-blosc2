/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#include <metal_stdlib>
using namespace metal;

// A frame can start a slot at any byte. Read exactly 12 or 16 bytes.
inline uint load32(device const uchar *p) {
    return as_type<uint>(uchar4(*reinterpret_cast<device const packed_uchar4 *>(p)));
}

inline uint4 decode8(device const uchar *w, uint4 row, uint i) {
    device const uchar *p = w + row.x + 12*i;
    uint meta = load32(p);
    if (!meta) {
        // Indices were checked once on the immutable snapshot.
        p = w + row.z + 16*load32(p + 4);
        return uint4(load32(p), load32(p+4), load32(p+8), load32(p+12));
    }
    uint4 m = uint4(as_type<uchar4>(meta));
    uint a = load32(p+4), b = load32(p+8);
    uint4 low = uint4(a, a >> 16, b, b >> 16);
    uint4 even = ((m & 0x87) << 8) | (low & 255);
    uint4 odd = ((m & 0x40) << 9) | ((m & 0x38) << 5) | ((low >> 8) & 255);
    return (even | (odd << 16)) + row.y;
}

inline float4 evenf(uint4 r) { return as_type<float4>(r << 16); }
inline float4 oddf(uint4 r) { return as_type<float4>(r & 0xffff0000u); }

constant uint groups = SIMDS_PER_ROW;

template <bool packed, uint N>
inline void project(device const uchar *w, device const uint4 *x, device const uint4 *rows,
                    device float *y, uint2 shape, uint row, uint tid, threadgroup float *partial) {
    uint4 desc = packed ? rows[row] : uint4(0);
    float4 a[N] = {}, b[N] = {};
    for (uint i = tid; i < shape.y; i += 32*groups) {
        uint4 u = packed ? decode8(w, desc, i)
                         : reinterpret_cast<device const uint4 *>(w)[row*shape.y+i];
        float4 left = evenf(u), right = oddf(u);
        #pragma unroll
        for (uint j = 0; j < N; ++j) {
            uint4 v = x[j*shape.y+i];
            a[j] = fma(left, evenf(v), a[j]);
            b[j] = fma(right, oddf(v), b[j]);
        }
    }
    #pragma unroll
    for (uint j = 0; j < N; ++j) {
        float total = simd_sum(dot(a[j]+b[j], float4(1)));
        if (tid%32 == 0) partial[j*groups+tid/32] = total;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint j = tid/32; j < N; j += groups) {
        float sum = simd_sum(tid%32 < groups ? partial[j*groups+tid%32] : 0.0f);
        if (tid%32 == 0) y[j*shape.x+row] = sum;
    }
}

#define PROJECT(NAME, PACKED, N) \
kernel void NAME(device const uchar *w [[buffer(0)]], device const uint4 *x [[buffer(1)]], \
                 device const uint4 *rows [[buffer(2)]], device float *y [[buffer(3)]], \
                 constant uint2 &shape [[buffer(4)]], uint row [[threadgroup_position_in_grid]], \
                 uint tid [[thread_index_in_threadgroup]]) { \
    threadgroup float partial[N*groups]; \
    project<PACKED, N>(w, x, rows, y, shape, row, tid, partial); \
}
PROJECT(raw1, false, 1)
PROJECT(raw2, false, 2)
PROJECT(raw4, false, 4)
PROJECT(raw8, false, 8)
PROJECT(frame1, true, 1)
PROJECT(frame2, true, 2)
PROJECT(frame4, true, 4)
PROJECT(frame8, true, 8)
