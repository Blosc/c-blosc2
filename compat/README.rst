Compressed datafiles for testing backward/forward compatibility
===============================================================

The files here have been created with different versions of the C-Blosc library and are meant to test backward/forward compatibility among different versions of the library.

``vlblocks-lz4-unequal-3.0.0.b2frame`` was written with C-Blosc2 3.0.0
and LZ4 1.10.0.  Its two chunks contain blocks of 10, 130 and 240 bytes,
then 490, 350, 440 and 40 bytes.  The other VL-block fixtures use
500-byte blocks throughout.

To reproduce it, build this directory's ``filegen-vl.c`` against the
3.0.0 headers and library and write to a scratch file::

  ./filegen-vl compress lz4 unequal.b2frame --unequal-blocks
  ./filegen-vl decompress unequal.b2frame
