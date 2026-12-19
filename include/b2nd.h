/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2021  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

/** @file b2nd.h
 * @brief Blosc2 NDim header file.
 *
 * This file contains Blosc2 NDim public API and the structures needed to use it.
 * @author Blosc Development Team <blosc@blosc.org>
 */

#ifndef BLOSC_B2ND_H
#define BLOSC_B2ND_H

#ifdef __cplusplus
extern "C" {
#endif
#include "blosc2/blosc2-export.h"
#ifdef __cplusplus
}
#endif

#include "blosc2.h"
#if defined(__has_include)
#  if __has_include(<blosc2/blosc2-features.h>)
#    include <blosc2/blosc2-features.h>
#  endif
#endif
#ifndef BLOSC2_HAVE_COMPUTE
#  define BLOSC2_HAVE_COMPUTE 0
#endif

#include <stdio.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_MSC_VER)
#define B2ND_DEPRECATED(msg) __declspec(deprecated(msg))
#elif defined(__GNUC__) || defined(__clang__)
#define B2ND_DEPRECATED(msg) __attribute__((deprecated(msg)))
#else
#define B2ND_DEPRECATED(msg)
#endif

/* The version for metalayer format; starts from 0 and it must not exceed 127 */
#define B2ND_METALAYER_VERSION 0

/* The maximum number of dimensions for b2nd arrays */
#define B2ND_MAX_DIM 16

/* The maximum number of metalayers for b2nd arrays */
#define B2ND_MAX_METALAYERS (BLOSC2_MAX_METALAYERS - 1)

/* NumPy dtype format
 * https://numpy.org/doc/stable/reference/arrays.dtypes.html#arrays-dtypes-constructing
 */
#define DTYPE_NUMPY_FORMAT 0

/* The default data type */
#define B2ND_DEFAULT_DTYPE "|u1"
/* The default data format */
#define B2ND_DEFAULT_DTYPE_FORMAT DTYPE_NUMPY_FORMAT

/**
 * @brief An *optional* cache for a single block.
 *
 * When a chunk is needed, it is copied into this cache. In this way, if the same chunk is needed
 * again afterwards, it is not necessary to recover it because it is already in the cache.
 */
struct chunk_cache_s {
  uint8_t *data;
  //!< The chunk data.
  int64_t nchunk;
  //!< The chunk number in cache. If @p nchunk equals to -1, it means that the cache is empty.
};

/**
 * @brief General parameters needed for the creation of a b2nd array.
 */
typedef struct b2nd_context_s b2nd_context_t;   /* opaque type */

/**
 * @brief A multidimensional array of data that can be compressed.
 */
typedef struct {
  blosc2_schunk *sc;
  //!< Pointer to a Blosc super-chunk
  int64_t shape[B2ND_MAX_DIM];
  //!< Shape of original data.
  int32_t chunkshape[B2ND_MAX_DIM];
  //!< Shape of each chunk.
  int64_t extshape[B2ND_MAX_DIM];
  //!< Shape of padded data.
  int32_t blockshape[B2ND_MAX_DIM];
  //!< Shape of each block.
  int64_t extchunkshape[B2ND_MAX_DIM];
  //!< Shape of padded chunk.
  int64_t nitems;
  //!< Number of items in original data.
  int32_t chunknitems;
  //!< Number of items in each chunk.
  int64_t extnitems;
  //!< Number of items in padded data.
  int32_t blocknitems;
  //!< Number of items in each block.
  int64_t extchunknitems;
  //!< Number of items in a padded chunk.
  int8_t ndim;
  //!< Data dimensions.
  struct chunk_cache_s chunk_cache;
  //!< A partition cache.
  int64_t item_array_strides[B2ND_MAX_DIM];
  //!< Item - shape strides.
  int64_t item_chunk_strides[B2ND_MAX_DIM];
  //!< Item - shape strides.
  int64_t item_extchunk_strides[B2ND_MAX_DIM];
  //!< Item - shape strides.
  int64_t item_block_strides[B2ND_MAX_DIM];
  //!< Item - shape strides.
  int64_t block_chunk_strides[B2ND_MAX_DIM];
  //!< Item - shape strides.
  int64_t chunk_array_strides[B2ND_MAX_DIM];
  //!< Item - shape strides.
  char *dtype;
  //!< Data type. Different formats can be supported (see dtype_format).
  int8_t dtype_format;
  //!< The format of the data type.  Default is DTYPE_NUMPY_FORMAT.
  int64_t last_tick;
  //!< The schunk change_tick this struct was last synced with (see blosc2_schunk).
} b2nd_array_t;


/**
 * @brief Create b2nd params.
 *
 * @param b2_storage The Blosc2 storage params.
 * @param ndim The dimensions.
 * @param shape The shape.
 * @param chunkshape The chunk shape.
 * @param blockshape The block shape.
 * @param dtype The data type expressed as a string version.
 * @param dtype_format The data type format; DTYPE_NUMPY_FORMAT should be chosen for NumPy compatibility.
 * @param metalayers The memory pointer to the list of the metalayers desired.
 * @param nmetalayers The number of metalayers.
 *
 * @return A pointer to the new b2nd params. NULL is returned if this fails.
 *
 * @note The pointer returned must be freed when not used anymore with #b2nd_free_ctx.
 *
 */
BLOSC_EXPORT b2nd_context_t *
b2nd_create_ctx(const blosc2_storage *b2_storage, int8_t ndim, const int64_t *shape, const int32_t *chunkshape,
                const int32_t *blockshape, const char *dtype, int8_t dtype_format, const blosc2_metalayer *metalayers,
                int32_t nmetalayers);


/**
 * @brief Free the resources associated with b2nd_context_t.
 *
 * @param ctx The b2nd context to free.
 *
 * @return An error code.
 *
 * @note This is safe in the sense that it will not free the schunk pointer in internal cparams.
 *
 */
BLOSC_EXPORT int b2nd_free_ctx(b2nd_context_t *ctx);


/**
 * @brief Create an uninitialized array.
 *
 * @param ctx The b2nd context for the new array.
 * @param array The memory pointer where the array will be created.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_uninit(b2nd_context_t *ctx, b2nd_array_t **array);


/**
 * @brief Create an empty array.
 *
 * @param ctx The b2nd context for the new array.
 * @param array The memory pointer where the array will be created.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_empty(b2nd_context_t *ctx, b2nd_array_t **array);


/**
 * Create an array, with zero being used as the default value for
 * uninitialized portions of the array.
 *
 * @param ctx The b2nd context for the new array.
 * @param array The memory pointer where the array will be created.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_zeros(b2nd_context_t *ctx, b2nd_array_t **array);


/**
 * Create an array, with NaN being used as the default value for
 * uninitialized portions of the array. Should only be used with type sizes
 * of either 4 or 8. Other sizes generate an error.
 *
 * @param ctx The b2nd context for the new array.
 * @param array The memory pointer where the array will be created.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_nans(b2nd_context_t *ctx, b2nd_array_t **array);


/**
 * Create an array, with @p fill_value being used as the default value for
 * uninitialized portions of the array.
 *
 * @param ctx The b2nd context for the new array.
 * @param array The memory pointer where the array will be created.
 * @param fill_value Default value for uninitialized portions of the array.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_full(b2nd_context_t *ctx, b2nd_array_t **array, const void *fill_value);

/** Fill a 1-D uint8 destination with repetitions of a nonempty byte pattern.
 * The final repetition may end at the logical extent. */
#define B2ND_REPEAT_BYTES_API 1
BLOSC_EXPORT int b2nd_repeat_bytes(b2nd_context_t *ctx, b2nd_array_t **out,
                                  const uint8_t *pattern, size_t length);

/** Borrow one 1-D array, contiguous buffer or synchronous span reader.
 * count is in items. The callback must fill exactly nbytes on success. */
typedef int (*b2nd_span_read_fn)(void *ctx, size_t start, size_t count, void *dst, size_t nbytes);
typedef struct {
  b2nd_array_t *array;
  const void *data;
  size_t count;
  size_t offset;             /* byte offset inside a stored record */
  b2nd_span_read_fn read;
  void *ctx;
} b2nd_span_input;

/** Opaque resident items only. With right=NULL return a hash and a NaN flag
 * in cmp. Otherwise compare for equality (zero) or order (-1/0/1). */
typedef int (*b2nd_group_compare_fn)(const void *left, const void *right, bool order,
                                      uint64_t *hash, int *cmp);
typedef struct {
  b2nd_span_input values, valid, offsets;
  char kind;                  /* b i u f c S U M m, T (UTF8 key or COUNT input), O (opaque) */
  size_t width;
  bool swap, skip_nan;
  const void *sentinel;       /* one stored value, or sentinel_size UTF8 bytes */
  size_t sentinel_size;
  const void *labels;         /* optional native UTF32 dictionary for integer codes */
  size_t nlabels, label_width;
  b2nd_group_compare_fn compare;
} b2nd_group_column;

#if BLOSC2_HAVE_COMPUTE
/**
 * @brief Create evenly spaced floating-point values in logical C order.
 *
 * The number of samples is the product of ctx's shape. With endpoint true,
 * stop is included (and explicitly stored for more than one sample); otherwise
 * it is excluded. A zero-sized dimension yields no samples; one sample is start.
 * A rank-zero context describes one scalar sample.
 * ctx must specify a NumPy-format float32/float64 dtype with matching typesize.
 * Parameters and intermediates are doubles, with a final cast to the output
 * dtype. Non-native byte order is supported. start and stop must be finite.
 * Storage, filters, codec and threading are taken from ctx without modification.
 * A user compression prefilter is not supported. No full-array buffer is used.
 *
 * @return 0 on success, a negative error code on failure. *array is NULL on
 * failure. The caller owns the result and frees it with b2nd_free().
 */
BLOSC_EXPORT int b2nd_linspace(b2nd_context_t *ctx, b2nd_array_t **array,
                             double start, double stop, bool endpoint);

/** Fill the context shape in C order with start + flat_index * step. Inputs must
 * be finite; step may be zero. Dtypes, storage and ownership follow b2nd_linspace. */
#define B2ND_AFFINE_API 3
BLOSC_EXPORT int b2nd_affine(b2nd_context_t *ctx, b2nd_array_t **array, double start, double step);

/** Exact integer affine ramp. Results narrow modulo the specified integer dtype. */
BLOSC_EXPORT int b2nd_integer_affine(b2nd_context_t *ctx, b2nd_array_t **array, int64_t start, int64_t step);
/** Create a rank-two numeric identity matrix with ones at column - row == k.
 * Revision 3 also admits binary16 and complex64/128, in either byte order. */
BLOSC_EXPORT int b2nd_eye(b2nd_context_t *ctx, b2nd_array_t **array, int64_t k);
/** As b2nd_eye, with an explicit fixed-width value in storage order and zero bytes elsewhere. */
BLOSC_EXPORT int b2nd_diagonal(b2nd_context_t *ctx, b2nd_array_t **array, int64_t k,
                               const void *value, size_t width);

/** Compute a batched matrix product into a distinct, preallocated array.
 * Native-endian equal signed or unsigned integer dtypes are required. Leading
 * axes broadcast and sums wrap in the storage dtype. A failure after the
 * first write may leave a partially updated output. */
#define B2ND_MATMUL_INTEGER_API 1
BLOSC_EXPORT int b2nd_matmul_integer(const b2nd_array_t *left, const b2nd_array_t *right, b2nd_array_t *out);

/** Fill an existing native-endian float32 or float64 array with PCG64 draws in [0, 1).
 * Provide one stream per logical chunk in C order. Each stream has four words:
 * state low/high, then odd increment low/high. States are read-only.
 * Eligible arrays generate directly in compression blocks and honor the
 * configured compression worker count. N-D offsets follow each chunk's valid
 * logical shape; block padding and partial edges consume no draws. The two
 * chunk buffers share a 64 MiB limit for N-D prefilters. Other settings use
 * buffered writes.
 * A failure after the first write may leave a partially updated output. */
#define B2ND_RANDOM_PCG64_API 2
BLOSC_EXPORT int b2nd_random_pcg64(b2nd_array_t *out, const uint64_t *states, size_t count);

/** Options for PCG64-derived distributions. The integer range is inclusive,
 * and offset stores the output dtype's integer bit pattern. Floating samples
 * use location + scale * U or a standard-normal ziggurat draw. Each logical chunk starts from its supplied state.
 * Eligible arrays use bounded parallel chunk generation. */
#define B2ND_RANDOM_SAMPLE_API 3
typedef enum {
  B2ND_RANDOM_UNIT_UNIFORM = 0,
  B2ND_RANDOM_UNIFORM = 1,
  B2ND_RANDOM_INTEGERS = 2,
  B2ND_RANDOM_NORMAL = 3,
  B2ND_RANDOM_STANDARD_NORMAL = 4,
  B2ND_RANDOM_BETA,
  B2ND_RANDOM_BINOMIAL,
  B2ND_RANDOM_CHISQUARE,
  B2ND_RANDOM_EXPONENTIAL,
  B2ND_RANDOM_F,
  B2ND_RANDOM_GAMMA,
  B2ND_RANDOM_GEOMETRIC,
  B2ND_RANDOM_GUMBEL,
  B2ND_RANDOM_HYPERGEOMETRIC,
  B2ND_RANDOM_LAPLACE,
  B2ND_RANDOM_LOGISTIC,
  B2ND_RANDOM_LOGNORMAL,
  B2ND_RANDOM_LOGSERIES,
  B2ND_RANDOM_NEGATIVE_BINOMIAL,
  B2ND_RANDOM_NONCENTRAL_CHISQUARE,
  B2ND_RANDOM_NONCENTRAL_F,
  B2ND_RANDOM_PARETO,
  B2ND_RANDOM_POISSON,
  B2ND_RANDOM_POWER,
  B2ND_RANDOM_RAYLEIGH,
  B2ND_RANDOM_STANDARD_CAUCHY,
  B2ND_RANDOM_STANDARD_EXPONENTIAL,
  B2ND_RANDOM_STANDARD_EXPONENTIAL_INV,
  B2ND_RANDOM_STANDARD_GAMMA,
  B2ND_RANDOM_STANDARD_T,
  B2ND_RANDOM_TRIANGULAR,
  B2ND_RANDOM_VONMISES,
  B2ND_RANDOM_WALD,
  B2ND_RANDOM_WEIBULL,
  B2ND_RANDOM_ZIPF,
  B2ND_RANDOM_CHOICE,
  B2ND_RANDOM_DIRICHLET,
  B2ND_RANDOM_MULTINOMIAL,
  B2ND_RANDOM_MULTIVARIATE_HYPERGEOMETRIC,
  B2ND_RANDOM_MULTIVARIATE_NORMAL
} b2nd_random_kind;
typedef struct {
  size_t struct_size;
  b2nd_random_kind kind;
  double location, scale;
  uint64_t offset, range;
  bool fused; /* Use fma for floating affine conversion when requested. */
} b2nd_random_options;
/** Fill a preallocated native float32/64 or int32/64 or uint32/64 array.
 * API 3 supports multidimensional chunk/block grids. Float32 supports unit
 * uniform and standard normal draws. Samples follow each chunk's valid
 * logical C order; block and edge padding never consume random values.
 * Parameters are checked before writing. Failures after the first write can
 * leave a partially updated output. Streams are read-only and chunk-local.
 * The two worker buffers per chunk are bounded together to 64 MiB.
 * Return 1 for an unsupported storage configuration, before any write. */
BLOSC_EXPORT int b2nd_random_sample(b2nd_array_t *out, const uint64_t *states, size_t count,
                                    const b2nd_random_options *options);

/** Reproducible PCG64 stream assignment. Seed words are least significant
 * first, followed by any spawn key after zero-padding entropy to pool_size.
 * A zero pool_size selects four words. Each call consumes one stream and
 * spawns its chunks in logical order, independently of worker count. */
#define B2ND_RANDOM_SEEDED_API 1
typedef struct {
  const uint32_t *words;
  size_t nwords, pool_size;
  uint64_t next_call;
} b2nd_random_seed;

/** Floating scalar parameters in signature order use location, scale and
 * third. Uniform takes a lower bound and a span. Integers take an offset
 * and inclusive range. Binomial uses counts[0] and scale, hypergeometric
 * uses counts[0..2]. Vector draws require an unsplit final axis of length k.
 * weights[k] holds probabilities, concentrations or means. data holds k
 * choice records, k int64 color counts or a k-by-k double covariance.
 * With NULL data, choice draws int64 indices. All inputs are borrowed. */
typedef struct {
  b2nd_random_options options;
  double third;
  int64_t counts[3];
  size_t k;
  const double *weights;
  const void *data;
  size_t data_bytes;
  bool *invalid_covariance; /* Optional non-PSD diagnostic. */
} b2nd_distribution;

/** Check distribution and output type before creating storage. kind is
 * the NumPy type code (f, i, u, b or the raw choice record type). */
BLOSC_EXPORT int b2nd_random_check(const b2nd_distribution *dist, char kind, size_t width);
/** Generate into a preallocated output. The generator is single-owner.
 * An execution error can leave a partial output. Do not retry on error. */
BLOSC_EXPORT int b2nd_random_generate(b2nd_array_t *out, b2nd_random_seed *seed,
                                      const b2nd_distribution *dist);
/** Shuffle native records in a contiguous buffer. A negative axis selects
 * the flattened input. independent shuffles each line separately, otherwise
 * a single permutation applies to all lines. */
BLOSC_EXPORT int b2nd_random_shuffle(b2nd_random_seed *seed, void *data, size_t capacity,
                                     size_t width, int ndim, const int64_t *shape,
                                     int axis, bool independent);
/** Materialize one global permutation and write it into out. The source
 * is either a stored array (possibly out) or a contiguous resident buffer.
 * With neither input, permute the implicit int64 sequence [0, out->nitems). */
BLOSC_EXPORT int b2nd_random_permute(b2nd_random_seed *seed, const b2nd_array_t *array,
                                     const void *values, size_t capacity, int axis,
                                     bool independent, b2nd_array_t *out);

/** Count rows by native-endian uint8 or uint16 key. Keys are returned in
 * ascending order as uint16. Optional native float32/64 values exclude NaN
 * from the counts. Groups with only NaNs remain present with count zero.
 * An optional Boolean live mask excludes rows entirely.
 * Supply room for min(number of rows, key domain size) keys and counts.
 * Each borrowed array needs a decoded chunk within the combined budget. */
#define B2ND_GROUP_COUNTS_API 1
BLOSC_EXPORT int b2nd_group_counts(b2nd_array_t *keys, b2nd_array_t *values, b2nd_array_t *live, uint16_t *groups,
                                  int64_t *counts, size_t capacity, size_t *ngroups, size_t decode_budget);

#define B2ND_GROUP_SUM_MEAN_API 1
/** Sum or mean native float64 values by uint8/uint16 key, in logical row order.
 * When skip_nan is true, all-NaN groups have sum and mean NaN. Otherwise
 * NaN values participate in arithmetic and counts. A Boolean live
 * mask excludes rows entirely. Keys are returned in ascending order. Supply
 * room for min(number of rows, key domain size) keys and results. Decode
 * caches share decode_budget. Dense states occupy 17 bytes per possible key.
 * Up to eight 65536-row tiles can be decoded concurrently, then folded in row
 * order. Those additional key/value tile buffers occupy at most 5 MiB. */
BLOSC_EXPORT int b2nd_group_sum_mean(b2nd_array_t *keys, b2nd_array_t *values, b2nd_array_t *live, bool mean, bool skip_nan,
                                     uint16_t *groups, double *results, size_t capacity,
                                     size_t *ngroups, size_t decode_budget);

#define B2ND_GROUP_REDUCE_API 2
#define B2ND_GROUP_SIZE_DESC 2  /* first aggregate must be SIZE, ties keep encounter order */
/** Sample without replacement from population true entries of valid.
 * Write a Boolean mask of the same length, in physical row order. Uses
 * the root PCG64 stream directly without advancing next_call. Scratch
 * includes one bit per live row and up to take swap indices. */
BLOSC_EXPORT int b2nd_sample_rows(const b2nd_random_seed *root, const b2nd_span_input *valid,
                                  size_t population, size_t take, b2nd_array_t *out);

typedef enum {
  B2ND_GROUP_SIZE, B2ND_GROUP_COUNT, B2ND_GROUP_SUM, B2ND_GROUP_MEAN, B2ND_GROUP_MIN,
  B2ND_GROUP_MAX, B2ND_GROUP_ARGMIN, B2ND_GROUP_ARGMAX, B2ND_GROUP_COLLECT
} b2nd_group_op;
typedef struct {
  b2nd_group_op op;
  size_t column;              /* zero-based in the input columns, ignored for SIZE */
} b2nd_group_agg;
typedef struct {
  const b2nd_group_column *columns;   /* keys first, then values */
  const b2nd_group_agg *aggs;
  size_t nkeys, ncolumns, naggs;  /* zero keys produce one group if any rows are live */
  b2nd_span_input live;      /* optional Boolean physical-row mask */
  int sort;                   /* 1 ascending, 0 unspecified, -1 auto, B2ND_GROUP_SIZE_DESC */
  bool dropna;
  size_t tile_rows, decode_budget;  /* zero uses bounded tiles, one chunk per reader */
} b2nd_group_request;

typedef struct {
  void *data;
  size_t width;
  uint8_t *valid;            /* NULL means all valid */
  size_t *offsets;           /* COLLECT and UTF8 only, ngroups+1 item offsets */
} b2nd_group_output;
typedef struct {
  b2nd_group_output *columns; /* keys first, then aggregates in requested order */
  size_t ngroups, ncolumns;
} b2nd_group_result;

/** Reduce in live row order, including across unequal chunk grids. Validity
 * buffers use one byte per row. UTF8 inputs pair native int64 offsets with
 * byte values. Counts, integer sums and first live arg positions are int64,
 * means and real sums double, complex sums two doubles. Keys, extrema and
 * COLLECT retain the input representation. COLLECT packs non-null values in
 * row order for user callbacks. State scales with groups plus collected data.
 * Release the owned result with b2nd_group_free. No partial result on error. */
BLOSC_EXPORT int b2nd_group_reduce(const b2nd_group_request *request, b2nd_group_result *result);
BLOSC_EXPORT void b2nd_group_free(b2nd_group_result *result);

/** Test count rows of inputs[0] against the distinct non-null values of
 * inputs[1]. rows specifies physical positions in output order or NULL
 * for a dense prefix. Both columns must have the same physical scalar or
 * UTF-8 representation. Missing rows yield match_null. NaNs are unequal.
 * The caller supplies count disjoint output bytes. */
BLOSC_EXPORT int b2nd_isin(const b2nd_group_column inputs[2], bool match_null,
                           const int64_t *rows, uint8_t *out, size_t count);

/** Determine the widest physical UTF-8 value in codepoints (dst=NULL), or
 * unpack each row into *width UTF-32 units, truncating and zero-padding.
 * Capacity counts bytes. The destination must be disjoint from the input. */
BLOSC_EXPORT int b2nd_unpack_utf8(const b2nd_group_column *input, size_t tile_rows,
                                  uint32_t *dst, size_t capacity, size_t *width, bool swap);

typedef struct b2nd_utf8_dict b2nd_utf8_dict;
/** Encode count UTF-8 rows into int64 codes. Without history, the vocabulary
 * is byte-sorted, with a sentinel last. Masked rows get the rank just past
 * the non-sentinel values, retaining their physical fill in the vocabulary.
 * For incremental coding pass the address of a NULL dictionary, then reuse
 * that address. Codes follow first occurrence and only new strings are
 * returned. This mode requires unmasked input without a sentinel. Discard
 * the dictionary on error. Release each vocabulary with b2nd_group_free. */
BLOSC_EXPORT int b2nd_factorize_utf8(const b2nd_group_column *input, size_t start, size_t count,
                                     int64_t *codes, size_t capacity, b2nd_group_result *vocabulary,
                                     b2nd_utf8_dict **history);
BLOSC_EXPORT void b2nd_utf8_dict_free(b2nd_utf8_dict *history);

/**
 * @brief Create start + i * step values in logical C order, excluding stop.
 *
 * The sequence length max(0, ceil((stop - start) / step)) must equal the product
 * of ctx's shape. Negative steps are supported. All parameters must be finite,
 * step must be nonzero, and the quotient must be finite.
 * Dtypes, storage, ownership and errors follow b2nd_linspace().
 */
BLOSC_EXPORT int b2nd_arange(b2nd_context_t *ctx, b2nd_array_t **array,
                           double start, double stop, double step);
#endif  /* BLOSC2_HAVE_COMPUTE */

/**
 * @brief Free an array.
 *
 * @param array The array.
 *
 * @return 0 on success, or a negative error code if freeing the underlying
 * super-chunk resources fails (the array struct itself is still freed).
 */
BLOSC_EXPORT int b2nd_free(b2nd_array_t *array);

/**
 * @brief Flush pending writes of an array to persistent storage.
 *
 * Synchronizes written data of an on-disk array and closes any cached writable
 * handle so delayed I/O errors (such as NFS quota exceeded reported at
 * `fsync()`/`close()`) are caught explicitly before calling b2nd_free().
 *
 * @param array The array to flush.
 *
 * @return 0 on success; a negative error code otherwise.
 */
BLOSC_EXPORT int b2nd_flush(b2nd_array_t *array);

/**
 * @brief Create a b2nd array from a super-chunk. It can only be used if the array
 * is backed by a blosc super-chunk.
 *
 * @param schunk The blosc super-chunk where the b2nd array is stored.
 * @param array The memory pointer where the array will be created.
 *
 * @return An error code. BLOSC2_ERROR_INVALID_HEADER when the super-chunk contradicts its b2nd metalayer
 * (fewer chunks than the shape covers, or chunks of another size than the chunk shape times the typesize),
 * as a damaged frame does. On failure the super-chunk stays with the caller.
 */
BLOSC_EXPORT int b2nd_from_schunk(blosc2_schunk *schunk, b2nd_array_t **array);

/**
 * Create a serialized super-chunk from a b2nd array.
 *
 * @param array The b2nd array to be serialized.
 * @param cframe The pointer of the buffer where the in-memory array will be copied.
 * @param cframe_len The length of the in-memory array buffer.
 * @param needs_free Whether the buffer should be freed or not.
 *
 * @remark The frame holds the chunks as they are stored, without applying a
 * postfilter of @p array (see blosc2_schunk_to_buffer()).
 *
 * @return An error code
 */
BLOSC_EXPORT int b2nd_to_cframe(const b2nd_array_t *array, uint8_t **cframe,
                                int64_t *cframe_len, bool *needs_free);

/**
 * @brief Create a b2nd array from a serialized super-chunk.
 *
 * @param cframe The buffer of the in-memory array.
 * @param cframe_len The size (in bytes) of the in-memory array.
 * @param copy Whether b2nd should make a copy of the cframe data or not. The copy will be made to an internal sparse frame.
 * @param array The memory pointer where the array will be created.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_from_cframe(uint8_t *cframe, int64_t cframe_len, bool copy, b2nd_array_t **array);

/**
 * @brief Open a b2nd array from a file.
 *
 * @param urlpath The path of the b2nd array on disk.
 * @param array The memory pointer where the array info will be stored.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_open(const char *urlpath, b2nd_array_t **array);

/**
 * @brief Open a b2nd array from a file using an offset.
 *
 * @param urlpath The path of the b2nd array on disk.
 * @param array The memory pointer where the array info will be stored.
 * @param offset The offset in the file where the b2nd array frame starts.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_open_offset(const char *urlpath, b2nd_array_t **array, int64_t offset);

/**
 * @brief Save b2nd array into a specific urlpath.
 *
 * @param array The array to be saved.
 * @param urlpath The urlpath where the array will be stored.
 *
 * @remark It saves the chunks as they are stored, without applying a
 * postfilter of @p array (like b2nd_to_cframe() and b2nd_save_append(), unlike
 * b2nd_copy()), as a contiguous or sparse frame like @p array.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_save(const b2nd_array_t *array, char *urlpath);

/**
 * @brief Append a b2nd array into a file.
 *
 * @param array The array to write.
 * @param urlpath The path for persistent storage.
 *
 * @remark It appends the chunks as they are stored, without applying a
 * postfilter of @p array (see blosc2_schunk_append_file()).
 *
 * @return If successful, return the offset where @p array has been appended in @p urlpath.
 * Else, a negative value.
 */
BLOSC_EXPORT int64_t b2nd_save_append(const b2nd_array_t *array, const char *urlpath);

/**
 * @brief Create a b2nd array from a C buffer.
 *
 * @param ctx The b2nd context for the new array.
 * @param array The memory pointer where the array will be created.
 * @param buffer The buffer where source data is stored.
 * @param buffersize The size (in bytes) of the buffer.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_from_cbuffer(b2nd_context_t *ctx, b2nd_array_t **array, const void *buffer, int64_t buffersize);

/**
 * @brief Extract the data from a b2nd array into a C buffer.
 *
 * @param array The b2nd array.
 * @param buffer The buffer where the data will be stored.
 * @param buffersize Size (in bytes) of the buffer.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_to_cbuffer(const b2nd_array_t *array, void *buffer, int64_t buffersize);

#define B2ND_FIELD_READER_API 5
typedef struct b2nd_field_reader_s b2nd_field_reader_t;

/** Read a fixed-width field from native record bytes by flat logical index.
 * The reader borrows an open array; hold it stable through reader_free.
 * Each reader caches an inner stripe of decoded chunks, bounded by budget. The caller supplies
 * the byte offset and width and interprets the returned field byte order. */
BLOSC_EXPORT int b2nd_field_reader_open(b2nd_array_t *array, size_t offset, size_t width,
                                        size_t budget, b2nd_field_reader_t **out);
BLOSC_EXPORT int b2nd_field_reader_read(b2nd_field_reader_t *reader, const size_t *indices,
                                        size_t count, void *dst, size_t capacity);
/** Read a contiguous rank-one range without constructing an index vector.
 * Also accepts promoted column vectors whose second shape/chunk/block axis is one.
 * The reader must have no basic-slice selection installed. */
BLOSC_EXPORT int b2nd_field_reader_read_contiguous(b2nd_field_reader_t *reader,
                                                  size_t start, size_t count, void *dst, size_t capacity);
/** Restrict logical indexing to a basic slice. Each vector has array->ndim
 * entries. Use length=1 for an indexed axis. Valid until replaced or freed. */
BLOSC_EXPORT int b2nd_field_reader_select(b2nd_field_reader_t *reader, const int64_t *start,
                                          const int64_t *step, const int64_t *length);
/** Copy ordered logical rows between distinct rank-one arrays of equal item width.
 * The caller owns positions and the preallocated output. Writes are batched by
 * destination chunk, with at most batch_items positions passed to sparse I/O. */
BLOSC_EXPORT int b2nd_take_rows(b2nd_array_t *src, const int64_t *positions, size_t count,
                                b2nd_array_t *dst, size_t batch_items);
/** Synchronous gather of unconverted elements from an external data source. */
typedef int (*b2nd_gather_fn)(void *context, const size_t *indices, size_t count,
                              void *values, size_t capacity);
BLOSC_EXPORT size_t b2nd_field_reader_decodes(const b2nd_field_reader_t *reader);
BLOSC_EXPORT size_t b2nd_field_reader_cache_bytes(const b2nd_field_reader_t *reader);
BLOSC_EXPORT size_t b2nd_field_reader_metadata_bytes(const b2nd_field_reader_t *reader);
BLOSC_EXPORT void b2nd_field_reader_free(b2nd_field_reader_t *reader);

/**
 * @brief Gather items from a b2nd array of any dimensionality by flat logical coordinates.
 *
 * Fully supports arrays of any number of dimensions (1-D, 2-D, ... N-D).
 * Regardless of the array's dimensionality, every element is addressed by a
 * single flat, C-order logical index in the range ``[0, array->nitems)``
 * -- the same linearisation used by ``b2nd_from_cbuffer`` / ``b2nd_to_cbuffer``.
 * For example, element ``(i, j)`` of a 2-D array with shape ``(R, C)`` has
 * flat index ``i * C + j``; element ``(i, j, k)`` of a 3-D array with shape
 * ``(A, B, C)`` has flat index ``i * B * C + j * C + k``; and so on for
 * higher dimensions.
 *
 * The function translates each flat logical coordinate to the padded storage
 * coordinate used internally by b2nd (chunk → block → item within block) and
 * then gathers the requested items into ``buffer`` in the same order as
 * ``coords``.  Repeated and unsorted coordinates are allowed.
 *
 * This is a low-level sparse gather primitive.  It is most useful for fancy
 * indexing and as a building block for higher-level ``take`` operations.
 *
 * @param array The source b2nd array (any ndim).
 * @param ncoords Number of coordinates to gather.  May be zero.
 * @param coords Flat C-order logical coordinates in ``[0, array->nitems)``.
 *               Must not be NULL when ``ncoords > 0``.
 * @param buffer Destination buffer.  Must have room for at least
 *               ``ncoords * array->sc->typesize`` bytes and must not be NULL
 *               when ``ncoords > 0``.
 * @param buffersize Destination buffer size in bytes.
 *
 * @return A non-negative value on success, a negative error code otherwise.
 */
BLOSC_EXPORT int b2nd_get_sparse_cbuffer(const b2nd_array_t *array, int64_t ncoords,
                                         const int64_t *coords, void *buffer, int64_t buffersize);


/**
 * @brief Get a slice from an array and store it into a new array.
 *
 * @param ctx The b2nd context for the new array.
 * @param array The memory pointer where the array will be created.
 * @param src The array from which the slice will be extracted
 * @param start The coordinates where the slice will begin.
 * @param stop The coordinates where the slice will end.
 *
 * @return An error code.
 *
 * @note The ndim and shape from ctx will be overwritten by the src and stop-start respectively.
 *
 */
BLOSC_EXPORT int b2nd_get_slice(b2nd_context_t *ctx, b2nd_array_t **array, const b2nd_array_t *src,
                                const int64_t *start, const int64_t *stop);

/**
 * @brief Squeeze a b2nd array
 *
 * This function remove selected single-dimensional entries from the shape of a
 b2nd array.
 *
 * @param array The b2nd array.
 * @param view The memory pointer where the new view will be created.
 * @param index Indexes of the single-dimensional entries to remove.
 *
 * @return An error code
 */
BLOSC_EXPORT int b2nd_squeeze_index(b2nd_array_t *array, b2nd_array_t **view, const bool *index);

/**
 * @brief Squeeze a b2nd array
 *
 * This function remove single-dimensional entries from the shape of a b2nd array.
 *
 * @param array The b2nd array.
 *  @param view The memory pointer where the new view will be created.
 *
 * @return An error code
 */
BLOSC_EXPORT int b2nd_squeeze(b2nd_array_t *array, b2nd_array_t **view);

/**
 * @brief Add a newaxis to a b2nd array at location @p axis.
 *
 * @param array The b2nd array to be expanded.
 * @param axis The axes where the new dimensions will be added.
 * @param view The memory pointer where the new view will be created.
 * @param final_dims The final number of dimensions. Should be same as the number of elements in @p axis.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_expand_dims(const b2nd_array_t *array, b2nd_array_t **view, const bool *axis,
    const uint8_t final_dims);

/**
 * @brief Get a slice from an array and store it into a C buffer.
 *
 * @param array The array from which the slice will be extracted.
 * @param start The coordinates where the slice will begin.
 * @param stop The coordinates where the slice will end.
 * @param buffershape The shape of the buffer.
 * @param buffer The buffer where the data will be stored.
 * @param buffersize The size (in bytes) of the buffer.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_get_slice_cbuffer(const b2nd_array_t *array, const int64_t *start, const int64_t *stop,
                                        void *buffer, const int64_t *buffershape, int64_t buffersize);

/**
 * @brief Get a slice from an array into a box of a larger C buffer.
 *
 * Like b2nd_get_slice_cbuffer(), but @p buffer may lie inside a larger C-order array of shape @p buffershape:
 * the slice goes to the box of that array whose first item is at @p buffer, and no other byte of it is read or
 * written. This decompresses a slice straight into its place in an existing array, e.g. into the interior of a
 * padded array, into one item of a batch, or into one channel of a multi-channel buffer, without a temporary and
 * without the extra copy. (b2nd_get_slice_cbuffer() fills the part of its buffer outside the slice with zeros,
 * so its buffer always starts at the slice.)
 *
 * @param array The array from which the slice will be extracted.
 * @param start The coordinates where the slice will begin (0 <= start <= stop).
 * @param stop The coordinates where the slice will end (stop <= the array's shape).
 * @param buffer Where the first item of the slice goes.
 * @param buffershape The shape of the larger C-order array that @p buffer lies in; at least the slice's shape in
 * every dimension. Only buffershape[1:] matter for the layout (they give the strides).
 * @param buffersize The size (in bytes) of the larger array from @p buffer to its end; the slice's box must fit.
 *
 * @return An error code. An empty slice writes nothing and succeeds.
 */
BLOSC_EXPORT int b2nd_get_slice_cbuffer_into(const b2nd_array_t *array, const int64_t *start, const int64_t *stop,
                                             void *buffer, const int64_t *buffershape, int64_t buffersize);

/**
 * @brief Set a slice in a b2nd array using a C buffer.
 *
 * @param buffer The buffer where the slice data is.
 * @param buffershape The shape of the buffer.
 * @param buffersize The size (in bytes) of the buffer.
 * @param start The coordinates where the slice will begin.
 * @param stop The coordinates where the slice will end.
 * @param array The b2nd array where the slice will be set
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_set_slice_cbuffer(const void *buffer, const int64_t *buffershape, int64_t buffersize,
                                        const int64_t *start, const int64_t *stop, b2nd_array_t *array);

/**
 * @brief Make a copy of the array data. The copy is done into a new b2nd array.
 *
 * @param ctx The b2nd context for the new array.
 * @param src The array from which data is copied.
 * @param array The memory pointer where the array will be created.
 *
 * @return An error code
 *
 * @note The ndim and shape in ctx will be overwritten by the src ctx.
 *
 * @remark If @p src has a postfilter, the copy holds its output, as in
 * blosc2_schunk_copy().
 *
 */
BLOSC_EXPORT int b2nd_copy(b2nd_context_t *ctx, const b2nd_array_t *src, b2nd_array_t **array);

/**
 * @brief Concatenate arrays. The result is stored in a new b2nd array, or an enlarged one.
 *
 * @param ctx The b2nd context for the new array.
 * @param src1 The first array from which data is copied.
 * @param src2 The second array from which data is copied.
 * @param axis The axis along which the arrays will be concatenated.
 * @param copy Whether the data should be copied or not. If false, the @p src1 array
 *   will be expanded as needed to keep the result.
 * @param array The memory pointer where the array will be created.  It will have the same
 *   metalayers of @p src1, except for the b2nd metalayer, which will be updated with the
 *   new shape.
 *
 * @ note The two arrays must have the same shape in all dimensions except the concatenation axis.
 * Also, the typesize of the two arrays must be the same.
 *
 * @return An error code
 *
 * @note The ndim and shape in ctx will be overwritten by the src1 ctx.
 *
 */
BLOSC_EXPORT int b2nd_concatenate(b2nd_context_t *ctx, const b2nd_array_t *src1, const b2nd_array_t *src2,
                                  int8_t axis, bool copy, b2nd_array_t **array);

/**
 * @brief Print metalayer parameters.
 *
 * @param array The array where the metalayer is stored.
 *
 * @return An error code
 */
BLOSC_EXPORT int b2nd_print_meta(const b2nd_array_t *array);

/**
 * @brief Resize the shape of an array
 *
 * @param array The array to be resized.
 * @param new_shape The new shape from the array.
 * @param start The position in which the array will be extended or shrunk.
 *
 * @return An error code
 */
BLOSC_EXPORT int b2nd_resize(b2nd_array_t *array, const int64_t *new_shape, const int64_t *start);


/**
 * @brief Re-sync the cached geometry (shape, strides, metalayers) of a
 * disk-based array when another handle — possibly in another process — has
 * changed it (e.g. via @ref b2nd_resize).
 *
 * This gives a deterministic sync point for readers in a single-writer,
 * multiple-readers (SWMR) workflow: after calling it, the shape in @p array
 * reflects the current on-disk state.  Data-access functions (get/set slice
 * and friends) already do this implicitly, so calling it is only needed to
 * observe shape changes without reading data (e.g. when polling).
 *
 * A no-op for arrays not backed by an on-disk frame.  Only shape changes are
 * followed: if ndim, chunkshape or blockshape changed behind this handle,
 * BLOSC2_ERROR_DATA is returned.
 *
 * @param array The array to refresh.
 *
 * @return 1 if the geometry was re-synced, 0 if it was already current, or a
 * negative error code.
 */
BLOSC_EXPORT int b2nd_refresh(b2nd_array_t *array);


/**
 * @brief Insert given buffer in an array extending the given axis.
 *
 * @param array The array to insert the data in.
 * @param buffer The buffer data to be inserted.
 * @param buffersize The size (in bytes) of the buffer.
 * @param axis The axis that will be extended.
 * @param insert_start The position inside the axis to start inserting the data.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_insert(b2nd_array_t *array, const void *buffer, int64_t buffersize,
                             int8_t axis, int64_t insert_start);

/**
 * Append a buffer at the end of a b2nd array.
 *
 * @param array The array to append the data in.
 * @param buffer The buffer data to be appended.
 * @param buffersize Size (in bytes) of the buffer.
 * @param axis The axis that will be extended to append the data.
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_append(b2nd_array_t *array, const void *buffer, int64_t buffersize,
                             int8_t axis);

/**
 * @brief Delete shrinking the given axis delete_len items.
 *
 * @param array The array to shrink.
 * @param axis The axis to shrink.
 * @param delete_start The start position from the axis to start deleting chunks.
 * @param delete_len The number of items to delete to the array->shape[axis].
 *   The newshape[axis] will be the old array->shape[axis] - delete_len
 *
 * @return An error code.
 *
 * @note See also b2nd_resize
 */
BLOSC_EXPORT int b2nd_delete(b2nd_array_t *array, int8_t axis,
                             int64_t delete_start, int64_t delete_len);


// Indexing section

/**
 * @brief Get an element selection along each dimension of an array independently.
 *
 * @param array The array to get the data from.
 * @param selection The elements along each dimension, each in [0, shape) of its dimension
 *   (BLOSC2_ERROR_INVALID_INDEX otherwise; negative indexes are not counted from the end).
 * @param selection_size The size of the selection along each dimension (not negative).
 * @param buffer The buffer for getting the data.
 * @param buffershape The shape of the buffer, at least selection_size on every dimension (the items go to
 *   the first selection_size[i] positions of each dimension).
 * @param buffersize The buffer size (in bytes), enough for the selection's last item.
 *
 * @return An error code.
 *
 * @note See also b2nd_set_orthogonal_selection.
 */
BLOSC_EXPORT int b2nd_get_orthogonal_selection(const b2nd_array_t *array, int64_t **selection,
                                               int64_t *selection_size, void *buffer,
                                               int64_t *buffershape, int64_t buffersize);

/**
 * @brief Set an element selection along each dimension of an array independently.
 *
 * @param array The array to set the data to.
 * @param selection The elements along each dimension, each in [0, shape) of its dimension
 *   (BLOSC2_ERROR_INVALID_INDEX otherwise; negative indexes are not counted from the end).
 * @param selection_size The size of the selection along each dimension (not negative).
 * @param buffer The buffer with the data for setting.
 * @param buffershape The shape of the buffer, at least selection_size on every dimension (the items are
 *   read from the first selection_size[i] positions of each dimension).
 * @param buffersize The buffer size (in bytes), enough for the selection's last item.
 *
 * @return An error code.
 *
 * @note See also b2nd_get_orthogonal_selection.
 */
BLOSC_EXPORT int b2nd_set_orthogonal_selection(b2nd_array_t *array, int64_t **selection,
                                               int64_t *selection_size, const void *buffer,
                                               int64_t *buffershape, int64_t buffersize);


/**
 * @brief Create the metainfo for the b2nd metalayer.
 *
 * @param ndim The number of dimensions in the array.
 * @param shape The shape of the array.
 * @param chunkshape The shape of the chunks in the array.
 * @param blockshape The shape of the blocks in the array.
 * @param dtype A string representation of the data type of the array.
 * @param dtype_format The format of the dtype representation. 0 means NumPy.
 * @param smeta The msgpack buffer (output).
 *
 * @return An error code.
 */
BLOSC_EXPORT int b2nd_serialize_meta(int8_t ndim, const int64_t *shape, const int32_t *chunkshape,
                                     const int32_t *blockshape, const char *dtype,
                                     int8_t dtype_format, uint8_t **smeta);

/**
 * @brief Read the metainfo in the b2nd metalayer (inline version).
 *
 * @param smeta The msgpack buffer (input).
 * @param smeta_len The length of the smeta buffer (input).
 * @param ndim The number of dimensions in the array (output).
 * @param shape The shape of the array (output).
 * @param chunkshape The shape of the chunks in the array (output).
 * @param blockshape The shape of the blocks in the array (output).
 * @param dtype A string representation of the data type of the array (output).
 * @param dtype_format The format of the dtype representation (output). 0 means NumPy (the default).
 *
 * @note This function is inlined so that external codec/filter plugins (like
 * blosc2_grok) can use it without linking against libblosc2.  This avoids
 * pulling all of libblosc2's symbols (e.g. internal ZFP, Zstd) into the
 * global namespace at load time, which would otherwise shadow symbols from
 * other libraries that need differently-configured builds of the same
 * dependencies.
 *
 * @return An error code.
 */
static inline int b2nd_deserialize_meta_inline(const uint8_t *smeta, int32_t smeta_len, int8_t *ndim, int64_t *shape,
                                                int32_t *chunkshape, int32_t *blockshape, char **dtype, int8_t *dtype_format) {
  BLOSC_ERROR_NULL(smeta, BLOSC2_ERROR_NULL_POINTER);
  BLOSC_ERROR_NULL(ndim, BLOSC2_ERROR_NULL_POINTER);
  BLOSC_ERROR_NULL(shape, BLOSC2_ERROR_NULL_POINTER);
  BLOSC_ERROR_NULL(chunkshape, BLOSC2_ERROR_NULL_POINTER);
  BLOSC_ERROR_NULL(blockshape, BLOSC2_ERROR_NULL_POINTER);
  if (dtype != NULL) {
    *dtype = NULL;
  }
  if (dtype_format != NULL) {
    *dtype_format = 0;
  }
  if (smeta_len <= 0) {
    BLOSC_TRACE_ERROR("Malformed b2nd metalayer: empty metadata");
    return BLOSC2_ERROR_FAILURE;
  }

  const uint8_t *pmeta = smeta;

#define B2ND_REQUIRE_META_NBYTES(nbytes)                                             \
  do {                                                                                \
    size_t consumed = (size_t)(pmeta - smeta);                                        \
    size_t total = (size_t)smeta_len;                                                 \
    if (consumed > total || (total - consumed) < (size_t)(nbytes)) {                 \
      BLOSC_TRACE_ERROR("Malformed b2nd metalayer: truncated metadata");            \
      return BLOSC2_ERROR_FAILURE;                                                    \
    }                                                                                 \
  } while (0)

  // Check that we have an array with 7 entries (version, ndim, shape, chunkshape, blockshape, dtype_format, dtype)
  B2ND_REQUIRE_META_NBYTES(1);
  pmeta += 1;

  // version entry
  // int8_t version = (int8_t)pmeta[0];  // positive fixnum (7-bit positive integer) commented to avoid warning
  B2ND_REQUIRE_META_NBYTES(1);
  pmeta += 1;

  // ndim entry
  B2ND_REQUIRE_META_NBYTES(1);
  *ndim = (int8_t) pmeta[0];
  int8_t ndim_aux = *ndim;  // positive fixnum (7-bit positive integer)
  if (ndim_aux < 0 || ndim_aux > B2ND_MAX_DIM) {
    BLOSC_TRACE_ERROR("ndim %d is out of range", ndim_aux);
    return BLOSC2_ERROR_FAILURE;
  }
  pmeta += 1;

  // shape entry
  // Initialize to ones, as required by b2nd
  for (int i = 0; i < ndim_aux; i++) shape[i] = 1;
  B2ND_REQUIRE_META_NBYTES(1);
  pmeta += 1;
  for (int8_t i = 0; i < ndim_aux; i++) {
    B2ND_REQUIRE_META_NBYTES(1 + sizeof(int64_t));
    pmeta += 1;
    swap_store(shape + i, pmeta, sizeof(int64_t));
    pmeta += sizeof(int64_t);
  }

  // chunkshape entry
  // Initialize to ones, as required by b2nd
  for (int i = 0; i < ndim_aux; i++) chunkshape[i] = 1;
  B2ND_REQUIRE_META_NBYTES(1);
  pmeta += 1;
  for (int8_t i = 0; i < ndim_aux; i++) {
    B2ND_REQUIRE_META_NBYTES(1 + sizeof(int32_t));
    pmeta += 1;
    swap_store(chunkshape + i, pmeta, sizeof(int32_t));
    pmeta += sizeof(int32_t);
  }

  // blockshape entry
  // Initialize to ones, as required by b2nd
  for (int i = 0; i < ndim_aux; i++) blockshape[i] = 1;
  B2ND_REQUIRE_META_NBYTES(1);
  pmeta += 1;
  for (int8_t i = 0; i < ndim_aux; i++) {
    B2ND_REQUIRE_META_NBYTES(1 + sizeof(int32_t));
    pmeta += 1;
    swap_store(blockshape + i, pmeta, sizeof(int32_t));
    pmeta += sizeof(int32_t);
  }

  // dtype entry
  if (dtype_format == NULL || dtype == NULL) {
    return (int32_t)(pmeta - smeta);
  }
  if (pmeta - smeta < smeta_len) {
    // dtype info is here
    B2ND_REQUIRE_META_NBYTES(1 + 1 + sizeof(int32_t));
    *dtype_format = (int8_t) *(pmeta++);
    if (*pmeta != 0xdb) {
      BLOSC_TRACE_ERROR("Malformed b2nd metalayer: invalid dtype MsgPack marker");
      return BLOSC2_ERROR_FAILURE;
    }
    pmeta += 1;
    int32_t dtype_len;
    swap_store(&dtype_len, pmeta, sizeof(int32_t));
    pmeta += sizeof(int32_t);
    if (dtype_len < 0) {
      BLOSC_TRACE_ERROR("Malformed b2nd metalayer: negative dtype length");
      return BLOSC2_ERROR_FAILURE;
    }
    B2ND_REQUIRE_META_NBYTES(dtype_len);
    size_t dtype_len_ = (size_t)dtype_len;
    *dtype = (char*)malloc(dtype_len_ + 1);
    BLOSC_ERROR_NULL(*dtype, BLOSC2_ERROR_MEMORY_ALLOC);
    char* dtype_ = *dtype;
    memcpy(dtype_, (char*)pmeta, dtype_len_);
    dtype_[dtype_len_] = '\0';
    pmeta += dtype_len_;
  }
  else {
    // dtype is mandatory in b2nd metalayer, but this is mainly meant as
    // a fall-back for deprecated caterva headers
    *dtype = NULL;
    *dtype_format = 0;
  }

#undef B2ND_REQUIRE_META_NBYTES

  int32_t slen = (int32_t) (pmeta - smeta);
  return (int)slen;
}

/**
 * @brief Read the metainfo in the b2nd metalayer (ABI entry point).
 *
 * This is a wrapper around @ref b2nd_deserialize_meta_inline for ABI compatibility.
 * New code that only includes headers should use b2nd_deserialize_meta_inline()
 * directly to avoid the need to link against libblosc2.
 *
 * @see b2nd_deserialize_meta_inline
 */
BLOSC_EXPORT int b2nd_deserialize_meta(const uint8_t *smeta, int32_t smeta_len, int8_t *ndim, int64_t *shape,
                                       int32_t *chunkshape, int32_t *blockshape, char **dtype, int8_t *dtype_format);

// Utilities for C buffers representing multidimensional arrays

/**
 * @brief Copy a slice of a source array into another array. The arrays have
 * the same number of dimensions (though their shapes may differ), the same
 * item size, and they are stored as C buffers with contiguous data (any
 * padding is considered part of the array).
 *
 * @param ndim The number of dimensions in both arrays.
 * @param itemsize The size of the individual data item in both arrays.
 * @param src The buffer for getting the data from the source array.
 * @param src_pad_shape The shape of the source array, including padding.
 * @param src_start The source coordinates where the slice will begin.
 * @param src_stop The source coordinates where the slice will end.
 * @param dst The buffer for setting the data into the destination array.
 * @param dst_pad_shape The shape of the destination array, including padding.
 * @param dst_start The destination coordinates where the slice will be placed.
 *
 * @return An error code.
 *
 * @note This is kept for backward compatibility with existing code out there.  New code should use
 * b2nd_copy_buffer2 instead.
 *
 * @note Please make sure that slice boundaries fit within the source and
 * destination arrays before using this function, as it does not perform these
 * checks itself.
 */
B2ND_DEPRECATED("Use b2nd_copy_buffer2 instead.")
BLOSC_EXPORT int b2nd_copy_buffer(int8_t ndim,
                                  uint8_t itemsize,
                                  const void *src, const int64_t *src_pad_shape,
                                  const int64_t *src_start, const int64_t *src_stop,
                                  void *dst, const int64_t *dst_pad_shape,
                                  const int64_t *dst_start);

/**
 * @brief Copy a slice of a source array into another array. The arrays have
 * the same number of dimensions (though their shapes may differ), the same
 * item size, and they are stored as C buffers with contiguous data (any
 * padding is considered part of the array).
 *
 * @param ndim The number of dimensions in both arrays.
 * @param itemsize The size of the individual data item in both arrays.
 * @param src The buffer for getting the data from the source array.
 * @param src_pad_shape The shape of the source array, including padding.
 * @param src_start The source coordinates where the slice will begin.
 * @param src_stop The source coordinates where the slice will end.
 * @param dst The buffer for setting the data into the destination array.
 * @param dst_pad_shape The shape of the destination array, including padding.
 * @param dst_start The destination coordinates where the slice will be placed.
 *
 * @return An error code.
 *
 * @note This is a version of (now deprecated) b2nd_copy_buffer() that uses
 * signed 32-bit integers for copying data. This is useful when data is stored
 * in a buffer that uses itemsizes that are larger than 255 bytes.
 *
 * @note Please make sure that slice boundaries fit within the source and
 * destination arrays before using this function, as it does not perform these
 * checks itself.
 */
BLOSC_EXPORT int b2nd_copy_buffer2(int8_t ndim,
                                   int32_t itemsize,
                                   const void *src, const int64_t *src_pad_shape,
                                   const int64_t *src_start, const int64_t *src_stop,
                                   void *dst, const int64_t *dst_pad_shape,
                                   const int64_t *dst_start);


#ifdef __cplusplus
}
#endif

#endif  /* BLOSC_B2ND_H */
