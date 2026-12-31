Plugins
=======

Filters
-------

.. doxygentypedef:: blosc2_filter_forward_cb
.. doxygentypedef:: blosc2_filter_backward_cb

.. doxygenstruct:: blosc2_filter
   :members:

.. doxygenfunction:: blosc2_register_filter

Codecs
------

.. doxygentypedef:: blosc2_codec_encoder_cb
.. doxygentypedef:: blosc2_codec_decoder_cb

.. doxygenstruct:: blosc2_codec
   :members:

.. doxygenfunction:: blosc2_register_codec

Tuners
------

.. doxygenstruct:: blosc2_tuner
   :members:

.. doxygenfunction:: blosc2_register_tuner


IO backends
-----------

.. doxygentypedef:: blosc2_open_cb
.. doxygentypedef:: blosc2_close_cb
.. doxygentypedef:: blosc2_write_cb
.. doxygentypedef:: blosc2_read_cb
.. doxygentypedef:: blosc2_truncate_cb


.. doxygenstruct:: blosc2_io_cb
   :members:

.. doxygenstruct:: blosc2_io
   :members:

.. doxygenstruct:: blosc2_stdio_params
   :members:

.. doxygenfunction:: blosc2_register_io_cb

.. doxygenfunction:: blosc2_get_io_cb

Standard file callbacks
+++++++++++++++++++++++

The default file backend uses these callbacks for streams opened through
``blosc2_io``.  The read and write positions are byte offsets in the file.

.. doxygenfunction:: blosc2_stdio_open
.. doxygenfunction:: blosc2_stdio_size
.. doxygenfunction:: blosc2_stdio_read
.. doxygenfunction:: blosc2_stdio_write
.. doxygenfunction:: blosc2_stdio_truncate
.. doxygenfunction:: blosc2_stdio_close
.. doxygenfunction:: blosc2_stdio_destroy

Memory-mapped file callbacks
++++++++++++++++++++++++++++

Use the memory-mapped backend with ``blosc2_stdio_mmap`` parameters.
Keep the mapping alive while accessing data borrowed from the file.

.. doxygenfunction:: blosc2_stdio_mmap_open
.. doxygenfunction:: blosc2_stdio_mmap_size
.. doxygenfunction:: blosc2_stdio_mmap_read
.. doxygenfunction:: blosc2_stdio_mmap_write
.. doxygenfunction:: blosc2_stdio_mmap_truncate
.. doxygenfunction:: blosc2_stdio_mmap_close
.. doxygenfunction:: blosc2_stdio_mmap_destroy
