#include "getopt.h"
#include "stdio.h"
#include "string.h"

char *optarg = 0;
int optind = 1;
int opterr = 1;
int optopt = 0;

/* Parser state. The first getopt/getopt_long call of a parse permutes argv
   into [options..., operands...] (stable), recording where the operands
   start; subsequent calls walk the option region. Reset via optind = 0. */
static int s_inited = 0;
static int s_argc = 0;
static char *const *s_argv = 0;
static const char *s_optstring = 0;
static const struct option *s_longopts = 0;
static int s_idx = 1;          /* argv index currently being decoded */
static int s_pos = 0;          /* offset inside a short-option cluster */
static int s_first_operand = 0; /* argv index of first operand (argc if none) */
static int s_eff_argc = 0;      /* argc after "--" removal */
static int s_silent = 0;       /* leading ':' in optstring */

static const char *optfind_short(char c)
{
    if (!s_optstring)
        return 0;
    for (const char *p = s_optstring; *p; p++)
    {
        if (*p == ':' || *p == '+')
            continue;
        if (*p == c)
            return p;
    }
    return 0;
}

/* Does this argv element look like an option (short or long) given the
   active optstring/longopts? "-" alone and anything after "--" do not. */
static int looks_like_option(const char *a)
{
    if (!a || a[0] != '-' || a[1] == 0)
        return 0;
    if (a[1] == '-' && a[2] == 0)
        return 1;   /* the "--" terminator itself */
    if (!s_longopts && !s_optstring)
        return 0;
    return 1;
}

static void permute_argv(int argc, char **argv)
{
    /* Stable partition: options first, then operands, "--" dropped.
       Also records s_first_operand. Option arguments (separate argv
       elements) travel with their option. Insertion-style stable
       partition with O(n^2) moves (argv counts here are tiny). The
       vector itself is permuted (callers pass a writable argv array,
       as main() provides); the const is cast away locally. */
    /* argv is the caller's (writable) vector, cast at the call site. */
    int write_i = 1;
    int i = 1;
    int no_more_options = 0;
    while (i < argc)
    {
        char *a = argv[i];
        if (!no_more_options && a[0] == '-' && a[1] == '-' && a[2] == 0)
        {
            /* terminator: drop it (shift the tail left) and treat every
               remaining argument as an operand */
            for (int j = i; j < argc - 1; j++)
                argv[j] = argv[j + 1];
            argv[argc - 1] = 0;
            s_eff_argc = argc - 1;
            argc--;
            no_more_options = 1;
            continue;
        }
        if (no_more_options)
        {
            i++;
            continue;
        }
        if (looks_like_option(a))
        {
            /* move argv[i] to write_i, shifting the operand run right */
            char *opt = a;
            for (int j = i; j > write_i; j--)
                argv[j] = argv[j - 1];
            argv[write_i] = opt;
            write_i++;
            /* consume a separate option argument if this option needs one */
            int consumed_next = 0;
            if (a[1] == '-')
            {
                const char *eq = 0;
                for (const char *p = a + 2; *p; p++)
                    if (*p == '=') { eq = p; break; }
                if (!eq && s_longopts)
                {
                    size_t nl = 0;
                    while (a[2 + nl] && a[2 + nl] != '=') nl++;
                    /* exact match wins; otherwise a unique prefix match */
                    const struct option *match = 0;
                    int ambiguous = 0;
                    for (int k = 0; s_longopts[k].name; k++)
                    {
                        size_t ol = 0;
                        while (s_longopts[k].name[ol]) ol++;
                        if (ol == nl &&
                            strncmp(s_longopts[k].name, a + 2, nl) == 0)
                        {
                            match = &s_longopts[k];
                            ambiguous = 0;
                            break;
                        }
                        if (ol > nl &&
                            strncmp(s_longopts[k].name, a + 2, nl) == 0)
                        {
                            if (match && match->val != s_longopts[k].val)
                                ambiguous = 1;
                            match = &s_longopts[k];
                        }
                    }
                    if (match && !ambiguous &&
                        match->has_arg == required_argument)
                        consumed_next = 1;
                }
            }
            else
            {
                const char *spec = optfind_short(a[1]);
                /* last cluster char with ':' needs the next argv element
                   only when it is the sole char without attached text */
                if (spec && spec[1] == ':' && a[2] == 0)
                    consumed_next = 1;
                else if (spec && spec[1] == ':' && spec[2] == ':')
                    consumed_next = 0;
                /* clustered shorts: only the final char may take the
                   next element; detect by walking the cluster */
                if (a[2] != 0 && spec)
                {
                    const char *p = a + 1;
                    const char *sp = spec;
                    while (*p)
                    {
                        sp = optfind_short(*p);
                        if (!sp)
                            break;
                        if (sp[1] == ':')
                        {
                            consumed_next = (p[1] == 0);
                            break;
                        }
                        p++;
                    }
                }
            }
            i++;
            if (consumed_next && i < argc)
            {
                char *arg = argv[i];
                for (int j = i; j > write_i; j--)
                    argv[j] = argv[j - 1];
                argv[write_i] = arg;
                write_i++;
                i++;
            }
            continue;
        }
        i++;   /* operand: stays after the option region being built */
    }
    s_first_operand = write_i;
}

static void init_parse(int argc, char *const argv[], const char *optstring,
                       const struct option *longopts)
{
    s_argc = argc;
    s_eff_argc = argc;
    s_argv = argv;
    s_optstring = optstring;
    s_longopts = longopts;
    s_silent = (optstring && optstring[0] == ':');
    s_idx = 1;
    s_pos = 0;
    optarg = 0;
    optopt = 0;
    permute_argv(argc, (char **)argv);
    s_inited = 1;
}

static int parse_fail_missing(const char *arg, int is_long, int optchar)
{
    optopt = is_long ? 0 : optchar;
    if (opterr && !s_silent)
    {
        if (is_long)
            fprintf(stderr, "%s: option '%s' requires an argument\n",
                    s_argv[0], arg);
        else
            fprintf(stderr, "%s: option requires an argument -- '%c'\n",
                    s_argv[0], optchar);
    }
    return s_silent ? ':' : '?';
}

static int parse_fail_unknown(const char *arg, int is_long, int optchar)
{
    optopt = is_long ? 0 : optchar;
    if (opterr && !s_silent)
    {
        if (is_long)
            fprintf(stderr, "%s: unrecognized option '%s'\n", s_argv[0], arg);
        else
            fprintf(stderr, "%s: invalid option -- '%c'\n", s_argv[0], optchar);
    }
    return '?';
}

static int getopt_common(int argc, char *const argv[], const char *optstring,
                         const struct option *longopts, int *longindex,
                         int allow_long)
{
    if (optind == 0)
        s_inited = 0;
    if (!s_inited)
        init_parse(argc, argv, optstring, longopts);
    else
    {
        /* A new argv/optstring with the same optind==1 state (fresh main)
           re-inits when argc or the vector changed. */
        if (s_argv != argv || s_argc != argc)
            init_parse(argc, argv, optstring, longopts);
    }

    optarg = 0;
    if (s_pos == 0)
    {
        if (s_idx >= s_first_operand || s_idx >= s_eff_argc)
        {
            optind = s_first_operand;
            return -1;
        }
        optind = s_idx;
    }

    char *cur = argv[s_idx];
    if (!cur || cur[0] != '-' || cur[1] == 0)
    {
        /* Should not happen inside the option region; treat as operand. */
        optind = s_idx;
        return -1;
    }

    /* Long option */
    if (allow_long && cur[1] == '-')
    {
        const char *name = cur + 2;
        const char *eq = 0;
        size_t nl = 0;
        while (name[nl] && name[nl] != '=')
        {
            if (name[nl] == '=' && !eq) eq = name + nl;
            nl++;
        }
        if (!eq)
        {
            const char *e = name;
            while (*e && *e != '=') e++;
            if (*e == '=') eq = e;
        }
        size_t namelen = eq ? (size_t)(eq - name) : nl;
        const struct option *match = 0;
        int match_idx = -1;
        int ambiguous = 0;
        if (longopts)
        {
            for (int k = 0; longopts[k].name; k++)
            {
                size_t ol = 0;
                while (longopts[k].name[ol]) ol++;
                if (ol == namelen &&
                    strncmp(longopts[k].name, name, namelen) == 0)
                {
                    match = &longopts[k];
                    match_idx = k;
                    ambiguous = 0;
                    break;
                }
                if (ol > namelen &&
                    strncmp(longopts[k].name, name, namelen) == 0)
                {
                    if (match && match->val != longopts[k].val)
                        ambiguous = 1;
                    match = &longopts[k];
                    match_idx = k;
                }
            }
        }
        s_idx++;
        optind = s_idx;
        if (ambiguous)
        {
            if (opterr && !s_silent)
                fprintf(stderr, "%s: option '%s' is ambiguous\n",
                        argv[0], cur);
            optopt = 0;
            return '?';
        }
        if (!match)
            return parse_fail_unknown(cur, 1, 0);
        if (longindex)
            *longindex = match_idx;
        if (match->has_arg == required_argument)
        {
            if (eq)
            {
                optarg = (char *)eq + 1;
            }
            else if (s_idx < s_first_operand)
            {
                optarg = argv[s_idx++];
                optind = s_idx;
            }
            else
            {
                return parse_fail_missing(cur, 1, 0);
            }
        }
        else if (match->has_arg == optional_argument && eq)
        {
            optarg = (char *)eq + 1;
        }
        if (match->flag)
        {
            *match->flag = match->val;
            return 0;
        }
        return match->val;
    }

    /* Short cluster */
    if (s_pos == 0)
        s_pos = 1;
    char c = cur[s_pos];
    const char *spec = optfind_short(c);
    if (!spec)
    {
        s_pos++;
        if (cur[s_pos] == 0)
        {
            s_pos = 0;
            s_idx++;
        }
        optind = s_idx;
        return parse_fail_unknown(cur, 0, (unsigned char)c);
    }
    int needs_arg = (spec[1] == ':');
    int optional_arg = (spec[1] == ':' && spec[2] == ':');
    s_pos++;
    if (cur[s_pos] != 0)
    {
        /* rest of cluster is the argument (or continues the cluster) */
        if (needs_arg)
        {
            optarg = cur + s_pos;
            s_pos = 0;
            s_idx++;
            optind = s_idx;
            return (unsigned char)c;
        }
        optind = s_idx;
        return (unsigned char)c;
    }
    /* last char of the cluster */
    s_pos = 0;
    s_idx++;
    if (needs_arg && !optional_arg)
    {
        if (s_idx < s_first_operand)
        {
            optarg = argv[s_idx++];
            optind = s_idx;
            return (unsigned char)c;
        }
        optind = s_idx;
        return parse_fail_missing(cur, 0, (unsigned char)c);
    }
    optind = s_idx;
    return (unsigned char)c;
}

int getopt(int argc, char *const argv[], const char *optstring)
{
    return getopt_common(argc, argv, optstring, 0, 0, 0);
}

int getopt_long(int argc, char *const argv[], const char *optstring,
                const struct option *longopts, int *longindex)
{
    return getopt_common(argc, argv, optstring, longopts, longindex, 1);
}

void getopt_reset_for_test(void)
{
    s_inited = 0;
    optind = 1;
}
