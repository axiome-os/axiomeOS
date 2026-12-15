#ifndef AXIOME_GETOPT_H
#define AXIOME_GETOPT_H

/* getopt_long: GNU-style option parsing shared by the unix utilities.
   Non-option arguments are permuted to the end of argv (so options may
   appear after operands, like GNU tools); after getopt returns -1,
   argv[optind..argc-1] are the operands. "--" ends option parsing.
   Reset by setting optind = 0 before the first call of a new parse. */

extern char *optarg;
extern int optind;
extern int opterr;
extern int optopt;

#define no_argument       0
#define required_argument 1
#define optional_argument 2

struct option {
    const char *name;
    int has_arg;
    int *flag;
    int val;
};

int getopt(int argc, char *const argv[], const char *optstring);
int getopt_long(int argc, char *const argv[], const char *optstring,
                const struct option *longopts, int *longindex);

#endif
