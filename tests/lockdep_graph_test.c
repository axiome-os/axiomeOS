#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lockdep_graph.h"

int main(void)
{
    uint64_t edges[8];
    memset(edges, 0, sizeof(edges));

    /* Empty graph: no cycles. */
    if (lockdep_would_cycle(edges, 8, 0, 1)) { fprintf(stderr, "FAIL empty\n"); return 1; }
    if (lockdep_would_cycle(edges, 8, 3, 3) == 0) { fprintf(stderr, "FAIL self\n"); return 1; }

    /* Chain 0->1->2 : adding 2->0 cycles, 2->1 cycles, 0->2 does not. */
    edges[0] |= 1ULL << 1;
    edges[1] |= 1ULL << 2;
    if (!lockdep_would_cycle(edges, 8, 2, 0)) { fprintf(stderr, "FAIL 2->0\n"); return 1; }
    if (!lockdep_would_cycle(edges, 8, 2, 1)) { fprintf(stderr, "FAIL 2->1\n"); return 1; }
    if (lockdep_would_cycle(edges, 8, 0, 2)) { fprintf(stderr, "FAIL 0->2 false positive\n"); return 1; }

    /* Diamond 3->4, 3->5, 4->6, 5->6: adding 6->3 cycles. */
    edges[3] |= (1ULL << 4) | (1ULL << 5);
    edges[4] |= 1ULL << 6;
    edges[5] |= 1ULL << 6;
    if (!lockdep_would_cycle(edges, 8, 6, 3)) { fprintf(stderr, "FAIL 6->3\n"); return 1; }
    if (lockdep_would_cycle(edges, 8, 6, 7)) { fprintf(stderr, "FAIL 6->7 false positive\n"); return 1; }

    /* Out of range is safe. */
    if (lockdep_would_cycle(edges, 8, -1, 0) || lockdep_would_cycle(edges, 8, 0, 99)) {
        fprintf(stderr, "FAIL range\n");
        return 1;
    }
    printf("lockdep_graph_test: ok\n");
    return 0;
}
