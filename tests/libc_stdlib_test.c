#include "test_util.h"

#include <stddef.h>
#include <limits.h>

#include "string.h"
#include "stdlib.h"
#include "errno.h"

static int cmp_int(const void *a, const void *b)
{
    int x = *(const int *)a;
    int y = *(const int *)b;
    return (x > y) - (x < y);
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int test_libc_stdlib(void)
{
    char *end = 0;

    /* strtol bases (Batch 0: real base handling) */
    CHECK_EQ(strtol("0x1F", &end, 0), 31);
    CHECK_STR(end, "");
    CHECK_EQ(strtol("010", &end, 0), 8);
    CHECK_EQ(strtol("010", &end, 10), 10);
    CHECK_EQ(strtol("  -42xyz", &end, 10), -42);
    CHECK_STR(end, "xyz");
    CHECK_EQ(strtol("ff", &end, 16), 255);
    CHECK_EQ(strtol("no digits", &end, 10), 0);
    CHECK_STR(end, "no digits");
    errno = 0;
    CHECK_EQ(strtol("9999999999999999999999", &end, 10), LONG_MAX);
    CHECK_EQ(errno, ERANGE);
    errno = 0;
    CHECK_EQ(strtol("-9999999999999999999999", &end, 10), LONG_MIN);
    CHECK_EQ(errno, ERANGE);

    /* unsigned family + strtoll */
    CHECK_EQ(strtoull("18446744073709551615", &end, 10), ~0ULL);
    CHECK_EQ(strtoull("-1", &end, 10), ~0ULL);
    CHECK_EQ(strtoul("0x10", &end, 0), 16UL);
    CHECK_EQ(strtoll("-9223372036854775808", &end, 10), LLONG_MIN);

    /* strtod */
    CHECK(strtod("3.25", &end) == 3.25);
    CHECK_STR(end, "");
    CHECK(strtod("-0.5", &end) == -0.5);
    CHECK(strtod("1.5e3", &end) == 1500.0);
    CHECK(strtod("2E-2", &end) == 0.02);
    CHECK(strtod("  42", &end) == 42.0);
    CHECK(strtod("inf", &end) > 1e308);
    CHECK(strtod("nope", &end) == 0.0);
    CHECK_STR(end, "nope");

    /* qsort: ints, duplicates, sorted, reversed, tiny inputs */
    int ints[] = {5, 2, 9, 2, 7, 0, -3, 5};
    qsort(ints, 8, sizeof(int), cmp_int);
    for (int i = 1; i < 8; i++)
        CHECK(ints[i - 1] <= ints[i]);
    CHECK_EQ(ints[0], -3);
    CHECK_EQ(ints[7], 9);
    int one[] = {42};
    qsort(one, 1, sizeof(int), cmp_int);
    CHECK_EQ(one[0], 42);
    qsort(one, 0, sizeof(int), cmp_int);
    int big[200];
    for (int i = 0; i < 200; i++)
        big[i] = (i * 37) % 200 - 100;
    qsort(big, 200, sizeof(int), cmp_int);
    for (int i = 1; i < 200; i++)
        CHECK(big[i - 1] <= big[i]);

    const char *words[] = {"pear", "apple", "kiwi", "apple"};
    qsort(words, 4, sizeof(char *), cmp_str);
    CHECK_STR(words[0], "apple");
    CHECK_STR(words[1], "apple");
    CHECK_STR(words[3], "pear");

    /* setenv / getenv / unsetenv / putenv */
    CHECK_EQ(setenv("AXIOM_TEST_X", "hello", 1), 0);
    CHECK_STR(getenv("AXIOM_TEST_X"), "hello");
    CHECK_EQ(setenv("AXIOM_TEST_X", "other", 0), 0);
    CHECK_STR(getenv("AXIOM_TEST_X"), "hello");   /* not overwritten */
    CHECK_EQ(setenv("AXIOM_TEST_X", "other", 1), 0);
    CHECK_STR(getenv("AXIOM_TEST_X"), "other");
    CHECK_EQ(unsetenv("AXIOM_TEST_X"), 0);
    CHECK(getenv("AXIOM_TEST_X") == NULL);
    CHECK_EQ(setenv("BAD=NAME", "v", 1), -1);
    static char putbuf[] = "AXIOM_TEST_PUT=putval";
    CHECK_EQ(putenv(putbuf), 0);
    CHECK_STR(getenv("AXIOM_TEST_PUT"), "putval");
    /* growth: many variables */
    for (int i = 0; i < 40; i++)
    {
        char nm[32], vl[32];
        snprintf(nm, sizeof(nm), "AXIOM_TEST_G%d", i);
        snprintf(vl, sizeof(vl), "v%d", i);
        CHECK_EQ(setenv(nm, vl, 1), 0);
    }
    for (int i = 0; i < 40; i++)
    {
        char nm[32], vl[32];
        snprintf(nm, sizeof(nm), "AXIOM_TEST_G%d", i);
        snprintf(vl, sizeof(vl), "v%d", i);
        CHECK_STR(getenv(nm), vl);
    }

    TEST_REPORT("libc_stdlib");
}

int main(void)
{
    return test_libc_stdlib();
}
