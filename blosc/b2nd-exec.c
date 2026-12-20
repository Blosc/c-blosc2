/*********************************************************************
  Copyright (c) 2026 Blosc Development Team
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/
#include "b2nd-exec-private.h"
#include "b2nd-private.h"
#include "b2nd-exec-launch.h"
#include "b2nd-cast.h"
#include "b2nd-f16.h"
#include "miniexpr_reduce.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Keep the inline MiniExpr vector loops above outside the strict FP scope. */
#if defined(__clang__) && !defined(__EMSCRIPTEN__)
#pragma STDC FENV_ACCESS ON
#endif

/* Each operation has an independent four-bit IEEE status in the public report. */
typedef struct { char op; uint16_t left, right; } complex_map_step;
#define COMPLEX_MAP_STEPS 16

typedef struct { me_kernel *kernel[2]; me_dtype dtype, cast_from; bool inverse; } map_boundary;

struct b2nd_exec_plan {
    map_boundary *boundaries;
    size_t nboundaries;
    complex_map_step *complex_steps;
    me_kernel *kernel;
    bool owns_kernel;
    b2nd_exec_plan *mask_plan;
    bool mask_only_inputs[B2ND_EXEC_MAX_INPUTS];
    me_kernel *initial_kernel;
    me_kernel *cast_kernel;
    me_dtype panel_source;
    size_t uncast_width;
    uint64_t initial_value;
    b2nd_exec_op root_op;
    me_dtype requested_dtype;
    double ddof;
    bool array_statistics;
    b2nd_exec_plan_info info;
    b2nd_exec_node *nodes;
    size_t nnodes;
    uint32_t root;
    uint32_t direct_slot;
    uint32_t mask_slot;
    bool appended_mask;
    b2nd_exec_input_meta inputs[B2ND_EXEC_MAX_INPUTS];
};

struct b2nd_exec_schedule {
    const b2nd_exec_plan *plan;
    b2nd_exec_schedule_info info;
    b2nd_exec_input_meta inputs[B2ND_EXEC_MAX_INPUTS];
    bool matches_shape[B2ND_EXEC_MAX_INPUTS];
    bool reduced_axis[B2ND_EXEC_MAX_RANK];
    bool suffix_reduction;
    size_t max_mapped_bytes;
    unsigned complex_contraction, map_contraction;
    size_t mask_offset;
    b2nd_exec_partition_layout partition;
};

const me_kernel *b2nd_exec_plan_borrow_map_kernel(const b2nd_exec_plan *plan) {
    if (!plan || !plan->kernel || plan->nboundaries || plan->info.ncomplex_steps || plan->cast_kernel ||
        plan->panel_source || plan->info.has_where || plan->appended_mask) {
        return NULL;
    }
    me_kernel_info info = ME_KERNEL_INFO_INITIALIZER;
    size_t ninputs = 0;
    if (me_describe(plan->kernel, &info) != ME_SUCCESS ||
        me_describe_input_count(plan->kernel, &ninputs) != ME_SUCCESS ||
        ninputs != plan->info.ninputs || info.cardinality != ME_ELEMENTWISE ||
        info.context_ndim || info.output_dtype != plan->info.map_dtype) {
        return NULL;
    }
    return plan->kernel;
}

static me_status exec_error(me_error *error, me_status status, const char *message) {
    if (error) {
        *error = (me_error){0};
        error->status = status;
        snprintf(error->message, sizeof(error->message), "%s", message);
    }
    return status;
}

/* Descriptor admission only: arithmetic inference remains in the typed core.
 * Strings/complex extrema are deliberately not admitted by this first slice. */
static size_t numeric_width(me_dtype dtype) {
    return me_extrema_itemsize(dtype);
}

static bool complex_dtype(me_dtype dtype) {
    return dtype == ME_COMPLEX64 || dtype == ME_COMPLEX128;
}

static size_t input_width(me_dtype dtype) {
    return complex_dtype(dtype) ? (dtype == ME_COMPLEX64 ? 8 : 16) : numeric_width(dtype);
}

static bool integer_dtype(me_dtype dtype) {
    switch (dtype) {
        case ME_INT8: case ME_INT16: case ME_INT32: case ME_INT64:
        case ME_UINT8: case ME_UINT16: case ME_UINT32: case ME_UINT64:
            return true;
        default: return false;
    }
}

static bool saturating_mean(b2nd_exec_op op, me_dtype source, me_dtype accumulator) {
#ifdef ME_SATURATING_MEAN_SPAN_API
    return op == B2ND_EXEC_MEAN && (source == ME_FLOAT32 || source == ME_FLOAT64) &&
           integer_dtype(accumulator);
#else
    (void)op; (void)source; (void)accumulator;
    return false;
#endif
}

static bool defer_integer_cast(b2nd_exec_op op, me_dtype source, me_dtype accumulator) {
    /* Casting each integer before modular addition is equivalent to narrowing the sum once. */
    return saturating_mean(op, source, accumulator) || (integer_dtype(accumulator) &&
        ((op == B2ND_EXEC_MEAN && integer_dtype(source)) || (op == B2ND_EXEC_SUM && source == ME_BOOL)));
}

static bool integer_sum(const b2nd_exec_plan *plan) {
    return plan->info.reducer == ME_REDUCTION_SUM &&
        (integer_dtype(plan->info.map_dtype) || plan->info.map_dtype == ME_BOOL ||
         saturating_mean(plan->root_op, plan->info.map_dtype, plan->requested_dtype)) &&
        (integer_dtype(plan->info.dtype) || plan->root_op == B2ND_EXEC_MEAN);
}

static me_reduction_kind reduction_kind(b2nd_exec_op op) {
    switch (op) {
        case B2ND_EXEC_MIN: return ME_REDUCTION_MIN;
        case B2ND_EXEC_MAX: return ME_REDUCTION_MAX;
        case B2ND_EXEC_SUM: case B2ND_EXEC_MEAN: case B2ND_EXEC_CUMULATIVE_SUM: return ME_REDUCTION_SUM;
        case B2ND_EXEC_PROD: case B2ND_EXEC_CUMULATIVE_PROD: return ME_REDUCTION_PROD;
        case B2ND_EXEC_ANY: return ME_REDUCTION_ANY;
        case B2ND_EXEC_ALL: return ME_REDUCTION_ALL;
        default: return ME_REDUCTION_NONE;
    }
}

static bool is_argextrema_op(b2nd_exec_op op) {
    return op == B2ND_EXEC_ARGMIN || op == B2ND_EXEC_ARGMAX;
}

static bool is_moments_op(b2nd_exec_op op) {
    return op == B2ND_EXEC_VAR || op == B2ND_EXEC_STD;
}

static bool is_scan_op(b2nd_exec_op op) {
    return op == B2ND_EXEC_CUMULATIVE_SUM || op == B2ND_EXEC_CUMULATIVE_PROD;
}

static bool is_reduction_op(b2nd_exec_op op) {
    return reduction_kind(op) != ME_REDUCTION_NONE || is_argextrema_op(op) || is_moments_op(op);
}

static bool discrete_statistics(const b2nd_exec_plan *plan, me_dtype source) {
    me_dtype dtype = plan->requested_dtype;
    return (dtype == ME_BOOL || integer_dtype(dtype)) &&
           (is_moments_op(plan->root_op) ||
            (plan->root_op == B2ND_EXEC_MEAN && (plan->array_statistics || dtype == ME_BOOL || complex_dtype(source))));
}

/* Mixed real/complex and float-to-integer accumulators need conversions
 * outside MiniExpr's implicit result promotion rules. */
static bool panel_conversion(const b2nd_exec_plan *plan, me_dtype source) {
    me_dtype target = plan->requested_dtype;
    if (!target || !input_width(target)) return false;
    if (is_moments_op(plan->root_op)) return complex_dtype(target) && !complex_dtype(source);
    if (plan->info.reducer != ME_REDUCTION_SUM && plan->info.reducer != ME_REDUCTION_PROD) return false;
    if (complex_dtype(source) != complex_dtype(target)) return true;
    return (source == ME_FLOAT32 || source == ME_FLOAT64) && integer_dtype(target) &&
           plan->root_op != B2ND_EXEC_MEAN;
}

static void complex_result_info(b2nd_exec_plan *plan, me_dtype source, me_dtype acc) {
    b2nd_exec_plan_info *info = &plan->info;
    info->map_dtype = source;
    info->map_itemsize = input_width(source);
    if (is_argextrema_op(plan->root_op)) info->dtype = ME_INT64;
    else if (info->reducer == ME_REDUCTION_ANY || info->reducer == ME_REDUCTION_ALL) info->dtype = ME_BOOL;
    else if (is_moments_op(plan->root_op) && plan->requested_dtype == ME_AUTO)
        info->dtype = source == ME_COMPLEX64 ? ME_FLOAT32 : ME_FLOAT64;
    else info->dtype = acc;
    plan->requested_dtype = acc;
    info->itemsize = input_width(info->dtype);
    info->cardinality = ME_ELEMENTWISE;
    info->partitionable = !info->reduction;
}

/* NumPy sum/prod with dtype=bool are logical reductions, including real maps. */
static me_dtype exec_accumulator_dtype(me_dtype source, me_reduction_kind reducer,
                                        me_dtype requested) {
    if (requested == ME_BOOL && (reducer == ME_REDUCTION_SUM || reducer == ME_REDUCTION_PROD) &&
        numeric_width(source)) return ME_BOOL;
    return me_reduce_accumulator_dtype(source, reducer, requested);
}

static void result_info(b2nd_exec_plan_info *out, b2nd_exec_op root_op,
                        me_dtype requested_dtype, const me_kernel_info *map) {
    out->map_dtype = map->output_dtype;
    out->map_itemsize = map->output_itemsize;
    if (root_op == B2ND_EXEC_MEAN && integer_dtype(requested_dtype)) {
        out->dtype = ME_FLOAT64;
    } else if (is_argextrema_op(root_op)) {
        out->dtype = ME_INT64;
    } else if (is_moments_op(root_op)) {
        out->dtype = requested_dtype != ME_AUTO ? requested_dtype :
            (map->output_dtype == ME_FLOAT32 ? ME_FLOAT32 : ME_FLOAT64);
    } else {
        out->dtype = exec_accumulator_dtype(map->output_dtype, out->reducer, requested_dtype);
    }
    out->itemsize = numeric_width(out->dtype);
    out->cardinality = map->cardinality;
    out->context_ndim = map->context_ndim;
}

static bool load_scalar_u64(me_dtype dtype, const void *src, uint64_t *out) {
    size_t width = numeric_width(dtype);
    if (!width || !src || !out) {
        return false;
    }
    if (dtype == ME_FLOAT32 || dtype == ME_FLOAT64) {
        *out = 0;
        memcpy(out, src, width);
        return true;
    }
    switch (dtype) {
        case ME_BOOL: {
            uint8_t v;
            memcpy(&v, src, sizeof(v));
            *out = v ? 1 : 0;
            return true;
        }
        case ME_INT8: {
            int8_t v;
            memcpy(&v, src, sizeof(v));
            *out = (uint64_t)(int64_t)v;
            return true;
        }
        case ME_INT16: {
            int16_t v;
            memcpy(&v, src, sizeof(v));
            *out = (uint64_t)(int64_t)v;
            return true;
        }
        case ME_INT32: {
            int32_t v;
            memcpy(&v, src, sizeof(v));
            *out = (uint64_t)(int64_t)v;
            return true;
        }
        case ME_INT64: {
            int64_t v;
            memcpy(&v, src, sizeof(v));
            *out = (uint64_t)v;
            return true;
        }
        case ME_UINT8: {
            uint8_t v;
            memcpy(&v, src, sizeof(v));
            *out = v;
            return true;
        }
        case ME_UINT16: {
            uint16_t v;
            memcpy(&v, src, sizeof(v));
            *out = v;
            return true;
        }
        case ME_UINT32: {
            uint32_t v;
            memcpy(&v, src, sizeof(v));
            *out = v;
            return true;
        }
        case ME_UINT64: {
            uint64_t v;
            memcpy(&v, src, sizeof(v));
            *out = v;
            return true;
        }
        default:
            return false;
    }
}

me_status b2nd_exec_validate_descriptor(const b2nd_exec_descriptor *d,
                                       bool allow_stages, me_error *error) {
    if (!d || d->struct_size != sizeof(*d) || !d->nodes ||
        !d->nnodes || d->nnodes > B2ND_EXEC_MAX_NODES ||
        d->ninputs > B2ND_EXEC_MAX_INPUTS || d->root >= d->nnodes) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution descriptor bounds");
    }
    bool slots[B2ND_EXEC_MAX_INPUTS] = {0};
    unsigned depth[B2ND_EXEC_MAX_NODES] = {0};
    size_t captures = 0, inputs = 0;
    for (size_t i = 0; i < d->nnodes; i++) {
        const b2nd_exec_node *n = &d->nodes[i];
        if (n->struct_size != sizeof(*n) || n->id != i || n->nargs > 3) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution node ID or size");
        }
        size_t arity;
        switch (n->op) {
            case B2ND_EXEC_INPUT: case B2ND_EXEC_CAPTURE: arity = 0; break;
            case B2ND_EXEC_NEGATE: case B2ND_EXEC_MIN: case B2ND_EXEC_MAX:
            case B2ND_EXEC_SUM: case B2ND_EXEC_PROD:
            case B2ND_EXEC_ANY: case B2ND_EXEC_ALL:
            case B2ND_EXEC_ARGMIN: case B2ND_EXEC_ARGMAX:
            case B2ND_EXEC_VAR: case B2ND_EXEC_STD: case B2ND_EXEC_MEAN:
            case B2ND_EXEC_CUMULATIVE_SUM: case B2ND_EXEC_CUMULATIVE_PROD: arity = 1; break;
            case B2ND_EXEC_CAST: case B2ND_EXEC_INVERT: case B2ND_EXEC_NOT:
            case B2ND_EXEC_POS: arity = 1; break;
            case B2ND_EXEC_ADD: case B2ND_EXEC_SUBTRACT: case B2ND_EXEC_MULTIPLY:
            case B2ND_EXEC_DIVIDE: case B2ND_EXEC_LT: case B2ND_EXEC_GT:
            case B2ND_EXEC_EQ: case B2ND_EXEC_NE: case B2ND_EXEC_LE: case B2ND_EXEC_GE:
            case B2ND_EXEC_BITAND: case B2ND_EXEC_BITOR: case B2ND_EXEC_BITXOR:
            case B2ND_EXEC_FLOORDIV: case B2ND_EXEC_MOD: case B2ND_EXEC_POWER:
            case B2ND_EXEC_LSHIFT: case B2ND_EXEC_RSHIFT:
            case B2ND_EXEC_AND: case B2ND_EXEC_OR: arity = 2; break;
            case B2ND_EXEC_SELECT: arity = 3; break;
            case B2ND_EXEC_FUNCTION:
                if (!n->nargs || !memchr(n->function, 0, sizeof(n->function)) || !n->function[0]) {
                    return exec_error(error, ME_ERR_INVALID_ARG, "Invalid typed function descriptor");
                }
                for (size_t k = 0; n->function[k]; k++) {
                    unsigned char c = (unsigned char)n->function[k];
                    if (!((c >= 'a' && c <= 'z') || c == '_' || (k && c >= '0' && c <= '9'))) {
                        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid typed function identifier");
                    }
                }
                arity = n->nargs;
                break;
            default: return exec_error(error, ME_ERR_UNSUPPORTED, "Unsupported execution operation");
        }
        if (n->nargs != arity) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution operation arity");
        }
        depth[i] = 1;
        for (size_t a = 0; a < n->nargs; a++) {
            if (n->args[a] >= i || (!allow_stages && is_reduction_op(d->nodes[n->args[a]].op))) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Forward, cyclic or nested reduction reference");
            }
            unsigned next = depth[n->args[a]] + 1;
            if (next > depth[i]) {
                depth[i] = next;
            }
        }
        if (depth[i] > B2ND_EXEC_MAX_DEPTH) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Execution graph depth exceeded");
        }
        if (n->op == B2ND_EXEC_INPUT || n->op == B2ND_EXEC_CAPTURE) {
            size_t width = n->op == B2ND_EXEC_INPUT ? input_width(n->dtype) : numeric_width(n->dtype);
            if (!width || n->itemsize != width) {
                return exec_error(error, ME_ERR_SIGNATURE, "Unsupported dtype or invalid scalar width");
            }
        }
        if (n->op == B2ND_EXEC_INPUT) {
            if (n->slot >= d->ninputs || slots[n->slot] || n->scalar_size) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Invalid or duplicate execution input slot");
            }
            slots[n->slot] = true;
            inputs++;
        } else if (n->op == B2ND_EXEC_CAPTURE) {
            if (++captures > B2ND_EXEC_MAX_CAPTURES || n->scalar_size != n->itemsize ||
                (n->category != ME_CAPTURE_TYPED && n->category != ME_CAPTURE_WEAK) ||
                (n->dtype == ME_BOOL && n->scalar[0] > 1)) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Malformed execution scalar capture");
            }
        } else if (n->op == B2ND_EXEC_CAST) {
            if (!input_width(n->dtype) || n->itemsize != input_width(n->dtype) || n->scalar_size) {
                return exec_error(error, ME_ERR_SIGNATURE, "Invalid typed cast target");
            }
        } else if (n->op == B2ND_EXEC_SUM || n->op == B2ND_EXEC_PROD ||
                   n->op == B2ND_EXEC_MIN || n->op == B2ND_EXEC_MAX ||
                   is_moments_op(n->op) || n->op == B2ND_EXEC_MEAN || is_scan_op(n->op)) {
            if (n->dtype != ME_AUTO &&
                (!input_width(n->dtype) || n->itemsize != input_width(n->dtype) || n->scalar_size)) {
                return exec_error(error, ME_ERR_SIGNATURE, "Invalid typed reduction dtype");
            }
            if (n->dtype == ME_AUTO && (n->itemsize || n->scalar_size)) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Malformed reduction dtype constraint");
            }
        } else if (n->dtype != ME_AUTO || n->itemsize || n->scalar_size) {
            return exec_error(error, ME_ERR_UNSUPPORTED, "Operation dtype constraints are not yet supported");
        }
        if (n->array_statistics && !is_moments_op(n->op) && n->op != B2ND_EXEC_MEAN) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Unexpected array statistics policy");
        }
        if ((n->include_initial || n->binary16_scan) && !is_scan_op(n->op)) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Prefix options require a scan");
        }
        if (is_scan_op(n->op) && (n->has_where || n->keepdims)) {
            return exec_error(error, ME_ERR_UNSUPPORTED, "Scans do not accept masks or keepdims");
        }
        if (is_reduction_op(n->op)) {
            if (n->has_where) {
                if (n->where >= i ||
                    (d->nodes[n->where].op == B2ND_EXEC_INPUT && d->nodes[n->where].dtype != ME_BOOL)) {
                    return exec_error(error, ME_ERR_UNSUPPORTED, "Reduction where requires a Boolean map");
                }
            }
            if (!allow_stages && i != d->root) {
                return exec_error(error, ME_ERR_UNSUPPORTED, "Only root reductions are supported");
            }
            if ((!n->has_axes && n->naxes) || n->naxes > B2ND_EXEC_MAX_RANK) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution reduction axes");
            }
            for (size_t k = 0; k < n->naxes; k++) {
                if (n->axes[k] < -B2ND_EXEC_MAX_RANK || n->axes[k] >= B2ND_EXEC_MAX_RANK) {
                    return exec_error(error, ME_ERR_INVALID_ARG, "Reduction axis exceeds maximum rank");
                }
            }
            if (is_moments_op(n->op)) {
                if (!isfinite(n->ddof)) {
                    return exec_error(error, ME_ERR_INVALID_ARG, "Invalid ddof for statistical reduction");
                }
            } else if (n->ddof != 0.0) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Unexpected ddof on non-moment reduction");
            }
            if (n->has_initial) {
                if (n->op == B2ND_EXEC_ANY || n->op == B2ND_EXEC_ALL ||
                    is_argextrema_op(n->op) || is_moments_op(n->op) || n->op == B2ND_EXEC_MEAN) {
                    return exec_error(error, ME_ERR_INVALID_ARG,
                                      "This reduction does not accept initial values");
                }
                size_t iw = numeric_width(n->initial_dtype);
                if (!iw || n->initial_size != iw ||
                    (n->initial_category != ME_CAPTURE_TYPED &&
                     n->initial_category != ME_CAPTURE_WEAK) ||
                    (n->initial_dtype == ME_BOOL && n->initial_scalar[0] > 1)) {
                    return exec_error(error, ME_ERR_INVALID_ARG,
                                      "Malformed execution reduction initial scalar");
                }
            } else if (n->initial_size || n->initial_dtype != ME_AUTO) {
                return exec_error(error, ME_ERR_INVALID_ARG,
                                  "Unexpected initial payload without has_initial");
            }
        } else if (n->has_axes || n->naxes || n->keepdims || n->has_initial || n->has_where ||
                   n->initial_size || n->initial_dtype != ME_AUTO || n->ddof != 0.0) {
            return exec_error(error, ME_ERR_INVALID_ARG,
                              "Unexpected reduction options on non-reduction node");
        }
    }
    if (inputs != d->ninputs) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Missing execution input slot");
    }
    return ME_SUCCESS;
}

static const char *cast_name(me_dtype dtype) {
    switch (dtype) {
        case ME_BOOL: return "bool";
        case ME_INT8: return "int8"; case ME_UINT8: return "uint8";
        case ME_INT16: return "int16"; case ME_UINT16: return "uint16";
        case ME_INT32: return "int32"; case ME_UINT32: return "uint32";
        case ME_INT64: return "int64"; case ME_UINT64: return "uint64";
        case ME_FLOAT32: return "float32"; case ME_FLOAT64: return "float64";
        default: return NULL;
    }
}

static const char *binary_operator(b2nd_exec_op op) {
    switch (op) {
        case B2ND_EXEC_ADD: return " + "; case B2ND_EXEC_SUBTRACT: return " - ";
        case B2ND_EXEC_MULTIPLY: return " * "; case B2ND_EXEC_DIVIDE: return " / ";
        case B2ND_EXEC_LT: return " < "; case B2ND_EXEC_GT: return " > ";
        case B2ND_EXEC_EQ: return " == "; case B2ND_EXEC_NE: return " != ";
        case B2ND_EXEC_LE: return " <= "; case B2ND_EXEC_GE: return " >= ";
        case B2ND_EXEC_BITAND: return " & "; case B2ND_EXEC_BITOR: return " | ";
        case B2ND_EXEC_BITXOR: return " ^ "; case B2ND_EXEC_FLOORDIV: return " // ";
        case B2ND_EXEC_MOD: return " % "; case B2ND_EXEC_POWER: return " ** ";
        case B2ND_EXEC_LSHIFT: return " << "; case B2ND_EXEC_RSHIFT: return " >> ";
        case B2ND_EXEC_AND: return " and "; case B2ND_EXEC_OR: return " or ";
        default: return NULL;
    }
}

static bool emit_text(char *source, size_t capacity, size_t *used, const char *text) {
    size_t length = strlen(text);
    if (length >= capacity - *used) {
        return false;
    }
    memcpy(source + *used, text, length + 1);
    *used += length;
    return true;
}

static bool power_literal(const b2nd_exec_node *n, bool integer_powers, int *out_val) {
    if (!n || n->op != B2ND_EXEC_CAPTURE) return false;
    /* MiniExpr also lowers x**2 to x*x by default. Keep typed and floating exponents for promotion. */
    if (!integer_powers && (n->category != ME_CAPTURE_WEAK || !integer_dtype(n->dtype))) return false;
    int64_t iv = 0;
    switch (n->dtype) {
        case ME_INT8: { int8_t v; memcpy(&v, n->scalar, sizeof(v)); iv = v; break; }
        case ME_INT16: { int16_t v; memcpy(&v, n->scalar, sizeof(v)); iv = v; break; }
        case ME_INT32: { int32_t v; memcpy(&v, n->scalar, sizeof(v)); iv = v; break; }
        case ME_INT64: { int64_t v; memcpy(&v, n->scalar, sizeof(v)); iv = v; break; }
        case ME_UINT8: { uint8_t v; memcpy(&v, n->scalar, sizeof(v)); iv = v; break; }
        case ME_UINT16: { uint16_t v; memcpy(&v, n->scalar, sizeof(v)); iv = v; break; }
        case ME_UINT32: { uint32_t v; memcpy(&v, n->scalar, sizeof(v)); iv = v; break; }
        case ME_UINT64: {
            uint64_t v;
            memcpy(&v, n->scalar, sizeof(v));
            if (v > 64) return false;
            iv = (int64_t)v;
            break;
        }
        case ME_FLOAT32: {
            float v;
            memcpy(&v, n->scalar, sizeof(v));
            if (!isfinite(v) || v < -64.0f || v > 64.0f || (float)(int)v != v) return false;
            iv = (int)v;
            break;
        }
        case ME_FLOAT64: {
            double v;
            memcpy(&v, n->scalar, sizeof(v));
            if (!isfinite(v) || v < -64.0 || v > 64.0 || (double)(int)v != v) return false;
            iv = (int)v;
            break;
        }
        default:
            return false;
    }
    if (iv < -64 || iv > 64 || (!integer_powers && iv != 2)) return false;
    *out_val = (int)iv;
    return true;
}

/* Inline single-use arithmetic into one fused expression. Only shared
 * computed nodes need temporaries: blindly expanding a DAG is exponential,
 * while assigning every input/capture inhibits core batch fusion. */
static bool emit_map(char *source, size_t capacity, size_t *used,
                     const b2nd_exec_node *nodes, const unsigned *uses,
                     uint32_t id, bool definition, bool integer_powers) {
    const b2nd_exec_node *n = &nodes[id];
    char name[24];
    if (n->op == B2ND_EXEC_INPUT || n->op == B2ND_EXEC_CAPTURE || (uses[id] > 1 && !definition)) {
        snprintf(name, sizeof(name), "%c%u",
            n->op == B2ND_EXEC_INPUT ? 'i' : n->op == B2ND_EXEC_CAPTURE ? 'c' : 'v',
            n->op == B2ND_EXEC_INPUT ? n->slot : id);
        return emit_text(source, capacity, used, name);
    }
    if (n->op == B2ND_EXEC_FUNCTION || n->op == B2ND_EXEC_CAST || n->op == B2ND_EXEC_SELECT) {
        const char *function = n->op == B2ND_EXEC_CAST ? cast_name(n->dtype) :
            n->op == B2ND_EXEC_SELECT ? "where" : n->function;
        bool is_pow = n->op == B2ND_EXEC_FUNCTION && n->nargs == 2 && strcmp(n->function, "pow") == 0;
        if (!emit_text(source, capacity, used, function) || !emit_text(source, capacity, used, "(")) return false;
        for (size_t a = 0; a < n->nargs; a++) {
            if (a && !emit_text(source, capacity, used, ", ")) return false;
            int exp_val = 0;
            if (a == 1 && is_pow && power_literal(&nodes[n->args[1]], integer_powers, &exp_val)) {
                snprintf(name, sizeof(name), "%d", exp_val);
                if (!emit_text(source, capacity, used, name)) return false;
            } else if (!emit_map(source, capacity, used, nodes, uses, n->args[a], false, integer_powers)) {
                return false;
            }
        }
        return emit_text(source, capacity, used, ")");
    }
    const char *prefix = n->op == B2ND_EXEC_NEGATE ? "(-" :
        n->op == B2ND_EXEC_POS ? "(+" :
        n->op == B2ND_EXEC_INVERT ? "(~" : n->op == B2ND_EXEC_NOT ? "(not " : "(";
    if (!emit_text(source, capacity, used, prefix) ||
        !emit_map(source, capacity, used, nodes, uses, n->args[0], false, integer_powers)) {
        return false;
    }
    if (n->nargs == 2) {
        const char *op = binary_operator(n->op);
        if (!emit_text(source, capacity, used, op)) return false;
        int exp_val = 0;
        if (n->op == B2ND_EXEC_POWER && power_literal(&nodes[n->args[1]], integer_powers, &exp_val)) {
            snprintf(name, sizeof(name), "%d", exp_val);
            if (!emit_text(source, capacity, used, name)) return false;
        } else if (!emit_map(source, capacity, used, nodes, uses, n->args[1], false, integer_powers)) {
            return false;
        }
    }
    return emit_text(source, capacity, used, ")");
}

static me_status prepare_complex_steps(b2nd_exec_plan *plan, const unsigned *uses,
                                       me_dtype dtype, me_error *error) {
    uint16_t slots[B2ND_EXEC_MAX_NODES];
    /* The compiled MiniExpr kernel covers general maps. Use ordered spans
     * only where we can additionally report each operation's FP status. */
    complex_map_step steps[COMPLEX_MAP_STEPS];
    size_t count = 0;
    uint64_t operations = 0;
    for (size_t i = 0; i < plan->nnodes; i++) {
        if (!uses[i]) continue;
        const b2nd_exec_node *node = plan->nodes + i;
        if (node->op == B2ND_EXEC_INPUT) {
            if (node->dtype != dtype) return ME_SUCCESS;
            slots[i] = (uint16_t)node->slot;
            continue;
        }
        unsigned code;
        switch (node->op) {
            case B2ND_EXEC_ADD: code = 1; break;
            case B2ND_EXEC_SUBTRACT: code = 2; break;
            case B2ND_EXEC_MULTIPLY: code = 3; break;
            case B2ND_EXEC_NEGATE: code = 4; break;
            case B2ND_EXEC_POS: code = 5; break;
            case B2ND_EXEC_DIVIDE:
                if (ME_SCAN_SPAN_API < 8) return ME_SUCCESS;
                code = 7;
                break;
            case B2ND_EXEC_FUNCTION:
                if (ME_SCAN_SPAN_API >= 7 && node->nargs == 1 && strcmp(node->function, "conj") == 0) {
                    code = 6;
                    break;
                }
                if (ME_SCAN_SPAN_API >= 9 && node->nargs == 1 && strcmp(node->function, "exp") == 0) {
                    code = 8;
                    break;
                }
                return ME_SUCCESS;
            default: return ME_SUCCESS;
        }
        if (count == COMPLEX_MAP_STEPS) return ME_SUCCESS;
        size_t step = count++;
        steps[step] = (complex_map_step){" +-*npc/e"[code], slots[node->args[0]],
                                         slots[node->args[node->nargs - 1]]};
        operations |= (uint64_t)code << (step * 4);
        slots[i] = (uint16_t)(B2ND_EXEC_MAX_INPUTS + step);
    }
    if (!count) return ME_SUCCESS;
    plan->complex_steps = malloc(count * sizeof(*steps));
    if (!plan->complex_steps) return exec_error(error, ME_ERR_OOM, "Cannot allocate complex map");
    memcpy(plan->complex_steps, steps, count * sizeof(*steps));
    plan->info.ncomplex_steps = count;
    plan->info.complex_map_ops = operations;
    return ME_SUCCESS;
}

bool b2nd_exec_complex_map(const b2nd_exec_schedule *schedule, const me_buffer *inputs,
                            size_t count, void *scratch, void *dst, uint64_t *diagnostics) {
#if ME_SCAN_SPAN_API >= 6
    const b2nd_exec_plan *plan = schedule->plan;
    const void *slots[B2ND_EXEC_MAX_INPUTS + COMPLEX_MAP_STEPS];
    for (size_t i = 0; i < plan->info.ninputs; i++) slots[i] = inputs[i].data;
    for (size_t i = 0; i < plan->info.ncomplex_steps; i++) {
        complex_map_step step = plan->complex_steps[i];
        unsigned flags = 0;
        unsigned contraction = step.op == '/' ? schedule->map_contraction >> 4 : schedule->map_contraction & 15;
        void *result = i + 1 == plan->info.ncomplex_steps ? dst :
            (unsigned char *)scratch + i * count * plan->info.map_itemsize;
        if (!me_complex_map_span(plan->info.map_dtype, step.op, slots[step.left], slots[step.right],
                                 count, contraction, result, &flags)) return false;
        slots[B2ND_EXEC_MAX_INPUTS + i] = result;
        *diagnostics |= (uint64_t)flags << (4 * i);
    }
    return true;
#else
    (void)schedule; (void)inputs; (void)count; (void)scratch; (void)dst; (void)diagnostics;
    return false;
#endif
}

void b2nd_exec_plan_free(b2nd_exec_plan *plan) {
    if (plan) {
        if (plan->owns_kernel) {
            me_kernel_free(plan->kernel);
        }
        b2nd_exec_plan_free(plan->mask_plan);
        for (size_t i = 0; i < plan->nboundaries; i++) {
            me_kernel_free(plan->boundaries[i].kernel[0]);
            me_kernel_free(plan->boundaries[i].kernel[1]);
        }
        free(plan->boundaries);
        me_kernel_free(plan->initial_kernel);
        me_kernel_free(plan->cast_kernel);
        free(plan->complex_steps);
        free(plan->nodes);
        free(plan);
    }
}

static me_status exec_setup_reduction(b2nd_exec_plan *plan, bool has_axes, size_t naxes,
                                      const int *axes, bool keepdims, bool has_initial,
                                      me_dtype initial_dtype, me_capture_category initial_category,
                                      const void *initial_scalar, size_t initial_size,
                                      me_error *error) {
    if (naxes > B2ND_EXEC_MAX_RANK) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid reduction axes count");
    }
    plan->info.has_axes = has_axes;
    plan->info.naxes = naxes;
    if (naxes && axes) {
        memcpy(plan->info.axes, axes, naxes * sizeof(int));
    }
    plan->info.keepdims = keepdims;
    plan->info.has_initial = has_initial;
    if (!has_initial) {
        return ME_SUCCESS;
    }
    size_t iw = numeric_width(initial_dtype);
    if (!iw || initial_size != iw || !initial_scalar ||
        (initial_category != ME_CAPTURE_TYPED && initial_category != ME_CAPTURE_WEAK) ||
        (initial_dtype == ME_BOOL && *(const uint8_t *)initial_scalar > 1)) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Malformed execution reduction initial scalar");
    }
    if (initial_dtype == plan->info.dtype) {
        if (!load_scalar_u64(plan->info.dtype, initial_scalar, &plan->initial_value)) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Invalid reduction initial scalar");
        }
        return ME_SUCCESS;
    }
    me_capture init_capture = {{"initial", initial_dtype, initial_size},
                               initial_scalar, initial_category};
    me_signature init_sig = ME_SIGNATURE_INITIALIZER;
    init_sig.captures = &init_capture;
    init_sig.ncaptures = 1;
    init_sig.output_dtype = plan->info.dtype;
    init_sig.cardinality = ME_ELEMENTWISE;
    init_sig.casting = ME_CAST_UNSAFE;
    me_prepare_options init_policy = ME_PREPARE_OPTIONS_INITIALIZER;
    init_policy.execution = ME_EXEC_INTERPRET;
    return me_prepare_menudet(
        "0.2", "# me:fp=strict\ndef convert(initial):\n    return initial\n",
        &init_sig, &init_policy, &plan->initial_kernel, error);
}

/* A boundary exposes a typed intermediate to the next MiniExpr kernel.
 * It remains local to the current tile, outside the user's input list. */
static me_status prepare_boundaries(b2nd_exec_plan *plan, b2nd_exec_descriptor *d,
                                     const b2nd_exec_options *options, const unsigned *uses, me_error *error) {
    for (size_t i = 0; i < d->nnodes; i++) {
        b2nd_exec_node *n = plan->nodes + i;
        bool cast = n->op == B2ND_EXEC_CAST && complex_dtype(n->dtype);
        if (!uses[i] || (!cast && n->op != B2ND_EXEC_FUNCTION)) continue;
        bool half = !cast && strcmp(n->function, "round16") == 0;
        bool pair = !cast && strcmp(n->function, "complex") == 0;
        bool inverse = !cast && strcmp(n->function, "reciprocal") == 0;
        if (!cast && !half && !pair && !inverse && strcmp(n->function, "cround") != 0) continue;
        if (n->nargs != (pair ? 2 : 1) || d->ninputs == B2ND_EXEC_MAX_INPUTS)
            return exec_error(error, ME_ERR_INVALID_ARG, "Invalid map boundary");
        map_boundary *steps = realloc(plan->boundaries, (plan->nboundaries + 1) * sizeof(*steps));
        if (!steps) return exec_error(error, ME_ERR_OOM, "Cannot allocate map boundaries");
        plan->boundaries = steps;
        map_boundary *step = &steps[plan->nboundaries++];
        *step = (map_boundary){0};
        b2nd_exec_node *root = plan->nodes + d->root;
        b2nd_exec_node saved = *root;
        if (plan->info.reduction) {
            *root = (b2nd_exec_node){.struct_size=sizeof(*root), .id=d->root, .op=B2ND_EXEC_POS,
                                     .nargs=1, .args={saved.args[0]}};
        }
        b2nd_exec_descriptor sub = *d;
        b2nd_exec_node op = *n;
        /* Compile a cast's source directly. Unary plus rejects Boolean maps. */
        sub.root = cast ? op.args[0] : (uint32_t)i;
        me_dtype dtype = ME_AUTO;
        for (size_t a = 0; a < op.nargs; a++) {
            *n = (b2nd_exec_node){.struct_size=sizeof(*n), .id=op.id, .op=pair ? B2ND_EXEC_CAST : B2ND_EXEC_POS,
                                  .nargs=1, .args={op.args[a]}, .dtype=pair ? ME_FLOAT64 : ME_AUTO,
                                  .itemsize=pair ? sizeof(double) : 0};
            b2nd_exec_plan *child = NULL;
            me_status rc = b2nd_exec_prepare(&sub, options, &child, error);
            if (rc) return rc;
            me_dtype type = child->info.dtype;
            if (!cast && !inverse && (pair ? type != ME_FLOAT64 : half ? type != ME_FLOAT32 : !complex_dtype(type))) {
                b2nd_exec_plan_free(child);
                return exec_error(error, ME_ERR_SIGNATURE, "Invalid map boundary dtype");
            }
            step->kernel[a] = child->kernel;
            dtype = cast ? op.dtype : pair ? ME_COMPLEX128 : type;
            if (cast) step->cast_from = type;
            child->kernel = NULL;
            b2nd_exec_plan_free(child);
        }
        *root = saved;
        step->dtype = dtype;
        step->inverse = inverse;
        *n = (b2nd_exec_node){.struct_size=sizeof(*n), .id=(uint32_t)i, .op=B2ND_EXEC_INPUT,
                              .slot=(uint32_t)d->ninputs++, .dtype=dtype, .itemsize=input_width(dtype)};
    }
    return ME_SUCCESS;
}

/* Evaluate real and imaginary parts at their own precision. The quotient
 * avoids squaring large or tiny values and preserves the sign of zero. */
#define INVERT_LANE(T, ABS) do {                                                 \
    T z[2];                                                                      \
    memcpy(z, p, width);                                                         \
    if (width == sizeof(T)) {                                                    \
        if (z[0] == 0) *flags |= ME_FP_DIVIDE;                                   \
        z[0] = (T)1 / z[0];                                                      \
    } else if (ABS(z[0]) >= ABS(z[1])) {                                         \
        if (z[0] == 0) *flags |= ME_FP_INVALID;                                   \
        T ratio = z[1] / z[0];                                                   \
        z[0] = (T)1 / (z[0] + z[1] * ratio);                                    \
        z[1] = -ratio * z[0];                                                    \
    } else {                                                                     \
        T ratio = z[0] / z[1];                                                   \
        z[1] = (T)-1 / (z[1] + z[0] * ratio);                                   \
        z[0] = -ratio * z[1];                                                    \
    }                                                                            \
    memcpy(p, z, width);                                                         \
} while (0)

static me_status reciprocal_lanes(uint8_t *base, me_dtype type, const me_block *block,
                                  unsigned *flags, me_error *error) {
    me_fp_scope scope;
    me_fp_status fp;
    me_status rc = me_fp_scope_begin(&scope, &fp, error);
    if (rc) return rc;
    size_t width = input_width(type);
    for (size_t i = 0; i < block->nitems; i++) {
        if (block->valid_mask && !block->valid_mask[i]) continue;
        uint8_t *p = base + width * i;
        if (type == ME_FLOAT32 || type == ME_COMPLEX64) {
            INVERT_LANE(float, fabsf);
        } else if (type == ME_FLOAT64 || type == ME_COMPLEX128) {
            INVERT_LANE(double, fabs);
        } else {
            uint64_t word = 0;
            load_scalar_u64(type, p, &word);
            char kind = b2nd_numeric_kinds[type];
            if (!word) {
                double infinity = INFINITY;
                *flags |= ME_FP_DIVIDE | b2nd_convert_panel((uint8_t *)&infinity, 1, 'f', sizeof(infinity),
                                                           false, kind, (int)width, false);
                memcpy(p, &infinity, width);
            } else if (word != 1 && !(kind == 'i' && word == UINT64_MAX)) {
                memset(p, 0, width);
            }
        }
    }
    rc = me_fp_scope_end(&scope, error);
    *flags |= fp.flags;
    return rc;
}
#undef INVERT_LANE

static void round_lanes(uint8_t *base, size_t width, size_t count, const uint8_t *mask, unsigned *flags) {
    for (size_t i = 0; i < count; ++i) {
        if (mask && !mask[i]) continue;
        uint8_t *p = base + i * width;
        if (width == sizeof(float)) {
            float x;
            memcpy(&x, p, sizeof(x));
            x = b2nd_widen_half(b2nd_narrow_half(x, flags));
            memcpy(p, &x, sizeof(x));
        } else if (width == 2 * sizeof(float)) {
            float z[2];
            memcpy(z, p, sizeof(z));
            z[0] = nearbyintf(z[0]);
            z[1] = nearbyintf(z[1]);
            memcpy(p, z, sizeof(z));
        } else {
            double z[2];
            memcpy(z, p, sizeof(z));
            z[0] = nearbyint(z[0]);
            z[1] = nearbyint(z[1]);
            memcpy(p, z, sizeof(z));
        }
    }
}

static me_status eval_boundaries(const b2nd_exec_plan *plan, const me_buffer *inputs, size_t ninputs,
                              me_mut_buffer out, const me_block *block, const me_run_options *options,
                              me_execution_backend *backend, me_error *error) {
    /* Bounded work area shared by all intermediates, independent of chunk size. */
    _Alignas(16) uint8_t scratch[8192];
    me_buffer spans[B2ND_EXEC_MAX_INPUTS];
    size_t lanes = sizeof(scratch) / ((plan->nboundaries * 2 + 1) * sizeof(double));
    size_t width = plan->panel_source ? input_width(plan->panel_source) : plan->info.map_itemsize;
    me_fp_status combined = {.supported=true};
    if (!width || block->nitems > out.capacity / width || ninputs != plan->info.ninputs)
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid map buffers");
    for (size_t start = 0; start < block->nitems;) {
        me_block batch = *block;
        batch.nitems -= start;
        if (batch.nitems > lanes) batch.nitems = lanes;
        if (batch.valid_mask) {
            batch.valid_mask += start;
            batch.valid_mask_capacity = batch.nitems;
        }
        for (size_t i = 0; i < ninputs; i++) {
            size_t w = plan->inputs[i].itemsize;
            if (!w || block->nitems > inputs[i].capacity / w)
                return exec_error(error, ME_ERR_INVALID_ARG, "Invalid map input");
            spans[i] = (me_buffer){(const uint8_t *)inputs[i].data + start * w, batch.nitems * w};
        }
        for (size_t k = 0; k <= plan->nboundaries; k++) {
            const map_boundary *step = k < plan->nboundaries ? &plan->boundaries[k] : NULL;
            bool pair = step && step->kernel[1];
            uint8_t *dst = step ? scratch + k * lanes * 2 * sizeof(double) : (uint8_t *)out.data + start * width;
            size_t w = step ? input_width(step->dtype) : width;
            for (size_t a = 0; a < (pair ? 2u : 1u); a++) {
                const me_kernel *kernel = step ? step->kernel[a] : plan->kernel;
                size_t part_width = pair ? sizeof(double) : w;
                uint8_t *part = pair ? scratch + plan->nboundaries * lanes * 2 * sizeof(double) : dst;
                if (step && step->cast_from) part_width = input_width(step->cast_from);
                if (step && (pair || step->cast_from) && batch.valid_mask)
                    memset(part, 0, batch.nitems * part_width);
                me_mut_buffer result = {part, part_width * batch.nitems};
                me_status rc = me_eval_block_backend(kernel, spans, ninputs + k, result, &batch, options, backend, error);
                if (rc) return rc;
                combined.flags |= options->fp_status->flags;
                combined.supported &= options->fp_status->supported;
                if (pair) {
                    /* Multiplying an infinite imaginary component by i would contaminate the real part. */
                    for (size_t j = 0; j < batch.nitems; j++) {
                        memcpy(dst + (2 * j + a) * sizeof(double), part + j * sizeof(double), sizeof(double));
                    }
                }
            }
            if (step) {
                if (step->cast_from) {
                    combined.flags |= b2nd_convert_panel(dst, batch.nitems, b2nd_numeric_kinds[step->cast_from],
                                                        (int)input_width(step->cast_from), false, 'c', (int)w, false);
                } else if (step->inverse) {
                    me_status rc = reciprocal_lanes(dst, step->dtype, &batch, &combined.flags, error);
                    if (rc) return rc;
                } else if (!pair) {
                    round_lanes(dst, w, batch.nitems, batch.valid_mask, &combined.flags);
                }
                spans[ninputs + k] = (me_buffer){dst, w * batch.nitems};
            }
        }
        start += batch.nitems;
    }
    *options->fp_status = combined;
    return ME_SUCCESS;
}

me_status b2nd_exec_map_block(const b2nd_exec_schedule *schedule, const me_kernel *kernel,
                               const me_buffer *inputs, size_t ninputs, me_mut_buffer out,
                               const me_block *block, const me_run_options *options,
                               me_execution_backend *backend, me_error *error) {
    const b2nd_exec_plan *plan = schedule->plan;
    if (kernel != plan->kernel) plan = plan->mask_plan;
    if (plan && plan->nboundaries)
        return eval_boundaries(plan, inputs, ninputs, out, block, options, backend, error);
    return me_eval_block_backend(kernel, inputs, ninputs, out, block, options, backend, error);
}

static void count_uses(const b2nd_exec_descriptor *d, uint32_t root, unsigned *uses) {
    memset(uses, 0, d->nnodes * sizeof(*uses));
    uses[root] = 1;
    for (size_t i = root + 1; i-- > 0;) {
        if (!uses[i]) continue;
        for (size_t a = 0; a < d->nodes[i].nargs; a++) {
            uses[d->nodes[i].args[a]]++;
        }
    }
}

me_status b2nd_exec_prepare(const b2nd_exec_descriptor *d, const b2nd_exec_options *options,
                           b2nd_exec_plan **out, me_error *error) {
    if (out) {
        *out = NULL;
    }
    if (error) {
        *error = (me_error){0};
    }
    b2nd_exec_options defaults = B2ND_EXEC_OPTIONS_INITIALIZER;
    if (!options) {
        options = &defaults;
    }
    if (!out || options->struct_size != sizeof(*options) ||
        options->execution < ME_EXEC_INTERPRET || options->execution > ME_EXEC_AUTO ||
        options->casting < ME_CAST_UNSAFE || options->casting > ME_CAST_SAFE ||
        options->math_backend < ME_MATH_DEFAULT || options->math_backend > ME_MATH_SCALAR ||
        options->jit_compiler < ME_COMPILER_DEFAULT || options->jit_compiler > ME_COMPILER_CC ||
        options->fp_mode < ME_FP_DEFAULT || options->fp_mode > ME_FP_FAST ||
        options->math_accuracy < ME_ACCURACY_DEFAULT || options->math_accuracy > ME_ACCURACY_U35) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution preparation options");
    }
    me_status status = b2nd_exec_validate_descriptor(d, false, error);
    if (status != ME_SUCCESS) {
        return status;
    }
    b2nd_exec_plan *plan = calloc(1, sizeof(*plan));
    if (!plan) {
        return exec_error(error, ME_ERR_OOM, "Cannot allocate execution plan");
    }
    plan->nodes = malloc(d->nnodes * sizeof(*d->nodes));
    if (!plan->nodes) {
        b2nd_exec_plan_free(plan);
        return exec_error(error, ME_ERR_OOM, "Cannot copy execution descriptor");
    }
    memcpy(plan->nodes, d->nodes, d->nnodes * sizeof(*d->nodes));
    plan->nnodes = d->nnodes;
    plan->root = d->root;
    plan->root_op = d->nodes[d->root].op;
    plan->requested_dtype = is_reduction_op(plan->root_op) ? d->nodes[d->root].dtype : ME_AUTO;
    plan->info.include_initial = d->nodes[d->root].include_initial;
    plan->ddof = d->nodes[d->root].ddof;
    plan->array_statistics = d->nodes[d->root].array_statistics;
    plan->info.ninputs = d->ninputs;
    plan->info.reducer = reduction_kind(plan->root_op);
    plan->info.reduction = is_reduction_op(plan->root_op);
    plan->info.has_where = d->nodes[d->root].has_where;
    if (plan->info.has_where) {
        const b2nd_exec_node *mask = &d->nodes[d->nodes[d->root].where];
        plan->mask_slot = mask->op == B2ND_EXEC_INPUT ? mask->slot : UINT32_MAX;
        plan->info.where_slot = plan->mask_slot;
    }
    /* Integer sums may partition; ordered floating sums/products stay serial. */
    plan->info.partitionable = plan->info.reducer != ME_REDUCTION_PROD &&
        !is_scan_op(plan->root_op) && !plan->info.has_where;
    uint32_t map = plan->info.reduction ? d->nodes[d->root].args[0] : d->root;
    plan->info.identity = d->nodes[map].op == B2ND_EXEC_INPUT;
    plan->direct_slot = plan->info.identity ? d->nodes[map].slot : 0;
    /* Complex storage has two components and uses the ordered span kernels. */
    for (size_t i = 0; i < d->nnodes; i++) {
        if (!complex_dtype(d->nodes[i].dtype)) continue;
        const b2nd_exec_node *root = &d->nodes[d->root];
        /* Mapped reductions first compile their expression so its result precision is known. */
        if ((!plan->info.identity || (root->has_where && plan->mask_slot == UINT32_MAX) ||
             discrete_statistics(plan, d->nodes[map].dtype) || panel_conversion(plan, d->nodes[map].dtype) ||
             (is_moments_op(root->op) && (root->dtype == ME_FLOAT32 || root->dtype == ME_FLOAT64))) &&
            !root->has_initial && options->execution != ME_EXEC_REQUIRE_JIT) break;
        const b2nd_exec_node *input = &d->nodes[map];
        bool widen = ((ME_SCAN_SPAN_API >= 4 && is_scan_op(root->op)) || ME_SCAN_SPAN_API >= 5) &&
                     input->dtype == ME_COMPLEX64 && root->dtype == ME_COMPLEX128;
        bool narrow = ME_SCAN_SPAN_API >= 5 &&
                      input->dtype == ME_COMPLEX128 && root->dtype == ME_COMPLEX64;
        if (!plan->info.identity || !complex_dtype(input->dtype) ||
            (!widen && !narrow && root->dtype != ME_AUTO && root->dtype != input->dtype) || root->has_initial ||
            (root->has_where && (plan->mask_slot == UINT32_MAX ||
             plan->mask_slot == input->slot || d->nodes[root->where].dtype != ME_BOOL)) ||
            d->nnodes != 1u + plan->info.reduction + root->has_where || options->execution == ME_EXEC_REQUIRE_JIT) {
            b2nd_exec_plan_free(plan);
            return exec_error(error, ME_ERR_UNSUPPORTED, "Unsupported complex reduction graph");
        }
        complex_result_info(plan, input->dtype, widen || narrow ? root->dtype : input->dtype);
        plan->inputs[input->slot].dtype = input->dtype;
        plan->inputs[input->slot].itemsize = input->itemsize;
        if (root->has_where) {
            plan->inputs[plan->mask_slot].dtype = ME_BOOL;
            plan->inputs[plan->mask_slot].itemsize = 1;
            plan->mask_only_inputs[plan->mask_slot] = true;
        }
        goto setup_reduction;
    }
    unsigned uses[B2ND_EXEC_MAX_NODES];
    count_uses(d, map, uses);
    if (plan->info.has_where) {
        unsigned mask_uses[B2ND_EXEC_MAX_NODES];
        count_uses(d, d->nodes[d->root].where, mask_uses);
        for (size_t i = 0; i < d->nnodes; i++) {
            if (d->nodes[i].op == B2ND_EXEC_INPUT) {
                plan->mask_only_inputs[d->nodes[i].slot] = mask_uses[i] && !uses[i];
            }
        }
        if (plan->mask_slot == UINT32_MAX) {
            /* Reuse map preparation without admitting a second reduction root. */
            b2nd_exec_node root = plan->nodes[d->root];
            plan->nodes[d->root] = (b2nd_exec_node){0};
            plan->nodes[d->root].struct_size = sizeof(b2nd_exec_node);
            plan->nodes[d->root].id = d->root;
            plan->nodes[d->root].op = B2ND_EXEC_POS;
            plan->nodes[d->root].nargs = 1;
            plan->nodes[d->root].args[0] = root.args[0];
            b2nd_exec_descriptor mask_desc = *d;
            mask_desc.nodes = plan->nodes;
            mask_desc.root = root.where;
            b2nd_exec_plan *mask_plan = NULL;
            status = b2nd_exec_prepare(&mask_desc, options, &mask_plan, error);
            plan->nodes[d->root] = root;
            if (status == ME_SUCCESS && mask_plan->info.dtype != ME_BOOL) {
                status = exec_error(error, ME_ERR_SIGNATURE, "Reduction mask must produce Boolean values");
            }
            if (status == ME_SUCCESS) {
                plan->mask_plan = mask_plan;
                mask_plan = NULL;
            }
            b2nd_exec_plan_free(mask_plan);
            if (status != ME_SUCCESS) {
                b2nd_exec_plan_free(plan);
                return status;
            }
        }
    }

    b2nd_exec_descriptor lowered = *d;
    lowered.nodes = plan->nodes;
    status = prepare_boundaries(plan, &lowered, options, uses, error);
    if (status != ME_SUCCESS) {
        b2nd_exec_plan_free(plan);
        return status;
    }
    d = &lowered;
    if (plan->nboundaries) count_uses(d, map, uses);
    /* Bounded node IDs yield bounded generated source. This is a wire-free
     * lowering to the existing Menudet grammar, not another arithmetic engine. */
    size_t capacity = 128 + d->nnodes * 96 + d->ninputs * 24;
    char *source = malloc(capacity);
    if (!source) {
        b2nd_exec_plan_free(plan);
        return exec_error(error, ME_ERR_OOM, "Cannot allocate map lowering");
    }
    me_input_spec inputs[B2ND_EXEC_MAX_INPUTS];
    me_capture captures[B2ND_EXEC_MAX_CAPTURES];
    char input_names[B2ND_EXEC_MAX_INPUTS][24];
    char capture_names[B2ND_EXEC_MAX_CAPTURES][24];
    size_t ncaptures = 0;
    size_t used = (size_t)snprintf(source, capacity, "def mapped(");
    for (size_t slot = 0; slot < d->ninputs; slot++) {
        snprintf(input_names[slot], sizeof(input_names[slot]), "i%zu", slot);
        used += (size_t)snprintf(source + used, capacity - used, "%si%zu", slot ? ", " : "", slot);
    }
    /* Captures are source parameters, but never runtime input slots. */
    for (size_t i = 0; i < d->nnodes; i++) {
        const b2nd_exec_node *n = &plan->nodes[i];
        if (n->op == B2ND_EXEC_INPUT) {
            inputs[n->slot] = (me_input_spec){input_names[n->slot], n->dtype, n->itemsize};
            plan->inputs[n->slot].dtype = n->dtype;
            plan->inputs[n->slot].itemsize = n->itemsize;
        } else if (n->op == B2ND_EXEC_CAPTURE) {
            snprintf(capture_names[ncaptures], sizeof(capture_names[ncaptures]), "c%zu", i);
            captures[ncaptures] = (me_capture){
                {capture_names[ncaptures], n->dtype, n->itemsize}, n->scalar, n->category};
            used += (size_t)snprintf(source + used, capacity - used,
                                     "%sc%zu", d->ninputs || ncaptures ? ", " : "", i);
            ncaptures++;
        }
    }
    used += (size_t)snprintf(source + used, capacity - used, "):\n");
    bool emitted = true;
    for (size_t i = 0; i < d->nnodes && emitted; i++) {
        if (uses[i] > 1 && d->nodes[i].nargs) {
            char prefix[32];
            snprintf(prefix, sizeof(prefix), "    v%zu = ", i);
            emitted = emit_text(source, capacity, &used, prefix) &&
                emit_map(source, capacity, &used, d->nodes, uses, (uint32_t)i, true, options->integer_powers) &&
                emit_text(source, capacity, &used, "\n");
        }
    }
    emitted = emitted && emit_text(source, capacity, &used, "    return ") &&
        emit_map(source, capacity, &used, d->nodes, uses, map, false, options->integer_powers) &&
        emit_text(source, capacity, &used, "\n");
    if (!emitted) {
        free(source);
        b2nd_exec_plan_free(plan);
        return exec_error(error, ME_ERR_INVALID_ARG, "Execution map lowering exceeded source bound");
    }
    me_signature signature = ME_SIGNATURE_INITIALIZER;
    signature.inputs = inputs;
    signature.ninputs = d->ninputs;
    signature.captures = captures;
    signature.ncaptures = ncaptures;
    signature.cardinality = ME_ELEMENTWISE;
    signature.casting = options->casting;
    signature.integer_powers = options->integer_powers;
    me_prepare_options policy = ME_PREPARE_OPTIONS_INITIALIZER;
    policy.execution = options->execution;
    policy.math_backend = options->math_backend;
    policy.fp_mode = options->fp_mode;
    policy.math_accuracy = options->math_accuracy;
    policy.jit_compiler = options->jit_compiler;
    policy.jit_options = options->jit_options;
    policy.inherit_environment = options->inherit_environment;
    policy.menudet_forbidden_features = ME_MENUDET_FEATURE_BLOCK_REDUCTIONS |
        ME_MENUDET_FEATURE_CONTROL_FLOW | ME_MENUDET_FEATURE_FIXED_STRINGS;
    status = me_prepare_menudet("0.2", source, &signature, &policy, &plan->kernel, error);
    if (status == ME_SUCCESS) {
        /* The prepared kernel is owned even if later result/accumulator
         * validation fails and the plan never reaches publication. */
        plan->owns_kernel = true;
        me_kernel_info info = ME_KERNEL_INFO_INITIALIZER;
        status = me_describe(plan->kernel, &info);
        if (status == ME_SUCCESS && input_width(info.output_dtype) &&
            info.cardinality == ME_ELEMENTWISE && !info.context_ndim && discrete_statistics(plan, info.output_dtype)) {
            plan->info.map_dtype = info.output_dtype;
            plan->info.map_itemsize = info.output_itemsize;
            plan->info.dtype = plan->array_statistics ? plan->requested_dtype : ME_FLOAT64;
            plan->info.itemsize = input_width(plan->info.dtype);
            plan->info.cardinality = ME_ELEMENTWISE;
            plan->info.partitionable = false;
            if (complex_dtype(info.output_dtype) && !plan->info.identity) plan->info.complex_map_ops = 9;
            free(source);
            goto setup_reduction;
        }
        if (status == ME_SUCCESS && input_width(info.output_dtype) &&
            info.cardinality == ME_ELEMENTWISE && !info.context_ndim && panel_conversion(plan, info.output_dtype)) {
            plan->panel_source = info.output_dtype;
            if (complex_dtype(info.output_dtype) && !plan->info.identity) plan->info.complex_map_ops = 9;
            info.output_dtype = plan->requested_dtype;
            info.output_itemsize = input_width(info.output_dtype);
        }
        if (status == ME_SUCCESS && complex_dtype(info.output_dtype) &&
            !info.context_ndim && info.cardinality == ME_ELEMENTWISE) {
            me_dtype acc = plan->requested_dtype == ME_AUTO ? info.output_dtype : plan->requested_dtype;
            bool real_moments = is_moments_op(plan->root_op) && (acc == ME_FLOAT32 || acc == ME_FLOAT64);
            if (ME_SCAN_SPAN_API < 6 || (!complex_dtype(acc) && !real_moments) ||
                options->execution == ME_EXEC_REQUIRE_JIT) {
                status = exec_error(error, ME_ERR_UNSUPPORTED, "Unsupported mapped complex accumulator");
            } else {
                if (!plan->panel_source && !plan->info.identity) {
                    if (!plan->nboundaries) status = prepare_complex_steps(plan, uses, info.output_dtype, error);
                    if (!plan->info.ncomplex_steps) plan->info.complex_map_ops = 9;
                }
                complex_result_info(plan, info.output_dtype, acc);
                plan->info.partitionable &= plan->info.ncomplex_steps || me_kernel_is_partitionable(plan->kernel);
            }
            free(source);
            goto setup_reduction;
        }
        if (status == ME_SUCCESS && (!numeric_width(info.output_dtype) ||
            info.cardinality != ME_ELEMENTWISE || info.context_ndim)) {
            status = exec_error(error, ME_ERR_UNSUPPORTED, "Unsupported execution map result");
        }
        if (status == ME_SUCCESS && is_scan_op(plan->root_op) && plan->requested_dtype == ME_AUTO) {
            plan->requested_dtype = exec_accumulator_dtype(info.output_dtype, plan->info.reducer, ME_AUTO);
        }
        if (status == ME_SUCCESS && plan->root_op == B2ND_EXEC_MEAN && plan->requested_dtype == ME_AUTO) {
            plan->requested_dtype = info.output_dtype == ME_FLOAT32 ? ME_FLOAT32 : ME_FLOAT64;
        }
        if (status == ME_SUCCESS && (plan->root_op == B2ND_EXEC_MEAN || is_moments_op(plan->root_op)) &&
            plan->requested_dtype != ME_AUTO && plan->requested_dtype != ME_FLOAT32 &&
            plan->requested_dtype != ME_FLOAT64 &&
            !(plan->root_op == B2ND_EXEC_MEAN && integer_dtype(plan->requested_dtype))) {
            status = exec_error(error, ME_ERR_SIGNATURE, "Statistical reduction requires a floating output dtype");
        }
        if (status == ME_SUCCESS && plan->info.reduction && !is_moments_op(plan->root_op) &&
            plan->requested_dtype != ME_AUTO) {
            me_dtype acc = saturating_mean(plan->root_op, info.output_dtype, plan->requested_dtype) ?
                plan->requested_dtype : exec_accumulator_dtype(info.output_dtype, plan->info.reducer, plan->requested_dtype);
            if (acc == ME_AUTO || !numeric_width(acc)) {
                status = exec_error(error, ME_ERR_SIGNATURE, "Incompatible reduction dtype");
            } else if (acc != info.output_dtype &&
                       !defer_integer_cast(plan->root_op, info.output_dtype, acc)) {
                me_kernel *cast_kernel = NULL;
                signature.output_dtype = acc;
                signature.casting = ME_CAST_UNSAFE;
                status = me_prepare_menudet("0.2", source, &signature, &policy, &cast_kernel, error);
                if (status == ME_SUCCESS) {
                    me_kernel_free(plan->kernel);
                    plan->kernel = cast_kernel;
                    plan->info.identity = false;
                    status = me_describe(plan->kernel, &info);
                }
            }
        }
        if (status == ME_SUCCESS) {
            result_info(&plan->info, plan->root_op, plan->requested_dtype, &info);
            if (!plan->info.itemsize) {
                status = exec_error(error, ME_ERR_SIGNATURE, "Incompatible reduction dtype");
            } else {
                plan->info.partitionable &= me_kernel_is_partitionable(plan->kernel) &&
                    (plan->info.reducer != ME_REDUCTION_SUM || integer_sum(plan));
            }
        }
    }
    free(source);
setup_reduction:
    if (status == ME_SUCCESS && plan->info.reduction) {
        const b2nd_exec_node *root_node = &d->nodes[d->root];
        if (root_node->binary16_scan && (plan->info.dtype != ME_FLOAT32 || plan->info.map_dtype != ME_FLOAT32)) {
            b2nd_exec_plan_free(plan);
            return exec_error(error, ME_ERR_SIGNATURE, "Binary16 prefixes require float32 lanes");
        }
        status = exec_setup_reduction(plan, root_node->has_axes, root_node->naxes, root_node->axes,
                                      root_node->keepdims, root_node->has_initial,
                                      root_node->initial_dtype, root_node->initial_category,
                                      root_node->initial_scalar, root_node->initial_size, error);
    }
    if (status != ME_SUCCESS) {
        b2nd_exec_plan_free(plan);
        return status;
    }
    plan->info.plan_metadata_bytes = sizeof(*plan) + plan->nnodes * sizeof(*plan->nodes) +
        plan->info.ncomplex_steps * sizeof(complex_map_step) + plan->nboundaries * sizeof(map_boundary) +
        (plan->mask_plan ? plan->mask_plan->info.plan_metadata_bytes : 0);
    *out = plan;
    return ME_SUCCESS;
}

static b2nd_exec_op exec_op_from_reducer(me_reduction_kind reducer) {
    switch (reducer) {
        case ME_REDUCTION_MIN: return B2ND_EXEC_MIN;
        case ME_REDUCTION_MAX: return B2ND_EXEC_MAX;
        case ME_REDUCTION_SUM: return B2ND_EXEC_SUM;
        case ME_REDUCTION_PROD: return B2ND_EXEC_PROD;
        case ME_REDUCTION_ANY: return B2ND_EXEC_ANY;
        case ME_REDUCTION_ALL: return B2ND_EXEC_ALL;
        default: return B2ND_EXEC_INPUT;
    }
}

b2nd_exec_op b2nd_exec_plan_root_op(const b2nd_exec_plan *plan) {
    return plan ? plan->root_op : B2ND_EXEC_INPUT;
}

me_status b2nd_exec_prepare_kernel_ex(me_kernel **kernel, bool take_ownership,
                                      b2nd_exec_op root_op,
                                      const b2nd_exec_reduce_opts *opts,
                                      me_dtype accumulator, bool has_where,
                                      double ddof, b2nd_exec_plan **out,
                                      me_error *error) {
    if (out) {
        *out = NULL;
    }
    if (error) {
        *error = (me_error){0};
    }
    if (!out || !kernel || !*kernel) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution kernel");
    }
    if (opts && opts->struct_size != sizeof(*opts)) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid reduction options descriptor");
    }
    bool is_red = root_op != B2ND_EXEC_INPUT;
    if (is_red && !is_reduction_op(root_op)) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid kernel reduction operation");
    }
    me_reduction_kind reducer = reduction_kind(root_op);
    if ((opts && opts->include_initial && !is_scan_op(root_op)) ||
        (is_scan_op(root_op) && (has_where || (opts && opts->keepdims)))) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid scan options");
    }
    if (!is_red && (has_where || accumulator != ME_AUTO || ddof != 0.0 ||
                    (opts && (opts->has_axes || opts->naxes || opts->keepdims || opts->has_initial)))) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Unexpected reduction options on non-reduction plan");
    }
    if (is_moments_op(root_op)) {
        if (!isfinite(ddof)) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Invalid ddof for statistical reduction");
        }
        if (accumulator != ME_AUTO && accumulator != ME_FLOAT32 && accumulator != ME_FLOAT64) {
            return exec_error(error, ME_ERR_SIGNATURE, "Statistical reductions require a floating output dtype");
        }
    } else if (ddof != 0.0) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Unexpected ddof on non-moment reduction");
    }
    if (is_argextrema_op(root_op)) {
        if (accumulator != ME_AUTO && accumulator != ME_INT64) {
            return exec_error(error, ME_ERR_SIGNATURE, "Arg-extrema reductions return int64");
        }
    }
    if (opts && opts->has_initial &&
        (reducer == ME_REDUCTION_ANY || reducer == ME_REDUCTION_ALL ||
         is_argextrema_op(root_op) || is_moments_op(root_op))) {
        return exec_error(error, ME_ERR_INVALID_ARG, "This reduction does not accept initial values");
    }
    me_kernel_info info = ME_KERNEL_INFO_INITIALIZER;
    size_t count = 0;
    if (me_describe(*kernel, &info) != ME_SUCCESS ||
        me_describe_input_count(*kernel, &count) != ME_SUCCESS ||
        count > B2ND_EXEC_MAX_INPUTS || !info.output_itemsize) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid kernel metadata");
    }
    if (is_red && (info.cardinality != ME_ELEMENTWISE || info.context_ndim ||
                   !numeric_width(info.output_dtype))) {
        return exec_error(error, ME_ERR_UNSUPPORTED, "Kernel cannot feed this reduction");
    }
    if (has_where && count == B2ND_EXEC_MAX_INPUTS) {
        return exec_error(error, ME_ERR_UNSUPPORTED, "No input slot available for mask");
    }
    if (root_op == B2ND_EXEC_MEAN) {
        if (opts && opts->has_initial) {
            return exec_error(error, ME_ERR_UNSUPPORTED, "Mean initial is not admitted");
        }
        if (accumulator == ME_AUTO) accumulator = info.output_dtype == ME_FLOAT32 ? ME_FLOAT32 : ME_FLOAT64;
        if (accumulator != ME_FLOAT32 && accumulator != ME_FLOAT64 && !integer_dtype(accumulator)) {
            return exec_error(error, ME_ERR_SIGNATURE, "Mean requires a floating output dtype");
        }
    }
    if (is_scan_op(root_op) && accumulator == ME_AUTO) {
        accumulator = exec_accumulator_dtype(info.output_dtype, reducer, ME_AUTO);
    }
    b2nd_exec_plan *plan = calloc(1, sizeof(*plan));
    if (!plan) {
        return exec_error(error, ME_ERR_OOM, "Cannot allocate execution plan");
    }
    plan->info.include_initial = opts && opts->include_initial;
    plan->root_op = root_op;
    plan->requested_dtype = is_red ? accumulator : ME_AUTO;
    plan->ddof = ddof;
    plan->info.ninputs = count;
    plan->info.reducer = reducer;
    plan->info.reduction = is_red;
    plan->info.partitionable = reducer != ME_REDUCTION_PROD && !is_scan_op(root_op) &&
        !has_where && me_kernel_is_partitionable(*kernel);
    result_info(&plan->info, root_op, accumulator, &info);
    if (!is_red) {
        plan->info.dtype = info.output_dtype;
        plan->info.itemsize = info.output_itemsize;
    } else if (!plan->info.itemsize) {
        free(plan);
        return exec_error(error, ME_ERR_SIGNATURE, "Incompatible reduction dtype");
    }
    for (size_t i = 0; i < count; i++) {
        me_input_spec input;
        if (me_describe_input(*kernel, i, &input) != ME_SUCCESS) {
            free(plan);
            return exec_error(error, ME_ERR_INVALID_ARG, "Cannot describe kernel input");
        }
        plan->inputs[i].dtype = input.dtype;
        plan->inputs[i].itemsize = input.itemsize;
    }
    /* Borrow first so cleanup leaves *kernel untouched if validation fails. */
    plan->kernel = *kernel;
    plan->owns_kernel = false;
    me_status status = ME_SUCCESS;
    if (has_where) {
        plan->mask_slot = (uint32_t)count;
        plan->mask_only_inputs[count] = true;
        plan->info.where_slot = count;
        plan->inputs[count].dtype = ME_BOOL;
        plan->inputs[count].itemsize = 1;
        plan->info.ninputs++;
        plan->info.has_where = true;
        plan->info.partitionable = false;
        plan->appended_mask = true;
    }
    if (status == ME_SUCCESS && is_moments_op(root_op) && accumulator != ME_AUTO) {
        plan->info.dtype = accumulator;
        plan->info.itemsize = numeric_width(accumulator);
    } else if (status == ME_SUCCESS && reducer != ME_REDUCTION_NONE && accumulator != ME_AUTO) {
        me_dtype acc = saturating_mean(root_op, plan->info.map_dtype, accumulator) ?
                accumulator : exec_accumulator_dtype(plan->info.map_dtype, reducer, accumulator);
        if (acc == ME_AUTO || !numeric_width(acc)) {
            status = exec_error(error, ME_ERR_SIGNATURE, "Incompatible reduction dtype");
        } else if (acc != plan->info.map_dtype &&
                   !defer_integer_cast(root_op, plan->info.map_dtype, acc)) {
            me_input_spec input = {"x", plan->info.map_dtype, plan->info.map_itemsize};
            me_signature sig = ME_SIGNATURE_INITIALIZER;
            sig.inputs = &input;
            sig.ninputs = 1;
            sig.output_dtype = acc;
            sig.casting = ME_CAST_UNSAFE;
            status = me_prepare_formula("x", &sig, NULL, &plan->cast_kernel, error);
            if (status == ME_SUCCESS) {
                plan->uncast_width = plan->info.map_itemsize;
                plan->info.map_dtype = acc;
                plan->info.map_itemsize = numeric_width(acc);
                plan->info.partitionable &= me_kernel_is_partitionable(plan->cast_kernel);
            }
        }
        if (status == ME_SUCCESS) {
            plan->info.dtype = root_op == B2ND_EXEC_MEAN && integer_dtype(acc) ? ME_FLOAT64 : acc;
            plan->info.itemsize = numeric_width(plan->info.dtype);
        }
    }
    plan->info.partitionable &= reducer != ME_REDUCTION_SUM || integer_sum(plan);
    if (status == ME_SUCCESS && is_red && opts) {
        status = exec_setup_reduction(plan, opts->has_axes, opts->naxes, opts->axes,
                                      opts->keepdims, opts->has_initial, opts->initial_dtype,
                                      opts->initial_category, opts->initial_scalar,
                                      opts->initial_size, error);
    }
    if (status != ME_SUCCESS) {
        b2nd_exec_plan_free(plan);
        return status;
    }
    if (take_ownership) {
        plan->owns_kernel = true;
        *kernel = NULL;
    }
    plan->info.plan_metadata_bytes = sizeof(*plan);
    *out = plan;
    return ME_SUCCESS;
}

me_status b2nd_exec_prepare_kernel(me_kernel **kernel, me_reduction_kind reducer,
                                  b2nd_exec_plan **out, me_error *error) {
    if (reducer < ME_REDUCTION_NONE || reducer > ME_REDUCTION_ALL) {
        if (out) *out = NULL;
        return exec_error(error, ME_ERR_UNSUPPORTED, "Direct kernel cannot feed this reducer");
    }
    return b2nd_exec_prepare_kernel_ex(kernel, true, exec_op_from_reducer(reducer),
                                       NULL, ME_AUTO, false, 0.0, out, error);
}

me_status b2nd_exec_prepare_borrowed_kernel(const me_kernel *kernel, me_reduction_kind reducer,
                                           const b2nd_exec_reduce_opts *opts,
                                           b2nd_exec_plan **out, me_error *error) {
    if (reducer < ME_REDUCTION_NONE || reducer > ME_REDUCTION_ALL) {
        if (out) *out = NULL;
        return exec_error(error, ME_ERR_UNSUPPORTED, "Borrowed kernel cannot feed this reducer");
    }
    me_kernel *borrowed = (me_kernel *)kernel;
    return b2nd_exec_prepare_kernel_ex(&borrowed, false, exec_op_from_reducer(reducer),
                                       opts, ME_AUTO, false, 0.0, out, error);
}

me_status b2nd_exec_describe(const b2nd_exec_plan *plan, b2nd_exec_plan_info *out) {
    if (!plan || !out) {
        return ME_ERR_INVALID_ARG;
    }
    *out = plan->info;
    out->has_jit = me_kernel_has_jit(plan->kernel);
    out->fp_mode = me_kernel_fp_mode(plan->kernel);
    out->math_backend = me_kernel_math_backend(plan->kernel);
    out->sleef_accuracy = me_kernel_sleef_accuracy(plan->kernel);
    return ME_SUCCESS;
}

me_status b2nd_exec_prepare_borrowed_kernel_ex(const me_kernel *kernel,
    me_reduction_kind reducer, const b2nd_exec_reduce_opts *opts,
    me_dtype accumulator, bool has_where, b2nd_exec_plan **out, me_error *error) {
    if (reducer < ME_REDUCTION_NONE || reducer > ME_REDUCTION_ALL) {
        if (out) *out = NULL;
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid borrowed reduction options");
    }
    me_kernel *borrowed = (me_kernel *)kernel;
    return b2nd_exec_prepare_kernel_ex(&borrowed, false, exec_op_from_reducer(reducer),
                                       opts, accumulator, has_where, 0.0, out, error);
}

me_status b2nd_exec_specialize_ex(const b2nd_exec_plan *plan,
                                 const b2nd_exec_input_meta *inputs, size_t ninputs,
                                 size_t tile_items, size_t max_mapped_bytes,
                                 bool pairwise_sum,
                                 b2nd_exec_schedule **out, me_error *error) {
    if (out) {
        *out = NULL;
    }
    if (!out || !plan || (!inputs && ninputs) || ninputs != plan->info.ninputs || !tile_items) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution specialization");
    }
    if (plan->info.cardinality != ME_ELEMENTWISE || plan->info.context_ndim ||
        !input_width(plan->info.map_dtype)) {
        return exec_error(error, ME_ERR_UNSUPPORTED, "Resident execution requires a context-free elementwise domain");
    }
    if (plan->root_op == B2ND_EXEC_MEAN) {
        pairwise_sum = !integer_sum(plan) && !discrete_statistics(plan, plan->info.map_dtype) &&
                       (plan->info.map_dtype == ME_FLOAT32 || plan->info.map_dtype == ME_FLOAT64);
    }
    if (pairwise_sum &&
        ((plan->root_op != B2ND_EXEC_SUM && plan->root_op != B2ND_EXEC_MEAN) ||
         (plan->info.map_dtype != ME_FLOAT32 && plan->info.map_dtype != ME_FLOAT64) ||
         plan->info.dtype != plan->info.map_dtype)) {
        return exec_error(error, ME_ERR_UNSUPPORTED,
                          "Pairwise sum requires matching floating map and accumulator dtypes");
    }
    size_t out_ndim = 0;
    for (size_t i = 0; i < ninputs; i++) {
        if (!input_width(inputs[i].dtype)) {
            return exec_error(error, ME_ERR_UNSUPPORTED, "Resident execution requires real numeric inputs");
        }
        if (inputs[i].dtype != plan->inputs[i].dtype ||
            inputs[i].itemsize != plan->inputs[i].itemsize) {
            return exec_error(error, ME_ERR_UNSUPPORTED, "Execution input dtype mismatch");
        }
        if (inputs[i].ndim > B2ND_EXEC_MAX_RANK) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution rank");
        }
        size_t in_items = 1;
        for (size_t axis = 0; axis < inputs[i].ndim; axis++) {
            int64_t extent = inputs[i].shape[axis];
            if (extent < 0 || (extent && in_items > SIZE_MAX / (uint64_t)extent)) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Execution shape size overflow");
            }
            in_items *= (size_t)extent;
        }
        if (in_items > SIZE_MAX / inputs[i].itemsize) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Execution input byte size overflow");
        }
        if (!plan->mask_only_inputs[i] && inputs[i].ndim > out_ndim) {
            out_ndim = inputs[i].ndim;
        }
    }
    int64_t out_shape[B2ND_EXEC_MAX_RANK] = {0};
    size_t items = 1;
    for (size_t axis = 0; axis < out_ndim; axis++) {
        int64_t extent = 1;
        for (size_t i = 0; i < ninputs; i++) {
            if (plan->mask_only_inputs[i]) continue;
            if (inputs[i].ndim + axis >= out_ndim) {
                int64_t in_extent = inputs[i].shape[inputs[i].ndim + axis - out_ndim];
                if (in_extent != 1) {
                    if (extent == 1) {
                        extent = in_extent;
                    } else if (extent != in_extent) {
                        return exec_error(error, ME_ERR_INVALID_ARG, "Incompatible execution broadcast shapes");
                    }
                }
            }
        }
        out_shape[axis] = extent;
        if (extent && items > SIZE_MAX / (uint64_t)extent) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Execution shape size overflow");
        }
        items *= (size_t)extent;
    }
    for (size_t i = 0; i < ninputs; i++) {
        if (!plan->mask_only_inputs[i]) continue;
        const b2nd_exec_input_meta *mask = &inputs[i];
        if (mask->ndim > out_ndim) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Reduction mask cannot expand the value domain");
        }
        for (size_t a = 0; a < mask->ndim; a++) {
            if (mask->shape[a] != 1 && mask->shape[a] != out_shape[out_ndim - mask->ndim + a]) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Incompatible reduction mask shape");
            }
        }
    }
    if (is_scan_op(plan->root_op) && plan->info.has_axes && plan->info.naxes != 1) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Scans require one axis");
    }
    bool reduced_axis[B2ND_EXEC_MAX_RANK] = {0};
    bool suffix = true;
    size_t output_ndim = out_ndim;
    int64_t output_shape[B2ND_EXEC_MAX_RANK] = {0};
    size_t groups = 1;
    size_t red_count = items;
    size_t output_items = items;
    if (plan->info.reduction) {
        if (!plan->info.has_axes) {
            for (size_t a = 0; a < out_ndim; a++) {
                reduced_axis[a] = true;
            }
        } else {
            if (plan->info.naxes > out_ndim) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Reduction axis out of range");
            }
            for (size_t k = 0; k < plan->info.naxes; k++) {
                int axis = plan->info.axes[k] < 0 ?
                    plan->info.axes[k] + (int)out_ndim : plan->info.axes[k];
                if (axis < 0 || (size_t)axis >= out_ndim || reduced_axis[axis]) {
                    return exec_error(error, ME_ERR_INVALID_ARG, "Invalid or duplicate reduction axis");
                }
                reduced_axis[axis] = true;
            }
        }
        bool seen_reduced = false;
        output_ndim = 0;
        red_count = 1;
        for (size_t a = 0; a < out_ndim; a++) {
            if (reduced_axis[a]) {
                seen_reduced = true;
                if (out_shape[a] && red_count > SIZE_MAX / (uint64_t)out_shape[a]) {
                    return exec_error(error, ME_ERR_INVALID_ARG, "Execution reduction size overflow");
                }
                red_count *= (size_t)out_shape[a];
            } else if (seen_reduced) {
                suffix = false;
            }
            if (!reduced_axis[a] || plan->info.keepdims) {
                int64_t extent = reduced_axis[a] ? 1 : out_shape[a];
                output_shape[output_ndim++] = extent;
                if (extent && groups > SIZE_MAX / (uint64_t)extent) {
                    return exec_error(error, ME_ERR_INVALID_ARG, "Execution output size overflow");
                }
                groups *= (size_t)extent;
            }
        }
        output_items = groups;
        if (is_scan_op(plan->root_op) && !plan->info.has_axes) {
            if (items > (size_t)INT64_MAX - (plan->info.include_initial ? 1 : 0)) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Scan output size overflow");
            }
            output_ndim = 1;
            output_items = items + (plan->info.include_initial ? 1 : 0);
            output_shape[0] = (int64_t)output_items;
        } else if (is_scan_op(plan->root_op)) {
            output_ndim = out_ndim;
            output_items = 1;
            for (size_t a = 0; a < out_ndim; a++) {
                int64_t extent = out_shape[a];
                if (reduced_axis[a] && plan->info.include_initial) {
                    if (extent == INT64_MAX) {
                        return exec_error(error, ME_ERR_INVALID_ARG, "Scan output size overflow");
                    }
                    extent++;
                }
                if (extent && output_items > SIZE_MAX / (uint64_t)extent) {
                    return exec_error(error, ME_ERR_INVALID_ARG, "Scan output size overflow");
                }
                output_shape[a] = extent;
                output_items *= (size_t)extent;
            }
        }
        if ((plan->info.reducer == ME_REDUCTION_MIN || plan->info.reducer == ME_REDUCTION_MAX ||
             is_argextrema_op(plan->root_op)) &&
            !plan->info.has_initial && !red_count && groups) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Extremum of an empty execution domain");
        }
        if ((is_moments_op(plan->root_op) || plan->root_op == B2ND_EXEC_MEAN) && groups &&
            ((!red_count && !plan->info.has_where && !plan->array_statistics) ||
#ifndef ME_MOMENTS_SIGNED_DENOMINATOR_API
             (double)red_count <= plan->ddof ||
#endif
             (uint64_t)red_count > UINT64_C(9007199254740992))) {
            return exec_error(error, ME_ERR_INVALID_ARG,
                              "Invalid moments count or degrees of freedom");
        }
    } else if (out_ndim) {
        memcpy(output_shape, out_shape, out_ndim * sizeof(int64_t));
    }
    if (output_items > SIZE_MAX / plan->info.itemsize) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Execution output byte size overflow");
    }
    size_t group_lanes = plan->info.reduction ? red_count : items;
    size_t lanes = !items ? 0 : (group_lanes < tile_items ? group_lanes : tile_items);
    if ((!plan->info.identity || plan->mask_plan) && lanes > INT_MAX) {
        return exec_error(error, ME_ERR_UNSUPPORTED, "Execution tile exceeds the core lane limit");
    }
    size_t tile_width = plan->info.map_itemsize;
    if (plan->panel_source && input_width(plan->panel_source) > tile_width)
        tile_width = input_width(plan->panel_source);
    if (lanes > SIZE_MAX / tile_width) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Execution map tile size overflow");
    }
    size_t mapped = (plan->info.identity && !plan->panel_source) || !plan->info.reduction ?
        0 : lanes * tile_width;
    if (plan->info.ncomplex_steps) {
        mapped = lanes * plan->info.map_itemsize;
        if (mapped > SIZE_MAX / plan->info.ncomplex_steps)
            return exec_error(error, ME_ERR_INVALID_ARG, "Complex map workspace size overflow");
        mapped *= plan->info.ncomplex_steps;
    }
    if (plan->cast_kernel && lanes) {
        /* Align the original map after the accumulator-typed conversion tile. */
        if (mapped > SIZE_MAX - 7 || lanes > (SIZE_MAX - mapped - 7) / plan->uncast_width) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Execution conversion tile size overflow");
        }
        mapped = ((mapped + 7) & ~(size_t)7) + lanes * plan->uncast_width;
        if (mapped > SIZE_MAX - 7) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Execution mapped alignment overflow");
        }
        /* Every worker's cast result must retain its natural alignment. */
        mapped = (mapped + 7) & ~(size_t)7;
    }
    size_t mask_offset = 0;
    if (plan->mask_plan && lanes && !b2nd_exec_gather_reserve(&mapped, &mask_offset, lanes, 8)) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Execution mask tile size overflow");
    }
    if (mapped > max_mapped_bytes) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Execution mapped tile budget exceeded");
    }
    bool matches[B2ND_EXEC_MAX_INPUTS] = {0};
    size_t broadcast_gather = 0;
    for (size_t i = 0; i < ninputs; i++) {
        matches[i] = inputs[i].ndim == out_ndim &&
            (!out_ndim || memcmp(inputs[i].shape, out_shape, out_ndim * sizeof(int64_t)) == 0);
        if (lanes && (((!matches[i] || !suffix) && (!plan->info.identity || plan->mask_plan || i == plan->direct_slot)) ||
                      (plan->info.has_where && i == plan->mask_slot))) {
            if (lanes > SIZE_MAX / inputs[i].itemsize) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Execution broadcast gather size overflow");
            }
            size_t tile_bytes = lanes * inputs[i].itemsize;
            if (broadcast_gather > SIZE_MAX - tile_bytes) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Execution broadcast gather size overflow");
            }
            broadcast_gather += tile_bytes;
        }
    }
    b2nd_exec_schedule *schedule = calloc(1, sizeof(*schedule));
    if (!schedule) {
        return exec_error(error, ME_ERR_OOM, "Cannot allocate execution schedule");
    }
    size_t reducer_bytes = 0;
    if (is_argextrema_op(plan->root_op)) {
        reducer_bytes = sizeof(me_argextrema_state);
    } else if (is_moments_op(plan->root_op)) {
        reducer_bytes = sizeof(double) * (complex_dtype(plan->info.map_dtype) ? 8 : 4);
    } else if (complex_dtype(plan->info.dtype)) {
        reducer_bytes = !is_scan_op(plan->root_op) && plan->info.reducer == ME_REDUCTION_SUM ?
            2 * sizeof(me_pairwise_sum_state) + sizeof(size_t) : plan->info.itemsize;
    } else if (pairwise_sum) {
        reducer_bytes = sizeof(me_pairwise_sum_state);
    } else if (plan->info.reduction) {
        reducer_bytes = sizeof(uint64_t);
    }
    schedule->plan = plan;
    schedule->mask_offset = mask_offset;
    schedule->info = (b2nd_exec_schedule_info){
        items, lanes, mapped, reducer_bytes,
        output_items, sizeof(*schedule),
        out_ndim, {0}, broadcast_gather,
        output_ndim, {0}, groups, red_count, pairwise_sum};
    if (out_ndim) {
        memcpy(schedule->info.shape, out_shape, out_ndim * sizeof(int64_t));
    }
    if (output_ndim) {
        memcpy(schedule->info.output_shape, output_shape, output_ndim * sizeof(int64_t));
    }
    memcpy(schedule->inputs, inputs, ninputs * sizeof(*inputs));
    memcpy(schedule->matches_shape, matches, ninputs * sizeof(bool));
    memcpy(schedule->reduced_axis, reduced_axis, sizeof(reduced_axis));
    schedule->suffix_reduction = suffix;
    schedule->max_mapped_bytes = max_mapped_bytes;
    *out = schedule;
    return ME_SUCCESS;
}

me_status b2nd_exec_specialize(const b2nd_exec_plan *plan,
                              const b2nd_exec_input_meta *inputs, size_t ninputs,
                              size_t tile_items, size_t max_mapped_bytes,
                              b2nd_exec_schedule **out, me_error *error) {
    return b2nd_exec_specialize_ex(plan, inputs, ninputs, tile_items, max_mapped_bytes,
                                   false, out, error);
}

me_status b2nd_exec_specialize_partitions(const b2nd_exec_plan *plan,
                                          const b2nd_exec_input_meta *inputs,
                                          size_t ninputs,
                                          const b2nd_exec_partition_spec *spec,
                                          size_t max_group_bytes,
                                          b2nd_exec_schedule **out, me_error *error) {
    if (out) *out = NULL;
    if (error) *error = (me_error){0};
    if (!out || !plan || !spec || spec->struct_size != sizeof(*spec) ||
        ninputs != plan->info.ninputs || (ninputs && !inputs) ||
        spec->ndim > B2ND_EXEC_MAX_RANK) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid logical partition specialization");
    }
    if (plan->info.reduction) {
        return exec_error(error, ME_ERR_UNSUPPORTED,
                          "Block partition schedules do not admit whole-array reducers");
    }
    if (spec->independent_rows && spec->ndim < 2) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Row partitions require a batch axis");
    }
    if (plan->info.context_ndim && plan->info.context_ndim != (int)spec->ndim - spec->independent_rows) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Context rank disagrees with logical domain");
    }
    size_t domain_items = 1, part_items = 1, max_group_items = 1;
    int64_t grid[B2ND_EXEC_MAX_RANK] = {0};
    int64_t full_out[B2ND_EXEC_MAX_RANK] = {0};
    int64_t sel_start[B2ND_EXEC_MAX_RANK] = {0};
    int64_t sel_stop[B2ND_EXEC_MAX_RANK] = {0};
    int64_t sel_step[B2ND_EXEC_MAX_RANK] = {0};
    int64_t out_shape[B2ND_EXEC_MAX_RANK] = {0};
    bool scalar_blocks = plan->info.cardinality == ME_BLOCK_SCALAR;
    for (size_t a = 0; a < spec->ndim; a++) {
        int64_t dom = spec->domain[a];
        int64_t part = spec->partitions[a];
        if (spec->independent_rows && (part != (a ? dom : 1) || spec->chunk_shape[a])) {
            return exec_error(error, ME_ERR_INVALID_ARG, "A row partition must contain one complete row");
        }
        if (dom < 0 || part <= 0 || spec->chunk_shape[a] < 0 ||
            (scalar_blocks && spec->chunk_shape[a]) || (uint64_t)spec->chunk_shape[a] > SIZE_MAX) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Invalid partition domain or extent");
        }
        if (part > INT_MAX || (part_items && (uint64_t)part > (uint64_t)INT_MAX / part_items)) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Logical partition exceeds lane limit");
        }
        part_items *= (size_t)part;
        if (dom && domain_items > SIZE_MAX / (uint64_t)dom) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Partition domain size overflow");
        }
        domain_items *= (size_t)dom;
        int64_t edge = dom < part ? dom : part;
        max_group_items *= (size_t)edge;
        grid[a] = dom ? (dom - 1) / part + 1 : 0;
        full_out[a] = scalar_blocks ? grid[a] : dom;
        if (spec->has_selection) {
            if (spec->sel_start[a] < 0 || spec->sel_start[a] > spec->sel_stop[a] ||
                spec->sel_stop[a] > full_out[a]) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Partition selection out of range");
            }
            sel_start[a] = spec->sel_start[a];
            sel_stop[a] = spec->sel_stop[a];
        } else {
            sel_start[a] = 0;
            sel_stop[a] = full_out[a];
        }
        int64_t length = sel_stop[a] - sel_start[a];
        int64_t step = spec->has_selection && spec->sel_step[a] ? spec->sel_step[a] : 1;
        if (step == INT64_MIN) step = -INT64_MAX;
        sel_step[a] = step;
        out_shape[a] = length ? 1 + (length - 1) / (step < 0 ? -step : step) : 0;
    }
    for (size_t i = 0; i < ninputs; i++) {
        if (inputs[i].dtype != plan->inputs[i].dtype ||
            inputs[i].itemsize != plan->inputs[i].itemsize ||
            inputs[i].ndim > spec->ndim) {
            return exec_error(error, ME_ERR_UNSUPPORTED, "Partition input dtype or rank mismatch");
        }
        size_t shift = spec->ndim - inputs[i].ndim;
        size_t in_items = 1;
        for (size_t a = 0; a < inputs[i].ndim; a++) {
            int64_t ext = inputs[i].shape[a];
            if (ext < 0 || (ext != 1 && ext != spec->domain[shift + a]) ||
                (ext && in_items > SIZE_MAX / (uint64_t)ext)) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Incompatible partition broadcast shape");
            }
            in_items *= (size_t)ext;
        }
        if (in_items > SIZE_MAX / inputs[i].itemsize) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Partition input byte size overflow");
        }
    }
    size_t output_items = 1;
    for (size_t a = 0; a < spec->ndim; a++) {
        if (out_shape[a] && output_items > SIZE_MAX / (uint64_t)out_shape[a]) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Partition output size overflow");
        }
        output_items *= (size_t)out_shape[a];
    }
    if (output_items > SIZE_MAX / plan->info.itemsize) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Partition output byte size overflow");
    }
    size_t group_out_items = !output_items ? 0 : (scalar_blocks ? 1 : max_group_items);
    if (group_out_items > SIZE_MAX / plan->info.itemsize) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Partition group buffer overflow");
    }
    size_t group_out_bytes = group_out_items * plan->info.itemsize;
    if (group_out_bytes > max_group_bytes) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Partition group buffer budget exceeded");
    }
    b2nd_exec_schedule *schedule = calloc(1, sizeof(*schedule));
    if (!schedule) {
        return exec_error(error, ME_ERR_OOM, "Cannot allocate partition schedule");
    }
    schedule->plan = plan;
    schedule->info = (b2nd_exec_schedule_info){
        domain_items, max_group_items ? max_group_items : 1, group_out_bytes, 0,
        output_items, sizeof(*schedule), spec->ndim, {0}, 0, spec->ndim, {0}, 0, 0, false};
    if (spec->ndim) {
        memcpy(schedule->info.shape, spec->domain, spec->ndim * sizeof(int64_t));
        memcpy(schedule->info.output_shape, out_shape, spec->ndim * sizeof(int64_t));
    }
    if (ninputs) {
        memcpy(schedule->inputs, inputs, ninputs * sizeof(*inputs));
    }
    schedule->partition.is_partition_schedule = true;
    schedule->partition.ndim = spec->ndim;
    schedule->partition.independent_rows = spec->independent_rows;
    if (spec->ndim) {
        memcpy(schedule->partition.domain, spec->domain, spec->ndim * sizeof(int64_t));
        memcpy(schedule->partition.partitions, spec->partitions, spec->ndim * sizeof(int64_t));
        memcpy(schedule->partition.grid, grid, spec->ndim * sizeof(int64_t));
        memcpy(schedule->partition.sel_start, sel_start, spec->ndim * sizeof(int64_t));
        memcpy(schedule->partition.sel_stop, sel_stop, spec->ndim * sizeof(int64_t));
        memcpy(schedule->partition.sel_step, sel_step, spec->ndim * sizeof(int64_t));
        memcpy(schedule->partition.chunk_shape, spec->chunk_shape, spec->ndim * sizeof(int64_t));
    }
    *out = schedule;
    return ME_SUCCESS;
}

me_status b2nd_exec_describe_schedule(const b2nd_exec_schedule *schedule, b2nd_exec_schedule_info *out) {
    if (!schedule || !out) {
        return ME_ERR_INVALID_ARG;
    }
    *out = schedule->info;
    return ME_SUCCESS;
}

void b2nd_exec_schedule_free(b2nd_exec_schedule *schedule) {
    free(schedule);
}

/* A complex lane is a pair of components, including in an 8-byte aligned WASM heap. */
static size_t lane_alignment(me_dtype type, size_t width) {
    return complex_dtype(type) ? width / 2 : width;
}

static bool valid_extent(const void *data, size_t capacity, size_t bytes, size_t alignment) {
    return capacity >= bytes && (!bytes ||
        (data && (uintptr_t)data % alignment == 0 && (uintptr_t)data <= UINTPTR_MAX - bytes));
}

static bool view_valid(const b2nd_exec_view *v, const b2nd_exec_input_meta *m) {
    if (!v || v->struct_size != sizeof(*v) || v->byte_order > 2 || v->offset > v->capacity) {
        return false;
    }
    if (v->capacity && (!v->base || (uintptr_t)v->base > UINTPTR_MAX - v->capacity)) {
        return false;
    }
    size_t n = 1;
    for (size_t i = 0; i < m->ndim; i++) {
        n *= (size_t)m->shape[i];
    }
    if (!n) {
        return true;
    }
    size_t low = v->offset, high = v->offset;
    for (size_t i = 0; i < m->ndim; i++) {
        if (!view_add(v->strides[i] < 0 ? low : high, v->strides[i],
                      (uint64_t)m->shape[i] - 1,
                      v->strides[i] < 0 ? &low : &high)) {
            return false;
        }
    }
    return v->base && high <= v->capacity && m->itemsize <= v->capacity - high;
}

static bool view_native(const b2nd_exec_view *v) {
    uint16_t x = 1;
    return !v->byte_order || v->byte_order == (*(const uint8_t *)&x ? 1u : 2u);
}

static bool view_contiguous(const b2nd_exec_view *v, const b2nd_exec_input_meta *m) {
    size_t stride = m->itemsize;
    for (size_t i = m->ndim; i-- > 0;) {
        if (m->shape[i] > 1 && (v->strides[i] < 0 || (uint64_t)v->strides[i] != stride)) {
            return false;
        }
        if (m->shape[i] && stride > INT64_MAX / (uint64_t)m->shape[i]) {
            return false;
        }
        stride *= (size_t)m->shape[i];
    }
    return true;
}

static void view_load(const b2nd_exec_view *v, size_t offset, void *dst, size_t width) {
    const uint8_t *p = (const uint8_t *)v->base + offset;
    if (view_native(v)) {
        memcpy(dst, p, width);
    } else {
        for (size_t i = 0; i < width; i++) {
            ((uint8_t *)dst)[i] = p[width - i - 1];
        }
    }
}

static bool output_valid(const b2nd_exec_output_view *out, const b2nd_exec_schedule *schedule) {
    size_t width = schedule->plan->info.itemsize;
    size_t alignment = lane_alignment(schedule->plan->info.dtype, width);
    size_t ndim = schedule->info.output_ndim;
    const int64_t *shape = schedule->info.output_shape;
    if (!out || out->struct_size != sizeof(*out) || out->offset > out->capacity) {
        return false;
    }
    if (out->capacity && (!out->base || (uintptr_t)out->base > UINTPTR_MAX - out->capacity)) {
        return false;
    }
    if (!schedule->info.output_items) {
        return true;
    }
    size_t low = out->offset, high = out->offset;
    for (size_t i = 0; i < ndim; i++) {
        if (!view_add(out->strides[i] < 0 ? low : high, out->strides[i],
                      (uint64_t)shape[i] - 1, out->strides[i] < 0 ? &low : &high)) {
            return false;
        }
    }
    if (!out->base || high > out->capacity || width > out->capacity - high ||
        ((uintptr_t)out->base + out->offset) % alignment != 0) {
        return false;
    }
    uint64_t strides[B2ND_EXEC_MAX_RANK], extents[B2ND_EXEC_MAX_RANK];
    size_t axes = 0;
    for (size_t i = 0; i < ndim; i++) {
        if (shape[i] > 1) {
            int64_t stride = out->strides[i];
            uint64_t magnitude = stride < 0 ? (uint64_t)(-(stride + 1)) + 1 : (uint64_t)stride;
            if (!magnitude || magnitude % alignment) {
                return false;
            }
            size_t j = axes++;
            while (j && strides[j - 1] > magnitude) {
                strides[j] = strides[j - 1];
                extents[j] = extents[j - 1];
                j--;
            }
            strides[j] = magnitude;
            extents[j] = (uint64_t)shape[i];
        }
    }
    size_t span = width;
    for (size_t i = 0; i < axes; i++) {
        if (strides[i] < span || strides[i] > SIZE_MAX ||
            extents[i] - 1 > (SIZE_MAX - span) / strides[i]) {
            return false;
        }
        span += (size_t)((extents[i] - 1) * strides[i]);
    }
    return true;
}

static bool output_contiguous(const b2nd_exec_output_view *out, size_t ndim,
                              const int64_t *shape, size_t width) {
    size_t stride = width;
    for (size_t i = ndim; i-- > 0;) {
        if (shape[i] > 1 && (out->strides[i] < 0 || (uint64_t)out->strides[i] != stride)) {
            return false;
        }
        if (shape[i] && stride > INT64_MAX / (uint64_t)shape[i]) {
            return false;
        }
        stride *= (size_t)shape[i];
    }
    return true;
}

static bool strides_fortran_contiguous(const int64_t *strides, size_t ndim,
                                       const int64_t *shape, size_t width) {
    size_t stride = width;
    for (size_t i = 0; i < ndim; i++) {
        if (shape[i] > 1 && (strides[i] < 0 || (uint64_t)strides[i] != stride)) {
            return false;
        }
        if (shape[i] && stride > INT64_MAX / (uint64_t)shape[i]) {
            return false;
        }
        stride *= (size_t)shape[i];
    }
    return true;
}

static size_t output_offset(const b2nd_exec_output_view *out, size_t ndim,
                            const int64_t *shape, size_t linear_index) {
    int64_t coords[B2ND_EXEC_MAX_RANK] = {0};
    size_t tmp = linear_index;
    for (size_t a = ndim; a-- > 0;) {
        size_t ext = (size_t)shape[a];
        coords[a] = (int64_t)(tmp % ext);
        tmp /= ext;
    }
    size_t offset = out->offset;
    for (size_t a = 0; a < ndim; a++) {
        if (shape[a] != 1) {
            view_add(offset, out->strides[a], (uint64_t)coords[a], &offset);
        }
    }
    return offset;
}

static void output_scatter_tile(const b2nd_exec_output_view *out, size_t ndim,
                                const int64_t *shape, size_t pos, size_t count,
                                const unsigned char *src, size_t width) {
    int64_t coords[B2ND_EXEC_MAX_RANK] = {0};
    size_t tmp = pos;
    for (size_t a = ndim; a-- > 0;) {
        size_t ext = (size_t)shape[a];
        coords[a] = (int64_t)(tmp % ext);
        tmp /= ext;
    }
    for (size_t lane = 0; lane < count; lane++) {
        size_t offset = out->offset;
        for (size_t a = 0; a < ndim; a++) {
            if (shape[a] != 1) {
                view_add(offset, out->strides[a], (uint64_t)coords[a], &offset);
            }
        }
        memcpy((unsigned char *)out->base + offset, src + lane * width, width);
        for (size_t a = ndim; a-- > 0;) {
            if (++coords[a] < shape[a]) {
                break;
            }
            coords[a] = 0;
        }
    }
}

typedef struct {
    const b2nd_exec_schedule *schedule;
    const b2nd_exec_view *views;
    const bool *direct;
    size_t ninputs;
    const b2nd_exec_output_view *out_view;
    bool scatter;
    unsigned raise_mask;
    unsigned char *mapped; /* This job's mapped tile, already bounded by the caller. */
    unsigned char *gather_slots[B2ND_EXEC_MAX_INPUTS];
    size_t start;          /* First tile (groups <= 1) or first group (groups > 1). */
    size_t end;            /* Past-last tile or group. */
    bool has_initial;
    uint64_t initial_val;
    bool has_init_state;
    uint64_t partial;
    size_t tiles, map_calls, direct_tiles, gathered_bytes;
    size_t interpreter_calls, jit_calls;
    me_fp_status fp;
    bool fp_seen;
    bool fp_scoped;
    me_status status;
    me_error error;
    const b2nd_exec_reader *readers;
    bool entered; /* Written only by this job, inspected after synchronous drain. */
    me_argextrema_state arg_partial;
    double moments_partial[4];
    me_pairwise_sum_state pw_partial;
    bool pw_defer_finish;
    uint8_t *mask;
    size_t selected_partial;
    const b2nd_exec_writer *writer;
    bool cast_invalid;
    unsigned cast_flags, mean_divide_flags;
    bool empty_statistic, invalid_dof;
    uint64_t complex_map_flags;
} exec_job;

static bool exec_moments_update(me_dtype dtype, const void *values, size_t count,
                                double acc[4]) {
    if (!count) return true;
    double part[4] = {0};
    if (dtype == ME_FLOAT32 || dtype == ME_FLOAT64) {
        return me_moments_span(dtype, values, count, part) && me_moments_merge(acc, part);
    }
    /* Merge conversion batches locally to limit rounding in long-running group states. */
    double scratch[256], tile[4] = {0};
    size_t width = numeric_width(dtype);
    if (!width) return false;
    for (size_t done = 0; done < count;) {
        size_t chunk = count - done < 256 ? count - done : 256;
        const uint8_t *src = (const uint8_t *)values + done * width;
        if (!b2nd_cast_numeric(src, (uint8_t *)scratch, chunk, b2nd_numeric_kinds[dtype],
                               (int)width, 'f', sizeof(double)) ||
            !me_moments_span(ME_FLOAT64, scratch, chunk, part) || !me_moments_merge(tile, part)) {
            return false;
        }
        done += chunk;
    }
    return me_moments_merge(acc, tile);
}

static double corrected_ddof(const b2nd_exec_plan *plan, double count, bool *empty, bool *invalid) {
    *empty |= count == 0;
    *invalid |= count <= plan->ddof;
    return plan->array_statistics && count < plan->ddof ? count : plan->ddof;
}

static bool exec_store_moments(const b2nd_exec_plan *plan, me_dtype out_dtype, const double acc[4],
                               void *dst, unsigned *flags, bool *empty, bool *invalid) {
    double ddof = corrected_ddof(plan, acc[0], empty, invalid);
    bool is_std = plan->root_op == B2ND_EXEC_STD;
    double result = 0.0;
    if (!acc[0]) {
        *flags |= ME_FP_INVALID;
        result = plan->array_statistics && ddof < 0 ? 0 : NAN;
#ifdef ME_MOMENTS_SIGNED_DENOMINATOR_API
    } else if (ddof >= acc[0]) {
        /* A negative variance is valid here. Do not speculatively take its square root. */
        if (!me_moments_finish_signed(acc, ddof, false, &result, flags)) return false;
        if (is_std) {
            if (result < 0) *flags |= ME_FP_INVALID;
            result = sqrt(result);
        }
#else
    } else if (plan->info.has_where) {
        result = acc[3] / (acc[0] - ddof);
        if (is_std) result = sqrt(result);
#endif
    } else if (!me_moments_finish(acc, ddof, is_std, &result)) {
        return false;
    }
    if (out_dtype == ME_FLOAT32) {
        float fval = (float)result;
        memcpy(dst, &fval, sizeof(fval));
        return true;
    }
    if (out_dtype == ME_FLOAT64) {
        memcpy(dst, &result, sizeof(result));
        return true;
    }
    return false;
}

static void view_gather_tile(const b2nd_exec_schedule *schedule, size_t input_idx,
                             const b2nd_exec_view *view, size_t group, size_t pos,
                             size_t count, unsigned char *dst);

static bool exec_gather_tile(exec_job *job, size_t slot, size_t group,
                             size_t pos, size_t count) {
    if (job->readers && job->readers[slot].read) {
        size_t width = job->schedule->inputs[slot].itemsize;
        if (job->mask && job->readers[slot].read_masked) {
            job->status = job->readers[slot].read_masked(job->readers[slot].context,
                group, pos, count, job->mask, (me_mut_buffer){job->gather_slots[slot], count * width},
                &job->error);
            return job->status == ME_SUCCESS;
        }
        if (job->mask) {
            /* Preserve participation: readers never observe discarded lanes.
             * Gaps are initialized only for a well-defined core input buffer. */
            memset(job->gather_slots[slot], 0, count * width);
            for (size_t lane = 0; lane < count;) {
                while (lane < count && !job->mask[lane]) lane++;
                size_t start = lane;
                while (lane < count && job->mask[lane]) lane++;
                if (lane == start) continue;
                job->status = job->readers[slot].read(job->readers[slot].context,
                    group, pos + start, lane - start,
                    (me_mut_buffer){job->gather_slots[slot] + start * width,
                                    (lane - start) * width}, &job->error);
                if (job->status != ME_SUCCESS) return false;
            }
            return true;
        }
        job->status = job->readers[slot].read(job->readers[slot].context, group, pos, count,
            (me_mut_buffer){job->gather_slots[slot], count * width}, &job->error);
        return job->status == ME_SUCCESS;
    }
    view_gather_tile(job->schedule, slot, &job->views[slot], group, pos, count,
                     job->gather_slots[slot]);
    return true;
}

static const void *exec_input_tile(exec_job *job, size_t slot, size_t group,
                                    size_t pos, size_t count) {
    if (!job->mask && job->readers && job->readers[slot].borrow) {
        me_buffer span = {0};
        job->status = job->readers[slot].borrow(job->readers[slot].context,
                                               group, pos, count, &span, &job->error);
        if (job->status != ME_SUCCESS) return NULL;
        if (span.data) return span.data;
    }
    if (!exec_gather_tile(job, slot, group, pos, count)) return NULL;
    job->gathered_bytes += count * job->schedule->inputs[slot].itemsize;
    return job->gather_slots[slot];
}

static void view_gather_tile(const b2nd_exec_schedule *schedule, size_t input_idx,
                             const b2nd_exec_view *view, size_t group, size_t pos,
                             size_t count, unsigned char *dst) {
    const b2nd_exec_plan *plan = schedule->plan;
    const b2nd_exec_input_meta *meta = &schedule->inputs[input_idx];
    size_t width = meta->itemsize;
    size_t out_ndim = schedule->info.ndim;
    const int64_t *out_shape = schedule->info.shape;
    if (schedule->suffix_reduction && schedule->matches_shape[input_idx] &&
        view_native(view) && view_contiguous(view, meta)) {
        const size_t linear = group * schedule->info.reduction_lanes + pos;
        memcpy(dst, (const unsigned char *)view->base + view->offset + linear * width, count * width);
        return;
    }
    if (schedule->suffix_reduction && schedule->matches_shape[input_idx] && out_ndim == 1) {
        size_t linear = group * schedule->info.reduction_lanes + pos;
        size_t offset = view->offset;
        view_add(offset, view->strides[0], (uint64_t)linear, &offset);
        for (size_t lane = 0; lane < count; lane++) {
            view_load(view, offset, dst + lane * width, width);
            if (lane + 1 < count) {
                view_add(offset, view->strides[0], 1, &offset);
            }
        }
        return;
    }
    int64_t coords[B2ND_EXEC_MAX_RANK] = {0};
    size_t g_rem = group;
    size_t l_rem = pos;
    for (size_t a = out_ndim; a-- > 0;) {
        size_t *idx = (plan->info.reduction && !schedule->reduced_axis[a]) ? &g_rem : &l_rem;
        coords[a] = (int64_t)(*idx % (size_t)out_shape[a]);
        *idx /= (size_t)out_shape[a];
    }
    size_t shift = out_ndim - meta->ndim;
    for (size_t lane = 0; lane < count; lane++) {
        size_t offset = view->offset;
        for (size_t a = 0; a < meta->ndim; a++) {
            if (meta->shape[a] != 1) {
                view_add(offset, view->strides[a], (uint64_t)coords[shift + a], &offset);
            }
        }
        view_load(view, offset, dst + lane * width, width);
        if (lane + 1 < count) {
            for (size_t a = out_ndim; a-- > 0;) {
                if (plan->info.reduction && !schedule->reduced_axis[a]) {
                    continue;
                }
                if (++coords[a] < out_shape[a]) {
                    break;
                }
                coords[a] = 0;
            }
        }
    }
}

static void exec_reduce_values(const b2nd_exec_plan *plan, const void *values, size_t count,
                               uint64_t *acc, bool initialized, me_error *error, me_status *status) {
    if (plan->info.reducer == ME_REDUCTION_SUM) {
        if (plan->info.dtype == ME_BOOL) {
            bool truth = false;
            if (!me_truth_span(plan->info.map_dtype, values, count, *acc != 0, false, &truth)) {
                *status = exec_error(error, ME_ERR_EVAL, "Execution reduction failed");
            } else {
                *acc = truth ? 1 : 0;
            }
        } else if (!me_sum_span(plan->info.map_dtype, values, count, *acc, false, acc)) {
            *status = exec_error(error, ME_ERR_EVAL, "Execution reduction failed");
        }
    } else if (plan->info.reducer == ME_REDUCTION_PROD) {
        if (plan->info.dtype == ME_BOOL) {
            bool truth = false;
            if (!me_truth_span(plan->info.map_dtype, values, count, *acc != 0, true, &truth)) {
                *status = exec_error(error, ME_ERR_EVAL, "Execution reduction failed");
            } else {
                *acc = truth ? 1 : 0;
            }
        } else if (!me_prod_span(plan->info.map_dtype, values, count, *acc, false, acc)) {
            *status = exec_error(error, ME_ERR_EVAL, "Execution reduction failed");
        }
    } else if (plan->info.reducer == ME_REDUCTION_ANY || plan->info.reducer == ME_REDUCTION_ALL) {
        bool truth = false;
        if (!me_truth_span(plan->info.map_dtype, values, count, *acc != 0,
                           plan->info.reducer == ME_REDUCTION_ALL, &truth)) {
            *status = exec_error(error, ME_ERR_EVAL, "Execution reduction failed");
        } else {
            *acc = truth ? 1 : 0;
        }
    } else if (!me_extrema_span(plan->info.map_dtype, values, count, *acc, initialized,
                                plan->info.reducer == ME_REDUCTION_MIN, acc)) {
        *status = exec_error(error, ME_ERR_EVAL, "Execution reduction failed");
    }
}

static bool exec_combine_partial(me_reduction_kind reducer, me_dtype dtype,
                                 uint64_t *acc, uint64_t part, bool initialized) {
    if (reducer == ME_REDUCTION_ANY) {
        *acc = (*acc || part) ? 1 : 0;
        return true;
    }
    if (reducer == ME_REDUCTION_ALL) {
        *acc = (*acc && part) ? 1 : 0;
        return true;
    }
    uint8_t buf[16] = {0};
    if (!me_reduce_store_scalar(dtype, part, buf)) {
        return false;
    }
    if (reducer == ME_REDUCTION_SUM && integer_dtype(dtype)) {
        /* Unsigned addition defines modular signed accumulation without C overflow. */
        return me_sum_span(dtype, buf, 1, *acc, false, acc);
    }
    return me_extrema_span(dtype, buf, 1, *acc, initialized, reducer == ME_REDUCTION_MIN, acc);
}

static uint64_t exec_pairwise_finish(me_dtype dtype, me_pairwise_sum_state *pw,
                                     bool has_initial, uint64_t initial_val, bool has_any) {
    if (!has_any) {
        return has_initial ? initial_val : 0;
    }
    uint64_t tail = 0;
    me_pairwise_sum_finish(pw, &tail);
    if (!has_initial) {
        return tail;
    }
    uint64_t out = 0;
    if (dtype == ME_FLOAT32) {
        float a, b;
        memcpy(&a, &initial_val, sizeof(a));
        memcpy(&b, &tail, sizeof(b));
        float sum = a + b;
        memcpy(&out, &sum, sizeof(sum));
    } else {
        double a, b;
        memcpy(&a, &initial_val, sizeof(a));
        memcpy(&b, &tail, sizeof(b));
        double sum = a + b;
        memcpy(&out, &sum, sizeof(sum));
    }
    return out;
}

static uint64_t exec_mean_finish(me_dtype dtype, uint64_t sum, size_t count, unsigned *flags) {
    if (!count) {
        *flags |= ME_FP_INVALID;
        sum = 0;
        if (dtype == ME_FLOAT32) {
            float empty = NAN;
            memcpy(&sum, &empty, sizeof(empty));
        } else {
            double empty = NAN;
            memcpy(&sum, &empty, sizeof(empty));
        }
        return sum;
    }
    if (integer_dtype(dtype)) {
        uint64_t bytes = 0, wrapped = 0;
        me_reduce_store_scalar(dtype, sum, &bytes);
        load_scalar_u64(dtype, &bytes, &wrapped);
        double value = dtype >= ME_UINT8 && dtype <= ME_UINT64 ? (double)wrapped : (double)(int64_t)wrapped;
        value /= (double)count;
        memcpy(&sum, &value, sizeof(value));
        return sum;
    }
    if (dtype == ME_FLOAT32) {
        float value;
        memcpy(&value, &sum, sizeof(value));
        value /= (float)count;
        memcpy(&sum, &value, sizeof(value));
    } else {
        double value;
        memcpy(&value, &sum, sizeof(value));
        value /= (double)count;
        memcpy(&sum, &value, sizeof(value));
    }
    return sum;
}

static void exec_bind_tile_inputs(exec_job *job, size_t group, size_t pos, size_t count,
                                   me_buffer *spans) {
    const b2nd_exec_schedule *schedule = job->schedule;
    const b2nd_exec_plan *plan = schedule->plan;
    size_t red_count = schedule->info.reduction_lanes;
    for (size_t i = 0; i < job->ninputs; i++) {
        size_t input_width = schedule->inputs[i].itemsize;
        if (plan->info.has_where && !plan->mask_plan && i == plan->mask_slot) {
            spans[i] = (me_buffer){job->mask, count};
            continue;
        }
        if (job->direct[i]) {
            size_t linear = group * red_count + pos;
            spans[i] = (me_buffer){
                (const unsigned char *)job->views[i].base +
                    job->views[i].offset + linear * input_width,
                count * input_width};
        } else {
            const void *input = exec_input_tile(job, i, group, pos, count);
            if (job->status != ME_SUCCESS) return;
            spans[i] = (me_buffer){input, count * input_width};
        }
    }
}

static void exec_map_tile(exec_job *job, size_t group, size_t pos, size_t count,
                           void *direct_out, const void **out_values) {
    const b2nd_exec_schedule *schedule = job->schedule;
    const b2nd_exec_plan *plan = schedule->plan;
    size_t width = plan->info.itemsize;
    me_dtype map_type = plan->panel_source ? plan->panel_source : plan->info.map_dtype;
    size_t map_width = plan->panel_source ? input_width(map_type) : plan->info.map_itemsize;
    size_t red_count = schedule->info.reduction_lanes;
    uint32_t direct_slot = plan->direct_slot;
    const void *values;
    me_buffer spans[B2ND_EXEC_MAX_INPUTS];
    job->mask = NULL;
    if (plan->mask_plan) {
        exec_bind_tile_inputs(job, group, pos, count, spans);
        if (job->status != ME_SUCCESS) return;
        uint8_t *mask = (uint8_t *)job->mapped + schedule->mask_offset;
        me_block block = ME_BLOCK_INITIALIZER;
        block.nitems = count;
        me_run_options options = ME_RUN_OPTIONS_INITIALIZER;
        me_fp_status fp = {0};
        options.fp_status = &fp;
        options.raise_mask = 0;
        me_execution_backend backend = ME_BACKEND_NONE;
        job->status = b2nd_exec_map_block(schedule, plan->mask_plan->kernel, spans, job->ninputs,
            (me_mut_buffer){mask, count}, &block, &options, &backend, &job->error);
        job->interpreter_calls += backend == ME_BACKEND_INTERPRETER;
        job->jit_calls += backend == ME_BACKEND_JIT;
        job->fp.flags |= fp.flags;
        job->fp.supported = job->fp_seen ? job->fp.supported && fp.supported : fp.supported;
        job->fp_seen = true;
        if (job->status != ME_SUCCESS) return;
        job->map_calls++;
        job->mask = mask;
    } else if (plan->info.has_where) {
        size_t slot = plan->mask_slot;
        if (!exec_gather_tile(job, slot, group, pos, count)) return;
        uint8_t *mask = job->gather_slots[slot];
        for (size_t i = 0; i < count; i++) mask[i] = mask[i] != 0;
        job->gathered_bytes += count;
        job->mask = mask;
    }
    if (plan->info.identity) {
        if (plan->mask_plan) {
            values = spans[direct_slot].data;
        } else if (job->direct[direct_slot]) {
            size_t linear = group * red_count + pos;
            values = (const unsigned char *)job->views[direct_slot].base +
                job->views[direct_slot].offset + linear * map_width;
        } else {
            values = exec_input_tile(job, direct_slot, group, pos, count);
            if (job->status != ME_SUCCESS) return;
        }
        job->direct_tiles++;
        if (!plan->info.reduction) {
            if (job->scatter) {
                output_scatter_tile(job->out_view, schedule->info.output_ndim,
                                    schedule->info.output_shape, pos, count,
                                    (const unsigned char *)values, width);
            } else {
                memcpy(direct_out, values, count * width);
            }
        }
        *out_values = values;
        return;
    }
    if (!plan->mask_plan) {
        uint8_t *selected = job->mask;
        /* NumPy evaluates the mapped array before applying the reduction mask. */
        if (complex_dtype(map_type)) job->mask = NULL;
        exec_bind_tile_inputs(job, group, pos, count, spans);
        job->mask = selected;
    }
    if (job->status != ME_SUCCESS) return;
#if ME_SCAN_SPAN_API >= 6
    if (plan->info.ncomplex_steps) {
        void *target = (unsigned char *)job->mapped + (plan->info.ncomplex_steps - 1) * count * map_width;
        if (!b2nd_exec_complex_map(schedule, spans, count, job->mapped, target, &job->complex_map_flags)) {
            job->status = exec_error(&job->error, ME_ERR_EVAL, "Complex map evaluation failed");
            return;
        }
        *out_values = target;
        if (!plan->info.reduction) {
            if (job->scatter)
                output_scatter_tile(job->out_view, schedule->info.output_ndim,
                                    schedule->info.output_shape, pos, count, *out_values, width);
            else memcpy(direct_out, *out_values, count * width);
        }
        job->map_calls++;
        job->interpreter_calls++;
        return;
    }
#endif
    me_block block = ME_BLOCK_INITIALIZER;
    block.nitems = count;
    block.valid_mask = complex_dtype(map_type) ? NULL : job->mask;
    block.valid_mask_capacity = block.valid_mask ? count : 0;
    me_run_options options = ME_RUN_OPTIONS_INITIALIZER;
    me_fp_status fp = {0};
    options.fp_status = &fp;
    /* The graph adapter checks the union after traversal, including
     * reducer flags. A raise mask must not truncate later tiles. */
    options.raise_mask = 0;
    void *target = (plan->info.reduction || job->scatter) ? job->mapped : direct_out;
    if (plan->cast_kernel) {
        size_t offset = (schedule->info.tile_items * map_width + 7) & ~(size_t)7;
        target = (unsigned char *)job->mapped + offset;
    }
    me_execution_backend backend = ME_BACKEND_NONE;
    job->status = b2nd_exec_map_block(schedule, plan->kernel, spans, job->ninputs - plan->appended_mask,
        (me_mut_buffer){target, count * (plan->cast_kernel ? plan->uncast_width : map_width)},
        &block, &options, &backend, &job->error);
    job->interpreter_calls += backend == ME_BACKEND_INTERPRETER;
    job->jit_calls += backend == ME_BACKEND_JIT;
    if (plan->info.complex_map_ops == 9) job->complex_map_flags |= fp.flags;
    else job->fp.flags |= fp.flags;
    job->fp.supported = job->fp_seen ? job->fp.supported && fp.supported : fp.supported;
    job->fp_seen = true;
    if (job->status == ME_SUCCESS && plan->cast_kernel) {
        me_buffer source = {target, count * plan->uncast_width};
        fp = (me_fp_status){0};
        backend = ME_BACKEND_NONE;
        job->status = me_eval_block_backend(plan->cast_kernel, &source, 1,
            (me_mut_buffer){job->mapped, count * map_width}, &block, &options, &backend, &job->error);
        job->interpreter_calls += backend == ME_BACKEND_INTERPRETER;
        job->jit_calls += backend == ME_BACKEND_JIT;
        job->fp.flags |= fp.flags;
        job->fp.supported = job->fp.supported && fp.supported;
        target = job->mapped;
    }
    if (job->status == ME_SUCCESS) {
        job->map_calls++;
        if (!plan->info.reduction && job->scatter) {
            output_scatter_tile(job->out_view, schedule->info.output_ndim,
                                schedule->info.output_shape, pos, count,
                                (const unsigned char *)target, width);
        }
    }
    *out_values = target;
}

static void exec_eval_tile(exec_job *job, size_t group, size_t pos, size_t count,
                           void *direct_out, const void **out_values) {
    exec_map_tile(job, group, pos, count, direct_out, out_values);
    const b2nd_exec_plan *plan = job->schedule->plan;
    if (!plan->panel_source || job->status != ME_SUCCESS) return;
    size_t width = input_width(plan->panel_source);
    uint8_t *panel = job->mapped;
    if (*out_values != panel) memcpy(panel, *out_values, count * width);
    /* A discarded lane must not raise a conversion warning. */
    if (job->mask) for (size_t i = 0; i < count; ++i)
        if (!job->mask[i]) memset(panel + i * width, 0, width);
    job->cast_flags |= b2nd_convert_panel(panel, count, b2nd_numeric_kinds[plan->panel_source], (int)width,
                                         false, b2nd_numeric_kinds[plan->info.map_dtype],
                                         (int)plan->info.map_itemsize, false);
    *out_values = panel;
}

/* Traverse this job's tile or group range. Each job owns its mapped tile,
 * gather scratch and FP scope, so jobs may run on different host threads. */
static size_t exec_reduce_masked(exec_job *job, const void *values, size_t count,
                               uint64_t *acc, bool *initialized) {
    const b2nd_exec_plan *plan = job->schedule->plan;
    size_t width = plan->info.map_itemsize;
    size_t selected = 0;
#ifdef ME_SATURATING_MEAN_SPAN_API
    if (saturating_mean(plan->root_op, plan->info.map_dtype, plan->requested_dtype)) {
        if (!me_sum_saturating_float_span(plan->info.map_dtype, plan->requested_dtype, values,
                                         job->mask, count, acc, &selected, &job->cast_flags)) {
            job->status = exec_error(&job->error, ME_ERR_EVAL, "Saturating float sum failed");
        }
        *initialized |= selected != 0;
        return selected;
    }
#endif
    if (job->mask && plan->root_op == B2ND_EXEC_MEAN && integer_dtype(plan->info.map_dtype)) {
        if (!me_sum_masked_integer_span(plan->info.map_dtype, values, job->mask, count, acc, &selected)) {
            job->status = exec_error(&job->error, ME_ERR_EVAL, "Masked integer sum failed");
        }
        *initialized |= selected != 0;
        return selected;
    }
    if (job->mask && width <= 8 &&
        (plan->info.reducer == ME_REDUCTION_MIN || plan->info.reducer == ME_REDUCTION_MAX)) {
        /* Feed long ordered spans to MiniExpr even when the mask alternates. */
        uint64_t packed[64];
        for (size_t pos = 0; pos < count;) {
            size_t n = 0;
            do {
                b2nd_copy_value((uint8_t *)packed + n * width, (const uint8_t *)values + pos * width, width);
                n += job->mask[pos++] != 0;
            } while (n < 64 && pos < count);
            if (!n) break;
            exec_reduce_values(plan, packed, n, acc, *initialized, &job->error, &job->status);
            *initialized = true;
            selected += n;
        }
        return selected;
    }
    for (size_t pos = 0; pos < count;) {
        while (pos < count && job->mask && !job->mask[pos]) pos++;
        size_t start = pos;
        while (pos < count && (!job->mask || job->mask[pos])) pos++;
        if (pos > start) {
            exec_reduce_values(job->schedule->plan, (const unsigned char *)values + start * width,
                                pos - start, acc, *initialized, &job->error, &job->status);
            *initialized = true;
            selected += pos - start;
        }
    }
    return selected;
}

static bool exec_arg_masked(exec_job *job, const void *values, size_t count, size_t pos,
                            size_t *selected, me_argextrema_state *state) {
    const b2nd_exec_plan *plan = job->schedule->plan;
    bool minimum = plan->root_op == B2ND_EXEC_ARGMIN;
    if (!job->mask)
        return me_argextrema_update(plan->info.map_dtype, values, count, (int64_t)pos, minimum, state);
    /* A filtered sequence is indexed in the order of its retained entries. */
    for (size_t i = 0; i < count;) {
        while (i < count && !job->mask[i]) i++;
        size_t start = i;
        while (i < count && job->mask[i]) i++;
        if (i > start && !me_argextrema_update(plan->info.map_dtype,
                (const unsigned char *)values + start * plan->info.map_itemsize, i - start,
                (int64_t)*selected, minimum, state)) return false;
        *selected += i - start;
    }
    return true;
}

static bool exec_moments_masked(exec_job *job, const void *values, size_t count, double state[4]) {
    const b2nd_exec_plan *plan = job->schedule->plan;
    if (!job->mask) return exec_moments_update(plan->info.map_dtype, values, count, state);
    for (size_t pos = 0; pos < count;) {
        while (pos < count && !job->mask[pos]) pos++;
        size_t start = pos;
        while (pos < count && job->mask[pos]) pos++;
        if (pos > start && !exec_moments_update(plan->info.map_dtype,
                (const unsigned char *)values + start * plan->info.map_itemsize, pos - start, state)) {
            return false;
        }
    }
    return true;
}

static int exec_pairwise_masked(exec_job *job, me_pairwise_sum_state *state,
                                const void *values, size_t count, size_t *selected) {
    if (!job->mask) {
        *selected += count;
        return me_pairwise_sum_update(state, values, count);
    }
    size_t width = job->schedule->plan->info.map_itemsize;
    double scratch[256];
    for (size_t pos = 0; pos < count;) {
        size_t lanes = count - pos < 256 ? count - pos : 256;
        memset(scratch, 0, lanes * width);
        for (size_t i = 0; i < lanes; i++) {
            if (job->mask[pos + i]) {
                memcpy((unsigned char *)scratch + i * width, (const unsigned char *)values + (pos + i) * width, width);
                (*selected)++;
            }
        }
        int status = me_pairwise_sum_update(state, scratch, lanes);
        if (status != ME_PAIRWISE_SUM_SUCCESS) return status;
        pos += lanes;
    }
    return ME_PAIRWISE_SUM_SUCCESS;
}

static size_t exec_scan_offset(const b2nd_exec_schedule *schedule,
                               const b2nd_exec_output_view *output, size_t group,
                               size_t position, size_t *axis_out) {
    if (!schedule->plan->info.has_axes) {
        *axis_out = 0;
        return output_offset(output, 1, schedule->info.output_shape, position);
    }
    size_t coords[B2ND_EXEC_MAX_RANK] = {0};
    for (size_t a = schedule->info.ndim; a-- > 0;) {
        if (schedule->reduced_axis[a]) {
            coords[a] = position;
            *axis_out = a;
        } else {
            coords[a] = group % (size_t)schedule->info.shape[a];
            group /= (size_t)schedule->info.shape[a];
        }
    }
    size_t linear = 0;
    for (size_t a = 0; a < schedule->info.ndim; a++) {
        linear = linear * (size_t)schedule->info.output_shape[a] + coords[a];
    }
    return output_offset(output, schedule->info.output_ndim, schedule->info.output_shape, linear);
}

static void scan_identity(const b2nd_exec_plan *plan, uint64_t scalar, uint64_t state[2]) {
    if (!complex_dtype(plan->info.dtype)) {
        state[0] = scalar;
    } else {
        memset(state, 0, plan->info.itemsize);
        if (plan->info.reducer == ME_REDUCTION_PROD) {
            if (plan->info.dtype == ME_COMPLEX64) {
                float one = 1;
                memcpy(state, &one, sizeof(one));
            } else {
                double one = 1;
                memcpy(state, &one, sizeof(one));
            }
        }
    }
}

static bool exec_scan_span(exec_job *job, const void *values, size_t count,
                           bool seed_first, uint64_t *state, void *target, int64_t stride) {
    const b2nd_exec_schedule *schedule = job->schedule;
    const b2nd_exec_plan *plan = schedule->plan;
    bool product = plan->info.reducer == ME_REDUCTION_PROD;
    if (plan->nodes && plan->nodes[plan->root].binary16_scan) {
        float acc;
        memcpy(&acc, state, sizeof(acc));
        unsigned flags = 0;
        unsigned char *dst = target;
        for (size_t i = 0; i < count; i++) {
            float lane;
            memcpy(&lane, (const uint8_t *)values + i * sizeof(lane), sizeof(lane));
            lane = b2nd_widen_half(b2nd_narrow_half(lane, &flags));
            if (!i && seed_first) acc = lane;
            else acc = b2nd_widen_half(b2nd_narrow_half(product ? acc * lane : acc + lane, &flags));
            memcpy(dst, &acc, sizeof(acc));
            if (i + 1 < count) dst += stride;
        }
        memcpy(state, &acc, sizeof(acc));
        job->fp.flags |= flags;
        return true;
    }
#if ME_SCAN_SPAN_API >= 5
    if (plan->info.map_dtype == ME_COMPLEX128 && plan->info.dtype == ME_COMPLEX64)
        return me_scan_span_c128_to_c64(product, values, count, seed_first, state, target, stride,
                                        schedule->complex_contraction, &job->cast_flags);
#endif
#if ME_SCAN_SPAN_API >= 4
    if (plan->info.map_dtype == ME_COMPLEX64 && plan->info.dtype == ME_COMPLEX128)
        return me_scan_span_c64_to_c128(product, values, count, seed_first, state, target, stride,
                                        schedule->complex_contraction, &job->cast_invalid);
#endif
    return me_scan_span_ordered(plan->info.dtype, product, values, count, seed_first, state, target,
                                stride, schedule->complex_contraction);
}

/* Keep separate ordered pairwise states for the real and imaginary lanes.
 * The mask is applied before arithmetic, even for discarded NaNs. */
static void exec_complex_accumulate(exec_job *job, size_t group, uint64_t result[2]) {
    const b2nd_exec_schedule *s = job->schedule;
    size_t width = s->plan->info.itemsize, component = width / 2;
    me_dtype dtype = component == sizeof(float) ? ME_FLOAT32 : ME_FLOAT64;
    bool product = s->plan->root_op == B2ND_EXEC_PROD;
    if (product) scan_identity(s->plan, 0, result);
    me_pairwise_sum_state sums[2];
    me_pairwise_sum_init(&sums[0], dtype);
    me_pairwise_sum_init(&sums[1], dtype);
    size_t selected = 0;
    for (size_t pos = 0; pos < s->info.reduction_lanes;) {
        size_t n = s->info.reduction_lanes - pos;
        if (n > s->info.tile_items) n = s->info.tile_items;
        const void *values = NULL;
        exec_eval_tile(job, group, pos, n, NULL, &values);
        if (job->status != ME_SUCCESS) return;
        pos += n;
        job->tiles++;
        if (product) {
            /* A zero output stride retains just the final prefix of each selected run. */
            for (size_t i = 0; i < n;) {
                while (i < n && job->mask && !job->mask[i]) i++;
                size_t start = i;
                if (!job->mask) i = n;
                else while (i < n && job->mask[i]) i++;
                uint64_t last[2];
                const char *src = (const char *)values + start * s->plan->info.map_itemsize;
                if (i > start && !exec_scan_span(job, src, i - start, false, result, last, 0)) {
                    job->status = exec_error(&job->error, ME_ERR_EVAL, "Invalid complex product span");
                    return;
                }
            }
            continue;
        }
        size_t accepted = 0;
#if ME_SCAN_SPAN_API >= 6
        bool fed = me_pairwise_sum_complex_update_cast(sums, s->plan->info.map_dtype, values, job->mask,
                                                       n, !s->plan->info.identity, &accepted);
#elif ME_SCAN_SPAN_API >= 5
        bool fed = me_pairwise_sum_complex_update_as(sums, s->plan->info.map_dtype, values, job->mask, n, &accepted);
#else
        bool fed = me_pairwise_sum_complex_update(sums, values, job->mask, n, &accepted);
#endif
        if (!fed) {
            job->status = exec_error(&job->error, ME_ERR_EVAL, "Invalid complex sum span");
            return;
        }
        selected += accepted;
    }
    if (s->plan->root_op == B2ND_EXEC_SUM) {
        for (size_t k = 0; k < 2; k++) {
            me_pairwise_sum_finish(&sums[k], (unsigned char *)result + k * component);
        }
    } else if (!product) {
        if (!selected && !s->plan->array_statistics && (!s->plan->info.has_axes || s->plan->info.naxes == s->info.ndim)) {
            job->status = exec_error(&job->error, ME_ERR_EVAL, "mean of an empty array is not defined");
            return;
        }
        double parts[2] = {0, 0};
        for (size_t k = 0; k < 2; k++) {
            if (dtype == ME_FLOAT32) {
                float value = 0;
                me_pairwise_sum_finish(&sums[k], &value);
                parts[k] = value;
            } else me_pairwise_sum_finish(&sums[k], &parts[k]);
        }
        /* Complex division by a positive real still mixes nonfinite components. */
        me_fp_scope div_scope;
        me_fp_status div_status;
        job->status = me_fp_scope_begin(&div_scope, &div_status, &job->error);
        if (job->status != ME_SUCCESS) return;
        double re = selected ? (parts[0] + parts[1]*0.0) / selected : NAN;
        double im = selected ? (parts[1] - parts[0]*0.0) / selected : NAN;
        if (!selected) {
            job->empty_statistic = true;
            job->mean_divide_flags |= ME_FP_INVALID;
        }
        if (dtype == ME_FLOAT32) {
            float out[2] = {(float)re, (float)im};
            memcpy(result, out, width);
        } else {
            double out[2] = {re, im};
            memcpy(result, out, width);
        }
        job->status = me_fp_scope_end(&div_scope, &job->error);
        if (job->status != ME_SUCCESS) return;
        job->mean_divide_flags |= div_status.flags;
    }
}

static void complex_pair(const void *src, size_t width, double value[2]) {
    if (width == sizeof(float) * 2) {
        float v[2];
        memcpy(v, src, sizeof(v));
        value[0] = v[0];
        value[1] = v[1];
    } else memcpy(value, src, 2 * sizeof(double));
}

/* |z - mean(z)|^2 is the sum of two real centered squares. */
static void exec_complex_moments(exec_job *job, size_t group, void *result) {
    const b2nd_exec_schedule *s = job->schedule;
    const b2nd_exec_plan *plan = s->plan;
    double states[2][4] = {{0}};
    for (size_t pos = 0; pos < s->info.reduction_lanes;) {
        size_t n = s->info.reduction_lanes - pos;
        if (n > s->info.tile_items) n = s->info.tile_items;
        const void *values = NULL;
        exec_eval_tile(job, group, pos, n, NULL, &values);
        if (job->status != ME_SUCCESS) return;
        for (size_t start = 0; start < n;) {
            double parts[2][128];
            size_t used = 0;
            while (start < n && used < 128) {
                size_t i = start++;
                if (job->mask && !job->mask[i]) continue;
                double v[2];
                size_t width = plan->info.map_itemsize;
                complex_pair((const char *)values + i * width, width, v);
                parts[0][used] = v[0];
                parts[1][used++] = v[1];
            }
            for (int k = 0; k < 2; k++) {
                if (!exec_moments_update(ME_FLOAT64, parts[k], used, states[k])) {
                    job->status = exec_error(&job->error, ME_ERR_EVAL, "Invalid complex moments span");
                    return;
                }
            }
        }
        pos += n;
        job->tiles++;
    }
    if (!states[0][0] && !plan->array_statistics && (!plan->info.has_axes || plan->info.naxes == s->info.ndim)) {
        job->status = exec_error(&job->error, ME_ERR_EVAL, "mean of an empty array is not defined");
        return;
    }
    states[0][3] += states[1][3];
    me_dtype real = plan->requested_dtype == ME_COMPLEX64 ? ME_FLOAT32 : ME_FLOAT64;
    if (!complex_dtype(plan->requested_dtype)) {
        /* An explicitly real mean leaves the imaginary component uncentered. */
        double mean = states[1][1] + states[1][2];
        states[0][3] += mean * mean * states[1][0];
        real = plan->requested_dtype;
    }
    if (!exec_store_moments(plan, real, states[0], result, &job->mean_divide_flags,
                            &job->empty_statistic, &job->invalid_dof))
        job->status = exec_error(&job->error, ME_ERR_EVAL, "Complex moments finalization failed");
}

static void exec_complex_compare(exec_job *job, size_t group, void *result) {
    const b2nd_exec_schedule *s = job->schedule;
    b2nd_exec_op op = s->plan->root_op;
    size_t width = s->plan->info.map_itemsize;
    bool maximum = op == B2ND_EXEC_MAX || op == B2ND_EXEC_ARGMAX;
    bool truth = op == B2ND_EXEC_ALL || op == B2ND_EXEC_ANY;
    bool answer = op == B2ND_EXEC_ALL, seen_nan = false;
    size_t selected = 0;
    double best[2] = {0};
    for (size_t pos = 0; pos < s->info.reduction_lanes;) {
        size_t n = s->info.reduction_lanes - pos;
        if (n > s->info.tile_items) n = s->info.tile_items;
        const void *values = NULL;
        exec_eval_tile(job, group, pos, n, NULL, &values);
        if (job->status != ME_SUCCESS) return;
        for (size_t i = 0; i < n && !seen_nan; i++) {
            if (job->mask && !job->mask[i]) continue;
            const char *src = (const char *)values + i * width;
            double v[2];
            complex_pair(src, width, v);
            if (truth) {
                bool nonzero = v[0] != 0 || v[1] != 0;
                answer = op == B2ND_EXEC_ALL ? answer && nonzero : answer || nonzero;
                continue;
            }
            /* Lexicographic order, retaining the first tie and the first NaN. */
            seen_nan = isnan(v[0]) || isnan(v[1]);
            int k = v[0] == best[0];
            if (!selected || seen_nan || (maximum ? v[k] > best[k] : v[k] < best[k])) {
                int64_t index = (int64_t)selected;
                memcpy(best, v, sizeof(best));
                if (is_argextrema_op(op)) memcpy(result, &index, sizeof(index));
                else memcpy(result, src, width);
            }
            selected++;
        }
        pos += n;
        job->tiles++;
    }
    if (truth) *(uint8_t *)result = answer;
    else if (!selected)
        job->status = exec_error(&job->error, ME_ERR_EVAL, is_argextrema_op(op) ?
                                 "Empty arg-extrema reduction" : "Empty extrema reduction");
}

/* Blosc2 integer statistics narrow the sum before division. A second
 * pass through the same bounded reader preserves that rule for deviations. */
static void exec_discrete_statistics(exec_job *job, size_t group, uint64_t *result) {
    const b2nd_exec_schedule *s = job->schedule;
    const b2nd_exec_plan *plan = s->plan;
    me_dtype source = plan->info.map_dtype, acc = plan->requested_dtype;
    size_t width = plan->info.map_itemsize;
    double mean = 0;
    for (int pass = 0; pass <= (int)is_moments_op(plan->root_op); pass++) {
        uint64_t sum = 0;
        size_t selected = 0;
        for (size_t pos = 0; pos < s->info.reduction_lanes;) {
            size_t count = s->info.reduction_lanes - pos;
            if (count > s->info.tile_items) count = s->info.tile_items;
            const void *values = NULL;
            exec_eval_tile(job, group, pos, count, NULL, &values);
            if (job->status != ME_SUCCESS) return;
            job->tiles++;
            pos += count;
            for (size_t start = 0; start < count;) {
                double tmp[128];
                size_t used = 0;
                while (start < count && used < 128) {
                    size_t i = start++;
                    if (job->mask && !job->mask[i]) continue;
                    const uint8_t *p = (const uint8_t *)values + i * width;
                    double v[2] = {0};
                    if (complex_dtype(source)) complex_pair(p, width, v);
                    else if (source == ME_FLOAT64) memcpy(v, p, sizeof(double));
                    else if (source == ME_FLOAT32) {
                        float x;
                        memcpy(&x, p, sizeof(x));
                        v[0] = x;
                    } else {
                        uint64_t raw;
                        if (!load_scalar_u64(source, p, &raw)) goto invalid;
                        if (!pass && acc != ME_BOOL) {
                            sum += raw;
                            selected++;
                            continue;
                        }
                        v[0] = source >= ME_INT8 && source <= ME_INT64 ? (double)(int64_t)raw : (double)raw;
                    }
                    if (acc == ME_BOOL) {
                        sum |= v[0] != mean || v[1] != 0;
                        selected++;
                    } else {
                        double delta = v[0] - mean;
                        tmp[used++] = pass ? delta*delta + v[1]*v[1] : v[0];
                    }
                }
                if (used) {
                    size_t accepted;
                    if (!me_sum_saturating_float_span(ME_FLOAT64, acc, tmp, NULL, used,
                                                      &sum, &accepted, &job->cast_flags)) goto invalid;
                    selected += accepted;
                }
            }
        }
        if (!selected && !plan->array_statistics && (!plan->info.has_axes || plan->info.naxes == s->info.ndim)) {
            job->status = exec_error(&job->error, ME_ERR_EVAL, "mean of an empty array is not defined");
            return;
        }
        *result = exec_mean_finish(acc == ME_BOOL ? ME_UINT8 : acc, sum, selected, &job->mean_divide_flags);
        memcpy(&mean, result, sizeof(mean));
        job->empty_statistic |= !selected;
        if (!pass && plan->array_statistics) mean = trunc(mean);
        if (pass) {
            double ddof = corrected_ddof(plan, (double)selected, &job->empty_statistic, &job->invalid_dof);
            if (selected && ddof) {
                if ((double)selected == ddof) {
                    job->mean_divide_flags |= mean == 0 ? ME_FP_INVALID : ME_FP_DIVIDE;
                    mean = mean == 0 ? NAN : copysign(INFINITY, mean);
                } else mean = mean * selected / ((double)selected - ddof);
            }
            if (plan->root_op == B2ND_EXEC_STD) mean = sqrt(mean);
            memcpy(result, &mean, sizeof(mean));
        }
    }
    if (plan->array_statistics) {
        job->cast_flags |= b2nd_convert_panel((uint8_t *)result, 1, 'f', sizeof(double), false,
                                             b2nd_numeric_kinds[acc], (int)plan->info.itemsize, false);
    }
    return;
invalid:
    job->status = exec_error(&job->error, ME_ERR_EVAL, "Invalid integer statistic span");
}

static bool whole_groups(const b2nd_exec_plan *plan) {
    return complex_dtype(plan->info.map_dtype) || discrete_statistics(plan, plan->info.map_dtype);
}

static void exec_whole_groups(exec_job *job) {
    const b2nd_exec_schedule *s = job->schedule;
    size_t width = s->plan->info.itemsize;
    for (size_t ordinal = job->start; ordinal < job->end; ordinal++) {
        size_t group = job->writer && job->writer->group_at ? job->writer->group_at(job->writer->context) : ordinal;
        uint64_t result[2] = {0};
        if (discrete_statistics(s->plan, s->plan->info.map_dtype))
            exec_discrete_statistics(job, group, result);
        else if (is_moments_op(s->plan->root_op))
            exec_complex_moments(job, group, result);
        else if (s->plan->info.reducer == ME_REDUCTION_SUM || s->plan->info.reducer == ME_REDUCTION_PROD)
            exec_complex_accumulate(job, group, result);
        else
            exec_complex_compare(job, group, result);
        if (job->status != ME_SUCCESS) return;
        if (job->writer) {
            job->status = job->writer->write(job->writer->context, ordinal, 1, (me_buffer){result, width}, &job->error);
            if (job->status != ME_SUCCESS) return;
        } else {
            size_t off = output_offset(job->out_view, s->info.output_ndim, s->info.output_shape, group);
            memcpy((unsigned char *)job->out_view->base + off, result, width);
        }
    }
}

static void *scan_writer_buffer(exec_job *job) {
    const b2nd_exec_schedule *s = job->schedule;
    if (!s->plan->info.identity && s->plan->info.itemsize > s->plan->info.map_itemsize)
        return (unsigned char *)job->mapped + s->info.mapped_bytes;
    return job->mapped;
}

static void exec_scan_writer(exec_job *job) {
    const b2nd_exec_writer *writer = job->writer;
    const b2nd_exec_plan *plan = job->schedule->plan;
    size_t width = plan->info.itemsize;
    size_t offset = 0, group, pos;
    uint64_t *state;
    size_t count;
    while ((count = writer->scan_span(writer->context, &group, &pos, &state)) != 0) {
        uint64_t initial[2] = {0};
        void *target = scan_writer_buffer(job);
        if (pos == 0) scan_identity(plan, job->initial_val, state);
        if (pos == 0 && plan->info.include_initial) {
            count = 1;
            target = initial;
            if (complex_dtype(plan->info.dtype)) memcpy(initial, state, width);
            else me_reduce_store_scalar(plan->info.dtype, job->initial_val, target);
        } else {
            pos -= plan->info.include_initial ? 1 : 0;
            if (count > job->schedule->info.tile_items) count = job->schedule->info.tile_items;
            const void *values = NULL;
            exec_eval_tile(job, group, pos, count, NULL, &values);
            if (job->status != ME_SUCCESS) return;
            if (!exec_scan_span(job, values, count, pos == 0 && !plan->info.has_initial,
                                state, target, (int64_t)width)) {
                job->status = exec_error(&job->error, ME_ERR_INVALID_ARG, "Invalid scan span");
                return;
            }
            job->tiles++;
        }
        job->status = writer->write(writer->context, offset, count,
            (me_buffer){target, count * width}, &job->error);
        if (job->status != ME_SUCCESS) return;
        offset += count;
    }
}

static void exec_run(exec_job *job) {
    const b2nd_exec_schedule *schedule = job->schedule;
    const b2nd_exec_plan *plan = schedule->plan;
    size_t width = plan->info.itemsize;
    size_t tile_items = schedule->info.tile_items;
    size_t groups = schedule->info.reduction_groups;
    size_t red_count = schedule->info.reduction_lanes;
    bool pairwise = schedule->info.pairwise_sum;
    bool floating = plan->info.reduction &&
        (complex_dtype(plan->info.map_dtype) || is_moments_op(plan->root_op) || plan->root_op == B2ND_EXEC_MEAN ||
         plan->info.map_dtype == ME_FLOAT32 || plan->info.map_dtype == ME_FLOAT64);
    bool scoped = floating || job->raise_mask != 0;
    job->fp_scoped = scoped;
    me_fp_scope scope;
    me_fp_status reducer_fp = {0};
    if (scoped) {
        job->status = me_fp_scope_begin(&scope, &reducer_fp, &job->error);
        if (job->status != ME_SUCCESS) {
            return;
        }
        if (job->raise_mask && !reducer_fp.supported) {
            me_fp_scope_end(&scope, NULL);
            job->status = exec_error(&job->error, ME_ERR_UNSUPPORTED,
                                     "Floating exception reporting is unavailable");
            return;
        }
    }
    if (plan->info.reduction && !is_scan_op(plan->root_op) && whole_groups(plan)) {
        exec_whole_groups(job);
    } else if (job->writer && job->writer->scan_span) {
        exec_scan_writer(job);
    } else if (plan->info.reduction && (groups > 1 || is_scan_op(plan->root_op))) {
        size_t tiles_g = (red_count && tile_items) ?
            (red_count + tile_items - 1) / tile_items : 0;
        for (size_t ordinal = job->start; ordinal < job->end && job->status == ME_SUCCESS; ordinal++) {
            size_t g = job->writer && job->writer->group_at ?
                job->writer->group_at(job->writer->context) : ordinal;
            uint64_t scan_state[2] = {0};
            uint64_t acc = job->initial_val;
            if (is_scan_op(plan->root_op)) scan_identity(plan, acc, scan_state);
            bool acc_init = job->has_initial ||
                (plan->info.reducer != ME_REDUCTION_MIN && plan->info.reducer != ME_REDUCTION_MAX);
            me_argextrema_state arg_state = {0};
            double mom_state[4] = {0};
            size_t selected = 0;
            if (is_scan_op(plan->root_op) && plan->info.include_initial) {
                if (job->writer) {
                    job->status = job->writer->write(job->writer->context, 0, 1,
                        (me_buffer){scan_state, width}, &job->error);
                } else {
                    size_t axis = 0;
                    size_t offset = exec_scan_offset(schedule, job->out_view, g, 0, &axis);
                    void *target = (unsigned char *)job->out_view->base + offset;
                    if (complex_dtype(plan->info.dtype)) memcpy(target, scan_state, width);
                    else me_reduce_store_scalar(plan->info.dtype, acc, target);
                }
            }
            me_pairwise_sum_state pw;
            if (pairwise && me_pairwise_sum_init(&pw, plan->info.dtype) != ME_PAIRWISE_SUM_SUCCESS) {
                job->status = exec_error(&job->error, ME_ERR_EVAL, "Cannot initialize pairwise sum");
                break;
            }
            for (size_t t = 0; t < tiles_g && job->status == ME_SUCCESS; t++) {
                size_t pos = t * tile_items;
                size_t count = red_count - pos < tile_items ? red_count - pos : tile_items;
                const void *values = NULL;
                exec_eval_tile(job, g, pos, count, NULL, &values);
                if (job->status != ME_SUCCESS) {
                    break;
                }
                if (is_scan_op(plan->root_op)) {
                    size_t axis = 0;
                    size_t position = pos + (plan->info.include_initial ? 1 : 0);
                    size_t offset = job->writer ? 0 :
                        exec_scan_offset(schedule, job->out_view, g, position, &axis);
                    void *target = job->writer ? scan_writer_buffer(job) :
                        (unsigned char *)job->out_view->base + offset;
                    if (!exec_scan_span(job, values, count, pos == 0 && !plan->info.has_initial,
                                        scan_state, target, job->writer ? (int64_t)width : job->out_view->strides[axis])) {
                        job->status = exec_error(&job->error, ME_ERR_INVALID_ARG, "Invalid scan span");
                        break;
                    }
                    if (job->writer) {
                        job->status = job->writer->write(job->writer->context, position, count,
                            (me_buffer){target, count * width}, &job->error);
                    }
                } else if (pairwise) {
                    if (exec_pairwise_masked(job, &pw, values, count, &selected) != ME_PAIRWISE_SUM_SUCCESS) {
                        job->status = exec_error(&job->error, ME_ERR_EVAL, "Pairwise sum update failed");
                        break;
                    }
                } else if (is_argextrema_op(plan->root_op)) {
                    if (!exec_arg_masked(job, values, count, pos, &selected, &arg_state)) {
                        job->status = exec_error(&job->error, ME_ERR_EVAL,
                                                 "Arg-extrema reduction failed");
                        break;
                    }
                } else if (is_moments_op(plan->root_op)) {
                    if (!exec_moments_masked(job, values, count, mom_state)) {
                        job->status = exec_error(&job->error, ME_ERR_EVAL,
                                                 "Moments reduction failed");
                        break;
                    }
                } else {
                    selected += exec_reduce_masked(job, values, count, &acc, &acc_init);
                }
                if (job->status == ME_SUCCESS) {
                    job->tiles++;
                }
            }
            if (job->status == ME_SUCCESS && !is_scan_op(plan->root_op)) {
                size_t out_off = job->scatter ?
                    output_offset(job->out_view, schedule->info.output_ndim,
                                  schedule->info.output_shape, g) :
                    job->out_view->offset + g * width;
                uint64_t stored = 0;
                unsigned char *out_ptr = job->writer ? (unsigned char *)&stored :
                    (unsigned char *)job->out_view->base + out_off;
                if (plan->info.has_where && !selected && !job->has_initial &&
                    (plan->root_op == B2ND_EXEC_MIN || plan->root_op == B2ND_EXEC_MAX)) {
                    job->status = exec_error(&job->error, ME_ERR_EVAL, "Empty extrema reduction");
                } else if (is_argextrema_op(plan->root_op)) {
                    if (!arg_state.initialized) {
                        job->status = exec_error(&job->error, ME_ERR_EVAL,
                                                 "Empty arg-extrema reduction");
                    } else {
                        memcpy(out_ptr, &arg_state.index, sizeof(arg_state.index));
                    }
                } else if (is_moments_op(plan->root_op)) {
                    if (!exec_store_moments(plan, plan->info.dtype, mom_state, out_ptr, &job->mean_divide_flags,
                                            &job->empty_statistic, &job->invalid_dof)) {
                        job->status = exec_error(&job->error, ME_ERR_EVAL,
                                                 "Moments finalization failed");
                    }
                } else {
                    if (pairwise) {
                        acc = exec_pairwise_finish(plan->info.dtype, &pw, job->has_initial,
                                                   job->initial_val, red_count > 0);
                    }
                    if (plan->root_op == B2ND_EXEC_MEAN) {
                        job->empty_statistic |= !selected;
                        acc = exec_mean_finish(plan->requested_dtype, acc, selected, &job->mean_divide_flags);
                    }
                    if (!me_reduce_store_scalar(plan->info.dtype, acc, out_ptr)) {
                        job->status = exec_error(&job->error, ME_ERR_EVAL,
                                                 "Execution scalar store failed");
                    }
                }
                if (job->writer && job->status == ME_SUCCESS) {
                    job->status = job->writer->write(job->writer->context, ordinal, 1,
                        (me_buffer){&stored, width}, &job->error);
                }
            }
        }
    } else {
        size_t domain_lanes = plan->info.reduction ? red_count : schedule->info.nitems;
        if (pairwise && me_pairwise_sum_init(&job->pw_partial, plan->info.dtype) != ME_PAIRWISE_SUM_SUCCESS) {
            job->status = exec_error(&job->error, ME_ERR_EVAL, "Cannot initialize pairwise sum");
        }
        for (size_t t = job->start; t < job->end && job->status == ME_SUCCESS; t++) {
            size_t pos = t * tile_items;
            size_t count = domain_lanes - pos < tile_items ? domain_lanes - pos : tile_items;
            void *direct_out = (!plan->info.reduction && !job->scatter) ?
                ((unsigned char *)job->out_view->base + job->out_view->offset + pos * width) : NULL;
            const void *values = NULL;
            exec_eval_tile(job, 0, pos, count, direct_out, &values);
            if (job->status != ME_SUCCESS) {
                break;
            }
            if (plan->info.reduction) {
                if (pairwise) {
                    if (exec_pairwise_masked(job, &job->pw_partial, values, count,
                                              &job->selected_partial) != ME_PAIRWISE_SUM_SUCCESS) {
                        job->status = exec_error(&job->error, ME_ERR_EVAL, "Pairwise sum update failed");
                        break;
                    }
                } else if (is_argextrema_op(plan->root_op)) {
                    if (!exec_arg_masked(job, values, count, pos, &job->selected_partial, &job->arg_partial)) {
                        job->status = exec_error(&job->error, ME_ERR_EVAL,
                                                 "Arg-extrema reduction failed");
                        break;
                    }
                } else if (is_moments_op(plan->root_op)) {
                    if (!exec_moments_masked(job, values, count, job->moments_partial)) {
                        job->status = exec_error(&job->error, ME_ERR_EVAL,
                                                 "Moments reduction failed");
                        break;
                    }
                } else {
                    job->selected_partial += exec_reduce_masked(job, values, count, &job->partial, &job->has_init_state);
                }
            }
            if (job->status == ME_SUCCESS) {
                job->tiles++;
            }
        }
        if (job->status == ME_SUCCESS && pairwise && !job->pw_defer_finish) {
            job->partial = exec_pairwise_finish(plan->info.dtype, &job->pw_partial, job->has_initial,
                                                job->initial_val, domain_lanes > 0);
        }
    }
    if (scoped) {
        me_status restored = me_fp_scope_end(&scope, job->status == ME_SUCCESS ? &job->error : NULL);
        job->fp.flags |= reducer_fp.flags;
        job->fp.supported = job->fp_seen ? job->fp.supported && reducer_fp.supported :
            reducer_fp.supported;
        job->fp_seen = true;
        if (job->status == ME_SUCCESS) {
            job->status = restored;
        }
    }
}

static void exec_run_job(void *data) {
    exec_job *job = data;
    job->entered = true;
    exec_run(job);
}

#if defined(B2ND_EXEC_LAUNCH_OVERRIDE)
#define exec_launch B2ND_EXEC_LAUNCH_OVERRIDE
#elif defined(BLOSC2_HAVE_MINIEXPR)
#define exec_launch b2nd_exec_launch_host
#else
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <pthread.h>
typedef struct {
    b2nd_exec_run_job run;
    void *data;
    pthread_t thread;
} exec_thread;
static void *exec_thread_main(void *argument) {
    exec_thread *thread = argument;
    thread->run(thread->data);
    return NULL;
}
#endif

/* Standalone numerical-owner fixture needs no codec library or host runtime. */
static me_status exec_launch(b2nd_exec_run_job run, size_t count, size_t stride,
                             void *data, me_error *error) {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    exec_thread *threads = calloc(count, sizeof(*threads));
    if (!threads) return exec_error(error, ME_ERR_OOM, "Cannot allocate execution jobs");
    size_t started = 0;
    for (; started < count; started++) {
        threads[started].run = run;
        threads[started].data = (unsigned char *)data + started * stride;
        if (pthread_create(&threads[started].thread, NULL, exec_thread_main, &threads[started]) != 0) break;
    }
    for (size_t i = 0; i < started; i++) pthread_join(threads[i].thread, NULL);
    free(threads);
    return started == count ? ME_SUCCESS :
        exec_error(error, ME_ERR_UNSUPPORTED, "Cannot start all execution jobs");
#else
    if (count != 1) return exec_error(error, ME_ERR_UNSUPPORTED, "Standalone parallel launch unavailable");
    (void)stride;
    run(data);
    return ME_SUCCESS;
#endif
}
#endif

static void exec_merge_init_fp(b2nd_exec_report *report, const exec_job *parts, size_t count,
                               bool init_fp_seen, me_fp_status init_fp) {
    if (!init_fp_seen) {
        return;
    }
    bool any_fp = false;
    for (size_t i = 0; i < count; i++) {
        any_fp |= parts[i].fp_seen || parts[i].fp_scoped;
    }
    report->fp.flags |= init_fp.flags;
    report->fp_observed = true;
    report->fp.supported = any_fp ? (report->fp.supported && init_fp.supported) : init_fp.supported;
}

/* Ordered combination: partials are merged by logical task ID, never by
 * completion order. Only order-independent reducers are partitioned. */
static void exec_combine(b2nd_exec_report *report, const exec_job *jobs, size_t ntasks) {
    bool seen = false;
    for (size_t i = 0; i < ntasks; i++) {
        report->tiles += jobs[i].tiles;
        report->map_calls += jobs[i].map_calls;
        report->interpreter_calls += jobs[i].interpreter_calls;
        report->jit_calls += jobs[i].jit_calls;
        report->direct_tiles += jobs[i].direct_tiles;
        report->gathered_bytes += jobs[i].gathered_bytes;
        report->scan_arithmetic_invalid |= (jobs[i].fp.flags & ME_FP_INVALID) != 0;
        report->complex_map_ops = jobs[i].schedule->plan->info.complex_map_ops;
        report->complex_map_flags |= jobs[i].complex_map_flags;
        for (uint64_t flags = jobs[i].complex_map_flags; flags; flags >>= 4) report->fp.flags |= flags & 15;
        report->scan_arithmetic_flags |= jobs[i].fp.flags;
        report->cast_flags |= jobs[i].cast_flags | (jobs[i].cast_invalid ? ME_FP_INVALID : 0);
        report->cast_invalid |= (report->cast_flags & ME_FP_INVALID) != 0;
        report->empty_statistic |= jobs[i].empty_statistic;
        report->invalid_dof |= jobs[i].invalid_dof;
        report->mean_divide_flags |= jobs[i].mean_divide_flags;
        report->fp.flags |= jobs[i].fp.flags | report->cast_flags | jobs[i].mean_divide_flags;
        if (jobs[i].fp_seen || jobs[i].fp_scoped) {
            report->fp_observed = true;
            report->fp.supported = seen ? report->fp.supported && jobs[i].fp.supported :
                jobs[i].fp.supported;
            seen = true;
        }
    }
}

static bool exec_parallel_pairwise(const b2nd_exec_schedule *schedule) {
    const b2nd_exec_plan *plan = schedule->plan;
    size_t tile = schedule->info.tile_items;
    size_t leaves = tile / ME_PAIRWISE_SUM_LEAF_ITEMS;
    return schedule->info.pairwise_sum && schedule->info.reduction_groups == 1 &&
        (!plan->cast_kernel || me_kernel_is_partitionable(plan->cast_kernel)) && !plan->info.has_where &&
        (plan->info.identity || (plan->kernel && me_kernel_is_partitionable(plan->kernel))) &&
        leaves && tile % ME_PAIRWISE_SUM_LEAF_ITEMS == 0 && (leaves & (leaves - 1)) == 0;
}

static bool b2nd_exec_schedule_groups_partitionable(const b2nd_exec_schedule *schedule) {
    if (!schedule) return false;
    const b2nd_exec_plan *plan = schedule->plan;
    return plan->info.reduction && schedule->info.reduction_groups > 1 && !plan->info.has_where &&
        (plan->info.identity || (plan->kernel && me_kernel_is_partitionable(plan->kernel))) &&
        (!plan->cast_kernel || me_kernel_is_partitionable(plan->cast_kernel));
}

size_t b2nd_exec_schedule_workers(const b2nd_exec_schedule *schedule, size_t requested, size_t items_per_worker) {
    if (requested <= 1) return requested;
    const b2nd_exec_plan_info *plan = &schedule->plan->info;
    if (schedule->info.pairwise_sum) {
        /* Preserve fixed leaves when an operand needs broadcast traversal. */
        for (size_t i = 0; i < plan->ninputs; i++) {
            if (!schedule->matches_shape[i]) return 1;
        }
    }
    if (!plan->partitionable && !b2nd_exec_schedule_groups_partitionable(schedule) &&
        !exec_parallel_pairwise(schedule)) return 1;
    if (!items_per_worker) return requested;
    size_t useful = schedule->info.nitems / items_per_worker;
    if (!useful) return 1;
    if (useful > 32) useful = 32;
    return requested < useful ? requested : useful;
}

bool b2nd_exec_scan_input_alias_safe(const b2nd_exec_schedule *schedule, size_t slot,
                                     const b2nd_exec_view *input,
                                     const b2nd_exec_output_view *output) {
    const b2nd_exec_plan *plan = schedule->plan;
    const b2nd_exec_input_meta *meta = &schedule->inputs[slot];
    if (!is_scan_op(plan->root_op) || plan->info.include_initial ||
        !schedule->matches_shape[slot] || meta->itemsize != plan->info.itemsize ||
        input->offset > UINTPTR_MAX - (uintptr_t)input->base ||
        output->offset > UINTPTR_MAX - (uintptr_t)output->base ||
        (uintptr_t)input->base + input->offset != (uintptr_t)output->base + output->offset) {
        return false;
    }
    /* A mapped tile consumes every input before writing these same logical positions. */
    if (!plan->info.has_axes) {
        return view_contiguous(input, meta) &&
            output_contiguous(output, schedule->info.output_ndim,
                              schedule->info.output_shape, plan->info.itemsize);
    }
    for (size_t a = 0; a < meta->ndim; a++) {
        if (meta->shape[a] > 1 && input->strides[a] != output->strides[a]) {
            return false;
        }
    }
    return true;
}

static me_status exec_plan_bindings(const b2nd_exec_schedule *schedule,
                                    const b2nd_exec_view *inputs,
                                    const bool *is_reader, size_t ninputs,
                                    const b2nd_exec_output_view *output,
                                    size_t max_gather_bytes,
                                    const b2nd_exec_jobs *jobs,
                                    bool direct[B2ND_EXEC_MAX_INPUTS],
                                    size_t gather_offsets[B2ND_EXEC_MAX_INPUTS],
                                    size_t *out_gather, size_t *out_mapped,
                                    bool *out_scatter, size_t *out_work_items,
                                    size_t *out_tasks, me_error *error,
                                    const bool *planned_inputs, bool planned_output,
                                    const b2nd_exec_writer *writer) {
    const b2nd_exec_plan *plan = schedule->plan;
    if (writer && (!writer->write || !plan->info.reduction ||
                   (schedule->info.output_ndim != 1 &&
                    (is_scan_op(plan->root_op) ? !writer->scan_span : !writer->group_at)))) {
        return exec_error(error, ME_ERR_UNSUPPORTED, "Unsupported ordered writer reduction");
    }
    if (schedule->partition.is_partition_schedule) {
        return exec_error(error, ME_ERR_INVALID_ARG,
                          "Partition schedules require partition execution");
    }
    size_t items = schedule->info.nitems;
    size_t width = plan->info.itemsize;
    size_t output_items = schedule->info.output_items;
    size_t output_bytes = output_items * width;
    if (!writer && !planned_output && !output_valid(output, schedule)) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution output extent, alignment or strides");
    }
    size_t per_job_gather = 0;
    size_t gather_alignment = 1;
    for (size_t i = 0; i < ninputs; i++) {
        bool planned = planned_inputs && planned_inputs[i];
        bool needed = !plan->info.identity || plan->mask_plan || i == plan->direct_slot ||
            (plan->info.has_where && i == plan->mask_slot);
        if (is_reader && is_reader[i]) {
            if (needed && items && schedule->info.tile_items) {
                size_t tile_bytes = schedule->info.tile_items * schedule->inputs[i].itemsize;
                size_t alignment = schedule->inputs[i].itemsize;
                if (!b2nd_exec_gather_reserve(&per_job_gather, &gather_offsets[i], tile_bytes, alignment)) {
                    return exec_error(error, ME_ERR_INVALID_ARG, "Execution gather buffer size overflow");
                }
                if (alignment > gather_alignment) gather_alignment = alignment;
            }
            continue;
        }
        if (!planned && complex_dtype(schedule->inputs[i].dtype) && !view_native(&inputs[i]))
            return exec_error(error, ME_ERR_UNSUPPORTED, "Complex views require native byte order");
        if (!planned && !view_valid(&inputs[i], &schedule->inputs[i])) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution input view or extent");
        }
        if (!planned && !planned_output &&
            inputs[i].capacity && output_bytes && output->capacity &&
            (uintptr_t)inputs[i].base < (uintptr_t)output->base + output->capacity &&
            (uintptr_t)output->base < (uintptr_t)inputs[i].base + inputs[i].capacity &&
            !b2nd_exec_scan_input_alias_safe(schedule, i, &inputs[i], output)) {
            return exec_error(error, ME_ERR_UNSUPPORTED, "Aliased execution output is not yet supported");
        }
        direct[i] = schedule->suffix_reduction && schedule->matches_shape[i] &&
            view_native(&inputs[i]) && view_contiguous(&inputs[i], &schedule->inputs[i]) &&
            (planned || !items ||
             ((uintptr_t)inputs[i].base + inputs[i].offset) % schedule->inputs[i].itemsize == 0);
        if (plan->info.has_where && i == plan->mask_slot) direct[i] = false;
        if (needed && !direct[i] && items && schedule->info.tile_items) {
            size_t tile_bytes = schedule->info.tile_items * schedule->inputs[i].itemsize;
            size_t alignment = schedule->inputs[i].itemsize;
            if (!b2nd_exec_gather_reserve(&per_job_gather, &gather_offsets[i], tile_bytes, alignment)) {
                return exec_error(error, ME_ERR_INVALID_ARG, "Execution gather buffer size overflow");
            }
            if (alignment > gather_alignment) gather_alignment = alignment;
        }
    }
    size_t ignored_offset;
    if (!b2nd_exec_gather_reserve(&per_job_gather, &ignored_offset, 0, gather_alignment) ||
        per_job_gather > max_gather_bytes) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Execution gather buffer budget exceeded");
    }
    bool scatter = !writer && !planned_output && !output_contiguous(output, schedule->info.output_ndim,
                                      schedule->info.output_shape, width);
    bool all_fortran = false;
    if (!plan->info.reduction && !plan->info.has_where && !planned_output && items &&
        schedule->info.ndim > 1 && scatter &&
        strides_fortran_contiguous(output->strides, schedule->info.output_ndim,
                                   schedule->info.output_shape, width)) {
        all_fortran = true;
        for (size_t i = 0; i < ninputs; i++) {
            bool needed = !plan->info.identity || i == plan->direct_slot;
            if (!needed) {
                continue;
            }
            if ((is_reader && is_reader[i]) || (planned_inputs && planned_inputs[i]) ||
                !schedule->matches_shape[i] || !view_native(&inputs[i]) ||
                !strides_fortran_contiguous(inputs[i].strides, schedule->inputs[i].ndim,
                                            schedule->inputs[i].shape,
                                            schedule->inputs[i].itemsize) ||
                ((uintptr_t)inputs[i].base + inputs[i].offset) % schedule->inputs[i].itemsize != 0) {
                all_fortran = false;
                break;
            }
        }
        if (all_fortran) {
            for (size_t i = 0; i < ninputs; i++) {
                direct[i] = true;
            }
            scatter = false;
            per_job_gather = 0;
        }
    }
    size_t per_job_mapped = all_fortran && !plan->info.ncomplex_steps ? 0 : schedule->info.mapped_bytes;
    if (writer && is_scan_op(plan->root_op)) {
        if (schedule->info.tile_items > SIZE_MAX / width) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Execution writer tile size overflow");
        }
        size_t writer_bytes = schedule->info.tile_items * width;
        if (!plan->info.identity && width > plan->info.map_itemsize) {
            if (per_job_mapped > SIZE_MAX - writer_bytes) return ME_ERR_INVALID_ARG;
            writer_bytes += per_job_mapped;
        }
        if (writer_bytes > per_job_mapped) per_job_mapped = writer_bytes;
        if (per_job_mapped > schedule->max_mapped_bytes) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Execution writer tile budget exceeded");
        }
    }
    if (!plan->info.reduction && scatter && !plan->info.identity && !plan->info.ncomplex_steps && items) {
        per_job_mapped = schedule->info.tile_items * width;
        if (per_job_mapped > schedule->max_mapped_bytes) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Execution mapped tile budget exceeded");
        }
    }
    if (out_gather) *out_gather = per_job_gather;
    size_t groups = schedule->info.reduction_groups;
    size_t red_count = schedule->info.reduction_lanes;
    size_t work_items = (plan->info.reduction && (groups > 1 || is_scan_op(plan->root_op) || whole_groups(plan))) ? groups :
        ((plan->info.reduction && !groups) ? 0 :
         (schedule->info.tile_items ?
          ((plan->info.reduction ? red_count : items) + schedule->info.tile_items - 1) /
          schedule->info.tile_items : 0));
    size_t ntasks = writer ? 1 : jobs ? jobs->workers : 1;
    if (ntasks > B2ND_EXEC_MAX_TASKS) {
        ntasks = B2ND_EXEC_MAX_TASKS;
    }
    if (ntasks > work_items) {
        ntasks = work_items ? work_items : 1;
    }
    bool parallel_pairwise = exec_parallel_pairwise(schedule);
    /* Each group retains its serial arithmetic order on an independent job. */
    bool parallel_groups = b2nd_exec_schedule_groups_partitionable(schedule);
    if (ntasks > 1 && !parallel_groups &&
        ((plan->info.reducer == ME_REDUCTION_SUM && !parallel_pairwise && !integer_sum(plan)) ||
         plan->info.reducer == ME_REDUCTION_PROD)) {
        /* Partitioning would redefine strict serial leaves/combine order. */
        return exec_error(error, ME_ERR_UNSUPPORTED,
                          "Ordered reductions require serial execution");
    }
    if (ntasks > 1 && !plan->info.partitionable && !parallel_pairwise && !parallel_groups) {
        return exec_error(error, ME_ERR_UNSUPPORTED,
                          "Execution plan is not proven partitionable");
    }
    if (per_job_mapped > SIZE_MAX - per_job_gather) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Aggregate worker scratch size overflow");
    }
    size_t per_job_total = per_job_mapped + per_job_gather;
    if (jobs && per_job_total) {
        /* Cap the job count to the aggregate budget; a budget that cannot hold
         * even one job is a rejected request, not a silent serial fallback. */
        size_t fit = jobs->max_worker_scratch / per_job_total;
        if (!fit) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Aggregate worker scratch budget exceeded");
        }
        if (ntasks > fit) {
            ntasks = fit;
        }
    }
    if (ntasks > 1 && parallel_pairwise && work_items > 1) {
        /* Align after all budget caps. Recomputing a larger power-of-two step
         * with too many tasks can put a boundary past the last tile. */
        size_t target = (work_items + ntasks - 1) / ntasks;
        size_t step = 1;
        while (step < target && step <= (SIZE_MAX >> 1)) {
            step <<= 1;
        }
        ntasks = (work_items + step - 1) / step;
    }
#ifdef _WIN32
    ntasks = 1;
#endif
    *out_gather = per_job_gather;
    *out_mapped = per_job_mapped;
    *out_scatter = scatter;
    *out_work_items = work_items;
    *out_tasks = ntasks;
    return ME_SUCCESS;
}

static me_status exec_execute_into(const b2nd_exec_schedule *schedule,
                                  const b2nd_exec_view *inputs, size_t ninputs,
                                  const b2nd_exec_output_view *output,
                                  unsigned raise_mask, size_t max_gather_bytes,
                                  const b2nd_exec_jobs *jobs, b2nd_exec_report *report,
                                  me_error *error, const b2nd_exec_reader *readers,
                                  size_t reader_stride, size_t reader_tasks,
                                  const b2nd_exec_writer *writer) {
    if (report) {
        *report = (b2nd_exec_report){0};
    }
    if (error) {
        *error = (me_error){0};
    }
    if (!schedule || !inputs || !output || !report || ninputs != schedule->plan->info.ninputs ||
        (raise_mask & ~(ME_FP_INVALID | ME_FP_DIVIDE | ME_FP_OVERFLOW | ME_FP_UNDERFLOW)) ||
        (jobs && (jobs->struct_size != sizeof(*jobs) || !jobs->workers))) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution bindings or FP mask");
    }
    const b2nd_exec_plan *plan = schedule->plan;
    bool is_reader_buf[B2ND_EXEC_MAX_INPUTS] = {0};
    const bool *is_reader = NULL;
    if (readers) {
        for (size_t i = 0; i < ninputs; i++) {
            is_reader_buf[i] = readers[i].read != NULL;
        }
        is_reader = is_reader_buf;
    }
    bool direct[B2ND_EXEC_MAX_INPUTS] = {0};
    size_t gather_offsets[B2ND_EXEC_MAX_INPUTS] = {0};
    size_t per_job_gather = 0, per_job_mapped = 0, work_items = 0, ntasks = 0;
    bool scatter = false;
    me_status bind_status = exec_plan_bindings(
        schedule, inputs, is_reader, ninputs, output, max_gather_bytes, jobs,
        direct, gather_offsets, &per_job_gather, &per_job_mapped, &scatter,
        &work_items, &ntasks, error, NULL, false, writer);
    if (bind_status != ME_SUCCESS) {
        return bind_status;
    }
    if (readers && ntasks > 1 && (reader_tasks < ntasks || reader_stride < ninputs)) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution storage task bindings");
    }
    size_t items = schedule->info.nitems;
    size_t width = plan->info.itemsize;
    size_t groups = schedule->info.reduction_groups;
    size_t worker_bytes = (per_job_mapped + per_job_gather) ?
        (per_job_mapped + per_job_gather) * ntasks : 0;
    uint64_t identity_val = 0;
    if (plan->info.reduction &&
        (plan->info.reducer == ME_REDUCTION_SUM || plan->info.reducer == ME_REDUCTION_PROD ||
         plan->info.reducer == ME_REDUCTION_ANY || plan->info.reducer == ME_REDUCTION_ALL)) {
        me_reduce_identity(plan->info.reducer, plan->info.dtype, &identity_val);
    }
    uint64_t initial_val = identity_val;
    me_fp_status init_fp = {0};
    bool init_fp_seen = false;
    if (plan->info.has_initial) {
        if (plan->initial_kernel) {
            uint64_t init_buf[2] = {0};
            me_block init_block = ME_BLOCK_INITIALIZER;
            init_block.nitems = 1;
            me_run_options init_opts = ME_RUN_OPTIONS_INITIALIZER;
            init_opts.fp_status = &init_fp;
            me_status init_status = me_eval_block(
                plan->initial_kernel, NULL, 0,
                (me_mut_buffer){init_buf, width}, &init_block, &init_opts, error);
            init_fp_seen = true;
            if (init_status != ME_SUCCESS) {
                report->fp = init_fp;
                return init_status;
            }
            if (!load_scalar_u64(plan->info.dtype, init_buf, &initial_val)) {
                return exec_error(error, ME_ERR_EVAL, "Cannot decode converted initial scalar");
            }
        } else {
            initial_val = plan->initial_value;
        }
    }
    size_t mapped_bytes = per_job_mapped ? per_job_mapped * ntasks : 0;
    size_t gather_bytes = per_job_gather ? per_job_gather * ntasks : 0;
    unsigned char *mapped = mapped_bytes ? malloc(mapped_bytes) : NULL;
    unsigned char *gather = gather_bytes ? malloc(gather_bytes) : NULL;
    exec_job *parts = calloc(ntasks, sizeof(*parts));
    if (!parts || (mapped_bytes && !mapped) || (gather_bytes && !gather)) {
        free(mapped);
        free(gather);
        free(parts);
        return exec_error(error, ME_ERR_OOM, "Cannot allocate execution jobs");
    }
    bool single_group_acc = plan->info.reduction && !is_scan_op(plan->root_op) && groups == 1 && ntasks == 1;
    bool parallel_pw = ntasks > 1 && schedule->info.pairwise_sum && groups == 1;
    size_t grain = 1, units = work_items;
    if (parallel_pw) {
        size_t target = (work_items + ntasks - 1) / ntasks;
        size_t step = 1;
        while (step < target && step <= (SIZE_MAX >> 1)) {
            step <<= 1;
        }
        grain = step;
        units = (work_items + step - 1) / step;
    } else if (ntasks > 1 && ninputs == 1 && readers && readers[0].partition_items &&
        (!plan->info.reduction || groups == 1) && schedule->info.tile_items &&
        readers[0].partition_items % schedule->info.tile_items == 0) {
        /* For an admitted parallel linear scan, keep chunks within one task when
         * their boundaries coincide with logical tiles. This avoids duplicate
         * boundary decodes without changing tile evaluation/reduction order.
         * Ignore the hint if it would leave any admitted task empty. */
        size_t hint = readers[0].partition_items / schedule->info.tile_items;
        size_t chunks = work_items ? 1 + (work_items - 1) / hint : 0;
        if (chunks >= ntasks) {
            grain = hint;
            units = chunks;
        }
    }
    size_t per_task = units / ntasks, extra = units % ntasks, cursor = 0;
    for (size_t i = 0; i < ntasks; i++) {
        size_t count = per_task + (i < extra ? 1 : 0);
        const b2nd_exec_reader *task_readers = readers ?
            (readers + (reader_stride ? i * reader_stride : 0)) : NULL;
        parts[i] = (exec_job){
            .schedule = schedule, .views = inputs, .direct = direct, .ninputs = ninputs,
            .out_view = output, .scatter = scatter, .raise_mask = raise_mask,
            .mapped = mapped ? mapped + i * per_job_mapped : NULL,
            .start = cursor * grain,
            .end = i + 1 == ntasks ? work_items : (cursor + count) * grain,
            .has_initial = plan->info.has_initial, .initial_val = initial_val,
            .has_init_state = single_group_acc && (plan->info.has_initial ||
                (plan->info.reducer != ME_REDUCTION_MIN && plan->info.reducer != ME_REDUCTION_MAX)),
            .partial = single_group_acc ? initial_val : identity_val,
            .status = ME_SUCCESS, .readers = task_readers, .pw_defer_finish = parallel_pw,
            .writer = writer
        };
        if (gather) {
            unsigned char *base = gather + i * per_job_gather;
            for (size_t s = 0; s < ninputs; s++) {
                bool needed = !plan->info.identity || plan->mask_plan || s == plan->direct_slot ||
                    (plan->info.has_where && s == plan->mask_slot);
                if (needed && !direct[s] && items && schedule->info.tile_items) {
                    parts[i].gather_slots[s] = base + gather_offsets[s];
                }
            }
        }
        cursor += count;
    }
    me_status status = ME_SUCCESS;
    if (ntasks > 1) {
        status = exec_launch(exec_run_job, ntasks, sizeof(*parts), parts, error);
    } else {
        exec_run_job(&parts[0]);
    }
    exec_combine(report, parts, ntasks);
    exec_merge_init_fp(report, parts, ntasks, init_fp_seen, init_fp);
    for (size_t i = 0; i < ntasks; i++) report->tasks += parts[i].entered;
    if (status == ME_SUCCESS && report->tasks != ntasks) {
        status = exec_error(error, ME_ERR_UNSUPPORTED, "Execution launcher did not run all jobs");
    }
    report->worker_bytes = worker_bytes;
    report->mapped_bytes = per_job_mapped;
    report->gather_bytes = per_job_gather;
    for (size_t i = 0; i < ntasks; i++) {
        if (parts[i].status != ME_SUCCESS) {
            if (status == ME_SUCCESS) {
                if (error) {
                    *error = parts[i].error;
                }
                status = parts[i].status;
            }
        }
    }
    if (status == ME_SUCCESS && plan->info.reduction && !whole_groups(plan) && !is_scan_op(plan->root_op) && groups == 1) {
        uint64_t result = initial_val;
        me_argextrema_state arg_acc = {0};
        double mom_acc[4] = {0};
        if (ntasks == 1) {
            if (parts[0].tiles) {
                result = parts[0].partial;
                arg_acc = parts[0].arg_partial;
                memcpy(mom_acc, parts[0].moments_partial, sizeof(mom_acc));
            }
        } else {
            bool floating_extrema =
                schedule->info.pairwise_sum ||
                is_moments_op(plan->root_op) ||
                ((plan->info.reducer == ME_REDUCTION_MIN || plan->info.reducer == ME_REDUCTION_MAX ||
                  is_argextrema_op(plan->root_op)) &&
                 (plan->info.map_dtype == ME_FLOAT32 || plan->info.map_dtype == ME_FLOAT64));
            bool scoped = floating_extrema || raise_mask != 0;
            me_fp_scope combine_scope;
            me_fp_status combine_fp = {0};
            if (scoped) {
                status = me_fp_scope_begin(&combine_scope, &combine_fp, error);
                if (status == ME_SUCCESS && raise_mask && !combine_fp.supported) {
                    me_fp_scope_end(&combine_scope, NULL);
                    status = exec_error(error, ME_ERR_UNSUPPORTED,
                                        "Floating exception reporting is unavailable");
                }
            }
            if (status == ME_SUCCESS && schedule->info.pairwise_sum) {
                me_pairwise_sum_state pw_acc;
                if (me_pairwise_sum_init(&pw_acc, plan->info.dtype) != ME_PAIRWISE_SUM_SUCCESS) {
                    status = exec_error(error, ME_ERR_EVAL, "Cannot initialize pairwise sum combine");
                }
                bool any_tiles = false;
                for (size_t i = 0; status == ME_SUCCESS && i < ntasks; i++) {
                    if (!parts[i].tiles) continue;
                    any_tiles = true;
                    if (me_pairwise_sum_merge(&pw_acc, &parts[i].pw_partial) != ME_PAIRWISE_SUM_SUCCESS) {
                        status = exec_error(error, ME_ERR_EVAL, "Pairwise sum combination failed");
                        break;
                    }
                }
                if (status == ME_SUCCESS) {
                    result = exec_pairwise_finish(plan->info.dtype, &pw_acc, plan->info.has_initial,
                                                  initial_val, any_tiles);
                }
            } else if (status == ME_SUCCESS) {
                bool initialized = plan->info.has_initial;
                for (size_t i = 0; i < ntasks; i++) {
                    if (!parts[i].tiles) {
                        continue; /* An empty domain contributes no value, not an identity. */
                    }
                    if (is_argextrema_op(plan->root_op)) {
                        if (!me_argextrema_merge(plan->info.map_dtype, &arg_acc,
                                                 parts[i].arg_partial.value,
                                                 parts[i].arg_partial.index,
                                                 plan->root_op == B2ND_EXEC_ARGMIN)) {
                            status = exec_error(error, ME_ERR_EVAL,
                                                "Arg-extrema combination failed");
                            break;
                        }
                    } else if (is_moments_op(plan->root_op)) {
                        if (!me_moments_merge(mom_acc, parts[i].moments_partial)) {
                            status = exec_error(error, ME_ERR_EVAL,
                                                "Moments combination failed");
                            break;
                        }
                    } else if (!exec_combine_partial(plan->info.reducer,
                                                     plan->root_op == B2ND_EXEC_MEAN ? plan->requested_dtype : plan->info.dtype,
                                                     &result, parts[i].partial, initialized)) {
                        status = exec_error(error, ME_ERR_EVAL,
                                            "Execution reduction combination failed");
                        break;
                    }
                    initialized = true;
                }
            }
            if (scoped && status != ME_ERR_UNSUPPORTED) {
                me_status restored = me_fp_scope_end(&combine_scope,
                                                     status == ME_SUCCESS ? error : NULL);
                report->fp.flags |= combine_fp.flags;
                report->fp_observed = true;
                report->fp.supported = report->fp.supported && combine_fp.supported;
                if (status == ME_SUCCESS) {
                    status = restored;
                }
            }
        }
        if (status == ME_SUCCESS && (report->fp.flags & raise_mask)) {
            status = exec_error(error, ME_ERR_EVAL, "Execution raised floating-point status");
        }
        if (status == ME_SUCCESS) {
            uint64_t stored = 0;
            unsigned char *out_ptr = writer ? (unsigned char *)&stored :
                (unsigned char *)output->base + output->offset;
            bool all_axes = true;
            for (size_t a = 0; a < schedule->info.ndim; a++) {
                if (!schedule->reduced_axis[a]) all_axes = false;
            }
            bool empty_statistic = plan->info.has_where && all_axes &&
                ((plan->root_op == B2ND_EXEC_MEAN && !parts[0].selected_partial) ||
                 (is_moments_op(plan->root_op) && !mom_acc[0]));
            if (empty_statistic && !plan->array_statistics) {
                status = exec_error(error, ME_ERR_EVAL, "mean of an empty array is not defined");
            } else if (plan->info.has_where && !plan->info.has_initial && !parts[0].selected_partial &&
                       (plan->root_op == B2ND_EXEC_MIN || plan->root_op == B2ND_EXEC_MAX)) {
                status = exec_error(error, ME_ERR_EVAL, "Empty extrema reduction");
            } else if (is_argextrema_op(plan->root_op)) {
                if (!arg_acc.initialized) {
                    status = exec_error(error, ME_ERR_EVAL, "Empty arg-extrema reduction");
                } else {
                    memcpy(out_ptr, &arg_acc.index, sizeof(arg_acc.index));
                }
            } else if (is_moments_op(plan->root_op)) {
                if (!exec_store_moments(plan, plan->info.dtype, mom_acc, out_ptr, &report->mean_divide_flags,
                                        &report->empty_statistic, &report->invalid_dof)) {
                    status = exec_error(error, ME_ERR_EVAL, "Moments finalization failed");
                }
            } else {
                if (plan->root_op == B2ND_EXEC_MEAN) {
                    size_t count = plan->info.has_where ? parts[0].selected_partial : schedule->info.reduction_lanes;
                    report->empty_statistic |= !count;
                    result = exec_mean_finish(plan->requested_dtype, result, count, &report->mean_divide_flags);
                    report->fp.flags |= report->mean_divide_flags;
                }
                if (report->fp.flags & raise_mask) {
                    status = exec_error(error, ME_ERR_EVAL, "Execution raised floating-point status");
                } else if (!me_reduce_store_scalar(plan->info.dtype, result, out_ptr)) {
                    status = exec_error(error, ME_ERR_EVAL, "Execution scalar store failed");
                }
            }
            report->fp.flags |= report->mean_divide_flags;
            if (status == ME_SUCCESS && (report->fp.flags & raise_mask))
                status = exec_error(error, ME_ERR_EVAL, "Execution raised floating-point status");
            if (writer && status == ME_SUCCESS) {
                status = writer->write(writer->context, 0, 1,
                    (me_buffer){&stored, width}, error);
            }
        }
    } else if (status == ME_SUCCESS && (report->fp.flags & raise_mask)) {
        status = exec_error(error, ME_ERR_EVAL, "Execution raised floating-point status");
    }
    free(mapped);
    free(gather);
    free(parts);
    return status;
}

me_status b2nd_exec_execute_into(const b2nd_exec_schedule *schedule,
                                 const b2nd_exec_view *inputs, size_t ninputs,
                                 const b2nd_exec_output_view *output,
                                 unsigned raise_mask, size_t max_gather_bytes,
                                 const b2nd_exec_jobs *jobs, b2nd_exec_report *report,
                                 me_error *error) {
    return exec_execute_into(schedule, inputs, ninputs, output, raise_mask,
                             max_gather_bytes, jobs, report, error, NULL, 0, 0, NULL);
}

me_status b2nd_exec_schedule_input(const b2nd_exec_schedule *schedule, size_t slot,
                                  b2nd_exec_input_meta *out) {
    if (!schedule || !out || slot >= schedule->plan->info.ninputs) return ME_ERR_INVALID_ARG;
    *out = schedule->inputs[slot];
    return ME_SUCCESS;
}

void b2nd_exec_schedule_layout(const b2nd_exec_schedule *schedule, size_t slot,
                               bool *matches_shape_out, bool *suffix_reduction_out,
                               bool reduced_axis_out[B2ND_EXEC_MAX_RANK]) {
    if (!schedule) return;
    if (matches_shape_out) {
        *matches_shape_out = slot < schedule->plan->info.ninputs ? schedule->matches_shape[slot] : false;
    }
    if (suffix_reduction_out) {
        *suffix_reduction_out = schedule->suffix_reduction;
    }
    if (reduced_axis_out) {
        memcpy(reduced_axis_out, schedule->reduced_axis, sizeof(schedule->reduced_axis));
    }
}

void b2nd_exec_set_complex_contraction(b2nd_exec_schedule *schedule, unsigned contraction) {
    schedule->complex_contraction = contraction & 15;
    schedule->map_contraction = contraction >> 4;
}

const me_kernel *b2nd_exec_schedule_kernel(const b2nd_exec_schedule *schedule,
                                           b2nd_exec_plan_info *plan_out,
                                           b2nd_exec_schedule_info *sched_out,
                                           uint32_t *direct_slot_out) {
    if (!schedule || !schedule->plan) return NULL;
    if (plan_out) *plan_out = schedule->plan->info;
    if (sched_out) *sched_out = schedule->info;
    if (direct_slot_out) *direct_slot_out = schedule->plan->direct_slot;
    return schedule->plan->kernel;
}

me_status b2nd_exec_schedule_partitions(const b2nd_exec_schedule *schedule,
                                        b2nd_exec_partition_layout *out) {
    if (!schedule || !out) {
        return ME_ERR_INVALID_ARG;
    }
    *out = schedule->partition;
    return ME_SUCCESS;
}

me_status b2nd_exec_validate_view(const b2nd_exec_schedule *schedule, size_t slot,
                                   const b2nd_exec_view *view, me_error *error) {
    if (!schedule || !schedule->plan || slot >= schedule->plan->info.ninputs) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution view slot");
    }
    if (!view_valid(view, &schedule->inputs[slot])) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution input view or extent");
    }
    if (!view_native(view) && !numeric_width(schedule->inputs[slot].dtype)) {
        return exec_error(error, ME_ERR_UNSUPPORTED,
                          "Non-native byte order is unsupported for non-real dtypes");
    }
    return ME_SUCCESS;
}

bool b2nd_exec_view_is_direct(const b2nd_exec_schedule *schedule, size_t slot,
                              const b2nd_exec_view *view) {
    if (!schedule || !schedule->plan || slot >= schedule->plan->info.ninputs || !view) {
        return false;
    }
    const b2nd_exec_input_meta *m = &schedule->inputs[slot];
    return schedule->suffix_reduction && schedule->matches_shape[slot] &&
        view_native(view) && view_contiguous(view, m) &&
        (!schedule->info.nitems ||
         ((uintptr_t)view->base + view->offset) % m->itemsize == 0);
}

void b2nd_exec_gather_span(const b2nd_exec_schedule *schedule, size_t slot,
                           const b2nd_exec_view *view, size_t group,
                           size_t pos, size_t count, unsigned char *dst) {
    view_gather_tile(schedule, slot, view, group, pos, count, dst);
}

void b2nd_exec_gather_box(const b2nd_exec_schedule *schedule, size_t slot,
                          const b2nd_exec_view *view, const size_t *origin,
                          const size_t *extent, unsigned char *dst) {
    const b2nd_exec_input_meta *meta = &schedule->inputs[slot];
    size_t ndim = schedule->info.ndim;
    size_t width = meta->itemsize;
    size_t shift = ndim - meta->ndim;
    size_t nitems = 1;
    for (size_t d = 0; d < ndim; d++) {
        nitems *= extent[d];
    }
    if (!nitems) return;
    size_t coords[B2ND_EXEC_MAX_RANK] = {0};
    for (size_t lane = 0; lane < nitems; lane++) {
        size_t offset = view->offset;
        for (size_t a = 0; a < meta->ndim; a++) {
            if (meta->shape[a] != 1) {
                view_add(offset, view->strides[a],
                         (uint64_t)(origin[shift + a] + coords[shift + a]), &offset);
            }
        }
        view_load(view, offset, dst + lane * width, width);
        if (lane + 1 < nitems) {
            for (size_t d = ndim; d-- > 0;) {
                if (++coords[d] < extent[d]) {
                    break;
                }
                coords[d] = 0;
            }
        }
    }
}

static b2nd_exec_output_view contiguous_output_view(const b2nd_exec_schedule *schedule,
                                                    me_mut_buffer output) {
    b2nd_exec_output_view out = {sizeof(out), output.data, output.capacity, 0, {0}};
    size_t stride = schedule->plan->info.itemsize;
    for (size_t a = schedule->info.output_ndim; a-- > 0;) {
        out.strides[a] = (int64_t)stride;
        stride *= (size_t)schedule->info.output_shape[a];
    }
    return out;
}

me_status b2nd_exec_plan_stage_readers_into(const b2nd_exec_schedule *schedule,
                                            const b2nd_exec_view *views,
                                            const bool *is_reader, size_t ninputs,
                                            const b2nd_exec_output_view *output,
                                            size_t max_gather_bytes,
                                            const b2nd_exec_jobs *jobs,
                                            size_t *out_tasks, me_error *error,
                                            const bool *planned_inputs, bool planned_output) {
    if (error) {
        *error = (me_error){0};
    }
    if (!schedule || !views || !is_reader || !output || !out_tasks ||
        ninputs != schedule->plan->info.ninputs ||
        (jobs && (jobs->struct_size != sizeof(*jobs) || !jobs->workers))) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid storage execution bindings");
    }
    bool direct[B2ND_EXEC_MAX_INPUTS] = {0};
    size_t gather_offsets[B2ND_EXEC_MAX_INPUTS] = {0};
    size_t gather = 0, mapped = 0, work_items = 0;
    bool scatter = false;
    return exec_plan_bindings(schedule, views, is_reader, ninputs, output,
                              max_gather_bytes, jobs, direct, gather_offsets,
                              &gather, &mapped, &scatter, &work_items,
                              out_tasks, error, planned_inputs, planned_output, NULL);
}

me_status b2nd_exec_plan_stage_readers(const b2nd_exec_schedule *schedule,
                                 const b2nd_exec_view *views,
                                 const bool *is_reader, size_t ninputs,
                                 me_mut_buffer output, size_t max_gather_bytes,
                                 const b2nd_exec_jobs *jobs,
                                 size_t *out_tasks, me_error *error,
                                 const bool *planned_inputs, bool planned_output) {
    if (!schedule) {
        if (error) *error = (me_error){0};
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid storage execution bindings");
    }
    b2nd_exec_output_view out = contiguous_output_view(schedule, output);
    return b2nd_exec_plan_stage_readers_into(schedule, views, is_reader, ninputs, &out,
                                             max_gather_bytes, jobs, out_tasks, error,
                                             planned_inputs, planned_output);
}

me_status b2nd_exec_plan_readers(const b2nd_exec_schedule *schedule,
                                 const b2nd_exec_view *views,
                                 const bool *is_reader, size_t ninputs,
                                 me_mut_buffer output, size_t max_gather_bytes,
                                 const b2nd_exec_jobs *jobs,
                                 size_t *out_tasks, me_error *error) {
    return b2nd_exec_plan_stage_readers(schedule, views, is_reader, ninputs, output,
                                        max_gather_bytes, jobs, out_tasks, error, NULL, false);
}

me_status b2nd_exec_plan_input(const b2nd_exec_plan *plan, size_t slot,
                               b2nd_exec_input_meta *out) {
    if (!plan || !out || slot >= plan->info.ninputs) return ME_ERR_INVALID_ARG;
    *out = plan->inputs[slot];
    return ME_SUCCESS;
}
me_status b2nd_exec_execute_readers_into_ex(const b2nd_exec_schedule *schedule,
                                      const b2nd_exec_view *views,
                                      const b2nd_exec_reader *readers,
                                      size_t reader_stride, size_t reader_tasks,
                                      size_t ninputs, const b2nd_exec_output_view *output,
                                      unsigned raise_mask, size_t max_gather_bytes,
                                      const b2nd_exec_jobs *jobs,
                                      b2nd_exec_report *report, me_error *error) {
    if (!schedule || !views || !readers || !output) {
        if (report) *report = (b2nd_exec_report){0};
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid storage reader bindings");
    }
    return exec_execute_into(schedule, views, ninputs, output, raise_mask,
                             max_gather_bytes, jobs, report, error,
                             readers, reader_stride, reader_tasks, NULL);
}

me_status b2nd_exec_execute_writer(const b2nd_exec_schedule *schedule,
                                   const b2nd_exec_view *views,
                                   const b2nd_exec_reader *readers, size_t ninputs,
                                   const b2nd_exec_writer *writer,
                                   unsigned raise_mask, size_t max_gather_bytes,
                                   const b2nd_exec_jobs *jobs,
                                   b2nd_exec_report *report, me_error *error) {
    b2nd_exec_output_view unused = {.struct_size = sizeof(unused)};
    if (!writer) return exec_error(error, ME_ERR_INVALID_ARG, "Missing output writer");
    return exec_execute_into(schedule, views, ninputs, &unused, raise_mask,
        max_gather_bytes, jobs, report, error, readers, 0, 1, writer);
}

me_status b2nd_exec_validate_output_view(const b2nd_exec_schedule *schedule,
                                          const b2nd_exec_output_view *output, me_error *error) {
    if (!schedule || !output_valid(output, schedule)) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution output extent, alignment or strides");
    }
    return ME_SUCCESS;
}

me_status b2nd_exec_execute_readers_ex(const b2nd_exec_schedule *schedule,
                                      const b2nd_exec_view *views,
                                      const b2nd_exec_reader *readers,
                                      size_t reader_stride, size_t reader_tasks,
                                      size_t ninputs, me_mut_buffer output,
                                      unsigned raise_mask, size_t max_gather_bytes,
                                      const b2nd_exec_jobs *jobs,
                                      b2nd_exec_report *report, me_error *error) {
    if (!schedule || !views || !readers) {
        if (report) *report = (b2nd_exec_report){0};
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid storage reader bindings");
    }
    b2nd_exec_output_view out = contiguous_output_view(schedule, output);
    return exec_execute_into(schedule, views, ninputs, &out, raise_mask,
                             max_gather_bytes, jobs, report, error,
                             readers, reader_stride, reader_tasks, NULL);
}

me_status b2nd_exec_execute_readers_into(const b2nd_exec_schedule *schedule,
                                        const b2nd_exec_view *views,
                                        const b2nd_exec_reader *readers, size_t ninputs,
                                        const b2nd_exec_output_view *output,
                                        unsigned raise_mask, size_t max_gather_bytes,
                                        b2nd_exec_report *report, me_error *error) {
    if (!schedule || !views || !readers || !output) {
        if (report) *report = (b2nd_exec_report){0};
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid storage reader bindings");
    }
    return exec_execute_into(schedule, views, ninputs, output, raise_mask,
                             max_gather_bytes, NULL, report, error, readers, 0, 1, NULL);
}

me_status b2nd_exec_execute_readers(const b2nd_exec_schedule *schedule,
                                   const b2nd_exec_view *views,
                                   const b2nd_exec_reader *readers, size_t ninputs,
                                   me_mut_buffer output, unsigned raise_mask,
                                   size_t max_gather_bytes, b2nd_exec_report *report,
                                   me_error *error) {
    return b2nd_exec_execute_readers_ex(schedule, views, readers, ninputs, 1,
                                        ninputs, output, raise_mask,
                                        max_gather_bytes, NULL, report, error);
}

me_status b2nd_exec_execute_views(const b2nd_exec_schedule *schedule,
                                  const b2nd_exec_view *inputs, size_t ninputs,
                                  me_mut_buffer output, unsigned raise_mask,
                                  size_t max_gather_bytes,
                                  const b2nd_exec_jobs *jobs, b2nd_exec_report *report,
                                  me_error *error) {
    if (report) {
        *report = (b2nd_exec_report){0};
    }
    if (error) {
        *error = (me_error){0};
    }
    if (!schedule || !inputs || !report) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution bindings or FP mask");
    }
    const b2nd_exec_plan *plan = schedule->plan;
    size_t width = plan->info.itemsize;
    size_t output_bytes = schedule->info.output_items * width;
    if (!valid_extent(output.data, output.capacity, output_bytes, lane_alignment(plan->info.dtype, width))) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution output extent or alignment");
    }
    b2nd_exec_output_view out_view = {sizeof(out_view), output.data, output.capacity, 0, {0}};
    size_t stride = width;
    for (size_t a = schedule->info.output_ndim; a-- > 0;) {
        out_view.strides[a] = (int64_t)stride;
        if (schedule->info.output_shape[a]) {
            stride *= (size_t)schedule->info.output_shape[a];
        }
    }
    return b2nd_exec_execute_into(schedule, inputs, ninputs, &out_view, raise_mask,
                                  max_gather_bytes, jobs, report, error);
}

me_status b2nd_exec_execute_alias(const b2nd_exec_schedule *schedule,
                                   const b2nd_exec_view *inputs, size_t ninputs,
                                   const b2nd_exec_output_view *output,
                                   size_t staging_budget,
                                   unsigned raise_mask, size_t max_gather_bytes,
                                   const b2nd_exec_jobs *jobs, b2nd_exec_report *report,
                                   me_error *error) {
    if (report) {
        *report = (b2nd_exec_report){0};
    }
    if (error) {
        *error = (me_error){0};
    }
    if (!schedule || !inputs || !output || !report || ninputs != schedule->plan->info.ninputs ||
        (raise_mask & ~(ME_FP_INVALID | ME_FP_DIVIDE | ME_FP_OVERFLOW | ME_FP_UNDERFLOW)) ||
        (jobs && (jobs->struct_size != sizeof(*jobs) || !jobs->workers))) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution bindings or FP mask");
    }
    size_t width = schedule->plan->info.itemsize;
    size_t output_items = schedule->info.output_items;
    size_t output_bytes = output_items * width;
    if (!output_valid(output, schedule)) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution output extent, alignment or strides");
    }
    for (size_t i = 0; i < ninputs; i++) {
        if (!view_valid(&inputs[i], &schedule->inputs[i])) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution input view or extent");
        }
    }
    if (output_bytes > staging_budget) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Execution alias staging budget exceeded");
    }
    unsigned char *staging = output_bytes ? malloc(output_bytes) : NULL;
    if (output_bytes && !staging) {
        return exec_error(error, ME_ERR_OOM, "Cannot allocate execution alias staging buffer");
    }
    b2nd_exec_output_view staged_view = {sizeof(staged_view), staging, output_bytes, 0, {0}};
    size_t stride = width;
    for (size_t a = schedule->info.output_ndim; a-- > 0;) {
        staged_view.strides[a] = (int64_t)stride;
        if (schedule->info.output_shape[a]) {
            stride *= (size_t)schedule->info.output_shape[a];
        }
    }
    me_status status = b2nd_exec_execute_into(
        schedule, inputs, ninputs, &staged_view, raise_mask, max_gather_bytes, jobs, report, error);
    report->staging_bytes = output_bytes;
    if (status == ME_SUCCESS && output_bytes) {
        if (output_contiguous(output, schedule->info.output_ndim,
                              schedule->info.output_shape, width)) {
            memcpy((unsigned char *)output->base + output->offset, staging, output_bytes);
        } else {
            output_scatter_tile(output, schedule->info.output_ndim,
                                schedule->info.output_shape, 0, output_items, staging, width);
        }
    }
    free(staging);
    return status;
}

me_status b2nd_exec_execute(const b2nd_exec_schedule *schedule,
                            const me_buffer *inputs, size_t ninputs,
                            me_mut_buffer output, unsigned raise_mask,
                            const b2nd_exec_jobs *jobs, b2nd_exec_report *report,
                            me_error *error) {
    if (report) {
        *report = (b2nd_exec_report){0};
    }
    if (error) {
        *error = (me_error){0};
    }
    if (!schedule || !inputs || !report || ninputs != schedule->plan->info.ninputs) {
        return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution bindings or FP mask");
    }
    b2nd_exec_view views[B2ND_EXEC_MAX_INPUTS] = {0};
    for (size_t i = 0; i < ninputs; i++) {
        size_t in_items = 1;
        for (size_t a = 0; a < schedule->inputs[i].ndim; a++) {
            in_items *= (size_t)schedule->inputs[i].shape[a];
        }
        size_t bytes = in_items * schedule->inputs[i].itemsize;
        if (!valid_extent(inputs[i].data, inputs[i].capacity, bytes,
                          lane_alignment(schedule->inputs[i].dtype, schedule->inputs[i].itemsize))) {
            return exec_error(error, ME_ERR_INVALID_ARG, "Invalid execution input extent or alignment");
        }
        size_t stride = schedule->inputs[i].itemsize;
        for (size_t a = schedule->inputs[i].ndim; a-- > 0;) {
            views[i].strides[a] = (int64_t)stride;
            if (schedule->inputs[i].shape[a]) {
                stride *= (size_t)schedule->inputs[i].shape[a];
            }
        }
        views[i].struct_size = sizeof(views[i]);
        views[i].base = inputs[i].data;
        views[i].capacity = inputs[i].capacity;
        views[i].offset = 0;
        views[i].byte_order = 0;
    }
    return b2nd_exec_execute_views(schedule, views, ninputs, output, raise_mask,
                                   schedule->info.broadcast_gather_bytes, jobs, report, error);
}
