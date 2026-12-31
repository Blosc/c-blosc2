# Announcing C-Blosc2 4.0.0.alpha1

We are pleased to share the first alpha of C-Blosc2 4.0. This
release is for developers who want to try the new C APIs and test their
applications with 4.0. We continue to maintain 3.x as the stable series.

## What is new?

- **Native stores.** Organize compressed data as key/value pairs or a
  hierarchy of groups and leaves. EmbedStore, DictStore and TreeStore are
  now available from C through `stores.h`.
- **Computing on compressed arrays.** Configure CMake with
  `-DBLOSC2_BUILD_COMPUTE=ON` to try expressions, reductions, grouping,
  random sampling and matrix products. The default build keeps the focus
  on compression and storage.
- **Optional second compression pass.** Try a second codec on the output
  of the first. C-Blosc2 keeps the result only when the whole chunk shrinks.

## Trying the alpha

[Download the source](https://github.com/Blosc/c-blosc2/archive/refs/tags/v4.0.0.alpha1.tar.gz)
and read the [release notes](https://github.com/Blosc/c-blosc2/blob/v4.0.0.alpha1/RELEASE_NOTES.md).
This alpha is available as source only.

The shared library ABI has changed. Rebuild applications and plugins
against the 4.0 headers and library. To share data with 3.x readers,
leave secondary compression and block wrapping disabled.

We especially welcome feedback on reading existing 3.x data, integrating
the new store APIs and using the optional compute engine. Please share
your experience on the [Blosc mailing list](https://groups.google.com/g/blosc)
or [open an issue](https://github.com/Blosc/c-blosc2/issues).

Enjoy Data!

The Blosc Development Team
