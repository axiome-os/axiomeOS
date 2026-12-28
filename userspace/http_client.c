/*
 * http_client.c — minimal HTTP/1.0 and HTTPS client shared by fetch(1) and wget(1).
 *
 *   GET <path> HTTP/1.0\r\nHost: <host>\r\n...\r\n\r\n
 *
 * HTTP/1.0 makes the server close the connection at the end of the body, so
 * the client simply reads until recv() returns 0 after splitting off the
 * headers at the first \r\n\r\n.
 *
 * HTTPS: when the URL scheme is "https://", the TCP connection is wrapped in
 * a BearSSL TLS session (userspace/libtls).  The BearSSL engine drives the
 * handshake on the first write/read; application data (the HTTP request and
 * the response) then flows over the encrypted channel.  Server certificates
 * are verified against the bundled trust anchors (userspace/libtls/axiome/
 * tls_roots.c).  Kernel clock (time()) is used for X.509 validity-date
 * checks.
 */

#include "http_client.h"
#include "libc/syscall.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/stdlib.h"
#include <stddef.h>

#include "bearssl.h"
#include "bearssl_ssl.h"
#include "bearssl_x509.h"
#include "tls_pem.h"

#define HTTP_BUF 4096

/* ---- BearSSL TLS glue (over an already-connected TCP socket) ---- */

/* Low-level read callback: pull raw TCP bytes from the underlying socket.
   Blocks until at least one byte is available or the connection closes. */
static int tls_read_cb(void *ctx, unsigned char *buf, size_t len)
{
    int fd = *(int *)ctx;
    long n = sock_recv(fd, buf, len);
    if (n <= 0)
    {
        printf("tls_read_cb: sock_recv=%ld (fatal)\n", n);
        return -1;   /* error or clean EOF: fatal for the SSL engine */
    }
    return (int)n;
}

/* Low-level write callback: push raw TCP bytes to the underlying socket.
   BearSSL expects all `len` bytes written (or -1 on error); loop until
   done because tcp_send() may report a partial send. */
static int tls_write_cb(void *ctx, const unsigned char *buf, size_t len)
{
    int fd = *(int *)ctx;
    size_t done = 0;
    while (done < len)
    {
        long w = sock_send(fd, buf + done, len - done);
        if (w <= 0)
            return -1;
        done += (size_t)w;
    }
    /* BearSSL expects the write() semantic: return the byte count. */
    return (int)done;
}

/* ---- URL parsing ---- */

static int parse_url(const char *url, char *host, size_t hcap, int *port,
                     char *path, size_t pcap, int *use_tls)
{
    const char *p;
    if (strncmp(url, "https://", 8) == 0)
    {
        *use_tls = 1;
        p = url + 8;
        *port = 443;
    }
    else
    {
        if (strncmp(url, "http://", 7) != 0)
            return -1;
        *use_tls = 0;
        p = url + 7;
        *port = 80;
    }
    const char *slash = strchr(p, '/');
    size_t hlen = slash ? (size_t)(slash - p) : strlen(p);
    if (hlen == 0 || hlen >= hcap)
        return -1;
    memcpy(host, p, hlen);
    host[hlen] = 0;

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

/* ---- buffered reader over either a raw socket or a TLS session ---- */

struct reader {
    int fd;
    int use_tls;
    /* TLS state (only meaningful when use_tls). */
    br_ssl_client_context sc;
    br_x509_minimal_context xc;
    br_sslio_context ioc;
    char buf[HTTP_BUF];
    size_t pos;
    size_t len;
};

static int rd_fill(struct reader *r)
{
    if (r->pos < r->len)
        return 0;
    long n;
    if (r->use_tls)
        n = br_sslio_read(&r->ioc, r->buf, sizeof(r->buf));
    else
        n = sock_recv(r->fd, r->buf, sizeof(r->buf));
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

int http_fetch(const char *url, const char *outfile)
{
    char host[128], path[256];
    int port, use_tls;
    if (parse_url(url, host, sizeof(host), &port, path, sizeof(path), &use_tls) != 0)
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

    struct reader r;
    memset(&r, 0, sizeof(r));
    r.fd = fd;
    r.use_tls = use_tls;
    r.pos = r.len = 0;

    if (use_tls)
    {
        /* BearSSL I/O buffer. */
        unsigned char tls_iobuf[BR_SSL_BUFSIZE_BIDI];
        /* Load Mozilla's CA bundle from disk and build trust anchors. */
        static br_x509_trust_anchor *g_tas;
        static size_t g_tas_num;
        static int g_tas_done;
        if (!g_tas_done)
        {
            g_tas = tls_get_trust_anchors("/System/Certificates/cacert.pem",
                                          &g_tas_num);
            g_tas_done = 1;
        }
        if (g_tas && g_tas_num > 0)
        {
            br_ssl_client_init_full(&r.sc, &r.xc,
                                    g_tas, g_tas_num);
        }
        else
        {
            /* No trust anchors: fail closed. */
            printf("fetch: no TLS trust anchors available\n");
            sock_close(fd);
            return -1;
        }
        br_ssl_engine_set_buffer(&r.sc.eng, tls_iobuf, sizeof(tls_iobuf), 1);
        if (!br_ssl_client_reset(&r.sc, host, 0))
        {
            printf("fetch: br_ssl_client_reset failed\n");
            sock_close(fd);
            return -1;
        }
        br_sslio_init(&r.ioc, &r.sc.eng,
                      tls_read_cb, &r.fd,
                      tls_write_cb, &r.fd);
    }

    char req[512];
    snprintf(req, sizeof(req),
             "GET %s HTTP/1.0\r\n"
             "Host: %s\r\n"
             "User-Agent: axiome-fetch/1.0\r\n"
             "Connection: close\r\n"
             "\r\n",
             path, host);

    if (use_tls)
    {
        /* The first write_all performs the TLS handshake, then injects
           the HTTP request as application data. */
        if (br_sslio_write_all(&r.ioc, req, strlen(req)) < 0)
        {
            int err = br_ssl_engine_last_error(&r.sc.eng);
            printf("fetch: TLS handshake/request failed (ssl error %d)\n", err);
            br_sslio_close(&r.ioc);
            sock_close(fd);
            return -1;
        }
        if (br_sslio_flush(&r.ioc) < 0)
        {
            printf("fetch: TLS flush failed\n");
            br_sslio_close(&r.ioc);
            sock_close(fd);
            return -1;
        }
    }
    else
    {
        if (sock_send(fd, req, strlen(req)) != (long)strlen(req))
        {
            printf("fetch: send failed\n");
            sock_close(fd);
            return -1;
        }
    }

    char line[512];
    if (rd_line(&r, line, sizeof(line)) != 0 || strncmp(line, "HTTP/", 5) != 0)
    {
        printf("fetch: no HTTP response\n");
        if (use_tls)
            br_sslio_close(&r.ioc);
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
            if (use_tls)
                br_sslio_close(&r.ioc);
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
        long n;
        if (use_tls)
            n = br_sslio_read(&r.ioc, tmp, sizeof(tmp));
        else
            n = sock_recv(fd, tmp, sizeof(tmp));
        if (n <= 0)
            break;
        if (write_all(out, tmp, (size_t)n) != 0)
        {
            body = -1;
            break;
        }
        body += n;
    }

    /*
     * The server already closed the TCP connection (we detected EOF in the
     * read loop above), so a TLS close_notify exchange would block waiting
     * for a peer that will not respond.  Just close the socket; there is no
     * application state left to protect.
     */
    if (outfile)
        close(out);
    sock_close(fd);
    if (outfile)
        printf("fetch: %ld bytes saved to %s\n", body, outfile);
    else
        printf("fetch: %ld body bytes\n", body);
    return body >= 0 ? 0 : -1;
}
