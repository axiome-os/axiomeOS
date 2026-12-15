#include "fnmatch.h"

/* Glob-style matching with backtracking for '*'. Supports *, ?, [set]
   (ranges, [!...]/[^...] negation, ']' literal first), and backslash
   escaping unless FNM_NOESCAPE. FNM_PATHNAME makes '*'/'?' refuse '/'. */

static int class_match(const char **pp, unsigned char c, int flags)
{
    const char *p = *pp;   /* points just past '[' */
    int negate = 0;
    if (*p == '!' || *p == '^')
    {
        negate = 1;
        p++;
    }
    int matched = 0;
    int first = 1;
    while (*p && (*p != ']' || first))
    {
        unsigned char lo = (unsigned char)*p;
        if (!(flags & FNM_NOESCAPE) && lo == '\\' && p[1])
        {
            p++;
            lo = (unsigned char)*p;
        }
        if (p[1] == '-' && p[2] && p[2] != ']')
        {
            unsigned char hi = (unsigned char)p[2];
            if (!(flags & FNM_NOESCAPE) && hi == '\\' && p[3])
            {
                hi = (unsigned char)p[3];
                if (c >= lo && c <= hi)
                    matched = 1;
                p += 4;
            }
            else
            {
                if (c >= lo && c <= hi)
                    matched = 1;
                p += 3;
            }
        }
        else
        {
            if (c == lo)
                matched = 1;
            p++;
        }
        first = 0;
    }
    if (*p == ']')
        p++;
    *pp = p;
    return negate ? !matched : matched;
}

int fnmatch(const char *pattern, const char *string, int flags)
{
    const unsigned char *p = (const unsigned char *)pattern;
    const unsigned char *s = (const unsigned char *)string;
    const unsigned char *star_p = 0;
    const unsigned char *star_s = 0;

    while (*s)
    {
        if (*p == '*')
        {
            /* collapse consecutive stars */
            while (*p == '*')
                p++;
            if (*p == 0)
            {
                /* trailing stars match the rest, honouring PATHNAME */
                if (!(flags & FNM_PATHNAME))
                    return 0;
                /* pathname: only match if remainder has no '/' */
                for (const unsigned char *q = s; *q; q++)
                    if (*q == '/')
                        goto star_backtrack;
                return 0;
            }
            star_p = p;
            star_s = s;
        }
        else if (*p == '?')
        {
            if ((flags & FNM_PATHNAME) && *s == '/')
                goto star_backtrack;
            p++;
            s++;
            continue;
        }
        else if (*p == '[')
        {
            const char *pp = (const char *)p + 1;
            if ((flags & FNM_PATHNAME) && *s == '/')
                goto star_backtrack;
            if (!class_match(&pp, *s, flags))
                goto star_backtrack;
            p = (const unsigned char *)pp;
            s++;
            continue;
        }
        else
        {
            unsigned char pc = *p;
            if (!(flags & FNM_NOESCAPE) && pc == '\\' && p[1])
            {
                p++;
                pc = *p;
            }
            if (pc == *s)
            {
                p++;
                s++;
                continue;
            }
        }
star_backtrack:
        if (star_p)
        {
            /* let the last '*' consume one more character */
            if ((flags & FNM_PATHNAME) && *star_s == '/')
                return FNM_NOMATCH;
            star_s++;
            s = star_s;
            p = star_p;
            continue;
        }
        return FNM_NOMATCH;
    }
    while (*p == '*')
        p++;
    return *p == 0 ? 0 : FNM_NOMATCH;
}
