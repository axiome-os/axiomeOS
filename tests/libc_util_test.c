#include "test_util.h"

#include <stddef.h>

/* Declare only the functions under test (host stdio keeps the harness). */
#undef snprintf
extern int snprintf(char *str, size_t size, const char *fmt, ...);

#include "string.h"
#include "getopt.h"
#include "fnmatch.h"

static int test_getopt(void)
{
    static const struct option longopts[] = {
        {"lines", required_argument, 0, 'n'},
        {"bytes", required_argument, 0, 'c'},
        {0, 0, 0, 0},
    };
    opterr = 0;
    int c;

    /* attached short argument */
    {
        char *av[] = {"p", "-n5", "file", 0};
        optind = 0;
        c = getopt_long(3, av, "n:c:", longopts, 0);
        CHECK_EQ(c, 'n');
        CHECK_STR(optarg, "5");
        CHECK_EQ(getopt_long(3, av, "n:c:", longopts, 0), -1);
        CHECK_STR(av[optind], "file");
    }
    /* permutation: operand before the option */
    {
        char *av[] = {"p", "file", "-n", "5", 0};
        optind = 0;
        c = getopt_long(4, av, "n:c:", longopts, 0);
        CHECK_EQ(c, 'n');
        CHECK_STR(optarg, "5");
        CHECK_EQ(getopt_long(4, av, "n:c:", longopts, 0), -1);
        CHECK_STR(av[optind], "file");
    }
    /* long with '=' and with a separate argument */
    {
        char *av[] = {"p", "--lines=3", "f", 0};
        optind = 0;
        c = getopt_long(3, av, "n:c:", longopts, 0);
        CHECK_EQ(c, 'n');
        CHECK_STR(optarg, "3");
    }
    {
        char *av[] = {"p", "--lines", "3", "f", 0};
        optind = 0;
        c = getopt_long(4, av, "n:c:", longopts, 0);
        CHECK_EQ(c, 'n');
        CHECK_STR(optarg, "3");
        CHECK_EQ(getopt_long(4, av, "n:c:", longopts, 0), -1);
        CHECK_STR(av[optind], "f");
    }
    /* unique-prefix long option */
    {
        char *av[] = {"p", "--lin", "7", 0};
        optind = 0;
        c = getopt_long(3, av, "n:c:", longopts, 0);
        CHECK_EQ(c, 'n');
        CHECK_STR(optarg, "7");
    }
    /* "--" terminator: -x becomes an operand */
    {
        char *av[] = {"p", "--", "-x", 0};
        optind = 0;
        c = getopt_long(3, av, "n:c:", longopts, 0);
        CHECK_EQ(c, -1);
        CHECK_STR(av[optind], "-x");
    }
    /* unknown option and missing argument both return '?' */
    {
        char *av[] = {"p", "-z", 0};
        optind = 0;
        CHECK_EQ(getopt_long(2, av, "n:c:", longopts, 0), '?');
        CHECK_EQ(optopt, 'z');
    }
    {
        char *av[] = {"p", "-n", 0};
        optind = 0;
        CHECK_EQ(getopt_long(2, av, "n:c:", longopts, 0), '?');
    }
    /* clustered short options */
    {
        char *av[] = {"p", "-ab", "f", 0};
        optind = 0;
        CHECK_EQ(getopt_long(3, av, "ab", longopts, 0), 'a');
        CHECK_EQ(getopt_long(3, av, "ab", longopts, 0), 'b');
        CHECK_EQ(getopt_long(3, av, "ab", longopts, 0), -1);
        CHECK_STR(av[optind], "f");
    }
    return 0;
}

static int test_fnmatch(void)
{
    CHECK_EQ(fnmatch("*", "anything", 0), 0);
    CHECK_EQ(fnmatch("*.c", "file.c", 0), 0);
    CHECK_EQ(fnmatch("*.c", "file.h", 1), 1);
    CHECK_EQ(fnmatch("a?c", "abc", 0), 0);
    CHECK_EQ(fnmatch("a?c", "ac", 1), 1);
    CHECK_EQ(fnmatch("[a-z]", "m", 0), 0);
    CHECK_EQ(fnmatch("[a-z]", "M", 1), 1);
    CHECK_EQ(fnmatch("[!a-z]", "M", 0), 0);
    CHECK_EQ(fnmatch("[]]", "]", 0), 0);
    CHECK_EQ(fnmatch("a\\*b", "a*b", 0), 0);
    CHECK_EQ(fnmatch("a\\*b", "axb", 1), 1);
    CHECK_EQ(fnmatch("*", "a/b", FNM_PATHNAME), 1);
    CHECK_EQ(fnmatch("a/*", "a/b/c", FNM_PATHNAME), 1);
    CHECK_EQ(fnmatch("a/*", "a/b", FNM_PATHNAME), 0);
    CHECK_EQ(fnmatch("*.c", "x.c/y.c", FNM_PATHNAME), 1);
    return 0;
}

static int test_float_printf(void)
{
    char buf[128];
    snprintf(buf, sizeof(buf), "%.2f", 3.14159);
    CHECK_STR(buf, "3.14");
    snprintf(buf, sizeof(buf), "%f", 0.5);
    CHECK_STR(buf, "0.500000");
    snprintf(buf, sizeof(buf), "%e", 12345.0);
    CHECK_STR(buf, "1.234500e+04");
    snprintf(buf, sizeof(buf), "%.3e", 0.00123);
    CHECK_STR(buf, "1.230e-03");
    snprintf(buf, sizeof(buf), "%g", 100000.0);
    CHECK_STR(buf, "100000");
    snprintf(buf, sizeof(buf), "%g", 1000000.0);
    CHECK_STR(buf, "1e+06");
    snprintf(buf, sizeof(buf), "%g", 0.0000123);
    CHECK_STR(buf, "1.23e-05");
    snprintf(buf, sizeof(buf), "%g", 1.5);
    CHECK_STR(buf, "1.5");
    snprintf(buf, sizeof(buf), "%g", 10.0);
    CHECK_STR(buf, "10");
    snprintf(buf, sizeof(buf), "%.0f", 2.5);
    CHECK_STR(buf, "3");
    snprintf(buf, sizeof(buf), "%.0f", -2.5);
    CHECK_STR(buf, "-3");
    snprintf(buf, sizeof(buf), "%08.3f", -1.5);
    CHECK_STR(buf, "-001.500");
    snprintf(buf, sizeof(buf), "%+f", 1.25);
    CHECK_STR(buf, "+1.250000");
    snprintf(buf, sizeof(buf), "%f", 0.0);
    CHECK_STR(buf, "0.000000");
    snprintf(buf, sizeof(buf), "%.10f", 1.0 / 3.0);
    CHECK_STR(buf, "0.3333333333");
    /* octal conversions (missing %o used to desync following arguments) */
    snprintf(buf, sizeof(buf), "%o", 8);
    CHECK_STR(buf, "10");
    snprintf(buf, sizeof(buf), "%04o/%s", 0666, "rw");
    CHECK_STR(buf, "0666/rw");
    snprintf(buf, sizeof(buf), "%d-%o-%d", 1, 9, 3);
    CHECK_STR(buf, "1-11-3");
    return 0;
}

static int test_libc_util(void)
{
    test_getopt();
    test_fnmatch();
    test_float_printf();
    TEST_REPORT("libc_util");
}

int main(void)
{
    return test_libc_util();
}
