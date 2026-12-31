Stores
======

C-Blosc2 general purpose data stores.  The ``EmbedStore`` is a compact key/value
store built on top of a super-chunk that works as a standalone store.  The
``DictStore`` is a dictionary that always owns an inner ``EmbedStore`` and can
live in memory or on disk (a ``.b2z`` archive or a ``.b2d`` directory).  The
``TreeStore`` provides hierarchical paths and borrowed subtree views over the
same memory and disk backends and also always owns an inner ``EmbedStore``.

Paths and disk backends
-----------------------

TreeStore keys always use ``/`` as the hierarchy separator, including on Windows.
ZIP members use relative names with ``/`` separators; absolute names, backslashes,
empty components and ``.``/``..`` components in uncompressed file member names
are rejected when opening a B2Z.
DictStore retains its escaped representation of dictionary keys.
Its flat member names use ``-`` for ``/`` and ``%HH`` escapes for literal
hyphens, percent signs, colons, backslashes and other unsafe bytes. ASCII
uppercase letters are escaped to distinguish keys on case-insensitive filesystems.
A leading dot and the first letter of an otherwise literal DOS device name
are escaped too. This replaces the legacy ``\xHH`` representation,
which is not accepted by the current decoder. Python readers/writers must
use the same encoding when exchanging externalized DictStore values.

Externalized SChunks use ``.b2b`` when they have a ``batcharray`` metalayer,
``.b2nd`` when they have a ``b2nd`` metalayer, and ``.b2f`` otherwise. The
BatchArray marker takes precedence if both metalayers are present. DictStore
and TreeStore use the same selection for disk writes and ZIP buffer exports.

The stores produce member names, shared persistence coordinates disk and ZIP
operations, and ``ziputils`` handles the ZIP format without directory traversal.
The filesystem wrapper alone implements native path conversion and directory
enumeration. Member names are validated when opening/enumerating or extracting
external data, including Windows-specific component restrictions. Subsequent
path composition only joins strings and adapts separators; it does not revalidate
names or query filesystem metadata. Enumeration does not follow symbolic links
or Windows reparse points. Extraction rejects duplicate destination files.

Closing writable B2Z storage publishes the archive atomically, but retains
its working directory until the owning store is freed. Destruction closes the
EmbedStore's I/O resources (including mmap) before deleting that directory.
The archived ``embed.b2e`` contains only the logical frame bytes, excluding
any physical padding reserved by a writable mapping.

DictStore and TreeStore require a contiguous backing SChunk for a supplied
EmbedStore, regardless of whether the outer store uses memory, B2D or B2Z.
Their constructors reject non-contiguous EmbedStores without taking ownership
or creating the destination. Standalone EmbedStore storage remains unrestricted.

Values
------

.. doxygenstruct:: blosc2_store_value
   :members:

Use these helpers to set the value's tag, pointers and ownership flag.
The setters store the supplied pointers without copying the data.

.. doxygenfunction:: blosc2_store_value_set_schunk
.. doxygenfunction:: blosc2_store_value_set_remote
.. doxygenfunction:: blosc2_store_value_free

.. doxygenenumvalue:: BLOSC2_STORE_VALUE_SCHUNK

.. doxygenenumvalue:: BLOSC2_STORE_VALUE_REMOTE

.. doxygenenumvalue:: BLOSC2_STORE_OPEN_MODE_RDONLY

.. doxygenenumvalue:: BLOSC2_STORE_OPEN_MODE_WRONLY

.. doxygenenumvalue:: BLOSC2_STORE_OPEN_MODE_RDWR


.. _store-vlmeta:

Variable-length metadata
------------------------

The ``blosc2_store_vlmeta`` handle is a standalone collection of named,
variable-length byte buffers. It mirrors the variable-length metalayers of a
super-chunk, but it is not attached to a frame: entries live in an internal
hash map and each content is compressed independently with Blosc. DictStore
uses it to carry store-level metadata (see :ref:`dict-store-metadata`), and it
can also be created and manipulated on its own.

Names are non-empty strings of at most ``BLOSC2_METALAYER_NAME_MAXLEN``
characters. Contents are opaque byte buffers. ``add`` and ``update`` borrow the
content and keep a compressed copy; ``get`` and the iterator return a newly
allocated, decompressed copy that the caller must free. Iteration order is
unspecified, and the handle must not be modified while iterating.

``blosc2_store_vlmeta_to_schunk()`` produces a contiguous, in-memory SChunk
with no data chunks, ready for serialization. The inverse conversion copies
only the source's currently cached vlmetalayers, ignoring data and fixed
metalayers. Both conversions copy names and compressed buffers without
decompression or recompression; the resulting object owns its memory
independently of the source. Empty containers are supported, but attributes
with empty logical contents are not.
The output must fit the frame format's 64 KiB name/offset index and int32
trailer offsets; exceeding either limit returns an error without modifying
the source.
Conversions reject the SChunk-reserved vlmetalayer name ``b2crypto``.
Standalone handles and DictStore's MessagePack document keep their own user
namespace and do not reserve this name.

.. doxygentypedef:: blosc2_store_vlmeta

.. doxygenfunction:: blosc2_store_vlmeta_new

.. doxygenfunction:: blosc2_store_vlmeta_free

.. doxygenfunction:: blosc2_store_vlmeta_get_length

.. doxygenfunction:: blosc2_store_vlmeta_exists

.. doxygenfunction:: blosc2_store_vlmeta_add

.. doxygenfunction:: blosc2_store_vlmeta_update

.. doxygenfunction:: blosc2_store_vlmeta_get

.. doxygenfunction:: blosc2_store_vlmeta_delete

.. doxygenfunction:: blosc2_store_vlmeta_get_names

.. doxygenfunction:: blosc2_store_vlmeta_to_schunk

.. doxygenfunction:: blosc2_store_vlmeta_from_schunk

Iterator
~~~~~~~~

.. doxygentypedef:: blosc2_store_vlmeta_iter

.. doxygenfunction:: blosc2_store_vlmeta_iter_new

.. doxygenfunction:: blosc2_store_vlmeta_iter_free

.. doxygenfunction:: blosc2_store_vlmeta_iter_next

.. doxygenfunction:: blosc2_store_vlmeta_iter_get_key

.. doxygenfunction:: blosc2_store_vlmeta_iter_get_contents


EmbedStore
----------

.. doxygentypedef:: blosc2_embed_store

.. doxygentypedef:: blosc2_embed_store_iter

.. doxygendefine:: BLOSC2_EMBED_STORE_DEFAULT_VERSION

.. doxygendefine:: BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE

.. doxygendefine:: BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE

.. doxygenfunction:: blosc2_embed_store_new

.. doxygenfunction:: blosc2_embed_store_flush

.. doxygenfunction:: blosc2_embed_store_free

.. doxygenfunction:: blosc2_embed_store_open

.. doxygenfunction:: blosc2_embed_store_open_offset

.. doxygenfunction:: blosc2_embed_store_open_udio

.. doxygenfunction:: blosc2_embed_store_open_offset_udio

.. doxygenfunction:: blosc2_embed_store_to_file

.. doxygenfunction:: blosc2_embed_store_contains_key

.. doxygenfunction:: blosc2_embed_store_get

.. doxygenfunction:: blosc2_embed_store_set

.. doxygenfunction:: blosc2_embed_store_remove

.. doxygenfunction:: blosc2_embed_store_get_length

.. doxygenfunction:: blosc2_embed_store_get_open_mode

.. doxygenfunction:: blosc2_embed_store_get_version

.. doxygenfunction:: blosc2_embed_store_from_schunk

.. doxygenfunction:: blosc2_embed_store_to_buffer

.. doxygenfunction:: blosc2_embed_store_get_cparams

.. doxygenfunction:: blosc2_embed_store_get_dparams

.. doxygenfunction:: blosc2_embed_store_get_mmap_mode

.. doxygenfunction:: blosc2_embed_store_iter_new

.. doxygenfunction:: blosc2_embed_store_iter_next

.. doxygenfunction:: blosc2_embed_store_iter_get_key

.. doxygenfunction:: blosc2_embed_store_iter_get_container

.. doxygenfunction:: blosc2_embed_store_iter_free


DictStore
---------

Store API
~~~~~~~~~

.. doxygentypedef:: blosc2_dict_store

.. doxygenfunction:: blosc2_dict_store_new

.. doxygenfunction:: blosc2_dict_store_open

.. doxygenfunction:: blosc2_dict_store_open_udio

.. doxygenfunction:: blosc2_dict_store_close

.. doxygenfunction:: blosc2_dict_store_free

.. doxygenfunction:: blosc2_dict_store_to_b2z

.. doxygenfunction:: blosc2_dict_store_to_b2d

.. doxygenfunction:: blosc2_dict_store_to_buffer

.. doxygenfunction:: blosc2_dict_store_from_buffer

.. doxygenfunction:: blosc2_dict_store_get_length

.. doxygenfunction:: blosc2_dict_store_member_window

.. doxygenfunction:: blosc2_dict_store_get_open_mode

.. doxygenfunction:: blosc2_dict_store_contains_key

.. doxygenfunction:: blosc2_dict_store_get

.. doxygenfunction:: blosc2_dict_store_set

.. doxygenfunction:: blosc2_dict_store_get_threshold

.. doxygenfunction:: blosc2_dict_store_set_threshold

.. doxygenfunction:: blosc2_dict_store_remove

Iterator
~~~~~~~~

.. doxygentypedef:: blosc2_dict_store_iter

.. doxygenfunction:: blosc2_dict_store_iter_new

.. doxygenfunction:: blosc2_dict_store_iter_free

.. doxygenfunction:: blosc2_dict_store_iter_next

.. doxygenfunction:: blosc2_dict_store_iter_get_key

.. doxygenfunction:: blosc2_dict_store_iter_get_container

.. _dict-store-metadata:

Metalayers
~~~~~~~~~~

DictStore always owns an inner EmbedStore. On top of it, a dictionary can attach
an optional ``blosc2_store_vlmeta`` container (see :ref:`store-vlmeta`) with
store-level vlmetalayers. The dictionary takes ownership when the container is
attached and serializes it into a reserved vlmeta of the inner EmbedStore
(``b2dict_vlmeta``). The document is a MessagePack map with string names and
binary values containing the original compressed Blosc buffers. The outer
vlmetalayer uses compression level zero.

Opening only discovers whether metadata exists. The first
``blosc2_dict_store_get_vlmeta()`` call materializes the container; it returns
an error code and a borrowed pointer through an output parameter (NULL if
absent). Attribute contents are decompressed only when requested.
Materialized containers are rewritten on writable close and export, so
mutations through the borrowed pointer are preserved. Unloaded metadata is
preserved without decoding. An empty container is distinct from absent metadata.
The former B2VM representation is no longer supported.

.. doxygenfunction:: blosc2_dict_store_set_vlmeta

.. doxygenfunction:: blosc2_dict_store_get_vlmeta

.. doxygenfunction:: blosc2_dict_store_delete_vlmeta


TreeStore
---------

Group metadata
~~~~~~~~~~~~~~

Every group node, including the root, can own a ``blosc2_store_vlmeta``
container. There is no separate store-wide container: NULL and ``"/"`` paths
address the root of the current handle, including subtree views.

``get_vlmeta()`` returns a borrowed mutable handle, or NULL when an existing
group has no metadata. A missing group returns ``BLOSC2_ERROR_NOT_FOUND``;
leaves and paths through leaf ancestors are invalid. Reading never creates
a group. ``set_vlmeta()`` creates missing groups and takes ownership only on
success. Replacing or deleting metadata does not load the old container.
An empty container keeps a childless group alive; deleting the container
permits pruning. Owners must outlive borrowed handles, views and walkers.

Opening only discovers the private carriers; the first getter loads the
container, copying the original compressed buffers without recompression.
Failed loads are retryable. Writable close and export serialize materialized
containers and preserve unloaded carriers. RDONLY getters permit local
container mutations, but these are not persisted or exported.

Each group's carrier is a SChunk without data chunks, with one vlmetalayer
per attribute. Its logical key is ``<group>/__vlmeta__``, stored in the inner
EmbedStore or as ``<group>/__vlmeta__.b2f`` on disk. This is compatible with
Python TreeStore's carrier format; C treats logical attribute contents as
opaque bytes, whereas Python encodes its objects with MessagePack.

Disk writes use the ordinary C embedding policy, based on the carrier's
``nbytes`` (zero): a positive threshold embeds it; a nonpositive threshold
externalizes it. Memory-buffer snapshots embed metadata. Unloaded carriers
retain their existing location until materialized. Changing the threshold
affects the next write, not discovery or reading.

The ``__vlmeta__`` path segment is reserved, including ASCII case variants.
Private carriers never appear as leaves in length, children, descendants or
walkers. Metadata-only group nodes do appear in navigation. Embedded and
external leaves share the same logical index, so walkers visit both tiers.
Duplicate carriers and leaf/group conflicts are rejected while opening.

``remove()`` recursively deletes a group, its own metadata and its descendants.
Removing ``"/"`` clears the handle's subtree; the owner's root remains reusable.
The operation permits retries after I/O errors, but is not transactional across
members. Views share containers with their owner, and exporting a view rebases
its initial group's metadata to the destination root.

.. doxygenfunction:: blosc2_tree_store_get_vlmeta

.. doxygenfunction:: blosc2_tree_store_set_vlmeta

.. doxygenfunction:: blosc2_tree_store_delete_vlmeta

Store API
~~~~~~~~~

.. doxygentypedef:: blosc2_tree_store

.. doxygenfunction:: blosc2_tree_store_new

.. doxygenfunction:: blosc2_tree_store_open

.. doxygenfunction:: blosc2_tree_store_open_udio

.. doxygenfunction:: blosc2_tree_store_close

.. doxygenfunction:: blosc2_tree_store_free

.. doxygenfunction:: blosc2_tree_store_to_b2z

.. doxygenfunction:: blosc2_tree_store_to_b2d

.. doxygenfunction:: blosc2_tree_store_to_buffer

.. doxygenfunction:: blosc2_tree_store_from_buffer

.. doxygenfunction:: blosc2_tree_store_get_length

.. doxygenfunction:: blosc2_tree_store_get_open_mode

.. doxygenfunction:: blosc2_tree_store_member_window

.. doxygenfunction:: blosc2_tree_store_contains_key

.. doxygenfunction:: blosc2_tree_store_get

.. doxygenfunction:: blosc2_tree_store_set

.. doxygenfunction:: blosc2_tree_store_get_threshold

.. doxygenfunction:: blosc2_tree_store_set_threshold

.. doxygenfunction:: blosc2_tree_store_get_version

.. doxygenfunction:: blosc2_tree_store_remove

.. doxygenfunction:: blosc2_tree_store_get_children

.. doxygenfunction:: blosc2_tree_store_get_descendants

.. doxygenfunction:: blosc2_tree_store_get_subtree

Iterator
~~~~~~~~

.. doxygentypedef:: blosc2_tree_store_walker

.. doxygenfunction:: blosc2_tree_store_walker_new

.. doxygenfunction:: blosc2_tree_store_walker_free

.. doxygenfunction:: blosc2_tree_store_walker_next

.. doxygenfunction:: blosc2_tree_store_walker_get_current_path

.. doxygenfunction:: blosc2_tree_store_walker_get_group_nodes

.. doxygenfunction:: blosc2_tree_store_walker_get_leaf_nodes

.. doxygenfunction:: blosc2_tree_store_walker_get_container
