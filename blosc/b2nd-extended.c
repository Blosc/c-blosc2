/*********************************************************************
  Copyright (c) 2026 Blosc Development Team
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/

#include "b2nd-extended.h"

#if defined(_MSC_VER) || defined(__STDC_NO_COMPLEX__)
b2nd_exec_status_t b2nd_extended_run(const b2nd_exec_node_t *nodes, size_t count,
                                      const b2nd_source_t *sources, size_t ninputs,
                                      b2nd_exec_dtype_t result, const void *initial,
                                      void *dst, size_t bytes, unsigned *flags, b2nd_sink_write_fn write) {
  (void)nodes; (void)count; (void)sources; (void)ninputs; (void)result;
  (void)initial; (void)dst; (void)bytes; (void)flags; (void)write;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}
#else

#if defined(__clang__) && !defined(__EMSCRIPTEN__)
#pragma STDC FENV_ACCESS ON
#endif

#include "b2nd-cast.h"
#include "blosc-checked.h"
#include "miniexpr_kernel.h"
#include <complex.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* MiniExpr's widest component is double. Use native C arithmetic for this
 * storage format, including on platforms with padded x87 long doubles. */
typedef long double real_t;
typedef long double complex number;
enum { TILE = 128 };

static number pair(real_t re, real_t im) {
  real_t parts[] = {re, im};
  number z;
  memcpy(&z, parts, sizeof(z));
  return z;
}

static bool missing(number z) {
  return isnan(creall(z)) || isnan(cimagl(z));
}

static bool less(number a, number b) {
  return creall(a) == creall(b) ? cimagl(a) < cimagl(b) : creall(a) < creall(b);
}

static number extremum(number a, number b, bool maximum, bool ignore_nan) {
  if (missing(a)) return ignore_nan ? b : a;
  if (missing(b)) return ignore_nan ? a : b;
  return (maximum ? less(a,b) : less(b,a)) ? b : a;
}

static real_t modulo(real_t a, real_t b) {
  real_t r = fmodl(a, b);
  return r == 0 ? copysignl(0,b) : ((r < 0) != (b < 0)) ? r+b : r;
}

static real_t floor_divide(real_t a, real_t b) {
  if (b == 0) return a/b;
  real_t r = fmodl(a,b);
  real_t q = (a-r)/b;
  if (r != 0 && ((r < 0) != (b < 0))) q--;
  return q == 0 ? copysignl(0,a/b) : rintl(q);
}

static number product_of(number a, number b) {
  real_t x = creall(a), y = cimagl(a), u = creall(b), v = cimagl(b);
  return pair(x*u-y*v,x*v+y*u);
}

/* Scale by the larger divisor component to avoid squaring it. */
static number quotient_of(number a, number b) {
  real_t x = creall(a), y = cimagl(a), u = creall(b), v = cimagl(b);
  if (fabsl(u) >= fabsl(v)) {
    if (u == 0) return pair(x/fabsl(u),y/fabsl(v));
    real_t r = v/u, scale = 1/(u+v*r);
    return pair((x+y*r)*scale,(y-x*r)*scale);
  }
  real_t r = u/v, scale = 1/(v+u*r);
  return pair((y+x*r)*scale,(-x+y*r)*scale);
}

static number power(number a, number b, bool z) {
  real_t x = creall(a);
  if (b == 0) return 1;
  if (b == 1) return a;
  if (b == 0.5L) return z ? csqrtl(a) : sqrtl(x);
  if (!z) return powl(x,creall(b));
  if (b == 2) return product_of(a,a);
  if (b == 3) return product_of(product_of(a,a),a);
  if (!cimagl(b) && fabsl(creall(b)) < 100 && truncl(creall(b)) == creall(b)) {
    int k = (int)fabsl(creall(b));
    number acc = 1;
    while (k) {
      if (k & 1) acc = product_of(acc,a);
      if ((k >>= 1)) a = product_of(a,a);
    }
    return creall(b) < 0 ? quotient_of(1,acc) : acc;
  }
  return cpowl(a,b);
}

static number complex_sign(number a) {
  real_t x = creall(a), y = cimagl(a);
  if (isinf(x) && !isinf(y)) return copysignl(1,x);
  if (isinf(y) && !isinf(x)) return pair(0,copysignl(1,y));
  if (a == 0) return 0;
  if (missing(a) || isinf(x)) return pair(NAN,NAN);
  return a/cabsl(a);
}

static number complex_expm1(number a) {
  real_t x = creall(a), y = cimagl(a);
  real_t s = sinl(y/2);
  return pair(expm1l(x)*cosl(y)-2*s*s, expl(x)*sinl(y));
}

static number reciprocal(number a) {
  real_t x = creall(a), y = cimagl(a);
  if (fabsl(x) >= fabsl(y)) {
    real_t t = y/x, inv = 1/(x+y*t);
    return pair(inv,-t*inv);
  }
  real_t t = x/y, inv = 1/(y+x*t);
  return pair(t*inv,-inv);
}

typedef struct {
  number *values;
  bool is_complex;
} column;

/* Resolve each function once per tile, outside the arithmetic loop. */
static bool apply(const b2nd_exec_node_t *node, column *cols, size_t i, size_t n) {
  size_t m = node->nargs;
  number *out = cols[i].values;
  column a = cols[node->args[0]], b = m > 1 ? cols[node->args[1]] : a;
  column c = m > 2 ? cols[node->args[2]] : b;
  bool z = a.is_complex || b.is_complex;
#define A (a.values[j])
#define B (b.values[j])
#define C (c.values[j])
#define X creall(A)
#define Y creall(B)
#define EVAL(arity, is_z, value) do { \
    if (m != arity) return false; \
    cols[i].is_complex = (is_z); \
    for (size_t j = 0; j < n; ++j) out[j] = (value); \
    return true; \
  } while (0)
  switch (node->op) {
    case B2ND_OP_ADD: EVAL(2,z, z ? A+B : X+Y);
    case B2ND_OP_SUBTRACT: EVAL(2,z, z ? A-B : X-Y);
    case B2ND_OP_MULTIPLY: EVAL(2,z, z ? product_of(A,B) : X*Y);
    case B2ND_OP_DIVIDE: EVAL(2,z, z ? quotient_of(A,B) : X/Y);
    case B2ND_OP_FLOORDIV: if (z) return false; EVAL(2,false, floor_divide(X,Y));
    case B2ND_OP_MOD: if (z) return false; EVAL(2,false, modulo(X,Y));
    case B2ND_OP_POWER: EVAL(2,z, power(A,B,z));
    case B2ND_OP_NEGATE: EVAL(1,z, z ? -A : -X);
    case B2ND_OP_POS: EVAL(1,z, A);
    case B2ND_OP_EQ: EVAL(2,false, A == B);
    case B2ND_OP_NE: EVAL(2,false, A != B);
    case B2ND_OP_LT: EVAL(2,false, !missing(A) && !missing(B) && less(A,B));
    case B2ND_OP_GT: EVAL(2,false, !missing(A) && !missing(B) && less(B,A));
    case B2ND_OP_LE: EVAL(2,false, !missing(A) && !missing(B) && !less(B,A));
    case B2ND_OP_GE: EVAL(2,false, !missing(A) && !missing(B) && !less(A,B));
    case B2ND_OP_BITAND: case B2ND_OP_AND: EVAL(2,false, A && B);
    case B2ND_OP_BITOR: case B2ND_OP_OR: EVAL(2,false, A || B);
    case B2ND_OP_BITXOR: EVAL(2,false, !!A != !!B);
    case B2ND_OP_INVERT: case B2ND_OP_NOT: EVAL(1,false, !A);
    case B2ND_OP_SELECT: EVAL(3,b.is_complex || c.is_complex, A ? B : C);
    case B2ND_OP_FUNCTION: break;
    default: return false;
  }
  const char *f = node->function;
  if (!memchr(f, 0, sizeof(node->function))) return false;
#define FN(name) if (!strcmp(f, #name))
#define MATH(name) FN(name) EVAL(1,z, z ? c##name##l(A) : name##l(X))
  MATH(sqrt); MATH(exp); MATH(log);
  MATH(cos); MATH(sin); MATH(tan); MATH(acos); MATH(asin); MATH(atan);
  MATH(cosh); MATH(sinh); MATH(tanh); MATH(acosh); MATH(asinh); MATH(atanh);
  FN(real) EVAL(1,false, X);
  FN(imag) EVAL(1,false, cimagl(A));
  FN(conj) EVAL(1,z, z ? conjl(A) : X);
  FN(complex) EVAL(2,true, pair(X,Y));
  FN(abs) EVAL(1,false, z ? cabsl(A) : fabsl(X));
  FN(square) EVAL(1,z, z ? product_of(A,A) : X*X);
  FN(reciprocal) EVAL(1,z, z ? reciprocal(A) : 1/X);
  FN(round) EVAL(1,z, pair(rintl(X), rintl(cimagl(A))));
  FN(sign) EVAL(1,z, z ? complex_sign(A) : X == 0 || isnan(X) ? X : copysignl(1,X));
  FN(isfinite) EVAL(1,false, isfinite(X) && isfinite(cimagl(A)));
  FN(isnan) EVAL(1,false, missing(A));
  FN(isinf) EVAL(1,false, isinf(X) || isinf(cimagl(A)));
  FN(log1p) EVAL(1,z, z ? clogl(1+A) : log1pl(X));
  FN(expm1) EVAL(1,z, z ? complex_expm1(A) : expm1l(X));
  FN(log2) EVAL(1,z, z ? clogl(A)/logl(2) : log2l(X));
  FN(log10) EVAL(1,z, z ? clogl(A)/logl(10) : log10l(X));
  FN(minimum) EVAL(2,z, extremum(A,B,false,false));
  FN(maximum) EVAL(2,z, extremum(A,B,true,false));
  FN(fmin) EVAL(2,z, extremum(A,B,false,true));
  FN(fmax) EVAL(2,z, extremum(A,B,true,true));
  if (z) return false;
#define REAL(name) FN(name) EVAL(1,false, name##l(X))
  REAL(ceil); REAL(floor); REAL(trunc); REAL(rint); REAL(fabs);
  REAL(cbrt); REAL(exp2); REAL(erf); REAL(erfc); REAL(lgamma); REAL(tgamma);
#define TWO(name) FN(name) EVAL(2,false, name##l(X,Y))
  TWO(atan2); TWO(hypot); TWO(copysign); TWO(fdim); TWO(nextafter); TWO(fmod);
  FN(remainder) EVAL(2,false, modulo(X,Y));
  FN(logaddexp) EVAL(2,false, X == Y ? X+logl(2) : fmaxl(X,Y)+log1pl(expl(-fabsl(X-Y))));
  FN(signbit) EVAL(1,false, !!signbit(X));
  FN(fma) EVAL(3,false, fmal(X,Y,creall(C)));
#undef FN
#undef MATH
#undef REAL
#undef TWO
#undef EVAL
#undef X
#undef Y
#undef A
#undef B
#undef C
  return false;
}

typedef struct {
  size_t ndim, shape[B2ND_EXEC_MAX_RANK];
  bool reduce[B2ND_EXEC_MAX_RANK];
} layout;

/* Place a group and a lane back in logical C order. A unit dimension
 * broadcasts without materializing either a coordinate grid or a mask. */
static size_t index_of(const layout *d, const b2nd_source_t *src, size_t group, size_t lane) {
  size_t offset = 0, stride = 1;
  for (size_t j = d->ndim; j-- > d->ndim - src->ndim;) {
    size_t *v = d->reduce[j] ? &lane : &group;
    size_t size = (size_t)src->shape[j - (d->ndim - src->ndim)];
    if (size > 1) {
      offset += (*v % size)*stride;
      stride *= size;
    }
    *v /= d->shape[j];
  }
  return offset;
}

static b2nd_exec_status_t evaluate(const b2nd_exec_node_t *nodes, size_t count,
                                  const b2nd_source_t *src, const layout *d,
                                  column *cols, size_t group, size_t first, size_t n) {
  for (size_t i = 0; i < count; ++i) {
    const b2nd_exec_node_t *node = nodes+i;
    if (node->op != B2ND_OP_INPUT && node->op != B2ND_OP_CAPTURE) {
      if (!apply(node, cols, i, n)) return B2ND_EXEC_ERR_UNSUPPORTED;
      continue;
    }
    const b2nd_source_t *s = node->op == B2ND_OP_INPUT ? src + node->slot : NULL;
    unsigned t = s ? s->dtype : node->dtype;
    char kind;
    size_t w = b2nd_storage_width(t & ~B2ND_SORT_SWAPPED, &kind);
    uint8_t *panel = (uint8_t *)cols[i].values;
    cols[i].is_complex = kind == 'c';
    size_t m = s && s->ndim ? n : 1;
    if (s) {
      size_t indices[TILE];
      for (size_t k = 0; k < m; ++k) indices[k] = index_of(d, s, group, first+k);
      b2nd_exec_status_t rc = s->read(s->context, indices, m, panel, m*w, NULL);
      if (rc) return rc;
    } else memcpy(panel, node->scalar, w);
    b2nd_convert_panel(panel, m, kind, (int)w, t & B2ND_SORT_SWAPPED, 'c', sizeof(number), false);
    for (size_t j = m; j < n; ++j) cols[i].values[j] = cols[i].values[0];
  }
  return B2ND_EXEC_SUCCESS;
}

static unsigned store(void *dst, size_t i, number value, char kind, size_t w) {
  unsigned flags = b2nd_convert_panel((uint8_t *)&value, 1, 'c', sizeof(number), false,
                                      kind, (int)w, false);
  memcpy((uint8_t *)dst + i*w, &value, w);
  return flags;
}

b2nd_exec_status_t b2nd_extended_run(const b2nd_exec_node_t *nodes, size_t count,
                                      const b2nd_source_t *sources, size_t ninputs,
                                      b2nd_exec_dtype_t result, const void *initial,
                                      void *dst, size_t bytes, unsigned *flags, b2nd_sink_write_fn write) {
  if (!nodes || !count || count > 1024 || !sources || !ninputs || ninputs > 128 ||
      !flags || (!dst && bytes)) return B2ND_EXEC_ERR_INVALID_ARG;
  *flags = 0;
  char target;
  bool swap = (result & B2ND_SORT_SWAPPED) != 0;
  size_t w = b2nd_storage_width(result & ~B2ND_SORT_SWAPPED, &target);
  if (!w) return B2ND_EXEC_ERR_INVALID_ARG;
  layout d = {0};
  for (size_t i = 0; i < ninputs; ++i) {
    const b2nd_source_t *s = sources+i;
    char kind;
    if (!s->read || !s->itemsize || s->ndim > B2ND_EXEC_MAX_RANK ||
        s->itemsize != b2nd_storage_width(s->dtype & ~B2ND_SORT_SWAPPED, &kind)) return B2ND_EXEC_ERR_INVALID_ARG;
    if (s->ndim > d.ndim) d.ndim = s->ndim;
  }
  for (size_t j = 0; j < d.ndim; ++j) d.shape[j] = 1;
  for (size_t i = 0; i < ninputs; ++i) {
    const b2nd_source_t *s = sources+i;
    for (size_t j = 0; j < s->ndim; ++j) {
      size_t *extent = d.shape + (d.ndim-s->ndim) + j;
      if (s->shape[j] < 0 || (uint64_t)s->shape[j] > SIZE_MAX) return B2ND_EXEC_ERR_INVALID_ARG;
      size_t n = (size_t)s->shape[j];
      if (n != 1 && *extent != 1 && *extent != n) return B2ND_EXEC_ERR_SIGNATURE;
      if (n != 1) *extent = n;
    }
  }
  for (size_t i = 0; i < count; ++i) {
    const b2nd_exec_node_t *node = nodes+i;
    if (node->struct_size < sizeof(*node) || node->nargs > 3) return B2ND_EXEC_ERR_INVALID_ARG;
    if (node->op == B2ND_OP_INPUT) {
      if (node->nargs || node->slot >= ninputs) return B2ND_EXEC_ERR_INVALID_ARG;
    } else if (node->op == B2ND_OP_CAPTURE) {
      char kind;
      if (node->nargs || !node->scalar_size || node->scalar_size > sizeof(node->scalar) ||
          node->scalar_size != b2nd_storage_width(node->dtype, &kind)) return B2ND_EXEC_ERR_INVALID_ARG;
    } else if (!node->nargs) return B2ND_EXEC_ERR_INVALID_ARG;
    for (size_t k = 0; k < node->nargs; ++k)
      if (node->args[k] >= i) return B2ND_EXEC_ERR_INVALID_ARG;
  }
  const b2nd_exec_node_t *root = nodes+count-1;
  b2nd_exec_op_t op = root->op;
  bool scan = op == B2ND_OP_CUMULATIVE_SUM || op == B2ND_OP_CUMULATIVE_PROD;
  bool reduce = (op >= B2ND_OP_MIN && op <= B2ND_OP_STD) || op == B2ND_OP_MEAN;
  bool map = !scan && !reduce;
  if ((!map && root->nargs != 1) || root->naxes > d.ndim || (scan && root->has_axes && root->naxes != 1) ||
      (root->has_where && (!reduce || root->where >= count-1)) || (initial && !reduce))
    return B2ND_EXEC_ERR_INVALID_ARG;
  size_t mapped = count - !map;
  size_t value = map ? count-1 : root->args[0];
  for (size_t j = 0; j < d.ndim; ++j) d.reduce[j] = map || !root->has_axes;
  if (!map && root->has_axes) {
    for (size_t j = 0; j < root->naxes; ++j) {
      int axis = root->axes[j];
      if (axis < 0) axis += (int)d.ndim;
      if (axis < 0 || (size_t)axis >= d.ndim || d.reduce[axis]) return B2ND_EXEC_ERR_INVALID_ARG;
      d.reduce[axis] = true;
    }
  }
  size_t lanes = 1, groups = 1, stride = 1, items;
  for (size_t j = 0; j < d.ndim; ++j) {
    size_t *v = d.reduce[j] ? &lanes : &groups;
    if (!blosc2_checked_mul_size(*v, d.shape[j], v)) return B2ND_EXEC_ERR_INVALID_ARG;
    if (d.reduce[j]) stride = 1;
    else if (!blosc2_checked_mul_size(stride, d.shape[j], &stride)) return B2ND_EXEC_ERR_INVALID_ARG;
  }
  bool prepend = scan && root->include_initial;
  if (!blosc2_checked_mul_size(groups, lanes, &items) || (prepend && lanes == SIZE_MAX) ||
      !blosc2_checked_mul_size(groups, reduce ? 1 : lanes+prepend, &items) ||
      (write ? (!map || !dst || items > (size_t)INT64_MAX) : (bytes % w || bytes/w != items))) return B2ND_EXEC_ERR_INVALID_ARG;
  if (!items) return B2ND_EXEC_SUCCESS;
  column *cols = calloc(mapped, sizeof(*cols));
  number *buffer = malloc(mapped*TILE*sizeof(*buffer));
  if (!cols || !buffer) { free(cols); free(buffer); return B2ND_EXEC_ERR_OOM; }
  for (size_t i = 0; i < mapped; ++i) cols[i].values = buffer+i*TILE;
  bool product = op == B2ND_OP_PROD || op == B2ND_OP_CUMULATIVE_PROD;
  bool arg = op == B2ND_OP_ARGMIN || op == B2ND_OP_ARGMAX;
  bool extreme = arg || op == B2ND_OP_MIN || op == B2ND_OP_MAX;
  bool maximum = op == B2ND_OP_MAX || op == B2ND_OP_ARGMAX;
  bool moments = op == B2ND_OP_VAR || op == B2ND_OP_STD;
  number seed = product || op == B2ND_OP_ALL;
  if (initial) {
    memcpy(&seed, initial, w);
    b2nd_convert_panel((uint8_t *)&seed, 1, target, (int)w, swap, 'c', sizeof(number), false);
  }
  b2nd_exec_status_t rc = B2ND_EXEC_SUCCESS;
  me_fp_scope scope;
  me_fp_status fp = {0};
  if (me_fp_scope_begin(&scope, &fp, NULL) != ME_SUCCESS) {
    free(cols); free(buffer);
    return B2ND_EXEC_ERR_EVAL;
  }
  for (size_t g = 0; g < groups; ++g) {
    size_t base = scan ? (g/stride)*(lanes+prepend)*stride + g%stride : 0;
    number acc = seed;
    size_t used = 0, best = 0;
    real_t moment = 0;
    if (prepend) *flags |= store(dst, base, acc, target, w);
    for (size_t first = 0; first < lanes;) {
      size_t n = lanes-first < TILE ? lanes-first : TILE;
      rc = evaluate(nodes, mapped, sources, &d, cols, g, first, n);
      if (rc) goto finish;
      if (write) {
        uint8_t mask[TILE];
        for (size_t j = 0; j < n; ++j) mask[j] = cols[value].values[j] != 0;
        rc = write(dst, first, n, mask, n, NULL);
        if (rc) goto finish;
        first += n;
        continue;
      }
      for (size_t j = 0; j < n; ++j) {
        if (root->has_where && !cols[root->where].values[j]) continue;
        number x = cols[value].values[j];
        if (map) {
          *flags |= store(dst, first+j, x, target, w);
          continue;
        }
        if (extreme) {
          if ((!used && !initial) || (!missing(acc) && (missing(x) ||
              (maximum ? less(acc,x) : less(x,acc))))) {
            acc = x;
            best = used;
          }
        } else if (op == B2ND_OP_ANY) acc = acc || x;
        else if (op == B2ND_OP_ALL) acc = acc && x;
        else if (moments) {
          number delta = x-acc;
          acc += delta/(real_t)(used+1);
          moment += creall(delta)*(creall(x)-creall(acc)) + cimagl(delta)*(cimagl(x)-cimagl(acc));
        } else if (product) acc = target == 'c' ? product_of(acc,x) : creall(acc)*creall(x);
        else acc += x;
        ++used;
        if (scan) *flags |= store(dst, base+(first+j+prepend)*stride, acc, target, w);
      }
      first += n;
    }
    if (!reduce) continue;
    if (!used && !initial && (extreme || moments || op == B2ND_OP_MEAN)) {
      rc = B2ND_EXEC_ERR_EVAL;
      goto finish;
    }
    if (arg) acc = (real_t)best;
    if (op == B2ND_OP_MEAN) acc = target == 'c' ? quotient_of(acc,(real_t)used) : creall(acc)/(real_t)used;
    if (moments) {
      real_t variance = moment/((real_t)used-root->ddof);
      acc = op == B2ND_OP_STD ? sqrtl(variance) : variance;
    }
    *flags |= store(dst, g, acc, target, w);
  }
finish:
  if (me_fp_scope_end(&scope, NULL) != ME_SUCCESS && !rc) rc = B2ND_EXEC_ERR_EVAL;
  *flags |= fp.flags;
  if (!rc && swap && !write) b2nd_convert_panel(dst, items, target, (int)w, true, target, (int)w, false);
  free(cols);
  free(buffer);
  return rc;
}

#endif
