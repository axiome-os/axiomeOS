#include "stdio.h"
#include "syscall.h"
#include "signal.h"
#include "string.h"
#include "stdlib.h"
#include "fnmatch.h"

#define MAX_ARGS 32
#define LINE_MAX 256
#define HIST_SIZE 32

/* Builtin echo, mirroring the standalone tool (echo [-neE] [arg...]). */
static void echo_emit_plain(const char *s)
{
    while (*s)
        putchar((unsigned char)*s++);
}

static int echo_emit_escaped(const char *s)
{
    while (*s)
    {
        unsigned char c = (unsigned char)*s++;
        if (c != '\\')
        {
            putchar(c);
            continue;
        }
        if (!*s)
        {
            putchar('\\');
            break;
        }
        unsigned char e = (unsigned char)*s++;
        switch (e)
        {
        case 'a': putchar('\a'); break;
        case 'b': putchar('\b'); break;
        case 'c': return 1;
        case 'e': putchar(27); break;
        case 'f': putchar('\f'); break;
        case 'n': putchar('\n'); break;
        case 'r': putchar('\r'); break;
        case 't': putchar('\t'); break;
        case 'v': putchar('\v'); break;
        case '\\': putchar('\\'); break;
        case '0': case '1': case '2': case '3':
        case '4': case '5': case '6': case '7':
        {
            unsigned int v = (unsigned int)(e - '0');
            int n = 1;
            while (n < 3 && *s >= '0' && *s <= '7')
            {
                v = v * 8 + (unsigned int)(*s - '0');
                s++;
                n++;
            }
            putchar(v & 0xff);
            break;
        }
        case 'x':
        {
            unsigned int v = 0;
            int n = 0;
            while (n < 2 && *s &&
                   ((*s >= '0' && *s <= '9') ||
                    (*s >= 'a' && *s <= 'f') ||
                    (*s >= 'A' && *s <= 'F')))
            {
                unsigned int d;
                if (*s >= '0' && *s <= '9') d = (unsigned int)(*s - '0');
                else if (*s >= 'a' && *s <= 'f') d = 10u + (unsigned int)(*s - 'a');
                else d = 10u + (unsigned int)(*s - 'A');
                v = v * 16 + d;
                s++;
                n++;
            }
            putchar(v & 0xff);
            break;
        }
        default:
            putchar('\\');
            putchar(e);
            break;
        }
    }
    return 0;
}

static void sh_echo(int argc, char **argv)
{
    int no_nl = 0;
    int interpret = 0;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != 0)
    {
        int only_opts = 1;
        for (const char *q = argv[i] + 1; *q; q++)
            if (*q != 'e' && *q != 'n' && *q != 'E')
            {
                only_opts = 0;
                break;
            }
        if (!only_opts)
            break;
        for (const char *q = argv[i] + 1; *q; q++)
        {
            if (*q == 'n') no_nl = 1;
            else if (*q == 'e') interpret = 1;
            else if (*q == 'E') interpret = 0;
        }
        i++;
    }
    int first = 1;
    int stop = 0;
    for (; i < argc; i++)
    {
        if (!first)
            putchar(' ');
        first = 0;
        if (interpret)
        {
            if (echo_emit_escaped(argv[i]))
            {
                stop = 1;
                break;
            }
        }
        else
        {
            echo_emit_plain(argv[i]);
        }
    }
    if (!no_nl && !stop)
        putchar('\n');
}

static char history[HIST_SIZE][LINE_MAX];
static int hist_count = 0;
static int hist_pos = 0;

/* Shell variables, set with `export NAME=value` and expanded as `$NAME`
   (issue #31: environment/variables in the shell). */
#define MAX_VARS 16
static char var_names[MAX_VARS][32];
static char var_vals[MAX_VARS][LINE_MAX];
static int var_count = 0;

/* Exit status of the last executed command ($?). */
static int g_last_status = 0;

static const char *var_lookup(const char *name)
{
    for (int i = 0; i < var_count; i++)
        if (strcmp(var_names[i], name) == 0)
            return var_vals[i];
    const char *e = getenv(name);
    return e ? e : "";
}

static void append_uint(char *dst, size_t cap, size_t *di, unsigned int v)
{
    char tmp[12];
    int n = 0;
    if (v == 0)
        tmp[n++] = '0';
    while (v)
    {
        tmp[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (n > 0 && *di + 1 < cap)
        dst[(*di)++] = tmp[--n];
}

/* Replace `$NAME` (names are [A-Za-z_][A-Za-z0-9_]*) with the variable value.
   This is a bounded, quote-agnostic pre-pass so it cannot overflow or corrupt
   the in-place tokenizer that follows. */
static void expand_vars(const char *src, char *dst, size_t cap)
{
    size_t di = 0;
    for (const char *p = src; *p && di + 1 < cap; )
    {
        if (*p == '$')
        {
            const char *q = p + 1;
            if (*q == '?')
            {
                append_uint(dst, cap, &di, (unsigned int)g_last_status);
                p = q + 1;
                continue;
            }
            if (*q == '$')
            {
                append_uint(dst, cap, &di, (unsigned int)sys_getpid());
                p = q + 1;
                continue;
            }
            int braced = (*q == '{');
            if (braced) q++;
            int nlen = 0;
            char nm[32];
            if (*q == '_' ||
                (*q >= 'a' && *q <= 'z') ||
                (*q >= 'A' && *q <= 'Z'))
            {
                nm[nlen++] = *q++;
                while (nlen < 31 &&
                       (*q == '_' ||
                        (*q >= 'a' && *q <= 'z') ||
                        (*q >= 'A' && *q <= 'Z') ||
                        (*q >= '0' && *q <= '9')))
                    nm[nlen++] = *q++;
                nm[nlen] = 0;
                const char *v = var_lookup(nm);
                while (*v && di + 1 < cap)
                    dst[di++] = *v++;
                if (braced && *q == '}')
                    q++;
                p = q;
                continue;
            }
            if (braced)
            {
                /* ${} or ${1...}: no positional params; expand to empty */
                while (*q && *q != '}')
                    q++;
                if (*q == '}')
                    q++;
                p = q;
                continue;
            }
        }
        dst[di++] = *p++;
    }
    dst[di] = 0;
}

static char line[LINE_MAX];
static int line_len = 0;

static void add_history(const char *cmd)
{
    if (cmd[0] == 0) return;
    if (hist_count > 0 && strcmp(history[hist_count - 1], cmd) == 0)
        return;
    if (hist_count < HIST_SIZE) {
        strcpy(history[hist_count], cmd);
        hist_count++;
    } else {
        for (int i = 0; i < HIST_SIZE - 1; i++)
            strcpy(history[i], history[i + 1]);
        strcpy(history[HIST_SIZE - 1], cmd);
    }
    hist_pos = hist_count;
}

static int read_line(char *buf, int max)
{
    int i = 0;
    char c;
    int esc = 0;
    
    for (;;) {
        c = getchar();
        if (c < 0) { sys_yield(); continue; }
        
        if (c == 27) { /* Escape */
            esc = 1;
            continue;
        }
        if (esc && c == '[') {
            esc = 2;
            continue;
        }
        if (esc == 2) {
            if (c == 'A') { /* Up */
                if (hist_pos > 0) {
                    hist_pos--;
                    strcpy(line, history[hist_pos]);
                    line_len = strlen(line);
                    printf("\r\033[K$ %s", line);
                }
            } else if (c == 'B') { /* Down */
                if (hist_pos < hist_count - 1) {
                    hist_pos++;
                    strcpy(line, history[hist_pos]);
                    line_len = strlen(line);
                    printf("\r\033[K$ %s", line);
                } else {
                    hist_pos = hist_count;
                    line_len = 0;
                    line[0] = 0;
                    printf("\r\033[K$ ");
                }
            }
            esc = 0;
            continue;
        }
        esc = 0;
        
        if (c == '\n' || c == '\r') {
            printf("\n");
            break;
        }
        if (c == 127 || c == 8) {
            if (i > 0) {
                i--;
                printf("\b \b");
            }
            continue;
        }
        if (c >= 32 && c < 127 && i < max - 1) {
            buf[i++] = c;
            putchar(c);
        }
    }
    buf[i] = 0;
    if (buf[0]) {
        strcpy(line, buf);
        line_len = i;
        add_history(buf);
    }
    return i;
}

static int tokenize(char *s, char **argv)
{
    int argc = 0;
    char *p = s;
    while (*p && argc < MAX_ARGS)
    {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        argv[argc++] = p;
        /* Quoting-aware scanning (issue #31): single quotes take everything
           literally; double quotes keep quoting until the matching quote and
           treat spaces inside as part of the token.

           `scan` walks the raw input while `dst` is where unquoted bytes are
           compacted. For an unquoted token they are identical, so terminating
           the token with *dst = 0 also overwrites the delimiter byte at *scan;
           we must remember we hit a delimiter (hit_delim) *before* that write
           and advance scan past it afterwards, or every token after the first
           is silently lost. */
        int in_dq = 0, in_sq = 0;
        char *dst = p;
        char *scan = p;
        int hit_delim = 0;
        while (*scan)
        {
            char ch = *scan;
            if (in_sq)
            {
                if (ch == '\'') in_sq = 0;
                else *dst++ = ch;
            }
            else if (in_dq)
            {
                if (ch == '"') in_dq = 0;
                else *dst++ = ch;
            }
            else if (ch == '\'')
            {
                in_sq = 1;
            }
            else if (ch == '"')
            {
                in_dq = 1;
            }
            else if (ch == ' ' || ch == '\t')
            {
                hit_delim = 1;
                break;
            }
            else
            {
                *dst++ = ch;
            }
            scan++;
        }
        *dst = 0;
        if (hit_delim)
        {
            scan++;
            while (*scan == ' ' || *scan == '\t') scan++;
        }
        p = scan;
    }
    return argc;
}

/* Split off an '&' background marker at the end of a command line.
   Returns 1 if the command should run in the background, 0 otherwise. */
static int parse_background(char *cmd)
{
    size_t n = strlen(cmd);
    while (n > 0 && (cmd[n - 1] == ' ' || cmd[n - 1] == '\t'))
        n--;
    if (n > 0 && cmd[n - 1] == '&')
    {
        cmd[n - 1] = 0;
        return 1;
    }
    return 0;
}

/* Redirect tokens: [n]>file [n]>>file [n]<file [n]>&m (n defaults per op).
   Sets up the shell's own fds (children inherit them) and rewrites argv in
   place dropping the tokens and their filename arguments. -1 on error. */
static int parse_redirect_token(const char *tok, int *fd_out, int *append_out,
                                const char **rest_out, int *is_dup_out,
                                int *dup_src_out)
{
    int fd = -1;
    const char *p = tok;
    if (*p >= '0' && *p <= '2' && p[1] == '>')
    {
        fd = *p - '0';
        p++;
    }
    if (p[0] == '>' && p[1] == '&' && p[2] >= '0' && p[2] <= '2' && p[3] == 0)
    {
        *fd_out = (fd >= 0) ? fd : 1;
        *append_out = 0;
        *rest_out = p + 3;
        *is_dup_out = 1;
        *dup_src_out = p[2] - '0';
        return 1;
    }
    if (p[0] == '>')
    {
        int append = (p[1] == '>');
        *fd_out = (fd >= 0) ? fd : 1;
        *append_out = append;
        *rest_out = p + (append ? 2 : 1);
        *is_dup_out = 0;
        *dup_src_out = -1;
        return 1;
    }
    if (p[0] == '<' && fd < 0)
    {
        *fd_out = 0;
        *append_out = 0;
        *rest_out = p + 1;
        *is_dup_out = 0;
        *dup_src_out = -1;
        return 1;
    }
    return 0;
}

static int token_has_redirect(const char *tok)
{
    int fd, append, is_dup, src;
    const char *rest;
    return parse_redirect_token(tok, &fd, &append, &rest, &is_dup, &src);
}

static int do_redirect(char **argv, int argc)
{
    int dst = 0;
    for (int i = 0; i < argc; i++)
    {
        char *tok = argv[i];
        int fd, append, is_dup, src_fd;
        const char *rest;
        if (!parse_redirect_token(tok, &fd, &append, &rest, &is_dup, &src_fd))
        {
            argv[dst++] = tok;
            continue;
        }
        if (is_dup)
        {
            if (dup2(src_fd, fd) < 0)
            {
                printf("sh: cannot dup fd %d\n", src_fd);
                return -1;
            }
            continue;
        }
        const char *file = rest;
        if (!*file && i + 1 < argc)
            file = argv[++i];
        if (!*file)
        {
            printf("sh: syntax error: redirect needs a file\n");
            return -1;
        }
        int flags = (fd == 0) ? O_RDONLY
                              : O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC);
        int f = open(file, flags);
        if (f < 0)
        {
            printf("sh: cannot open '%s'\n", file);
            return -1;
        }
        if (dup2(f, fd) < 0)
        {
            close(f);
            return -1;
        }
        close(f);
    }
    return dst;
}

static void do_ps(void)
{
    struct proc_info procs[64];
    int n = sys_ps(procs, 64);
    if (n <= 0) {
        puts("ps: no processes");
        return;
    }
    const char *stname[4] = {"ready", "run", "block", "zomb"};
    puts("PID  STATE  NAME");
    for (int i = 0; i < n && i < 64; i++) {
        const char *sn = (procs[i].state >= 0 && procs[i].state < 4) ?
                         stname[procs[i].state] : "?";
        printf("%d   %s   %s\n", procs[i].pid, sn, procs[i].name);
    }
}

static void print_help(void)
{
    puts("");
    puts("axiome shell - builtins:");
    puts("  echo [-neE] <text>   ps   help   exit [n]");
    puts("  cd <dir>   pwd   clear   poweroff   kill <pid> <sig>");
    puts("  export NAME=value   unset NAME   true   false   :   set VAR=value");
    puts("");
    puts("Syntax: cmd1 ; cmd2   cmd1 && cmd2   cmd1 || cmd2   a | b | c");
    puts("        VAR=value cmd   <in >out >>out 2>err 2>&1   $? $NAME ${NAME} $$");
    puts("        glob: * ? [...] (dotfiles need a leading '.')");
    puts("Variables set with plain VAR=value are shell-local; export VAR=value");
    puts("passes the value to child processes. $? is the last exit status.");
    puts("");
    puts("External: hello cat ls mkdir cp mv rm touch echo whoami uname date");
    puts("  chmod chown kill ps pwd sleep test true false basename dirname rmdir");
    puts("  env id hostname clear seq yes printf head tail wc grep sort uniq cut");
    puts("  tr tee xargs cmp stat df du mount umount ln readlink find uptime free");
    puts("  reboot poweroff nologin journal which timeout");
    puts("");
}

static int do_cd(const char *path)
{
    if (chdir(path) < 0)
    {
        printf("cd: %s: no such directory\n", path);
        return 1;
    }
    return 0;
}

static int do_pwd(void)
{
    char buf[256];
    if (getcwd(buf, sizeof(buf)) == 0)
    {
        printf("%s\n", buf);
        return 0;
    }
    puts("pwd: error");
    return 1;
}

static int do_kill(int argc, char **argv)
{
    if (argc < 3) {
        puts("usage: kill <pid> <sig>");
        return 2;
    }
    int pid = atoi(argv[1]);
    int sig = atoi(argv[2]);
    if (pid <= 0 || sig <= 0 || sig >= NSIG) {
        puts("kill: invalid");
        return 1;
    }
    if (kill(pid, sig) < 0)
    {
        printf("kill: cannot signal %d\n", pid);
        return 1;
    }
    printf("kill: signal %d sent to %d\n", sig, pid);
    return 0;
}

static int do_unset(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
    {
        int found = -1;
        for (int k = 0; k < var_count; k++)
            if (strcmp(var_names[k], argv[i]) == 0) { found = k; break; }
        if (found >= 0)
        {
            for (int k = found; k + 1 < var_count; k++)
            {
                strcpy(var_names[k], var_names[k + 1]);
                strcpy(var_vals[k], var_vals[k + 1]);
            }
            var_count--;
        }
        unsetenv(argv[i]);
    }
    return 0;
}

static void do_clear(void)
{
    printf("\033[2J\033[H");
}

static size_t trim_range(const char *s, size_t n, char *out)
{
    size_t i = 0, j = n;
    while (i < j && (s[i] == ' ' || s[i] == '\t')) i++;
    while (j > i && (s[j-1] == ' ' || s[j-1] == '\t')) j--;
    size_t k = 0;
    for (size_t m = i; m < j; m++) out[k++] = s[m];
    out[k] = 0;
    return k;
}

/* Split a command line into sequence segments on top-level ';', '&&'
   (op 'A') and '||' (op 'O'), respecting quotes. A single '|' or '&'
   is left inside the segment (pipeline / background handling). */
#define MAX_SEGS 16
static int split_sequence(const char *line, char segs[][LINE_MAX], char *ops)
{
    int nseg = 0;
    int in_s = 0, in_d = 0;
    size_t start = 0;
    size_t i = 0;
    char pending_op = 0;
    while (line[i] && nseg < MAX_SEGS)
    {
        char c = line[i];
        if (c == '\'' && !in_d) in_s = !in_s;
        else if (c == '"' && !in_s) in_d = !in_d;
        if (!in_s && !in_d)
        {
            char op = 0;
            size_t oplen = 0;
            if (c == ';') { op = ';'; oplen = 1; }
            else if (c == '&' && line[i + 1] == '&') { op = 'A'; oplen = 2; }
            else if (c == '|' && line[i + 1] == '|') { op = 'O'; oplen = 2; }
            if (op)
            {
                ops[nseg] = pending_op;
                trim_range(line + start, i - start, segs[nseg]);
                nseg++;
                pending_op = op;
                i += oplen;
                start = i;
                continue;
            }
        }
        i++;
    }
    if (nseg < MAX_SEGS)
    {
        ops[nseg] = pending_op;
        trim_range(line + start, i - start, segs[nseg]);
        nseg++;
    }
    return nseg;
}

/* Split one segment into pipeline stages on single unquoted '|'. */
#define MAX_STAGES 8
static int split_stages(const char *seg, char stages[][LINE_MAX])
{
    int n = 0;
    int in_s = 0, in_d = 0;
    size_t start = 0;
    size_t i = 0;
    while (seg[i] && n < MAX_STAGES)
    {
        char c = seg[i];
        if (c == '\'' && !in_d) in_s = !in_s;
        else if (c == '"' && !in_s) in_d = !in_d;
        if (c == '|' && !in_s && !in_d && seg[i + 1] != '|')
        {
            trim_range(seg + start, i - start, stages[n]);
            n++;
            start = i + 1;
        }
        i++;
    }
    if (n < MAX_STAGES)
    {
        trim_range(seg + start, i - start, stages[n]);
        n++;
    }
    return n;
}

static int is_assignment_name(const char *tok, int *eq_pos)
{
    if (!tok || !((*tok >= 'A' && *tok <= 'Z') || (*tok >= 'a' && *tok <= 'z') || *tok == '_'))
        return 0;
    int i = 1;
    while ((tok[i] >= 'A' && tok[i] <= 'Z') || (tok[i] >= 'a' && tok[i] <= 'z') ||
           (tok[i] >= '0' && tok[i] <= '9') || tok[i] == '_')
        i++;
    if (tok[i] != '=')
        return 0;
    *eq_pos = i;
    return 1;
}

static void set_var_table(const char *name, const char *val)
{
    for (int i = 0; i < var_count; i++)
    {
        if (strcmp(var_names[i], name) == 0)
        {
            strncpy(var_vals[i], val, LINE_MAX - 1);
            var_vals[i][LINE_MAX - 1] = 0;
            return;
        }
    }
    if (var_count >= MAX_VARS)
        return;
    strncpy(var_names[var_count], name, 31);
    var_names[var_count][31] = 0;
    strncpy(var_vals[var_count], val, LINE_MAX - 1);
    var_vals[var_count][LINE_MAX - 1] = 0;
    var_count++;
}

/* Build a NULL-terminated envp for spawnve: the shell's environ with any
   leading VAR=value assignments replacing/appending entries. */
static char s_assign_store[8][160];
static int build_envp(char **assigns, int nassign, char **envp, int maxenv)
{
    int n = 0;
    char **src = environ;
    if (src)
    {
        for (int i = 0; src[i] && n < maxenv - 1; i++)
            envp[n++] = src[i];
    }
    for (int a = 0; a < nassign && a < 8; a++)
    {
        size_t l = strlen(assigns[a]);
        if (l > sizeof(s_assign_store[a]) - 1)
            l = sizeof(s_assign_store[a]) - 1;
        memcpy(s_assign_store[a], assigns[a], l);
        s_assign_store[a][l] = 0;
        int eq = 0;
        if (!is_assignment_name(s_assign_store[a], &eq))
            continue;
        int replaced = 0;
        for (int i = 0; i < n; i++)
        {
            if (strncmp(envp[i], s_assign_store[a], (size_t)eq) == 0 &&
                envp[i][eq] == '=')
            {
                envp[i] = s_assign_store[a];
                replaced = 1;
                break;
            }
        }
        if (!replaced && n < maxenv - 1)
            envp[n++] = s_assign_store[a];
    }
    envp[n] = 0;
    return n;
}

/* Glob expansion: tokens containing *, ? or [ are matched against the
   directory part (default ".") with fnmatch; dotfiles need a leading
   dot in the pattern. Unmatched tokens stay literal (POSIX sh). */
static char s_glob_store[64][256];
static char s_match_store[64][256];
static struct vfs_dirent s_glob_ents[64];

static int has_glob_meta(const char *tok)
{
    for (const char *p = tok; *p; p++)
        if (*p == '*' || *p == '?' || *p == '[')
            return 1;
    return 0;
}

static int glob_expand(char **argv, int argc, char **out, int maxout)
{
    int nout = 0;
    for (int ai = 0; ai < argc; ai++)
    {
        char *tok = argv[ai];
        if (!has_glob_meta(tok))
        {
            if (nout < maxout) out[nout++] = tok;
            continue;
        }
        char dirpart[256];
        const char *base = tok;
        const char *slash = 0;
        for (const char *p = tok; *p; p++)
            if (*p == '/') slash = p;
        const char *prefix = "";
        char prefix_store[256];
        prefix_store[0] = 0;
        if (slash)
        {
            size_t dl = (size_t)(slash - tok);
            if (dl > sizeof(dirpart) - 1) dl = sizeof(dirpart) - 1;
            for (size_t k = 0; k < dl; k++) dirpart[k] = tok[k];
            dirpart[dl] = 0;
            base = slash + 1;
            size_t pl = strlen(tok) - strlen(base);
            if (pl > sizeof(prefix_store) - 1) pl = sizeof(prefix_store) - 1;
            for (size_t k = 0; k < pl; k++) prefix_store[k] = tok[k];
            prefix_store[pl] = 0;
            prefix = prefix_store;
        }
        else
        {
            dirpart[0] = '.';
            dirpart[1] = 0;
        }
        int nent = readdir(dirpart, s_glob_ents, 64);
        int nmatch = 0;
        if (nent > 0)
        {
            for (int ei = 0; ei < nent && nmatch < 64; ei++)
            {
                const char *nm = s_glob_ents[ei].name;
                if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0)
                    continue;
                if (nm[0] == '.' && base[0] != '.')
                    continue;
                if (fnmatch(base, nm, FNM_PATHNAME) == 0)
                {
                    char *dst = s_match_store[nmatch];
                    size_t o = 0;
                    while (prefix[o] && o < 254) { dst[o] = prefix[o]; o++; }
                    size_t k = 0;
                    while (nm[k] && o < 254) dst[o++] = nm[k++];
                    dst[o] = 0;
                    nmatch++;
                }
            }
        }
        if (nmatch == 0)
        {
            if (nout < maxout) out[nout++] = tok;
            continue;
        }
        for (int a = 0; a < nmatch; a++)
            for (int b = a + 1; b < nmatch; b++)
                if (strcmp(s_match_store[a], s_match_store[b]) > 0)
                {
                    char tmp[256];
                    strcpy(tmp, s_match_store[a]);
                    strcpy(s_match_store[a], s_match_store[b]);
                    strcpy(s_match_store[b], tmp);
                }
        for (int a = 0; a < nmatch && nout < maxout; a++)
        {
            size_t l = strlen(s_match_store[a]);
            if (l > 255) l = 255;
            memcpy(s_glob_store[nout], s_match_store[a], l);
            s_glob_store[nout][l] = 0;
            out[nout] = s_glob_store[nout];
            nout++;
        }
    }
    return nout;
}

/* Commands that exist both as builtins and as external programs. In a
   pipeline they run as externals (concurrently, with working arguments);
   single commands keep the builtin unless arguments need the external. */
static int prefers_external(const char *name)
{
    static const char *names[] = {
        "echo", "ps", "pwd", "clear", "kill", "true", "false", "poweroff",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (strcmp(name, names[i]) == 0)
            return 1;
    return 0;
}

static int forced_external(char **argv, int argc)
{
    const char *n = argv[0];
    if (!prefers_external(n))
        return 0;
    if (argc > 1 && (strcmp(n, "ps") == 0 || strcmp(n, "pwd") == 0 ||
                     strcmp(n, "clear") == 0 || strcmp(n, "poweroff") == 0))
        return 1;
    if (strcmp(n, "kill") == 0 && (argc > 2 || (argc > 1 && argv[1][0] == '-')))
        return 1;
    if (argc == 2 &&
        (strcmp(n, "true") == 0 || strcmp(n, "false") == 0) &&
        (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "--version") == 0))
        return 1;
    return 0;
}

static int is_builtin_name(const char *name)
{
    static const char *builtins[] = {
        "exit", "help", "ps", "echo", "cd", "pwd", "kill", "clear",
        "poweroff", "export", "unset", "true", "false", ":",
    };
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); i++)
        if (strcmp(name, builtins[i]) == 0)
            return 1;
    return 0;
}

/* First command word of a stage (skipping leading VAR=value words).
   Returns "" when the stage is assignments-only. */
static void stage_first_word(const char *stage, char *out, size_t cap)
{
    const char *p = stage;
    for (;;)
    {
        while (*p == ' ' || *p == '\t') p++;
        const char *w = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        size_t len = (size_t)(p - w);
        char tmp[64];
        if (len == 0 || len >= sizeof(tmp))
        {
            out[0] = 0;
            return;
        }
        for (size_t k = 0; k < len; k++) tmp[k] = w[k];
        tmp[len] = 0;
        int eq = 0;
        if (is_assignment_name(tmp, &eq))
            continue;   /* prefix assignment: look at the next word */
        if (len >= cap) len = cap - 1;
        for (size_t k = 0; k < len; k++) out[k] = tmp[k];
        out[len] = 0;
        return;
    }
}

static int run_builtin_cmd(char **argv, int argc)
{
    if (strcmp(argv[0], "exit") == 0)
        sys_exit(argc > 1 ? atoi(argv[1]) : g_last_status);
    else if (strcmp(argv[0], "help") == 0)
    {
        print_help();
        return 0;
    }
    else if (strcmp(argv[0], "ps") == 0)
    {
        do_ps();
        return 0;
    }
    else if (strcmp(argv[0], "echo") == 0)
    {
        sh_echo(argc, argv);
        return 0;
    }
    else if (strcmp(argv[0], "cd") == 0)
    {
        const char *home = getenv("HOME");
        return do_cd(argc > 1 ? argv[1] : (home ? home : "/"));
    }
    else if (strcmp(argv[0], "pwd") == 0)
        return do_pwd();
    else if (strcmp(argv[0], "kill") == 0)
        return do_kill(argc, argv);
    else if (strcmp(argv[0], "clear") == 0)
    {
        do_clear();
        return 0;
    }
    else if (strcmp(argv[0], "poweroff") == 0)
    {
        puts("sh: powering off...");
        sys_poweroff();
        puts("sh: poweroff failed");
        return 1;
    }
    else if (strcmp(argv[0], "export") == 0)
    {
        if (argc < 2)
        {
            for (int i = 0; i < var_count; i++)
                printf("%s=%s\n", var_names[i], var_vals[i]);
            if (environ)
                for (char **e = environ; *e; e++)
                {
                    int dup = 0;
                    for (int i = 0; i < var_count; i++)
                    {
                        size_t nl = strlen(var_names[i]);
                        if (strncmp(*e, var_names[i], nl) == 0 && (*e)[nl] == '=')
                        {
                            dup = 1;
                            break;
                        }
                    }
                    if (!dup)
                        printf("%s\n", *e);
                }
            return 0;
        }
        int rc = 0;
        for (int ai = 1; ai < argc; ai++)
        {
            int eq = -1;
            for (int k = 0; argv[ai][k]; k++)
                if (argv[ai][k] == '=') { eq = k; break; }
            if (eq <= 0)
            {
                if (eq == 0)
                {
                    printf("export: usage: export NAME=value\n");
                    rc = 1;
                    continue;
                }
                /* export NAME: re-export a shell variable if we have one */
                const char *v = var_lookup(argv[ai]);
                setenv(argv[ai], v, 1);
                continue;
            }
            char name[32];
            size_t nl = (size_t)eq;
            if (nl > 31) nl = 31;
            for (size_t k = 0; k < nl; k++) name[k] = argv[ai][k];
            name[nl] = 0;
            const char *val = argv[ai] + eq + 1;
            set_var_table(name, val);
            if (setenv(name, val, 1) < 0)
                rc = 1;
        }
        return rc;
    }
    else if (strcmp(argv[0], "unset") == 0)
        return do_unset(argc, argv);
    else if (strcmp(argv[0], "true") == 0 || strcmp(argv[0], ":") == 0)
        return 0;
    else if (strcmp(argv[0], "false") == 0)
        return 1;
    return 127;
}

/* Save fds 0/1/2 into slots 8/9/10 when a redirection is present.
   Returns via sav[] (slot fd or -1). */
static void redir_save(int *sav)
{
    sav[0] = sav[1] = sav[2] = -1;
    if (dup2(0, 8) == 8) sav[0] = 8;
    if (dup2(1, 9) == 9) sav[1] = 9;
    if (dup2(2, 10) == 10) sav[2] = 10;
}

static void redir_restore(int *sav)
{
    for (int fd = 0; fd < 3; fd++)
    {
        if (sav[fd] >= 0)
        {
            dup2(sav[fd], fd);
            close(sav[fd]);
            sav[fd] = -1;
        }
    }
}

/* Execute one simple (already $-expanded) stage. External commands are
   spawned with spawnve (real argv/envp); with no_wait the caller owns
   waiting and *pid_out receives the child pid. Returns the exit status
   (or 0 when no_wait and the spawn succeeded). */
static int exec_simple(const char *stage, int no_wait, long *pid_out)
{
    char copy[LINE_MAX];
    size_t cl = strlen(stage);
    if (cl > sizeof(copy) - 1) cl = sizeof(copy) - 1;
    memcpy(copy, stage, cl);
    copy[cl] = 0;

    char *raw_argv[MAX_ARGS];
    int raw_argc = tokenize(copy, raw_argv);
    if (raw_argc == 0)
        return 0;

    int nassign = 0;
    while (nassign < raw_argc)
    {
        int eq = 0;
        if (!is_assignment_name(raw_argv[nassign], &eq))
            break;
        nassign++;
    }
    char **assigns = raw_argv;
    char **argv0 = raw_argv + nassign;
    int argc0 = raw_argc - nassign;

    if (argc0 == 0)
    {
        /* assignments only: shell-local variables */
        for (int i = 0; i < nassign; i++)
        {
            int eq = 0;
            is_assignment_name(assigns[i], &eq);
            char name[32];
            size_t nl = (size_t)eq < 31 ? (size_t)eq : 31;
            for (size_t k = 0; k < nl; k++) name[k] = assigns[i][k];
            name[nl] = 0;
            set_var_table(name, assigns[i] + eq + 1);
        }
        return 0;
    }

    char *gargv[64];
    int gargc = glob_expand(argv0, argc0, gargv, 64);
    if (gargc == 0)
        return 0;
    gargv[gargc] = 0;   /* spawnve walks to the NULL terminator */

    int has_redir = 0;
    for (int i = 0; i < gargc; i++)
        if (token_has_redirect(gargv[i])) { has_redir = 1; break; }

    int builtin = is_builtin_name(gargv[0]);
    if (builtin && prefers_external(gargv[0]) && no_wait)
        builtin = 0;   /* pipeline stage: run the external program */
    if (builtin && forced_external(gargv, gargc))
        builtin = 0;

    /* Temporary environment for `VAR=val builtin` prefix assignments. */
    char *saved_env[8];
    char saved_names[8][32];
    for (int i = 0; i < 8; i++) saved_env[i] = 0;
    if (builtin && nassign > 0)
    {
        for (int i = 0; i < nassign && i < 8; i++)
        {
            int eq = 0;
            is_assignment_name(assigns[i], &eq);
            size_t nl = (size_t)eq < 31 ? (size_t)eq : 31;
            for (size_t k = 0; k < nl; k++) saved_names[i][k] = assigns[i][k];
            saved_names[i][nl] = 0;
            const char *old = getenv(saved_names[i]);
            if (old)
            {
                saved_env[i] = strdup(old);
            }
            setenv(saved_names[i], assigns[i] + eq + 1, 1);
        }
    }

    int sav[3];
    sav[0] = sav[1] = sav[2] = -1;
    int status = 0;
    if (has_redir)
    {
        redir_save(sav);
        int rc = do_redirect(gargv, gargc);
        if (rc < 0)
        {
            status = 1;
            redir_restore(sav);
            gargc = 0;
        }
        else
        {
            gargc = rc;
            gargv[gargc] = 0;
        }
    }

    if (gargc > 0)
    {
        if (builtin)
        {
            status = run_builtin_cmd(gargv, gargc);
        }
        else
        {
            char *envp[32];
            build_envp(assigns, nassign, envp, 32);
            long pid = sys_spawnve(gargv[0], gargv, envp);
            if (pid < 0)
            {
                printf("sh: %s: command not found\n", gargv[0]);
                status = 127;
            }
            else
            {
                if (pid_out)
                    *pid_out = pid;
                if (no_wait)
                {
                    status = 0;
                }
                else
                {
                    int st = 0;
                    sys_setfg((int)pid);
                    sys_waitpid((int)pid, &st);
                    sys_setfg(0);
                    status = st;
                }
            }
        }
    }

    if (has_redir)
        redir_restore(sav);

    if (builtin && nassign > 0)
    {
        for (int i = 0; i < nassign && i < 8; i++)
        {
            if (saved_env[i])
            {
                setenv(saved_names[i], saved_env[i], 1);
                free(saved_env[i]);
            }
            else
                unsetenv(saved_names[i]);
        }
    }
    return status;
}

/* Run a pipeline of external stages (builtins run in-process; see
   exec_simple). Wires stage i stdout -> stage i+1 stdin through OS
   pipes, spawning each stage with the shell's fds temporarily rewired
   (the child inherits the wiring at spawn). Pipes are created one at a
   time and the shell closes its ends right after dup2, so children do
   not inherit sibling pipe ends (which would block EOF forever).
   Pipeline status = last stage. Builtin stages run in-process between
   spawns, so a builtin writing more than a pipe buffer to the next
   stage can block (all external stages spawn concurrently). */
static int run_pipeline(char stages[][LINE_MAX], int nstage, int bg)
{
    long pids[MAX_STAGES];
    int last_status = 0;
    for (int i = 0; i < MAX_STAGES; i++)
        pids[i] = -1;
    int prev_read = -1;   /* read end feeding the current stage */
    int spawned_upto = -1;
    int pipe_failed = 0;

    for (int i = 0; i < nstage; i++)
    {
        char word[64];
        stage_first_word(stages[i], word, sizeof(word));

        int cur_pipe[2] = {-1, -1};
        if (i < nstage - 1 && pipe(cur_pipe) < 0)
        {
            printf("sh: pipe failed\n");
            pipe_failed = 1;
            break;
        }

        int sav0 = -1, sav1 = -1;
        if (i > 0)
        {
            if (dup2(0, 12) == 12) sav0 = 12;
            dup2(prev_read, 0);
            close(prev_read);
            prev_read = -1;
        }
        if (i < nstage - 1)
        {
            if (dup2(1, 13) == 13) sav1 = 13;
            dup2(cur_pipe[1], 1);
            close(cur_pipe[1]);
            cur_pipe[1] = -1;
        }

        if (word[0] && is_builtin_name(word) && !prefers_external(word))
        {
            int st = exec_simple(stages[i], 0, 0);
            if (i == nstage - 1)
                last_status = st;
        }
        else
        {
            long pid = -1;
            int st = exec_simple(stages[i], 1, &pid);
            pids[i] = pid;
            if (pid < 0 && i == nstage - 1)
                last_status = 127;
            else if (i == nstage - 1)
                last_status = st;
        }
        spawned_upto = i;

        if (sav0 >= 0) { dup2(sav0, 0); close(sav0); }
        if (sav1 >= 0) { dup2(sav1, 1); close(sav1); }

        if (i < nstage - 1)
        {
            prev_read = cur_pipe[0];
            cur_pipe[0] = -1;
        }
    }
    if (prev_read >= 0)
        {
            close(prev_read);
            prev_read = -1;
        }
    if (pipe_failed)
    {
        /* reap anything already spawned, then report failure */
        for (int i = 0; i <= spawned_upto; i++)
        {
            if (pids[i] > 0)
            {
                int st = 0;
                sys_waitpid((int)pids[i], &st);
            }
        }
        return 1;
    }
    (void)spawned_upto;

    if (bg)
        return 0;

    for (int i = 0; i < nstage; i++)
    {
        if (pids[i] <= 0)
            continue;
        int st = 0;
        sys_setfg((int)pids[i]);
        sys_waitpid((int)pids[i], &st);
        sys_setfg(0);
        if (i == nstage - 1)
            last_status = st;
    }
    return last_status;
}

static void run_segment(char *seg_in)
{
    char expanded[LINE_MAX * 2];
    expand_vars(seg_in, expanded, sizeof(expanded));

    char segbuf[LINE_MAX * 2];
    size_t l = strlen(expanded);
    if (l > sizeof(segbuf) - 1) l = sizeof(segbuf) - 1;
    memcpy(segbuf, expanded, l);
    segbuf[l] = 0;

    int bg = parse_background(segbuf);

    static char stages[MAX_STAGES][LINE_MAX];
    int nstage = split_stages(segbuf, stages);
    if (nstage <= 0)
    {
        g_last_status = 0;
        return;
    }
    if (nstage == 1)
    {
        if (stages[0][0] == 0)
        {
            g_last_status = 0;
            return;
        }
        long pid = -1;
        int st = exec_simple(stages[0], bg, &pid);
        g_last_status = bg ? 0 : st;
        return;
    }
    g_last_status = run_pipeline(stages, nstage, bg);
}

static int run_command(char *cmd)
{
    static char segs[MAX_SEGS][LINE_MAX];
    char ops[MAX_SEGS];
    int nseg = split_sequence(cmd, segs, ops);
    for (int i = 0; i < nseg; i++)
    {
        if (ops[i] == 'A' && g_last_status != 0)
            continue;   /* && short-circuit */
        if (ops[i] == 'O' && g_last_status == 0)
            continue;   /* || short-circuit */
        if (segs[i][0] == 0)
            continue;
        run_segment(segs[i]);
    }
    return g_last_status;
}


int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    puts("");
    puts("axiome shell v1.0 (type 'help')");
    puts("");

    char line_buf[LINE_MAX];
    for (;;) {
        printf("$ ");
        read_line(line_buf, LINE_MAX);
        run_command(line_buf);
    }
    sys_exit(0);
    return 0;
}
