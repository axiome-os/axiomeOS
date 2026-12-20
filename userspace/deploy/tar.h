/* tar.h - minimal tar reader/writer for .aximage archives. */
#ifndef TAR_H
#define TAR_H

#include <stddef.h>
#include <stdint.h>

typedef struct tar_entry {
    char *name;          /* archive member path (no trailing slash) */
    uint8_t *data;      /* file content (NULL for directories) */
    size_t size;
    int is_dir;
} tar_entry_t;

typedef struct {
    tar_entry_t *entries;
    int n;
} tar_t;

/* Read a tar archive. Returns 0 on success, -1 on failure.
 * On success *out is set to a malloc'd tar_t. */
int tar_read(const char *path, tar_t **out);

/* Release a tar. */
void tar_free(tar_t *t);

/* Append a directory entry. Returns 0 on success. */
int tar_add_dir(tar_t *t, const char *name);

/* Append a file entry. Returns 0 on success. */
int tar_add_file(tar_t *t, const char *name, const uint8_t *data, size_t size);

/* Write entries to path as a tar archive. Returns 0 on success. */
int tar_write(const char *path, const tar_t *t);

#endif
