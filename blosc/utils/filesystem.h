/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/
#ifndef BLOSC_FILESYSTEM_H
#define BLOSC_FILESYSTEM_H

#include <blosc2.h>

#if defined(_WIN32) || defined(__MINGW32__)
#if defined(__MINGW32__)
#include <dirent.h>
#include <libgen.h>
#endif
#include <stdlib.h>
#include <direct.h>
#include <io.h>
#define MKDIR(path) _mkdir(path)
#define RMDIR(path) _rmdir(path)
#define STAT(filename, buf) _stat(filename, buf)
#define GETPID() _getpid()
#define OPEN(path) _open((path), _O_RDWR | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE)
#define BLOSC_FSYNC(fd) _commit(fd)
#define CLOSE(fd) _close(fd)
#else
#include <unistd.h>
#include <dirent.h>
#include <libgen.h>
#define MKDIR(path) mkdir(path, 0700)
#define RMDIR(path) rmdir(path)
#define STAT(filename, buf) stat(filename, buf)
#define GETPID() getpid()
#define OPEN(path) open((path), O_RDWR | O_CREAT | O_EXCL, 0600)
#define BLOSC_FSYNC(fd) fsync(fd)
#define CLOSE(fd) close(fd)
#endif

#ifdef _WIN32
#define PATH_SEPARATOR '\\'
#else
#define PATH_SEPARATOR '/'
#endif

int fs_mkdir(const char* dir_path);
/* Join strings and adapt separators to the native filesystem. No validation or
   filesystem queries. The caller owns *out; it is NULL on failure. */
int fs_path_join(const char* base, const char* relative, char** out);
/* Validate external member names at open/enumeration time: canonical relative
   paths plus host-specific component restrictions. No filesystem queries. */
bool fs_relative_path_is_valid(const char* relative);
/* Borrowed canonical relative name; regular files only, no symbolic links or
   reparse points. Negative callback results abort enumeration. */
typedef int (*fs_file_callback)(void* ctx, const char* relative, int64_t size);
int fs_directory_foreach(const char* directory, bool recursive, fs_file_callback callback, void* ctx);
int fs_create_tmp_file(const char* path, char** out);
int fs_create_tmp_dir(char** ptmpdir_path);
int fs_create_tmp_dir_alongside(const char* base, char** ptmpdir_path);
int fs_remove_dir_recursive(const char* dir_path);
/* Remove a file, never a directory. Missing files are already removed. */
int fs_remove_file(const char* path);
int fs_create_dir_recursive(const char* dir_path);
int fs_create_dir_recursive_check_extension_paths(const char* dir_path);
int fs_atomic_file_rename(const char* from, const char* to);
int fs_file_exists(const char* path);

/* Synchronize the parent directory where supported (a no-op on Windows). */
int fs_sync_parent_dir(const char* path);
int fs_sync_file(const char* path);
int fs_atomic_schunk_write(const char* path, blosc2_schunk* schunk);

int fs_realpath(const char* path, char** out_path);

#endif //BLOSC_FILESYSTEM_H
