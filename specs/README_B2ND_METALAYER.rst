B2ND Metalayer Format
=====================

This is a `metalayer <https://www.blosc.org/posts/blosc-metalayers/>`_ on top of a Blosc2
`CFrame <https://github.com/Blosc/c-blosc2/blob/main/README_CFRAME_FORMAT.rst>`_ or
`SFrame <https://github.com/Blosc/c-blosc2/blob/main/README_SFRAME_FORMAT.rst>`_
that is meant for storing multidimensional information.

Specifically, this metalayer is named 'b2nd' and follows this format::

    |-0-|-1-|-2-|-3-|~~~~~~~~~~~~~~~~|---|~~~~~~~~~~~~~~~~|---|~~~~~~~~~~~~~~~~|
    | 9X| v | nd| 9X| shape          | 9X| chunkshape     | 9X| blockshape     |
    |---|---|---|---|~~~~~~~~~~~~~~~~|---|~~~~~~~~~~~~~~~~|---|~~~~~~~~~~~~~~~~|
      ^   ^   ^   ^                    ^                    ^
      |   |   |   |                    |                    |
      |   |   |   |                    |                    +--[msgpack] fixarray with X=nd elements
      |   |   |   |                    +--[msgpack] fixarray with X=nd elements
      |   |   |   +--[msgpack] fixarray with X=nd elements
      |   |   +--[msgpack] positive fixnum for the number of dimensions (up to 127)
      |   +--[msgpack] positive fixnum for the metalayer format version (up to 127)
      +---[msgpack] fixarray with X=7 elements

The `shape` section is meant to store the actual shape info::

    |---|--8 bytes---|---|--8 bytes---|~~~~~|---|--8 bytes---|
    | d3| first_dim  | d3| second_dim | ... | d3| nth_dim    |
    |---|------------|---|------------|~~~~~|---|------------|
      ^                ^                      ^
      |                |                      |
      |                |                      +--[msgpack] int64
      |                +--[msgpack] int64
      +--[msgpack] int64


Next, the `chunkshape` section is meant to store the actual chunk shape info::

    |---|--4 bytes---|---|--4 bytes---|~~~~~|---|--4 bytes---|
    | d2| first_dim  | d2| second_dim | ... | d2| nth_dim    |
    |---|------------|---|------------|~~~~~|---|------------|
      ^                ^                      ^
      |                |                      |
      |                |                      +--[msgpack] int32
      |                +--[msgpack] int32
      +--[msgpack] int32


Next, the `blockshape` section is meant to store the actual block shape info::

    |---|--4 bytes---|---|--4 bytes---|~~~~~|---|--4 bytes---|
    | d2| first_dim  | d2| second_dim | ... | d2| nth_dim    |
    |---|------------|---|------------|~~~~~|---|------------|
      ^                ^                      ^
      |                |                      |
      |                |                      +--[msgpack] int32
      |                +--[msgpack] int32
      +--[msgpack] int32

Finally, the `dtype` section is meant to store the data type information::

    |---|---|--4 bytes---|--------------|
    | XX| db| dtype_len  | dtype_string |
    |---|---|------------|--------------|
      ^   ^
      |   |
      |   +--[msgpack] str32
      +--[msgpack] positive fixint (7-bit integer). dtype_format; 0 means NumPy format.

The 0 value for dtype_format means that the dtype_string field follows the NumPy convention
(e.g. an `int32_t` dtype is represented as "<i4").  For more examples on NumPy dtype specs, see
https://numpy.org/doc/stable/reference/arrays.dtypes.html#arrays-dtypes-constructing.

BF16 arrays
-----------

BF16 arrays use the NumPy-format descriptors ``<bfloat16``
and ``>bfloat16`` with a two-byte typesize. Both byte orders can be
stored and retrieved. Native matrix and tensor contractions accept native-endian inputs,
accumulate in FP32, and round once for a BF16 destination. FP32 ingestion uses
round-to-nearest, ties-to-even. Lossless storage accepts all BF16 bit
patterns, including signed zeros and NaN payloads.

NF12 version 1 uses codec ID 41 on this branch. To migrate an experimental
ID 246 frame, use the experimental build to export the BF16 words and copy
the shape, byte order, and any application metadata. Create a separate ID 41
frame, verify its decoded words against the export, then switch readers.
ID 246 remains available for applications in the user codec range. With plugins enabled, select
``BLOSC_CODEC_NF12`` in b2nd compression parameters. The standard defaults
select an identity filter pipeline and unsplit blocks for this codec.
The codec treats pairs of input bytes as little-endian words. A big-endian
array still round-trips verbatim, but its exponent locality may differ.

For an uncompressed block of ``8*G + T`` words, the payload consists of
two header bytes (version 1 and exponent base 1 through 239), followed by
``G`` slots of 12 bytes, one 16-byte copy for each escaped group and
``2*T`` verbatim tail bytes. Each slot begins with four metadata bytes,
one per consecutive pair of words, followed by eight low bytes. For
relative exponents ``e0``, ``e1`` in [0, 15], metadata bits 7 and 6
hold the two signs, bits 2:0 hold ``e0 >> 1`` and bits 5:3 hold
``e1 >> 1``. Each low byte holds the low exponent bit above the seven
fraction bits. All four metadata bytes zero signal an escape. The next
four bytes hold its zero-based little-endian index in the escape area.
The encoder zeroes the last four bytes of that slot. It chooses the lowest
base that maximizes directly encodable groups, accounting for marker
collisions. Blosc stores a raw block when encoding gives no saving.
The codec has no secondary compressor. See the golden block in
``plugins/codecs/nf12/test_nf12.c`` for a byte-level example.
