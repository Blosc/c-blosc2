/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#include "filesystem.h"

#include <blosc2.h>
#include <blosc-private.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

#include <string_manipulation.h>
#include "blosc-checked.h"

#define MAX_ATTEMPTS 10

int fs_mkdir(const char* path) {
    assert(path != NULL);
    if (path[0] == '\0') {
        BLOSC_TRACE_ERROR("Path cannot be equal to the empty string");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (MKDIR(path) != 0) {
        int err = errno;
        if (err == EEXIST) {
            BLOSC_TRACE_ERROR("%s already exists in the filesystem", path);
        }
        return BLOSC2_ERROR_FAILURE;
    }
    return BLOSC2_ERROR_SUCCESS;
}

/* Join `base` and `relative` into a native filesystem path.
   The caller owns *out and must release it with free(). */
int fs_path_join(const char* base, const char* relative, char** out) {
    assert(base != NULL && relative != NULL && out != NULL);
    *out = NULL;

    size_t base_length = strlen(base);
    size_t relative_length = strlen(relative);
    bool separator = base_length > 0 && base[base_length - 1] != '/';
#ifdef _WIN32
    separator = separator && base[base_length - 1] != '\\';
#endif
    size_t total;
    if (!blosc2_checked_add_size(base_length, relative_length, &total) ||
        !blosc2_checked_add_size(total, separator ? 2 : 1, &total)) {
        BLOSC_TRACE_ERROR("Path is too long to join");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    char* path = malloc(total);
    if (path == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate memory for joined path");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    memcpy(path, base, base_length);
    size_t pos = base_length;
    if (separator) path[pos++] = PATH_SEPARATOR;
    memcpy(path + pos, relative, relative_length + 1);
#ifdef _WIN32
    for (char* p = path; *p != '\0'; p++) {
        if (*p == '/') *p = '\\';
    }
#endif
    *out = path;
    return BLOSC2_ERROR_SUCCESS;
}

#ifdef _WIN32
static bool s_windows_component_is_valid(const char* component, size_t length) {
    if (component[length - 1] == '.' || component[length - 1] == ' ') return false;
    size_t stem = 0;
    while (stem < length && component[stem] != '.') stem++;
    /* DOS device names remain reserved even when followed by an extension. */
    if ((stem == 3 && (_strnicmp(component, "CON", 3) == 0 ||
                       _strnicmp(component, "PRN", 3) == 0 ||
                       _strnicmp(component, "AUX", 3) == 0 ||
                       _strnicmp(component, "NUL", 3) == 0)) ||
        (stem == 4 && (_strnicmp(component, "COM", 3) == 0 ||
                       _strnicmp(component, "LPT", 3) == 0) &&
                       component[3] >= '1' && component[3] <= '9')) return false;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)component[i];
        if (c < 32 || strchr(":<>\"|?*", c) != NULL) return false;
    }
    return true;
}
#endif

bool fs_relative_path_is_valid(const char* relative) {
    if (relative == NULL || relative[0] == '\0' || relative[0] == '/' ||
        strchr(relative, '\\') != NULL || relative[1] == ':') return false;
    const char* segment = relative;
    for (const char* p = relative; ; p++) {
        if (*p != '/' && *p != '\0') continue;
        size_t length = (size_t)(p - segment);
        if (length == 0 || (length == 1 && segment[0] == '.') ||
            (length == 2 && segment[0] == '.' && segment[1] == '.')) return false;
#ifdef _WIN32
        if (!s_windows_component_is_valid(segment, length)) return false;
#endif
        if (*p == '\0') return true;
        segment = p + 1;
    }
}

static int s_directory_foreach(const char* base, const char* relative, bool recursive,
                               fs_file_callback callback, void* ctx) {
    char* directory = NULL;
    int rc = relative == NULL ? string_duplicate((const uint8_t*)base, (uint8_t**)&directory)
                             : fs_path_join(base, relative, &directory);
    if (rc < 0) return rc;
#ifdef _WIN32
    char* pattern = NULL;
    rc = fs_path_join(directory, "*", &pattern);
    free(directory);
    if (rc < 0) return rc;
    WIN32_FIND_DATAA data;
    HANDLE handle = FindFirstFileA(pattern, &data);
    free(pattern);
    if (handle == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND) return BLOSC2_ERROR_SUCCESS;
        BLOSC_TRACE_ERROR("Could not enumerate directory '%s': Windows error %lu", base, (unsigned long)error);
        return BLOSC2_ERROR_FILE_OPEN;
    }
    size_t prefix_length = relative == NULL ? 0 : strlen(relative);
    do {
        const char* name = data.cFileName;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        if (data.dwFileAttributes & (FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        char* member = NULL;
        /* Build canonical member names directly; never convert them to native
           separators and back. The prefix is already canonical. */
        size_t name_length = strlen(name);
        size_t member_size;
        if (!blosc2_checked_add_size(prefix_length, name_length, &member_size) ||
            !blosc2_checked_add_size(member_size, relative == NULL ? 1 : 2, &member_size)) {
            BLOSC_TRACE_ERROR("Directory member path is too long");
            rc = BLOSC2_ERROR_INVALID_PARAM;
            break;
        }
        member = malloc(member_size);
        if (member == NULL) {
            BLOSC_TRACE_ERROR("Could not allocate directory member path");
            rc = BLOSC2_ERROR_MEMORY_ALLOC;
            break;
        }
        size_t pos = 0;
        if (relative != NULL) {
            memcpy(member, relative, prefix_length);
            pos = prefix_length;
            member[pos++] = '/';
        }
        memcpy(member + pos, name, name_length + 1);
        if (!fs_relative_path_is_valid(member)) {
            BLOSC_TRACE_ERROR("Directory entry '%s' is not a canonical relative path", member);
            rc = BLOSC2_ERROR_INVALID_PARAM;
        } else if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (recursive) rc = s_directory_foreach(base, member, true, callback, ctx);
        } else {
            ULARGE_INTEGER size;
            size.HighPart = data.nFileSizeHigh;
            size.LowPart = data.nFileSizeLow;
            rc = size.QuadPart > INT64_MAX ? BLOSC2_ERROR_INVALID_PARAM :
                 callback(ctx, member, (int64_t)size.QuadPart);
        }
        free(member);
        if (rc < 0) break;
    } while (FindNextFileA(handle, &data));
    if (rc >= 0 && GetLastError() != ERROR_NO_MORE_FILES) {
        BLOSC_TRACE_ERROR("Could not finish enumerating directory '%s'", base);
        rc = BLOSC2_ERROR_FILE_READ;
    }
    FindClose(handle);
#else
    DIR* dir = opendir(directory);
    if (dir == NULL) {
        BLOSC_TRACE_ERROR("Could not enumerate directory '%s': %s", directory, strerror(errno));
        free(directory);
        return BLOSC2_ERROR_FILE_OPEN;
    }
    free(directory);
    while (true) {
        errno = 0;
        struct dirent* item = readdir(dir);
        if (item == NULL) {
            if (errno != 0) {
                BLOSC_TRACE_ERROR("Could not finish enumerating directory '%s': %s", base, strerror(errno));
                rc = BLOSC2_ERROR_FILE_READ;
            }
            break;
        }
        if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0) continue;
        char *member = NULL, *physical = NULL;
        rc = relative == NULL ? string_duplicate((const uint8_t*)item->d_name, (uint8_t**)&member)
                              : fs_path_join(relative, item->d_name, &member);
        if (rc >= 0 && !fs_relative_path_is_valid(member)) {
            BLOSC_TRACE_ERROR("Invalid directory member path '%s'", member);
            rc = BLOSC2_ERROR_INVALID_PARAM;
        }
        if (rc >= 0) rc = fs_path_join(base, member, &physical);
        if (rc < 0) {
            free(member);
            break;
        }
        struct stat st;
        if (lstat(physical, &st) != 0) {
            BLOSC_TRACE_ERROR("Could not inspect '%s': %s", physical, strerror(errno));
            rc = BLOSC2_ERROR_FILE_READ;
        } else if (S_ISDIR(st.st_mode)) {
            if (recursive) rc = s_directory_foreach(base, member, true, callback, ctx);
        } else if (S_ISREG(st.st_mode)) {
            rc = callback(ctx, member, (int64_t)st.st_size);
        }
        free(physical);
        free(member);
        if (rc < 0) break;
    }
    closedir(dir);
#endif
    return rc;
}

int fs_directory_foreach(const char* directory, bool recursive, fs_file_callback callback, void* ctx) {
    assert(directory != NULL && callback != NULL);
    return s_directory_foreach(directory, NULL, recursive, callback, ctx);
}

static char* blosc2_normalize_dirpath(const char* dir_path) {
    if (dir_path == NULL || dir_path[0] == '\0') {
        errno = EINVAL;
        return NULL;
    }
    size_t dir_len = strlen(dir_path);
    if (dir_len == 0) {
        errno = EINVAL;
        return NULL;
    }
    char last_char = dir_path[dir_len - 1];
    char* path;
    if (last_char != '\\' && last_char != '/') {
        if (dir_len > SIZE_MAX - 2) {
            BLOSC_TRACE_ERROR("Directory path is too long");
            return NULL;
        }
        path = malloc(dir_len + 2);
        if (path == NULL) {
            return NULL;
        }
        snprintf(path, dir_len + 2, "%s/", dir_path);
    }
    else {
        if (dir_len > SIZE_MAX - 1) {
            BLOSC_TRACE_ERROR("Directory path is too long");
            return NULL;
        }
        path = malloc(dir_len + 1);
        if (path == NULL) {
            return NULL;
        }
        snprintf(path, dir_len + 1, "%s", dir_path);
    }
    return path;
}

#if defined(_WIN32) && !defined(__MINGW32__)
static int s_remove_dir_recursive(const char* dir_path) {
    const char* path = blosc2_normalize_dirpath(dir_path);
    if (path == NULL) {
        if (errno == ENOMEM) {
            return BLOSC2_ERROR_MEMORY_ALLOC;
        }
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    size_t path_len = strlen(path);

    // Build search pattern: path + "*"
    if (path_len > SIZE_MAX - 2) {
        BLOSC_TRACE_ERROR("File path is too long");
        free((void*)path);
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    char* search_path = malloc(path_len + 2);
    if (search_path == NULL) {
        free((void*)path);
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }

    snprintf(search_path, path_len + 2, "%s*", path);

    WIN32_FIND_DATAA find_data;
    HANDLE hFind = FindFirstFileA(search_path, &find_data);

    free(search_path);

    if (hFind == INVALID_HANDLE_VALUE) {
        BLOSC_TRACE_ERROR("No file or directory found at %s", path);
        free((void*)path);
        return BLOSC2_ERROR_NOT_FOUND;
    }

    int ret = BLOSC2_ERROR_SUCCESS;

    do {
        const char* name = find_data.cFileName;

        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }

        size_t name_len = strlen(name);

        if (path_len > SIZE_MAX - name_len - 1) {
            BLOSC_TRACE_ERROR("File path is too long");
            ret = BLOSC2_ERROR_INVALID_PARAM;
            break;
        }

        char* fname = malloc(path_len + name_len + 1);
        if (fname == NULL) {
            BLOSC_TRACE_ERROR(
                "Could not allocate memory to remove recursively %s",
                dir_path
            );
            ret = BLOSC2_ERROR_MEMORY_ALLOC;
            break;
        }

        snprintf(fname, path_len + name_len + 1, "%s%s", path, name);

        /* Do not descend into reparse points (junctions/symlinks): remove the
           link itself instead of walking its target. */
        if ((find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            !(find_data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            // Recursive descent
            ret = s_remove_dir_recursive(fname);
        } else {
            ret = blosc2_remove_urlpath(fname);

            if (ret < 0) {
                int err = errno;

                switch (err) {
                    case ENOENT:
                        BLOSC_TRACE_ERROR("Could not find route %s", fname);
                        break;
                    case EACCES:
                        BLOSC_TRACE_ERROR(
                            "Write permission was unexpectedly revoked "
                            "or is being used by another process at %s",
                            fname
                        );
                        break;
                    case ENAMETOOLONG:
                        BLOSC_TRACE_ERROR("Filename %s was too long", fname);
                        break;
                    default:
                        BLOSC_TRACE_ERROR("Could not remove file %s", fname);
                        break;
                }

                ret = BLOSC2_ERROR_FAILURE;
            }
        }

        free(fname);

        if (ret < 0) {
            break;
        }

    } while (FindNextFileA(hFind, &find_data));

    FindClose(hFind);

    if (ret == BLOSC2_ERROR_SUCCESS) {
        if (!RemoveDirectoryA(path)) {
            BLOSC_TRACE_ERROR("Could not remove directory %s", path);
            ret = BLOSC2_ERROR_FAILURE;
        }
    }

    free((void*)path);

    return ret;
}
#else
static int s_remove_dir_recursive(const char* dir_path) {
    const char* path = blosc2_normalize_dirpath(dir_path);
    if (path == NULL) {
        if (errno == ENOMEM) {
            return BLOSC2_ERROR_MEMORY_ALLOC;
        }
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    DIR* dr = opendir(path);
    struct stat statbuf;
    if (dr == NULL) {
        BLOSC_TRACE_ERROR("No file or directory found at %s", path);
        free((void*)path);
        return BLOSC2_ERROR_NOT_FOUND;
    }
    struct dirent *de;
    int ret;
    char* fname;
    while ((de = readdir(dr)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }

        size_t path_len = strlen(path);
        size_t name_len = strlen(de->d_name);
        size_t full_path_len = path_len + name_len;
        if (path_len > SIZE_MAX - name_len - 1) {
            BLOSC_TRACE_ERROR("File path is too long");
            closedir(dr);
            free((void*)path);
            return BLOSC2_ERROR_INVALID_PARAM;
        }
        fname = malloc(full_path_len + 1);
        if (fname == NULL) {
            BLOSC_TRACE_ERROR("Could not allocate memory to remove recursively %s", dir_path);
            closedir(dr);
            free((void*)path);
            return BLOSC2_ERROR_MEMORY_ALLOC;
        }
        snprintf(fname, full_path_len + 1, "%s%s", path, de->d_name);
        if (!stat(fname, &statbuf)) {

            if (S_ISDIR(statbuf.st_mode)) {
                // Recursive descent
                int rc = s_remove_dir_recursive(fname);
                free(fname);
                fname = NULL;
                if (rc < 0) break;
            } else {
                ret = blosc2_remove_urlpath(fname);
                if (ret < 0) {
                    int err = errno;
                    switch (err) {
                    case ENOENT:
                        BLOSC_TRACE_ERROR("Could not find route %s", (const char*)fname);
                        break;
                    case EACCES:
                        BLOSC_TRACE_ERROR("Write permission was unexpectedly revoked or is being used by another process at %s", (const char*)fname);
                        break;
                    case ENAMETOOLONG:
                        BLOSC_TRACE_ERROR("Filename %s was too long", (const char*)fname);
                        break;
                    default:
                        BLOSC_TRACE_ERROR("Could not remove file %s", fname);
                        break;
                    }
                    free(fname);
                    free((void*)path);
                    closedir(dr);
                    return BLOSC2_ERROR_FAILURE;
                }
            }
        }
        free(fname);
    }
    closedir(dr);
    rmdir(path);
    free((void*)path);
    return BLOSC2_ERROR_SUCCESS;
}
#endif

int fs_remove_dir_recursive(const char* dir_path) {
    assert(dir_path != NULL);
    if (dir_path[0] == '\0') {
        BLOSC_TRACE_ERROR("dir_path cannot be an empty string");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    return s_remove_dir_recursive(dir_path);
}

static bool s_path_separator(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

int fs_create_dir_recursive(const char* dir_path) {
    assert(dir_path != NULL);

    if (dir_path[0] == '\0') {
        BLOSC_TRACE_ERROR("dir_path cannot be an empty string");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    size_t dir_path_size = strlen(dir_path) + 1;
    if (dir_path_size >= PATH_MAX) {
        BLOSC_TRACE_ERROR("dir_path too large ");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    char tmp[PATH_MAX];
    memcpy(tmp, dir_path, dir_path_size);

    size_t start = 0;
#ifdef _WIN32
    /* Skip the native root: drive, UNC share, or extended-length root. */
    if (s_path_separator(tmp[0]) && s_path_separator(tmp[1])) {
        start = 2;
        if (tmp[2] == '?' && s_path_separator(tmp[3])) {
            start = 4;
            if (_strnicmp(tmp + start, "UNC", 3) == 0 && s_path_separator(tmp[7])) start = 8;
        }
    }
    if (start == 2 || start == 8) {
        for (int component = 0; component < 2; component++) {
            while (tmp[start] != '\0' && !s_path_separator(tmp[start])) start++;
            if (s_path_separator(tmp[start])) start++;
        }
    } else if (strlen(tmp + start) >= 2 && tmp[start + 1] == ':') {
        start += 2;
    }
    while (s_path_separator(tmp[start])) start++;
#endif
    for (char* p = tmp + start; *p != '\0'; p++) {
        if (!s_path_separator(*p) || p == tmp || s_path_separator(p[-1])) continue;
        char separator = *p;
        *p = '\0';
        struct stat st;
        if (stat(tmp, &st) != 0) {
            if (errno != ENOENT || (MKDIR(tmp) != 0 && errno != EEXIST)) {
                BLOSC_TRACE_ERROR("Could not create directory '%s': %s", tmp, strerror(errno));
                return BLOSC2_ERROR_FILE_OPEN;
            }
            if (stat(tmp, &st) != 0) {
                BLOSC_TRACE_ERROR("Could not inspect directory '%s'", tmp);
                return BLOSC2_ERROR_FILE_OPEN;
            }
        }
#ifdef _WIN32
        bool is_directory = (st.st_mode & _S_IFMT) == _S_IFDIR;
#else
        bool is_directory = S_ISDIR(st.st_mode);
#endif
        if (!is_directory) {
            BLOSC_TRACE_ERROR("Path component '%s' is not a directory", tmp);
            return BLOSC2_ERROR_FILE_OPEN;
        }
        *p = separator;
    }
    return BLOSC2_ERROR_SUCCESS;
}

int fs_create_dir_recursive_check_extension_paths(const char* dir_path) {
    assert(dir_path != NULL);

    if (dir_path[0] == '\0') {
        BLOSC_TRACE_ERROR("dir_path cannot be an empty string");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    uint8_t tmp[PATH_MAX];
    memcpy(tmp, dir_path, strlen((const char*)dir_path) + 1);

    uint8_t* ptr_last_slash = (uint8_t*) strrchr((const char*)tmp, '/');
    uint8_t* ptr_last = tmp;

    struct stat st = {0};
    bool abort = false;
    while (ptr_last <= ptr_last_slash && !abort) {

        if (*ptr_last == '/') {
            *ptr_last = '\0';

            // Check extension
            if (strrchr((const char*)tmp, '.') != NULL) {
                abort = true;
            } else if (stat((const char*)tmp, &st) != 0) {
                if (errno == ENOENT) {
                    MKDIR((const char*)tmp);
                } else {
                    BLOSC_TRACE_ERROR("Could not create directory");
                    return BLOSC2_ERROR_FILE_OPEN;
                }
            }

            *ptr_last = '/';
            if (abort) break;
        }

        ptr_last += 1;
    }

    // Abort resets the directories created
    if (abort) {

        const uint8_t* first_slash = (const uint8_t*) strchr((const char*)tmp, '/');
        while (ptr_last > first_slash) {
            if (*ptr_last == '/') {
                *ptr_last = '\0';
                blosc2_remove_urlpath((const char*)tmp);
                *ptr_last = '/';
            }

            ptr_last -= 1;
        }

        return BLOSC2_ERROR_INVALID_PARAM;
    }

    return BLOSC2_ERROR_SUCCESS;
}

static void s_fill_template(char* template) {
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    const size_t nchars = sizeof(alphabet) - 1;
    static unsigned long counter = 0;

    size_t len = strlen(template);

    char* suffix = template + len - 6;

    uint64_t state = (uint64_t)time(NULL)
                   ^ ((uint64_t)GETPID() << 32)
                   ^ (uint64_t)(uintptr_t)template;

    for (int i = 0; i < 6; i++) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL + counter++;
        suffix[i] = alphabet[(size_t)((state >> 33) % nchars)];
    }
}

BLOSC_ATTRIBUTE_UNUSED
static int my_mkdtemp(char* template) {

    for (int i = 0; i < MAX_ATTEMPTS; i+=1) {
        s_fill_template(template);
        if (MKDIR(template) == 0) {
            return BLOSC2_ERROR_SUCCESS;
        }
    }

    return BLOSC2_ERROR_FILE_OPEN;
}

static int s_open_tmp_file(char* template, int mode) {
    for (int i = 0; i < MAX_ATTEMPTS; i++) {
        s_fill_template(template);
#if defined(_WIN32) || defined(__MINGW32__)
        (void)mode;
        int fd = _open(template, _O_RDWR | _O_CREAT | _O_EXCL | _O_BINARY,
                       _S_IREAD | _S_IWRITE);
#else
        int flags = O_RDWR | O_CREAT | O_EXCL;
#ifdef O_CLOEXEC
        flags |= O_CLOEXEC;
#endif
        int fd = open(template, flags, (mode_t)mode);
#endif
        if (fd >= 0) {
            return fd;
        }
        int err = errno;
        if (err != EEXIST) {
            return -1;
        }
    }
    errno = EEXIST;
    return -1;
}

static int mkdtemp_wrap(char* template) {
#if defined(__clang__) || defined(_WIN32) || defined(__MINGW32__)
    return my_mkdtemp(template);
#elif defined(__GNUC__)
    if (mkdtemp(template) == NULL) {
        int err = errno;
        switch (err) {
        case ENOSPC:
        case EDQUOT: {
            BLOSC_TRACE_ERROR("There is no space left to create the directory");
            return BLOSC2_ERROR_FILE_WRITE;
        }
        default: {
            BLOSC_TRACE_ERROR("Unexpected error, could not create temporal directory");
            return BLOSC2_ERROR_FAILURE;
        }
        }
    }
    return BLOSC2_ERROR_SUCCESS;
#endif
}

int fs_create_tmp_dir(char** ptmpdir_path) {
    assert(ptmpdir_path != NULL);

    const char* template = ".b2.XXXXXX";
    size_t template_length = strlen(template);
    char* path = malloc(template_length + 1);
    if (path == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate buffer for the creation of a temporal directory");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    memcpy(path, template, template_length + 1);

    int rc = mkdtemp_wrap(path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not create temporal directory");
        free(path);
        return rc;
    }

    char* abs_path = NULL;
    rc = fs_realpath(path, &abs_path);
    if (rc < 0) {
        RMDIR(path);
        free(path);
        BLOSC_TRACE_ERROR("Could not resolve temporary directory path:");
        return BLOSC2_ERROR_FAILURE;
    }
    free(path);
    *ptmpdir_path = abs_path;
    return BLOSC2_ERROR_SUCCESS;
}

/* Create a unique temporary directory as a sibling of `base`, so that a later
   rename onto `base` stays within the same filesystem. The caller owns the
   returned path and must remove the directory when done. */
int fs_create_tmp_dir_alongside(const char* base, char** ptmpdir_path) {
    assert(base != NULL);
    assert(ptmpdir_path != NULL);

    *ptmpdir_path = NULL;
    if (base[0] == '\0') {
        BLOSC_TRACE_ERROR("Path cannot be the empty string");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    size_t path_size = strlen(base) + sizeof(".XXXXXX");
    char* path = malloc(path_size);
    if (path == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate buffer for the creation of a temporal directory");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    snprintf(path, path_size, "%s.XXXXXX", base);

    int rc = mkdtemp_wrap(path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not create temporary directory alongside %s", base);
        free(path);
        return rc;
    }

    *ptmpdir_path = path;
    return BLOSC2_ERROR_SUCCESS;
}

static int s_set_cloexec(int fd) {
#if defined(_WIN32)
    intptr_t os_handle = _get_osfhandle(fd);
    if (os_handle == -1) {
        errno = EBADF;
        return BLOSC2_ERROR_FAILURE;
    }
    if (!SetHandleInformation((HANDLE)os_handle, HANDLE_FLAG_INHERIT, 0)) {
        errno = EINVAL;
        return BLOSC2_ERROR_FAILURE;
    }
    return BLOSC2_ERROR_SUCCESS;
#else
    return fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
}

int fs_create_tmp_file(const char* localpath, char** tmp_path) {
    assert(localpath != NULL && tmp_path != NULL);

    *tmp_path = NULL;
    if (localpath[0] == '\0') {
        BLOSC_TRACE_ERROR("Path cannot be the empty string");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    size_t tmp_path_size = strlen(localpath) + sizeof(".XXXXXX");
    char* tmpl = malloc(tmp_path_size);
    if (tmpl == NULL) {
        BLOSC_TRACE_ERROR("Memory allocation error when creating a temporary file");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    snprintf(tmpl, tmp_path_size, "%s.XXXXXX", localpath);
#ifndef _WIN32
    struct stat target_stat;
    bool preserve_mode = stat(localpath, &target_stat) == 0;
    mode_t target_mode = preserve_mode ? target_stat.st_mode & 07777 : 0;
    int create_mode = preserve_mode ? (int)((target_stat.st_mode & 0666) | S_IWUSR) : 0666;
#else
    int create_mode = 0;
#endif
    int fd = s_open_tmp_file(tmpl, create_mode);
    if (fd < 0) {
        int err = errno;
        free(tmpl);
        switch (err) {
        case ENOSPC:
#if defined(__GNUC__) && !defined(__MINGW32__)
            case EDQUOT:
#endif
            BLOSC_TRACE_ERROR("No space left to create temporary file");
            return BLOSC2_ERROR_FILE_WRITE;
        case ENAMETOOLONG:
            BLOSC_TRACE_ERROR("Path too long to create temporary file");
            return BLOSC2_ERROR_INVALID_PARAM;
        default:
            BLOSC_TRACE_ERROR("Could not create temporary file: %s", strerror(err));
            return BLOSC2_ERROR_FILE_OPEN;
        }
    }

#ifndef _WIN32
    if (preserve_mode) {
        /* Keep the temporary writable until publication; fs_atomic_file_rename
           restores the target's exact permission bits before replacing it. */
        (void)fchmod(fd, target_mode | S_IWUSR);
    }
#endif

#if !(defined(HAVE_MKOSTEMP) && defined(O_CLOEXEC))
    if (s_set_cloexec(fd) == -1) {
        int err = errno;
        CLOSE(fd);
        blosc2_remove_urlpath(tmpl);
        free(tmpl);
        BLOSC_TRACE_ERROR("Could not set FD_CLOEXEC: %s", strerror(err));
        return BLOSC2_ERROR_FILE_OPEN;
    }
#endif

    *tmp_path = tmpl;
    return fd;
}

int fs_sync_parent_dir(const char* path) {
    assert(path != NULL);
#ifdef _WIN32
    /* The CRT cannot open/fsync directories. Atomic publication uses the native
       rename implementation; there is no portable parent-directory sync here. */
    return BLOSC2_ERROR_SUCCESS;
#else
    char* buf = NULL;
    size_t buf_len = strlen(path) + 1;
    buf = malloc(buf_len);
    if (buf == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate memory buffer");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    memcpy(buf, path, buf_len);
    int dirfd = -1;
    char* dir_name = dirname(buf);

    dirfd = open(dir_name, O_RDONLY);
    if (dirfd < 0) {
        BLOSC_TRACE_ERROR("Could not open directory %s", dir_name);
        free(buf);
        return BLOSC2_ERROR_FILE_OPEN;
    }
    bool retry_fsync = true;
    int error_code = BLOSC2_ERROR_SUCCESS;
    while (retry_fsync) {
        retry_fsync = false;
        if (BLOSC_FSYNC(dirfd) < 0) {
            int err = errno;
            error_code = BLOSC2_ERROR_FILE_OPEN;
            switch (err) {
            case EINTR:
                BLOSC_TRACE_ERROR("A signal has interrupted the fsync operation, retrying at file %s ...", path);
                retry_fsync = true;
                break;
            case EIO:
                BLOSC_TRACE_ERROR("Error during synchronization of parent directory of %s", path);
                break;
            case ENOSPC:
                BLOSC_TRACE_ERROR("Disk space was exhausted while syncing %s", path);
                break;
            default:
                BLOSC_TRACE_ERROR("Could not sync file");
                break;
            }

        }
    }

    CLOSE(dirfd);
    free(buf);

    return error_code;
#endif
}

int fs_sync_file(const char* path) {
    assert(path != NULL);

#ifdef _WIN32
    int fd = _open(path, _O_RDWR | _O_BINARY);
#else
    int fd = open(path, O_RDWR);
#endif
    if (fd < 0) {
        BLOSC_TRACE_ERROR("Could not reopen %s", path);
        return BLOSC2_ERROR_FILE_OPEN;
    }

    bool retry_fsync = true;
    int error_code = BLOSC2_ERROR_SUCCESS;
    while (retry_fsync) {
        retry_fsync = false;
        if (BLOSC_FSYNC(fd) < 0) {
            int err = errno;
            switch (err) {
            case EINTR:
                BLOSC_TRACE_ERROR("A signal has interrupted the fsync operation, retrying at file %s ...", path);
                retry_fsync = true;
                break;
            case EIO:
                BLOSC_TRACE_ERROR("Error during synchronization in file %s", path);
                error_code = BLOSC2_ERROR_FILE_WRITE;
                break;
            case ENOSPC:
                BLOSC_TRACE_ERROR("Disk space was exhausted while syncing %s", path);
                error_code = BLOSC2_ERROR_FILE_WRITE;
                break;
            default:
                error_code = BLOSC2_ERROR_FILE_WRITE;
                break;
            }
        }
    }

    if (CLOSE(fd) < 0) {
        error_code = BLOSC2_ERROR_FILE_WRITE;
    }
    return error_code;
}

int fs_atomic_schunk_write(const char* path, blosc2_schunk* schunk) {
    assert(path != NULL && schunk != NULL);

    char* tmp_file_path = NULL;
    int error_code = BLOSC2_ERROR_SUCCESS;
    bool tmp_exists = true;

    int fd = fs_create_tmp_file(path, &tmp_file_path);
    if (fd < 0) {
        BLOSC_TRACE_ERROR("Could not create temporal file at %s", path);
        error_code = fd;
        goto cleanup;
    }

    if (CLOSE(fd) < 0) {
        BLOSC_TRACE_ERROR("Could not close temporary file %s: %s", tmp_file_path, strerror(errno));
        fd = -1;
        error_code = BLOSC2_ERROR_FILE_WRITE;
        goto cleanup;
    }
    fd = -1;
    // blosc2_schunk_to_file() only overwrites the target when the schunk is a
    // contiguous in-memory one; for any other schunk it creates a fresh frame and
    // refuses to write over an existing file, so drop the placeholder we just made.
    if (!(schunk->storage->contiguous && schunk->storage->urlpath == NULL)) {
        error_code = blosc2_remove_urlpath(tmp_file_path); // Let blosc2_schunk_to_file create it
        if (error_code < 0) {
            BLOSC_TRACE_ERROR("Could not remove %s", tmp_file_path);
            free(tmp_file_path);
            return BLOSC2_ERROR_FILE_REMOVE;
        }
    }

    if (blosc2_schunk_to_file(schunk, tmp_file_path) < 0) {
        BLOSC_TRACE_ERROR("Could not write schunk to temporal file at %s", tmp_file_path);
        error_code = BLOSC2_ERROR_FILE_WRITE;
        goto cleanup;
    }

    // Reopen file
#ifdef _WIN32
    fd = _open(tmp_file_path, _O_RDWR | _O_BINARY);
#else
    fd = open(tmp_file_path, O_RDWR);
#endif
    if (fd < 0) {
        BLOSC_TRACE_ERROR("Could not reopen %s: %s", tmp_file_path, strerror(errno));
        error_code = BLOSC2_ERROR_FILE_OPEN;
        goto cleanup;
    }

    bool retry_fsync = true;
    while (retry_fsync) {
        retry_fsync = false;
        if (BLOSC_FSYNC(fd) < 0) {
            int err = errno;
            switch (err) {
            case EINTR:
                BLOSC_TRACE_ERROR("A signal has interrupted the fsync operation, retrying at file %s ...", tmp_file_path);
                retry_fsync = true;
                break;
            case EIO:
                BLOSC_TRACE_ERROR("Error during synchronization in file %s", tmp_file_path);
                error_code = BLOSC2_ERROR_FILE_WRITE;
                goto cleanup;
            case ENOSPC:
                BLOSC_TRACE_ERROR("Disk space was exhausted while syncing %s", tmp_file_path);
                error_code = BLOSC2_ERROR_FILE_WRITE;
                goto cleanup;
            default:
                BLOSC_TRACE_ERROR("Could not sync temporary file %s: %s", tmp_file_path, strerror(err));
                error_code = BLOSC2_ERROR_FILE_WRITE;
                goto cleanup;
            }
        }
    }

    if (CLOSE(fd) < 0) {
        BLOSC_TRACE_ERROR("Could not close synchronized temporary file %s: %s", tmp_file_path, strerror(errno));
        fd = -1;
        error_code = BLOSC2_ERROR_FILE_WRITE;
        goto cleanup;
    }
    fd = -1;

    error_code = fs_atomic_file_rename(tmp_file_path, path);
    if (error_code < 0) {
        BLOSC_TRACE_ERROR("Could not atomically rename file");
        goto cleanup;
    }

    tmp_exists = false;
#ifndef _WIN32
    error_code = fs_sync_parent_dir(path);
#endif
cleanup:
    if (fd >= 0) CLOSE(fd);
    if (tmp_exists && tmp_file_path != NULL) blosc2_remove_urlpath(tmp_file_path);
    free((void*)tmp_file_path);
    return error_code;
}

int fs_atomic_file_rename(const char* from, const char* to) {
    assert(from != NULL);
    assert(to != NULL);

#ifndef _WIN32
    struct stat from_stat;
    struct stat to_stat;
    if (stat(from, &from_stat) == 0 && S_ISREG(from_stat.st_mode) &&
        stat(to, &to_stat) == 0 && S_ISREG(to_stat.st_mode)) {
        (void)chmod(from, to_stat.st_mode & 07777);
    }
#endif

#ifdef _WIN32
    if (!MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING)) {
        DWORD err = GetLastError();

        BLOSC_TRACE_ERROR(
            "Could not atomically replace %s with %s. Windows error: %lu",
            to, from, (unsigned long)err
        );

        return BLOSC2_ERROR_FILE_WRITE;
    }
#else
    if (rename(from, to) < 0) {
        BLOSC_TRACE_ERROR("Could not atomically replace %s with %s", from, to);
        return BLOSC2_ERROR_FILE_WRITE;
    }
#endif
    return BLOSC2_ERROR_SUCCESS;
}

int fs_remove_file(const char* path) {
    assert(path != NULL);
#ifdef _WIN32
    int rc = _unlink(path);
#else
    int rc = unlink(path);
#endif
    if (rc == 0 || errno == ENOENT) return BLOSC2_ERROR_SUCCESS;
    BLOSC_TRACE_ERROR("Could not remove file '%s'", path);
    return BLOSC2_ERROR_FILE_REMOVE;
}

int fs_file_exists(const char* path) {
    struct stat st;
    if (stat(path, &st) == 0) {
        return BLOSC2_ERROR_SUCCESS;
    }
    int err = errno;
    switch (err) {
    case ENOENT:
    case ENOTDIR:
        return BLOSC2_ERROR_NOT_FOUND;
    default:
        BLOSC_TRACE_ERROR("Something went wrong in fs_file_exists");
        return BLOSC2_ERROR_FAILURE;
    }
}

int fs_realpath(const char* path, char** out_path) {
    assert(path != NULL && out_path != NULL);
    *out_path = NULL;
#if defined(_WIN32)
    DWORD size = GetFullPathNameA(path, 0, NULL, NULL);
    if (size == 0) {
        BLOSC_TRACE_ERROR("Could not get full path name size");
        return BLOSC2_ERROR_FAILURE;
    }

    char* real = malloc(size);
    if (real == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate path buffer");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    DWORD a = GetFullPathNameA(path, size, real, NULL);
    if (a == 0 || a >= size) {
        BLOSC_TRACE_ERROR("Could not get full path name");
        free(real);
        return BLOSC2_ERROR_FAILURE;
    }

    *out_path = real;
    return BLOSC2_ERROR_SUCCESS;
#else
    char* real = realpath((const char*)path, NULL);
    if (real == NULL) {
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    *out_path = real;
    return BLOSC2_ERROR_SUCCESS;
#endif
}
