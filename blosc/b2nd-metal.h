/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#ifndef B2ND_METAL_H
#define B2ND_METAL_H

#include "b2nd_matmul.h"

/* Private synchronous experiment. The snapshot owns both its CPU view and
 * its device buffers. Release it after the last concurrent call returns. */
typedef struct b2nd_metal_weights b2nd_metal_weights;
typedef struct {
  b2nd_bf16_report bf16;
  bool used_metal;
  double device_seconds;
} b2nd_metal_report;

bool b2nd_metal_available(void);
int b2nd_metal_prepare(const b2nd_matmul_view *matrix, b2nd_metal_weights **out);
size_t b2nd_metal_bytes(const b2nd_metal_weights *weights);
void b2nd_metal_free(b2nd_metal_weights *weights);

/* transpose=false computes W @ x, true computes X @ W.T. The ordinary
 * BF16 implementation handles ineligible requests before any GPU writes. */
int b2nd_metal_project(const b2nd_metal_weights *weights, bool transpose,
                       const b2nd_matmul_view *vectors, const b2nd_matmul_view *out,
                       const b2nd_matmul_options *options, b2nd_metal_report *report);

/* C / Objective-C boundary. */
typedef struct {
  const b2nd_metal_weights *weights;
  bool transpose;
  b2nd_metal_report *report;
} b2nd_metal_request;

int b2nd_metal_snapshot(const b2nd_matmul_view *view, b2nd_metal_weights **out);
b2nd_matmul_view b2nd_metal_view(const b2nd_metal_weights *weights);
int b2nd_metal_execute(const b2nd_metal_request *request, const b2nd_matmul_view *x,
                       const b2nd_matmul_view *output, size_t budget);
#endif
