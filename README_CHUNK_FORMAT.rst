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

    :``2``:
        Blosc1.
    :``3``:
        Blosc2 2.0.0-alpha.
    :``4``:
        Blosc2 2.0.0-beta1.
    :``5``:
        Blosc2 2.0.0 (stable) and after; written by chunks without newer features.
    :``6``:
        Variable-length blocks.
    :``7``:
        Chained chunks (see `Chained chunks`_); such chunks may set `blosc2_flags2` bits other than bit 0.

:versionlz:
    (``uint8``) Version of the *format* of the internal compressor used (normally always 1).

:flags and compressor enumeration:
    (``bitfield``) The flags of the buffer

    :bit 0 (``0x01``):
        Whether the byte-shuffle filter has been applied or not.
    :bit 1 (``0x02``):
        Whether the internal buffer is a pure memcpy or not.  As the payload never
        goes through the codec, this encoding must not be combined with a codec that
        declares an expansion (see `Bypass encodings and expansion-declaring codecs <bypass-encodings_>`_).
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
        Reserved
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

        Special values are materialized by readers without invoking the codec, so they must not be combined with a codec that declares an expansion (see `Bypass encodings and expansion-declaring codecs <bypass-encodings_>`_).
    :bit 7 (``0x80``):
        Indicate whether codec has been instrumented or not.

:blosc2_flags2:
    (``bitfield``) Secondary flags for a Blosc2 buffer.

    :bit 0 (``0x01``):
        Whether the chunk uses variable-length blocks or not.
    :bit 1 (``0x02``):
        Whether the chunk carries a codec chain (a second, outer codec processed every block); see `Chained chunks`_.
    :bits 2 to 7:
        Reserved.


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

There are a couple of special cases for `int32_t csize`.  If zero, that means that the stream is fully made of zeros, *and* there is not a `cdata` section. The actual size of the stream is inferred from `blocksize` and whether or not the block is split.
If it is equal to the uncompressed size of the stream, the stream is a raw copy of the block: `cdata` holds exactly those bytes and readers copy them verbatim. Writers use this encoding when the codec could not compress the stream at all.
If negative, the stream is stored like this::

    +=======+=======+=======+
    | csize | token | cdata |
    +=======+=======+=======+

where **token** is a byte for providing different meanings to `int32_t csize`:

:bit 0:
    Repeated byte (stream is a run-length of bytes). This byte, representing the repeated value in the stream, is encoded in the LSB of the `int32_t csize`. In this case there is not a `cdata` section. Note that repeated zeros cannot happen here (already handled by the `csize == 0` case above).
:bits 1 and 2:
    Unused; writers must emit 0.  (Chaining of two codecs is encoded at the chunk level, not per stream; see `Chained chunks`_.)
:bits 3, 4 and 5:
    Unused; writers must emit 0.
:bits 6 and 7:
    Reserved for future use.

A stream whose `csize` is *larger* than its uncompressed size is legal when the chunk's codec has declared an expansion (e.g. an encryption tag appended to the payload): `cdata` then holds `csize` bytes that are passed to the codec as-is.  Codecs that declare an expansion must never emit a stream whose `csize` equals its uncompressed size: it would be indistinguishable from the raw-copy encoding above, so writers refuse it.

Codecs can also observe *where* the stream they are processing lives.  Through the extended codec callbacks (``blosc2_codec_encoder2_cb`` / ``blosc2_codec_decoder2_cb``) a codec receives the coordinates of its stream: ``nchunk`` (the index of the chunk inside its schunk, or -1 when the operation is not attached to a schunk), ``nblock`` (the index of the block inside the chunk) and ``nstream`` (the position of the stream inside the block, non-zero only when the block is split).  The coordinates are derived from the logical position of the stream and are never stored in the chunk, so this is not a format change.  Codecs may use them to derive per-stream values deterministically: e.g. an encryption codec can bind every stream to its position by deriving its nonce from (key, nchunk, nblock, nstream) instead of storing a nonce per stream, so a stream spliced from another position fails authentication.

.. _bypass-encodings:

.. note::
    **Bypass encodings and expansion-declaring codecs**

    The zero-length (`csize == 0`), token (negative `csize`) and raw-copy (`csize` == uncompressed size) stream encodings, the special values of `blosc2_flags` (bits 4-6) and the pure-memcpy flag (`flags` bit 1) all materialize data at the reader *without invoking the codec*.  That is fine for ordinary codecs, but a chunk whose codec declares an expansion (e.g. an encryption tag) must never use them: the data would bypass the codec entirely (for encryption, leaking unauthenticated plaintext).  Writers therefore refuse to produce such chunks, and readers refuse to decode them — an honest writer never emits the combination, so a chunk containing it is corrupt or forged.  Both fail with ``BLOSC2_ERROR_CODEC_EXPANSION``.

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

.. _chained chunks:

**Chained chunks**

When `blosc2_flags2` bit 1 is set, the chunk carries a *codec chain*: every block was first processed by the codec
named in the chunk header (the *inner* codec), and the resulting bytes were then processed by a second, *outer*
codec.  Writers set chunk format version 7 for such chunks; the chained bit is only meaningful on version-7 chunks,
and readers older than version 7 reject them with ``BLOSC2_ERROR_VERSION_SUPPORT``.

Each block region then holds the outer codec's output for that block's complete inner bytes — exactly the bytes the
block would contain without chaining, its full layout of compressed data streams (including any run-length or
raw-copy streams) preserved inside.  Block lengths need no new bookkeeping: they are derived from `bstarts` and
`cbytes` as usual, or from the per-block entries in variable-length-block chunks.  The two variants compose: a
chained chunk using variable-length blocks carries version 7 with both `blosc2_flags2` bits 0 and 1 set.

The identity of the outer codec is not stored in the chunk.  It is a parameter of the decoding operation, supplied
together with the rest of the outer codec's parameters (e.g. key material), either from the super-chunk or directly
by the caller.  Readers cannot decode a chained chunk without it, and a chunk whose chained bit disagrees with the
operation's chain state is rejected.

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
