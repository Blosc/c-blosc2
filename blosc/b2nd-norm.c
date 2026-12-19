/*********************************************************************
  Copyright (c) 2026 Blosc Development Team
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/

#include "b2nd_exec.h"
#include "b2nd-private.h"
#include "b2nd-cast.h"
#include "blosc-checked.h"

#include <float.h>
#include <math.h>

/* One-sided Jacobi rotations shared with the covariance sampler. */
int b2nd_jacobi_columns(double *v, size_t k) {
  for (int pass = 0; pass < 64; pass++) {
    bool changed = false;
    for (size_t p = 0; p < k; p++) for (size_t q = p+1; q < k; q++) {
      double a = 0, b = 0, ab = 0;
      for (size_t i = 0; i < k; i++) {
        double x = v[i*k+p], y = v[i*k+q];
        a += x*x; b += y*y; ab += x*y;
      }
      /* With a rank-deficient matrix a column's squared norm can underflow
       * while its dot product with a nonzero column is still representable. */
      if (!a || !b || fabs(ab) <= k*DBL_EPSILON*sqrt(a)*sqrt(b)) continue;
      double tau = (b-a)/(2*ab);
      double t = copysign(1/(fabs(tau)+hypot(1,tau)), tau);
      double cs = 1/sqrt(1+t*t), sn = cs*t;
      for (size_t i = 0; i < k; i++) {
        double x = v[i*k+p], y = v[i*k+q];
        v[i*k+p] = cs*x - sn*y;
        v[i*k+q] = sn*x + cs*y;
      }
      changed = true;
    }
    if (!changed) break;
    if (pass == 63) return BLOSC2_ERROR_FAILURE;
  }
  return 0;
}

/* Append a row to the triangular factor. Only the smaller matrix dimension
 * determines the workspace, even for an entire table of vectors. */
static void qr_append(double *r, size_t k, double *row) {
  for (size_t j = 0; j < k; j++) {
    if (!row[j]) continue;
    double *pivot = r + j*k;
    double h = hypot(pivot[j], row[j]);
    double c = pivot[j]/h, s = row[j]/h;
    pivot[j] = h;
    for (size_t l = j+1; l < k; l++) {
      double x = pivot[l], y = row[l];
      pivot[l] = c*x + s*y;
      row[l] = c*y - s*x;
    }
  }
}

static b2nd_exec_status_t singular_norm(double *r, size_t k, size_t parts, bool nuclear,
                                        double order, double *result) {
  double scale = 0;
  for (size_t j = 0; j < k*k; j++) scale = fmax(scale, fabs(r[j]));
  if (!scale) { *result = 0; return B2ND_EXEC_SUCCESS; }
  for (size_t j = 0; j < k*k; j++) r[j] /= scale;
  if (b2nd_jacobi_columns(r, k) < 0) return B2ND_EXEC_ERR_EVAL;
  double norm = nuclear || order > 0 ? 0 : INFINITY;
  for (size_t j = 0; j < k; j++) {
    double ss = 0;
    for (size_t i = 0; i < k; i++) ss += r[i*k+j]*r[i*k+j];
    double sv = sqrt(ss);
    if (nuclear) norm += sv / parts;
    else norm = order > 0 ? fmax(norm, sv) : fmin(norm, sv);
  }
  *result = norm * scale;
  return B2ND_EXEC_SUCCESS;
}

typedef struct {
  const b2nd_source_t *src;
  size_t rows, cols, rs, cs, parts;
  double order;
  bool sums, nuclear;
  double *r;
} norm_layout;

static b2nd_exec_status_t norm_one(const norm_layout *v, size_t start, double *result) {
  const b2nd_source_t *src = v->src;
  double p = v->order;
  size_t k = v->cols * v->parts;
  double *row = NULL;
  if (v->r) {
    memset(v->r, 0, k*k*sizeof(*v->r));
    row = v->r + k*k;
  }
  double total = p < 0 && (v->sums || isinf(p)) ? INFINITY : 0;
  bool infinite = false;
  for (size_t i = 0; i < v->rows; i++) {
    double sum = 0;
    for (size_t j = 0; j < v->cols;) {
      size_t indices[256], n = v->cols - j;
      double buf[512];
      if (n > 256) n = 256;
      for (size_t a = 0; a < n; a++) indices[a] = start + i*v->rs + (j+a)*v->cs;
      b2nd_exec_status_t rc = src->read(src->context, indices, n, buf, n*src->itemsize, NULL);
      if (rc) return rc;
      char kind = b2nd_numeric_kinds[src->dtype];
      b2nd_convert_panel((uint8_t *)buf, n, kind, (int)src->itemsize, false,
                         v->parts == 2 ? 'c' : 'f', (int)(8*v->parts), false);
      for (size_t a = 0; a < n; a++) {
        double x = buf[a*v->parts], y = v->parts == 2 ? buf[2*a+1] : 0;
        if (row) {
          if (isnan(x) || isnan(y)) return B2ND_EXEC_ERR_EVAL;
          infinite |= !isfinite(x) || !isfinite(y);
          row[j+a] = x;
          if (v->parts == 2) row[k/2+j+a] = -y;
        } else if (p == 0) sum += x != 0 || y != 0;
        else if (!v->sums && p == 2) sum += x*x + y*y;
        else {
          double value = v->parts == 2 ? hypot(x,y) : fabs(x);
          if (v->sums || p == 1) sum += value;
          else if (!isinf(p)) sum += pow(value, p);
          else if (isnan(value) || (p > 0 ? value > total : value < total)) total = value;
        }
      }
      j += n;
    }
    if (row && !infinite) {
      if (v->parts == 2) {
        /* The real matrix [X -Y; Y X] has each singular value twice. */
        double *other = row+k;
        for (size_t j = 0; j < k/2; j++) {
          other[j] = -row[k/2+j];
          other[k/2+j] = row[j];
        }
        qr_append(v->r, k, other);
      }
      qr_append(v->r, k, row);
    } else if (v->sums) {
      if (isnan(sum) || (p > 0 ? sum > total : sum < total)) total = sum;
    } else if (!isinf(p)) total += sum;
  }
  if (v->r && !infinite) return singular_norm(v->r, k, v->parts, v->nuclear, p, result);
  if (infinite) total = NAN;
  else if (!v->sums && p == 2) total = sqrt(total);
  else if (!v->sums && p != 0 && p != 1 && !isinf(p)) total = pow(total, 1/p);
  *result = total;
  return B2ND_EXEC_SUCCESS;
}

b2nd_exec_status_t b2nd_norm(const b2nd_source_t *s, const int8_t *axes, size_t naxes,
                             b2nd_norm_kind_t kind, double p, size_t scratch_bytes,
                             double *out, size_t count) {
  if (!s || !s->read || !s->itemsize || s->itemsize != b2nd_numeric_width(s->dtype) ||
      s->ndim > B2ND_EXEC_MAX_RANK || naxes > 2 || (naxes && !axes) ||
      (count && !out) || count > SIZE_MAX / sizeof(*out) || (unsigned)kind > B2ND_NORM_NUCLEAR ||
      (kind == B2ND_NORM_NUCLEAR && naxes != 2) || (!naxes && kind != B2ND_NORM_FROBENIUS))
    return B2ND_EXEC_ERR_INVALID_ARG;
  bool reduced[B2ND_EXEC_MAX_RANK] = {false};
  for (size_t i = 0; i < naxes; i++) {
    if (axes[i] < 0 || (size_t)axes[i] >= s->ndim || reduced[axes[i]]) return B2ND_EXEC_ERR_INVALID_ARG;
    reduced[axes[i]] = true;
  }
  size_t strides[B2ND_EXEC_MAX_RANK], items = 1, batches = 1;
  for (size_t i = s->ndim; i-- > 0;) {
    strides[i] = items;
    if (s->shape[i] < 0 || (uint64_t)s->shape[i] > SIZE_MAX ||
        !blosc2_checked_mul_size(items, (size_t)s->shape[i], &items) ||
        (naxes && !reduced[i] && !blosc2_checked_mul_size(batches, (size_t)s->shape[i], &batches)))
      return B2ND_EXEC_ERR_INVALID_ARG;
  }
  if (count != batches) return B2ND_EXEC_ERR_INVALID_ARG;
  bool matrix = naxes == 2 && kind != B2ND_NORM_FROBENIUS;
  bool svd = matrix && (kind == B2ND_NORM_NUCLEAR || fabs(p) == 2);
  if (matrix && !svd && fabs(p) != 1 && !isinf(p)) return B2ND_EXEC_ERR_INVALID_ARG;
  norm_layout v = {.src=s, .parts=b2nd_numeric_kinds[s->dtype] == 'c' ? 2 : 1,
                   .rows=1, .cols=items, .cs=1, .order=kind == B2ND_NORM_POWER ? p : 2,
                   .sums=matrix && !svd, .nuclear=kind == B2ND_NORM_NUCLEAR};
  if (naxes) {
    int a = axes[0], b = axes[naxes-1];
    if ((svd && s->shape[a] < s->shape[b]) || (v.sums && fabs(p) == 1)) {
      int t = a; a = b; b = t;
    }
    if (naxes == 2) { v.rows = (size_t)s->shape[a]; v.rs = strides[a]; }
    v.cols = (size_t)s->shape[b]; v.cs = strides[b];
  }
  if (v.order < 0 && ((v.sums && !v.rows) || (!matrix && isinf(v.order) && !v.cols) || (svd && !v.cols)))
    return B2ND_EXEC_ERR_INVALID_ARG;
  if (!count) return B2ND_EXEC_SUCCESS;
  if (svd && v.cols) {
    size_t k, n;
    if (!blosc2_checked_mul_size(v.cols, v.parts, &k) || k > SIZE_MAX - v.parts ||
        !blosc2_checked_mul_size(k, k + v.parts, &n) || n > scratch_bytes / sizeof(double))
      return B2ND_EXEC_ERR_UNSUPPORTED;
    v.r = malloc(n*sizeof(double));
    if (!v.r) return B2ND_EXEC_ERR_OOM;
  }
  b2nd_exec_status_t rc = B2ND_EXEC_SUCCESS;
  for (size_t i = 0; i < count; i++) {
    size_t pos = i, start = 0;
    for (size_t d = s->ndim; pos && d-- > 0;) {
      if (reduced[d]) continue;
      start += pos % (size_t)s->shape[d] * strides[d];
      pos /= (size_t)s->shape[d];
    }
    rc = norm_one(&v, start, out+i);
    if (rc) break;
  }
  free(v.r);
  return rc;
}
