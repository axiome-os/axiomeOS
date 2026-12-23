/*
 * httpget.c - minimal HTTP/1.1 client over the axiomeOS socket API.
 *
 *   httpget [-o outfile] http://host[:port][/path]
 *
 * Resolves the host through the kernel DNS resolver, opens a TCP
 * connection, sends GET with "Connection: close", then parses the
 * response: status line, headers, and the body delimited by
 * Content-Length, chunked transfer-encoding, or EOF.
 */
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

/* Read one line (without CR/LF) into `line`. Returns 0, or -1 on EOF. */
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

/* Read exactly n bytes into dst. Returns bytes read (short on EOF). */
static size_t rd_exact(struct reader *r, void *dst, size_t n)
{
    char *p = (char *)dst;
    size_t done = 0;
    while (done < n)
    {
        if (rd_fill(r) != 0)
            break;
        size_t avail = r->len - r->pos;
        size_t take = n - done;
        if (take > avail)
            take = avail;
        memcpy(p + done, r->buf + r->pos, take);
        r->pos += take;
        done += take;
    }
    return done;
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

/* Copy body bytes buffered so far + until EOF. */
static long copy_rest(struct reader *r, int out)
{
    long total = 0;
    for (;;)
    {
        if (r->pos < r->len)
        {
            size_t avail = r->len - r->pos;
            if (write_all(out, r->buf + r->pos, avail) != 0)
                return -1;
            r->pos = r->len;
            total += (long)avail;
        }
        if (rd_fill(r) != 0)
            return total;
    }
}

static int parse_hex(const char *s, unsigned long *out)
{
    unsigned long v = 0;
    int digits = 0;
    while (*s && *s != ';')
    {
        int d;
        char c = *s;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else break;
        v = v * 16 + (unsigned long)d;
        s++;
        digits++;
    }
    if (!digits)
        return -1;
    *out = v;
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

int main(int argc, char **argv)
{
    const char *url = 0;
    const char *outfile = 0;
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
            outfile = argv[++i];
        else
            url = argv[i];
    }
    if (!url)
    {
        printf("usage: httpget [-o outfile] http://host[:port][/path]\n");
        return 1;
    }

    char host[64], path[256];
    int port;
    if (parse_url(url, host, sizeof(host), &port, path, sizeof(path)) != 0)
    {
        printf("httpget: bad URL '%s'\n", url);
        return 1;
    }

    unsigned int ip = 0;
    if (dns_resolve(host, &ip) != 0)
    {
        printf("httpget: cannot resolve %s\n", host);
        return 1;
    }

    int fd = sock_create(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
    {
        printf("httpget: socket_create failed\n");
        return 1;
    }
    struct sockaddr_in sa;
    sa.sin_family = AF_INET;
    sa.sin_port = (unsigned short)((port >> 8) | ((port & 0xFF) << 8));
    sa.sin_addr = ip;
    for (int i = 0; i < 8; i++) sa.sin_zero[i] = 0;

    if (sock_connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0)
    {
        printf("httpget: connect to %s:%d failed\n", host, port);
        sock_close(fd);
        return 1;
    }

    char req[512];
    req[0] = 0;
    strcat(req, "GET ");
    strcat(req, path);
    strcat(req, " HTTP/1.1\r\nHost: ");
    strcat(req, host);
    strcat(req, "\r\nConnection: close\r\nUser-Agent: axiome-httpget/1.0\r\n\r\n");
    if (sock_send(fd, req, strlen(req)) != (long)strlen(req))
    {
        printf("httpget: send failed\n");
        sock_close(fd);
        return 1;
    }

    struct reader r;
    r.fd = fd;
    r.pos = r.len = 0;

    char line[512];
    if (rd_line(&r, line, sizeof(line)) != 0 || strncmp(line, "HTTP/", 5) != 0)
    {
        printf("httpget: no HTTP response\n");
        sock_close(fd);
        return 1;
    }
    printf("%s\n", line);

    long content_length = -1;
    int chunked = 0;
    while (rd_line(&r, line, sizeof(line)) == 0 && line[0])
    {
        if (ci_prefix(line, "Content-Length:"))
            content_length = atol(line + 15);
        else if (ci_prefix(line, "Transfer-Encoding:") &&
                 strstr(line, "chunked"))
            chunked = 1;
    }

    int out = 1;
    if (outfile)
    {
        out = open(outfile, O_WRONLY | O_CREAT | O_TRUNC);
        if (out < 0)
        {
            printf("httpget: cannot create %s\n", outfile);
            sock_close(fd);
            return 1;
        }
    }

    long body = 0;
    if (chunked)
    {
        for (;;)
        {
            if (rd_line(&r, line, sizeof(line)) != 0)
                break;
            unsigned long sz;
            if (parse_hex(line, &sz) != 0 || sz == 0)
                break;
            while (sz > 0)
            {
                char tmp[512];
                size_t take = sz > sizeof(tmp) ? sizeof(tmp) : (size_t)sz;
                size_t got = rd_exact(&r, tmp, take);
                if (got == 0)
                    break;
                if (write_all(out, tmp, got) != 0)
                    break;
                body += (long)got;
                sz -= got;
            }
            rd_line(&r, line, sizeof(line));   /* trailing CRLF */
        }
    }
    else if (content_length >= 0)
    {
        char tmp[1024];
        long left = content_length;
        while (left > 0)
        {
            size_t take = (size_t)left > sizeof(tmp) ? sizeof(tmp) : (size_t)left;
            size_t got = rd_exact(&r, tmp, take);
            if (got == 0)
                break;
            if (write_all(out, tmp, got) != 0)
                break;
            body += (long)got;
            left -= (long)got;
        }
    }
    else
    {
        body = copy_rest(&r, out);
    }

    if (outfile)
        close(out);
    sock_close(fd);
    printf("httpget: %ld body bytes\n", body);
    return body >= 0 ? 0 : 1;
}
