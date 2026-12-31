/* <wtl> project: xegfx | author: watchthelight </wtl> */
/*
 * Host test for the stand-in descriptor table in patches/libdrm-xegfx.patch (xf86drm_xegfx.c). run.sh cuts that file out
 * of the patch and builds it with the stubs in stubs/. fstat() of a pipe is faked the way XNU answers it (st_dev 0,
 * one recycled st_ino), ioctl() is a fake XeGfx node. Linux or macOS host, no kext needed.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#define __APPLE__ 1
#include "xegfx_src.c"
#undef __APPLE__
#undef fstat
#undef ioctl

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* opens of a node by descriptor: the instance's minor, which is used again, and the kernel's number for the open, which is not */
static struct { int minor; uint64_t id; } node[256];
static uint64_t next_open = 1;
static int id_errno;        /* what the ioctl that tells that number fails with: ENOTTY from a kernel without it */

static int node_open_as(int minor)
{
    int fd = open("/dev/null", O_RDWR);

    node[fd].minor = 0x800000 | minor;
    node[fd].id = next_open++;
    return fd;
}

static int node_dup(int fd)
{
    int d = dup(fd);

    node[d] = node[fd];
    return d;
}

static void node_close(int fd)
{
    node[fd].minor = 0;
    close(fd);
}

/* what XNU's pipe_stat reports: no device, and an inode that is a hash of the pipe's address and gets recycled */
int xg_test_fstat(int fd, struct stat *st)
{
    int r = fstat(fd, st);

    if (r == 0 && S_ISCHR(st->st_mode) && fd < 256 && node[fd].minor != 0)
        st->st_rdev = node[fd].minor;
    if (r == 0 && S_ISFIFO(st->st_mode)) {
        st->st_dev = 0;
        st->st_ino = 7;
    }
    return r;
}

static int other_driver;
static uint32_t next_syncobj = 100;
static struct { int fd; uint32_t handle; } destroyed[64];
static int n_destroyed;

/* a fake XeGfx node: syncobjs and fences work, the fence export of GEM handle 0 answers ENOENT */
int xg_test_ioctl(int fd, unsigned long request, void *arg)
{
    if (other_driver) {
        errno = ENOTTY;
        return -1;
    }
    if (request == XG_DRM_IOCTL_OPEN_ID) {
        errno = id_errno;
        *(uint64_t *)arg = id_errno ? 0x55 : node[fd].id;
        return id_errno ? -1 : 0;
    }
    if (request == XG_DRM_IOCTL_BO_EXPORT_FENCE) {
        struct xg_drm_bo_fence *f = arg;

        if (f->handle == 0) {
            errno = ENOENT;
            return -1;
        }
        return 0;
    }
    if (request == DRM_IOCTL_SYNCOBJ_CREATE) {
        ((struct drm_syncobj_create *)arg)->handle = next_syncobj++;
        return 0;
    }
    if (request == DRM_IOCTL_SYNCOBJ_DESTROY) {
        if (n_destroyed < 64) {
            destroyed[n_destroyed].fd = fd;
            destroyed[n_destroyed].handle = ((struct drm_syncobj_destroy *)arg)->handle;
            n_destroyed++;
        }
        return 0;
    }
    if (request == DRM_IOCTL_SYNCOBJ_TRANSFER || request == XG_DRM_IOCTL_BO_IMPORT_FENCE)
        return 0;
    errno = ENOTTY;
    return -1;
}

static void reset(void)
{
    int i;

    for (i = 0; i < xg_n; i++)
        close(xg_tab[i].fd);
    xg_n = 0;
    n_destroyed = 0;
}

static int prime_export(int drm, uint32_t handle)
{
    struct drm_prime_handle p = { .handle = handle };
    int r = -1;

    if (!drmXeGfxIoctl(drm, DRM_IOCTL_PRIME_HANDLE_TO_FD, &p, &r) || r != 0)
        return -1;
    return p.fd;
}

static int prime_import(int drm, int fd, uint32_t *handle)
{
    struct drm_prime_handle p = { .fd = fd };
    int r = -1;

    if (!drmXeGfxIoctl(drm, DRM_IOCTL_PRIME_FD_TO_HANDLE, &p, &r) || r != 0)
        return -1;
    *handle = p.handle;
    return 0;
}

static int syncobj_export(int drm, uint32_t handle)
{
    struct drm_syncobj_handle a = { .handle = handle };
    int r = -1;

    if (!drmXeGfxIoctl(drm, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &a, &r) || r != 0)
        return -1;
    return a.fd;
}

/* a descriptor number that is handed out again after close must answer for the new stand-in */
static void t_recycled_number(void)
{
    int drm = node_open_as(0x10), a, b;
    uint32_t h = 0;

    reset();
    a = prime_export(drm, 1);
    CHECK(a >= 0, "export 1");
    close(a);
    b = prime_export(drm, 2);
    CHECK(b == a, "the kernel did not reuse the number (%d, %d)", a, b);
    CHECK(prime_import(drm, b, &h) == 0 && h == 2, "import gives handle %u, want 2", h);
    CHECK(xg_n == 1, "table has %d entries, want 1", xg_n);

    /* the same for sync stand-ins: the old syncobj goes away once, the new one is the one that answers */
    reset();
    a = syncobj_export(drm, 5);
    CHECK(a >= 0 && xg_n == 1, "syncobj export");
    close(a);
    b = syncobj_export(drm, 6);
    CHECK(b == a, "number not reused (%d, %d)", a, b);
    CHECK(xg_n == 1, "table has %d entries, want 1", xg_n);
    CHECK(n_destroyed == 1, "%d syncobjs destroyed, want 1", n_destroyed);
    node_close(drm);
}

/* the DRM file of a sync stand-in was closed and its number opened again: the sweep must not touch the new file */
static void t_drm_fd_reused(void)
{
    int drm = node_open_as(0x10), other, s, n, i, hits = 0;

    reset();
    s = syncobj_export(drm, 5);
    CHECK(s >= 0, "export");
    node_close(drm);
    other = node_open_as(0x12);
    CHECK(other == drm, "number not reused (%d, %d)", drm, other);
    close(s);
    n = prime_export(other, 9);
    CHECK(n >= 0, "second export");
    for (i = 0; i < n_destroyed; i++)
        if (destroyed[i].fd == other)
            hits++;
    CHECK(hits == 0, "%d SYNCOBJ_DESTROY sent to a file that is not the stand-in's", hits);
    node_close(other);

    /* the DRM file is still open: its syncobj is destroyed, on that file */
    reset();
    drm = node_open_as(0x11);
    s = syncobj_export(drm, 5);
    close(s);
    n = prime_export(drm, 9);
    CHECK(n_destroyed == 1 && destroyed[0].fd == drm, "destroyed %d, on fd %d (drm %d)", n_destroyed, destroyed[0].fd, drm);
    node_close(drm);
}

static sigjmp_buf segv_jmp;

static void on_segv(int sig)
{
    (void)sig;
    siglongjmp(segv_jmp, 1);
}

/* ioctls on a dma-buf stand-in: unknown requests are ENOTTY whatever the argument holds */
static void t_standin_ioctls(void)
{
    int drm = node_open_as(0x10), a, r;
    uint64_t sync_flags = 7;                /* struct dma_buf_sync of DMA_BUF_IOCTL_SYNC, SYNC_END | SYNC_RW */
    struct xg_dma_buf_sync_file sf = { .flags = XG_DMA_BUF_SYNC_RW, .fd = -1 };
    struct sigaction sa = { .sa_handler = on_segv }, old;

    reset();
    a = prime_export(drm, 3);
    CHECK(a >= 0, "export");
    r = 0;
    errno = 0;
    CHECK(drmXeGfxIoctl(a, _IOW('b', 0, uint64_t), &sync_flags, &r) == 1 && r == -1 && errno == ENOTTY,
        "DMA_BUF_IOCTL_SYNC: ret %d errno %d, want -1 ENOTTY", r, errno);

    sigaction(SIGSEGV, &sa, &old);
    if (sigsetjmp(segv_jmp, 1) == 0) {
        r = 0;
        errno = 0;
        CHECK(drmXeGfxIoctl(a, _IO('z', 1), NULL, &r) == 1 && r == -1 && errno == ENOTTY,
            "unknown request, NULL argument: ret %d errno %d, want -1 ENOTTY", r, errno);
    } else
        CHECK(0, "unknown request with a NULL argument crashed");
    sigaction(SIGSEGV, &old, NULL);

    /* the real requests still work, and still refuse bad flags */
    r = 0;
    CHECK(drmXeGfxIoctl(a, XG_DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &sf, &r) == 1 && r == 0 && sf.fd >= 0,
        "export_sync_file: ret %d", r);
    sf.flags = 4;
    errno = 0;
    CHECK(drmXeGfxIoctl(a, XG_DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &sf, &r) == 1 && r == -1 && errno == EINVAL,
        "bad flags: ret %d errno %d, want -1 EINVAL", r, errno);
    node_close(drm);
}

/* live stand-ins stay, a closed one with a number that is not reused is swept */
static void t_good_cases(void)
{
    int drm = node_open_as(0x10), x, y, z, hole;
    uint32_t h = 0;

    reset();
    x = prime_export(drm, 10);
    y = prime_export(drm, 11);
    CHECK(x >= 0 && y >= 0 && x != y && xg_n == 2, "two live stand-ins, n=%d", xg_n);
    CHECK(prime_import(drm, x, &h) == 0 && h == 10, "x -> %u", h);
    CHECK(prime_import(drm, y, &h) == 0 && h == 11, "y -> %u", h);
    close(x);
    hole = open("/dev/null", O_RDONLY);     /* takes x's number: x is stale and not recycled as a stand-in */
    CHECK(hole == x, "hole %d x %d", hole, x);
    z = prime_export(drm, 12);
    CHECK(z != x && xg_n == 2, "after sweep n=%d, want 2 (y, z)", xg_n);
    CHECK(prime_import(drm, y, &h) == 0 && h == 11, "y after sweep -> %u", h);
    CHECK(prime_import(drm, z, &h) == 0 && h == 12, "z -> %u", h);
    CHECK(prime_import(drm, hole, &h) != 0 && errno == EBADF, "a plain descriptor must not answer");
    close(hole);
    node_close(drm);
}

static int syncobj_import(int drm, int fd, uint32_t flags)
{
    struct drm_syncobj_handle a = { .handle = 77, .flags = flags, .fd = fd };
    int r = -2;

    errno = 0;
    return drmXeGfxIoctl(drm, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &a, &r) ? r : -3;
}

static int buf_sync(int buf, unsigned long request, int fd)
{
    struct xg_dma_buf_sync_file sf = { .flags = XG_DMA_BUF_SYNC_RW, .fd = fd };
    int r = -2;

    errno = 0;
    if (!drmXeGfxIoctl(buf, request, &sf, &r))
        return -3;
    return r == 0 && request == XG_DMA_BUF_IOCTL_EXPORT_SYNC_FILE ? sf.fd : r;
}

/* What was exported by one open of the node belongs to that open, whichever descriptor asks and whatever its number was
 * used for since. again: the minor of the second open. */
static void t_open_lifetime(int again)
{
    const uint32_t file = DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE;
    int drm, via, other, buf, sync, mine, i, hits = 0;
    uint32_t h = 0;

    reset();
    drm = node_open_as(0x100);
    via = node_dup(drm);
    buf = prime_export(drm, 811);
    sync = syncobj_export(drm, 5);
    CHECK(buf >= 0 && sync >= 0, "exports %d %d", buf, sync);
    CHECK(prime_import(via, buf, &h) == 0 && h == 811, "the duplicate gives %u", h);
    CHECK(syncobj_import(via, sync, 0) == 0 && syncobj_import(via, sync, file) == 0, "the duplicate's syncobj: errno %d", errno);
    CHECK((mine = buf_sync(buf, XG_DMA_BUF_IOCTL_EXPORT_SYNC_FILE, -1)) >= 0, "fences of the buffer: errno %d", errno);
    CHECK(buf_sync(buf, XG_DMA_BUF_IOCTL_IMPORT_SYNC_FILE, sync) == 0, "fences to the buffer: errno %d", errno);

    /* the first descriptor goes, the open lives on in the duplicate; another open gets the number */
    node_close(drm);
    other = node_open_as(0x200);
    CHECK(other == drm, "number not reused (%d, %d)", drm, other);
    CHECK(prime_import(via, buf, &h) == 0 && h == 811, "the duplicate alone gives %u, errno %d", h, errno);
    CHECK(syncobj_import(via, sync, 0) == 0 && syncobj_import(via, sync, file) == 0, "the duplicate's syncobj: errno %d", errno);
    CHECK(prime_import(other, buf, &h) != 0 && errno == EINVAL, "the other open got %u", h);
    CHECK(buf_sync(buf, XG_DMA_BUF_IOCTL_EXPORT_SYNC_FILE, -1) == -1 && errno == EBADF, "fences asked of the other open");
    node_close(via);
    node_close(other);

    /* no descriptor of the first open is left, and the second may have its minor too */
    other = node_open_as(again);
    CHECK(other == drm, "number not reused (%d, %d)", drm, other);
    CHECK(prime_import(other, buf, &h) != 0 && errno == EINVAL, "a buffer of the closed open: %u, errno %d", h, errno);
    CHECK(syncobj_import(other, sync, 0) == -1 && errno == EINVAL, "a syncobj of the closed open: errno %d", errno);
    CHECK(syncobj_import(other, sync, file) == -1 && errno == EINVAL, "a sync_file of the closed open: errno %d", errno);
    i = prime_export(other, 812);
    CHECK(buf_sync(i, XG_DMA_BUF_IOCTL_IMPORT_SYNC_FILE, sync) == -1 && errno == EINVAL, "its fences on a new buffer: errno %d", errno);
    CHECK(prime_import(other, i, &h) == 0 && h == 812, "the new buffer: %u", h);

    /* the syncobjs went with their open: closing the stand-ins destroys nothing of the other's */
    n_destroyed = 0;
    close(sync);
    close(mine);
    CHECK(prime_export(other, 813) >= 0, "export");
    for (i = 0; i < n_destroyed; i++)
        hits += destroyed[i].fd == other;
    CHECK(hits == 0, "%d SYNCOBJ_DESTROY sent to the other open", hits);
    node_close(other);
}

/* While it cannot be told which open a descriptor is, nothing is exported and nothing exported is known: err, and the kernel is
 * not asked instead. Afterwards all is as before. */
static void t_open_unknown(int err)
{
    int drm = node_open_as(0x100), buf, sync, i;
    struct drm_prime_handle p = { .handle = 1 };
    struct drm_syncobj_handle a = { .handle = 5 };
    uint32_t h = 0;

    reset();
    buf = prime_export(drm, 811);
    sync = syncobj_export(drm, 5);
    for (i = 0; i < 2; i++) {       /* on the open that exported, then on the next with its number and its minor */
        int r = 0;

        id_errno = err;
        CHECK(prime_import(drm, buf, &h) == -1 && errno == err, "import: %u, errno %d", h, errno);
        CHECK(syncobj_import(drm, sync, 0) == -1 && errno == err, "syncobj import: errno %d", errno);
        CHECK(buf_sync(buf, XG_DMA_BUF_IOCTL_EXPORT_SYNC_FILE, -1) == -1 && errno == err, "fences: errno %d", errno);
        CHECK(drmXeGfxIoctl(drm, DRM_IOCTL_PRIME_HANDLE_TO_FD, &p, &r) == 1 && r == -1 && errno == err, "export: %d errno %d", r, errno);
        r = 0;
        CHECK(drmXeGfxIoctl(drm, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &a, &r) == 1 && r == -1 && errno == err, "export: %d errno %d", r, errno);
        id_errno = 0;
        CHECK((prime_import(drm, buf, &h) == 0) == (i == 0) && (syncobj_import(drm, sync, 0) == 0) == (i == 0), "afterwards, open %d", i);
        node_close(drm);
        CHECK(node_open_as(0x100) == drm, "number not reused");
    }
    /* a stand-in closed meanwhile: nothing is destroyed on what may be another open */
    n_destroyed = 0;
    i = syncobj_export(drm, 6);
    close(i);
    id_errno = err;
    CHECK(syncobj_import(drm, i, 0) == -1, "a closed stand-in");
    id_errno = 0;
    CHECK(prime_export(drm, 812) >= 0 && n_destroyed <= 1, "%d destroyed", n_destroyed);
    node_close(drm);
}

/* a node of another driver answers for itself */
static void t_other_node(void)
{
    int fd = open("/dev/null", O_RDWR), r = 7;
    struct drm_prime_handle p = { .handle = 0 };

    reset();
    other_driver = 1;
    CHECK(drmXeGfxIoctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &p, &r) == 0 && r == 7, "taken over: %d", r);
    other_driver = 0;
    close(fd);
}

int main(void)
{
    t_recycled_number();
    t_drm_fd_reused();
    t_standin_ioctls();
    t_good_cases();
    t_open_lifetime(0x200);
    t_open_lifetime(0x100);     /* the same minor again */
    t_open_unknown(ENOTTY);
    t_open_unknown(EIO);
    t_other_node();
    reset();
    printf(fails ? "xegfx_efd_test: %d failures\n" : "xegfx_efd_test: ok\n", fails);
    return fails != 0;
}
