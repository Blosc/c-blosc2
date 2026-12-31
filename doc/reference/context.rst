Context
=======

In Blosc 2 there is a special `blosc2_context` struct that is created from
compression and decompression parameters. This allows the compression and
decompression to happen in multithreaded scenarios, without the need for
using the global lock.

..
  .. doxygenstruct:: blosc2_cparams
..
    :members:
..
  .. doxygenvariable:: BLOSC2_CPARAMS_DEFAULTS

.. doxygenstruct:: blosc2_dparams
   :members:
.. doxygenvariable:: BLOSC2_DPARAMS_DEFAULTS

.. doxygenfunction:: blosc2_create_cctx

.. doxygenfunction:: blosc2_set_prefilter_full_write

.. doxygenfunction:: blosc2_create_dctx

.. doxygenfunction:: blosc2_free_ctx

.. doxygenfunction:: blosc2_compress_ctx

.. doxygenfunction:: blosc2_decompress_ctx

.. doxygenfunction:: blosc2_vlcompress_ctx
.. doxygenfunction:: blosc2_vldecompress_ctx
.. doxygenfunction:: blosc2_vldecompress_block_ctx
.. doxygenfunction:: blosc2_vldecompress_block_into_ctx
.. doxygenfunction:: blosc2_vlblock_get_nbytes_ctx
.. doxygenfunction:: blosc2_vlchunk_get_nblocks

.. doxygenfunction:: blosc2_set_maskout

.. doxygenfunction:: blosc2_getitem_ctx
.. doxygenfunction:: blosc2_getitem_bytes_ctx

.. doxygenfunction:: blosc2_ctx_get_cparams

.. doxygenfunction:: blosc2_ctx_get_dparams

.. doxygenfunction:: blosc2_ctx_set_blosc1_format
.. doxygenfunction:: blosc2_ctx_get_blosc1_format

.. doxygenfunction:: blosc2_get_blosc2_cparams_defaults
.. doxygenfunction:: blosc2_get_blosc2_dparams_defaults

.. doxygenfunction:: blosc2_error_string
.. doxygenfunction:: print_error
