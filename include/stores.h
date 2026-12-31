/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

/*********************************************************************
  @file stores.h
  @brief Blosc2 Stores header file.

  This file contains the API for the general data stores of Blosc2.
  @author Blosc Development Team <blosc@blosc.org>
**********************************************************************/

#ifndef BLOSC_STORES_H
#define BLOSC_STORES_H

#include "blosc2.h"
#include <assert.h>

#if defined(_MSC_VER)
#define BLOSC2_ALWAYS_INLINE static __forceinline
#elif defined(__clang__) || defined(__GNUC__)
/* Includes MinGW, which uses GCC or Clang. */
#define BLOSC2_ALWAYS_INLINE static inline __attribute__((__always_inline__))
#else
#define BLOSC2_ALWAYS_INLINE static inline
#endif

/**
 * @brief Handle to a store's variable-length metadata.
 *
 * Behaves like the variable-length metalayers of a SChunk, but is detached from
 * any frame. Entries are kept in an internal hash map and each content is
 * compressed independently with Blosc. The handle is opaque; use the
 * blosc2_store_vlmeta_* functions to access it.
 *
 * Names are non-NULL, non-empty NUL-terminated strings of at most
 * BLOSC2_METALAYER_NAME_MAXLEN characters. Contents are opaque byte buffers and
 * are not NUL-terminated. Contents passed to add()/update() are borrowed and
 * copied internally; get() and the iterator accessors return a newly allocated
 * decompressed copy that the caller must free(). Names returned by get_names()
 * and by the iterator are owned by the handle and remain valid only until the
 * next mutation or free().
 *
 * Iteration order is unspecified and may change after any mutation. Do not
 * modify the handle while iterating over it.
 */
typedef struct blosc2_store_vlmeta blosc2_store_vlmeta;

/**
 * @brief Creates a new, empty metadata handle.
 *
 * @return A new handle, or NULL on allocation failure.
 */
BLOSC_EXPORT blosc2_store_vlmeta* blosc2_store_vlmeta_new(void);

/**
 * @brief Releases a metadata handle and all of its entries.
 *
 * @param vlmeta Handle to release. If NULL, this function does nothing.
 */
BLOSC_EXPORT void blosc2_store_vlmeta_free(blosc2_store_vlmeta* vlmeta);

/**
 * @brief Returns the number of stored entries.
 *
 * This is the analogue of an SChunk's @c nvlmetalayers field.
 *
 * @param vlmeta Metadata handle. If NULL, this function returns 0.
 * @return The number of entries.
 */
BLOSC_EXPORT size_t blosc2_store_vlmeta_get_length(const blosc2_store_vlmeta* vlmeta);

/**
 * @brief Checks whether an entry exists.
 *
 * @param vlmeta Metadata handle. Must not be NULL.
 * @param name Entry name. Must not be NULL.
 * @return 0 if the entry exists, BLOSC2_ERROR_NOT_FOUND if it does not, or
 * another negative error code.
 */
BLOSC_EXPORT int blosc2_store_vlmeta_exists(const blosc2_store_vlmeta* vlmeta, const char* name);

/**
 * @brief Adds a new entry.
 *
 * The name must not exist yet. @p content is borrowed and copied internally as
 * a compressed buffer; it is never modified. @p cparams controls how the
 * content is compressed (NULL means the Blosc defaults); metadata is not chunk
 * data, so any prefilter it carries is ignored.
 *
 * @param vlmeta Metadata handle. Must not be NULL.
 * @param name Entry name. Must not be NULL and must not exist yet.
 * @param content Content to store. Must not be NULL.
 * @param content_len Content length in bytes. Must be greater than 0.
 * @param cparams Compression parameters, or NULL for the defaults.
 * @return BLOSC2_ERROR_SUCCESS on success, BLOSC2_ERROR_INVALID_PARAM if the
 * name already exists or an argument is invalid, or another negative error
 * code.
 */
BLOSC_EXPORT int blosc2_store_vlmeta_add(blosc2_store_vlmeta* vlmeta, const char* name,
                                         uint8_t* content, int32_t content_len,
                                         blosc2_cparams* cparams);

/**
 * @brief Replaces the content of an existing entry.
 *
 * The name must already exist. Ownership and compression rules are the same as
 * for blosc2_store_vlmeta_add().
 *
 * @param vlmeta Metadata handle. Must not be NULL.
 * @param name Entry name. Must not be NULL and must exist.
 * @param content New content. Must not be NULL.
 * @param content_len New content length in bytes. Must be greater than 0.
 * @param cparams Compression parameters, or NULL for the defaults.
 * @return BLOSC2_ERROR_SUCCESS on success, BLOSC2_ERROR_NOT_FOUND if the entry
 * does not exist, BLOSC2_ERROR_INVALID_PARAM for invalid arguments, or another
 * negative error code.
 */
BLOSC_EXPORT int blosc2_store_vlmeta_update(blosc2_store_vlmeta* vlmeta, const char* name,
                                            uint8_t* content, int32_t content_len,
                                            blosc2_cparams* cparams);

/**
 * @brief Returns a decompressed copy of an entry's content.
 *
 * On success, @p *content is a malloc'ed buffer that the caller must free().
 * Both outputs are cleared before any validation, so they are NULL/0 on
 * failure.
 *
 * @param vlmeta Metadata handle. Must not be NULL.
 * @param name Entry name. Must not be NULL.
 * @param content Receives the allocated content. Must not be NULL.
 * @param content_len Receives the content length in bytes. Must not be NULL.
 * @return BLOSC2_ERROR_SUCCESS, BLOSC2_ERROR_NOT_FOUND if the entry is missing,
 * or another negative error code.
 */
BLOSC_EXPORT int blosc2_store_vlmeta_get(const blosc2_store_vlmeta* vlmeta, const char* name,
                                         uint8_t** content, int32_t* content_len);

/**
 * @brief Deletes an entry.
 *
 * @param vlmeta Metadata handle. Must not be NULL.
 * @param name Entry name to delete. Must not be NULL.
 * @return The number of remaining entries on success, BLOSC2_ERROR_NOT_FOUND if
 * the entry does not exist, or another negative error code.
 */
BLOSC_EXPORT int blosc2_store_vlmeta_delete(blosc2_store_vlmeta* vlmeta, const char* name);

/**
 * @brief Lists the names of all entries.
 *
 * This is a lower-level alternative to the iterator. @p names must have room
 * for blosc2_store_vlmeta_get_length() pointers. The returned pointers are
 * borrowed from the handle and must not be freed; they remain valid until the
 * next mutation or free(). Order is unspecified.
 *
 * @param vlmeta Metadata handle. Must not be NULL.
 * @param names Output array with room for all names. Must not be NULL.
 * @return The number of names written, or a negative error code.
 */
BLOSC_EXPORT int blosc2_store_vlmeta_get_names(const blosc2_store_vlmeta* vlmeta, char** names);

/**
 * @brief Copy metadata into a new contiguous, in-memory SChunk.
 *
 * Names and compressed buffers are copied without decompression or
 * recompression. The SChunk has no data chunks or fixed metalayers and is
 * ready for serialization. Neither object borrows memory from the other.
 * The metadata must fit the frame format's uint16 name/offset index and
 * int32 trailer offsets; oversized metadata is rejected.
 * The SChunk-reserved name @c b2crypto is also rejected; standalone metadata
 * handles and DictStore's MessagePack namespace do not reserve this name.
 *
 * @param vlmeta Metadata handle. Must not be NULL.
 * @param schunk Receives a new SChunk owned by the caller, to be released with
 * blosc2_schunk_free(). Must not be NULL; set to NULL on failure.
 * @return Zero on success, BLOSC2_ERROR_INVALID_PARAM if the frame format
 * limits are exceeded or a name is reserved, or another negative error code.
 */
BLOSC_EXPORT int blosc2_store_vlmeta_to_schunk(const blosc2_store_vlmeta* vlmeta,
                                               blosc2_schunk** schunk);

/**
 * @brief Copy an SChunk's variable-length metalayers into a new metadata handle.
 *
 * Copies the currently cached vlmetalayers without changing the source.
 * Data chunks and fixed metalayers are ignored. Names, duplicate entries and
 * compressed buffer headers/sizes are validated; empty logical contents are
 * rejected, as is the reserved vlmetalayer name @c b2crypto (fixed metalayers
 * are still ignored). Contents are not decompressed until requested by get() or the
 * iterator. Both objects own independent copies, with no guaranteed order.
 * The source must not be mutated concurrently.
 *
 * @param schunk Source SChunk. Must not be NULL.
 * @param vlmeta Receives a new handle owned by the caller, to be released with
 * blosc2_store_vlmeta_free(). Must not be NULL; set to NULL on failure.
 * @return Zero on success, BLOSC2_ERROR_DATA for invalid metadata, or another
 * negative error code.
 */
BLOSC_EXPORT int blosc2_store_vlmeta_from_schunk(const blosc2_schunk* schunk,
                                                 blosc2_store_vlmeta** vlmeta);

/** @brief Opaque handle to a read-only iterator over a metadata handle. */
typedef struct blosc2_store_vlmeta_iter blosc2_store_vlmeta_iter;

/**
 * @brief Creates an iterator over the entries of a metadata handle.
 *
 * The iterator borrows @p vlmeta, which must outlive it and must not be mutated
 * while iterating. The iterator starts before the first entry; call
 * blosc2_store_vlmeta_iter_next() to advance it.
 *
 * @param vlmeta Metadata handle. Must not be NULL.
 * @return A new iterator, or NULL on allocation failure.
 */
BLOSC_EXPORT blosc2_store_vlmeta_iter* blosc2_store_vlmeta_iter_new(const blosc2_store_vlmeta* vlmeta);

/**
 * @brief Releases an iterator.
 *
 * Only the iterator is freed; the metadata handle and its entries remain valid.
 *
 * @param iter Iterator to release. If NULL, this function does nothing.
 */
BLOSC_EXPORT void blosc2_store_vlmeta_iter_free(blosc2_store_vlmeta_iter* iter);

/**
 * @brief Advances the iterator to the next entry.
 *
 * The key and content accessors are valid only while the most recent call
 * returned true. Once the iteration is over, further calls keep returning
 * false.
 *
 * @param iter Iterator. Must not be NULL.
 * @return true if the iterator is positioned on an entry, false when the
 * iteration is over (or if @p iter is NULL).
 */
BLOSC_EXPORT bool blosc2_store_vlmeta_iter_next(blosc2_store_vlmeta_iter* iter);

/**
 * @brief Returns the name of the current entry.
 *
 * @param iter Iterator positioned by a successful
 * blosc2_store_vlmeta_iter_next() call.
 * @return A borrowed NUL-terminated name valid until the next call to
 * blosc2_store_vlmeta_iter_next() or the next mutation of the handle, or NULL
 * if @p iter is NULL or is not positioned on an entry.
 */
BLOSC_EXPORT const uint8_t* blosc2_store_vlmeta_iter_get_key(const blosc2_store_vlmeta_iter* iter);

/**
 * @brief Returns a decompressed copy of the current entry's content.
 *
 * Equivalent to calling blosc2_store_vlmeta_get() with the current key. On
 * success, @p *content is a malloc'ed buffer that the caller must free(). Both
 * outputs are cleared before any validation, so they are NULL/0 on failure.
 *
 * @param iter Iterator positioned by a successful
 * blosc2_store_vlmeta_iter_next() call.
 * @param content Receives the allocated content. Must not be NULL.
 * @param content_len Receives the content length in bytes. Must not be NULL.
 * @return BLOSC2_ERROR_SUCCESS, BLOSC2_ERROR_INVALID_PARAM if the iterator is
 * not positioned on an entry, or another negative error code.
 */
BLOSC_EXPORT int blosc2_store_vlmeta_iter_get_contents(const blosc2_store_vlmeta_iter* iter,
                                                       uint8_t** content, int32_t* content_len);


typedef enum {
    BLOSC2_STORE_VALUE_SCHUNK,
    //!< Indicates that the union in blosc2_store_value contains a valid SChunk pointer
    BLOSC2_STORE_VALUE_REMOTE,
    //!< Indicates that the union in blosc2_store_value contains a valid remote struct
}blosc2_store_value_tag;

typedef struct {
    union {
        blosc2_schunk* schunk;
        //!< The SChunk pointer used then tag equals `BLOSC2_STORE_VALUE_SCHUNK`
        struct {
            uint8_t* urlbase;
            //!< A string typically containing the server URL
            uint8_t* path;
            //!< A string containing the resource path with respect to the server
        }remote;
        //!< The remote struct used then tag equals `BLOSC2_STORE_VALUE_REMOTE`
    };
    blosc2_store_value_tag tag;
    bool needs_free;  //!< If true, the caller owns the contents of the blosc2_store_value
                      //!< and is responsible for releasing them with blosc2_store_value_free();
                      //!< if false, the store owns them.
}blosc2_store_value;

BLOSC2_ALWAYS_INLINE
void blosc2_store_value_set_schunk(blosc2_store_value* value, blosc2_schunk* schunk, bool needs_free) {
    assert(value != NULL);
    assert(schunk != NULL);

    value->tag  = BLOSC2_STORE_VALUE_SCHUNK;
    value->schunk = schunk;
    value->needs_free = needs_free;
}

BLOSC2_ALWAYS_INLINE
void blosc2_store_value_set_remote(blosc2_store_value* value, uint8_t* urlbase, uint8_t* path, bool needs_free) {
    assert(value != NULL);
    assert(urlbase != NULL);
    assert(path != NULL);

    value->tag = BLOSC2_STORE_VALUE_REMOTE;
    value->remote.urlbase = urlbase;
    value->remote.path = path;
    value->needs_free = needs_free;
}

/**
 * @brief Releases a value produced by any get()/iterator.
 *
 * It frees the SChunk when the value owns it, and is a no-op for borrowed results
 * (remote urlbase/path are always borrowed). Inspect @p value->tag (not @p value->schunk,
 * which overlaps @p remote.urlbase). Safe to call on a zero-initialized value.
 *
 * @param value Value to release. If NULL, this function does nothing.
 */
BLOSC_EXPORT void blosc2_store_value_free(blosc2_store_value* value);

typedef enum {
    BLOSC2_STORE_OPEN_MODE_RDONLY,
    //!< Indicates that the store will be opened in read only mode
    BLOSC2_STORE_OPEN_MODE_WRONLY,
    //!< Indicates that the store will be opened in write only mode
    BLOSC2_STORE_OPEN_MODE_RDWR,
    //!< Indicates that the store will be opened in read-write mode
}blosc2_store_open_mode;

/*********************************************************************
  EmbedStore.
*********************************************************************/

/** @brief Default version of a new EmbedStore. */
#define BLOSC2_EMBED_STORE_DEFAULT_VERSION 2

/** @brief Default chunk size of a new EmbedStore. */
#define BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE 256

/** @brief Default block size of a new EmbedStore. */
#define BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE 64

/**
 * @brief Handle to an EmbedStore.
 *
 * Only the backing @ref blosc2_schunk is public; the remaining state is private
 * and must be accessed through the blosc2_embed_store_* API.
 */
typedef struct blosc2_embed_store {
    blosc2_schunk* schunk;
}blosc2_embed_store;

/** @brief Opaque handle to an EmbedStore iterator. */
typedef struct blosc2_embed_store_iter blosc2_embed_store_iter;

/* Keys are opaque strings, stored verbatim: no validation or normalization is applied. */

/**
 * @brief Creates a new, empty store.
 *
 * The store owns its backing SChunk and starts in RDWR mode.
 *
 * @param estore Receives the new store. Must not be NULL.
 * @param storage Backing SChunk storage. If NULL, an in-memory contiguous storage with
 * typesize 1 is used; otherwise typesize must be 1 and, if urlpath is set, the target must
 * not exist yet.
 * @param chunksize Chunk size of the backing SChunk. Must be greater than 0.
 * @param blocksize Block size of the backing SChunk. Must be greater than 0.
 * @return BLOSC2_ERROR_SUCCESS on success, a negative error code on failure.
 */
BLOSC_EXPORT int blosc2_embed_store_new(blosc2_embed_store** estore, blosc2_storage* storage, int32_t chunksize, int32_t blocksize);

/**
 * @brief Frees a store and its backing SChunk.
 *
 * @param estore Store to free. Must be a valid store.
 */
BLOSC_EXPORT void blosc2_embed_store_free(blosc2_embed_store* estore);

/**
 * @brief Opens an existing, persisted store.
 *
 * The store owns the backing SChunk.
 *
 * @param estore Receives the opened store. Must not be NULL.
 * @param urlpath Path to the backing SChunk. Must not be NULL.
 * @param mode Requested blosc2_store_open_mode.
 * @return BLOSC2_ERROR_SUCCESS on success, a negative error code on failure.
 *
 * The file must be a valid store: typesize 1 and a `b2embed` metalayer with a
 * supported version. A missing `estore_metadata` vlmeta represents an empty index;
 * if present, it must be deserializable.
 */
BLOSC_EXPORT int blosc2_embed_store_open(blosc2_embed_store** estore, const uint8_t* urlpath, blosc2_store_open_mode mode);

/**
 * @brief Same as blosc2_embed_store_open, starting at @p offset in the backing SChunk.
 *
 * @param estore Receives the opened store. Must not be NULL.
 * @param urlpath Path to the backing SChunk. Must not be NULL.
 * @param mode Requested blosc2_store_open_mode.
 * @param offset Byte offset where the backing SChunk starts within @p urlpath. Must be >= 0.
 * @return BLOSC2_ERROR_SUCCESS on success, a negative error code on failure.
 */
BLOSC_EXPORT int blosc2_embed_store_open_offset(blosc2_embed_store** estore, const uint8_t* urlpath, blosc2_store_open_mode mode, int64_t offset);

/**
 * @brief Same as blosc2_embed_store_open, with a custom blosc2_io.
 *
 * The blosc2_io is copied when the SChunk is opened.
 *
 * @param estore Receives the opened store. Must not be NULL.
 * @param urlpath Path to the backing SChunk. Must not be NULL.
 * @param mode Requested blosc2_store_open_mode.
 * @param io blosc2_io structure pointer.
 * @return BLOSC2_ERROR_SUCCESS on success, a negative error code on failure.
 */
BLOSC_EXPORT int blosc2_embed_store_open_udio(blosc2_embed_store** estore, const uint8_t* urlpath, blosc2_store_open_mode mode, blosc2_io* io);

/**
 * @brief Same as blosc2_embed_store_open_offset, with a custom blosc2_io.
 *
 * The blosc2_io is copied when the SChunk is opened.
 *
 * @param estore Receives the opened store. Must not be NULL.
 * @param urlpath Path to the backing SChunk. Must not be NULL.
 * @param mode Requested blosc2_store_open_mode.
 * @param offset Byte offset where the backing SChunk starts within @p urlpath. Must be >= 0.
 * @param io blosc2_io structure pointer.
 * @return BLOSC2_ERROR_SUCCESS on success, a negative error code on failure.
 */
BLOSC_EXPORT int blosc2_embed_store_open_offset_udio(blosc2_embed_store** estore, const uint8_t* urlpath, blosc2_store_open_mode mode, int64_t offset, blosc2_io* io);

/**
 * @brief Persists the store's index into its backing SChunk.
 *
 * It is serialized to msgpack and written to the `estore_metadata` vlmeta. Call it after
 * set/remove so changes survive reopening; it can be called more than once.
 * A writable V1 store is upgraded to V2: the index is written first, then the
 * fixed-size `b2embed` version marker is updated. If writing the index fails,
 * the marker is not updated. The two writes are not transactional: a failure
 * updating the marker may leave an inconsistent store. Read-only flush is a no-op.
 *
 * @param estore Store to flush.
 * @return BLOSC2_ERROR_SUCCESS on success, a negative error code on failure.
 */
BLOSC_EXPORT int blosc2_embed_store_flush(blosc2_embed_store* estore);

/**
 * @brief Persists the store to the file at @p urlpath.
 *
 * The file is created if missing and the call fails if it exists. It does not close the
 * store.
 *
 * @param estore Store to persist.
 * @param urlpath Path to the backing SChunk. Must not be NULL.
 * @return The fileframe size on success, an error code on failure.
 */
BLOSC_EXPORT int64_t blosc2_embed_store_to_file(blosc2_embed_store* estore, const uint8_t* urlpath);

/**
 * @brief Returns whether @p key is present in the store.
 *
 * @param estore Valid store.
 * @param key Store key.
 * @return true if present, false otherwise.
 */
BLOSC_EXPORT bool blosc2_embed_store_contains_key(const blosc2_embed_store* estore, const uint8_t* key);

/**
 * @brief Retrieves the value stored under @p key.
 *
 * Inspect @p value->tag (not @p value->schunk, which overlaps @p remote.urlbase) and release
 * the result with blosc2_store_value_free() when done.
 *
 * @param estore Valid store.
 * @param key Store key.
 * @param value Receives the value. Must not be NULL.
 * @return BLOSC2_ERROR_SUCCESS, BLOSC2_ERROR_NOT_FOUND, or another negative error code.
 */
BLOSC_EXPORT int blosc2_embed_store_get(const blosc2_embed_store* estore, const uint8_t* key, blosc2_store_value* value);

/**
 * @brief Stores @p value under @p key, appending it to the backing SChunk.
 *
 * @param estore Store opened for writing (i.e. not RDONLY).
 * @param key Store key.
 * @param value Value to store. Not consumed; the caller keeps ownership of it.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code. Reassigning an existing key is
 * rejected with BLOSC2_ERROR_INVALID_PARAM.
 */
BLOSC_EXPORT int blosc2_embed_store_set(blosc2_embed_store* estore, const uint8_t* key, blosc2_store_value* value);

/**
 * @brief Removes @p key from the store's index.
 *
 * The value's bytes stay in the backing SChunk.
 *
 * @param estore Valid store.
 * @param key Store key.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 */
BLOSC_EXPORT int blosc2_embed_store_remove(blosc2_embed_store* estore, const uint8_t* key);

/**
 * @brief Returns the number of keys in the store.
 *
 * @param estore Valid store.
 * @return The number of keys.
 */
BLOSC_EXPORT size_t blosc2_embed_store_get_length(const blosc2_embed_store* estore);

/**
 * @brief Returns the store's open mode.
 *
 * @param estore Valid store.
 * @return The open mode.
 */
BLOSC_EXPORT blosc2_store_open_mode blosc2_embed_store_get_open_mode(const blosc2_embed_store* estore);

/**
 * @brief Returns the store's version, read from the inner SChunk's `b2embed` metalayer.
 *
 * @param estore The EmbedStore pointer.
 * @return A positive version, or a negative error code.
 */
BLOSC_EXPORT int blosc2_embed_store_get_version(const blosc2_embed_store* estore);

/**
 * @brief Builds a store from an existing backing SChunk.
 *
 * @param estore Receives the new store. Must not be NULL.
 * @param schunk Backing super-chunk. It must have cparams.typesize equal to 1 and carry the
 * `b2embed` metalayer with a supported version. A missing `estore_metadata`
 * vlmeta represents an empty index; if present, it must be deserializable.
 * @param copy If false, the store adopts and owns @p schunk on success.
 * On failure, @p schunk remains owned by the caller. If true, the store works on a copy
 * (subject to the same rules as blosc2_schunk_new()).
 * @return BLOSC2_ERROR_SUCCESS on success, a negative error code on failure.
 */
BLOSC_EXPORT int blosc2_embed_store_from_schunk(blosc2_embed_store** estore, blosc2_schunk* schunk, bool copy);

/**
 * @brief Serializes the whole store into a new buffer owned by the caller.
 *
 * The store (its backing SChunk as a cframe) is serialized into a new buffer that the caller
 * owns (free it with free()).
 *
 * @param estore Valid store.
 * @param pbuf Receives the newly allocated buffer.
 * @param pbuf_size Receives the buffer length.
 * @return BLOSC2_ERROR_SUCCESS on success, a negative error code on failure.
 */
BLOSC_EXPORT int blosc2_embed_store_to_buffer(blosc2_embed_store* estore, uint8_t** pbuf, size_t* pbuf_size);

/**
 * @brief Gets a newly allocated blosc2_cparams from the store.
 *
 * @param estore EmbedStore pointer.
 * @param cparams Receives the allocated blosc2_cparams.
 * @return 0 on success, a negative error code on failure.
 */
BLOSC_EXPORT int blosc2_embed_store_get_cparams(const blosc2_embed_store* estore, blosc2_cparams** cparams);

/**
 * @brief Gets a newly allocated blosc2_dparams from the store.
 *
 * @param estore EmbedStore pointer.
 * @param dparams Receives the allocated blosc2_dparams.
 * @return 0 on success, a negative error code on failure.
 */
BLOSC_EXPORT int blosc2_embed_store_get_dparams(const blosc2_embed_store* estore, blosc2_dparams** dparams);

/**
 * @brief Gets the store's mmap mode string.
 *
 * @param estore EmbedStore pointer.
 * @param mode Receives the allocated mode string.
 * @return 0 on success, a negative error code on failure.
 */
BLOSC_EXPORT int blosc2_embed_store_get_mmap_mode(const blosc2_embed_store* estore, char** mode);

/*
 * Iteration over a store's keys. The order is unspecified.
 */

/**
 * @brief Allocates an iterator over @p estore.
 *
 * @param estore Valid store.
 * @return A new iterator, or NULL on failure.
 */
BLOSC_EXPORT blosc2_embed_store_iter* blosc2_embed_store_iter_new(blosc2_embed_store* estore);

/**
 * @brief Advances the iterator.
 *
 * @param iter Iterator. Must not be NULL.
 * @return true while it points to a valid entry, false at the end.
 */
BLOSC_EXPORT bool blosc2_embed_store_iter_next( blosc2_embed_store_iter* iter );

/**
 * @brief Returns the key at the current position.
 *
 * Valid only after iter_next() returned true.
 *
 * @param iter Iterator.
 * @return The key.
 */
BLOSC_EXPORT const uint8_t* blosc2_embed_store_iter_get_key( const blosc2_embed_store_iter* iter );

/**
 * @brief Loads the value at the current position.
 *
 * Release it with blosc2_store_value_free().
 *
 * @param iter Iterator.
 * @param item Receives the value. Must not be NULL.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 */
BLOSC_EXPORT int blosc2_embed_store_iter_get_container( const blosc2_embed_store_iter* iter, blosc2_store_value* item );

/**
 * @brief Frees an iterator.
 *
 * @param iter Iterator to free.
 */
BLOSC_EXPORT void blosc2_embed_store_iter_free( blosc2_embed_store_iter* iter );

/*********************************************************************
  DictStore.
*********************************************************************/

/** @brief Opaque handle to a dictionary.
 *
 * A dictionary always owns an inner EmbedStore, which backs embedded values and
 * persistence metadata. */
typedef struct blosc2_dict_store blosc2_dict_store;

/** @brief Opaque handle to a dictionary iterator. */
typedef struct blosc2_dict_store_iter blosc2_dict_store_iter;

/**
 * @brief Creates a new dictionary.
 *
 * @param dstore Receives the new dictionary. Must not be NULL (set to NULL on failure).
 * @param urlpath Destination. If NULL the dictionary lives in memory (sparse storage);
 * otherwise it must end in `.b2z` or `.b2d` and must NOT already exist.
 * @param estore Optional EmbedStore backed by a contiguous SChunk. If NULL, a
 * new one is created. On success the dictionary owns it. A non-contiguous
 * EmbedStore is rejected with BLOSC2_ERROR_INVALID_PARAM without taking ownership.
 * @param threshold Size (in bytes) below which values are stored in the inner EmbedStore.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 *
 * @note The caller owns the dictionary and must free it with blosc2_dict_store_free(); for
 * b2z/b2d, call blosc2_dict_store_close() first to flush it to disk.
 *
 * @sa #blosc2_dict_store_open, #blosc2_dict_store_close, #blosc2_dict_store_free
 */
BLOSC_EXPORT int blosc2_dict_store_new(blosc2_dict_store** dstore, const uint8_t* urlpath, blosc2_embed_store* estore, int64_t threshold);

/**
 * @brief Opens an existing dictionary stored on disk.
 *
 * The backend is inferred from @p urlpath's extension.
 *
 * @param dstore Receives the opened dictionary. Must not be NULL (set to NULL on failure).
 * @param urlpath Path of an existing `.b2z` archive or `.b2d` directory.
 * @param mode Requested access mode: RDONLY/RDWR require the path to exist, WRONLY requires
 * it not to exist.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 *
 * @sa #blosc2_dict_store_new, #blosc2_dict_store_close, #blosc2_dict_store_free
 */
BLOSC_EXPORT int blosc2_dict_store_open(blosc2_dict_store** dstore, const uint8_t* urlpath, blosc2_store_open_mode mode);

/**
 * @brief Opens an existing dictionary stored on disk.
 *
 * The backend is inferred from @p urlpath's extension.
 *
 * @param dstore Receives the opened dictionary. Must not be NULL (set to NULL on failure).
 * @param urlpath Path of an existing `.b2z` archive or `.b2d` directory.
 * @param mode Requested access mode: RDONLY/RDWR require the path to exist, WRONLY requires
 * it not to exist.
 * @param io Custom blosc2_io pointer used to open the inner EmbedStore if it is found in disk.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 *
 * @sa #blosc2_dict_store_new, #blosc2_dict_store_close, #blosc2_dict_store_free
 */
BLOSC_EXPORT int blosc2_dict_store_open_udio(blosc2_dict_store** dstore, const uint8_t* urlpath, blosc2_store_open_mode mode, blosc2_io* io);

/**
 * @brief Flush pending changes and publish writable disk storage.
 *
 * A no-op for in-memory dictionaries. Writable B2D storage flushes its
 * EmbedStore; writable B2Z storage atomically packs the working directory
 * into the archive. The B2Z working
 * directory and backing I/O resources remain alive until free(), which closes
 * the EmbedStore before removing the directory.
 * The dictionary is marked closed only on success; a failed close can be retried.
 *
 * @param dstore Dictionary to close. Must not be NULL.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 *
 * @warning After closing, the only valid operation is blosc2_dict_store_free().
 *
 * @sa #blosc2_dict_store_free
 */
BLOSC_EXPORT int blosc2_dict_store_close(blosc2_dict_store* dstore);

/**
 * @brief Releases all the memory owned by a dictionary.
 *
 * @param dstore Dictionary to free. If NULL, this function does nothing.
 *
 * @note This does NOT free the schunks stored in an in-memory sparse dictionary; they are
 * owned by the caller.
 * @note For b2z/b2d dictionaries, call blosc2_dict_store_close() first if you want the
 * changes to reach the disk.
 *
 * @sa #blosc2_dict_store_new, #blosc2_dict_store_open, #blosc2_dict_store_close
 */
BLOSC_EXPORT void blosc2_dict_store_free(blosc2_dict_store* dstore);

/*********************************************************************
  Serialization / conversion API.
*********************************************************************/

/**
 * @brief Writes the dictionary contents to a new `.b2z` archive.
 *
 * @param dstore Dictionary to dump. Must not be NULL.
 * @param destination_urlpath Output path; must end in `.b2z` and not already exist.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 *
 * @note Only in-memory and b2d dictionaries can be dumped to b2z; a b2z source is rejected.
 *
 * @sa #blosc2_dict_store_to_b2d, #blosc2_dict_store_to_buffer
 */
BLOSC_EXPORT int blosc2_dict_store_to_b2z(blosc2_dict_store* dstore, const uint8_t* destination_urlpath);

/**
 * @brief Writes the dictionary contents to a new `.b2d` directory.
 *
 * @param dstore Dictionary to dump. Must not be NULL.
 * @param urlpath Output directory; must end in `.b2d` and not already exist.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 *
 * @note A b2z source must be writable (WRONLY/RDWR), not RDONLY.
 *
 * @sa #blosc2_dict_store_to_b2z, #blosc2_dict_store_to_buffer
 */
BLOSC_EXPORT int blosc2_dict_store_to_b2d(blosc2_dict_store* dstore, const uint8_t* urlpath);

/**
 * @brief Serializes an in-memory dictionary into a new heap buffer owned by the caller.
 *
 * @param dstore Dictionary to serialize. Must be in-memory (sparse or contiguous).
 * @param pbuffer Receives the malloc'ed buffer. Must not be NULL.
 * @param psize Receives the buffer size in bytes. Must not be NULL.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 *
 * @warning The caller owns the returned buffer and must release it with free().
 *
 * @sa #blosc2_dict_store_from_buffer
 */
BLOSC_EXPORT int blosc2_dict_store_to_buffer(blosc2_dict_store* dstore, void** pbuffer, size_t* psize);

/**
 * @brief Creates a read-only, contiguous in-memory dictionary from a buffer.
 *
 * The buffer must have been produced by blosc2_dict_store_to_buffer().
 *
 * @param dstore Receives the new dictionary. Must not be NULL.
 * @param buffer Serialized dictionary. Must not be NULL and must stay valid while the
 * dictionary is alive (it is NOT copied).
 * @param size Buffer size in bytes; must be greater than 0.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 *
 * @note The result has storage type B2_DS_MEMORY_CONTIGUOUS and mode RDONLY.
 *
 * @sa #blosc2_dict_store_to_buffer
 */
BLOSC_EXPORT int blosc2_dict_store_from_buffer(blosc2_dict_store** dstore, void* buffer, size_t size);

/*********************************************************************
  Introspection API.
*********************************************************************/

/**
 * @brief Get the byte window of an externalized member in a read-only B2Z.
 *
 * @param dstore B2Z owner opened in RDONLY mode.
 * @param key Nonempty dictionary key.
 * @param offset Output byte offset of the serialized container's data in the
 * archive, not the ZIP local header.
 * @param length Output serialized container size in bytes.
 * @return BLOSC2_ERROR_SUCCESS, BLOSC2_ERROR_NOT_FOUND for a missing key,
 * BLOSC2_ERROR_INVALID_PARAM for an unsupported mode/backend or embedded value,
 * or another negative error code. Non-NULL outputs are zeroed on failure.
 *
 * Does not load or allocate the member. Embedded/remote values have no separate
 * ZIP window. The window remains valid only while the archive is unchanged.
 */
BLOSC_EXPORT int blosc2_dict_store_member_window(blosc2_dict_store* dstore, const uint8_t* key,
                                                int64_t* offset, size_t* length);

/**
 * @brief Returns the number of keys currently stored.
 *
 * @param dstore Dictionary. Must not be NULL.
 * @return The number of keys.
 */
BLOSC_EXPORT size_t blosc2_dict_store_get_length(const blosc2_dict_store* dstore);

/**
 * @brief Returns the access mode the dictionary was created/opened with.
 *
 * @param dstore Dictionary. Must not be NULL.
 * @return The access mode.
 */
BLOSC_EXPORT blosc2_store_open_mode blosc2_dict_store_get_open_mode(const blosc2_dict_store* dstore);

/*********************************************************************
  Get / Set / Remove API.
*********************************************************************/

/**
 * @brief Reports whether a key exists.
 *
 * Keys are matched verbatim ("a/b" != "/a/b").
 *
 * @param dstore Dictionary. If NULL, returns false.
 * @param key Key. If NULL, returns false.
 * @return true if the key is present, false otherwise.
 *
 * @sa #blosc2_dict_store_get
 */
BLOSC_EXPORT bool blosc2_dict_store_contains_key(const blosc2_dict_store* dstore, const uint8_t* key);

/**
 * @brief Retrieves the value associated with a key.
 *
 * Inspect @p item->tag (not @p item->schunk, which overlaps @p remote.urlbase). Ownership
 * depends on the source (map vs EmbedStore), not the backend, so always release the result
 * with blosc2_store_value_free() when done.
 *
 * @param dstore Dictionary. Must not be NULL.
 * @param key Key. Must not be NULL.
 * @param item Receives the value. Must not be NULL.
 * @return BLOSC2_ERROR_SUCCESS, BLOSC2_ERROR_NOT_FOUND, or another negative error code.
 *
 * @sa #blosc2_dict_store_set, #blosc2_dict_store_remove, #blosc2_dict_store_contains_key
 */
BLOSC_EXPORT int blosc2_dict_store_get(const blosc2_dict_store* dstore, const uint8_t* key, blosc2_store_value* item);

/**
 * @brief Inserts or replaces the value associated with a key.
 *
 * The length is unchanged on replace.
 *
 * @param dstore Dictionary. Must not be NULL.
 * @param key Key. Must not be NULL nor empty.
 * @param value Value to store. Must not be NULL.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code (BLOSC2_ERROR_FAILURE if RDONLY).
 *
 * @warning For B2_DS_MEMORY_SPARSE the dictionary does NOT take ownership of the value: it
 * must stay alive while the key remains in the dictionary.
 *
 * @sa #blosc2_dict_store_get, #blosc2_dict_store_remove
 */
BLOSC_EXPORT int blosc2_dict_store_set(blosc2_dict_store* dstore, const uint8_t* key, blosc2_store_value* value);

/**
 * @brief Returns the current EmbedStore threshold of the dictionary.
 *
 * @param dstore Dictionary. Must not be NULL.
 * @return The threshold.
 */
BLOSC_EXPORT int64_t blosc2_dict_store_get_threshold(const blosc2_dict_store* dstore);

/**
 * @brief Sets the EmbedStore threshold of the dictionary.
 *
 * Super-chunks smaller than @p threshold are stored in the inner EmbedStore;
 * with a threshold of 0 or less, values are always externalized. The dictionary
 * always keeps its inner EmbedStore.
 *
 * @param dstore Dictionary. Must not be NULL.
 * @param threshold New threshold.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 */
BLOSC_EXPORT int blosc2_dict_store_set_threshold(blosc2_dict_store* dstore, int64_t threshold);

/**
 * @brief Removes a key.
 *
 * On disk backends it also deletes the backing file. Removing a missing key succeeds
 * silently.
 *
 * @param dstore Dictionary. Must not be NULL.
 * @param key Key. Must not be NULL.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 *
 * @sa #blosc2_dict_store_get, #blosc2_dict_store_set
 */
BLOSC_EXPORT int blosc2_dict_store_remove(blosc2_dict_store* dstore, const uint8_t* key);

/**
 * @brief Attach store-level metadata to a dictionary.
 *
 * @param dstore Dictionary. Must not be NULL.
 * @param vlmeta Metadata container. Must not be NULL.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 *
 * Ownership transfers to the dictionary only on success; on failure the caller
 * remains the owner and must release the container. Passing the container that
 * is already attached is a successful no-op. RDONLY and closed dictionaries
 * reject the operation. The previous container, if any, is released.
 *
 * Metadata is persisted as a reserved vlmeta of the inner EmbedStore and is
 * written on close and on export when materialized, even if not modified.
 *
 * @sa #blosc2_dict_store_get_vlmeta, #blosc2_dict_store_delete_vlmeta
 */
BLOSC_EXPORT int blosc2_dict_store_set_vlmeta(blosc2_dict_store* dstore, blosc2_store_vlmeta* vlmeta);

/**
 * @brief Lazily load and borrow the dictionary's metadata container.
 *
 * @param dstore Dictionary.
 * @param vlmeta Output borrowed container, or NULL when metadata is absent.
 * Set to NULL on failure. Loading failures leave metadata unloaded for retry.
 * @return Zero on success, or a negative error code.
 *
 * The container is materialized only on first access. Its pointer is valid
 * until the next set_vlmeta()/delete_vlmeta() or until the dictionary is freed,
 * and must not be released by the caller. Reading an absent container does
 * not create one. Individual attribute contents remain compressed until read.
 * Mutations through this pointer are persisted on writable close/export;
 * read-only stores do not persist them.
 */
BLOSC_EXPORT int blosc2_dict_store_get_vlmeta(blosc2_dict_store* dstore, blosc2_store_vlmeta** vlmeta);

/**
 * @brief Remove all dictionary metadata.
 *
 * Releases the attached container, if any. Idempotent. RDONLY and closed
 * dictionaries reject the operation.
 *
 * @param dstore Dictionary. Must not be NULL.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 */
BLOSC_EXPORT int blosc2_dict_store_delete_vlmeta(blosc2_dict_store* dstore);

/*********************************************************************
  Iterator API.
*********************************************************************/

/**
 * @brief Creates an iterator over the live keys of a dictionary.
 *
 * @param dstore Dictionary. Must not be NULL.
 * @return A new iterator, or NULL on failure. Release it with blosc2_dict_store_iter_free().
 *
 * @warning Do not insert or remove entries while iterating; the iteration order is
 * unspecified.
 */
BLOSC_EXPORT blosc2_dict_store_iter* blosc2_dict_store_iter_new( blosc2_dict_store* dstore );

/**
 * @brief Releases an iterator.
 *
 * @param iter Iterator to free. If NULL, this function does nothing.
 */
BLOSC_EXPORT void blosc2_dict_store_iter_free( blosc2_dict_store_iter* iter );

/**
 * @brief Advances the iterator to the next live entry.
 *
 * @param iter Iterator. Must not be NULL.
 * @return true if a new entry is available, false when the iteration is over.
 *
 * @note It must be called before blosc2_dict_store_iter_get_key() and
 * blosc2_dict_store_iter_get_container().
 */
BLOSC_EXPORT bool blosc2_dict_store_iter_next( blosc2_dict_store_iter *iter );

/**
 * @brief Returns the key of the current entry.
 *
 * @param iter Iterator.
 * @return The key.
 *
 * @note Valid only after blosc2_dict_store_iter_next() returned true.
 */
BLOSC_EXPORT const uint8_t* blosc2_dict_store_iter_get_key( const blosc2_dict_store_iter *iter );

/**
 * @brief Returns the value of the current entry.
 *
 * Release the result with blosc2_store_value_free() when done.
 *
 * @param iter Iterator. Must not be NULL.
 * @param item Receives the value. Must not be NULL.
 * @return BLOSC2_ERROR_SUCCESS, or a negative error code.
 *
 * @note Valid only after blosc2_dict_store_iter_next() returned true.
 *
 * @sa #blosc2_dict_store_get
 */
BLOSC_EXPORT int blosc2_dict_store_iter_get_container( const blosc2_dict_store_iter *iter, blosc2_store_value* item );

/*********************************************************************
  TreeStore.
*********************************************************************/

/**
 * @brief Opaque handle to an owning hierarchical store or a borrowed subtree view.
 *
 * Owners manage the index and persistence resources and always own an inner
 * EmbedStore. Views share an owner's data and interpret keys relative to their
 * own root; the owner must outlive all its views. Release either kind of handle
 * with blosc2_tree_store_free(). Paths use '/' separators.
 *
 * @sa blosc2_tree_store_new, blosc2_tree_store_open, blosc2_tree_store_from_buffer
 * @sa blosc2_tree_store_get_subtree
 */
typedef struct blosc2_tree_store blosc2_tree_store;

/**
 * @brief Opaque traversal handle for the indexed nodes of a TreeStore.
 *
 * A walker borrows trie nodes from the ultimate owner, which must outlive it.
 * The trie must not be mutated during traversal. Release the handle with
 * blosc2_tree_store_walker_free(); doing so does not free or close the owner.
 *
 * @sa blosc2_tree_store_walker_new, blosc2_tree_store_walker_next
 */
typedef struct blosc2_tree_store_walker blosc2_tree_store_walker;

/**
 * @brief Create an owning TreeStore in read/write mode.
 *
 * @param tstore Output handle; free it with blosc2_tree_store_free().
 * @param urlpath NULL for sparse memory storage, or a new .b2d/.b2z path.
 * @param estore Optional EmbedStore backed by a contiguous SChunk. If NULL, a
 * new one is created, so every TreeStore owner always has one. On success the
 * TreeStore owns it. A non-contiguous EmbedStore is rejected with
 * BLOSC2_ERROR_INVALID_PARAM without taking ownership.
 * @param threshold Disk values with nbytes strictly below this threshold are
 * embedded. Nonpositive values disable embedding of SChunks. Sparse memory
 * storage borrows the caller's SChunks instead of applying this threshold.
 * @return BLOSC2_ERROR_SUCCESS on success, or a negative error code.
 *
 * Existing destinations are rejected. Borrowed SChunks must remain valid while
 * stored. Freeing the TreeStore does not free these caller-owned SChunks.
 */
BLOSC_EXPORT int blosc2_tree_store_new(blosc2_tree_store** tstore, const uint8_t* urlpath, blosc2_embed_store* estore, int64_t threshold);

/**
 * @brief Open a disk-backed TreeStore using the default I/O backend.
 *
 * @param tstore Output owning handle; NULL on failure after argument validation.
 * @param urlpath A .b2d directory or .b2z archive.
 * @param mode RDONLY/RDWR require an existing store; WRONLY creates a new store
 * and rejects an existing path. WRONLY does not permit get().
 * @return BLOSC2_ERROR_SUCCESS on success, or a negative error code.
 * @sa blosc2_tree_store_open_udio
 */
BLOSC_EXPORT int blosc2_tree_store_open(blosc2_tree_store** tstore, const uint8_t* urlpath, blosc2_store_open_mode mode);

/**
 * @brief Open a TreeStore with an explicit I/O configuration.
 *
 * Parameters and modes are as in blosc2_tree_store_open(); io must be non-NULL.
 * The configuration is passed to the embedded container's open operation;
 * ZIP enumeration and filesystem operations still use the persistence backend.
 * @return BLOSC2_ERROR_SUCCESS on success, or a negative error code.
 */
BLOSC_EXPORT int blosc2_tree_store_open_udio(blosc2_tree_store** tstore, const uint8_t* urlpath, blosc2_store_open_mode mode, blosc2_io* io);

/**
 * @brief Close an owner, persisting writable disk storage, without freeing it.
 *
 * Subsequent close calls are no-ops. set() and remove() reject a closed owner.
 * The owner is marked closed only on success; a failed close can be retried.
 * Closing a view is a no-op and does not close its owner.
 * For B2Z, close publishes the archive but keeps its working directory and
 * backing I/O resources alive until free().
 * @return BLOSC2_ERROR_SUCCESS on success, or a negative error code.
 */
BLOSC_EXPORT int blosc2_tree_store_close(blosc2_tree_store* tstore);

/**
 * @brief Free a handle without implicitly calling close(). Accepts NULL.
 *
 * For an owner this frees its index, EmbedStore and persistence resources,
 * invalidating all its views and walkers. Call close() first to persist writes.
 * For a view only its handle and owned prefix are freed.
 * Borrowed sparse SChunks and from_buffer() input buffers are never freed.
 */
BLOSC_EXPORT void blosc2_tree_store_free(blosc2_tree_store* tstore);

/**
 * @brief Test whether key holds a value, rather than only a group node.
 *
 * View keys are relative to the view, including keys starting with '/'.
 * @return true if a value exists; false for missing keys, NULL arguments or
 * an invalid view key. This operation does not load the value.
 */
BLOSC_EXPORT bool blosc2_tree_store_contains_key(const blosc2_tree_store* tstore, const uint8_t* key);

/**
 * @brief Retrieve the value at key, relative to the handle's root.
 *
 * @param tstore TreeStore or subtree view to read.
 * @param key Path to the value.
 * @param value Output value. Release successful results with
 * blosc2_store_value_free(); needs_free distinguishes owned from borrowed data.
 * @return BLOSC2_ERROR_SUCCESS, BLOSC2_ERROR_NOT_FOUND for a missing value or
 * group node, or another negative error code. WRONLY is rejected.
 *
 * In a view, '/' addresses the view root itself. Keys must not be empty.
 */
BLOSC_EXPORT int blosc2_tree_store_get(const blosc2_tree_store* tstore, const uint8_t* key, blosc2_store_value* value);

/**
 * @brief Insert or replace a SChunk at a nonempty key.
 *
 * The owner's root is always a group and cannot be replaced by a leaf.
 * Intermediate group nodes are created as needed. Sparse memory owners
 * borrow the SChunk; disk owners serialize it. The input value is not consumed.
 * A view writes to its owner at the translated key. RDONLY and closed owners
 * reject writes. Only BLOSC2_STORE_VALUE_SCHUNK values are currently supported.
 * @return BLOSC2_ERROR_SUCCESS on success, or a negative error code.
 */
BLOSC_EXPORT int blosc2_tree_store_set(blosc2_tree_store* tstore, const uint8_t* key, blosc2_store_value* value);

/**
 * @brief Remove a leaf or recursively remove a group and its metadata.
 *
 * "/" clears the handle's subtree, including its initial group's metadata.
 * The owner's root remains reusable. Empty ancestors without metadata are
 * pruned. Removal is retryable after I/O errors, but is not transactional
 * across members: some members may already have been deleted on failure.
 * View keys address the shared owner. RDONLY and closed owners reject removal.
 * @return BLOSC2_ERROR_SUCCESS, BLOSC2_ERROR_NOT_FOUND if no node exists,
 * or another negative error code.
 */
BLOSC_EXPORT int blosc2_tree_store_remove(blosc2_tree_store* tstore, const uint8_t* key);

/**
 * @brief Borrow the metadata of a group node, loading it on first access.
 * @param tstore Owner or view. The owner must remain open and alive.
 * @param path Group path relative to the handle; NULL and "/" address its root.
 * @param vlmeta Output borrowed mutable handle, or NULL for absent metadata.
 * @return Success, NOT_FOUND for a missing group, INVALID_PARAM for a leaf
 * (including leaf ancestors), closed/WRONLY stores, or another negative error.
 *
 * A failed load leaves the output NULL and can be retried. Reading never creates
 * groups. The same pointer is returned until replacement, deletion, recursive
 * removal or owner destruction. Do not free it or attach it to another group.
 * RDONLY handles permit in-memory mutations through this borrowed pointer;
 * those mutations are not written back by close().
 */
BLOSC_EXPORT int blosc2_tree_store_get_vlmeta(blosc2_tree_store* tstore, const uint8_t* path,
                                             blosc2_store_vlmeta** vlmeta);

/**
 * @brief Set a group's metadata, creating missing group nodes.
 * @param tstore Writable, open owner or view.
 * @param path Group path; NULL and "/" address the handle's root.
 * @param vlmeta Non-NULL metadata; ownership transfers only on success.
 * @return Success or a negative error. Leaf paths/ancestors are rejected.
 *
 * Replaces and frees the previous container without loading it. Passing the
 * already attached pointer is a no-op. Empty containers are distinct from
 * absence and keep childless groups alive. Materialized containers are saved
 * on writable close/export; unloaded containers are preserved without loading.
 */
BLOSC_EXPORT int blosc2_tree_store_set_vlmeta(blosc2_tree_store* tstore, const uint8_t* path,
                                             blosc2_store_vlmeta* vlmeta);

/**
 * @brief Delete all metadata of a group without loading the old container.
 * @param tstore Writable, open owner or view.
 * @param path Group path; NULL and "/" address the handle's root.
 * @return Success (also when absent), or a negative error.
 *
 * Releases the container and its private storage. Childless groups without
 * metadata are pruned; the root remains. Leaf paths/ancestors are rejected.
 */
BLOSC_EXPORT int blosc2_tree_store_delete_vlmeta(blosc2_tree_store* tstore, const uint8_t* path);

/**
 * @brief Count stored values, excluding group nodes.
 *
 * A view counts only values under its prefix, including a value at its root.
 * @return Value count, or zero for NULL. For views, enumeration failures also
 * return zero; this function cannot report an error separately.
 */
BLOSC_EXPORT size_t blosc2_tree_store_get_length(const blosc2_tree_store* tstore);

/**
 * @brief Change the owner's embedding threshold for subsequent disk writes.
 *
 * A view changes the same setting as its owner and sibling views.
 * Values are embedded when nbytes < threshold; nonpositive values disable it.
 * Existing values are not moved until overwritten.
 * @return BLOSC2_ERROR_SUCCESS, or BLOSC2_ERROR_NULL_POINTER for NULL.
 */
BLOSC_EXPORT int blosc2_tree_store_set_threshold(blosc2_tree_store* tstore, int64_t threshold);

/**
 * @brief Get the shared owner's embedding threshold.
 * @return Threshold, or zero for NULL.
 */
BLOSC_EXPORT int64_t blosc2_tree_store_get_threshold(const blosc2_tree_store* tstore);

/**
 * @brief Read the owner's b2tree container version, also through a view.
 * @return Nonnegative version on success, or a negative error code.
 */
BLOSC_EXPORT int blosc2_tree_store_get_version(const blosc2_tree_store* tstore);

BLOSC_EXPORT blosc2_store_open_mode blosc2_tree_store_get_open_mode(const blosc2_tree_store* tstore);

/**
 * @brief Serialize a sparse memory owner to a newly allocated ZIP buffer.
 *
 * @param tstore In-memory TreeStore to serialize.
 * @param pbuffer Output buffer; the caller must free() it.
 * @param psize Output size in bytes.
 * @return BLOSC2_ERROR_SUCCESS on success, or a negative error code.
 *
 * Views, disk owners and contiguous-buffer owners are not supported.
 * The source and its borrowed SChunks remain owned by their current owners.
 */
BLOSC_EXPORT int blosc2_tree_store_to_buffer(const blosc2_tree_store* tstore, void** pbuffer, size_t* psize);

/**
 * @brief Export a TreeStore to a new B2Z archive.
 *
 * @param tstore TreeStore or subtree view to export.
 * @param destination_urlpath A new path ending in .b2z.
 * Supports memory owners and conversion between B2D and B2Z.
 * Views export only their visible values, with the view prefix rebased to '/'.
 * Views rooted at a value and views of WRONLY owners are not supported.
 * Conversion to an owner's current disk format is not supported.
 * An existing destination is never overwritten. The source remains open.
 *
 * Memory owners and views copy visible leaves into a new disk store using the
 * owner's threshold. Opened leaves are released after writing each snapshot.
 * Group metadata is preserved, including empty containers; a view's initial
 * group metadata becomes root metadata. RDONLY mutations are not exported.
 * @return BLOSC2_ERROR_SUCCESS on success, or a negative error code.
 * @sa blosc2_tree_store_to_b2d
 */
BLOSC_EXPORT int blosc2_tree_store_to_b2z(blosc2_tree_store* tstore, const uint8_t* destination_urlpath);

/**
 * @brief Export a TreeStore to a new .b2d directory.
 *
 * Uses the same ownership, view and no-overwrite rules as
 * blosc2_tree_store_to_b2z(). A B2D owner cannot be exported to B2D again.
 * @return BLOSC2_ERROR_SUCCESS on success, or a negative error code.
 */
BLOSC_EXPORT int blosc2_tree_store_to_b2d(blosc2_tree_store* tstore, const uint8_t* destination_urlpath);

/**
 * @brief Open an owning, read-only TreeStore over a borrowed ZIP buffer.
 *
 * @param tstore Output handle; free it with blosc2_tree_store_free().
 * @param buffer Borrowed input, not copied or freed by the TreeStore.
 * @param size Size of the buffer in bytes; must be positive.
 * @return BLOSC2_ERROR_SUCCESS on success, or a negative error code.
 *
 * The caller must keep buffer alive and unchanged until the owner and all its
 * views and walkers are no longer used. Free the handle before freeing buffer.
 */
BLOSC_EXPORT int blosc2_tree_store_from_buffer(blosc2_tree_store** tstore, void* buffer, size_t size);

/**
 * @brief List direct child paths under prefix, including implicit groups.
 *
 * Paths returned by a view are relative to that view's root, not to prefix.
 * @param tstore TreeStore or subtree view to query.
 * @param prefix Path of the parent node.
 * @param node_names Output array of allocated NUL-terminated paths. The caller
 * must free() each string and then the array. Ordering is not guaranteed.
 * @param size Number of returned paths.
 * @return BLOSC2_ERROR_SUCCESS (also for an existing node without children),
 * BLOSC2_ERROR_NOT_FOUND for an unknown prefix, or another negative error code.
 */
BLOSC_EXPORT int blosc2_tree_store_get_children(const blosc2_tree_store* tstore, const uint8_t* prefix, uint8_t*** node_names, size_t* size);

/**
 * @brief List known paths under prefix, recursively, including group nodes.
 *
 * The queried prefix itself is also returned when it is present in the trie.
 * Allocation, view-relative paths and ordering follow get_children().
 * @return BLOSC2_ERROR_SUCCESS, BLOSC2_ERROR_NOT_FOUND for an unknown prefix,
 * or another negative error code.
 */
BLOSC_EXPORT int blosc2_tree_store_get_descendants(const blosc2_tree_store* tstore, const uint8_t* prefix, uint8_t*** node_names, size_t* size);

/**
 * @brief Create a mutable borrowed view. The owner must outlive all its views.
 *
 * @param tstore TreeStore or subtree view to borrow from.
 * @param prefix Path to the new view's root.
 * @param subtree Output handle; release with blosc2_tree_store_free().
 * The prefix is relative to the current view, even when it starts with '/'.
 * It need not exist. Freeing or closing a view does not free or close its owner.
 * Empty prefixes are rejected; repeated/trailing '/' separators are normalized.
 * A view of a view refers directly to the ultimate owner and does not depend on
 * the intermediate view's lifetime. Removing a node does not invalidate the view:
 * later reads resolve its path again, and writes can recreate missing groups.
 * A view inherits its owner's access mode; it does not make an RDONLY owner
 * writable. The view and its owner share threshold and version information.
 * Exporting a view to a buffer is not supported.
 * @return BLOSC2_ERROR_SUCCESS on success, or a negative error code.
 */
BLOSC_EXPORT int blosc2_tree_store_get_subtree(blosc2_tree_store* tstore, const uint8_t* prefix,
                                             blosc2_tree_store** subtree);

/**
 * @brief Get the byte window of an externalized leaf in a read-only B2Z.
 *
 * @param tstore B2Z owner opened in RDONLY mode, or a view of that owner.
 * @param key Nonempty key, relative to the handle's root.
 * @param offset Output byte offset of the serialized container's data in the
 * owner's archive, not the ZIP local header.
 * @param length Output serialized container size in bytes.
 * @return BLOSC2_ERROR_SUCCESS, BLOSC2_ERROR_NOT_FOUND for a missing key,
 * BLOSC2_ERROR_INVALID_PARAM for group/object nodes, embedded values or an
 * unsupported mode/backend, or another negative error code.
 *
 * Non-NULL outputs are zeroed on failure. No member data is loaded or allocated.
 * The window remains valid only while the owner's archive is unchanged.
 */
BLOSC_EXPORT int blosc2_tree_store_member_window(blosc2_tree_store* tstore, const uint8_t* key, int64_t* offset, size_t* length);

/**
 * @brief Create a walker over the indexed trie under root.
 *
 * @param tstore TreeStore or subtree view to traverse.
 * @param root Start path, relative to the handle's root.
 * @param topdown true for pre-order, false for post-order.
 * @return Walker to free with blosc2_tree_store_walker_free(), or NULL on error.
 *
 * The owner must outlive the walker. Do not mutate the trie while walking:
 * unlike views, walkers retain pointers to nodes. Both embedded and external
 * leaves are indexed; private metadata carriers are not. A walker from a view owns a copy of the view prefix
 * and does not require that view handle to remain alive.
 */
BLOSC_EXPORT blosc2_tree_store_walker* blosc2_tree_store_walker_new(blosc2_tree_store* tstore, const uint8_t* root, bool topdown);

/**
 * @brief Free a walker and its temporary buffers. Accepts NULL.
 * Does not free or close the TreeStore owner.
 */
BLOSC_EXPORT void blosc2_tree_store_walker_free(blosc2_tree_store_walker* walker);

/**
 * @brief Advance to the next node and refresh its child-name lists.
 * @return true for a current node; false at the end or on error.
 */
BLOSC_EXPORT bool blosc2_tree_store_walker_next(blosc2_tree_store_walker* walker);

/**
 * @brief Get the current absolute path, relative to the handle used to walk.
 * @return Borrowed NUL-terminated path, or NULL if no node is current.
 * Valid after a successful next(), until the next advance or walker destruction.
 */
BLOSC_EXPORT const uint8_t* blosc2_tree_store_walker_get_current_path(const blosc2_tree_store_walker* walker);

/**
 * @brief Get the current node's direct child group names (not full paths).
 * @param walker Walker positioned on the parent node.
 * @param size Output number of names; must be non-NULL.
 * @return Borrowed array of borrowed strings. NULL is valid when size is zero.
 * Valid after successful next(), until the next advance or walker destruction.
 */
BLOSC_EXPORT const uint8_t* const* blosc2_tree_store_walker_get_group_nodes(const blosc2_tree_store_walker* walker, size_t* size);

/**
 * @brief Get the current node's direct leaf or object child names.
 * Ownership and validity are as in blosc2_tree_store_walker_get_group_nodes().
 */
BLOSC_EXPORT const uint8_t* const* blosc2_tree_store_walker_get_leaf_nodes(const blosc2_tree_store_walker* walker, size_t* size);

/**
 * @brief Retrieve a descendant's value starting at the walker's current node.
 *
 * @param walker Walker positioned by a successful next().
 * @param relative_leaf Nonempty path relative to the current node, not to the
 * owner's root. Leading and repeated '/' separators are ignored. A slash-only
 * path addresses the current node itself. NULL, empty paths and '.'/'..' segments
 * are rejected; parent navigation is not supported.
 * @param value Output value, cleared on failure. Release successful results with
 * blosc2_store_value_free(); sparse SChunks are borrowed, disk/buffer reads owned.
 * @return BLOSC2_ERROR_SUCCESS, BLOSC2_ERROR_NOT_FOUND for a group node or when
 * no node is current, or another negative error code. WRONLY owners are rejected.
 *
 * Names from walker_get_leaf_nodes() may be passed directly; paths such as
 * "subgroup/data" are also accepted. Trie lookup starts at the current node,
 * without traversing from the root. This also applies to walkers over views.
 * Both embedded and external descendants are enumerated by the walker.
 */
BLOSC_EXPORT int blosc2_tree_store_walker_get_container(const blosc2_tree_store_walker* walker, const uint8_t* relative_leaf, blosc2_store_value* value);

#endif //BLOSC_STORES_H
