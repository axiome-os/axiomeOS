/* libtoml.c — minimal TOML subset parser for axiomeOS Info.toml files.
 *
 * Reads a whole file into an 8 KB buffer and parses:
 *   [table] headers, key = "string", key = 42, key = ["a", "b"],
 *   full-line # comments, blank lines, escaped strings (\n \t \r \" \\).
 */

#include "libtoml.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"

static int toml_is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static char *toml_skip_spaces(char *p)
{
    while (*p && toml_is_space(*p))
        p++;
    return p;
}

/* Trim trailing spaces in place; returns the trimmed start pointer. */
static char *toml_trim(char *s)
{
    char *p = toml_skip_spaces(s);
    size_t len = strlen(p);
    while (len > 0 && toml_is_space(p[len - 1]))
        p[--len] = 0;
    if (p != s)
        memmove(s, p, len + 1);
    return s;
}

/* Unescape a TOML/JSON string (without surrounding quotes) into out.
   Returns out. */
static char *toml_unescape(const char *in, char *out, size_t outsz)
{
    size_t n = 0;
    while (*in && n + 1 < outsz)
    {
        if (*in == '\\' && in[1])
        {
            in++;
            switch (*in)
            {
            case 'n': out[n++] = '\n'; break;
            case 't': out[n++] = '\t'; break;
            case 'r': out[n++] = '\r'; break;
            case '"': out[n++] = '"'; break;
            case '\\': out[n++] = '\\'; break;
            default:  out[n++] = *in; break;
            }
            in++;
        }
        else
        {
            out[n++] = *in++;
        }
    }
    out[n] = 0;
    return out;
}

int toml_parse_file(const char *path, toml_entry_t *entries, int max_entries)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;

    static char buf[8192];
    long n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = 0;

    int count = 0;
    char cur_table[TOML_MAX_TABLE] = "";

    char *line = buf;
    while (*line && count < max_entries)
    {
        char *eol = strchr(line, '\n');
        if (eol)
            *eol = 0;
        char *next = eol ? eol + 1 : line + strlen(line);

        char *p = toml_trim(line);
        if (*p == 0 || *p == '#')
        {
            line = next;
            continue;
        }

        /* Table header: [name] */
        if (*p == '[')
        {
            char *end = strchr(p + 1, ']');
            if (end)
            {
                size_t len = (size_t)(end - (p + 1));
                if (len >= sizeof(cur_table))
                    len = sizeof(cur_table) - 1;
                memcpy(cur_table, p + 1, len);
                cur_table[len] = 0;
                toml_trim(cur_table);
            }
            line = next;
            continue;
        }

        /* key = value */
        char *eq = strchr(p, '=');
        if (!eq)
        {
            line = next;
            continue;
        }
        *eq = 0;
        char *key = p;
        char *val = eq + 1;
        toml_trim(key);
        toml_trim(val);

        toml_entry_t *e = &entries[count++];
        strncpy(e->table, cur_table, sizeof(e->table) - 1);
        e->table[sizeof(e->table) - 1] = 0;
        strncpy(e->key, key, sizeof(e->key) - 1);
        e->key[sizeof(e->key) - 1] = 0;
        e->array_count = 0;

        size_t vlen = strlen(val);

        if (vlen >= 2 && val[0] == '"' && val[vlen - 1] == '"')
        {
            e->type = TOML_STRING;
            char inner[TOML_MAX_VALUE];
            size_t ilen = vlen - 2;
            if (ilen >= sizeof(inner))
                ilen = sizeof(inner) - 1;
            memcpy(inner, val + 1, ilen);
            inner[ilen] = 0;
            toml_unescape(inner, e->str, sizeof(e->str));
        }
        else if (vlen >= 2 && val[0] == '[' && val[vlen - 1] == ']')
        {
            e->type = TOML_ARRAY;
            /* inner content between [ and ] */
            char inner[TOML_MAX_VALUE];
            size_t ilen = vlen - 2;
            if (ilen >= sizeof(inner))
                ilen = sizeof(inner) - 1;
            memcpy(inner, val + 1, ilen);
            inner[ilen] = 0;

            char *ip = inner;
            char *dst = e->str;
            size_t dst_rem = sizeof(e->str);

            while (*ip && e->array_count < TOML_MAX_ARRAY && dst_rem > 1)
            {
                ip = toml_skip_spaces(ip);
                if (*ip == 0 || *ip == ']')
                    break;

                char *comma = strchr(ip, ',');
                size_t itemlen;
                if (comma)
                    itemlen = (size_t)(comma - ip);
                else
                    itemlen = strlen(ip);

                /* trim trailing spaces of item */
                while (itemlen > 0 && toml_is_space(ip[itemlen - 1]))
                    itemlen--;

                char item[TOML_MAX_VALUE];
                if (itemlen >= sizeof(item))
                    itemlen = sizeof(item) - 1;
                memcpy(item, ip, itemlen);
                item[itemlen] = 0;

                /* strip surrounding quotes */
                if (itemlen >= 2 && item[0] == '"' && item[itemlen - 1] == '"')
                {
                    memmove(item, item + 1, itemlen - 2);
                    item[itemlen - 2] = 0;
                    itemlen -= 2;
                }

                size_t copylen = itemlen;
                if (copylen >= dst_rem - 1)
                    copylen = dst_rem - 2;
                memcpy(dst, item, copylen);
                dst[copylen] = 0;
                dst += copylen + 1;
                dst_rem -= copylen + 1;
                e->array_count++;

                if (comma)
                    ip = comma + 1;
                else
                    break;
            }
            e->str[sizeof(e->str) - 1] = 0;
        }
        else
        {
            e->type = TOML_INTEGER;
            e->integer = strtoll(val, 0, 10);
            e->str[0] = 0;
        }

        line = next;
    }

    return count;
}

const char *toml_get_string(const toml_entry_t *entries, int count,
                            const char *table, const char *key)
{
    for (int i = 0; i < count; i++)
    {
        if (entries[i].type == TOML_STRING &&
            strcmp(entries[i].table, table) == 0 &&
            strcmp(entries[i].key, key) == 0)
            return entries[i].str;
    }
    return 0;
}

int toml_get_string_array(const toml_entry_t *entries, int count,
                          const char *table, const char *key,
                          char **out, int max_out)
{
    int n = 0;
    for (int i = 0; i < count && n < max_out; i++)
    {
        if (entries[i].type == TOML_ARRAY &&
            strcmp(entries[i].table, table) == 0 &&
            strcmp(entries[i].key, key) == 0)
        {
            char *p = (char *)entries[i].str;
            for (int j = 0; j < entries[i].array_count && n < max_out; j++)
            {
                out[n++] = p;
                p += strlen(p) + 1;
            }
        }
    }
    return n;
}
