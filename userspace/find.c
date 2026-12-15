#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "time.h"
#include "fnmatch.h"
#include "util.h"

/* find: subset implementation.
   Paths default to '.'; tests: -name/-iname PAT, -type C, -maxdepth N,
   -mindepth N, -empty, -size [-+]N[c], -perm [-/]MODE, -newer FILE,
   -mtime [-+]N (days, by mtime), -path PAT, -L (follow symlinks).
   Actions: -print (default), -print0, -delete, -exec CMD {} ; (spawnve).
   Unknown tests are errors (exit 1 with a message), like GNU find. */

static void usage(void)
{
    puts("Usage: find [PATH]... [EXPRESSION]");
    puts("Search for files in a directory hierarchy. Default path is '.'.");
    puts("");
    puts("Options (global): -maxdepth N, -mindepth N, -L (follow links)");
    puts("Tests: -name PATTERN, -iname PATTERN (case-insensitive),");
    puts("  -path PATTERN, -ipath PATTERN, -type C, -empty,");
    puts("  -size [-+]N[c], -perm [-]MODE, -newer FILE, -mtime [-+]N");
    puts("Actions: -print, -print0, -delete, -exec CMD {} ;");
    puts("      --help  display this help and exit");
}

static int g_follow;
static int g_maxdepth = -1;
static int g_mindepth = 0;
static int g_err;

static int str_case_eq_fn(const char *pat, const char *str)
{
    /* fnmatch with case folding both sides */
    char pbuf[256], sbuf[256];
    size_t i = 0;
    while (pat[i] && i < sizeof(pbuf) - 1)
    {
        char c = pat[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        pbuf[i] = c;
        i++;
    }
    pbuf[i] = 0;
    i = 0;
    while (str[i] && i < sizeof(sbuf) - 1)
    {
        char c = str[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        sbuf[i] = c;
        i++;
    }
    sbuf[i] = 0;
    return fnmatch(pbuf, sbuf, 0) == 0;
}

static const char *base_name(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/')
            b = p + 1;
    return b;
}

struct find_ctx {
    char **args;
    int nargs;
    int pos;
};

static int g_test_error;

static void find_error(const char *msg, const char *arg)
{
    fprintf(stderr, "find: %s", msg);
    if (arg)
        fprintf(stderr, " '%s'", arg);
    fputc('\n', stderr);
    g_err = 1;
    g_test_error = 1;
}

static int exec_action(char **cmd, int ncmd, const char *path)
{
    /* Substitute {} in every argument; {} as an argument by itself also
       gets the path appended semantics handled by plain substitution. */
    char *argv[32];
    static char subst[32][512];
    int na = 0;
    for (int i = 0; i < ncmd && na < 31; i++)
    {
        const char *src = cmd[i];
        char *dst = subst[na];
        size_t o = 0;
        int did = 0;
        for (size_t k = 0; src[k]; k++)
        {
            if (src[k] == '{' && src[k + 1] == '}')
            {
                const char *s = path;
                while (*s && o < 510) dst[o++] = *s++;
                k++;
                did = 1;
            }
            else if (o < 510)
                dst[o++] = src[k];
        }
        dst[o] = 0;
        (void)did;
        argv[na++] = dst;
    }
    argv[na] = 0;
    if (na == 0)
        return 0;
    long pid = sys_spawnve(argv[0], argv, environ);
    if (pid < 0)
    {
        fprintf(stderr, "find: '%s': %s\n", argv[0], ax_strerror(errno));
        g_err = 1;
        return 1;
    }
    int st = 0;
    sys_waitpid((int)pid, &st);
    return st == 0 ? 0 : 1;
}

static int eval_expr(struct find_ctx *ctx, const char *path, const struct stat *st, int depth);

static int eval_atom(struct find_ctx *ctx, const char *path, const struct stat *st, int depth)
{
    if (ctx->pos >= ctx->nargs)
    {
        /* no more tests: default -print handled by caller */
        return 1;
    }
    const char *tok = ctx->args[ctx->pos];
    if (strcmp(tok, "-name") == 0 || strcmp(tok, "-iname") == 0 ||
        strcmp(tok, "-path") == 0 || strcmp(tok, "-ipath") == 0 ||
        strcmp(tok, "-type") == 0 || strcmp(tok, "-size") == 0 ||
        strcmp(tok, "-perm") == 0 || strcmp(tok, "-newer") == 0 ||
        strcmp(tok, "-mtime") == 0)
    {
        if (ctx->pos + 1 >= ctx->nargs)
        {
            find_error("missing argument to", tok);
            return 0;
        }
        const char *arg = ctx->args[ctx->pos + 1];
        ctx->pos += 2;
        if (strcmp(tok, "-name") == 0)
            return fnmatch(arg, base_name(path), 0) == 0;
        if (strcmp(tok, "-iname") == 0)
            return str_case_eq_fn(arg, base_name(path));
        if (strcmp(tok, "-path") == 0)
            return fnmatch(arg, path, 0) == 0;
        if (strcmp(tok, "-ipath") == 0)
            return str_case_eq_fn(arg, path);
        if (strcmp(tok, "-type") == 0)
        {
            if (arg[0] == 'f') return S_ISREG(st->st_mode);
            if (arg[0] == 'd') return S_ISDIR(st->st_mode);
            if (arg[0] == 'l') return S_ISLNK(st->st_mode);
            if (arg[0] == 'p') return S_ISFIFO(st->st_mode);
            find_error("unknown argument to -type:", arg);
            return 0;
        }
        if (strcmp(tok, "-size") == 0)
        {
            int cmp = 0;
            const char *num = arg;
            if (*num == '+') { cmp = 1; num++; }
            else if (*num == '-') { cmp = -1; num++; }
            char *end = 0;
            long long n = strtoll(num, &end, 10);
            int unit = 512;
            if (*end == 'c') { unit = 1; end++; }
            if (*end != 0)
            {
                find_error("invalid size:", arg);
                return 0;
            }
            long long sz = (long long)st->st_size;
            long long units = (sz + unit - 1) / unit;
            if (cmp > 0) return units > n;
            if (cmp < 0) return units < n;
            return units == n;
        }
        if (strcmp(tok, "-perm") == 0)
        {
            int mode = 0;
            int all = 0, any = 0;
            const char *num = arg;
            if (*num == '-') { all = 1; num++; }
            else if (*num == '/') { any = 1; num++; }
            char *end = 0;
            mode = (int)strtol(num, &end, 8);
            if (end == num || *end != 0)
            {
                find_error("invalid mode:", arg);
                return 0;
            }
            int have = st->st_mode & 07777;
            if (all) return (have & mode) == mode;
            if (any) return (have & mode) != 0;
            return have == mode;
        }
        if (strcmp(tok, "-mtime") == 0)
        {
            int cmp = 0;
            const char *num = arg;
            if (*num == '+') { cmp = 1; num++; }
            else if (*num == '-') { cmp = -1; num++; }
            char *end = 0;
            long long n = strtoll(num, &end, 10);
            if (end == num || *end != 0)
            {
                find_error("invalid days:", arg);
                return 0;
            }
            long long now = (long long)time(0);
            long long age_days = (now - (long long)st->st_mtime) / 86400;
            if (cmp > 0) return age_days > n;
            if (cmp < 0) return age_days < n;
            return age_days == n;
        }
        /* -newer */
        struct stat ref;
        if (stat(arg, &ref) < 0)
        {
            find_error("cannot stat", arg);
            return 0;
        }
        return st->st_mtime > ref.st_mtime;
    }
    if (strcmp(tok, "-empty") == 0)
    {
        ctx->pos++;
        if (S_ISREG(st->st_mode))
            return st->st_size == 0;
        if (S_ISDIR(st->st_mode))
        {
            struct vfs_dirent ents[4];
            int n = readdir(path, ents, 4);
            if (n < 0)
                return 0;
            for (int i = 0; i < n; i++)
                if (strcmp(ents[i].name, ".") != 0 && strcmp(ents[i].name, "..") != 0)
                    return 0;
            return 1;
        }
        return 0;
    }
    if (strcmp(tok, "-print") == 0)
    {
        ctx->pos++;
        printf("%s\n", path);
        return 1;
    }
    if (strcmp(tok, "-print0") == 0)
    {
        ctx->pos++;
        fwrite(path, 1, strlen(path), stdout);
        putchar(0);
        return 1;
    }
    if (strcmp(tok, "-delete") == 0)
    {
        ctx->pos++;
        if (strcmp(path, ".") == 0)
        {
            find_error("will not delete '.'", 0);
            return 0;
        }
        if (S_ISDIR(st->st_mode))
            return rmdir(path) == 0;
        return unlink(path) == 0;
    }
    if (strcmp(tok, "-exec") == 0)
    {
        ctx->pos++;
        char *cmd[32];
        int ncmd = 0;
        int found_semi = 0;
        while (ctx->pos < ctx->nargs)
        {
            const char *a = ctx->args[ctx->pos++];
            if (strcmp(a, ";") == 0)
            {
                found_semi = 1;
                break;
            }
            if (ncmd < 31)
                cmd[ncmd++] = (char *)a;
        }
        if (!found_semi)
        {
            find_error("missing argument to '-exec' (terminating ';' not found)", 0);
            return 0;
        }
        if (ncmd == 0)
        {
            find_error("missing argument to '-exec'", 0);
            return 0;
        }
        return exec_action(cmd, ncmd, path) == 0;
    }
    if (strcmp(tok, "-true") == 0)
    {
        ctx->pos++;
        return 1;
    }
    if (strcmp(tok, "-false") == 0)
    {
        ctx->pos++;
        return 0;
    }
    /* Unknown token at expression position: GNU find treats a bare word
       as an (invalid) path test; report and fail. Operators ( ) ! -o -a
       are handled by eval_expr. */
    find_error("unknown predicate", tok);
    ctx->pos++;
    return 0;
}

static int eval_expr(struct find_ctx *ctx, const char *path, const struct stat *st, int depth)
{
    (void)depth;
    if (ctx->pos >= ctx->nargs)
        return 1;
    if (strcmp(ctx->args[ctx->pos], "!") == 0)
    {
        ctx->pos++;
        return !eval_expr(ctx, path, st, depth);
    }
    if (strcmp(ctx->args[ctx->pos], "(") == 0)
    {
        ctx->pos++;
        int r = eval_expr(ctx, path, st, depth);
        if (ctx->pos < ctx->nargs && strcmp(ctx->args[ctx->pos], ")") == 0)
            ctx->pos++;
        else
            find_error("missing closing parenthesis", 0);
        return r;
    }
    int r = eval_atom(ctx, path, st, depth);
    /* implicit AND of following atoms until -o or ) */
    while (ctx->pos < ctx->nargs)
    {
        const char *t = ctx->args[ctx->pos];
        if (strcmp(t, "-o") == 0 || strcmp(t, ")") == 0)
            break;
        if (strcmp(t, "-a") == 0)
            ctx->pos++;
        int r2 = eval_expr(ctx, path, st, depth);
        r = r && r2;
        break;   /* eval_expr consumed one chain element; loop via caller */
    }
    if (ctx->pos < ctx->nargs && strcmp(ctx->args[ctx->pos], "-o") == 0)
    {
        ctx->pos++;
        int r2 = eval_expr(ctx, path, st, depth);
        return r || r2;
    }
    return r;
}

static int has_action(struct find_ctx *ctx)
{
    for (int i = 0; i < ctx->nargs; i++)
    {
        const char *t = ctx->args[i];
        if (strcmp(t, "-print") == 0 || strcmp(t, "-print0") == 0 ||
            strcmp(t, "-delete") == 0 || strcmp(t, "-exec") == 0)
            return 1;
    }
    return 0;
}

static void walk(const char *path, int depth, struct find_ctx *ctx, int default_print)
{
    struct stat st;
    int r = g_follow ? stat(path, &st) : lstat(path, &st);
    if (r < 0)
    {
        fprintf(stderr, "find: '%s': %s\n", path, ax_strerror(errno));
        g_err = 1;
        return;
    }
    int include = depth >= g_mindepth;
    int matched = 1;
    if (ctx->nargs > 0)
    {
        struct find_ctx sub = *ctx;
        sub.pos = 0;
        matched = eval_expr(&sub, path, &st, depth);
        if (sub.pos < sub.nargs && !g_test_error)
        {
            /* leftover tokens */
            find_error("unknown predicate", sub.args[sub.pos]);
            matched = 0;
        }
    }
    else if (default_print && include)
    {
        printf("%s\n", path);
    }
    if (ctx->nargs > 0 && default_print && matched && include)
    {
        /* no explicit action anywhere: GNU defaults to -print */
        printf("%s\n", path);
    }
    if (S_ISDIR(st.st_mode))
    {
        if (g_maxdepth >= 0 && depth >= g_maxdepth)
            return;
        /* heap buffer: recursion below iterates its own listings */
        struct vfs_dirent *ents = (struct vfs_dirent *)malloc(sizeof(struct vfs_dirent) * 64);
        if (!ents)
        {
            fprintf(stderr, "find: cannot allocate directory buffer\n");
            g_err = 1;
            return;
        }
        int n = readdir(path, ents, 64);
        if (n < 0)
        {
            fprintf(stderr, "find: '%s': %s\n", path, ax_strerror(errno));
            g_err = 1;
            free(ents);
            return;
        }
        for (int i = 0; i < n; i++)
        {
            const char *nm = ents[i].name;
            if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0)
                continue;
            char child[512];
            size_t o = 0;
            const char *s = path;
            while (*s && o < sizeof(child) - 2)
                child[o++] = *s++;
            if (o == 0 || child[o - 1] != '/')
                child[o++] = '/';
            size_t k = 0;
            while (nm[k] && o < sizeof(child) - 1)
                child[o++] = nm[k++];
            child[o] = 0;
            walk(child, depth + 1, ctx, default_print);
        }
        free(ents);
    }
    (void)matched;
    (void)include;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--help") == 0)
    {
        usage();
        sys_exit(0);
    }
    /* Pull out global options wherever they appear before the first
       expression test/action... GNU allows -maxdepth only before tests;
       we accept -maxdepth/-mindepth/-L anywhere before evaluation by
       scanning argv and removing them. */
    char *clean[512];
    int nclean = 0;
    int end_opts = 0;
    for (int i = 1; i < argc && nclean < 510; i++)
    {
        const char *a = argv[i];
        if (!end_opts && strcmp(a, "--") == 0)
        {
            end_opts = 1;
            continue;
        }
        if (!end_opts && strcmp(a, "-L") == 0)
        {
            g_follow = 1;
            continue;
        }
        if (!end_opts && (strcmp(a, "-maxdepth") == 0 || strcmp(a, "-mindepth") == 0))
        {
            if (i + 1 >= argc)
            {
                fprintf(stderr, "find: missing argument to '%s'\n", a);
                sys_exit(1);
            }
            int is_max = (a[1] == 'm');
            int val = atoi(argv[++i]);
            if (is_max)
                g_maxdepth = val;
            else
                g_mindepth = val;
            continue;
        }
        clean[nclean++] = argv[i];
        end_opts = 1;   /* after the first path/expr word, keep everything verbatim except globals handled above */
        /* Globals may still appear later (GNU restricts -maxdepth to
           before tests); keep scanning for -maxdepth/-mindepth/-L only
           until the first test token. Simplify: stop treating tokens as
           globals once a token starting with '-' beyond those is seen
           after a path. We keep the simple rule: globals anywhere. */
        end_opts = 0;
    }

    /* Split leading paths from the expression: paths are argv words that
       do not start with '-'/'(' and come before the first test. */
    int first_path_end = 0;
    while (first_path_end < nclean)
    {
        const char *a = clean[first_path_end];
        if (a[0] == '-' || a[0] == '(' || strcmp(a, "!") == 0)
            break;
        first_path_end++;
    }
    if (first_path_end == nclean && nclean > 0)
    {
        /* every word was a path (e.g. find /tmp) — but a bare word could
           also be a typo'd test; GNU treats leading bare words as paths. */
    }
    const char *defpath = ".";
    int npaths = first_path_end > 0 ? first_path_end : 1;

    struct find_ctx ctx;
    ctx.args = clean + first_path_end;
    ctx.nargs = nclean - first_path_end;
    ctx.pos = 0;
    int default_print = !has_action(&ctx);
    /* Validate expression syntax once WITHOUT evaluating it (evaluating
       would execute -print/-exec actions). Mirrors eval_atom's grammar. */
    if (ctx.nargs > 0)
    {
        static const char *arg_tests[] = {
            "-name", "-iname", "-path", "-ipath", "-type", "-size",
            "-perm", "-newer", "-mtime", 0,
        };
        static const char *plain_tests[] = {
            "-print", "-print0", "-delete", "-empty", "-true", "-false",
            "(", ")", "!", "-a", "-o", 0,
        };
        for (int i = 0; i < ctx.nargs && !g_test_error; i++)
        {
            const char *t = ctx.args[i];
            int is_arg = 0, is_plain = 0;
            for (int k = 0; arg_tests[k]; k++)
                if (strcmp(t, arg_tests[k]) == 0) is_arg = 1;
            for (int k = 0; plain_tests[k]; k++)
                if (strcmp(t, plain_tests[k]) == 0) is_plain = 1;
            if (is_arg)
            {
                if (i + 1 >= ctx.nargs)
                    find_error("missing argument to", t);
                else
                    i++;   /* skip its argument */
                continue;
            }
            if (is_plain)
                continue;
            if (strcmp(t, "-exec") == 0)
            {
                int found = 0;
                i++;
                for (; i < ctx.nargs; i++)
                    if (strcmp(ctx.args[i], ";") == 0)
                    {
                        found = 1;
                        break;
                    }
                if (!found)
                    find_error("missing terminating ';' for -exec", 0);
                continue;
            }
            find_error("unknown predicate", t);
        }
        if (g_test_error)
            sys_exit(1);
    }

    for (int i = 0; i < npaths; i++)
    {
        const char *p = first_path_end > 0 ? clean[i] : defpath;
        walk(p, 0, &ctx, default_print);
    }
    sys_exit(g_err ? 1 : 0);
}
