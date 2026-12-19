/* aximage - build and verify axiomeOS .aximage files.
 *
 * Usage:
 *   aximage build --root DIR --output PATH
 *   aximage verify IMAGE
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "deploylib.h"

static void usage(void)
{
    printf("usage: aximage build --root DIR --output PATH\n"
           "       aximage verify IMAGE\n");
}

int main(int argc, char **argv)
{
    if (argc < 2) { usage(); return 1; }
    if (strcmp(argv[1], "build") == 0) {
        const char *root = NULL;
        const char *out = NULL;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) root = argv[++i];
            else if (strcmp(argv[i], "--output") == 0 && i + 1 < argc) out = argv[++i];
        }
        if (!root || !out) { usage(); return 1; }
        if (dl_build_image(root, out) != 0) {
            fprintf(stderr, "aximage: build failed for %s\n", root);
            return 1;
        }
        printf("aximage: wrote %s\n", out);
        return 0;
    }
    if (strcmp(argv[1], "verify") == 0) {
        if (argc < 3) { usage(); return 1; }
        if (dl_verify_image(argv[2], NULL) != 0) {
            fprintf(stderr, "aximage: %s is not a valid image\n", argv[2]);
            return 1;
        }
        printf("aximage: %s is a valid image\n", argv[2]);
        return 0;
    }
    usage();
    return 1;
}
