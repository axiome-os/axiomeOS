/* json.h - minimal JSON reader/writer for the manifest.json documents.
 *
 * Supports the subset needed by .aximage manifests: objects, arrays,
 * strings, numbers and booleans.
 */
#ifndef JSON_H
#define JSON_H

#include <stddef.h>

typedef enum {
    JSON_NULL,
    JSON_BOOL,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT
} json_type_t;

typedef struct json_value {
    json_type_t type;
    int boolean;
    double number;
    char *string;             /* JSON_STRING */
    struct json_value **items;   /* JSON_ARRAY values / JSON_OBJECT values */
    char **keys;                /* JSON_OBJECT keys */
    int n;
} json_value_t;

typedef struct {
    const char *text;
    size_t pos;
    size_t len;
    int failed;
} json_parser_t;

/* Parse a JSON document. Returns 0 on success, -1 on failure. */
int json_parse(const char *text, json_value_t **out);

/* Free a parsed value tree. */
void json_free(json_value_t *v);

/* Serialize a value tree to a malloc'd string. */
char *json_serialize(const json_value_t *v);

#endif
