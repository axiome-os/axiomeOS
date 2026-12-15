#ifndef AXIOME_FNMATCH_H
#define AXIOME_FNMATCH_H

#define FNM_NOESCAPE 0x01
#define FNM_PATHNAME 0x02
#define FNM_PERIOD   0x04

/* Returns 0 when `string` matches `pattern`, FNM_NOMATCH (1) otherwise. */
#define FNM_NOMATCH 1
int fnmatch(const char *pattern, const char *string, int flags);

#endif
