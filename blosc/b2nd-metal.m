/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "b2nd-metal.h"
#include "b2nd-private.h"
#include "b2nd-bf16.h"
#include "blizz-nf12.h"

enum { SIMDS_PER_ROW = 4 };
static const char shader[] =
#include <b2nd-shader.h>
;

/* Only immutable pipelines and the thread-safe queue are shared across calls. */
static id<MTLCommandQueue> queue;

bool b2nd_metal_available(void) {
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    if (@available(macOS 11.0, *)) {
      id<MTLDevice> device = MTLCreateSystemDefaultDevice();
      if ([device supportsFamily:MTLGPUFamilyApple7]) queue = [device newCommandQueue];
    }
  });
  return queue != nil;
}

static id<MTLComputePipelineState> pipeline(bool packed, uint32_t batch) {
  static id<MTLLibrary> library;
  static id<MTLComputePipelineState> cache[2][4];
  @synchronized (queue) {
    id<MTLComputePipelineState> __strong *slot = &cache[packed][__builtin_ctz(batch)];
    if (*slot) return *slot;
    NSError *error = nil;
    if (!library) {
      MTLCompileOptions *opts = [MTLCompileOptions new];
      opts.preprocessorMacros = @{@"SIMDS_PER_ROW": @(SIMDS_PER_ROW)};
#if __MAC_OS_X_VERSION_MIN_REQUIRED >= 150000
      opts.mathMode = MTLMathModeSafe;
#else
      opts.fastMathEnabled = NO;
#endif
      library = [queue.device newLibraryWithSource:@(shader) options:opts error:&error];
    }
    NSString *name = [NSString stringWithFormat:@"%@%u", packed ? @"frame" : @"raw", batch];
    id<MTLFunction> fn = [library newFunctionWithName:name];
    if (fn) *slot = [queue.device newComputePipelineStateWithFunction:fn error:&error];
    if (!*slot) BLOSC_TRACE_ERROR("Cannot compile BF16 Metal pipeline: %s",
                                  error.localizedDescription.UTF8String ?: name.UTF8String);
    return *slot;
  }
}

@interface B2NDMetalWeights : NSObject {
@public
  b2nd_matmul_view view;
  id<MTLBuffer> data, rows;
  size_t blocks;
}
@end

@implementation B2NDMetalWeights
- (void)dealloc {
  if (view.array) b2nd_free(view.array);
}
@end

static B2NDMetalWeights *owner(const b2nd_metal_weights *weights) {
  return (__bridge B2NDMetalWeights *)weights;
}

void b2nd_metal_free(b2nd_metal_weights *weights) {
  if (weights) CFBridgingRelease(weights);
}

size_t b2nd_metal_bytes(const b2nd_metal_weights *weights) {
  B2NDMetalWeights *w = owner(weights);
  return w ? w->data.length + w->rows.length : 0;
}

b2nd_matmul_view b2nd_metal_view(const b2nd_metal_weights *weights) {
  return owner(weights)->view;
}

/* One descriptor per logical row also handles padded chunks and short last blocks. */
typedef struct { uint32_t start, bias, escapes, count; } metal_row;

static int index_frame(B2NDMetalWeights *w, const b2nd_array_t *source) {
  b2nd_array_t *a = w->view.array;
  if (a->ndim != 2 || a->sc->typesize != 2 || a->sc->chunksize != source->sc->chunksize ||
      a->sc->nchunks != source->sc->nchunks || a->blocknitems != source->blocknitems ||
      memcmp(a->shape, source->shape, 2*sizeof(int64_t)) ||
      memcmp(a->chunkshape, source->chunkshape, 2*sizeof(int32_t)) ||
      memcmp(a->blockshape, source->blockshape, 2*sizeof(int32_t))) return BLOSC2_ERROR_DATA;
  size_t length = (size_t)a->shape[0] * sizeof(metal_row);
  if (length > queue.device.maxBufferLength) return 1;
  w->rows = [queue.device newBufferWithLength:length options:MTLResourceStorageModeShared];
  if (!w->rows) return BLOSC2_ERROR_MEMORY_ALLOC;
  metal_row *rows = w->rows.contents;
  const uint8_t *base = w->data.contents;
  int row = 0, stride = (int)a->shape[1] / 8;
  int raw = (int)(a->blocknitems * 2);
  for (int64_t c = 0; c < a->sc->nchunks; ++c) {
    bool owned = false;
    uint8_t *chunk = NULL;
    int size = blosc2_schunk_get_chunk(a->sc, c, &chunk, &owned);
    if (size < 0) return size;
    if (owned) { free(chunk); return 1; }
    size_t off = (uintptr_t)chunk - (uintptr_t)base;
    if (!chunk || !size || off > w->data.length || (size_t)size > w->data.length - off)
      return BLOSC2_ERROR_DATA;
    int remain = (int)a->shape[0] - row;
    if (remain > a->chunkshape[0]) remain = a->chunkshape[0];
    for (int block = 0; remain > 0; ++block) {
      const uint8_t *stream;
      int bytes;
      bool special;
      int rc = b2nd_nf12_stream(chunk, size, a->sc->chunksize, raw, block, &stream, &bytes, &special);
      if (rc) return rc;
      if (bytes == raw) return 1;
      nf12_block b;
      rc = nf12_open(&b, stream, bytes, raw);
      if (rc) return rc;
      if (b.base < BFDOT_MIN_EXP || b.base + 15 >= BFDOT_EXP_LIMIT) return 1;
      for (int i = 0; i < b.ngroups; ++i) {
        const uint8_t *p = b.groups + 12*(size_t)i;
        if (!nf12_load32(p) && nf12_load32(p+4) >= (uint32_t)b.nescapes) return BLOSC2_ERROR_DATA;
      }
      if (!bf16_vector_safe(b.escapes, 8*(size_t)b.nescapes)) return 1;
      int n = remain < a->blockshape[0] ? remain : a->blockshape[0];
      for (int r = 0; r < n; ++r) {
        rows[row++] = (metal_row){(uint32_t)(b.groups - base + 12*(size_t)r*stride),
                                  (b.base << 7) * 0x10001u, (uint32_t)(b.escapes - base), (uint32_t)b.nescapes};
      }
      remain -= n;
      ++w->blocks;
    }
  }
  return row == a->shape[0] ? 0 : BLOSC2_ERROR_DATA;
}

int b2nd_metal_snapshot(const b2nd_matmul_view *v, b2nd_metal_weights **out) {
  @autoreleasepool {
    if (!b2nd_metal_available()) return 1;
    B2NDMetalWeights *w = [B2NDMetalWeights new];
    if (!w) return BLOSC2_ERROR_MEMORY_ALLOC;
    w->view = *v;
    w->view.array = NULL;
    w->view.data = NULL;
    w->view.offset = 0;
    w->view.nbytes = (size_t)v->shape[0] * v->shape[1] * 2;
    uint8_t *src;
    int64_t len;
    if (v->array) {
      bool owned;
      int rc = b2nd_to_cframe(v->array, &src, &len, &owned);
      if (rc < 0) return rc;
      if (owned) { free(src); return 1; }
    } else {
      src = (uint8_t *)v->data + v->offset;
      len = (int64_t)w->view.nbytes;
    }
    // shortcut: use one 32-bit byte range until larger resident weights need tiling.
    if (len <= 0 || len > UINT32_MAX || (size_t)len > queue.device.maxBufferLength) return 1;
    w->data = [queue.device newBufferWithBytes:src length:(size_t)len options:MTLResourceStorageModeShared];
    if (!w->data) return BLOSC2_ERROR_MEMORY_ALLOC;
    if (v->array) {
      int rc = b2nd_from_cframe(w->data.contents, len, false, &w->view.array);
      if (rc < 0) return rc;
      rc = index_frame(w, v->array);
      if (rc) return rc;
    } else {
      w->view.data = w->data.contents;
      if (!bf16_vector_safe(w->view.data, (size_t)len/2)) return 1;
    }
    *out = (__bridge_retained b2nd_metal_weights *)w;
    return 0;
  }
}

int b2nd_metal_execute(const b2nd_metal_request *request, const b2nd_matmul_view *x,
                       const b2nd_matmul_view *output, size_t budget) {
  @autoreleasepool {
    B2NDMetalWeights *w = owner(request->weights);
    int64_t batch = request->transpose ? x->shape[0] : 1;
    if (batch != 1 && batch != 2 && batch != 4 && batch != 8) return 1;
    uint32_t shape[2] = {(uint32_t)w->view.shape[0], (uint32_t)w->view.shape[1]/8};
    size_t xb = (size_t)batch * shape[1] * 16;
    size_t yb = (size_t)batch * shape[0] * sizeof(float);
    size_t scratch = xb + yb + sizeof(shape);
    id<MTLDevice> dev = queue.device;
    if (scratch > budget || xb > dev.maxBufferLength || yb > dev.maxBufferLength ||
        yb/4 > UINT32_MAX) return 1;
    const uint8_t *src = (const uint8_t *)x->data + x->offset;
    if (!bf16_vector_safe(src, xb/2)) return 1;

    id<MTLComputePipelineState> ps = pipeline(w->rows != nil, (uint32_t)batch);
    NSUInteger threads = 32 * SIMDS_PER_ROW;
    if (!ps || ps.threadExecutionWidth != 32 || ps.maxTotalThreadsPerThreadgroup < threads) return 1;
    id<MTLBuffer> input = [dev newBufferWithBytes:src length:xb options:MTLResourceStorageModeShared];
    id<MTLBuffer> result = [dev newBufferWithLength:yb options:MTLResourceStorageModeShared];
    if (!input || !result) return 1;
    id<MTLCommandBuffer> command = [queue commandBuffer];
    id<MTLComputeCommandEncoder> encoder = [command computeCommandEncoder];
    if (!encoder) return 1;
    [encoder setComputePipelineState:ps];
    [encoder setBuffer:w->data offset:0 atIndex:0];
    [encoder setBuffer:input offset:0 atIndex:1];
    [encoder setBuffer:w->rows ?: w->data offset:0 atIndex:2];
    [encoder setBuffer:result offset:0 atIndex:3];
    [encoder setBytes:shape length:sizeof(shape) atIndex:4];
    [encoder dispatchThreadgroups:MTLSizeMake(shape[0], 1, 1) threadsPerThreadgroup:MTLSizeMake(threads, 1, 1)];
    [encoder endEncoding];
    [command commit];
    [command waitUntilCompleted];
    if (command.status != MTLCommandBufferStatusCompleted) {
      BLOSC_TRACE_ERROR("BF16 Metal command failed: %s", command.error.localizedDescription.UTF8String ?: "no detail");
      return BLOSC2_ERROR_FAILURE;
    }
    memcpy((uint8_t *)output->data + output->offset, result.contents, yb);
    b2nd_metal_report *report = request->report;
    report->used_metal = true;
    report->device_seconds = command.GPUEndTime - command.GPUStartTime;
    report->bf16.fused_blocks = w->blocks;
    report->bf16.encoded_bytes = w->rows ? w->data.length : 0;
    report->bf16.matmul.execution = (b2nd_matmul_report){
        .tasks=shape[0], .kernel_calls=1, .scratch_bytes=scratch, .gathered_bytes=xb, .gemv=batch==1};
    return 0;
  }
}
