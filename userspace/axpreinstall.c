/* axpreinstall - preconfiguration environment userspace program.
 *
 * Installs the .aximage (a tar archive) found at
 * /images/axiomeOS.aximage: every tar member under the "system/"
 * container is extracted into the current root filesystem, then
 * the source disk is copied to the target drive (default
 * /dev/ide1). Members under "boot/", "metadata/" and
 * "manifest.json" belong to the image metadata and are skipped.
 */
#include <stdio.h>
#include <string.h>
#include "syscall.h"

#define TAR_BLOCK   512
#define TAR_NAME_MAX 100
#define IO_BUF      512

/* Is this tar member outside the root filesystem? */
static int tar_skip_entry(const char *name)
{
    if (strcmp(name, "boot") == 0)
        return 1;
    if (strncmp(name, "boot/", 5) == 0)
        return 1;
    if (strcmp(name, "metadata") == 0)
        return 1;
    if (strncmp(name, "metadata/", 9) == 0)
        return 1;
    if (strcmp(name, "manifest.json") == 0)
        return 1;
    if (strcmp(name, "system") == 0)
        return 1;
    return 0;
}

/* Map a tar member name to its root path (strip the "system/"
 * container prefix). Returns 0 when the entry is skipped. */
static int tar_dest(const char *name, char *out, size_t outsz)
{
    if (tar_skip_entry(name))
        return 0;
    if (strncmp(name, "system/", 7) != 0)
        return 0;
    size_t len = strlen(name) - 7;
    if (len >= outsz)
        len = outsz - 1;
    memcpy(out, name + 7, len);
    out[len] = 0;
    /* Directory members carry a trailing slash. */
    while (len > 0 && out[len - 1] == '/')
        out[--len] = 0;
    return 1;
}

/* Parse an octal tar header field. */
static unsigned long tar_octal(const char *p, size_t n)
{
    unsigned long v = 0;
    for (size_t i = 0; i < n; i++) {
        char c = p[i];
        if (c < '0' || c > '7')
            break;
        v = v * 8 + (unsigned long)(c - '0');
    }
    return v;
}

/* Tar file data is padded to a 512-byte block boundary. */
static unsigned long tar_padded(unsigned long size)
{
    return (size + 511) & ~511UL;
}

static int read_full(int fd, void *buf, size_t len)
{
    char *p = (char *)buf;
    size_t got = 0;
    while (got < len) {
        long n = read(fd, p + got, len - got);
        if (n <= 0)
            return -1;
        got += (size_t)n;
    }
    return 0;
}

/* Create path and any missing parent directories. */
static void mkdir_parents(const char *path)
{
    char buf[512];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(buf))
        return;
    memcpy(buf, path, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (buf[i] == '/') {
            buf[i] = 0;
            mkdir(buf, 0755);
            buf[i] = '/';
        }
    }
}

/* Skip count bytes from the tar stream. */
static void skip_bytes(int t, unsigned long count)
{
    char buf[IO_BUF];
    while (count > 0) {
        size_t want = count > sizeof(buf) ? sizeof(buf) : (size_t)count;
        long n = read(t, buf, want);
        if (n <= 0)
            break;
        count -= (unsigned long)n;
    }
}

/* Extract the .aximage (tar) into the current root filesystem. */
static int install_image(void)
{
    int t = open("/images/axiomeOS.aximage", O_RDONLY);
    if (t < 0) {
        printf("axpreinstall: cannot open images/axiomeOS.aximage\n");
        return -1;
    }
    char hdr[TAR_BLOCK];
    char buf[32768];
    int rc = 0;
    for (;;) {
        if (read_full(t, hdr, TAR_BLOCK) != 0)
            break;
        int zero = 1;
        for (int i = 0; i < TAR_BLOCK; i++) {
            if (hdr[i] != 0) {
                zero = 0;
                break;
            }
        }
        if (zero)
            break;
        char name[128];
        size_t nl = 0;
        while (nl < TAR_NAME_MAX && hdr[nl] != 0 && nl + 1 < sizeof(name)) {
            name[nl] = hdr[nl];
            nl++;
        }
        name[nl] = 0;
        unsigned long size = tar_octal(hdr + 124, 12);
        char type = hdr[156];
        unsigned long mode = tar_octal(hdr + 100, 8);
        if (tar_skip_entry(name)) {
            skip_bytes(t, tar_padded(size));
            continue;
        }
        char dest[512];
        if (!tar_dest(name, dest, sizeof(dest)))
            continue;
        if (type == '5') {
            mkdir_parents(dest);
            mkdir(dest, 0755);
        } else if (type == '0' || type == 0) {
            mkdir_parents(dest);
            int d = open(dest, O_CREAT | O_WRONLY);
            if (d < 0) {
                printf("axpreinstall: cannot create %s\n", dest);
                rc = -1;
                continue;
            }
            unsigned long left = size;
            while (left > 0) {
                size_t want = left > sizeof(buf) ? sizeof(buf) : (size_t)left;
                long n = read(t, buf, want);
                if (n <= 0)
                    break;
                long w = write(d, buf, n);
                if (w != n) {
                    rc = -1;
                    break;
                }
                left -= (unsigned long)n;
            }
            close(d);
            skip_bytes(t, tar_padded(size) - size);
            if (chmod(dest, (int)mode) != 0)
                rc = -1;
        }
    }
    close(t);
    return rc;
}

/* Copy the whole source disk (the one backing /dev/ide0) to the
 * target drive. Both block devices are addressed through their
 * /dev/ideN nodes; reads and writes advance the file offsets. */
static int copy_disk(const char *target)
{
    int src = open("/dev/ide0", O_RDONLY);
    if (src < 0) {
        printf("axpreinstall: cannot open /dev/ide0\n");
        return -1;
    }
    int tgt = open(target, O_WRONLY);
    if (tgt < 0) {
        printf("axpreinstall: cannot open target %s (is it attached?)\n",
               target);
        close(src);
        return -1;
    }
    char buf[32768];
    unsigned long total = 0;
    for (;;) {
        long n = read(src, buf, sizeof(buf));
        if (n <= 0)
            break;
        long w = write(tgt, buf, n);
        if (w != n) {
            printf("axpreinstall: short write to %s\n", target);
            break;
        }
        total += (unsigned long)n;
    }
    printf("axpreinstall: copied %lu bytes to %s\n", total, target);
    close(src);
    close(tgt);
    return 0;
}

int main(int argc, char **argv)
{
    printf("axpreinstall: preconfiguration environment\n");
    const char *target = "/dev/ide1";
    if (argc > 1)
        target = argv[1];
    if (install_image() == 0)
        printf("axpreinstall: image installed\n");
    if (copy_disk(target) == 0)
        printf("axpreinstall: disk copied to %s\n", target);
    /* Stay resident like a real init. */
    for (;;)
        sys_yield();
    return 0;
}
