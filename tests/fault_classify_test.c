#include <stdio.h>
#include <stdlib.h>
#include "bugcheck/fault_classify.h"

static void expect(const char *what, struct fault_decision d,
                   enum fault_action a, int sig)
{
    if (d.action != a || (a == FAULT_SIGNAL && d.signal != sig)) {
        fprintf(stderr, "FAIL %s: action=%d signal=%d (want %d/%d)\n", what,
                d.action, d.signal, a, sig);
        exit(1);
    }
}

int main(void)
{
    /* #NM always resumes. */
    expect("nm user", fault_classify(7, 1, 0, 1), FAULT_RETURN, 0);
    expect("nm kernel", fault_classify(7, 0, 0, 1), FAULT_RETURN, 0);
    /* Demand stack growth only for in-range user faults with a thread. */
    expect("pf grow", fault_classify(14, 1, 1, 1), FAULT_GROW_STACK, 0);
    expect("pf user out", fault_classify(14, 1, 0, 1), FAULT_SIGNAL, SIGSEGV);
    expect("pf kernel", fault_classify(14, 0, 1, 1), FAULT_BUGCHECK, 0);
    expect("pf user no thread", fault_classify(14, 1, 1, 0), FAULT_BUGCHECK, 0);
    /* User signal mapping. */
    expect("de user", fault_classify(0, 1, 0, 1), FAULT_SIGNAL, SIGFPE);
    expect("ud user", fault_classify(6, 1, 0, 1), FAULT_SIGNAL, SIGILL);
    expect("gp user", fault_classify(13, 1, 0, 1), FAULT_SIGNAL, SIGSEGV);
    expect("ac user", fault_classify(17, 1, 0, 1), FAULT_SIGNAL, SIGBUS);
    expect("bp user", fault_classify(3, 1, 0, 1), FAULT_SIGNAL, SIGTRAP);
    /* System exceptions bugcheck even from ring 3. */
    expect("nmi user", fault_classify(2, 1, 0, 1), FAULT_BUGCHECK, 0);
    expect("df user", fault_classify(8, 1, 0, 1), FAULT_BUGCHECK, 0);
    expect("mc user", fault_classify(18, 1, 0, 1), FAULT_BUGCHECK, 0);
    /* Everything kernel-mode bugchecks. */
    expect("ud kernel", fault_classify(6, 0, 0, 1), FAULT_BUGCHECK, 0);
    expect("gp kernel", fault_classify(13, 0, 0, 1), FAULT_BUGCHECK, 0);
    printf("fault_classify_test: ok\n");
    return 0;
}
