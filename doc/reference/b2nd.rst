Blosc2 NDim
===========

It contains both the data and metalayer that stores the dimensional info for the array.
Blosc2 NDim has a managed internal context that stores the different properties of each array.

Context
-------

.. doxygentypedef:: b2nd_context_t

Creation
++++++++

..  doxygenfunction:: b2nd_create_ctx

Destruction
+++++++++++

..  doxygenfunction:: b2nd_free_ctx

Array
-----

A Blosc2 NDim array is a n-dimensional object that can be managed by the associated functions.
The functions let users to perform different operations with these arrays like copying, getting, setting or
converting data into buffers or files and vice-versa.
Furthermore, Blosc2 NDim only stores the type size (not the data type), and every item of an array has the same size.

The `b2nd_array_t` type struct is where all data and metadata for an array is stored:

.. doxygenstruct:: b2nd_array_t


Creation
++++++++

Constructors
~~~~~~~~~~~~

.. doxygenfunction:: b2nd_uninit
.. doxygenfunction:: b2nd_empty
.. doxygenfunction:: b2nd_zeros
.. doxygenfunction:: b2nd_nans
.. doxygenfunction:: b2nd_full
.. doxygenfunction:: b2nd_repeat_bytes
.. doxygenfunction:: b2nd_linspace
.. doxygenfunction:: b2nd_arange
.. doxygenfunction:: b2nd_affine
.. doxygenfunction:: b2nd_integer_affine
.. doxygenfunction:: b2nd_eye
.. doxygenfunction:: b2nd_diagonal

Floating-point sequence constructors
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

``b2nd_linspace(ctx, &array, start, stop, endpoint)`` uses the product of the
context's shape as its sample count. ``b2nd_arange(ctx, &array, start, stop,
step)`` requires its computed sequence length to match that product; a mismatch
is an error rather than an implicit reshape. Both fill in logical C order,
independent of chunk/block layout, and support NumPy-format float32 and float64
dtypes (including explicit byte order). The context's compression typesize must
match the dtype. Shape ``{0}`` is empty; rank zero is a scalar.

Parameters and intermediate arithmetic use doubles, followed by a cast to the
output dtype. Integer/complex outputs and user compression prefilters are not
supported. The caller's codec, filters, compression level, threading and storage
settings are preserved. Only chunk/block-sized scratch storage is allocated.
On error the result pointer is NULL; the context remains reusable. As with
other storage constructors, a failure after opening persistent storage can leave
a partial file, which the caller may remove.

Configure with ``-DBLOSC2_BUILD_COMPUTE=ON`` to enable numerical constructors.
MiniExpr evaluates the regular sequences directly in compressed array blocks.
C-Blosc2 handles endpoints, extreme ranges, byte order and padding. To use
a prebuilt MiniExpr, set ``BLOSC2_MINIEXPR_ROOT`` to its installation prefix.
With plugins and benchmarks enabled, ``sum_linspace`` measures construction
and a pairwise sum of the resulting compressed array.

From/To buffer
~~~~~~~~~~~~~~

.. doxygenfunction:: b2nd_from_cbuffer
.. doxygenfunction:: b2nd_to_cbuffer

From/To file
~~~~~~~~~~~~

.. doxygenfunction:: b2nd_open
.. doxygenfunction:: b2nd_open_offset
.. doxygenfunction:: b2nd_save
.. doxygenfunction:: b2nd_save_append

From Blosc object
~~~~~~~~~~~~~~~~~

.. doxygenfunction:: b2nd_from_schunk
.. doxygenfunction:: b2nd_from_cframe
.. doxygenfunction:: b2nd_to_cframe

Modify data
~~~~~~~~~~~

.. doxygenfunction:: b2nd_insert
.. doxygenfunction:: b2nd_append
.. doxygenfunction:: b2nd_delete

Copying
+++++++

.. doxygenfunction:: b2nd_copy


Slicing
+++++++

.. doxygenfunction:: b2nd_get_slice
.. doxygenfunction:: b2nd_get_slice_cbuffer
.. doxygenfunction:: b2nd_get_slice_cbuffer_into
.. doxygenfunction:: b2nd_get_sparse_cbuffer
.. doxygenfunction:: b2nd_set_slice_cbuffer
.. doxygenfunction:: b2nd_get_orthogonal_selection
.. doxygenfunction:: b2nd_set_orthogonal_selection
.. doxygenfunction:: b2nd_squeeze
.. doxygenfunction:: b2nd_squeeze_index

Field readers and row selection
+++++++++++++++++++++++++++++++

Open a reader to reuse decoded chunks across requests for one field.
Release the reader before freeing the source array.

.. doxygenfunction:: b2nd_field_reader_open
.. doxygenfunction:: b2nd_field_reader_read
.. doxygenfunction:: b2nd_field_reader_read_contiguous
.. doxygenfunction:: b2nd_field_reader_select
.. doxygenfunction:: b2nd_field_reader_decodes
.. doxygenfunction:: b2nd_field_reader_cache_bytes
.. doxygenfunction:: b2nd_field_reader_metadata_bytes
.. doxygenfunction:: b2nd_field_reader_free
.. doxygenfunction:: b2nd_take_rows


Utils
+++++

.. doxygenfunction:: b2nd_print_meta
.. doxygenfunction:: b2nd_serialize_meta
.. doxygenfunction:: b2nd_deserialize_meta
.. doxygenfunction:: b2nd_deserialize_meta_inline
.. doxygenfunction:: b2nd_resize
.. doxygenfunction:: b2nd_refresh
.. doxygenfunction:: b2nd_flush


Destruction
+++++++++++

..  doxygenfunction:: b2nd_free

Utilities
---------

These functions may be used for working with plain C buffers representing multidimensional arrays.

.. doxygenfunction:: b2nd_copy_buffer
.. doxygenfunction:: b2nd_concatenate
.. doxygenfunction:: b2nd_copy_buffer2
.. doxygenfunction:: b2nd_expand_dims

Execution plans
---------------

The standalone default includes array storage and the executor availability
check. Enable numerical operations with ``-DBLOSC2_BUILD_COMPUTE=ON``.
The installed ``b2nd.h`` defines ``BLOSC2_HAVE_COMPUTE`` as 0 or 1.
In compression-only builds ``b2nd_exec_available()`` returns false and
planning returns ``B2ND_EXEC_ERR_UNSUPPORTED``.

Applications can include `b2nd_exec.h` and prepare, schedule and run a mean or
ordered scan with `b2nd_plan_from_graph`, `b2nd_schedule_create` and
`b2nd_execute`. The inputs can be resident views or compressed arrays.

Availability and API revisions
++++++++++++++++++++++++++++++

.. doxygenfunction:: b2nd_exec_available
.. doxygenfunction:: b2nd_exec_mean_api
.. doxygenfunction:: b2nd_exec_complex_reductions_api

Plans and schedules
+++++++++++++++++++

.. doxygenfunction:: b2nd_plan_from_expr
.. doxygenfunction:: b2nd_plan_from_graph
.. doxygenfunction:: b2nd_plan_compose
.. doxygenfunction:: b2nd_plan_describe
.. doxygenfunction:: b2nd_plan_describe_stage
.. doxygenfunction:: b2nd_plan_free
.. doxygenfunction:: b2nd_schedule_create
.. doxygenfunction:: b2nd_schedule_describe
.. doxygenfunction:: b2nd_schedule_describe_stage
.. doxygenfunction:: b2nd_schedule_admit
.. doxygenfunction:: b2nd_schedule_free

Evaluation
++++++++++

.. doxygenfunction:: b2nd_execute
.. doxygenfunction:: b2nd_eval
.. doxygenfunction:: b2nd_eval_into
.. doxygenfunction:: b2nd_eval_extended
.. doxygenfunction:: b2nd_norm

MiniExpr kernels
++++++++++++++++

Include ``b2nd_exec_kernel.h`` in compute builds to work with prepared
MiniExpr kernels directly.

.. doxygenfunction:: b2nd_generate
.. doxygenfunction:: b2nd_generate_flat
.. doxygenfunction:: b2nd_plan_from_kernel
.. doxygenfunction:: b2nd_plan_borrow_map_kernel

Views and projections
+++++++++++++++++++++

.. doxygenfunction:: b2nd_bind_views
.. doxygenfunction:: b2nd_bind_partitions
.. doxygenfunction:: b2nd_release_views
.. doxygenfunction:: b2nd_store_view
.. doxygenfunction:: b2nd_cast_view
.. doxygenfunction:: b2nd_pack_float16
.. doxygenfunction:: b2nd_project_rows

Selection and masks
+++++++++++++++++++

.. doxygenfunction:: b2nd_select
.. doxygenfunction:: b2nd_select_fields
.. doxygenfunction:: b2nd_select_views
.. doxygenfunction:: b2nd_select_extended
.. doxygenfunction:: b2nd_candidate_segments
.. doxygenfunction:: b2nd_mask_positions
.. doxygenfunction:: b2nd_mark_rows

Ordering and indexes
++++++++++++++++++++

.. doxygenfunction:: b2nd_argsort
.. doxygenfunction:: b2nd_argsort_extended_available
.. doxygenfunction:: b2nd_argsort_subset
.. doxygenfunction:: b2nd_argsort_records
.. doxygenfunction:: b2nd_argsort_views
.. doxygenfunction:: b2nd_argsort_rows
.. doxygenfunction:: b2nd_argsort_rows_by
.. doxygenfunction:: b2nd_argsort_indexed
.. doxygenfunction:: b2nd_order_run
.. doxygenfunction:: b2nd_merge_index_runs
.. doxygenfunction:: b2nd_index_quantize
.. doxygenfunction:: b2nd_index_lookup
.. doxygenfunction:: b2nd_index_free
.. doxygenfunction:: b2nd_summarize
.. doxygenfunction:: b2nd_summary_candidates

Integer-accumulator means
+++++++++++++++++++++++++

`b2nd_exec_mean_api()` returns the revision supported by the linked library.
Revision 5 accepts a float32 or float64 map with any signed or unsigned
integer accumulator. The reducer skips masked lanes, truncates selected
values toward zero and clamps values outside the accumulator range.
Infinities clamp to the corresponding endpoint and NaNs contribute zero.
Clamping and NaN set `B2ND_FP_INVALID` in `cast_flags`. The reducer adds
modulo the requested width and divides by the selected count in float64.
For an int8 accumulator, `[300.0, NaN]` returns 63.5 with invalid conversion.
Empty-group diagnostics are reported in `mean_divide_flags`.

Complex exponential maps
++++++++++++++++++++++++

Revision 8 from `b2nd_exec_complex_reductions_api()` adds same-precision
complex64 and complex128 `exp` maps to ordered scans and means. For finite
inputs, the two components of `exp(a) * (cos(b) + i sin(b))` are scaled
independently. The component-wise error bounds for representative finite inputs
are 3e-7 relative for complex64 and 4e-15 relative for complex128, with an
absolute allowance of one smallest subnormal near zero. The contract uses
round-to-nearest and leaves NaN payloads unspecified.

.. list-table::
   :header-rows: 1

   * - Real part a
     - Imaginary part b
     - Result
     - Map flags
   * - Finite
     - Signed zero
     - exp(a) and the input imaginary zero
     - Overflow or underflow if the real component overflows or is tiny
   * - Finite
     - Infinite
     - NaN, NaN
     - Invalid
   * - +Infinity
     - Finite
     - Signed infinities following cosine and sine, preserving zero factors
     - None
   * - -Infinity
     - Finite
     - Signed zeros following cosine and sine
     - None
   * - +Infinity
     - Infinite or NaN
     - +Infinity, NaN
     - Invalid only for infinite b
   * - -Infinity
     - Infinite or NaN
     - +0, +0
     - None
   * - NaN
     - Signed zero
     - NaN and the input imaginary zero
     - None
   * - NaN in either component
     - Other cases
     - NaN, NaN
     - Invalid only for infinite b

Finite inputs set overflow on an infinite result component. A nonzero
trigonometric factor producing a subnormal or zero component sets underflow.
These software flags populate the exponential's slot in `complex_map_flags`,
including targets without hardware exception flags. Accumulation and mean
division have their own diagnostics. With zero contraction fields, ordered
products and mapped multiplication round both products separately. Scaled
complex division also rounds the product before addition. Python may select
different contraction settings for compatibility with its installed NumPy.
The exponential uses the same component algorithm in either setting.

Array constructors and specialized operations
---------------------------------------------

`b2nd_eye` writes an offset diagonal directly to compressed storage. Affine
API revision 3 includes binary16 and complex64/128 in both byte orders.
Chunks outside the diagonal retain the special zero representation.

`b2nd_argsort_rows` writes stable last-axis positions for plain real numeric
keys to a preallocated int64 array of the same shape. Positions are relative
to each row. Output slabs are bounded by the workspace budget. The
one-dimensional sort interface also supports structured projections and
file-backed runs.

`b2nd_matmul_integer` accepts equal native-endian signed or unsigned integer
operands of rank two or higher. Leading axes broadcast. Products and sums
wrap at the dtype width. The kernel reads bounded tiles and accumulates each
output tile before writing it. The caller supplies distinct output storage.

.. doxygenfunction:: b2nd_matmul_integer

`b2nd_random_pcg64` writes float32 or float64 uniform samples into an existing
array. Pass the four input words per logical chunk in C order. The generator
starts each chunk from its own state and increment. The sequence uses high
53 bits of each PCG64 word for a double, and high 24 bits of each 32-bit half
for a float, with the low half consumed first.

`b2nd_group_counts` groups compressed uint8 or uint16 keys in ascending key
order. It can count all live rows or count rows with a non-NaN float value.
An optional Boolean array supplies row validity. The arrays can have
different chunk grids.

Random sampling and permutations
++++++++++++++++++++++++++++++++

.. doxygenfunction:: b2nd_random_pcg64
.. doxygenfunction:: b2nd_random_sample
.. doxygenfunction:: b2nd_random_check
.. doxygenfunction:: b2nd_random_generate
.. doxygenfunction:: b2nd_random_shuffle
.. doxygenfunction:: b2nd_random_permute
.. doxygenfunction:: b2nd_sample_rows

Grouping and membership
+++++++++++++++++++++++

.. doxygenfunction:: b2nd_group_counts
.. doxygenfunction:: b2nd_group_sum_mean
.. doxygenfunction:: b2nd_group_reduce
.. doxygenfunction:: b2nd_group_free
.. doxygenfunction:: b2nd_isin

Text and UTF-8 dictionaries
+++++++++++++++++++++++++++

.. doxygenfunction:: b2nd_bind_text
.. doxygenfunction:: b2nd_compare_utf8
.. doxygenfunction:: b2nd_eval_utf8
.. doxygenfunction:: b2nd_unpack_utf8
.. doxygenfunction:: b2nd_factorize_utf8
.. doxygenfunction:: b2nd_utf8_dict_free


Floating matrix products
------------------------

Include ``b2nd_matmul.h`` for ``B2ND_MATMUL_FLOAT_API`` revision 1.
``b2nd_matmul_float`` owns float32/64 matrix multiplication, from bounded
resident/compressed reads through packing, accumulation and complete output
chunk writes. A source descriptor either borrows a ``b2nd_array_t`` or describes
a contiguous native-endian resident buffer with its shape and byte capacity.
Both operands and the preallocated two-dimensional output have the same dtype.
Input and output chunk/block grids may differ. Promote vectors to ``(1, K)``
or ``(K, 1)``; singleton output axes select dedicated GEMV kernels. An empty
inner dimension writes zeros. This original interface and its structs retain
their ABI.

``B2ND_MATMUL_VIEWS_API`` revision 1 adds ``b2nd_matmul_float_views``. Byte-strided
views admit negative, gapped, Fortran and broadcast resident layouts, compressed
axis permutations, and leading batch broadcasting without whole-operand copies.
A resident view specifies the owning allocation's base, capacity and offset;
compressed strides address the array's logical C-order bytes. All extents and
broadcast dimensions are checked before writes. Inputs are read-only and output
must be distinct. Resident output must be contiguous. Compressed output can
insert singleton matrix axes while keeping its stored scalar/vector shape.
The maximum logical rank is ``B2ND_MAX_DIM + 1`` for vector normalization;
compressed arrays retain the ordinary ``B2ND_MAX_DIM`` limit. Both operands and
output still require the same native-endian float32/64 dtype.

Zero-initialized options select the output compression worker allowance and a
64 MiB combined budget for panels, decoded caches, reader metadata and output
buffers. Codec internals are additional. Each task completes an output chunk
before publishing it; a late failure can leave completed chunks in place.
Return value 1 declines an unsupported storage/resource contract before any
write. Negative statuses are execution/validation errors and must propagate
without replay. Registered user callbacks retain their separate contracts.

The existing backend controls now live in C-Blosc2. Auto selection uses
Accelerate, an available LP64 CBLAS provider, or portable C. Standalone CBLAS
initialization probes platform library names; clients can register explicit
library paths before initializing. Python retains its existing discovery and
backend controls. Backend configuration must stay fixed during execution.
Accelerate and MKL use a per-thread single-thread policy, restored on return,
while C schedules output chunks. On glibc Linux, a compatible shared OpenBLAS
provider is loaded into a private linker namespace and that private pool is set
to one thread. The process's existing provider and NumPy settings are unchanged.
If isolation is unavailable, OpenBLAS runs one outer job when its configured
thread count fits the allowance; unknown or oversized pools use portable C. The execution
report records the effective backend, workers, kernel calls, decode/gather
volume and accounted scratch. The view report also records effective BLAS
threads and whether an isolated provider was admitted. Matrix readers bound
transposed/batch reuse by the same combined scratch budget. Aligned contiguous
resident vector dots and supported dense resident GEMM layouts read inputs
directly. Dense resident GEMV matrices and contiguous vectors also use their
original buffers, including transposed/padded leading dimensions and aligned
broadcast batches. These requests omit operand panel allocations and process
the contraction in BLAS-sized spans. Reversed/gapped vectors, incompatible
alignment and portable execution retain bounded packing.

Unbatched GEMV and GEMM also accept C-order b2nd matrices stored in bands of
complete rows. Within each band the physical block layout must preserve row
order (full-width blocks or single-row blocks). The other operand may be
another such matrix, a chunked vector, or a dense C-order buffer. The executor
splits BLAS calls at input chunk and output job boundaries. Aligned in-memory
memcpy chunks lend their payload directly in either sparse or contiguous
storage. Compressed, special, disk-backed or unaligned chunks use the worker's
aligned decode buffer. Single-worker GEMM can keep a complete stripe of up
to 256 right-hand bands in its decode cache when the scratch allowance permits.
Parallel GEMM retains one band per operand in each worker. Other grids and views use the
bounded panel path.

Provider thread controls are resolved
once, avoiding symbol searches inside each request and job. Long contiguous
resident scalar dots partition K across the allowed C workers, then combine
partials in a fixed order in the input precision before publishing the result.

Accumulation stays in the input precision. BLAS implementations and changed
panel boundaries can change low-order bits; neither bitwise NumPy agreement
nor NumPy-specific floating exception diagnostics are part of this contract.
Native tests compare against a long-double reference with an absolute error
bound scaled by input precision, contraction length and summed product
magnitudes. The standalone client covers both precisions, both GEMV directions,
resident/compressed combinations, independent padded grids, limited cache
budgets, worker limits, frame storage and empty dimensions.

Matrix products and contractions
++++++++++++++++++++++++++++++++

.. doxygenfunction:: b2nd_matmul_float
.. doxygenfunction:: b2nd_matmul_float_views
.. doxygenfunction:: b2nd_contract

BF16 operations
+++++++++++++++

.. doxygenfunction:: b2nd_has_bfdot
.. doxygenfunction:: b2nd_gemv_bf16
.. doxygenfunction:: b2nd_matmul_bf16_views
.. doxygenfunction:: b2nd_tensordot_bf16
.. doxygenfunction:: b2nd_bf16_to_float
.. doxygenfunction:: b2nd_float_to_bf16

Backend selection
+++++++++++++++++

Configure the backend before starting any matrix products.  Keep it fixed
while operations are running.

.. doxygenfunction:: b2nd_has_accelerate
.. doxygenfunction:: b2nd_has_cblas
.. doxygenfunction:: b2nd_clear_cblas_candidates
.. doxygenfunction:: b2nd_add_cblas_candidate
.. doxygenfunction:: b2nd_init_cblas
.. doxygenfunction:: b2nd_set_matmul_backend
.. doxygenfunction:: b2nd_get_matmul_backend
.. doxygenfunction:: b2nd_get_selected_matmul_backend
.. doxygenfunction:: b2nd_get_matmul_backend_name
.. doxygenfunction:: b2nd_get_selected_matmul_backend_name
.. doxygenfunction:: b2nd_get_loaded_cblas_path

Direct matrix multiplication
++++++++++++++++++++++++++++

.. doxygenfunction:: b2nd_gemm_accelerate_f32
.. doxygenfunction:: b2nd_gemm_accelerate_f64
.. doxygenfunction:: b2nd_gemm_cblas_f32
.. doxygenfunction:: b2nd_gemm_cblas_f64
