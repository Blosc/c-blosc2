/* Reuse benchmark data/plan fixtures, not its transport implementation. */
#define main prototype_fixture_main
#include "../exec-prefilter-min/main.c"
#undef main

int main(void) {
    blosc2_init();
    for (int jit = 0; jit < 2; jit++) {
        for (int reduction = 0; reduction < 2; reduction++) {
            map_output = !reduction;
            b2nd_exec_plan *plan = prepare(jit != 0, false);
            b2nd_exec_schedule *schedule = specialize(plan, 1027, 13);
            double values[1027], actual[1029], expected[1027];
            for (size_t i = 0; i < 1027; i++) values[i] = (double)i;
            uint64_t snan = UINT64_C(0x7ff0000000001234);
            memcpy(values + 14, &snan, sizeof(snan));
            b2nd_array_t *array = make_array(values, 1027, 47, 13);
            poison_padding(array);
            const b2nd_array_t *inputs[] = {array};
            b2nd_exec_jobs jobs = {sizeof(jobs), 4, 1 << 20};
            size_t bytes = reduction ? sizeof(double) : sizeof(expected);
            b2nd_exec_storage_report reference, report;
            me_error error = {0};
            assert(b2nd_exec_execute_arrays_ex(schedule, inputs, NULL, 1,
                (me_mut_buffer){expected, bytes}, 0, 64 << 20, 1 << 20,
                &jobs, &reference, &error) == ME_SUCCESS);
            actual[0] = actual[1028] = -77;
            int64_t current = array->sc->current_nchunk;
            fenv_t caller;
            assert(fegetenv(&caller) == 0);
            assert(feraiseexcept(FE_DIVBYZERO) == 0);
            int flags = fetestexcept(FE_ALL_EXCEPT);
            assert(b2nd_exec_execute_prefilter_arrays(schedule, inputs, NULL, 1,
                (me_mut_buffer){actual + 1, bytes}, 0, 64 << 20, 1 << 20,
                &jobs, &report, &error) == ME_SUCCESS);
            assert(fetestexcept(FE_ALL_EXCEPT) == flags);
            assert(fesetenv(&caller) == 0);
            assert(!memcmp(expected, actual + 1, bytes));
            assert(actual[0] == -77 && actual[1028] == -77);
            assert(report.execution.fp.flags == reference.execution.fp.flags);
            assert(report.execution.fp.supported == reference.execution.fp.supported);
            assert(array->sc->current_nchunk == current);
            actual[1] = -77;
            assert(b2nd_exec_execute_prefilter_arrays(schedule, inputs, NULL, 1,
                (me_mut_buffer){actual + 1, bytes}, ME_FP_INVALID, 64 << 20, 1 << 20,
                &jobs, &report, &error) == ME_ERR_EVAL);
            if (reduction) assert(actual[1] == -77);
            actual[1] = -77;
            assert(b2nd_exec_execute_prefilter_arrays(schedule, inputs, NULL, 1,
                (me_mut_buffer){actual + 1, bytes}, 0, 0, 1 << 20,
                &jobs, &report, &error) == ME_ERR_INVALID_ARG);
            assert(actual[1] == -77 && report.decodes == 0);
            uint8_t *saved = array->sc->data[0];
            array->sc->data[0] = NULL;
            assert(b2nd_exec_execute_prefilter_arrays(schedule, inputs, NULL, 1,
                (me_mut_buffer){actual + 1, bytes}, 0, 64 << 20, 1 << 20,
                &jobs, &report, &error) != ME_SUCCESS);
            array->sc->data[0] = saved;
            assert(actual[1] == -77 && report.decodes == 0);
            b2nd_free(array);
            b2nd_exec_schedule_free(schedule);
            b2nd_exec_plan_free(plan);
        }
    }
    blosc2_destroy();
    puts("shared prefilter: map/min, interpreter/JIT, FP, padding, budgets, missing payload: PASS");
    return 0;
}
