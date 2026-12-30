# Internal typed execution boundary

`blosc/b2nd-exec.h` is deliberately separate from the specialized grid pilot
header. It is not installed or a frozen public ABI. The initial descriptor
admits numeric inputs, exact typed/weak captures, add/subtract/multiply/negate
maps and an optional whole-domain minimum. Numerical inference and compilation
are owned by `me_prepare_menudet`; there is no JSON or artifact dependency.
Other operations/options must be added with explicit descriptor validation and
tests; they must not be silently ignored.

Preparation copies nodes and owns the compiled kernel. Specialization copies
same-shape metadata and borrows the immutable plan. Free schedules before plans.
Input values, callbacks and outputs are not part of preparation/specialization.
The initial boundary does not qualify broadcasting, strided inputs, axes,
masks, other reducers, aliases, storage adapters, jobs or stages.

The executor binds native aligned contiguous buffers in slot order, or
resident views (`b2nd_exec_execute_views`, `b2nd_exec_execute_into`, and
`b2nd_exec_execute_alias`) supporting N-D right-aligned NumPy broadcasting,
signed byte strides, unaligned offsets and non-native byte order via bounded
per-job gather scratch. Disjoint strided/transposed/reversed writable destinations
are supported by `b2nd_exec_execute_into`, and separately budgeted
transactional staging for aliased destinations is provided by
`b2nd_exec_execute_alias`. Same-shape metadata includes rank-zero scalars and
ranked empty map domains; empty min/max remains an error.
Whole-domain and partial-axis reductions (`axes`, `keepdims`, `initial`, and
opt-in fixed-leaf `pairwise_sum` via `b2nd_exec_specialize_ex`) use shared core
primitives and accumulator typing. Serial sums/products carry accumulator state
across tiles; tiles are not independently reduced except when fixed-leaf
`pairwise_sum` is requested on `sum`. Narrow integer sums/products return the
core-resolved 64-bit accumulator dtype while mapped scratch retains map width.
Empty sum/product/any/all identities and initial scalar conversions come from
the core. Real accumulator overrides and Boolean reduction masks are admitted;
masked extrema without an initial value reject empty selections. Masked
arg-extrema index the selected elements in logical order.
A mask may be an input or a Boolean elementwise graph. Computed masks use a
second bounded tile kernel and reuse gathered input spans with the value map.
Mask-only inputs may broadcast into, but cannot expand, the value domain.
Masked plans remain serial and include mask scratch in the mapped-tile budget.
Public plan descriptions report `where_slot=UINT32_MAX` for computed masks.
Computed maps feeding a reducer use one bounded mapped tile; disjoint pure maps
evaluate directly into the destination with zero mapped scratch. Proven identity maps read their
declared input slot directly without a kernel call. Minimum results publish
only after success. Map results may contain completed tiles after a later
failure, and a failed map call may partially write its tile. Buffer capacities, pointer overflow and output disjointness are
validated before allocation/evaluation. Reports distinguish traversal tiles,
map calls, identity tiles, mapped scratch and reducer state; compiler/core
allocation is not included in the mapped-tile bound.
Host reducer arithmetic uses miniexpr's shared strict FP scope, including
nearest rounding, gradual-underflow validation and caller-state restoration.
Raise masks check the final map/reducer flag union after traversal, matching
the comparison graph executor rather than changing failure timing per tile.

Build/install miniexpr, then:

```sh
cmake -S tests/exec-plan -B <build> -DCMAKE_PREFIX_PATH=<miniexpr-prefix>
cmake --build <build>
ctest --test-dir <build> --output-on-failure
```

Add `-DEXEC_PLAN_TEST_JIT=ON` to require a working system compiler (`cc`) in
the optional backend fixture. Prepared `has_jit` availability and actual
`interpreter_calls` / `jit_calls` are separate diagnostics: identity traversal
increments neither call counter. Backend counters record entered map routes
even on failure, whereas `map_calls` counts successful calls. Task-start fault
injection verifies joins, no reduction publication and recovery without replay.
The compiler is selected through typed preparation options, not the process
environment. Compiler and mathematical policy pass unchanged to miniexpr;
unsupported requested policies fail preparation without execution replay.
An explicit job scratch budget is enforced even for a single worker. NULL jobs
retains the unbudgeted serial entry contract (individual mapped/gather limits
still apply).

Use a Debug build (the fixtures use assertions). The installed-miniexpr suite
also links this fixture against the actual C-Blosc2 static library.
`faults.c` injects failures in planner-owned allocations; core/compiler
allocation coverage stays in miniexpr. Sanitizers can be enabled with the
normal CMake compiler/linker flags.
Hosts may request partitioned jobs through `b2nd_exec_jobs`. C-Blosc2 owns the
partition boundaries, the aggregate mapped-scratch budget and the ordered
combination; hosts only supply a count. Ordered sums/products reject
partitioning so strict serial leaves cannot be redefined. Order-independent
reductions, identity reductions and disjoint map tiles partition. Partials
combine by logical task ID, never completion order, and every started thread is
joined before return, including on a start failure. Windows currently uses the
serial path only.

Parallel transport is behind `b2nd-exec-launch.h`. Full library builds select
`b2nd_exec_launch_host`, which honors the preconfigured Blosc2 thread callback
or C-Blosc2's persistent shared pool on POSIX (caller executes job 0 while
persistent workers execute jobs `1..count-1`). Nested executor launches
execute their existing logical jobs inline before submitting anything, avoiding
recursive pool waits (both via `host_launch_depth` and the pool worker depth
guard). Windows admission remains serial pending numerical/FP qualification.

Standalone fixtures retain a codec-independent launcher. `launch.c` supplies a
deterministic compile-time override and checks reversed order, non-prefix partial
launch, incomplete success, worker error, exact entered-job counts, no replay and
recovery. `host-launch.c` checks transport allocation/submission errors and nested
launches both on the calling thread and from a worker thread. There is no mutable
global executor launcher setter. The installed consumer separately checks the
actual archive's configured thread-callback integration and nesting.

Partitionability requires the core's `me_kernel_is_partitionable` proof as well
as an order-independent host reducer. Lane locality alone does not prove that
weak-scalar conversions cannot fail. Unproven narrow weak conversions retain
serial execution, even when a particular capture fits; explicit partitioning
requests fail before reads/writes. Proven straight-line authored kernels use
the same job path, while control-flow/context/block-scalar kernels remain
unproven or unadmitted.
