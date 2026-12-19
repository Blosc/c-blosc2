/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#ifndef B2ND_EXTENDED_H
#define B2ND_EXTENDED_H
#include "b2nd_exec.h"

b2nd_exec_status_t b2nd_extended_run(const b2nd_exec_node_t *nodes, size_t count,
                                      const b2nd_source_t *sources, size_t ninputs,
                                      b2nd_exec_dtype_t result, const void *initial,
                                      void *dst, size_t bytes, unsigned *flags, b2nd_sink_write_fn write);
#endif
