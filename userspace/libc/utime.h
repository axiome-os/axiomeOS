#ifndef AXIOME_UTIME_H
#define AXIOME_UTIME_H

struct utimbuf {
    long actime;
    long modtime;
};

/* times == NULL sets both times to now. Returns 0 on success, -1 on error. */
int utime(const char *path, const struct utimbuf *times);

#endif
