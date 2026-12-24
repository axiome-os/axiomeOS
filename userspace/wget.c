/*
 * wget.c — HTTP/1.0 client that stores the downloaded body in a file.
 *
 *   wget http://host[:port][/path]
 *
 * The file name is taken from the URL path (default "index.html").
 * The protocol engine is in http_client.c, included here because each
 * userspace binary is a single translation unit.
 */

#include "http_client.c"

int main(int argc, char **argv)
{
    const char *url = 0;
    for (int i = 1; i < argc; i++)
    {
        if (argv[i][0] == '-')
        {
            printf("usage: wget http://host[:port][/path]\n");
            return 1;
        }
        url = argv[i];
    }
    if (!url)
    {
        printf("usage: wget http://host[:port][/path]\n");
        return 1;
    }

    const char *path = strchr(url + 7, '/');   /* skip "http://" */
    if (!path)
        path = "/";
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    if (name[0] == 0 || strchr(name, '?'))
        name = "index.html";

    char outfile[256];
    snprintf(outfile, sizeof(outfile), "%s", name);

    return http_fetch(url, outfile) == 0 ? 0 : 1;
}
