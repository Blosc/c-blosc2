Stores
======

C-Blosc2 general purpose data stores.  The ``EmbedStore`` is a compact key/value
store built on top of a super-chunk; the ``DictStore`` is a dictionary that can
live in memory or on disk (a ``.b2z`` archive or a ``.b2d`` directory) and can
embed an ``EmbedStore``.  The ``TreeStore`` provides hierarchical paths and
borrowed subtree views over the same memory and disk backends.

Paths and disk backends
----------------------

TreeStore keys always use ``/`` as the hierarchy separator, including on Windows.
ZIP members use relative names with ``/`` separators; absolute names, backslashes,
empty components and ``.``/``..`` components in uncompressed file member names
are rejected when opening a B2Z.
DictStore retains its escaped representation of dictionary keys.
Its flat member names use ``-`` for ``/`` and ``%HH`` escapes for literal
hyphens, percent signs, backslashes and other unsafe bytes; a leading dot
is escaped as ``%2e``. This replaces the legacy ``\xHH`` representation,
which is not accepted by the current decoder. Python readers/writers must
use the same encoding when exchanging externalized DictStore values.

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

Values
------

.. doxygenstruct:: blosc2_store_value
   :members:

.. doxygenfunction:: blosc2_store_value_free

.. doxygenenumvalue:: BLOSC2_STORE_VALUE_SCHUNK

.. doxygenenumvalue:: BLOSC2_STORE_VALUE_REMOTE

.. doxygenenumvalue:: BLOSC2_STORE_OPEN_MODE_RDONLY

.. doxygenenumvalue:: BLOSC2_STORE_OPEN_MODE_WRONLY

.. doxygenenumvalue:: BLOSC2_STORE_OPEN_MODE_RDWR


EmbedStore
----------

.. doxygentypedef:: blosc2_embed_store

.. doxygentypedef:: blosc2_embed_store_iter

.. doxygendefine:: BLOSC2_EMBED_STORE_DEFAULT_VERSION

.. doxygendefine:: BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE

.. doxygendefine:: BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE

.. doxygenfunction:: blosc2_embed_store_new

.. doxygenfunction:: blosc2_embed_store_free

.. doxygenfunction:: blosc2_embed_store_open

.. doxygenfunction:: blosc2_embed_store_open_offset

.. doxygenfunction:: blosc2_embed_store_open_udio

.. doxygenfunction:: blosc2_embed_store_open_offset_udio

.. doxygenfunction:: blosc2_embed_store_close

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

.. doxygentypedef:: blosc2_dict_store

.. doxygentypedef:: blosc2_dict_store_iter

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

.. doxygenfunction:: blosc2_dict_store_iter_new

.. doxygenfunction:: blosc2_dict_store_iter_free

.. doxygenfunction:: blosc2_dict_store_iter_next

.. doxygenfunction:: blosc2_dict_store_iter_get_key

.. doxygenfunction:: blosc2_dict_store_iter_get_container


TreeStore
---------

Group attributes
~~~~~~~~~~~~~~~~

The root and each group node can own independent named attributes. The
``blosc2_tree_store_attr_*`` functions accept paths relative to the handle's
root, so ``/`` addresses the current group when used through a subtree view.
Values are opaque byte buffers; use Python-compatible MessagePack values to
exchange attributes with Python's ``TreeStore.attrs``.

Each group's attributes live in a separate SChunk, persisted as an internal
``<group>/__vlmeta__`` value (externalized as ``__vlmeta__.b2f`` or embedded
according to the threshold). These members are not leaves in the in-memory
tree, do not contribute to its value count, and are hidden from listings and
walkers. Public path APIs reject the reserved ``__vlmeta__`` segment and its
ASCII case variants, preventing aliases on case-insensitive filesystems.

Writes are persisted on close or export. Empty attribute containers are
retained, allowing group nodes without data leaves to survive reopening and
subtree export. Reading attributes does not create containers. Views share
their owner's attributes and access restrictions; exporting a view rebases
its root attributes as well as those of its descendant groups.

.. doxygenfunction:: blosc2_tree_store_attr_set

.. doxygenfunction:: blosc2_tree_store_attr_get

.. doxygenfunction:: blosc2_tree_store_attr_remove

.. doxygenfunction:: blosc2_tree_store_attr_exists

.. doxygenfunction:: blosc2_tree_store_attr_get_names

Store API
~~~~~~~~~

.. doxygentypedef:: blosc2_tree_store

.. doxygentypedef:: blosc2_tree_store_walker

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

.. doxygenfunction:: blosc2_tree_store_walker_new

.. doxygenfunction:: blosc2_tree_store_walker_free

.. doxygenfunction:: blosc2_tree_store_walker_next

.. doxygenfunction:: blosc2_tree_store_walker_get_current_path

.. doxygenfunction:: blosc2_tree_store_walker_get_group_nodes

.. doxygenfunction:: blosc2_tree_store_walker_get_leaf_nodes

.. doxygenfunction:: blosc2_tree_store_walker_get_container
