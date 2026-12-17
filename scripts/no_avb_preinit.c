#include <fcntl.h>
#include <linux/loop.h>
#include <linux/mount.h>
#include <sys/syscall.h>

static long
sc3(long n, long a, long b, long c)
{
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2)
                     : "memory", "cc");
    return x0;
}

static long
sc5(long n, long a, long b, long c, long d, long e)
{
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4)
                     : "memory", "cc");
    return x0;
}

static void mem_zero(void *p, unsigned long n)
{
    volatile unsigned char *vp = (volatile unsigned char *)p;
    unsigned long i;
    for (i = 0; i < n; i++) {
        vp[i] = 0;
    }
}

static long sys_openat(long dfd, const char *p, long flags, long mode)
{
    return sc5(__NR_openat, dfd, (long)p, flags, mode, 0);
}

static long sys_close(long fd)
{
    return sc3(__NR_close, fd, 0, 0);
}

static long sys_read(long fd, void *buf, unsigned long len)
{
    return sc3(__NR_read, fd, (long)buf, (long)len);
}

static long sys_write(long fd, const char *buf, unsigned long len)
{
    return sc3(__NR_write, fd, (long)buf, (long)len);
}

static long sys_mkdirat(long dfd, const char *p, long mode)
{
    return sc3(__NR_mkdirat, dfd, (long)p, mode);
}

static long sys_mknodat(long dfd, const char *p, long mode, unsigned long dev)
{
    return sc5(__NR_mknodat, dfd, (long)p, mode, (long)dev, 0);
}

static long sys_unlinkat(long dfd, const char *p, long flags)
{
    return sc3(__NR_unlinkat, dfd, (long)p, flags);
}

static long sys_faccessat(long dfd, const char *p, long mode, long flags)
{
    return sc5(__NR_faccessat, dfd, (long)p, mode, flags, 0);
}

static long sys_ioctl(long fd, unsigned long cmd, unsigned long arg)
{
    return sc3(__NR_ioctl, fd, (long)cmd, (long)arg);
}

static long sys_mount(const char *src, const char *tgt, const char *fstype,
                      unsigned long flags, const void *data)
{
    return sc5(__NR_mount, (long)src, (long)tgt, (long)fstype, (long)flags, (long)data);
}

static long sys_umount2(const char *tgt, long flags)
{
    return sc3(__NR_umount2, (long)tgt, flags, 0);
}

static long sys_lsetxattr(const char *p, const char *name, const void *val,
                          unsigned long sz, long flags)
{
    return sc5(__NR_lsetxattr, (long)p, (long)name, (long)val, (long)sz, flags);
}

static long sys_renameat2(long odfd, const char *op, long ndfd, const char *np,
                          unsigned long flags)
{
    return sc5(__NR_renameat2, odfd, (long)op, ndfd, (long)np, (long)flags);
}

static long sys_execve(const char *p, char *const argv[], char *const envp[])
{
    return sc3(__NR_execve, (long)p, (long)argv, (long)envp);
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *b && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static unsigned long str_len(const char *s)
{
    unsigned long n = 0;
    while (s[n]) {
        n++;
    }
    return n;
}

static void kmsg_log(const char *msg)
{
    long fd = sys_openat(AT_FDCWD, "/dev/kmsg", O_WRONLY, 0);
    if (fd >= 0) {
        sys_write(fd, msg, str_len(msg));
        sys_close(fd);
    }
}

static int copy_file(const char *src, const char *dst, long mode)
{
    char buf[4096];
    long sfd = sys_openat(AT_FDCWD, src, O_RDONLY, 0);
    long dfd;
    if (sfd < 0) {
        return -1;
    }
    dfd = sys_openat(AT_FDCWD, dst, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (dfd < 0) {
        sys_close(sfd);
        return -1;
    }
    for (;;) {
        long n = sys_read(sfd, buf, sizeof(buf));
        long off = 0;
        if (n == -4) {
            continue;
        }
        if (n < 0) {
            sys_close(dfd);
            sys_close(sfd);
            return -1;
        }
        if (n == 0) {
            break;
        }
        while (off < n) {
            long w = sys_write(dfd, buf + off, (unsigned long)(n - off));
            if (w == -4) {
                continue;
            }
            if (w <= 0) {
                sys_close(dfd);
                sys_close(sfd);
                return -1;
            }
            off += w;
        }
    }
    sys_close(dfd);
    sys_close(sfd);
    return 0;
}

static void fmt_loop_dev_path(char *dst, long lnr)
{
    static const char prefix[] = "/sys/class/block/loop";
    static const char suffix[] = "/dev";
    char digits[24];
    unsigned long pos = 0;
    long dlen = 0;
    unsigned long v = (unsigned long)lnr;
    unsigned long i;

    for (i = 0; prefix[i]; i++) {
        dst[pos++] = prefix[i];
    }
    if (v == 0) {
        digits[dlen++] = '0';
    } else {
        while (v > 0 && dlen < (long)sizeof(digits)) {
            digits[dlen++] = (char)('0' + (v % 10UL));
            v /= 10UL;
        }
    }
    while (dlen > 0) {
        dst[pos++] = digits[--dlen];
    }
    for (i = 0; suffix[i]; i++) {
        dst[pos++] = suffix[i];
    }
    dst[pos] = '\0';
}

static int parse_sysfs_dev(const char *buf, long len, unsigned long *out_dev)
{
    long i = 0;
    unsigned long maj = 0;
    unsigned long min = 0;
    int got_maj = 0;
    int got_min = 0;

    while (i < len && buf[i] >= '0' && buf[i] <= '9') {
        maj = maj * 10UL + (unsigned long)(buf[i] - '0');
        got_maj = 1;
        i++;
    }
    if (!got_maj || i >= len || buf[i] != ':') {
        return -1;
    }
    i++;
    while (i < len && buf[i] >= '0' && buf[i] <= '9') {
        min = min * 10UL + (unsigned long)(buf[i] - '0');
        got_min = 1;
        i++;
    }
    if (!got_min) {
        return -1;
    }
    *out_dev = (min & 0xffUL) | ((maj & 0xfffUL) << 8) | ((min & ~0xffUL) << 12);
    return 0;
}

static long mount_fstab_erofs(void)
{
    long lcfd;
    long lnr = -1;
    char sysdev_path[64];
    char dev_str[32];
    long sfd;
    long slen;
    unsigned long bdev = 0;
    long ffd = -1;
    long lbfd = -1;
    struct loop_config cfg;
    long emrc = -1;

    if (sys_faccessat(AT_FDCWD, "/data/fstab.erofs", 0, 0) != 0) {
        return -1;
    }

    if (sys_mknodat(AT_FDCWD, "/data/lc", 0020600, (10UL << 8) | 237UL) != 0) {
        return -1;
    }
    lcfd = sys_openat(AT_FDCWD, "/data/lc", O_RDWR, 0);
    if (lcfd >= 0) {
        lnr = sys_ioctl(lcfd, LOOP_CTL_ADD, 29);
        if (lnr == -17 /* -EEXIST */) {
            lnr = 29;
        } else if (lnr < 0) {
            lnr = sys_ioctl(lcfd, LOOP_CTL_GET_FREE, 0);
        }
        sys_close(lcfd);
    }
    sys_unlinkat(AT_FDCWD, "/data/lc", 0);
    if (lnr < 0) {
        return -1;
    }

    fmt_loop_dev_path(sysdev_path, lnr);
    sfd = sys_openat(AT_FDCWD, sysdev_path, O_RDONLY, 0);
    if (sfd < 0) {
        return -1;
    }
    slen = sys_read(sfd, dev_str, sizeof(dev_str) - 1);
    sys_close(sfd);
    if (slen <= 0 || parse_sysfs_dev(dev_str, slen, &bdev) != 0) {
        return -1;
    }

    if (sys_mknodat(AT_FDCWD, "/data/lb", 0060600, bdev) != 0) {
        return -1;
    }

    ffd = sys_openat(AT_FDCWD, "/data/fstab.erofs", O_RDONLY, 0);
    lbfd = sys_openat(AT_FDCWD, "/data/lb", O_RDWR, 0);
    if (ffd >= 0 && lbfd >= 0) {
        long lrc;
        mem_zero(&cfg, sizeof(cfg));
        cfg.fd = (unsigned int)ffd;
        cfg.block_size = 4096;
        cfg.info.lo_flags = LO_FLAGS_READ_ONLY | LO_FLAGS_AUTOCLEAR;
        lrc = sys_ioctl(lbfd, LOOP_CONFIGURE, (unsigned long)&cfg);
        if (lrc < 0) {
            lrc = sys_ioctl(lbfd, LOOP_SET_FD, (unsigned long)ffd);
            if (lrc == 0) {
                lrc = sys_ioctl(lbfd, LOOP_SET_STATUS64, (unsigned long)&cfg.info);
            }
        }
        if (lrc == 0) {
            sys_mkdirat(AT_FDCWD, "/data/emnt", 0755);
            emrc = sys_mount("/data/lb", "/data/emnt", "erofs", MS_RDONLY, (const void *)0);
        }
    }
    if (lbfd >= 0) {
        sys_close(lbfd);
    }
    if (ffd >= 0) {
        sys_close(ffd);
    }
    sys_unlinkat(AT_FDCWD, "/data/lb", 0);
    return emrc;
}

__attribute__((used)) void
preinit_main(unsigned long *sp)
{
    long argc = (long)sp[0];
    char **argv = (char **)&sp[1];
    char **envp = &argv[argc + 1];

    if (argc >= 2 && str_eq(argv[1], "selinux_setup")) {
        char *new_argv[32];
        long i;
        long max_args = argc;
        long emrc = mount_fstab_erofs();
        const char *src_fstab = (emrc == 0) ? "/data/emnt/fstab" : "/data/fstab.raw";

        if (sys_faccessat(AT_FDCWD, src_fstab, 0, 0) == 0) {
            long rc = -1;
            if (sys_faccessat(AT_FDCWD, "/vendor/etc/fstab.qcom", 0, 0) == 0) {
                rc = sys_mount(src_fstab, "/vendor/etc/fstab.qcom",
                               (const char *)0, MS_BIND, (const void *)0);
                if (emrc != 0) {
                    sys_mount("none", "/vendor/etc/fstab.qcom", (const char *)0,
                              MS_BIND | MS_REMOUNT | MS_RDONLY, (const void *)0);
                }
            }
            if (sys_faccessat(AT_FDCWD, "/vendor/etc/fstab.default", 0, 0) == 0) {
                long rc2 = sys_mount(src_fstab, "/vendor/etc/fstab.default",
                                     (const char *)0, MS_BIND, (const void *)0);
                if (emrc != 0) {
                    sys_mount("none", "/vendor/etc/fstab.default", (const char *)0,
                              MS_BIND | MS_REMOUNT | MS_RDONLY, (const void *)0);
                }
                if (rc != 0) {
                    rc = rc2;
                }
            }
            if (rc == 0) {
                kmsg_log(emrc == 0 ? "<6>pabl-init: bound /vendor/etc/fstab.qcom (erofs)\n"
                                   : "<6>pabl-init: bound /vendor/etc/fstab.qcom (tmpfs)\n");
            } else {
                kmsg_log("<3>pabl-init: bind /vendor/etc/fstab.qcom failed\n");
            }
        } else {
            kmsg_log("<3>pabl-init: missing staged fstab under /data\n");
        }

        if (emrc == 0) {
            sys_umount2("/data/emnt", 2 /* MNT_DETACH */);
        }
        sys_unlinkat(AT_FDCWD, "/data/fstab.raw", 0);
        sys_unlinkat(AT_FDCWD, "/data/s2", 0);
        sys_umount2("/data", 2 /* MNT_DETACH */);

        if (max_args > 30) {
            max_args = 30;
        }
        new_argv[0] = (char *)"/system/bin/init";
        for (i = 1; i < max_args; i++) {
            new_argv[i] = argv[i];
        }
        new_argv[max_args] = (char *)0;
        sys_execve("/system/bin/init", new_argv, envp);
        return;
    }

    if (sys_faccessat(AT_FDCWD, "/init.pabl", 0, 0) == 0) {
        static const char selinux_ctx[] = "u:object_r:vendor_configs_file:s0";
        sys_mkdirat(AT_FDCWD, "/data", 0755);
        sys_mount("tmpfs", "/data", "tmpfs", 0, "mode=0755");
        copy_file("/pabl.erofs", "/data/fstab.erofs", 0644);
        sys_unlinkat(AT_FDCWD, "/pabl.erofs", 0);
        if (copy_file("/first_stage_ramdisk/fstab.qcom", "/data/fstab.raw", 0644) != 0) {
            copy_file("/fstab.qcom", "/data/fstab.raw", 0644);
        }
        sys_lsetxattr("/data/fstab.raw", "security.selinux",
                      selinux_ctx, sizeof(selinux_ctx), 0);
        copy_file("/init", "/data/s2", 0755);
        sys_unlinkat(AT_FDCWD, "/init", 0);
        sys_renameat2(AT_FDCWD, "/init.pabl", AT_FDCWD, "/init", 0);
        sys_execve("/init", argv, envp);
        return;
    }

    sys_execve("/system/bin/init", argv, envp);
}

__asm__(
    ".global _start\n"
    "_start:\n"
    "  mov x0, sp\n"
    "  and sp, x0, #-16\n"
    "  mov x29, #0\n"
    "  mov x30, #0\n"
    "  bl preinit_main\n"
    "  mov x8, #94\n"
    "  svc #0\n"
);
