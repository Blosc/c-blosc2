/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

/** @file b2nd_exec_kernel.h
 * @brief Optional Blosc2 companion header for wrapping prepared MiniExpr kernels.
 *
 * Installed only when C-Blosc2 is built with MiniExpr support.
 */

#ifndef BLOSC_B2ND_EXEC_KERNEL_H
#define BLOSC_B2ND_EXEC_KERNEL_H

#include "b2nd_exec.h"
#include "miniexpr_kernel.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Materialize an input-free elementwise kernel on the destination grid. The
 * caller owns the kernel and specifies a native-order dtype matching its output.
 * Optional diagonal selects only intersecting chunks/blocks for an eye kernel. */
#define B2ND_GENERATOR_API 2
BLOSC_EXPORT int b2nd_generate(b2nd_context_t *ctx, b2nd_array_t **out,
                              const me_kernel *kernel, const int64_t *diagonal);
/** Evaluate a 1-D kernel on consecutive indices in each destination chunk,
 * starting at the global C-order index of that chunk's first element. */
BLOSC_EXPORT int b2nd_generate_flat(b2nd_context_t *ctx, b2nd_array_t **out, const me_kernel *kernel);

/**
 * @brief Wrap an already-prepared MiniExpr me_kernel into an immutable b2nd_plan_t.
 *
 * When take_ownership is true, success transfers ownership of *kernel to the
 * plan and clears *kernel to NULL; failure leaves *kernel intact. When
 * take_ownership is false, the caller must keep *kernel alive for as long as
 * the returned plan (and any derived plans or schedules) remain alive.
 */
BLOSC_EXPORT b2nd_exec_status_t b2nd_plan_from_kernel(
    me_kernel **kernel,
    bool take_ownership,
    const b2nd_reduce_options_t *reduce_options,
    b2nd_plan_t **out,
    b2nd_exec_error_t *error);

/**
 * @brief Borrow a single-region plan's context-free elementwise map kernel.
 *
 * No preparation, compilation, allocation or evaluation is performed. Returns
 * NULL for staged plans, participation masks, separate map conversions, or
 * other maps that cannot be executed independently with the plan's input slots.
 * The immutable kernel includes its captures and compiler/math/FP policy.
 * The caller must keep the plan alive throughout every use of the kernel.
 */
#define B2ND_PLAN_BORROW_MAP_KERNEL_API 1
BLOSC_EXPORT const me_kernel *b2nd_plan_borrow_map_kernel(const b2nd_plan_t *plan);

#ifdef __cplusplus
}
#endif

#endif /* BLOSC_B2ND_EXEC_KERNEL_H */
