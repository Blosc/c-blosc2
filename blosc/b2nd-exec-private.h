/* Invocation-local storage bridge, not a public callback/source ABI. */
#ifndef B2ND_EXEC_PRIVATE_H
#define B2ND_EXEC_PRIVATE_H
#include "b2nd-exec.h"
#include <string.h>

bool b2nd_storage_dtype(const char *dtype, size_t width, me_dtype *parsed, bool *native);

static inline bool view_add64(uint64_t base, int64_t stride, uint64_t count, uint64_t *out) {
    uint64_t magnitude = stride < 0 ? (uint64_t)(-(stride + 1)) + 1 : (uint64_t)stride;
    if (magnitude && count > UINT64_MAX / magnitude) {
        return false;
    }
    uint64_t bytes = magnitude * count;
    if (stride < 0) {
        if (bytes > base) {
            return false;
        }
        *out = base - bytes;
    } else {
        if (base > UINT64_MAX - bytes) {
            return false;
        }
        *out = base + bytes;
    }
    return true;
}

static inline bool view_add(size_t base, int64_t stride, uint64_t count, size_t *out) {
    uint64_t result;
    if (!view_add64(base, stride, count, &result) || result > SIZE_MAX) return false;
    *out = (size_t)result;
    return true;
}

static inline bool b2nd_exec_gather_reserve(size_t *total, size_t *offset, size_t bytes, size_t alignment) {
    size_t padding = (alignment - *total % alignment) % alignment;
    if (*total > SIZE_MAX - padding || *total + padding > SIZE_MAX - bytes) return false;
    *offset = *total + padding;
    *total = *offset + bytes;
    return true;
}

me_status b2nd_exec_map_block(const b2nd_exec_schedule *schedule, const me_kernel *kernel,
                               const me_buffer *inputs, size_t ninputs, me_mut_buffer out,
                               const me_block *block, const me_run_options *options,
                               me_execution_backend *backend, me_error *error);
/* The final step writes directly to dst. Each earlier step uses one scratch tile. */
bool b2nd_exec_complex_map(const b2nd_exec_schedule *schedule, const me_buffer *inputs,
                            size_t count, void *scratch, void *dst, uint64_t *diagnostics);
const me_kernel *b2nd_exec_plan_borrow_map_kernel(const b2nd_exec_plan *plan);
/* Explicit schedules pass zero to skip the automatic work size limit. */
size_t b2nd_exec_schedule_workers(const b2nd_exec_schedule *schedule, size_t requested, size_t items_per_worker);
bool b2nd_exec_scan_input_alias_safe(const b2nd_exec_schedule *schedule, size_t slot,
                                     const b2nd_exec_view *input,
                                     const b2nd_exec_output_view *output);

/* Shared descriptor validation; staged admission additionally validates its
 * supported region topology before preparing any child kernels. */
me_status b2nd_exec_validate_descriptor(const b2nd_exec_descriptor *descriptor,
                                       bool allow_stages, me_error *error);

typedef struct {
    void *context;
    me_status (*read)(void *context, size_t group, size_t pos, size_t count,
                      me_mut_buffer output, me_error *error);
    /* Optional native contiguous span, valid until the next call on this
     * reader. Success with NULL data declines without reading or mutating
     * state; errors never fall back/replay. Masked reads always use read. */
    me_status (*borrow)(void *context, size_t group, size_t pos, size_t count,
                        me_buffer *output, me_error *error);
    /* Optional partition alignment for a matching single-input linear scan.
     * A hint only: the scheduler preserves its admitted task count/budgets. */
    size_t partition_items;
    /* A sole input to a position-independent reduction can pack values and
     * their private tile mask together. Other readers keep mask positions. */
    me_status (*read_masked)(void *context, size_t group, size_t pos, size_t count,
                             uint8_t *mask, me_mut_buffer output, me_error *error);
} b2nd_exec_reader;

/* Ordered native output spans; the caller can visit independent groups in storage order. */
typedef struct b2nd_exec_writer {
    void *context;
    me_status (*write)(void *context, size_t offset, size_t count,
                       me_buffer values, me_error *error);
    size_t (*group_at)(void *context);
    size_t (*scan_span)(void *context, size_t *group, size_t *position, uint64_t **state);
} b2nd_exec_writer;
me_status b2nd_exec_execute_writer(const b2nd_exec_schedule *schedule,
                                   const b2nd_exec_view *views,
                                   const b2nd_exec_reader *readers, size_t ninputs,
                                   const b2nd_exec_writer *writer,
                                   unsigned raise_mask, size_t max_gather_bytes,
                                   const b2nd_exec_jobs *jobs,
                                   b2nd_exec_report *report, me_error *error);

me_status b2nd_exec_schedule_input(const b2nd_exec_schedule *schedule, size_t slot,
                                  b2nd_exec_input_meta *out);
void b2nd_exec_schedule_layout(const b2nd_exec_schedule *schedule, size_t slot,
                               bool *matches_shape_out, bool *suffix_reduction_out,
                               bool reduced_axis_out[B2ND_EXEC_MAX_RANK]);
/* Validate reader/view bindings, budgets and partitionability before allocating
 * per-task storage decode workspaces. Writes the clamped task count to *out_tasks. */
me_status b2nd_exec_plan_readers(const b2nd_exec_schedule *schedule,
                                 const b2nd_exec_view *views,
                                 const bool *is_reader, size_t ninputs,
                                 me_mut_buffer output, size_t max_gather_bytes,
                                 const b2nd_exec_jobs *jobs,
                                 size_t *out_tasks, me_error *error);
/* Stage-owned contiguous native allocations have validated shapes/strides but
 * no address yet. Only the planner may defer these two address checks; all
 * external bindings and tile/gather budgets still pass the common validator. */
me_status b2nd_exec_plan_stage_readers(const b2nd_exec_schedule *schedule,
                                       const b2nd_exec_view *views,
                                       const bool *is_reader, size_t ninputs,
                                       me_mut_buffer output, size_t max_gather_bytes,
                                       const b2nd_exec_jobs *jobs,
                                       size_t *out_tasks, me_error *error,
                                       const bool *planned_inputs, bool planned_output);
me_status b2nd_exec_plan_stage_readers_into(const b2nd_exec_schedule *schedule,
                                            const b2nd_exec_view *views,
                                            const bool *is_reader, size_t ninputs,
                                            const b2nd_exec_output_view *output,
                                            size_t max_gather_bytes,
                                            const b2nd_exec_jobs *jobs,
                                            size_t *out_tasks, me_error *error,
                                            const bool *planned_inputs, bool planned_output);
me_status b2nd_exec_plan_input(const b2nd_exec_plan *plan, size_t slot,
                               b2nd_exec_input_meta *out);
/* Readers are serial per-task logical C-order spans laid out as
 * readers[task * reader_stride + slot] (or shared at stride 0 when serial).
 * NULL read selects the corresponding resident view. */
me_status b2nd_exec_execute_readers(const b2nd_exec_schedule *schedule,
                                   const b2nd_exec_view *views,
                                   const b2nd_exec_reader *readers, size_t ninputs,
                                   me_mut_buffer output, unsigned raise_mask,
                                   size_t max_gather_bytes, b2nd_exec_report *report,
                                   me_error *error);
me_status b2nd_exec_execute_readers_into(const b2nd_exec_schedule *schedule,
                                        const b2nd_exec_view *views,
                                        const b2nd_exec_reader *readers, size_t ninputs,
                                        const b2nd_exec_output_view *output,
                                        unsigned raise_mask, size_t max_gather_bytes,
                                        b2nd_exec_report *report, me_error *error);
me_status b2nd_exec_execute_readers_ex(const b2nd_exec_schedule *schedule,
                                      const b2nd_exec_view *views,
                                      const b2nd_exec_reader *readers,
                                      size_t reader_stride, size_t reader_tasks,
                                      size_t ninputs, me_mut_buffer output,
                                      unsigned raise_mask, size_t max_gather_bytes,
                                      const b2nd_exec_jobs *jobs,
                                      b2nd_exec_report *report, me_error *error);
me_status b2nd_exec_execute_readers_into_ex(const b2nd_exec_schedule *schedule,
                                      const b2nd_exec_view *views,
                                      const b2nd_exec_reader *readers,
                                      size_t reader_stride, size_t reader_tasks,
                                      size_t ninputs, const b2nd_exec_output_view *output,
                                      unsigned raise_mask, size_t max_gather_bytes,
                                      const b2nd_exec_jobs *jobs,
                                      b2nd_exec_report *report, me_error *error);
me_status b2nd_exec_validate_output_view(const b2nd_exec_schedule *schedule,
                                          const b2nd_exec_output_view *output, me_error *error);

void b2nd_exec_set_complex_contraction(b2nd_exec_schedule *schedule, unsigned contraction);
const me_kernel *b2nd_exec_schedule_kernel(const b2nd_exec_schedule *schedule,
                                           b2nd_exec_plan_info *plan_out,
                                           b2nd_exec_schedule_info *sched_out,
                                           uint32_t *direct_slot_out);
typedef struct {
    bool is_partition_schedule;
    size_t ndim;
    int64_t domain[B2ND_EXEC_MAX_RANK];
    int64_t partitions[B2ND_EXEC_MAX_RANK];
    int64_t grid[B2ND_EXEC_MAX_RANK];
    int64_t sel_start[B2ND_EXEC_MAX_RANK];
    int64_t sel_stop[B2ND_EXEC_MAX_RANK];
    int64_t sel_step[B2ND_EXEC_MAX_RANK];
    int64_t chunk_shape[B2ND_EXEC_MAX_RANK];
    bool independent_rows;
} b2nd_exec_partition_layout;
me_status b2nd_exec_schedule_partitions(const b2nd_exec_schedule *schedule,
                                        b2nd_exec_partition_layout *out);
me_status b2nd_exec_validate_view(const b2nd_exec_schedule *schedule, size_t slot,
                                   const b2nd_exec_view *view, me_error *error);
bool b2nd_exec_view_is_direct(const b2nd_exec_schedule *schedule, size_t slot,
                              const b2nd_exec_view *view);
void b2nd_exec_gather_span(const b2nd_exec_schedule *schedule, size_t slot,
                           const b2nd_exec_view *view, size_t group,
                           size_t pos, size_t count, unsigned char *dst);
void b2nd_exec_gather_box(const b2nd_exec_schedule *schedule, size_t slot,
                          const b2nd_exec_view *view, const size_t *origin,
                          const size_t *extent, unsigned char *dst);
b2nd_exec_op b2nd_exec_plan_root_op(const b2nd_exec_plan *plan);
me_status b2nd_exec_prepare_kernel_ex(me_kernel **kernel, bool take_ownership,
                                      b2nd_exec_op root_op,
                                      const b2nd_exec_reduce_opts *opts,
                                      me_dtype accumulator, bool has_where,
                                      double ddof, b2nd_exec_plan **out,
                                      me_error *error);
#endif
