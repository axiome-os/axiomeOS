/* json.c - minimal JSON reader/writer for the manifest.json documents. */
#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void jp_fail(json_parser_t *p)
{
    p->failed = 1;
}

static void jp_ws(json_parser_t *p)
{
    while (p->pos < p->len) {
        char c = p->text[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p->pos++;
        else break;
    }
}

static json_value_t *jp_new(json_type_t t)
{
    json_value_t *v = (json_value_t *)calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->type = t;
    return v;
}

static void jp_free_value(json_value_t *v)
{
    if (!v) return;
    if (v->type == JSON_STRING) free(v->string);
    if (v->items) {
        for (int i = 0; i < v->n; i++) jp_free_value(v->items[i]);
    }
    if (v->keys) {
        for (int i = 0; i < v->n; i++) free(v->keys[i]);
    }
    free(v->items);
    free(v->keys);
    free(v);
}

void json_free(json_value_t *v)
{
    jp_free_value(v);
}

static json_value_t *jp_parse_value(json_parser_t *p);

static char *jp_parse_string_raw(json_parser_t *p)
{
    if (p->pos >= p->len || p->text[p->pos] != '"') {
        jp_fail(p);
        return NULL;
    }
    p->pos++;
    size_t cap = 16, n = 0;
    char *out = (char *)malloc(cap);
    if (!out) { jp_fail(p); return NULL; }
    while (p->pos < p->len && p->text[p->pos] != '"') {
        char c = p->text[p->pos++];
        if (c == '\\') {
            if (p->pos >= p->len) { free(out); jp_fail(p); return NULL; }
            char e = p->text[p->pos++];
            switch (e) {
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            default: free(out); jp_fail(p); return NULL;
            }
        }
        if (n + 2 > cap) {
            cap *= 2;
            char *nout = (char *)realloc(out, cap);
            if (!nout) { free(out); jp_fail(p); return NULL; }
            out = nout;
        }
        out[n++] = c;
    }
    if (p->pos >= p->len) { free(out); jp_fail(p); return NULL; }
    p->pos++;
    out[n] = '\0';
    return out;
}

static json_value_t *jp_parse_string(json_parser_t *p)
{
    char *s = jp_parse_string_raw(p);
    if (!s) return NULL;
    json_value_t *v = jp_new(JSON_STRING);
    if (!v) { free(s); return NULL; }
    v->string = s;
    return v;
}

static json_value_t *jp_parse_number(json_parser_t *p)
{
    char buf[128];
    size_t n = 0;
    while (p->pos < p->len && (p->text[p->pos] == '-' ||
           p->text[p->pos] == '+' || p->text[p->pos] == '.' ||
           p->text[p->pos] == 'e' || p->text[p->pos] == 'E' ||
           (p->text[p->pos] >= '0' && p->text[p->pos] <= '9'))) {
        if (n < sizeof(buf) - 1) buf[n++] = p->text[p->pos];
        p->pos++;
    }
    buf[n] = '\0';
    json_value_t *v = jp_new(JSON_NUMBER);
    if (!v) return NULL;
    v->number = strtod(buf, NULL);
    return v;
}

static json_value_t *jp_parse_value(json_parser_t *p);

static json_value_t *jp_parse_object(json_parser_t *p)
{
    p->pos++;
    json_value_t *v = jp_new(JSON_OBJECT);
    if (!v) { jp_fail(p); return NULL; }
    jp_ws(p);
    if (p->pos < p->len && p->text[p->pos] == '}') { p->pos++; return v; }
    for (;;) {
        jp_ws(p);
        if (p->pos >= p->len || p->text[p->pos] != '"') {
            jp_free_value(v); jp_fail(p); return NULL;
        }
        char *key = jp_parse_string_raw(p);
        if (!key) { jp_free_value(v); return NULL; }
        jp_ws(p);
        if (p->pos >= p->len || p->text[p->pos] != ':') {
            free(key); jp_free_value(v); jp_fail(p); return NULL;
        }
        p->pos++;
        json_value_t *val = jp_parse_value(p);
        if (!val) { free(key); jp_free_value(v); return NULL; }
        char **nk = (char **)realloc(v->keys, (size_t)(v->n + 1) * sizeof(char *));
        json_value_t **nv = (json_value_t **)realloc(v->items,
            (size_t)(v->n + 1) * sizeof(json_value_t *));
        if (!nk || !nv) {
            free(nk ? nk : v->keys);
            free(nv ? nv : v->items);
            free(key); jp_free_value(val); jp_free_value(v);
            return NULL;
        }
        v->keys = nk;
        v->items = nv;
        v->keys[v->n] = key;
        v->items[v->n] = val;
        v->n++;
        jp_ws(p);
        if (p->pos < p->len && p->text[p->pos] == ',') { p->pos++; continue; }
        if (p->pos < p->len && p->text[p->pos] == '}') { p->pos++; return v; }
        jp_free_value(v); jp_fail(p); return NULL;
    }
}

static json_value_t *jp_parse_array(json_parser_t *p)
{
    p->pos++;
    json_value_t *v = jp_new(JSON_ARRAY);
    if (!v) { jp_fail(p); return NULL; }
    jp_ws(p);
    if (p->pos < p->len && p->text[p->pos] == ']') { p->pos++; return v; }
    for (;;) {
        json_value_t *val = jp_parse_value(p);
        if (!val) { jp_free_value(v); return NULL; }
        json_value_t **nv = (json_value_t **)realloc(v->items,
            (size_t)(v->n + 1) * sizeof(json_value_t *));
        if (!nv) { jp_free_value(val); jp_free_value(v); return NULL; }
        v->items = nv;
        v->items[v->n++] = val;
        jp_ws(p);
        if (p->pos < p->len && p->text[p->pos] == ',') { p->pos++; continue; }
        if (p->pos < p->len && p->text[p->pos] == ']') { p->pos++; return v; }
        jp_free_value(v); jp_fail(p); return NULL;
    }
}

static json_value_t *jp_parse_value(json_parser_t *p)
{
    jp_ws(p);
    if (p->pos >= p->len) { jp_fail(p); return NULL; }
    char c = p->text[p->pos];
    if (c == '"') return jp_parse_string(p);
    if (c == '{') return jp_parse_object(p);
    if (c == '[') return jp_parse_array(p);
    if (c == 'n') {
        if (strncmp(p->text + p->pos, "null", 4) == 0) {
            p->pos += 4;
            return jp_new(JSON_NULL);
        }
        jp_fail(p); return NULL;
    }
    if (c == 't') {
        if (strncmp(p->text + p->pos, "true", 4) == 0) {
            p->pos += 4;
            json_value_t *v = jp_new(JSON_BOOL);
            if (v) v->boolean = 1;
            return v;
        }
        jp_fail(p); return NULL;
    }
    if (c == 'f') {
        if (strncmp(p->text + p->pos, "false", 5) == 0) {
            p->pos += 5;
            json_value_t *v = jp_new(JSON_BOOL);
            if (v) v->boolean = 0;
            return v;
        }
        jp_fail(p); return NULL;
    }
    return jp_parse_number(p);
}

int json_parse(const char *text, json_value_t **out)
{
    json_parser_t p;
    p.text = text;
    p.pos = 0;
    p.len = strlen(text);
    p.failed = 0;
    json_value_t *v = jp_parse_value(&p);
    if (!v) return -1;
    jp_ws(&p);
    if (p.pos != p.len) { json_free(v); return -1; }
    *out = v;
    return 0;
}

/* ------------------------------------------------------------------ */
/* serializer                                                        */
/* ------------------------------------------------------------------ */

static char *jser_string(char *p, const char *s)
{
    *p++ = '"';
    for (; *s; s++) {
        switch (*s) {
        case '"': *p++ = '\\'; *p++ = '"'; break;
        case '\\': *p++ = '\\'; *p++ = '\\'; break;
        case '\n': *p++ = '\\'; *p++ = 'n'; break;
        default: *p++ = *s; break;
        }
    }
    *p++ = '"';
    *p++ = '\0';
    return p;
}

static char *jser_value(char *p, const json_value_t *v)
{
    switch (v->type) {
    case JSON_STRING: return jser_string(p, v->string);
    case JSON_NUMBER: {
        char buf[64];
        snprintf(buf, sizeof(buf), "%g", v->number);
        return jser_string(p, buf);
    }
    case JSON_BOOL: return jser_string(p, v->boolean ? "true" : "false");
    case JSON_NULL: return jser_string(p, "null");
    case JSON_ARRAY: {
        *p++ = '[';
        for (int i = 0; i < v->n; i++) {
            if (i) { *p++ = ','; *p++ = ' '; }
            p = jser_value(p, v->items[i]);
        }
        *p++ = ']';
        *p++ = '\0';
        return p;
    }
    case JSON_OBJECT: {
        *p++ = '{';
        for (int i = 0; i < v->n; i++) {
            if (i) { *p++ = ','; *p++ = ' '; }
            p = jser_string(p, v->keys[i]);
            *p++ = ':';
            *p++ = ' ';
            p = jser_value(p, v->items[i]);
        }
        *p++ = '}';
        *p++ = '\0';
        return p;
    }
    }
    return p;
}

char *json_serialize(const json_value_t *v)
{
    size_t cap = 1024;
    for (int i = 0; i < v->n; i++) cap += 128;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    char *p = buf;
    p = jser_value(p, v);
    return buf;
}
