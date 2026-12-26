#include "stdlib.h"
#include "errno.h"
#include "syscall.h"
#include "string.h"
#include <stddef.h>

#define HEAP_SIZE (4UL * 1024 * 1024)
static unsigned char heap[HEAP_SIZE];
static int heap_init = 0;

/* Large allocations (>= MMAP_THRESHOLD) come from anonymous mmap
   instead of the fixed 4 MiB static heap: tools that read whole
   files (e.g. axdeploy reading an 8.8 MiB installer image) cannot
   be served by the heap at all. The kernel mmap ABI takes an
   explicit target address; a bump allocator over a VA region well
   above the ELF load area hands out disjoint ranges. (The region
   must sit above every possible image/heap address: the loader
   slides images to 0x18000000000, so a base below that would make
   heap pointers look like mmap pointers to free()/realloc().)
   Freed ranges are unmapped but the bump never rewinds, so VA is
   spent monotonically while physical frames are always returned.
   The first page of each allocation stores the total mapped
   length for free()/realloc(). */
#define MMAP_PAGE_SIZE 4096UL
#define MMAP_THRESHOLD (32UL * 1024)
#define MMAP_BASE 0x20000000000ULL
static uint64_t s_mmap_bump;

static void *malloc_mmap(size_t n)
{
    if (n > (size_t)-1 - 2 * MMAP_PAGE_SIZE) {
        errno = ENOMEM;
        return NULL;
    }
    size_t total = (n + MMAP_PAGE_SIZE + (MMAP_PAGE_SIZE - 1)) &
                   ~(MMAP_PAGE_SIZE - 1);
    if (!s_mmap_bump)
        s_mmap_bump = MMAP_BASE;
    uint64_t addr = s_mmap_bump;
    void *r = mmap(-1, 0, addr, total, 0, 0);
    if (r != (void *)addr) {
        errno = ENOMEM;
        return NULL;
    }
    *(size_t *)addr = total;
    s_mmap_bump = addr + total;
    return (void *)(addr + MMAP_PAGE_SIZE);
}

static int is_mmap_ptr(const void *p)
{
    /* Only pointers this allocator handed out: inside the bump
       range (heap/image pointers live below MMAP_BASE). */
    uintptr_t up = (uintptr_t)p;
    return up >= MMAP_BASE && up < (uintptr_t)s_mmap_bump;
}

char **environ;

/* Set by crt0 from the initial stack's envp vector before main() runs.
   Lives in libc (not the executable) so the executable has no copy
   relocation against this data symbol across the .sl boundary. */
void __axiome_set_environ(char **envp)
{
    environ = envp;
}

/* Simple free-list allocator with block headers */
typedef struct block {
    uint32_t magic;     /* BLOCK_MAGIC while this is a live header */
    size_t size;        /* Size of user data (excluding header) */
    int free;           /* 1 if free, 0 if allocated */
    struct block *next; /* Next block in list */
} block_t;

#define BLOCK_MAGIC 0xB10C4B11u

#define BLOCK_SIZE sizeof(block_t)
#define ALIGN16(x) (((x) + 15UL) & ~15UL)

static block_t *free_list = NULL;

static void init_heap(void)
{
    if (heap_init)
        return;
    free_list = (block_t *)heap;
    free_list->magic = BLOCK_MAGIC;
    free_list->size = HEAP_SIZE - BLOCK_SIZE;
    free_list->free = 1;
    free_list->next = NULL;
    heap_init = 1;
}

static void split_block(block_t *block, size_t size)
{
    if (block->size >= size + BLOCK_SIZE + 16)
    {
        block_t *new_block = (block_t *)((char *)block + BLOCK_SIZE + size);
        new_block->magic = BLOCK_MAGIC;
        new_block->size = block->size - size - BLOCK_SIZE;
        new_block->free = 1;
        new_block->next = block->next;
        block->size = size;
        block->next = new_block;
    }
}

static void merge_free_blocks(void)
{
    block_t *curr = free_list;
    while (curr && curr->next)
    {
        if (curr->free && curr->next->free)
        {
            curr->size += BLOCK_SIZE + curr->next->size;
            curr->next = curr->next->next;
        }
        else
        {
            curr = curr->next;
        }
    }
}

void *malloc(size_t n)
{
    if (n == 0)
        return NULL;
    /* Large requests bypass the fixed heap via mmap (see above). */
    if (n >= MMAP_THRESHOLD)
        return malloc_mmap(n);
    /* Bound before ALIGN16: n near SIZE_MAX wrapped the alignment
       to a tiny allocation that callers then overflowed. */
    if (n > HEAP_SIZE)
    {
        errno = ENOMEM;
        return NULL;
    }
    
    if (!heap_init)
        init_heap();
    
    size_t size = ALIGN16(n);
    block_t *curr = free_list;
    
    while (curr)
    {
        if (curr->free && curr->size >= size)
        {
            split_block(curr, size);
            curr->free = 0;
            return (void *)((char *)curr + BLOCK_SIZE);
        }
        curr = curr->next;
    }
    
    errno = ENOMEM;
    return NULL;
}

void free(void *p)
{
    if (!p)
        return;

    /* Validate before trusting the header: foreign/interior pointers
       and double-frees used to corrupt the free list (a double-free
       could manufacture overlapping free blocks via merge). */
    uintptr_t up = (uintptr_t)p;
    if (is_mmap_ptr(p)) {
        /* Large mmap allocation: the length word sits one page
           below the returned pointer. Validate it before trusting
           it for the unmap length. */
        uintptr_t base = up - MMAP_PAGE_SIZE;
        size_t total = *(size_t *)base;
        if (total && (total % MMAP_PAGE_SIZE) == 0 &&
            base + total <= (uintptr_t)s_mmap_bump)
            munmap((uint64_t)base, total);
        return;
    }
    if (up < (uintptr_t)(heap + BLOCK_SIZE) ||
        up >= (uintptr_t)(heap + HEAP_SIZE))
        return;
    block_t *block = (block_t *)((char *)p - BLOCK_SIZE);
    if (block->magic != BLOCK_MAGIC || block->free)
        return;
    block->free = 1;
    merge_free_blocks();
}

void *calloc(size_t nmemb, size_t size)
{
    if (nmemb == 0 || size == 0)
        return NULL;
    
    /* Check for overflow */
    if (nmemb > (size_t)-1 / size)
    {
        errno = ENOMEM;
        return NULL;
    }
    
    size_t total = nmemb * size;
    void *p = malloc(total);
    if (p)
        memset(p, 0, total);
    return p;
}

void *realloc(void *ptr, size_t size)
{
    if (!ptr)
        return malloc(size);
    
    if (size == 0)
    {
        free(ptr);
        return NULL;
    }

    if (is_mmap_ptr(ptr)) {
        size_t old_size = *(size_t *)((char *)ptr - MMAP_PAGE_SIZE) -
                          MMAP_PAGE_SIZE;
        if (old_size >= size)
            return ptr;
        void *new_ptr = malloc(size);
        if (!new_ptr)
            return NULL;
        memcpy(new_ptr, ptr, old_size < size ? old_size : size);
        free(ptr);
        return new_ptr;
    }

    block_t *block = (block_t *)((char *)ptr - BLOCK_SIZE);
    
    /* If the block is already large enough, return it */
    if (block->size >= size)
        return ptr;
    
    /* Allocate new block and copy data */
    void *new_ptr = malloc(size);
    if (!new_ptr)
        return NULL;
    
    memcpy(new_ptr, ptr, block->size < size ? block->size : size);
    free(ptr);
    return new_ptr;
}

int atoi(const char *s)
{
    int neg = 0;
    int v = 0;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
        s++;
    if (*s == '-')
    {
        neg = 1;
        s++;
    }
    else if (*s == '+')
    {
        s++;
    }
    while (*s >= '0' && *s <= '9')
    {
        v = v * 10 + (*s - '0');
        s++;
    }
    return neg ? -v : v;
}

long atol(const char *s)
{
    int neg = 0;
    long v = 0;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
        s++;
    if (*s == '-')
    {
        neg = 1;
        s++;
    }
    else if (*s == '+')
    {
        s++;
    }
    while (*s >= '0' && *s <= '9')
    {
        v = v * 10 + (*s - '0');
        s++;
    }
    return neg ? -v : v;
}

static int str_digit_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return -1;
}

/* Shared strto* core: returns the magnitude, sets *neg_out / endptr.
   Handles sign, 0x/0 prefixes for base 0, and overflow saturation. */
static unsigned long long strtoull_core(const char *nptr, char **endptr,
                                        int base, int *neg_out)
{
    const char *s = nptr;
    int neg = 0;
    *neg_out = 0;
    if (!s)
    {
        if (endptr) *endptr = (char *)nptr;
        return 0;
    }
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' ||
           *s == '\v' || *s == '\f')
        s++;
    if (*s == '-')
    {
        neg = 1;
        s++;
    }
    else if (*s == '+')
    {
        s++;
    }
    if (base == 0)
    {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X') &&
            str_digit_val(s[2]) >= 0 && str_digit_val(s[2]) < 16)
            base = 16;
        else if (s[0] == '0')
            base = 8;
        else
            base = 10;
    }
    if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X') &&
        str_digit_val(s[2]) >= 0 && str_digit_val(s[2]) < 16)
        s += 2;
    if (base < 2 || base > 36)
    {
        errno = EINVAL;
        if (endptr) *endptr = (char *)nptr;
        return 0;
    }
    const char *start = s;
    unsigned long long v = 0;
    int overflow = 0;
    for (;;)
    {
        int d = str_digit_val(*s);
        if (d < 0 || d >= base)
            break;
        if (!overflow)
        {
            if (v > (~0ULL - (unsigned long long)d) / (unsigned long long)base)
                overflow = 1;
            else
                v = v * (unsigned long long)base + (unsigned long long)d;
        }
        s++;
    }
    if (s == start)
    {
        if (endptr) *endptr = (char *)nptr;
        return 0;
    }
    if (overflow)
    {
        errno = ERANGE;
        v = ~0ULL;
    }
    *neg_out = neg;
    if (endptr) *endptr = (char *)s;
    return v;
}

long strtol(const char *nptr, char **endptr, int base)
{
    int neg = 0;
    errno = 0;
    unsigned long long mag = strtoull_core(nptr, endptr, base, &neg);
    const unsigned long long lmax = 0x7fffffffffffffffULL;
    if (errno == ERANGE)
        return neg ? (-(long)lmax - 1) : (long)lmax;
    if (!neg)
        return mag > lmax ? (long)lmax : (long)mag;
    if (mag > lmax + 1ULL)
        return -(long)lmax - 1;
    return (long)(0ULL - mag);
}

long long strtoll(const char *nptr, char **endptr, int base)
{
    int neg = 0;
    errno = 0;
    unsigned long long mag = strtoull_core(nptr, endptr, base, &neg);
    const unsigned long long lmax = 0x7fffffffffffffffULL;
    if (errno == ERANGE)
        return neg ? (-(long long)lmax - 1) : (long long)lmax;
    if (!neg)
        return mag > lmax ? (long long)lmax : (long long)mag;
    if (mag > lmax + 1ULL)
        return -(long long)lmax - 1;
    return (long long)(0ULL - mag);
}

unsigned long strtoul(const char *nptr, char **endptr, int base)
{
    int neg = 0;
    errno = 0;
    unsigned long long mag = strtoull_core(nptr, endptr, base, &neg);
    unsigned long v = (unsigned long)mag;
    if (neg && errno != ERANGE)
        v = 0UL - v;
    return v;
}

unsigned long long strtoull(const char *nptr, char **endptr, int base)
{
    int neg = 0;
    errno = 0;
    unsigned long long mag = strtoull_core(nptr, endptr, base, &neg);
    if (neg && errno != ERANGE)
        mag = 0ULL - mag;
    return mag;
}

double strtod(const char *nptr, char **endptr)
{
    const char *s = nptr;
    int neg = 0;
    double v = 0.0;
    if (!s)
    {
        if (endptr) *endptr = (char *)nptr;
        return 0.0;
    }
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' ||
           *s == '\v' || *s == '\f')
        s++;
    if (*s == '-')
    {
        neg = 1;
        s++;
    }
    else if (*s == '+')
        s++;
    /* inf / nan (case-insensitive prefixes) */
    {
        const char *w = s;
        int is_inf = 1;
        const char *pat = "inf";
        for (int i = 0; i < 3; i++)
        {
            char c = w[i];
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            if (c != pat[i]) { is_inf = 0; break; }
        }
        if (is_inf)
        {
            if (endptr) *endptr = (char *)(s + 3);
            /* our own "infinity": exponent bits all ones, low bits zero */
            union { unsigned long long u; double d; } cvt;
            cvt.u = 0x7ff0000000000000ULL;
            return neg ? -cvt.d : cvt.d;
        }
        int is_nan = 1;
        pat = "nan";
        for (int i = 0; i < 3; i++)
        {
            char c = w[i];
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            if (c != pat[i]) { is_nan = 0; break; }
        }
        if (is_nan)
        {
            if (endptr) *endptr = (char *)(s + 3);
            union { unsigned long long u; double d; } cvt;
            cvt.u = 0x7ff8000000000000ULL;
            return neg ? -cvt.d : cvt.d;
        }
    }
    int any = 0;
    while (*s >= '0' && *s <= '9')
    {
        v = v * 10.0 + (double)(*s - '0');
        s++;
        any = 1;
    }
    if (*s == '.')
    {
        s++;
        double scale = 0.1;
        while (*s >= '0' && *s <= '9')
        {
            v += (double)(*s - '0') * scale;
            scale *= 0.1;
            s++;
            any = 1;
        }
    }
    if (!any)
    {
        if (endptr) *endptr = (char *)nptr;
        return 0.0;
    }
    long exp10 = 0;
    if (*s == 'e' || *s == 'E')
    {
        const char *es = s + 1;
        int eneg = 0;
        if (*es == '-')
        {
            eneg = 1;
            es++;
        }
        else if (*es == '+')
            es++;
        if (*es >= '0' && *es <= '9')
        {
            long e = 0;
            while (*es >= '0' && *es <= '9')
            {
                e = e * 10 + (*es - '0');
                if (e > 10000) e = 10000;
                es++;
            }
            exp10 = eneg ? -e : e;
            s = es;
        }
    }
    while (exp10 > 0)
    {
        v *= 10.0;
        exp10--;
    }
    while (exp10 < 0)
    {
        v /= 10.0;
        exp10++;
    }
    if (endptr) *endptr = (char *)s;
    return neg ? -v : v;
}

/* In-place quicksort (median-of-three pivot, insertion sort for tiny
   runs). Not stable; comparator follows stdlib conventions. */
static void qs_swap(char *a, char *b, size_t size)
{
    for (size_t i = 0; i < size; i++)
    {
        char tmp = a[i];
        a[i] = b[i];
        b[i] = tmp;
    }
}

static void qs_rec(char *base, size_t n, size_t size,
                   int (*compar)(const void *, const void *))
{
    while (n > 12)
    {
        char *lo = base;
        char *hi = base + (n - 1) * size;
        char *mid = base + (n / 2) * size;
        if (compar(lo, mid) > 0) qs_swap(lo, mid, size);
        if (compar(lo, hi) > 0) qs_swap(lo, hi, size);
        if (compar(mid, hi) > 0) qs_swap(mid, hi, size);
        /* Lomuto partition: move median to hi as pivot, then sweep. */
        qs_swap(mid, hi, size);
        char *pivot = hi;
        char *i = lo;
        for (char *j = lo; j < hi; j += size)
        {
            if (compar(j, pivot) < 0)
            {
                if (i != j)
                    qs_swap(i, j, size);
                i += size;
            }
        }
        if (i != hi)
            qs_swap(i, hi, size);
        size_t left_n = (size_t)(i - lo) / size;
        size_t right_off = left_n + 1;
        /* recurse on the smaller side, iterate on the larger */
        if (left_n < n - right_off)
        {
            if (left_n > 1)
                qs_rec(lo, left_n, size, compar);
            base = lo + right_off * size;
            n = n - right_off;
        }
        else
        {
            if (n - right_off > 1)
                qs_rec(lo + right_off * size, n - right_off, size, compar);
            n = left_n;
        }
    }
    /* insertion sort tail */
    for (size_t i = 1; i < n; i++)
        for (size_t j = i; j > 0 && compar(base + (j - 1) * size,
                                          base + j * size) > 0; j--)
            qs_swap(base + (j - 1) * size, base + j * size, size);
}

void qsort(void *base, size_t nmemb, size_t size,
           int (*compar)(const void *, const void *))
{
    if (!base || nmemb < 2 || size == 0 || !compar)
        return;
    qs_rec((char *)base, nmemb, size, compar);
}

void abort(void)
{
    ax_syscall6(SYS_EXIT, 134, 0, 0, 0, 0, 0);
    for (;;)
        __asm__ volatile ("hlt");
}

extern void ax_stdio_flush_all(void) __attribute__((weak));
void exit(int status)
{
    if (ax_stdio_flush_all)
        ax_stdio_flush_all();
    ax_syscall6(SYS_EXIT, status, 0, 0, 0, 0, 0);
    for (;;)
        __asm__ volatile ("hlt");
}

char *getenv(const char *name)
{
    if (!name || !*name || !environ)
        return 0;
    size_t namelen = 0;
    while (name[namelen]) namelen++;
    for (char **p = environ; *p; p++)
    {
        const char *e = *p;
        size_t i = 0;
        while (i < namelen && e[i] == name[i]) i++;
        if (i == namelen && e[i] == '=')
            return (char *)(e + i + 1);
    }
    return 0;
}

/* Environment mutation: the initial environ vector points at the kernel
   stack and is not ours to grow, so the first mutating call copies the
   pointer array (strings stay shared until replaced). */
static int s_env_owned = 0;
static size_t s_env_cap = 0;

static int env_ensure_owned(void)
{
    if (s_env_owned)
        return 0;
    size_t count = 0;
    if (environ)
        while (environ[count]) count++;
    size_t cap = count + 16;
    char **copy = (char **)malloc(cap * sizeof(char *));
    if (!copy)
    {
        errno = ENOMEM;
        return -1;
    }
    for (size_t i = 0; i < count; i++)
        copy[i] = environ[i];
    copy[count] = 0;
    environ = copy;
    s_env_cap = cap;
    s_env_owned = 1;
    return 0;
}

static int env_find_index(const char *name, size_t namelen, size_t *count_out)
{
    size_t count = 0;
    if (!environ)
    {
        if (count_out) *count_out = 0;
        return -1;
    }
    for (char **p = environ; *p; p++, count++)
    {
        const char *e = *p;
        size_t i = 0;
        while (i < namelen && e[i] && e[i] == name[i]) i++;
        if (i == namelen && e[i] == '=')
        {
            if (count_out) *count_out = count + 1;
            return (int)count;
        }
    }
    if (count_out) *count_out = count;
    return -1;
}

static int env_store_slot(int idx, size_t count, char *entry)
{
    if (idx >= 0)
    {
        /* Old strings may be shared kernel-stack entries: leak, don't free. */
        environ[idx] = entry;
        return 0;
    }
    if (count + 1 >= s_env_cap)
    {
        size_t ncap = s_env_cap ? s_env_cap * 2 : 16;
        char **nc = (char **)realloc(environ, ncap * sizeof(char *));
        if (!nc)
        {
            errno = ENOMEM;
            return -1;
        }
        environ = nc;
        s_env_cap = ncap;
    }
    environ[count] = entry;
    environ[count + 1] = 0;
    return 0;
}

int setenv(const char *name, const char *value, int overwrite)
{
    if (!name || !*name || !value)
    {
        errno = EINVAL;
        return -1;
    }
    size_t namelen = 0;
    while (name[namelen])
    {
        if (name[namelen] == '=')
        {
            errno = EINVAL;
            return -1;
        }
        namelen++;
    }
    size_t vallen = 0;
    while (value[vallen]) vallen++;
    if (env_ensure_owned() < 0)
        return -1;
    size_t count = 0;
    int idx = env_find_index(name, namelen, &count);
    if (idx >= 0 && !overwrite)
        return 0;
    char *entry = (char *)malloc(namelen + 1 + vallen + 1);
    if (!entry)
    {
        errno = ENOMEM;
        return -1;
    }
    for (size_t i = 0; i < namelen; i++) entry[i] = name[i];
    entry[namelen] = '=';
    for (size_t i = 0; i < vallen; i++) entry[namelen + 1 + i] = value[i];
    entry[namelen + 1 + vallen] = 0;
    if (env_store_slot(idx, count, entry) < 0)
    {
        free(entry);
        return -1;
    }
    return 0;
}

int unsetenv(const char *name)
{
    if (!name || !*name)
    {
        errno = EINVAL;
        return -1;
    }
    size_t namelen = 0;
    while (name[namelen]) namelen++;
    if (env_ensure_owned() < 0)
        return -1;
    size_t count = 0;
    int idx = env_find_index(name, namelen, &count);
    if (idx < 0)
        return 0;
    /* Entry string intentionally leaked (may be a shared stack string). */
    for (size_t i = (size_t)idx; i + 1 < count; i++)
        environ[i] = environ[i + 1];
    environ[count - 1] = 0;
    return 0;
}

int putenv(char *string)
{
    if (!string || !*string)
    {
        errno = EINVAL;
        return -1;
    }
    size_t namelen = 0;
    while (string[namelen] && string[namelen] != '=') namelen++;
    if (namelen == 0)
    {
        errno = EINVAL;
        return -1;
    }
    if (env_ensure_owned() < 0)
        return -1;
    size_t count = 0;
    int idx = env_find_index(string, namelen, &count);
    if (idx >= 0)
    {
        environ[idx] = string;
        return 0;
    }
    if (count + 1 >= s_env_cap)
    {
        size_t ncap = s_env_cap ? s_env_cap * 2 : 16;
        char **nc = (char **)realloc(environ, ncap * sizeof(char *));
        if (!nc)
        {
            errno = ENOMEM;
            return -1;
        }
        environ = nc;
        s_env_cap = ncap;
    }
    environ[count] = string;
    environ[count + 1] = 0;
    return 0;
}

int abs(int i){ return i < 0 ? -i : i; }
long labs(long i){ return i < 0 ? -i : i; }
long long llabs(long long i){ return i < 0 ? -i : i; }
div_t div(int numer, int denom){ div_t r; r.quot = numer / denom; r.rem = numer % denom; return r; }
ldiv_t ldiv(long numer, long denom){ ldiv_t r; r.quot = numer / denom; r.rem = numer % denom; return r; }
lldiv_t lldiv(long long numer, long long denom){ lldiv_t r; r.quot = numer / denom; r.rem = numer % denom; return r; }
