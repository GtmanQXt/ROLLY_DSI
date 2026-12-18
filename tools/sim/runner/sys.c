// Minimal Linux (qemu-arm user) syscall layer for the DSi build of reGML.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <stdlib.h>
#include <unistd.h>

static long sc(long n, long a, long b, long c, long d, long e, long f) {
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}
static int ret(long r) { if (r < 0 && r > -4096) { errno = (int)-r; return -1; } return (int)r; }

void _exit(int code) { for (;;) sc(248, code, 0, 0, 0, 0, 0); }
int open(const char *path, int flags, ...) {
    int mode = 0666;
    int lf = flags & 3;
    if (flags & O_CREAT) lf |= 0100;
    if (flags & O_TRUNC) lf |= 01000;
    if (flags & O_APPEND) lf |= 02000;
    if (flags & O_EXCL) lf |= 0200;
    lf |= 0400000; // O_LARGEFILE
    return ret(sc(5, (long)path, lf, mode, 0, 0, 0));
}
int close(int fd) { return ret(sc(6, fd, 0, 0, 0, 0, 0)); }
ssize_t read(int fd, void *buf, size_t n) { return ret(sc(3, fd, (long)buf, (long)n, 0, 0, 0)); }
ssize_t write(int fd, const void *buf, size_t n) { return ret(sc(4, fd, (long)buf, (long)n, 0, 0, 0)); }
off_t lseek(int fd, off_t off, int whence) {
    int64_t o = (int64_t)off, result = 0;
    long r = sc(140, fd, (long)(o >> 32), (long)(uint32_t)o, (long)&result, whence, 0);
    if (r < 0) return ret(r);
    return (off_t)result;
}
int unlink(const char *p) { return ret(sc(10, (long)p, 0, 0, 0, 0, 0)); }
int rename(const char *a, const char *b) { return ret(sc(38, (long)a, (long)b, 0, 0, 0, 0)); }
int mkdir(const char *p, mode_t m) { return ret(sc(39, (long)p, m, 0, 0, 0, 0)); }
struct lstat64 { uint64_t dev; uint32_t pad0, ino_lo, mode, nlink, uid, gid; uint64_t rdev; uint32_t pad1; int64_t size; uint32_t blksize; uint64_t blocks; uint32_t t[6]; uint64_t ino; };
static void conv(const struct lstat64 *s, struct stat *o) {
    memset(o, 0, sizeof *o);
    o->st_mode = s->mode; o->st_size = (off_t)s->size; o->st_nlink = s->nlink; o->st_ino = s->ino;
}
int stat(const char *p, struct stat *o) {
    struct lstat64 s; long r = sc(195, (long)p, (long)&s, 0, 0, 0, 0);
    if (r < 0) return ret(r);
    conv(&s, o); return 0;
}
int fstat(int fd, struct stat *o) {
    struct lstat64 s; long r = sc(197, fd, (long)&s, 0, 0, 0, 0);
    if (r < 0) return ret(r);
    conv(&s, o); return 0;
}
int statvfs(const char *p, void *b) { (void)p; (void)b; errno = ENOSYS; return -1; }
int gettimeofday(struct timeval *tv, void *tz) {
    (void)tz; struct { int32_t s, ns; } ts; sc(263, 1, (long)&ts, 0, 0, 0, 0);
    tv->tv_sec = ts.s; tv->tv_usec = ts.ns / 1000; return 0;
}
void *opendir(const char *p) { (void)p; errno = ENOENT; return NULL; }
void *readdir(void *d) { (void)d; return NULL; }
int closedir(void *d) { (void)d; return 0; }

// Heap: everything after the image up to the DTCM, like the DSi.
extern char __twl_end__[];
static char *heap_cur, *heap_end = (char *)0x02ff0000;
void *sbrk(ptrdiff_t inc) {
    if (!heap_cur) heap_cur = (char *)(((uintptr_t)__twl_end__ + 7) & ~7u);
    if (heap_cur + inc > heap_end || heap_cur + inc < (char *)__twl_end__) { errno = ENOMEM; return (void *)-1; }
    char *old = heap_cur; heap_cur += inc; return old;
}
void *getHeapEnd(void) { return heap_cur; }
void *getHeapLimit(void) { return heap_end; }
_Bool __dsimode = 1;
void timerStart(int a, int b, int c, void *d) { (void)a; (void)b; (void)c; (void)d; }

static char lb[256]; static int ln;
static int con_put(char c, FILE *f) { (void)f; lb[ln++] = c; if (c == '\n' || ln == sizeof lb) { write(1, lb, ln); ln = 0; } return (unsigned char)c; }
static int con_get(FILE *f) { (void)f; return EOF; }
static FILE con = FDEV_SETUP_STREAM(con_put, con_get, NULL, _FDEV_SETUP_RW);
FILE *const stdin = &con, *const stdout = &con, *const stderr = &con;

extern char __bss_start__[], __bss_end__[], __sbss_start[], __sbss_end[], __twl_bss_start__[], __twl_bss_end__[];
extern char __tdata_start[], __tdata_end[], __tbss_start[], __tbss_end[];
extern void __libc_init_array(void);
extern void _set_tls(void *);
extern int main(int, char **);
static char tls_area[4096] __attribute__((aligned(16)));
static void map(uintptr_t a, uintptr_t b) {
    a &= ~0xfffu; b = (b + 0xfff) & ~0xfffu;
    long r = sc(192, (long)a, (long)(b - a), 7, 0x32 /*PRIVATE|ANON|FIXED*/, -1, 0);
    if (r < 0 && r > -4096) { static const char m[] = "map failed\n"; write(2, m, sizeof m - 1); _exit(99); }
}
extern char __end__[];
void sim_start_c(long *sp) {
    // Map NOLOAD areas (bss, heap, DTCM, IO) that the loader leaves out.
    extern char __itcm_start[];
    map(((uintptr_t)__bss_start__ + 0xfff) & ~0xfffu, 0x03000000);
    map(0x04000000, 0x05001000);
    map(0x06000000, 0x06A00000);
    memset(__bss_start__, 0, (size_t)(__bss_end__ - __bss_start__));
    memset(__sbss_start, 0, (size_t)(__sbss_end - __sbss_start));
    memset(__twl_bss_start__, 0, (size_t)(__twl_bss_end__ - __twl_bss_start__));
    size_t td = (size_t)(__tdata_end - __tdata_start), tb = (size_t)(__tbss_end - __tbss_start);
    memcpy(tls_area + 8, __tdata_start, td);
    memset(tls_area + 8 + td, 0, tb);
    extern void *__tls;
    __tls = tls_area;
    __libc_init_array();
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    exit(main(argc, argv));
}
int comutex_init(void *m) { (void)m; return 1; }
void comutex_acquire(void *m) { (void)m; }
void comutex_release(void *m) { (void)m; }
int comutex_try_acquire(void *m) { (void)m; return 1; }
size_t sim_heap_remaining(void) { return (size_t)(heap_end - (heap_cur ? heap_cur : __twl_end__)); }
