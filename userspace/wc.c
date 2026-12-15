#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "getopt.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: wc [OPTION]... [FILE]...");
    puts("Print newline, word, and byte counts for each FILE, and a total line if");
    puts("more than one FILE is specified. With no FILE, or when FILE is -,");
    puts("read standard input.");
    puts("");
    puts("  -c, --bytes            print the byte counts");
    puts("  -m, --chars            print the character counts (bytes here:");
    puts("                         no multi-byte decoding)");
    puts("  -l, --lines            print the newline counts");
    puts("  -w, --words            print the word counts");
    puts("      --help             display this help and exit");
    puts("      --version          output version information and exit");
}

struct counts {
    unsigned long long lines, words, bytes;
};

static int is_space_byte(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static int count_fd(int fd, struct counts *out)
{
    char buf[4096];
    int in_word = 0;
    out->lines = out->words = out->bytes = 0;
    for (;;)
    {
        long r = read(fd, buf, sizeof(buf));
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0)
            break;
        for (long i = 0; i < r; i++)
        {
            unsigned char c = (unsigned char)buf[i];
            out->bytes++;
            if (c == '\n')
                out->lines++;
            if (is_space_byte(c))
                in_word = 0;
            else if (!in_word)
            {
                in_word = 1;
                out->words++;
            }
        }
    }
    return 0;
}

static void print_counts(const struct counts *ct, const char *name,
                         int show_lines, int show_words, int show_bytes)
{
    int first = 1;
    if (show_lines) { printf("%7llu", ct->lines); first = 0; }
    if (show_words) { printf("%s%7llu", first ? "" : " ", ct->words); first = 0; }
    if (show_bytes) { printf("%s%7llu", first ? "" : " ", ct->bytes); first = 0; }
    if (name)
        printf(" %s", name);
    putchar('\n');
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"bytes", no_argument, 0, 'c'},
        {"chars", no_argument, 0, 'm'},
        {"lines", no_argument, 0, 'l'},
        {"words", no_argument, 0, 'w'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int show_lines = 0, show_words = 0, show_bytes = 0;
    int c;
    while ((c = getopt_long(argc, argv, "cmlw", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'c': show_bytes = 1; break;
        case 'm': show_bytes = 1; break;   /* chars == bytes (no decoding) */
        case 'l': show_lines = 1; break;
        case 'w': show_words = 1; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("wc (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'wc --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (!show_lines && !show_words && !show_bytes)
    {
        show_lines = show_words = show_bytes = 1;
    }
    struct counts total = {0, 0, 0};
    int status = 0;
    int nfiles = optind < argc ? argc - optind : 1;
    for (int i = optind; i < argc || optind >= argc; i++)
    {
        const char *name = (optind >= argc) ? "-" : argv[i];
        int fd;
        if (strcmp(name, "-") == 0)
            fd = 0;
        else
        {
            fd = open(name, O_RDONLY);
            if (fd < 0)
            {
                fprintf(stderr, "wc: %s: %s\n", name, ax_strerror(errno));
                status = 1;
                continue;
            }
        }
        struct counts ct;
        if (count_fd(fd, &ct) < 0)
        {
            fprintf(stderr, "wc: %s: %s\n", name, ax_strerror(errno));
            status = 1;
        }
        else
        {
            print_counts(&ct, strcmp(name, "-") == 0 ? 0 : name,
                         show_lines, show_words, show_bytes);
            total.lines += ct.lines;
            total.words += ct.words;
            total.bytes += ct.bytes;
        }
        if (fd != 0)
            close(fd);
        if (optind >= argc)
            break;
    }
    if (nfiles > 1)
        print_counts(&total, "total", show_lines, show_words, show_bytes);
    sys_exit(status);
}
