Blosc/Blosc2 Chunk Format
=========================

A regular chunk is composed of a header and a blocks section::

    +---------+--------+
    |  header | blocks |
    +---------+--------+

Also, there are the so-called lazy chunks that do not have the actual compressed data,
but only meta-information about how to read it. Lazy chunks typically appear when reading
data from persistent media.  A lazy chunk has header and bstarts sections in place and
in addition, an additional trailer for allowing to read the data blocks::

    +---------+---------+---------+
    |  header | bstarts | trailer |
    +---------+---------+---------+

All these sections are described below.  Note that the bstarts section is described as
part of the blocks section.

*Note:* All integer types in this document are stored in little endian.


Header
------

Blosc (as of version 1.0.0) has the following 16 byte header that stores
information about the compressed chunk::

    |-0-|-1-|-2-|-3-|-4-|-5-|-6-|-7-|-8-|-9-|-A-|-B-|-C-|-D-|-E-|-F-|
      ^   ^   ^   ^ |     nbytes    |   blocksize   |     cbytes    |
      |   |   |   |
      |   |   |   +--typesize
      |   |   +------flags
      |   +----------versionlz
      +--------------version

Starting in Blosc 2.0.0, there is an extension of the header above that allows
for encoding blocks with a filter pipeline::

  1+|-0-|-1-|-2-|-3-|-4-|-5-|-6-|-7-|-8-|-9-|-A-|-B-|-C-|-D-|-E-|-F-|
    |     filters           | ^ | ^ |     filters_meta      | ^ | ^ |
                              |   |                           |   |
                              |   +- compcode_meta            |   +-blosc2_flags
                              +- user-defined codec           +-blosc2_flags2

:version:
    (``uint8``) Blosc format version.

    :``1``:
        Blosc pre-1.0 (obsolete).
    :``2``:
        Blosc1.
    :``3``:
        Blosc2 2.0.0-alpha.
    :``4``:
        Blosc2 2.0.0-beta1.
    :``5``:
        Blosc2 2.0.0 (stable) and after.
    :``6``:
        The reader must understand variable-length blocks.
    :``7``:
        The reader must validate `blosc2_flags2` (rejecting bits it does not
        implement) and must understand wrapped chunks.

    Blosc2 will write version 5 if no optional features are used, version 6 if only
    variable-length blocks are used, and version 7 if any other optional feature is used
    (like wrapped chunks).

:versionlz:
    (``uint8``) Version of the *format* of the internal compressor used (normally always 1).

:flags and compressor enumeration:
    (``bitfield``) The flags of the buffer

    :bit 0 (``0x01``):
        Whether the byte-shuffle filter has been applied or not.
    :bit 1 (``0x02``):
        Whether the internal buffer is a pure memcpy or not.
    :bit 2 (``0x04``):
        Whether the bit-shuffle filter has been applied or not.
    :bit 3 (``0x08``):
        Whether the delta codec has been applied or not.
    :bit 4 (``0x10``):
        If set, blocks are *not* split into multiple compressed data streams.
    :bit 5 (``0x20``):
        Part of the enumeration for compressors.
    :bit 6 (``0x40``):
        Part of the enumeration for compressors.
    :bit 7 (``0x80``):
        Part of the enumeration for compressors.

    Note:: If both bit 0 and bit 2 are both set, that means that an
        extended header (see above) is used.

    The last three bits form an enumeration that allows for the use of alternative compressors.

    :``0``:
        ``blosclz``
    :``1``:
        ``lz4`` or ``lz4hc``
    :``2``:
        reserved (slot previously occupied by ``snappy`` and free now)
    :``3``:
        ``zlib``
    :``4``:
        ``zstd``
    :``5``:
        ``blosc2lz`` (codec ID 6, format version 1). Uses the extended header,
        one stream per block, zero codec metadata and no outer filters.
    :``6``:
        The compressor is defined in the user-defined codec slot (see below).
    :``7``:
        The compressor is defined in the super-chunk.

:typesize:
    (``uint8``) Number of bytes for the atomic type.

:nbytes:
    (``int32``) Uncompressed size of the buffer (this header is not included).

:blocksize:
    (``int32``) Size of internal blocks for regular chunks.

    When `blosc2_flags2` bit 0 is set, this field stores the number of blocks in the chunk instead.

:cbytes:
    (``int32``) Compressed size of the buffer (including this header).

:filters:
    (``uint8``) Filter ID.

    :``0``:
        No shuffle (for compatibility with Blosc1).
    :``0``:
        No filter.
    :``1``:
        Byte-wise shuffle.
    :``2``:
        Bit-wise shuffle.
    :``3``:
        Delta filter.
    :``4``:
        Truncate precision filter.
    :``5``:
        Sentinel. IDs larger than this are either global registered or user-defined filters.

    The filter pipeline has 6 reserved slots for the filters IDs. They are applied sequentially
    to the chunk according to their index (in increasing order). The type of filter applied is
    specified by the ID. Each ID has an associated field in `filters_meta` that can contain metadata
    about the filter.

:udcodec:
    (``uint8``) User-defined codec identifier.

:compcode_meta:
    (``uint8``) Compression codec metadata.

    Metadata associated with the compression codec.

:filters_meta:
    (``uint8``) Filter metadata associated to each filter ID.

    Metadata associated with the filter ID.

:blosc2_flags:
    (``bitfield``) The flags for a Blosc2 buffer.

    :bit 0 (``0x01``):
        Whether the codec uses dictionaries or not.
    :bit 1 (``0x02``):
        Whether the header is extended with +32 bytes coming right after this byte.
    :bit 2 (``0x04``):
        Whether the codec is stored in a byte previous to this compressed buffer
        or it is in the global `flags` for chunk.
    :bit 3 (``0x08``):
        Whether the chunk is 'lazy' or not.
    :bits 4, 5 and 6:
        Indicate special values for the entire chunk.
            :``0``:
                No special values.
            :``1``:
                A run of zeros.
            :``2``:
                A run of NaN (Not-a-Number) floats (whether f32 or f64 depends on typesize).
            :``3``:
                Run-length of a value that follows the header (i.e. no blocks section).
            :``4``:
                Values that are not initialized.
            :``5``:
                Reserved.
            :``6``:
                Reserved.
            :``7``:
                Reserved.

        Special values are materialized by readers without invoking the codec, so they must not be combined with an
        outer codec (see `Wrapped chunks`_).
    :bit 7 (``0x80``):
        Indicate whether codec has been instrumented or not.

:blosc2_flags2:
    (``bitfield``) Secondary flags for a Blosc2 buffer.

    :bit 0 (``0x01``):
        Whether the chunk uses variable-length blocks or not.
    :bit 1 (``0x02``):
        Whether every block is wrapped; see `Wrapped chunks`_.
    :bits 2 to 4 (``0x1c``):
        Secondary compression for every block. The three-bit value is zero for none,
        or one plus the selected codec's format code: 1 BloscLZ, 2 LZ4, 4 ZLIB,
        5 ZSTD. LZ4HC writes 2. Readers must reject reserved values 3, 6 and 7
        with ``BLOSC2_ERROR_VERSION_SUPPORT``. A nonzero selector requires chunk
        version 7. See `Secondary compression`_.
    :bits 5 to 7:
        Reserved for future optional features.  Readers must reject chunks that carry bits they
        do not implement (with ``BLOSC2_ERROR_VERSION_SUPPORT``).


Blocks
------

The blocks section is composed of a list of offsets to the start of each block, an optional dictionary to aid in
compression, and finally a list of compressed data streams::

    +=========+======+=========+
    | bstarts | dict | streams |
    +=========+======+=========+

For regular chunks, each block is equal-sized as specified by the `blocksize` header field. The size of the last
block can be shorter or equal to the rest.

When `blosc2_flags2` bit 0 is set, the chunk uses variable-length blocks instead:

- `blocksize` in the header stores the number of blocks
- each block still has one entry in `bstarts`
- each block is stored in a single compressed stream

**Block starts**

The *block starts* section contains a list of offsets `int32 bstarts` that indicate where each block starts in the
chunk. These offsets are relative to the start of the chunk and point to the start of one or more compressed
data streams containing the contents of the block::

    +=========+=========+========+=========+
    | bstart0 | bstart1 |   ...  | bstartN |
    +=========+=========+========+=========+

**Dictionary (optional)**

*Only for C-Blosc2*

Dictionaries are small datasets that are known to be repeated a lot and can help to compress data in blocks better.
The dictionary section contains the size of the dictionary `int32_t dsize` followed by the dictionary data::

    +=======+=================+
    | dsize | dictionary data |
    +=======+=================+

**Compressed Data Streams**

Compressed data streams are the compressed set of bytes that are passed to codecs for decompression. For regular
chunks, each compressed data stream (`uint8_t* cdata`) is stored with the size of the stream (`int32_t csize`)
preceding it::

    +=======+=======+
    | csize | cdata |
    +=======+=======+

There are a couple of special cases for `int32_t csize`.  If zero, that means that the stream is fully made of zeros, *and* there is not a `cdata` section; the actual size of the stream is inferred from `blocksize` and whether or not the block is split.
If it is equal to the uncompressed size of the stream, the stream is a raw copy of the block: `cdata` holds exactly those bytes and readers copy them verbatim; writers use this encoding when the codec could not compress the stream at all.
If negative, the stream is stored like this::

    +=======+=======+=======+
    | csize | token | cdata |
    +=======+=======+=======+

where **token** is a byte for providing different meanings to `int32_t csize`:

:bit 0:
    Repeated byte (stream is a run-length of bytes). This byte, representing the repeated value in the stream, is encoded in the LSB of the `int32_t csize`. In this case there is not a `cdata` section. Note that repeated zeros cannot happen here (already handled by the `csize == 0` case above).
:bits 1 to 7:
    Reserved (writers must emit 0 and readers must reject nonzero).

In all cases a stream's `csize` never exceeds the uncompressed size of the stream.

If bit 4 of the `flags` header field is set, each block is stored in a single data stream::

    +=========+
    | stream0 |
    +=========+
    | block0  |
    +=========+

If bit 4 of the `flags` header is *not* set, each block can be stored using multiple data streams::

    +=========+=========+=========+=========+
    | stream0 | stream1 |    ...  | streamN |
    +=========+=========+=========+=========+
    | block0                                |
    +=========+=========+=========+=========+

The uncompressed size for each block is equivalent to the `blocksize` field in the header, with the exception
of the last block which may be equal to or less than the `blocksize`.

For variable-length-block chunks (`blosc2_flags2` bit 0 set), each block is always stored in a single stream::

    +=========+
    | stream0 |
    +=========+
    | block0  |
    +=========+

In this variant:

- `csize` stores the uncompressed size of the block
- the compressed size is derived from adjacent entries in `bstarts` and the end of the chunk
- the special `csize == 0` and `csize < 0` encodings are not used

**Blosc2LZ block tag**

Each Blosc2LZ payload starts with a one-byte tag. Raw copies and runs encoded
by the enclosing chunk have no tag.

* Bits 0–1 select the layout. 0 means no shuffle, 1 means byte shuffle,
  2 means bitshuffle and 3 is reserved.
* Bit 2 enables ByteDelta. Bitshuffle requires this bit to be zero.
* Bits 3–5 select the encoding. 0 means extended LZ, 1 means palette,
  2 means sparse gaps, 3 means independent byte planes and 4 means
  separate gap and value streams. Values 5–7 are reserved.
* Bits 6–7 must be zero.

A tag of ``0x00`` denotes extended LZ without filters.

**Blosc2LZ independent byte planes**

Block encoding 3 contains one plane per byte of the element. Each plane
starts with a mode byte and a little-endian 24-bit payload size. Modes 0,
1 and 3 store raw bytes, extended LZ and signed steps respectively. Mode 4
uses Huffman coding directly. Mode 5 starts with a little-endian 24-bit
step stream length followed by Huffman-coded signed steps. Mode 2 and
values above 5 are reserved. Each Huffman payload must shrink its input.
Its decoded length is at least 256 bytes and at most the plane length,
with an upper limit of 16,777,215 bytes.

The Huffman payload stores one literal byte, then eleven one-byte counts
of codes of lengths 1 through 11, followed by the distinct byte values in
canonical code order. Codes start at zero. At each length, assign consecutive
codes in the listed order and shift the next code left by one for the next
length. The codes must exactly fill the prefix tree.

Three little-endian 24-bit byte counts give the sizes of the first three
bitstreams. The fourth occupies the rest of the payload. For a decoded
length of ``N`` bytes including the literal, the first three streams each
decode to ``floor((N - 1) / 4)`` consecutive bytes and the last decodes the
remainder. Codes are packed most significant bit first. Each stream ends
with zero to seven zero padding bits.

.. _secondary compression:

**Secondary compression**

With a secondary codec, each block region contains an ``int32`` inner length followed
by one independent BloscLZ block, LZ4 block, zlib stream or Zstandard frame,
without a dictionary. A reader built without the selected codec reports
``BLOSC2_ERROR_CODEC_SUPPORT``. The secondary decoder must produce exactly the inner
length. For regular blocks these bytes include all primary stream headers and data.
For variable-length blocks the original four-byte uncompressed size precedes the
inner length, and only the primary stream data undergoes secondary
compression. Each entry in ``bstarts`` points to the first byte of its block region.
For an inner length ``n``, writers must limit the zlib stream or Zstandard frame
to ``n + floor(n / 8) + 64`` bytes.

Writers keep the secondary codec only when all blocks encode and the complete chunk
shrinks before encryption, including length fields. Otherwise they clear the selector for
the whole chunk. Pure-memcpy, empty and special-value chunks have a zero selector.

.. _wrapped chunks:

**Wrapped chunks**

When `blosc2_flags2` bit 1 is set, the chunk is *wrapped*. The outer codec processes
each block after primary and optional secondary compression.

Each block region then holds the outer codec's output for that block's complete inner bytes, with the
full stream layout preserved inside the envelope.

For variable-length-block chunks (`blosc2_flags2` bit 0 also set) the layout differs: the stream
header (`csize`) stays in cleartext at the start of the block region, and only the stream data
(`cdata`) is processed by the outer codec::

    +============+==================+
    | int32 size | outer cdata      |
    +============+==================+

`size` is the block's uncompressed size, exactly the `csize` of unwrapped variable-length-block
chunks.  It is handed to the outer codec as *associated data*: the codec must authenticate it
together with the enveloped bytes, so a forged `size` fails authentication.  The compressed span
of the block is still derived from adjacent entries in `bstarts` and the end of the chunk
(including the cleartext header).  The decoded output of the outer codec is the stream data
alone. With secondary compression, the inner length and secondary data are inside the
envelope. Append the single masked selector byte (``blosc2_flags2 & 0x1c``) to the associated
data after the cleartext size, if present. A zero selector adds no associated data.

- A wrapped chunk must not use the special values of `blosc2_flags` (bits 4-6) or the pure-memcpy flag
  (`flags` bit 1); readers reject such chunks with ``BLOSC2_ERROR_CODEC_EXPANSION``.
- The outer codec must implement the extended `encoder2`/`decoder2` callbacks and authenticate
  every associated-data byte it is given; this is part of the codec contract for the outer slot.
- The identity of the outer codec is not stored in the chunk.

Trailer
-------

This is an optional section, mainly for lazy chunks use.  A lazy chunk is similar to a regular one, except that
only the meta-information has been loaded.  The actual data from blocks is 'lazily' only loaded on demand.
This allows for improved selectivity, and hence less input bandwidth demands, during partial chunk reads
(e.g. `blosc1_getitem`) from data that is on disk.  Both regular chunks and variable-length-block
(VL-blocks) chunks support lazy loading; the trailer format is identical for both.

It is arranged like this::

    +=========+=========+========+========+=========+
    | nchunk  | offset  | bsize0 |   ...  | bsizeN |
    +=========+=========+========+========+=========+

:nchunk:
    (``int32_t``) The number of the chunk in the super-chunk.

:offset:
    (``int64_t``) The offset of the chunk in the frame (contiguous super-chunk).

:bsize0 .. bsizeN:
    (``int32_t``) The sizes in bytes for every block.
