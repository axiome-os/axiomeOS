#ifndef USERSPACE_LIBTOML_H
#define USERSPACE_LIBTOML_H

#include <stddef.h>

/* Minimal TOML subset parser, enough for axiomeOS Info.toml app bundles.
 *
 * Supported syntax:
 *   [table]                              table header
 *   key = "value"                        string
 *   key = 42                             integer
 *   key = ["a", "b"]                     array of strings
 *   # comment                            full-line comment
 *   (blank lines ignored)
 *
 * Escaped sequences in strings: \n \t \r \" \\.  All other chars literal.
 */

#define TOML_MAX_TABLE   64
#define TOML_MAX_KEY     64
#define TOML_MAX_VALUE  256
#define TOML_MAX_ENTRIES 128
#define TOML_MAX_ARRAY    32

typedef enum {
    TOML_STRING  = 0,
    TOML_INTEGER = 1,
    TOML_ARRAY   = 2
} toml_type_t;

typedef struct {
    char  table[TOML_MAX_TABLE];
    char  key[TOML_MAX_KEY];
    int   type;            /* TOML_STRING / TOML_INTEGER / TOML_ARRAY */
    char  str[TOML_MAX_VALUE]; /* string value, or NUL-separated array items */
    long long integer;     /* integer value */
    int   array_count;     /* number of items for TOML_ARRAY */
} toml_entry_t;

/* Parse a TOML file into `entries`.  Returns entry count, or negative on error. */
int toml_parse_file(const char *path, toml_entry_t *entries, int max_entries);

/* Return the string value for [table].key, or NULL if not found / not a string. */
const char *toml_get_string(const toml_entry_t *entries, int count,
                            const char *table, const char *key);

/* Fill `out` with pointers (into `entries`) for [table].key string array.
   Returns number of items copied (capped at max_out). */
int toml_get_string_array(const toml_entry_t *entries, int count,
                          const char *table, const char *key,
                          char **out, int max_out);

#endif /* USERSPACE_LIBTOML_H */
