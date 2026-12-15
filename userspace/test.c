#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "unistd.h"
#include "errno.h"

static void usage(void)
{
    puts("Usage: test EXPRESSION");
    puts("       [ EXPRESSION ]");
    puts("Evaluate the expression and exit with status 0 (true) or 1 (false).");
    puts("");
    puts("FILE operators:");
    puts("  -b FILE  FILE exists and is a block special (never on axiomeOS)");
    puts("  -c FILE  FILE exists and is a character special");
    puts("  -d FILE  FILE exists and is a directory");
    puts("  -e FILE  FILE exists");
    puts("  -f FILE  FILE exists and is a regular file");
    puts("  -g FILE  FILE exists and has the set-group-ID bit set");
    puts("  -h FILE  FILE exists and is a symbolic link (same as -L)");
    puts("  -k FILE  FILE exists and has the sticky bit set");
    puts("  -p FILE  FILE exists and is a named pipe");
    puts("  -r FILE  FILE exists and read permission is granted");
    puts("  -s FILE  FILE exists and has size greater than zero");
    puts("  -t FD    file descriptor FD is open and connected to a terminal");
    puts("  -u FILE  FILE exists and has the set-user-ID bit set");
    puts("  -w FILE  FILE exists and is writable");
    puts("  -x FILE  FILE exists and is executable");
    puts("  -G FILE  FILE exists and has the same group as the process");
    puts("  -L FILE  FILE exists and is a symbolic link (same as -h)");
    puts("  -N FILE  FILE exists and has been modified since it was last accessed");
    puts("  -O FILE  FILE exists and has the same owner as the process");
    puts("  -S FILE  FILE exists and is a socket");
    puts("");
    puts("STRING operators:");
    puts("  -z STRING  the length of STRING is zero");
    puts("  -n STRING  the length of STRING is non-zero");
    puts("  STRING = STRING  the strings are equal");
    puts("  STRING != STRING the strings are not equal");
    puts("  STRING < STRING  STRING is lexicographically less than STRING2");
    puts("  STRING > STRING  STRING is lexicographically greater than STRING2");
    puts("");
    puts("INTEGER operators (DECIMAL may be negative):");
    puts("  INTEGER -eq INTEGER   equal");
    puts("  INTEGER -ne INTEGER   not equal");
    puts("  INTEGER -lt INTEGER   less than");
    puts("  INTEGER -le INTEGER   less than or equal");
    puts("  INTEGER -gt INTEGER   greater than");
    puts("  INTEGER -ge INTEGER   greater than or equal");
    puts("");
    puts("FILE1 -nt FILE2  FILE1 is newer (modification time) than FILE2");
    puts("FILE1 -ot FILE2  FILE1 is older than FILE2");
    puts("FILE1 -ef FILE2  FILE1 and FILE2 refer to the same device and inode");
    puts("");
    puts("Operators, in decreasing order of precedence:");
    puts("  ! EXPRESSION          negation");
    puts("  EXPR1 -a EXPR2        conjunction");
    puts("  EXPR1 -o EXPR2        disjunction");
    puts("  ( EXPRESSION )        grouping");
    puts("");
    puts("      --help     display this help and exit");
    puts("      --version  output version information and exit");
}

static char **g_v;
static int g_n;
static int g_pos;
static int g_error;
static const char *g_prog;

static void test_error(const char *msg)
{
    if (!g_error)
        fprintf(stderr, "%s: %s\n", g_prog, msg);
    g_error = 1;
}

static const char *peek(void)
{
    return g_pos < g_n ? g_v[g_pos] : 0;
}

static int parse_expr(void);

static int parse_int(const char *s, long long *out)
{
    if (!s || !*s)
        return -1;
    char *end = 0;
    long long v = strtoll(s, &end, 10);
    if (end == s || *end != 0)
        return -1;
    *out = v;
    return 0;
}

static int file_test(const char *op, const char *path)
{
    struct stat st;
    if (op[1] == 'e')
        return access(path, F_OK) == 0;
    if (op[1] == 'r')
        return access(path, R_OK) == 0;
    if (op[1] == 'w')
        return access(path, W_OK) == 0;
    if (op[1] == 'x')
        return access(path, X_OK) == 0;
    int use_lstat = (op[1] == 'h' || op[1] == 'L');
    if (use_lstat)
    {
        if (lstat(path, &st) < 0)
            return 0;
    }
    else if (stat(path, &st) < 0)
        return 0;
    switch (op[1])
    {
    case 'h':
    case 'L': return S_ISLNK(st.st_mode);
    case 'f': return S_ISREG(st.st_mode);
    case 'd': return S_ISDIR(st.st_mode);
    case 'p': return S_ISFIFO(st.st_mode);
    case 's': return st.st_size > 0;
    case 'b': return 0;
    case 'c': return 0;
    case 'S': return 0;
    case 'g': return (st.st_mode & 02000) != 0;
    case 'u': return (st.st_mode & 04000) != 0;
    case 'k': return (st.st_mode & 01000) != 0;
    case 'O': return st.st_uid == (unsigned int)geteuid();
    case 'G': return st.st_gid == (unsigned int)getegid();
    case 'N': return st.st_mtime > st.st_atime;
    }
    return 0;
}

static int is_unary_op(const char *t)
{
    static const char *ops[] = {
        "-e", "-f", "-d", "-b", "-c", "-p", "-h", "-L", "-S", "-s",
        "-r", "-w", "-x", "-g", "-u", "-k", "-O", "-G", "-N",
        "-z", "-n", "-v", "-R", "-t", "-o", 0,
    };
    for (int i = 0; ops[i]; i++)
        if (strcmp(t, ops[i]) == 0)
            return 1;
    return 0;
}

static int is_binary_op(const char *t)
{
    static const char *ops[] = {
        "=", "==", "!=", "<", ">", "-eq", "-ne", "-lt", "-le", "-gt", "-ge",
        "-nt", "-ot", "-ef", 0,
    };
    for (int i = 0; ops[i]; i++)
        if (strcmp(t, ops[i]) == 0)
            return 1;
    return 0;
}

static int parse_unary_atom(void);

static int do_binary(const char *op, const char *a, const char *b)
{
    if (strcmp(op, "=") == 0 || strcmp(op, "==") == 0)
        return strcmp(a, b) == 0;
    if (strcmp(op, "!=") == 0)
        return strcmp(a, b) != 0;
    if (strcmp(op, "<") == 0)
        return strcmp(a, b) < 0;
    if (strcmp(op, ">") == 0)
        return strcmp(a, b) > 0;
    if (strcmp(op, "-nt") == 0 || strcmp(op, "-ot") == 0 || strcmp(op, "-ef") == 0)
    {
        struct stat sa, sb;
        int oka = stat(a, &sa) == 0;
        int okb = stat(b, &sb) == 0;
        if (strcmp(op, "-ef") == 0)
            return oka && okb && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
        long long ta = oka ? sa.st_mtime : -1;
        long long tb = okb ? sb.st_mtime : -1;
        if (strcmp(op, "-nt") == 0)
            return ta > tb;
        return ta < tb;
    }
    long long va, vb;
    if (parse_int(a, &va) < 0 || parse_int(b, &vb) < 0)
    {
        fprintf(stderr, "%s: %s: integer expression expected\n", g_prog, a);
        g_error = 1;
        return 0;
    }
    if (strcmp(op, "-eq") == 0) return va == vb;
    if (strcmp(op, "-ne") == 0) return va != vb;
    if (strcmp(op, "-lt") == 0) return va < vb;
    if (strcmp(op, "-le") == 0) return va <= vb;
    if (strcmp(op, "-gt") == 0) return va > vb;
    return va >= vb;   /* -ge */
}

static int do_unary(const char *op, const char *arg)
{
    if (strcmp(op, "-z") == 0)
        return arg[0] == 0;
    if (strcmp(op, "-n") == 0)
        return arg[0] != 0;
    if (strcmp(op, "-v") == 0)
        return getenv(arg) != 0;
    if (strcmp(op, "-R") == 0)
    {
        const char *v = getenv(arg);
        return v && v[0] != 0;
    }
    if (strcmp(op, "-o") == 0)
        return 0;   /* no shell options exist in a standalone test */
    if (strcmp(op, "-t") == 0)
    {
        long long fd;
        if (parse_int(arg, &fd) < 0 || fd < 0)
        {
            fprintf(stderr, "%s: %s: integer expression expected\n", g_prog, arg);
            g_error = 1;
            return 0;
        }
        return isatty((int)fd);
    }
    return file_test(op, arg);
}

static int parse_atom(void)
{
    if (g_error)
        return 0;
    if (g_pos >= g_n)
    {
        test_error("argument expected");
        return 0;
    }
    /* binary form takes precedence when three tokens are present */
    if (g_n - g_pos >= 3 && is_binary_op(g_v[g_pos + 1]))
    {
        const char *a = g_v[g_pos];
        const char *op = g_v[g_pos + 1];
        const char *b = g_v[g_pos + 2];
        g_pos += 3;
        return do_binary(op, a, b);
    }
    const char *tok = g_v[g_pos];
    if (is_unary_op(tok))
    {
        if (g_pos + 1 >= g_n)
        {
            test_error("argument expected");
            return 0;
        }
        const char *arg = g_v[g_pos + 1];
        g_pos += 2;
        return do_unary(tok, arg);
    }
    g_pos++;
    return tok[0] != 0;
}

static int parse_unary(void)
{
    if (g_error)
        return 0;
    const char *t = peek();
    if (!t)
    {
        test_error("argument expected");
        return 0;
    }
    if (strcmp(t, "!") == 0)
    {
        g_pos++;
        return !parse_unary();
    }
    if (strcmp(t, "(") == 0)
    {
        g_pos++;
        int r = parse_expr();
        if (g_error)
            return 0;
        if (!peek() || strcmp(peek(), ")") != 0)
        {
            test_error("missing ')'");
            return 0;
        }
        g_pos++;
        return r;
    }
    return parse_atom();
}

static int parse_and(void)
{
    int left = parse_unary();
    while (!g_error && peek() && strcmp(peek(), "-a") == 0)
    {
        g_pos++;
        int right = parse_unary();
        left = left && right;
    }
    return left;
}

static int parse_expr(void)
{
    int left = parse_and();
    while (!g_error && peek() && strcmp(peek(), "-o") == 0)
    {
        g_pos++;
        int right = parse_and();
        left = left || right;
    }
    return left;
}

int main(int argc, char **argv)
{
    g_prog = argv[0] ? argv[0] : "test";
    /* '[' mode when the program name ends in '[' */
    int bracket = 0;
    {
        const char *a0 = g_prog;
        size_t l = strlen(a0);
        if (l > 0 && a0[l - 1] == '[')
            bracket = 1;
    }
    if (argc == 2 && strcmp(argv[1], "--help") == 0)
    {
        usage();
        sys_exit(0);
    }
    if (argc == 2 && strcmp(argv[1], "--version") == 0)
    {
        puts("test (axiomeOS) 1.0");
        sys_exit(0);
    }
    g_v = argv + 1;
    g_n = argc - 1;
    if (bracket)
    {
        if (g_n < 1 || strcmp(g_v[g_n - 1], "]") != 0)
        {
            fprintf(stderr, "%s: missing ']'\n", g_prog);
            sys_exit(2);
        }
        g_n--;   /* drop the trailing ] */
    }
    g_pos = 0;
    g_error = 0;
    int result;
    if (g_n == 0)
        result = 0;
    else
        result = parse_expr();
    if (g_error)
        sys_exit(2);
    if (g_pos < g_n)
    {
        fprintf(stderr, "%s: extra argument: %s\n", g_prog, g_v[g_pos]);
        sys_exit(2);
    }
    sys_exit(result ? 0 : 1);
    return result ? 0 : 1;
}
