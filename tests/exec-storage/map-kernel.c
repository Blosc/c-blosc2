/* Reuse a prepared map without changing its owner or reduction semantics. */
#undef NDEBUG
#include "b2nd_exec_kernel.h"
#include <assert.h>

int main(void) {
    blosc2_init();
    assert(b2nd_plan_borrow_map_kernel(NULL) == NULL);
    b2nd_exec_input_spec_t input = {"x", B2ND_DTYPE_FLOAT64, 8};
    b2nd_exec_reduce_options_t sum_reduce = B2ND_EXEC_REDUCE_OPTIONS_INITIALIZER;
    sum_reduce.reduction = B2ND_REDUCTION_SUM;
    b2nd_expr_options_t options = B2ND_EXPR_OPTIONS_INITIALIZER;
    options.reduce = &sum_reduce;
    b2nd_plan_t *plan = NULL;
    b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
    assert(b2nd_plan_from_expr("x + 1", &input, 1, NULL, &options, &plan, &error) == B2ND_EXEC_SUCCESS);
    const me_kernel *kernel = b2nd_plan_borrow_map_kernel(plan);
    assert(kernel && kernel == b2nd_plan_borrow_map_kernel(plan));
    me_kernel_info info = ME_KERNEL_INFO_INITIALIZER;
    assert(me_describe(kernel, &info) == ME_SUCCESS);
    assert(info.cardinality == ME_ELEMENTWISE && info.output_dtype == ME_FLOAT64);
    double values[] = {1.0, 2.0, -3.0, -0.0}, actual[4];
    me_buffer buffer = {values, sizeof(values)};
    me_block block = ME_BLOCK_INITIALIZER;
    block.nitems = 4;
    assert(me_eval_block(kernel, &buffer, 1, (me_mut_buffer){actual, sizeof(actual)},
                         &block, NULL, NULL) == ME_SUCCESS);
    for (size_t i = 0; i < 4; i++) assert(actual[i] == values[i] + 1.0);
    /* Destruction of a separate borrowed wrapper must not free this kernel. */
    me_kernel *borrowed = (me_kernel *)kernel;
    b2nd_plan_t *wrapper = NULL;
    assert(b2nd_plan_from_kernel(&borrowed, false, NULL, &wrapper, &error) == B2ND_EXEC_SUCCESS);
    b2nd_plan_free(wrapper);
    assert(me_eval_block(kernel, &buffer, 1, (me_mut_buffer){actual, sizeof(actual)},
                         &block, NULL, NULL) == ME_SUCCESS);
    b2nd_plan_free(plan);

    b2nd_exec_node_t nodes[3] = {
        B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER};
    nodes[0].op = B2ND_OP_INPUT;
    nodes[0].dtype = B2ND_DTYPE_FLOAT64;
    nodes[0].itemsize = 8;
    nodes[1].id = 1;
    nodes[1].op = B2ND_OP_SUM;
    nodes[1].nargs = 1;
    nodes[2].id = 2;
    nodes[2].op = B2ND_OP_SUBTRACT;
    nodes[2].nargs = 2;
    nodes[2].args[1] = 1;
    b2nd_exec_graph_t graph = B2ND_EXEC_GRAPH_INITIALIZER;
    graph.nodes = nodes;
    graph.nnodes = 3;
    graph.ninputs = 1;
    graph.root = 2;
    plan = NULL;
    assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) == B2ND_EXEC_SUCCESS);
    assert(b2nd_plan_borrow_map_kernel(plan) == NULL);
    b2nd_plan_free(plan);

    /* A separately applied accumulator conversion is part of the map
     * contract; never export only the unconverted kernel. */
    me_input_spec slot = {"x", ME_FLOAT32, 4};
    me_signature signature = ME_SIGNATURE_INITIALIZER;
    signature.inputs = &slot;
    signature.ninputs = 1;
    me_kernel *narrow = NULL;
    assert(me_prepare_formula("x", &signature, NULL, &narrow, NULL) == ME_SUCCESS);
    b2nd_exec_reduce_options_t reduce = B2ND_EXEC_REDUCE_OPTIONS_INITIALIZER;
    reduce.reduction = B2ND_REDUCTION_SUM;
    reduce.accumulator = B2ND_DTYPE_FLOAT64;
    plan = NULL;
    assert(b2nd_plan_from_kernel(&narrow, true, &reduce, &plan, &error) == B2ND_EXEC_SUCCESS);
    assert(narrow == NULL && b2nd_plan_borrow_map_kernel(plan) == NULL);
    b2nd_plan_free(plan);
    blosc2_destroy();
    return 0;
}
