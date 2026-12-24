/*
 * fetch.c — HTTP/1.0 client: download a URL and print or save its body.
 *
 *   fetch [-o outfile] http://host[:port][/path]
 *
 * The protocol engine is in http_client.c, included here because each
 * userspace binary is a single translation unit.
 */

#include "http_client.c"

int main(int argc, char **argv)
{
    const char *url = 0;
    const char *outfile = 0;
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
            outfile = argv[++i];
        else if (argv[i][0] == '-')
        {
            printf("usage: fetch [-o outfile] http://host[:port][/path]\n");
            return 1;
        }
        else
            url = argv[i];
    }
    if (!url)
    {
        printf("usage: fetch [-o outfile] http://host[:port][/path]\n");
        return 1;
    }
    return http_fetch(url, outfile) == 0 ? 0 : 1;
}
