NF12 storage for BF16
=====================

NF12 stores existing two-byte BF16 values losslessly. A group of eight
ordinary values uses twelve bytes when its exponents fit the block's
sixteen-exponent window. Other groups escape verbatim. Blocks that would
expand use Blosc's raw storage. Every BF16 bit pattern round-trips,
including NaN payloads, subnormals, and signed zeros.

With plugins enabled, select ``BLOSC_CODEC_NF12`` in the compression
parameters for a BF16 b2nd array. Use native-endian BF16 for computation.
The default NF12 pipeline uses no filters and unsplit blocks. Full-width
row blocks allow GEMV and GEMM to consume encoded weights directly.
For batch-first projections, workers can process disjoint weight rows within
a single destination chunk. The chunk is encoded once after all its rows
are complete. Other layouts can use ordinary b2nd decoding. NF12 can also store a BF16
result after FP32 accumulation and one final rounding.

NF12 trades a predictable group size and cheap random block access for
less compression on repetitive data than a general-purpose codec may
achieve. It has no secondary compressor. The version 1 byte layout, dtype
descriptors and migration from the experimental ID are specified in
``specs/README_B2ND_METALAYER.rst``. The codec ID in this branch is 41.
