/*
 * http_client.c — minimal HTTP/1.0 client shared by fetch(1) and wget(1).
 *
 *   GET <path> HTTP/1.0\r\nHost: <host>\r\n...\r\n\r\n
 *
 * HTTP/1.0 makes the server close the connection at the end of the body, so
 * the client simply reads until recv() returns 0 after splitting off the
 * headers at the first \r\n\r\n.
 */

#include "http_client.h"
#include "libc/syscall.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/stdlib.h"
#include <stddef.h>

#define HTTP_BUF 4096

struct reader {
    int fd;
    char buf[HTTP_BUF];
    size_t pos;
    size_t len;
};

static int rd_fill(struct reader *r)
{
    if (r->pos < r->len)
        return 0;
    long n = sock_recv(r->fd, r->buf, sizeof(r->buf));
    if (n <= 0)
        return -1;
    r->pos = 0;
    r->len = (size_t)n;
    return 0;
}

/* Read one line (without CR/LF) into `line`. Returns 0, or -1 on EOF/error. */
static int rd_line(struct reader *r, char *line, size_t cap)
{
    size_t n = 0;
    int got = 0;
    for (;;)
    {
        if (rd_fill(r) != 0)
            return got ? 0 : -1;
        char c = r->buf[r->pos++];
        got = 1;
        if (c == '\n')
            break;
        if (c != '\r' && n + 1 < cap)
            line[n++] = c;
    }
    line[n] = 0;
    return 0;
}

static int ci_prefix(const char *line, const char *prefix)
{
    while (*prefix)
    {
        char a = *line++, b = *prefix++;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b)
            return 0;
    }
    return 1;
}

static int parse_url(const char *url, char *host, size_t hcap, int *port,
                     char *path, size_t pcap)
{
    if (strncmp(url, "http://", 7) != 0)
        return -1;
    const char *p = url + 7;
    const char *slash = strchr(p, '/');
    size_t hlen = slash ? (size_t)(slash - p) : strlen(p);
    if (hlen == 0 || hlen >= hcap)
        return -1;
    memcpy(host, p, hlen);
    host[hlen] = 0;

    *port = 80;
    char *colon = strchr(host, ':');
    if (colon)
    {
        *colon = 0;
        *port = atoi(colon + 1);
    }
    if (slash)
    {
        strncpy(path, slash, pcap - 1);
        path[pcap - 1] = 0;
    }
    else
        strcpy(path, "/");
    return *port > 0 && *port < 65536 ? 0 : -1;
}

static long write_all(int out, const void *buf, size_t n)
{
    const char *p = (const char *)buf;
    size_t done = 0;
    while (done < n)
    {
        long w = write(out, p + done, n - done);
        if (w <= 0)
            return -1;
        done += (size_t)w;
    }
    return 0;
}

static const char *basename(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

int http_fetch(const char *url, const char *outfile)
{
    char host[128], path[256];
    int port;
    if (parse_url(url, host, sizeof(host), &port, path, sizeof(path)) != 0)
    {
        printf("fetch: bad URL '%s'\n", url);
        return -1;
    }

    unsigned int ip = 0;
    if (dns_resolve(host, &ip) != 0)
    {
        printf("fetch: cannot resolve %s\n", host);
        return -1;
    }

    int fd = sock_create(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
    {
        printf("fetch: socket_create failed\n");
        return -1;
    }
    struct sockaddr_in sa;
    sa.sin_family = AF_INET;
    sa.sin_port = (unsigned short)((port >> 8) | ((port & 0xFF) << 8));
    sa.sin_addr = ip;
    for (int i = 0; i < 8; i++) sa.sin_zero[i] = 0;

    if (sock_connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0)
    {
        printf("fetch: connect to %s:%d failed\n", host, port);
        sock_close(fd);
        return -1;
    }

    char req[512];
    snprintf(req, sizeof(req),
             "GET %s HTTP/1.0\r\n"
             "Host: %s\r\n"
             "User-Agent: axiome-fetch/1.0\r\n"
             "Connection: close\r\n"
             "\r\n",
             path, host);
    if (sock_send(fd, req, strlen(req)) != (long)strlen(req))
    {
        printf("fetch: send failed\n");
        sock_close(fd);
        return -1;
    }

    struct reader r;
    r.fd = fd;
    r.pos = r.len = 0;

    char line[512];
    if (rd_line(&r, line, sizeof(line)) != 0 || strncmp(line, "HTTP/", 5) != 0)
    {
        printf("fetch: no HTTP response\n");
        sock_close(fd);
        return -1;
    }
    printf("%s\n", line);

    while (rd_line(&r, line, sizeof(line)) == 0 && line[0])
        ;   /* skip headers */

    int out = 1;
    if (outfile)
    {
        out = open(outfile, O_WRONLY | O_CREAT | O_TRUNC);
        if (out < 0)
        {
            printf("fetch: cannot create %s\n", outfile);
            sock_close(fd);
            return -1;
        }
    }

    long body = 0;
    /* Flush body bytes already buffered by the header reader. */
    if (r.pos < r.len)
    {
        if (write_all(out, r.buf + r.pos, r.len - r.pos) != 0)
            body = -1;
        else
            body += (long)(r.len - r.pos);
        r.pos = r.len;
    }
    char tmp[1024];
    for (;;)
    {
        if (body < 0)
            break;
        long n = sock_recv(fd, tmp, sizeof(tmp));
        if (n <= 0)
            break;
        if (write_all(out, tmp, (size_t)n) != 0)
        {
            body = -1;
            break;
        }
        body += n;
    }

    if (outfile)
        close(out);
    sock_close(fd);
    if (outfile)
        printf("fetch: %ld bytes saved to %s\n", body, outfile);
    else
        printf("fetch: %ld body bytes\n", body);
    return body >= 0 ? 0 : -1;
}
