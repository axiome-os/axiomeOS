/*
 * wget.c — HTTP/1.0 and HTTPS client that stores the downloaded body in a file.
 *
 *   wget [--insecure] http://host[:port][/path]
 *   wget [--insecure] https://host[:port][/path]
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

    /* Skip the scheme (http:// or https://). */
    const char *after_scheme = strstr(url, "://");
    if (after_scheme)
        after_scheme += 3;
    else
        after_scheme = url;

    const char *path = strchr(after_scheme, '/');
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
