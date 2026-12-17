#define _GNU_SOURCE
#include "common.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <linux/rtc.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif
#include <sys/types.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

#define MAX_PINNED_PARTS 16
#define MAX_SHADOW_LOOPS 32
#define MAX_SYMLINK_ENTS 256

typedef struct {
    char     part_base[32]; /* e.g. "abl", "xbl" */
    char     selinux_ctx[96];
} pinned_part_cfg_t;

typedef struct {
    pinned_part_cfg_t pinned[MAX_PINNED_PARTS];
    size_t            pinned_count;
    int               check_oem_pubkey;
    int               use_pinned_pabl_fb;
    int               ksud_patch_ota;
    char              ksud_kmi[64];
    char              update_manifest_url[512];
} otad_config_t;

typedef struct {
    char     byname_name[64]; /* e.g. "vbmeta_a", "boot_b", "abl_b" */
    int      loop_nr;
    char     loop_dev[64];
    char     backing_path[PATH_MAX];
    char     selinux_ctx[96];
    int      is_hole;
    size_t   hole_index;
    uint8_t  init_sha256[32];
} shadow_loop_t;

typedef struct {
    char name[128];
    char target[PATH_MAX];
} symlink_ent_t;

static otad_config_t g_cfg;
static int g_active_slot = -1; /* 0 = _a, 1 = _b */
static shadow_loop_t g_loops[MAX_SHADOW_LOOPS];
static size_t g_loop_count = 0;
static int g_holes_ready = 0;
static pthread_mutex_t g_mig_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t g_running = 1;
static volatile int g_listen_fd = -1;

static void log_kmsg_only(const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    int kfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (kfd >= 0) {
        (void)write(kfd, msg, strlen(msg));
        close(kfd);
    }
}

static void log_msg(const char *level, const char *fmt, ...)
{
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char ts[32];
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm_now);

    fprintf(stderr, "[%s] [%s] %s\n", ts, level, msg);

    int lfd = open(PABL_LOG_FILE, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (lfd >= 0) {
        dprintf(lfd, "[%s] [%s] %s\n", ts, level, msg);
        close(lfd);
    }

    if (strcmp(level, "ERROR") == 0 || strcmp(level, "WARN") == 0) {
        int kfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
        if (kfd >= 0) {
            dprintf(kfd, "pabl_otad[%s]: %s\n", level, msg);
            close(kfd);
        }
    }
}

static int mkdir_p(const char *path, mode_t mode)
{
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    if (len == 0) return -1;
    if (tmp[len - 1] == '/') tmp[len - 1] = '\0';

    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

static void ensure_dirs(void)
{
    mkdir_p(PABL_RUN_DIR, 0755);
    mkdir_p(PABL_DATA_DIR, 0700);
    mkdir_p(PABL_PINNED_DIR, 0700);
    mkdir_p(PABL_STOCK_DIR "/slot_a", 0700);
    mkdir_p(PABL_STOCK_DIR "/slot_b", 0700);
    mkdir_p(PABL_WORK_DIR, 0700);
    mkdir_p(PABL_LOGS_DIR, 0700);
}

static const char *slot_suffix(int slot)
{
    return (slot == 0) ? "_a" : "_b";
}

static const char *slot_name(int slot)
{
    return (slot == 0) ? "slot_a" : "slot_b";
}

static const char *default_ctx_for_part(const char *part_base)
{
    if (strcmp(part_base, "boot") == 0) return SELINUX_CTX_BOOT_BLK;
    if (strncmp(part_base, "xbl", 3) == 0) return SELINUX_CTX_XBL_BLK;
    return SELINUX_CTX_VENDOR_AB_BLK;
}

static char *trim_ws(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) {
        s[--n] = '\0';
    }
    return s;
}

static void load_config(void)
{
    memset(&g_cfg, 0, sizeof(g_cfg));
    snprintf(g_cfg.pinned[0].part_base, sizeof(g_cfg.pinned[0].part_base), "abl");
    snprintf(g_cfg.pinned[0].selinux_ctx, sizeof(g_cfg.pinned[0].selinux_ctx), "%s", SELINUX_CTX_VENDOR_AB_BLK);
    snprintf(g_cfg.pinned[1].part_base, sizeof(g_cfg.pinned[1].part_base), "xbl");
    snprintf(g_cfg.pinned[1].selinux_ctx, sizeof(g_cfg.pinned[1].selinux_ctx), "%s", SELINUX_CTX_XBL_BLK);
    g_cfg.pinned_count = 2;
    g_cfg.check_oem_pubkey = 1;
    g_cfg.use_pinned_pabl_fb = 0;
    g_cfg.ksud_patch_ota = 1;
    snprintf(g_cfg.ksud_kmi, sizeof(g_cfg.ksud_kmi), "auto");
    snprintf(g_cfg.update_manifest_url, sizeof(g_cfg.update_manifest_url),
             "%s", PABL_DEFAULT_UPDATE_JSON_URL);

    FILE *fp = fopen(PABL_CONFIG_PATH, "r");
    if (!fp) {
        return;
    }

    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        char *s = trim_ws(line);
        if (*s == '\0' || *s == '#') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_ws(s);
        char *v = trim_ws(eq + 1);

        if (strcmp(k, "pinned_partitions") == 0) {
            g_cfg.pinned_count = 0;
            char *saveptr = NULL;
            char *tok = strtok_r(v, ",", &saveptr);
            while (tok && g_cfg.pinned_count < MAX_PINNED_PARTS) {
                char *p = trim_ws(tok);
                if (*p) {
                    snprintf(g_cfg.pinned[g_cfg.pinned_count].part_base,
                             sizeof(g_cfg.pinned[0].part_base), "%s", p);
                    snprintf(g_cfg.pinned[g_cfg.pinned_count].selinux_ctx,
                             sizeof(g_cfg.pinned[0].selinux_ctx), "%s", default_ctx_for_part(p));
                    g_cfg.pinned_count++;
                }
                tok = strtok_r(NULL, ",", &saveptr);
            }
        } else if (strcmp(k, "check_oem_pubkey") == 0) {
            g_cfg.check_oem_pubkey = (atoi(v) != 0);
        } else if (strcmp(k, "use_pinned_pabl_fb") == 0) {
            g_cfg.use_pinned_pabl_fb = (atoi(v) != 0);
        } else if (strcmp(k, "ksud_patch_ota") == 0) {
            g_cfg.ksud_patch_ota = (atoi(v) != 0);
        } else if (strcmp(k, "ksud_kmi") == 0) {
            if (*v) {
                snprintf(g_cfg.ksud_kmi, sizeof(g_cfg.ksud_kmi), "%s", v);
            }
        } else if (strcmp(k, "update_manifest_url") == 0) {
            if (*v) {
                snprintf(g_cfg.update_manifest_url, sizeof(g_cfg.update_manifest_url), "%s", v);
            }
        }
    }
    fclose(fp);
}

static int detect_active_slot(void)
{
    FILE *fp = popen("getprop ro.boot.slot_suffix 2>/dev/null", "r");
    if (fp) {
        char buf[32] = {0};
        if (fgets(buf, sizeof(buf), fp)) {
            pclose(fp);
            char *t = trim_ws(buf);
            if (strcmp(t, "_a") == 0 || strcmp(t, "a") == 0) return 0;
            if (strcmp(t, "_b") == 0 || strcmp(t, "b") == 0) return 1;
        } else {
            pclose(fp);
        }
    }

    const char *proc_paths[] = { "/proc/bootconfig", "/proc/cmdline" };
    for (size_t i = 0; i < 2; i++) {
        int fd = open(proc_paths[i], O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            char buf[8192];
            ssize_t n = read(fd, buf, sizeof(buf) - 1);
            close(fd);
            if (n > 0) {
                buf[n] = '\0';
                if (strstr(buf, "slot_suffix = \"_a\"") || strstr(buf, "androidboot.slot_suffix=_a")) return 0;
                if (strstr(buf, "slot_suffix = \"_b\"") || strstr(buf, "androidboot.slot_suffix=_b")) return 1;
            }
        }
    }
    return -1;
}

static void get_build_fingerprint(char *out, size_t out_sz)
{
    snprintf(out, out_sz, "unknown");
    FILE *fp = popen("getprop ro.build.fingerprint 2>/dev/null", "r");
    if (fp) {
        char buf[256] = {0};
        if (fgets(buf, sizeof(buf), fp)) {
            char *t = trim_ws(buf);
            if (*t) snprintf(out, out_sz, "%s", t);
        }
        pclose(fp);
    }
}

static int write_kv_meta(const char *path, const char *fmt, ...)
{
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    va_list ap;
    va_start(ap, fmt);
    vdprintf(fd, fmt, ap);
    va_end(ap);
    fsync(fd);
    close(fd);
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static void write_baseline_meta(int slot, const char *state, const char *source, const char *fp)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s/baseline.meta", PABL_STOCK_DIR, slot_name(slot));
    (void)write_kv_meta(path, "state=%s\nsource=%s\nfingerprint=%s\ntime=%lld\n",
                        state, source, (fp && fp[0]) ? fp : "unknown", (long long)time(NULL));
}

static int read_baseline_meta(int slot, char *out_state, size_t s_sz,
                              char *out_src, size_t src_sz,
                              char *out_fp, size_t fp_sz)
{
    if (out_state && s_sz) out_state[0] = '\0';
    if (out_src && src_sz) out_src[0] = '\0';
    if (out_fp && fp_sz) out_fp[0] = '\0';

    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s/baseline.meta", PABL_STOCK_DIR, slot_name(slot));
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;

    char line[384];
    while (fgets(line, sizeof(line), fp)) {
        char *s = trim_ws(line);
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_ws(s);
        char *v = trim_ws(eq + 1);
        if (strcmp(k, "state") == 0 && out_state) snprintf(out_state, s_sz, "%s", v);
        else if (strcmp(k, "source") == 0 && out_src) snprintf(out_src, src_sz, "%s", v);
        else if (strcmp(k, "fingerprint") == 0 && out_fp) snprintf(out_fp, fp_sz, "%s", v);
    }
    fclose(fp);
    return 0;
}

static void write_pinned_meta(const char *source, int captured_slot)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/pinned.meta", PABL_PINNED_DIR);
    (void)write_kv_meta(path, "source=%s\ncaptured_slot=%s\ntime=%lld\n",
                        source, (captured_slot >= 0) ? slot_suffix(captured_slot) : "manual",
                        (long long)time(NULL));
}

static int read_pinned_meta(char *out_src, size_t src_sz, char *out_slot, size_t slot_sz)
{
    if (out_src && src_sz) snprintf(out_src, src_sz, "unknown");
    if (out_slot && slot_sz) snprintf(out_slot, slot_sz, "unknown");
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/pinned.meta", PABL_PINNED_DIR);
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        char *s = trim_ws(line);
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_ws(s);
        char *v = trim_ws(eq + 1);
        if (strcmp(k, "source") == 0 && out_src) snprintf(out_src, src_sz, "%s", v);
        else if (strcmp(k, "captured_slot") == 0 && out_slot) snprintf(out_slot, slot_sz, "%s", v);
    }
    fclose(fp);
    return 0;
}

static int get_fd_byte_size(int fd, uint64_t *out_sz)
{
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    if (S_ISBLK(st.st_mode)) {
        uint64_t bsz = 0;
        if (ioctl(fd, BLKGETSIZE64, &bsz) == 0) {
            *out_sz = bsz;
            return 0;
        }
        return -1;
    }
    *out_sz = (uint64_t)st.st_size;
    return 0;
}

static int resolve_real_part_dev(const char *part_name, char *out_dev, size_t out_sz)
{
    char link_path[PATH_MAX];
    char resolved[PATH_MAX];
    snprintf(link_path, sizeof(link_path), "%s/%s", PABL_BYNAME_DIR_A, part_name);
    if (realpath(link_path, resolved) != NULL) {
        if (strlen(resolved) >= out_sz) return -1;
        snprintf(out_dev, out_sz, "%s", resolved);
        return 0;
    }
    snprintf(link_path, sizeof(link_path), "%s/%s", PABL_BYNAME_DIR_B, part_name);
    if (realpath(link_path, resolved) != NULL) {
        if (strlen(resolved) >= out_sz) return -1;
        snprintf(out_dev, out_sz, "%s", resolved);
        return 0;
    }
    return -1;
}

static int atomic_backup_partition(const char *part_dev, const char *dst_path, char *err, size_t err_sz);

static int copy_fd_region(int src_fd, uint64_t src_off, int dst_fd, uint64_t dst_off, uint64_t len)
{
    uint8_t buf[65536];
    uint64_t rem = len;
    uint64_t s = src_off;
    uint64_t d = dst_off;
    while (rem > 0) {
        size_t chunk = (rem > sizeof(buf)) ? sizeof(buf) : (size_t)rem;
        ssize_t n = pread(src_fd, buf, chunk, (off_t)s);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        size_t wdone = 0;
        while (wdone < (size_t)n) {
            ssize_t w = pwrite(dst_fd, buf + wdone, (size_t)n - wdone, (off_t)(d + wdone));
            if (w < 0) {
                if (errno == EINTR) continue;
                return -1;
            }
            wdone += (size_t)w;
        }
        s += (uint64_t)n;
        d += (uint64_t)n;
        rem -= (uint64_t)n;
    }
    return 0;
}

static int write_sha256_sidecar(const char *file_path, const uint8_t hash[32])
{
    char sidecar[PATH_MAX];
    char hex[65];
    pabl_sha256_hex(hash, hex);
    snprintf(sidecar, sizeof(sidecar), "%s.sha256", file_path);

    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp", sidecar);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    dprintf(fd, "%s\n", hex);
    fsync(fd);
    close(fd);
    return rename(tmp, sidecar);
}

static int verify_optional_sha256_sidecar(const char *file_path, uint8_t out_hash[32], char *err, size_t err_sz)
{
    int fd = open(file_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        snprintf(err, err_sz, "cannot open %s: %s", file_path, strerror(errno));
        return -1;
    }
    uint64_t fsz = 0;
    if (get_fd_byte_size(fd, &fsz) != 0 || pabl_sha256_fd(fd, 0, fsz, out_hash) != 0) {
        close(fd);
        snprintf(err, err_sz, "failed hashing %s", file_path);
        return -1;
    }
    close(fd);

    char sidecar[PATH_MAX];
    snprintf(sidecar, sizeof(sidecar), "%s.sha256", file_path);
    FILE *fp = fopen(sidecar, "r");
    if (!fp) {
        return 0; /* sidecar optional if absent */
    }
    char exp_hex[128] = {0};
    if (!fgets(exp_hex, sizeof(exp_hex), fp)) {
        fclose(fp);
        snprintf(err, err_sz, "empty sidecar %s", sidecar);
        return -1;
    }
    fclose(fp);
    char *t = trim_ws(exp_hex);
    char got_hex[65];
    pabl_sha256_hex(out_hash, got_hex);
    if (strncasecmp(t, got_hex, 64) != 0) {
        snprintf(err, err_sz, "sha256 mismatch for %s (got=%s exp=%.64s)", file_path, got_hex, t);
        return -1;
    }
    return 0;
}

static void detach_stale_loops(void)
{
    for (size_t i = 0; i < g_loop_count && i < MAX_SHADOW_LOOPS; i++) {
        if (strncmp(g_loops[i].loop_dev, "/dev/block/loop", 15) == 0) {
            int lfd = open(g_loops[i].loop_dev, O_RDONLY | O_CLOEXEC);
            if (lfd >= 0) {
                (void)ioctl(lfd, LOOP_CLR_FD, 0);
                close(lfd);
            }
        }
    }
    g_loop_count = 0;

    FILE *fp = fopen(PABL_LOOPS_STATE_PATH, "r");
    if (fp) {
        char line[128];
        while (fgets(line, sizeof(line), fp)) {
            char *dev = trim_ws(line);
            if (strncmp(dev, "/dev/block/loop", 15) == 0) {
                int lfd = open(dev, O_RDONLY | O_CLOEXEC);
                if (lfd >= 0) {
                    (void)ioctl(lfd, LOOP_CLR_FD, 0);
                    close(lfd);
                }
            }
        }
        fclose(fp);
    }
    unlink(PABL_LOOPS_STATE_PATH);
}

static void save_loops_state(void)
{
    int fd = open(PABL_LOOPS_STATE_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    for (size_t i = 0; i < g_loop_count; i++) {
        dprintf(fd, "%s\n", g_loops[i].loop_dev);
    }
    close(fd);
}

static int ensure_loop_node(int nr, const char *loop_dev)
{
    for (int i = 0; i < 100; i++) {
        if (access(loop_dev, F_OK) == 0) {
            return 0;
        }
        usleep(20000); /* wait up to 2s for ueventd */
    }

    char sys_dev[128];
    snprintf(sys_dev, sizeof(sys_dev), "/sys/class/block/loop%d/dev", nr);
    FILE *fp = fopen(sys_dev, "r");
    if (!fp) {
        log_msg("ERROR", "loop node %s missing and %s unreadable: %s",
                loop_dev, sys_dev, strerror(errno));
        return -1;
    }
    unsigned int maj = 0, min = 0;
    int scanned = fscanf(fp, "%u:%u", &maj, &min);
    fclose(fp);
    if (scanned != 2) {
        log_msg("ERROR", "failed parsing %s", sys_dev);
        return -1;
    }
    if (mknod(loop_dev, S_IFBLK | 0600, makedev(maj, min)) != 0 && errno != EEXIST) {
        log_msg("ERROR", "mknod %s (%u:%u) failed: %s", loop_dev, maj, min, strerror(errno));
        return -1;
    }
    log_msg("INFO", "Created missing loop node %s (%u:%u) via sysfs", loop_dev, maj, min);
    return 0;
}

static int attach_loop_device(const char *backing_path, int readonly, const char *selinux_ctx,
                              int *out_loop_nr, char *out_loop_dev, size_t out_sz)
{
    int ctl = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
    if (ctl < 0) {
        log_msg("ERROR", "open /dev/loop-control failed: %s", strerror(errno));
        return -1;
    }

    int nr = ioctl(ctl, LOOP_CTL_GET_FREE);
    close(ctl);
    if (nr < 0) {
        log_msg("ERROR", "LOOP_CTL_GET_FREE failed: %s", strerror(errno));
        return -1;
    }

    snprintf(out_loop_dev, out_sz, "/dev/block/loop%d", nr);
    if (ensure_loop_node(nr, out_loop_dev) != 0) {
        return -1;
    }

    int bfd = open(backing_path, (readonly ? O_RDONLY : O_RDWR) | O_CLOEXEC);
    if (bfd < 0) {
        log_msg("ERROR", "open backing %s failed: %s", backing_path, strerror(errno));
        return -1;
    }
    int lfd = open(out_loop_dev, (readonly ? O_RDONLY : O_RDWR) | O_CLOEXEC);
    if (lfd < 0) {
        close(bfd);
        log_msg("ERROR", "open %s failed: %s", out_loop_dev, strerror(errno));
        return -1;
    }

    if (ioctl(lfd, LOOP_SET_FD, bfd) != 0) {
        log_msg("ERROR", "LOOP_SET_FD %s -> %s failed: %s", out_loop_dev, backing_path, strerror(errno));
        close(lfd);
        close(bfd);
        return -1;
    }

    struct loop_info64 li;
    memset(&li, 0, sizeof(li));
    li.lo_flags = readonly ? LO_FLAGS_READ_ONLY : 0;
    snprintf((char *)li.lo_file_name, LO_NAME_SIZE, "%s", backing_path);
    if (ioctl(lfd, LOOP_SET_STATUS64, &li) != 0) {
        log_msg("WARN", "LOOP_SET_STATUS64 on %s failed: %s", out_loop_dev, strerror(errno));
    }
    if (ioctl(lfd, LOOP_SET_BLOCK_SIZE, (unsigned long)PABL_SECTOR_SIZE) != 0) {
        log_msg("WARN", "LOOP_SET_BLOCK_SIZE(4096) on %s failed: %s", out_loop_dev, strerror(errno));
    }

    close(lfd);
    close(bfd);

    if (selinux_ctx && selinux_ctx[0]) {
        if (lsetxattr(out_loop_dev, "security.selinux", selinux_ctx, strlen(selinux_ctx) + 1, 0) != 0) {
            log_msg("WARN", "lsetxattr(%s, %s) failed: %s", out_loop_dev, selinux_ctx, strerror(errno));
        }
    }

    int pfd = open(out_loop_dev, O_RDONLY | O_CLOEXEC);
    uint8_t probe_buf[4096];
    ssize_t pr = -1;
    int probe_errno = errno;
    if (pfd >= 0) {
        (void)ioctl(pfd, BLKFLSBUF, 0);
        pr = pread(pfd, probe_buf, sizeof(probe_buf), 0);
        probe_errno = errno;
        if (pr <= 0) {
            (void)ioctl(pfd, LOOP_CLR_FD, 0);
        }
        close(pfd);
    }
    if (pr <= 0) {
        log_msg("ERROR", "loop readback probe failed on %s (%s): %s (check kernel sepolicy for loop backing file)",
                out_loop_dev, backing_path, strerror(probe_errno));
        return -1;
    }

    *out_loop_nr = nr;
    return 0;
}

static int hash_path_sha256(const char *path, uint8_t out_sha[32], char *err, size_t err_sz)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (err) snprintf(err, err_sz, "cannot open %s: %s", path, strerror(errno));
        return -1;
    }
    uint64_t sz = 0;
    if (get_fd_byte_size(fd, &sz) != 0 || sz == 0 || pabl_sha256_fd(fd, 0, sz, out_sha) != 0) {
        close(fd);
        if (err) snprintf(err, err_sz, "cannot hash %s", path);
        return -1;
    }
    close(fd);
    return 0;
}

static int is_stock_baseline_clean(int slot, char *reason_buf, size_t reason_sz)
{
    char state[32] = {0}, src[64] = {0}, fp[256] = {0};
    int has_meta = (read_baseline_meta(slot, state, sizeof(state), src, sizeof(src), fp, sizeof(fp)) == 0);
    if (has_meta && strcmp(state, "CLEAN") != 0) {
        snprintf(reason_buf, reason_sz, "marked %s", state[0] ? state : "DIRTY");
        return 0;
    }

    for (size_t i = 0; i < g_cfg.pinned_count; i++) {
        char stock_path[PATH_MAX];
        snprintf(stock_path, sizeof(stock_path), "%s/%s/%s.img",
                 PABL_STOCK_DIR, slot_name(slot), g_cfg.pinned[i].part_base);
        if (access(stock_path, R_OK) != 0) {
            snprintf(reason_buf, reason_sz, "missing %s", g_cfg.pinned[i].part_base);
            return 0;
        }
        uint8_t s_sha[32];
        char err[128];
        if (verify_optional_sha256_sidecar(stock_path, s_sha, err, sizeof(err)) != 0) {
            snprintf(reason_buf, reason_sz, "corrupt %s", g_cfg.pinned[i].part_base);
            return 0;
        }
        if (!has_meta || strcmp(src, "native_noavb_confirmed") != 0) {
            char pinned_path[PATH_MAX];
            snprintf(pinned_path, sizeof(pinned_path), "%s/%s.img",
                     PABL_PINNED_DIR, g_cfg.pinned[i].part_base);
            uint8_t p_sha[32];
            if (access(pinned_path, R_OK) == 0 &&
                hash_path_sha256(pinned_path, p_sha, NULL, 0) == 0 &&
                memcmp(s_sha, p_sha, 32) == 0) {
                snprintf(reason_buf, reason_sz,
                         "DIRTY (%s matches pinned NO_AVB)", g_cfg.pinned[i].part_base);
                return 0;
            }
        }
    }

    if (!has_meta) {
        snprintf(reason_buf, reason_sz, "UNVERIFIED (missing baseline.meta)");
        return 0;
    }
    snprintf(reason_buf, reason_sz, "CLEAN (%s)", src[0] ? src : "verified");
    return 1;
}

static void clear_last_error(void)
{
    unlink(PABL_LAST_ERR_FILE);
}

static void record_last_error(const char *err_msg)
{
    char clean[160];
    if (!err_msg || !err_msg[0]) {
        snprintf(clean, sizeof(clean), "migration failed");
    } else if (strstr(err_msg, "OEM AVB pubkey mismatch") != NULL) {
        snprintf(clean, sizeof(clean), "boot signature mismatch!");
    } else {
        size_t j = 0;
        for (size_t i = 0; err_msg[i] && j + 1 < sizeof(clean); i++) {
            unsigned char c = (unsigned char)err_msg[i];
            if (c == '\r' || c == '\n' || c == '\t') c = ' ';
            if (c == ' ' && (j == 0 || clean[j - 1] == ' ')) continue;
            if (c >= 0x20 && c < 0x7F) {
                clean[j++] = (char)c;
            }
        }
        clean[j] = '\0';
        if (j >= 140) {
            memcpy(clean + 136, "...", 4);
        }
    }
    (void)write_kv_meta(PABL_LAST_ERR_FILE, "%s\n", clean);
}

static int read_last_error(char *out, size_t out_sz)
{
    if (!out || out_sz == 0) return -1;
    out[0] = '\0';
    FILE *fp = fopen(PABL_LAST_ERR_FILE, "r");
    if (!fp) return -1;
    char buf[256] = {0};
    if (!fgets(buf, sizeof(buf), fp)) {
        fclose(fp);
        return -1;
    }
    fclose(fp);
    char *t = trim_ws(buf);
    if (!*t) return -1;
    snprintf(out, out_sz, "%s", t);
    return 0;
}

static int check_all_pinned_ready(void)
{
    for (size_t i = 0; i < g_cfg.pinned_count; i++) {
        char ppath[PATH_MAX];
        snprintf(ppath, sizeof(ppath), "%s/%s.img", PABL_PINNED_DIR, g_cfg.pinned[i].part_base);
        uint8_t sha[32];
        char err[128];
        if (access(ppath, R_OK) != 0 || verify_optional_sha256_sidecar(ppath, sha, err, sizeof(err)) != 0) {
            return 0;
        }
    }
    return 1;
}

static void inspect_active_boot_state(int slot, int *out_has_pabl, int *out_boot_ok, const char **out_desc)
{
    int has_pabl = 0;
    int boot_ok = 0;
    const char *desc = "UNKNOWN";
    if (slot >= 0) {
        char bname[32], bdev[PATH_MAX];
        snprintf(bname, sizeof(bname), "boot%s", slot_suffix(slot));
        if (resolve_real_part_dev(bname, bdev, sizeof(bdev)) == 0) {
            int bfd = open(bdev, O_RDONLY | O_CLOEXEC);
            if (bfd >= 0) {
                pabl_trailing_boot_meta_t meta;
                char berr[128];
                if (pabl_inspect_phys_boot_fd(bfd, &meta, NULL, NULL, NULL, berr, sizeof(berr)) == 0) {
                    has_pabl = 1;
                    if (meta.flags & PABL_TB_FLAG_LOSSLESS_AVB) {
                        boot_ok = 1;
                        desc = "LOSSLESS_V2 (self-reconstructs)";
                    } else {
                        char fb[PATH_MAX];
                        snprintf(fb, sizeof(fb), "%s/%s/boot.img", PABL_STOCK_DIR, slot_name(slot));
                        if (access(fb, R_OK) == 0) {
                            boot_ok = 1;
                            desc = "LEGACY_V1 (using stock/boot.img fallback)";
                        } else {
                            desc = "LEGACY_V1 (reflash PABL-FB+kernel_boot OR supply --stock-boot)";
                        }
                    }
                } else {
                    desc = "NO PABL-FB TRAILING BOOT";
                }
                close(bfd);
            }
        }
    }
    if (out_has_pabl) *out_has_pabl = has_pabl;
    if (out_boot_ok) *out_boot_ok = boot_ok;
    if (out_desc) *out_desc = desc;
}

static void update_module_prop_description(const char *migrated_slot_opt)
{
    const char *prop_path = getenv("PABL_MODULE_PROP");
    if (!prop_path || !prop_path[0]) {
        prop_path = PABL_DEFAULT_MODULE_PROP;
    }
    if (access(prop_path, R_OK) != 0) {
        return;
    }

    load_config();
    int slot = detect_active_slot();
    int pinned_ok = check_all_pinned_ready();
    char clean_reason[128] = {0};
    int stock_clean = (slot >= 0) ? is_stock_baseline_clean(slot, clean_reason, sizeof(clean_reason)) : 0;
    int has_pabl = 0, boot_ok = 0;
    inspect_active_boot_state(slot, &has_pabl, &boot_ok, NULL);
    int baseline_ok = (stock_clean && boot_ok);

    char err_txt[160] = {0};
    int has_err = (read_last_error(err_txt, sizeof(err_txt)) == 0);

    const char *prefix = "Allows incremental/full OTA when NO_AVB PABL-FB is present. ";
    const char *ok_emo = "\xE2\x9C\x85";
    const char *no_emo = "\xE2\x9D\x8C";
    char new_desc[512];

    if (has_err) {
        snprintf(new_desc, sizeof(new_desc), "%s[Status: ERROR %s, %s]", prefix, no_emo, err_txt);
    } else if (slot >= 0 && !has_pabl) {
        snprintf(new_desc, sizeof(new_desc), "%s[Status: ERROR %s, active boot has no PABL-FB trailing boot]",
                 prefix, no_emo);
    } else if (migrated_slot_opt && migrated_slot_opt[0]) {
        snprintf(new_desc, sizeof(new_desc), "%s[Status: Baseline %s | Pinned %s, migrated to %s, reboot ready]",
                 prefix, ok_emo, ok_emo, migrated_slot_opt);
    } else if (baseline_ok && pinned_ok) {
        snprintf(new_desc, sizeof(new_desc), "%s[Status: Baseline %s | Pinned %s]",
                 prefix, ok_emo, ok_emo);
    } else if (!baseline_ok && pinned_ok) {
        snprintf(new_desc, sizeof(new_desc),
                 "%s[Status: Baseline %s | Pinned %s, apply full OTA or init-baseline first]",
                 prefix, no_emo, ok_emo);
    } else if (baseline_ok && !pinned_ok) {
        snprintf(new_desc, sizeof(new_desc),
                 "%s[Status: Baseline %s | Pinned %s, run capture-pinned first]",
                 prefix, ok_emo, no_emo);
    } else {
        snprintf(new_desc, sizeof(new_desc),
                 "%s[Status: Baseline %s | Pinned %s, run capture-pinned & apply full OTA or init-baseline]",
                 prefix, no_emo, no_emo);
    }

    FILE *in = fopen(prop_path, "r");
    if (!in) return;
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp", prop_path);
    int out_fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out_fd < 0) {
        fclose(in);
        return;
    }

    char line[1024];
    int replaced = 0;
    while (fgets(line, sizeof(line), in)) {
        if (strncmp(line, "description=", 12) == 0) {
            dprintf(out_fd, "description=%s\n", new_desc);
            replaced = 1;
        } else {
            size_t len = strlen(line);
            (void)write(out_fd, line, len);
            if (len > 0 && line[len - 1] != '\n') {
                (void)write(out_fd, "\n", 1);
            }
        }
    }
    if (!replaced) {
        dprintf(out_fd, "description=%s\n", new_desc);
    }
    fclose(in);
    (void)fchmod(out_fd, 0644);
    fsync(out_fd);
    close(out_fd);
    if (rename(tmp, prop_path) != 0) {
        unlink(tmp);
    }
}

static int capture_pinned_from_active(int force, int quiet)
{
    ensure_dirs();
    load_config();
    int slot = detect_active_slot();
    if (slot < 0) {
        if (!quiet) fprintf(stderr, "capture-pinned: cannot detect active slot\n");
        return 1;
    }

    int captured_any = 0;
    for (size_t i = 0; i < g_cfg.pinned_count; i++) {
        const pinned_part_cfg_t *pc = &g_cfg.pinned[i];
        char dst[PATH_MAX];
        snprintf(dst, sizeof(dst), "%s/%s.img", PABL_PINNED_DIR, pc->part_base);
        if (!force && access(dst, R_OK) == 0) {
            uint8_t existing_sha[32];
            char err[128];
            if (verify_optional_sha256_sidecar(dst, existing_sha, err, sizeof(err)) == 0) {
                if (!quiet) printf("pinned/%s.img already present (kept; pass --force to recapture)\n", pc->part_base);
                continue;
            }
        }

        char part_slot[64], part_dev[PATH_MAX];
        snprintf(part_slot, sizeof(part_slot), "%s%s", pc->part_base, slot_suffix(slot));
        if (resolve_real_part_dev(part_slot, part_dev, sizeof(part_dev)) != 0) {
            if (!quiet) fprintf(stderr, "capture-pinned: cannot resolve %s\n", part_slot);
            return 1;
        }
        char err[256] = {0};
        if (atomic_backup_partition(part_dev, dst, err, sizeof(err)) != 0) {
            if (!quiet) fprintf(stderr, "capture-pinned: %s\n", err);
            return 1;
        }
        uint8_t sha[32];
        char hex[65] = {0};
        if (hash_path_sha256(dst, sha, NULL, 0) == 0) {
            pabl_sha256_hex(sha, hex);
        }
        if (!quiet) printf("Captured working NO_AVB %s (%s) -> %s (sha256=%.16s...)\n",
                           part_slot, part_dev, dst, hex);
        log_msg("INFO", "Captured pinned/%s.img from active %s (sha256=%.16s...)",
                pc->part_base, part_slot, hex);
        captured_any = 1;
    }

    if (captured_any || force) {
        write_pinned_meta("active_slot_capture", slot);
    }
    update_module_prop_description(NULL);
    return 0;
}

static int read_src_boot_meta(char *out_slot, size_t slot_sz,
                              char *out_fp_hex, size_t fp_sz,
                              uint64_t *out_orig_part_sz, uint32_t *out_payload_crc,
                              uint64_t *out_cache_size, uint64_t *out_cache_ino,
                              long long *out_mtime_sec, long long *out_mtime_nsec,
                              char *out_stock_sha, size_t sha_sz)
{
    if (out_slot && slot_sz) out_slot[0] = '\0';
    if (out_fp_hex && fp_sz) out_fp_hex[0] = '\0';
    if (out_stock_sha && sha_sz) out_stock_sha[0] = '\0';
    if (out_orig_part_sz) *out_orig_part_sz = 0;
    if (out_payload_crc) *out_payload_crc = 0;
    if (out_cache_size) *out_cache_size = 0;
    if (out_cache_ino) *out_cache_ino = 0;
    if (out_mtime_sec) *out_mtime_sec = 0;
    if (out_mtime_nsec) *out_mtime_nsec = 0;

    FILE *fp = fopen(PABL_SRC_BOOT_META_PATH, "r");
    if (!fp) return -1;

    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        char *s = trim_ws(line);
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_ws(s);
        char *v = trim_ws(eq + 1);
        if (strcmp(k, "slot") == 0 && out_slot) snprintf(out_slot, slot_sz, "%s", v);
        else if (strcmp(k, "phys_fp") == 0 && out_fp_hex) snprintf(out_fp_hex, fp_sz, "%s", v);
        else if (strcmp(k, "orig_partition_size") == 0 && out_orig_part_sz) *out_orig_part_sz = strtoull(v, NULL, 10);
        else if (strcmp(k, "payload_crc32") == 0 && out_payload_crc) *out_payload_crc = (uint32_t)strtoul(v, NULL, 16);
        else if (strcmp(k, "cache_size") == 0 && out_cache_size) *out_cache_size = strtoull(v, NULL, 10);
        else if (strcmp(k, "cache_ino") == 0 && out_cache_ino) *out_cache_ino = strtoull(v, NULL, 10);
        else if (strcmp(k, "cache_mtime_sec") == 0 && out_mtime_sec) *out_mtime_sec = strtoll(v, NULL, 10);
        else if (strcmp(k, "cache_mtime_nsec") == 0 && out_mtime_nsec) *out_mtime_nsec = strtoll(v, NULL, 10);
        else if (strcmp(k, "stock_sha256") == 0 && out_stock_sha) snprintf(out_stock_sha, sha_sz, "%s", v);
    }
    fclose(fp);
    return (out_slot && out_slot[0] && out_fp_hex && out_fp_hex[0]) ? 0 : -1;
}

static int try_reuse_cached_src_boot(int phys_fd, const char *backing_path,
                                     pabl_trailing_boot_meta_t *out_meta,
                                     char out_fp_hex[65], int *out_have_fast)
{
    *out_have_fast = 0;
    if (out_fp_hex) out_fp_hex[0] = '\0';
    if (phys_fd < 0) return 0;

    pabl_trailing_boot_meta_t meta;
    uint8_t phys_fp[32];
    char fast_err[256] = {0};
    if (pabl_read_phys_boot_meta_fast(phys_fd, &meta, phys_fp, fast_err, sizeof(fast_err)) != 0) {
        return 0;
    }
    if (out_meta) *out_meta = meta;
    pabl_sha256_hex(phys_fp, out_fp_hex);
    *out_have_fast = 1;

    struct stat st;
    if (stat(backing_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return 0;
    }

    char m_slot[32], m_fp[65], m_stock_sha[65];
    uint64_t m_orig_sz = 0, m_cache_sz = 0, m_ino = 0;
    uint32_t m_crc = 0;
    long long m_sec = 0, m_nsec = 0;
    if (read_src_boot_meta(m_slot, sizeof(m_slot), m_fp, sizeof(m_fp),
                           &m_orig_sz, &m_crc, &m_cache_sz, &m_ino,
                           &m_sec, &m_nsec, m_stock_sha, sizeof(m_stock_sha)) != 0) {
        return 0;
    }

    if (strcmp(m_slot, slot_suffix(g_active_slot)) != 0 ||
        strcmp(m_fp, out_fp_hex) != 0 ||
        m_orig_sz != meta.orig_partition_size ||
        m_crc != meta.payload_crc32 ||
        (uint64_t)st.st_size != meta.orig_partition_size ||
        m_cache_sz != (uint64_t)st.st_size ||
        m_ino != (uint64_t)st.st_ino ||
        m_sec != (long long)st.st_mtim.tv_sec ||
        m_nsec != (long long)st.st_mtim.tv_nsec) {
        return 0;
    }

    log_msg("INFO", "Reusing cached lossless stock boot%s (sha256=%s)",
            slot_suffix(g_active_slot), m_stock_sha[0] ? m_stock_sha : "cached");
    return 1;
}

static int setup_shadow_devices(void)
{
    detach_stale_loops();
    g_loop_count = 0;

    int sde_fd = open(PABL_LUN4_DEV, O_RDONLY | O_CLOEXEC);
    if (sde_fd < 0) {
        log_msg("ERROR", "open %s failed: %s", PABL_LUN4_DEV, strerror(errno));
        return -1;
    }

    /* 1. Setup RW loops for the 3 GPT hole partitions */
    for (size_t i = 0; i < PABL_GPT_HOLE_COUNT; i++) {
        const pabl_gpt_hole_def_t *h = &PABL_GPT_HOLES[i];
        shadow_loop_t *sl = &g_loops[g_loop_count];
        memset(sl, 0, sizeof(*sl));
        snprintf(sl->byname_name, sizeof(sl->byname_name), "%s", h->name);
        snprintf(sl->backing_path, sizeof(sl->backing_path), "%s/hole_%s.img", PABL_WORK_DIR, h->name);
        snprintf(sl->selinux_ctx, sizeof(sl->selinux_ctx), "%s", h->selinux_ctx);
        sl->is_hole = 1;
        sl->hole_index = i;

        int bfd = open(sl->backing_path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (bfd < 0) {
            close(sde_fd);
            log_msg("ERROR", "create %s failed: %s", sl->backing_path, strerror(errno));
            return -1;
        }
        uint64_t byte_len = h->num_lbas * PABL_SECTOR_SIZE;
        if (copy_fd_region(sde_fd, h->first_lba * PABL_SECTOR_SIZE, bfd, 0, byte_len) != 0 ||
            fsync(bfd) != 0 ||
            pabl_sha256_fd(bfd, 0, byte_len, sl->init_sha256) != 0) {
            close(bfd);
            close(sde_fd);
            log_msg("ERROR", "failed seeding GPT hole %s", h->name);
            return -1;
        }
        close(bfd);

        if (attach_loop_device(sl->backing_path, 0, sl->selinux_ctx,
                               &sl->loop_nr, sl->loop_dev, sizeof(sl->loop_dev)) != 0) {
            close(sde_fd);
            return -1;
        }
        log_msg("INFO", "GPT hole shadow: %s -> %s (LBA %llu..%llu)",
                sl->byname_name, sl->loop_dev,
                (unsigned long long)h->first_lba,
                (unsigned long long)(h->first_lba + h->num_lbas - 1));
        g_loop_count++;
    }
    close(sde_fd);

    /* 2. Setup RO shadow for active slot boot_<active> */
    {
        char boot_part[32];
        snprintf(boot_part, sizeof(boot_part), "boot%s", slot_suffix(g_active_slot));
        char boot_dev[PATH_MAX];
        if (resolve_real_part_dev(boot_part, boot_dev, sizeof(boot_dev)) == 0) {
            shadow_loop_t *sl = &g_loops[g_loop_count];
            memset(sl, 0, sizeof(*sl));
            snprintf(sl->byname_name, sizeof(sl->byname_name), "%s", boot_part);
            snprintf(sl->backing_path, sizeof(sl->backing_path), "%s/src_boot.img", PABL_WORK_DIR);
            snprintf(sl->selinux_ctx, sizeof(sl->selinux_ctx), "%s", SELINUX_CTX_BOOT_BLK);

            int phys_fd = open(boot_dev, O_RDONLY | O_CLOEXEC);
            pabl_trailing_boot_meta_t fast_meta;
            char fast_fp_hex[65];
            int have_fast = 0;
            int ok = try_reuse_cached_src_boot(phys_fd, sl->backing_path,
                                               &fast_meta, fast_fp_hex, &have_fast);
            if (!ok) {
                char tmp_path[PATH_MAX];
                snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", sl->backing_path);
                int out_fd = open(tmp_path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                char err[256] = {0};
                if (phys_fd >= 0 && out_fd >= 0) {
                    uint8_t sha[32];
                    if (pabl_reconstruct_stock_boot_fd(phys_fd, out_fd, sha, err, sizeof(err)) == 0) {
                        close(out_fd);
                        out_fd = -1;
                        if (rename(tmp_path, sl->backing_path) == 0) {
                            char hex[65];
                            pabl_sha256_hex(sha, hex);
                            log_msg("INFO", "Lossless stock %s reconstructed cleanly (sha256=%s)", boot_part, hex);
                            ok = 1;
                            if (have_fast) {
                                struct stat st;
                                if (stat(sl->backing_path, &st) == 0) {
                                    (void)write_kv_meta(
                                        PABL_SRC_BOOT_META_PATH,
                                        "slot=%s\nphys_fp=%s\norig_partition_size=%llu\n"
                                        "payload_crc32=0x%08x\ncache_size=%llu\ncache_ino=%llu\n"
                                        "cache_mtime_sec=%lld\ncache_mtime_nsec=%lld\nstock_sha256=%s\n",
                                        slot_suffix(g_active_slot),
                                        fast_fp_hex,
                                        (unsigned long long)fast_meta.orig_partition_size,
                                        fast_meta.payload_crc32,
                                        (unsigned long long)st.st_size,
                                        (unsigned long long)st.st_ino,
                                        (long long)st.st_mtim.tv_sec,
                                        (long long)st.st_mtim.tv_nsec,
                                        hex);
                                }
                            } else {
                                unlink(PABL_SRC_BOOT_META_PATH);
                            }
                        } else {
                            log_msg("WARN", "Rename %s -> %s failed: %s",
                                    tmp_path, sl->backing_path, strerror(errno));
                            unlink(tmp_path);
                        }
                    } else {
                        log_msg("WARN", "Reconstruct %s failed (%s), checking stock fallback", boot_part, err);
                    }
                }
                if (out_fd >= 0) close(out_fd);
                if (!ok) {
                    unlink(tmp_path);
                    unlink(PABL_SRC_BOOT_META_PATH);
                }
            }
            if (phys_fd >= 0) close(phys_fd);

            if (!ok) {
                char fb[PATH_MAX];
                snprintf(fb, sizeof(fb), "%s/%s/boot.img", PABL_STOCK_DIR, slot_name(g_active_slot));
                if (access(fb, R_OK) == 0) {
                    snprintf(sl->backing_path, sizeof(sl->backing_path), "%s", fb);
                    ok = 1;
                    log_msg("INFO", "Using stock fallback %s for %s", fb, boot_part);
                }
            }
            if (ok && g_loop_count < MAX_SHADOW_LOOPS) {
                if (attach_loop_device(sl->backing_path, 1, sl->selinux_ctx,
                                       &sl->loop_nr, sl->loop_dev, sizeof(sl->loop_dev)) == 0) {
                    log_msg("INFO", "Active boot RO shadow: %s -> %s", sl->byname_name, sl->loop_dev);
                    g_loop_count++;
                }
            }
        }
    }

    /* 3. Setup RO shadows for pinned partitions (abl, xbl) on active slot ONLY if baseline is CLEAN */
    {
        char clean_reason[128] = {0};
        if (!is_stock_baseline_clean(g_active_slot, clean_reason, sizeof(clean_reason))) {
            log_msg("WARN", "Active slot %s stock baseline not CLEAN (%s); skipping RO shadows "
                    "(Full OTA ready; Incremental OTA requires clean baseline)",
                    slot_suffix(g_active_slot), clean_reason);
        } else {
            for (size_t i = 0; i < g_cfg.pinned_count && g_loop_count < MAX_SHADOW_LOOPS; i++) {
                const pinned_part_cfg_t *pc = &g_cfg.pinned[i];
                char part_slot[64];
                snprintf(part_slot, sizeof(part_slot), "%s%s", pc->part_base, slot_suffix(g_active_slot));
                char stock_path[PATH_MAX];
                snprintf(stock_path, sizeof(stock_path), "%s/%s/%s.img",
                         PABL_STOCK_DIR, slot_name(g_active_slot), pc->part_base);
                shadow_loop_t *sl = &g_loops[g_loop_count];
                memset(sl, 0, sizeof(*sl));
                snprintf(sl->byname_name, sizeof(sl->byname_name), "%s", part_slot);
                snprintf(sl->backing_path, sizeof(sl->backing_path), "%s", stock_path);
                snprintf(sl->selinux_ctx, sizeof(sl->selinux_ctx), "%s", pc->selinux_ctx);
                if (attach_loop_device(sl->backing_path, 1, sl->selinux_ctx,
                                       &sl->loop_nr, sl->loop_dev, sizeof(sl->loop_dev)) == 0) {
                    log_msg("INFO", "Active pinned RO shadow: %s -> %s (%s)",
                            sl->byname_name, sl->loop_dev, clean_reason);
                    g_loop_count++;
                }
            }
        }
    }

    /* 4. Setup RO shadow for active init_boot if pure stock was previously archived */
    {
        char ib_stock[PATH_MAX];
        snprintf(ib_stock, sizeof(ib_stock), "%s/%s/init_boot.img", PABL_STOCK_DIR, slot_name(g_active_slot));
        uint8_t ib_sha[32];
        char ib_err[128];
        if (access(ib_stock, R_OK) == 0 &&
            verify_optional_sha256_sidecar(ib_stock, ib_sha, ib_err, sizeof(ib_err)) == 0 &&
            g_loop_count < MAX_SHADOW_LOOPS) {
            char ib_part[32];
            snprintf(ib_part, sizeof(ib_part), "init_boot%s", slot_suffix(g_active_slot));
            shadow_loop_t *sl = &g_loops[g_loop_count];
            memset(sl, 0, sizeof(*sl));
            snprintf(sl->byname_name, sizeof(sl->byname_name), "%s", ib_part);
            snprintf(sl->backing_path, sizeof(sl->backing_path), "%s", ib_stock);
            snprintf(sl->selinux_ctx, sizeof(sl->selinux_ctx), "%s", SELINUX_CTX_BOOT_BLK);
            if (attach_loop_device(sl->backing_path, 1, sl->selinux_ctx,
                                   &sl->loop_nr, sl->loop_dev, sizeof(sl->loop_dev)) == 0) {
                log_msg("INFO", "Active init_boot RO shadow: %s -> %s", sl->byname_name, sl->loop_dev);
                g_loop_count++;
            }
        }
    }

    save_loops_state();
    return 0;
}

static size_t snapshot_byname_symlinks(const char *dir_path, symlink_ent_t *ents, size_t max_ents)
{
    DIR *d = opendir(dir_path);
    if (!d) return 0;
    size_t cnt = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && cnt < max_ents) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        char tgt[PATH_MAX];
        ssize_t n = readlink(full, tgt, sizeof(tgt) - 1);
        if (n > 0) {
            tgt[n] = '\0';
            snprintf(ents[cnt].name, sizeof(ents[cnt].name), "%s", de->d_name);
            snprintf(ents[cnt].target, sizeof(ents[cnt].target), "%s", tgt);
            cnt++;
        }
    }
    closedir(d);
    return cnt;
}

static int inject_ns_mount(const char *dir_path, const symlink_ent_t *ents, size_t ent_cnt)
{
    if (access(dir_path, F_OK) != 0) return 0;
    if (mount("tmpfs", dir_path, "tmpfs", MS_NOSUID | MS_NODEV, "size=2M,mode=0755") != 0) {
        return -1;
    }

    for (size_t i = 0; i < ent_cnt; i++) {
        char link_p[PATH_MAX];
        snprintf(link_p, sizeof(link_p), "%s/%s", dir_path, ents[i].name);
        if (symlink(ents[i].target, link_p) == 0) {
            (void)lsetxattr(link_p, "security.selinux", SELINUX_CTX_LNK, sizeof(SELINUX_CTX_LNK), 0);
        }
    }

    for (size_t i = 0; i < g_loop_count; i++) {
        char link_p[PATH_MAX];
        snprintf(link_p, sizeof(link_p), "%s/%s", dir_path, g_loops[i].byname_name);
        unlink(link_p);
        if (symlink(g_loops[i].loop_dev, link_p) != 0) {
            return -1;
        }
        (void)lsetxattr(link_p, "security.selinux", SELINUX_CTX_LNK, sizeof(SELINUX_CTX_LNK), 0);
    }
    return 0;
}

static int handle_prepare_ns(pid_t target_pid)
{
    symlink_ent_t *ents_a = calloc(MAX_SYMLINK_ENTS, sizeof(symlink_ent_t));
    symlink_ent_t *ents_b = calloc(MAX_SYMLINK_ENTS, sizeof(symlink_ent_t));
    if (!ents_a || !ents_b) {
        free(ents_a);
        free(ents_b);
        return -1;
    }

    size_t cnt_a = snapshot_byname_symlinks(PABL_BYNAME_DIR_A, ents_a, MAX_SYMLINK_ENTS);
    size_t cnt_b = snapshot_byname_symlinks(PABL_BYNAME_DIR_B, ents_b, MAX_SYMLINK_ENTS);

    char ns_path[64];
    snprintf(ns_path, sizeof(ns_path), "/proc/%d/ns/mnt", (int)target_pid);
    int ns_fd = open(ns_path, O_RDONLY | O_CLOEXEC);
    if (ns_fd < 0) {
        log_msg("ERROR", "open %s failed: %s", ns_path, strerror(errno));
        free(ents_a);
        free(ents_b);
        return -1;
    }

    pid_t child = fork();
    if (child < 0) {
        close(ns_fd);
        free(ents_a);
        free(ents_b);
        return -1;
    }

    if (child == 0) {
        if (setns(ns_fd, CLONE_NEWNS) != 0) {
            _exit(2);
        }
        close(ns_fd);
        if (mount(NULL, "/", NULL, MS_REC | MS_SLAVE, NULL) != 0) {
            _exit(6);
        }
        if (inject_ns_mount(PABL_BYNAME_DIR_A, ents_a, cnt_a) != 0) _exit(3);
        if (inject_ns_mount(PABL_BYNAME_DIR_B, ents_b, cnt_b) != 0) _exit(4);
        if (access(PABL_REAL_UE_PATH, X_OK) == 0) {
            if (mount(PABL_REAL_UE_PATH, "/system/bin/update_engine", NULL, MS_BIND, NULL) != 0) {
                _exit(5);
            }
        }
        _exit(0);
    }

    close(ns_fd);
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    free(ents_a);
    free(ents_b);

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        log_msg("ERROR", "PREPARE_NS child failed status=0x%x for pid %d", status, (int)target_pid);
        return -1;
    }
    log_msg("INFO", "PREPARE_NS succeeded for update_engine pid=%d (a=%zu b=%zu loops=%zu)",
            (int)target_pid, cnt_a, cnt_b, g_loop_count);
    return 0;
}

static void acquire_wakelock(int acquire)
{
    int fd = open(acquire ? "/sys/power/wake_lock" : "/sys/power/wake_unlock", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        const char *name = "pabl_ota_migrate";
        (void)write(fd, name, strlen(name));
        close(fd);
    }
}

static int toggle_force_ro_if_exists(const char *part_dev, int new_val, int *had_sysfs, int *old_val)
{
    *had_sysfs = 0;
    *old_val = 0;
    const char *base = strrchr(part_dev, '/');
    if (!base) return 0;
    base++;

    char sys_part[PATH_MAX];
    snprintf(sys_part, sizeof(sys_part), "/sys/class/block/%s", base);
    char real_sys[PATH_MAX];
    if (!realpath(sys_part, real_sys)) return 0;

    char fro_path[PATH_MAX];
    snprintf(fro_path, sizeof(fro_path), "%s/force_ro", real_sys);
    if (access(fro_path, F_OK) != 0) {
        char *slash = strrchr(real_sys, '/');
        if (!slash) return 0;
        *slash = '\0';
        snprintf(fro_path, sizeof(fro_path), "%s/force_ro", real_sys);
        if (access(fro_path, F_OK) != 0) return 0;
    }

    int fd = open(fro_path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    char cur[8] = {0};
    ssize_t n = read(fd, cur, sizeof(cur) - 1);
    if (n > 0) {
        *had_sysfs = 1;
        *old_val = atoi(cur);
        if (*old_val != new_val) {
            lseek(fd, 0, SEEK_SET);
            dprintf(fd, "%d\n", new_val);
        }
    }
    close(fd);
    return 0;
}

static void prepare_block_rw(const char *part_dev, int *out_had_fro, int *out_old_fro, int *out_old_blkro)
{
    *out_had_fro = 0;
    *out_old_fro = 0;
    *out_old_blkro = 0;
    (void)toggle_force_ro_if_exists(part_dev, 0, out_had_fro, out_old_fro);

    int rfd = open(part_dev, O_RDONLY | O_CLOEXEC);
    if (rfd >= 0) {
        int cur_ro = 0;
        if (ioctl(rfd, BLKROGET, &cur_ro) == 0 && cur_ro != 0) {
            *out_old_blkro = cur_ro;
            int zero = 0;
            if (ioctl(rfd, BLKROSET, &zero) == 0) {
                log_msg("INFO", "Cleared BLKROSET on %s (was %d)", part_dev, cur_ro);
            } else {
                log_msg("WARN", "BLKROSET(0) failed on %s: %s", part_dev, strerror(errno));
            }
        }
        close(rfd);
    }
}

static void restore_block_ro(const char *part_dev, int had_fro, int old_fro, int old_blkro)
{
    if (old_blkro != 0) {
        int rfd = open(part_dev, O_RDONLY | O_CLOEXEC);
        if (rfd >= 0) {
            (void)ioctl(rfd, BLKROSET, &old_blkro);
            close(rfd);
        }
    }
    if (had_fro && old_fro != 0) {
        int dummy_h = 0, dummy_o = 0;
        (void)toggle_force_ro_if_exists(part_dev, old_fro, &dummy_h, &dummy_o);
    }
}

static int atomic_backup_partition(const char *part_dev, const char *dst_path, char *err, size_t err_sz)
{
    int sfd = open(part_dev, O_RDONLY | O_CLOEXEC);
    if (sfd < 0) {
        snprintf(err, err_sz, "open %s failed: %s", part_dev, strerror(errno));
        return -1;
    }
    uint64_t sz = 0;
    if (get_fd_byte_size(sfd, &sz) != 0 || sz == 0) {
        close(sfd);
        snprintf(err, err_sz, "stat %s failed", part_dev);
        return -1;
    }

    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp", dst_path);
    int dfd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (dfd < 0) {
        close(sfd);
        snprintf(err, err_sz, "create %s failed: %s", tmp, strerror(errno));
        return -1;
    }
    if (copy_fd_region(sfd, 0, dfd, 0, sz) != 0 || fsync(dfd) != 0) {
        close(dfd);
        close(sfd);
        unlink(tmp);
        snprintf(err, err_sz, "copy %s -> %s failed", part_dev, tmp);
        return -1;
    }
    close(dfd);
    close(sfd);

    uint8_t sha[32];
    int vfd = open(tmp, O_RDONLY | O_CLOEXEC);
    if (vfd < 0 || pabl_sha256_fd(vfd, 0, sz, sha) != 0) {
        if (vfd >= 0) close(vfd);
        unlink(tmp);
        snprintf(err, err_sz, "hash backup %s failed", tmp);
        return -1;
    }
    close(vfd);

    if (rename(tmp, dst_path) != 0) {
        unlink(tmp);
        snprintf(err, err_sz, "rename backup %s failed: %s", dst_path, strerror(errno));
        return -1;
    }
    if (write_sha256_sidecar(dst_path, sha) != 0) {
        snprintf(err, err_sz, "write sidecar for %s failed", dst_path);
        return -1;
    }
    return 0;
}

static int write_file_to_block_verified(const char *src_path, const char *part_dev,
                                        const uint8_t expected_sha[32], char *err, size_t err_sz)
{
    int sfd = open(src_path, O_RDONLY | O_CLOEXEC);
    if (sfd < 0) {
        snprintf(err, err_sz, "open %s failed: %s", src_path, strerror(errno));
        return -1;
    }
    uint64_t src_sz = 0;
    if (get_fd_byte_size(sfd, &src_sz) != 0 || src_sz == 0) {
        close(sfd);
        snprintf(err, err_sz, "stat %s failed", src_path);
        return -1;
    }

    int had_fro = 0, old_fro = 0, old_blkro = 0;
    prepare_block_rw(part_dev, &had_fro, &old_fro, &old_blkro);

    int dfd = open(part_dev, O_RDWR | O_CLOEXEC);
    if (dfd < 0) {
        restore_block_ro(part_dev, had_fro, old_fro, old_blkro);
        close(sfd);
        snprintf(err, err_sz, "open block %s rw failed: %s", part_dev, strerror(errno));
        return -1;
    }
    uint64_t dst_sz = 0;
    if (get_fd_byte_size(dfd, &dst_sz) != 0 || src_sz != dst_sz) {
        close(dfd);
        close(sfd);
        restore_block_ro(part_dev, had_fro, old_fro, old_blkro);
        snprintf(err, err_sz, "size mismatch writing %s (%llu) -> %s (%llu)",
                 src_path, (unsigned long long)src_sz, part_dev, (unsigned long long)dst_sz);
        return -1;
    }

    int rc = copy_fd_region(sfd, 0, dfd, 0, src_sz);
    if (rc == 0 && fsync(dfd) != 0) rc = -1;
    close(sfd);

    uint8_t rb_sha[32];
    if (rc == 0) {
        (void)ioctl(dfd, BLKFLSBUF, 0);
        if (pabl_sha256_fd(dfd, 0, src_sz, rb_sha) != 0 || memcmp(rb_sha, expected_sha, 32) != 0) {
            rc = -1;
            snprintf(err, err_sz, "readback sha256 mismatch on %s", part_dev);
        }
    } else {
        snprintf(err, err_sz, "write failed on %s: %s", part_dev, strerror(errno));
    }
    close(dfd);
    restore_block_ro(part_dev, had_fro, old_fro, old_blkro);
    return rc;
}

static int resolve_ksud_path(char *out, size_t out_sz)
{
    static const char *cands[] = { "/data/adb/ksud", "/data/adb/ksu/bin/ksud" };
    for (size_t i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
        if (access(cands[i], X_OK) == 0) {
            snprintf(out, out_sz, "%s", cands[i]);
            return 0;
        }
    }
    return -1;
}

static int is_valid_kmi_str(const char *s)
{
    if (!s || strncmp(s, "android", 7) != 0) return 0;
    int has_dash = 0, has_dot = 0;
    size_t len = strlen(s);
    if (len < 10 || len >= 64) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '-') has_dash = 1;
        else if (c == '.') has_dot = 1;
        else if (!isalnum(c) && c != '_') return 0;
    }
    return (has_dash && has_dot);
}

static int detect_ksud_kmi(const char *ksud_path, char *out_kmi, size_t out_sz, char *err, size_t err_sz)
{
    if (g_cfg.ksud_kmi[0] != '\0' && strcmp(g_cfg.ksud_kmi, "auto") != 0) {
        if (!is_valid_kmi_str(g_cfg.ksud_kmi)) {
            snprintf(err, err_sz, "invalid ksud_kmi '%s' in config.conf", g_cfg.ksud_kmi);
            return -1;
        }
        snprintf(out_kmi, out_sz, "%s", g_cfg.ksud_kmi);
        return 0;
    }

    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            close(pfd[0]);
            dup2(pfd[1], STDOUT_FILENO);
            close(pfd[1]);
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, STDIN_FILENO);
                dup2(dn, STDERR_FILENO);
                close(dn);
            }
            char *argv[] = { (char *)ksud_path, (char *)"boot-info", (char *)"current-kmi", NULL };
            execv(ksud_path, argv);
            _exit(127);
        }
        close(pfd[1]);
        char buf[128] = {0};
        size_t total = 0;
        while (total + 1 < sizeof(buf)) {
            ssize_t n = read(pfd[0], buf + total, sizeof(buf) - 1 - total);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            total += (size_t)n;
        }
        close(pfd[0]);
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        if (WIFEXITED(st) && WEXITSTATUS(st) == 0) {
            char *t = trim_ws(buf);
            if (is_valid_kmi_str(t)) {
                snprintf(out_kmi, out_sz, "%s", t);
                return 0;
            }
        }
    }

    struct utsname uts;
    if (uname(&uts) == 0) {
        unsigned int maj = 0, min = 0;
        const char *andr = strstr(uts.release, "-android");
        if (sscanf(uts.release, "%u.%u", &maj, &min) == 2 && andr != NULL) {
            const char *gp = andr + 8;
            unsigned int gen = 0;
            if (isdigit((unsigned char)*gp)) {
                while (isdigit((unsigned char)*gp)) {
                    gen = gen * 10U + (unsigned int)(*gp - '0');
                    gp++;
                }
                char cand[64];
                snprintf(cand, sizeof(cand), "android%u-%u.%u", gen, maj, min);
                if (is_valid_kmi_str(cand)) {
                    snprintf(out_kmi, out_sz, "%s", cand);
                    return 0;
                }
            }
        }
    }

    snprintf(err, err_sz, "cannot detect KMI for ksud boot-patch (set ksud_kmi in config.conf)");
    return -1;
}

static void cleanup_dir_files(const char *dir_path)
{
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        unlink(full);
    }
    closedir(d);
}

static int run_ksud_ota_boot_patch(const char *ksud_path, const char *kmi, int target_slot,
                                   char *err, size_t err_sz)
{
    char ib_name[32], ib_dev[PATH_MAX];
    snprintf(ib_name, sizeof(ib_name), "init_boot%s", slot_suffix(target_slot));
    int has_ib = (resolve_real_part_dev(ib_name, ib_dev, sizeof(ib_dev)) == 0);
    int ib_had_fro = 0, ib_old_fro = 0, ib_old_blkro = 0;

    if (has_ib) {
        char bak_path[PATH_MAX];
        snprintf(bak_path, sizeof(bak_path), "%s/%s/init_boot.img",
                 PABL_STOCK_DIR, slot_name(target_slot));
        if (atomic_backup_partition(ib_dev, bak_path, err, err_sz) != 0) {
            return -1;
        }
        log_msg("INFO", "Archived stock %s -> %s", ib_name, bak_path);
        prepare_block_rw(ib_dev, &ib_had_fro, &ib_old_fro, &ib_old_blkro);
    }

    if (mkdir_p(PABL_KSUD_TMP_DIR, 0700) != 0) {
        if (has_ib) restore_block_ro(ib_dev, ib_had_fro, ib_old_fro, ib_old_blkro);
        snprintf(err, err_sz, "mkdir %s failed: %s", PABL_KSUD_TMP_DIR, strerror(errno));
        return -1;
    }
    cleanup_dir_files(PABL_KSUD_TMP_DIR);

    int lfd = open(PABL_KSUD_LOG_FILE, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    pid_t pid = fork();
    if (pid < 0) {
        if (lfd >= 0) close(lfd);
        if (has_ib) restore_block_ro(ib_dev, ib_had_fro, ib_old_fro, ib_old_blkro);
        snprintf(err, err_sz, "fork for ksud failed: %s", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        setenv("PATH", "/data/adb/ksu/bin:/system/bin:/vendor/bin:/sbin", 1);
        if (chdir(PABL_KSUD_TMP_DIR) != 0) {
            _exit(125);
        }
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            close(dn);
        }
        if (lfd >= 0) {
            dup2(lfd, STDOUT_FILENO);
            dup2(lfd, STDERR_FILENO);
            close(lfd);
        }
        char *argv[] = {
            (char *)ksud_path,
            (char *)"boot-patch",
            (char *)"--ota",
            (char *)"--kmi",
            (char *)kmi,
            (char *)"--flash",
            NULL
        };
        execv(ksud_path, argv);
        _exit(127);
    }

    if (lfd >= 0) close(lfd);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

    if (has_ib) {
        restore_block_ro(ib_dev, ib_had_fro, ib_old_fro, ib_old_blkro);
    }
    cleanup_dir_files(PABL_KSUD_TMP_DIR);

    char last_line[256] = {0};
    FILE *fp = fopen(PABL_KSUD_LOG_FILE, "r");
    if (fp) {
        char line[256];
        while (fgets(line, sizeof(line), fp)) {
            char *t = trim_ws(line);
            if (*t) snprintf(last_line, sizeof(last_line), "%s", t);
        }
        fclose(fp);
    }

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        int rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        snprintf(err, err_sz, "ksud boot-patch --ota --kmi %s --flash failed (rc=%d): %s",
                 kmi, rc, last_line[0] ? last_line : "see logs/ksud_patch.log");
        return -1;
    }

    log_msg("INFO", "ksud boot-patch --ota --kmi %s --flash succeeded (%s)",
            kmi, last_line[0] ? last_line : "done");
    return 0;
}

static int handle_migrate(int target_slot, char *err, size_t err_sz)
{
    pthread_mutex_lock(&g_mig_lock);
    acquire_wakelock(1);

    if (target_slot != 0 && target_slot != 1) {
        snprintf(err, err_sz, "invalid target_slot %d", target_slot);
        goto fail;
    }
    if (target_slot == g_active_slot) {
        /* update_engine calls setActiveBootSlot(current_active_slot) inside ResetStatus()
         * after a cancelled or failed OTA; pass through without touching baselines/partitions. */
        log_msg("INFO", "setActiveBootSlot(%d) targets current active slot %s -> passthrough (reset/cancel)",
                target_slot, slot_suffix(g_active_slot));
        acquire_wakelock(0);
        pthread_mutex_unlock(&g_mig_lock);
        return 0;
    }
    if (!g_holes_ready) {
        snprintf(err, err_sz, "shadow GPT hole loop devices were not initialized");
        goto fail;
    }

    log_msg("INFO", "=== MIGRATE %s -> %s started ===",
            slot_suffix(g_active_slot), slot_suffix(target_slot));

    /* 1. Pre-flight validate all pinned images */
    uint8_t pinned_shas[MAX_PINNED_PARTS][32];
    char pinned_paths[MAX_PINNED_PARTS][PATH_MAX];
    char target_devs[MAX_PINNED_PARTS][PATH_MAX];
    for (size_t i = 0; i < g_cfg.pinned_count; i++) {
        const pinned_part_cfg_t *pc = &g_cfg.pinned[i];
        snprintf(pinned_paths[i], sizeof(pinned_paths[i]), "%s/%s.img", PABL_PINNED_DIR, pc->part_base);
        if (verify_optional_sha256_sidecar(pinned_paths[i], pinned_shas[i], err, err_sz) != 0) {
            goto fail;
        }
        char part_slot[64];
        snprintf(part_slot, sizeof(part_slot), "%s%s", pc->part_base, slot_suffix(target_slot));
        if (resolve_real_part_dev(part_slot, target_devs[i], sizeof(target_devs[i])) != 0) {
            snprintf(err, err_sz, "cannot resolve target partition %s", part_slot);
            goto fail;
        }
        struct stat pst;
        if (stat(pinned_paths[i], &pst) != 0) {
            snprintf(err, err_sz, "cannot stat %s", pinned_paths[i]);
            goto fail;
        }
        int dfd = open(target_devs[i], O_RDONLY | O_CLOEXEC);
        uint64_t dsz = 0;
        if (dfd < 0 || get_fd_byte_size(dfd, &dsz) != 0 || (uint64_t)pst.st_size != dsz) {
            if (dfd >= 0) close(dfd);
            snprintf(err, err_sz, "pinned %s size (%lld) != target %s size (%llu)",
                     pinned_paths[i], (long long)pst.st_size, part_slot, (unsigned long long)dsz);
            goto fail;
        }
        close(dfd);
    }

    char ksud_path[PATH_MAX] = {0};
    char ksud_kmi[64] = {0};
    if (g_cfg.ksud_patch_ota) {
        if (resolve_ksud_path(ksud_path, sizeof(ksud_path)) != 0) {
            snprintf(err, err_sz, "ksud binary not found (/data/adb/ksud or /data/adb/ksu/bin/ksud)");
            goto fail;
        }
        if (detect_ksud_kmi(ksud_path, ksud_kmi, sizeof(ksud_kmi), err, err_sz) != 0) {
            goto fail;
        }
        log_msg("INFO", "Pre-flight ksud ready: %s (kmi=%s)", ksud_path, ksud_kmi);
    }

    /* 2. Prepare front PABL-FB buffer and expected OEM pubkey from active slot */
    char act_boot_name[32], tgt_boot_name[32];
    char act_boot_dev[PATH_MAX], tgt_boot_dev[PATH_MAX];
    snprintf(act_boot_name, sizeof(act_boot_name), "boot%s", slot_suffix(g_active_slot));
    snprintf(tgt_boot_name, sizeof(tgt_boot_name), "boot%s", slot_suffix(target_slot));
    if (resolve_real_part_dev(act_boot_name, act_boot_dev, sizeof(act_boot_dev)) != 0 ||
        resolve_real_part_dev(tgt_boot_name, tgt_boot_dev, sizeof(tgt_boot_dev)) != 0) {
        snprintf(err, err_sz, "cannot resolve boot_a / boot_b block devices");
        goto fail;
    }

    uint8_t expected_pk[32];
    int has_expected_pk = 0;
    uint8_t *front_buf = NULL;
    size_t front_len = 0;

    {
        int afd = open(act_boot_dev, O_RDONLY | O_CLOEXEC);
        if (afd < 0) {
            snprintf(err, err_sz, "cannot open active %s", act_boot_dev);
            goto fail;
        }
        pabl_trailing_boot_meta_t act_meta;
        uint64_t front_end = 0;
        if (pabl_inspect_phys_boot_fd(afd, &act_meta, &front_end, &has_expected_pk,
                                      expected_pk, err, err_sz) != 0) {
            close(afd);
            goto fail;
        }
        if (!g_cfg.use_pinned_pabl_fb) {
            front_len = (size_t)front_end;
            front_buf = malloc(front_len);
            if (!front_buf) {
                close(afd);
                snprintf(err, err_sz, "oom allocating front PABL-FB");
                goto fail;
            }
            size_t done = 0;
            while (done < front_len) {
                ssize_t n = pread(afd, front_buf + done, front_len - done, (off_t)done);
                if (n <= 0) {
                    if (n < 0 && errno == EINTR) continue;
                    free(front_buf);
                    close(afd);
                    snprintf(err, err_sz, "failed reading front PABL-FB from %s", act_boot_dev);
                    goto fail;
                }
                done += (size_t)n;
            }
        }
        close(afd);
    }

    if (g_cfg.use_pinned_pabl_fb) {
        char ppath[PATH_MAX];
        snprintf(ppath, sizeof(ppath), "%s/pabl_fb.img", PABL_PINNED_DIR);
        uint8_t p_sha[32];
        if (verify_optional_sha256_sidecar(ppath, p_sha, err, sizeof(err)) != 0) {
            goto fail;
        }
        int pfd = open(ppath, O_RDONLY | O_CLOEXEC);
        uint64_t psz = 0;
        if (pfd < 0 || get_fd_byte_size(pfd, &psz) != 0 || psz > PABL_BOOT_META_OFFSET) {
            if (pfd >= 0) close(pfd);
            snprintf(err, err_sz, "invalid pinned pabl_fb.img");
            goto fail;
        }
        front_len = (size_t)psz;
        front_buf = malloc(front_len);
        if (!front_buf || read(pfd, front_buf, front_len) != (ssize_t)front_len) {
            free(front_buf);
            close(pfd);
            snprintf(err, err_sz, "failed reading pinned pabl_fb.img");
            goto fail;
        }
        close(pfd);
    }

    /* 3. Flush modified GPT holes to /dev/block/sde */
    {
        int sde_had_fro = 0, sde_old_fro = 0, sde_old_blkro = 0;
        prepare_block_rw(PABL_LUN4_DEV, &sde_had_fro, &sde_old_fro, &sde_old_blkro);
        int sde_fd = open(PABL_LUN4_DEV, O_RDWR | O_CLOEXEC);
        if (sde_fd < 0) {
            restore_block_ro(PABL_LUN4_DEV, sde_had_fro, sde_old_fro, sde_old_blkro);
            free(front_buf);
            snprintf(err, err_sz, "open %s rw failed: %s", PABL_LUN4_DEV, strerror(errno));
            goto fail;
        }
        for (size_t i = 0; i < g_loop_count; i++) {
            shadow_loop_t *sl = &g_loops[i];
            if (!sl->is_hole) continue;
            const pabl_gpt_hole_def_t *h = &PABL_GPT_HOLES[sl->hole_index];
            uint64_t byte_len = h->num_lbas * PABL_SECTOR_SIZE;

            int lfd = open(sl->loop_dev, O_RDONLY | O_CLOEXEC);
            if (lfd >= 0) {
                (void)ioctl(lfd, BLKFLSBUF, 0);
                close(lfd);
            }
            int bfd = open(sl->backing_path, O_RDONLY | O_CLOEXEC);
            if (bfd < 0) {
                close(sde_fd);
                restore_block_ro(PABL_LUN4_DEV, sde_had_fro, sde_old_fro, sde_old_blkro);
                free(front_buf);
                snprintf(err, err_sz, "open hole backing %s failed", sl->backing_path);
                goto fail;
            }
            uint8_t cur_sha[32];
            if (pabl_sha256_fd(bfd, 0, byte_len, cur_sha) != 0) {
                close(bfd);
                close(sde_fd);
                restore_block_ro(PABL_LUN4_DEV, sde_had_fro, sde_old_fro, sde_old_blkro);
                free(front_buf);
                snprintf(err, err_sz, "hash hole %s failed", h->name);
                goto fail;
            }
            if (memcmp(cur_sha, sl->init_sha256, 32) != 0) {
                if (copy_fd_region(bfd, 0, sde_fd, h->first_lba * PABL_SECTOR_SIZE, byte_len) != 0 ||
                    fsync(sde_fd) != 0) {
                    close(bfd);
                    close(sde_fd);
                    restore_block_ro(PABL_LUN4_DEV, sde_had_fro, sde_old_fro, sde_old_blkro);
                    free(front_buf);
                    snprintf(err, err_sz, "flush hole %s -> sde LBA %llu failed",
                             h->name, (unsigned long long)h->first_lba);
                    goto fail;
                }
                (void)ioctl(sde_fd, BLKFLSBUF, 0);
                uint8_t rb_sha[32];
                if (pabl_sha256_fd(sde_fd, h->first_lba * PABL_SECTOR_SIZE, byte_len, rb_sha) != 0 ||
                    memcmp(rb_sha, cur_sha, 32) != 0) {
                    close(bfd);
                    close(sde_fd);
                    restore_block_ro(PABL_LUN4_DEV, sde_had_fro, sde_old_fro, sde_old_blkro);
                    free(front_buf);
                    snprintf(err, err_sz, "readback verify failed on GPT hole %s", h->name);
                    goto fail;
                }
                memcpy(sl->init_sha256, cur_sha, 32);
                log_msg("INFO", "Flushed & verified modified GPT hole %s -> sde LBA %llu",
                        h->name, (unsigned long long)h->first_lba);
            }
            close(bfd);
        }
        close(sde_fd);
        restore_block_ro(PABL_LUN4_DEV, sde_had_fro, sde_old_fro, sde_old_blkro);
    }

    /* 4. Archive pure stock target pinned partitions (abl, xbl) before overwriting */
    for (size_t i = 0; i < g_cfg.pinned_count; i++) {
        char bak_path[PATH_MAX];
        snprintf(bak_path, sizeof(bak_path), "%s/%s/%s.img",
                 PABL_STOCK_DIR, slot_name(target_slot), g_cfg.pinned[i].part_base);
        if (atomic_backup_partition(target_devs[i], bak_path, err, err_sz) != 0) {
            free(front_buf);
            goto fail;
        }
        log_msg("INFO", "Archived stock %s%s -> %s",
                g_cfg.pinned[i].part_base, slot_suffix(target_slot), bak_path);
    }
    write_baseline_meta(target_slot, "CLEAN", "ota_auto_archive", "ota_pending");

    /* 5. Migrate PABL-FB + lossless TrailingBoot to target boot_<target> via staging file */
    {
        char stage_boot[PATH_MAX];
        snprintf(stage_boot, sizeof(stage_boot), "%s/stage_stock_boot.img", PABL_WORK_DIR);
        if (atomic_backup_partition(tgt_boot_dev, stage_boot, err, err_sz) != 0) {
            free(front_buf);
            goto fail;
        }

        int boot_had_fro = 0, boot_old_fro = 0, boot_old_blkro = 0;
        prepare_block_rw(tgt_boot_dev, &boot_had_fro, &boot_old_fro, &boot_old_blkro);

        int sfd = open(stage_boot, O_RDONLY | O_CLOEXEC);
        int tfd = open(tgt_boot_dev, O_RDWR | O_CLOEXEC);
        uint8_t recon_sha[32];
        int rc = -1;
        if (sfd >= 0 && tfd >= 0) {
            rc = pabl_pack_lossless_trailing_boot(
                front_buf, front_len, sfd, tfd,
                (g_cfg.check_oem_pubkey && has_expected_pk) ? expected_pk : NULL,
                recon_sha, err, err_sz);
        } else {
            snprintf(err, err_sz, "open stage/target boot failed: %s", strerror(errno));
        }
        if (tfd >= 0) close(tfd);
        restore_block_ro(tgt_boot_dev, boot_had_fro, boot_old_fro, boot_old_blkro);
        if (sfd >= 0) close(sfd);
        unlink(stage_boot);
        {
            char sidecar[PATH_MAX];
            snprintf(sidecar, sizeof(sidecar), "%s.sha256", stage_boot);
            unlink(sidecar);
        }
        free(front_buf);
        front_buf = NULL;

        if (rc != 0) {
            goto fail;
        }
        char hex[65];
        pabl_sha256_hex(recon_sha, hex);
        log_msg("INFO", "Migrated PABL-FB + lossless TrailingBoot to %s (verified stock sha256=%s)",
                tgt_boot_name, hex);
    }

    /* 6. Backfill pinned NO_AVB abl & xbl into target slot */
    for (size_t i = 0; i < g_cfg.pinned_count; i++) {
        if (write_file_to_block_verified(pinned_paths[i], target_devs[i],
                                         pinned_shas[i], err, err_sz) != 0) {
            goto fail;
        }
        log_msg("INFO", "Backfilled pinned %s -> %s (%s) & verified sha256",
                pinned_paths[i], target_devs[i], g_cfg.pinned[i].part_base);
    }

    /* 6b. Archive stock init_boot_<target> & run mandatory KernelSU OTA patch */
    if (g_cfg.ksud_patch_ota) {
        if (run_ksud_ota_boot_patch(ksud_path, ksud_kmi, target_slot, err, err_sz) != 0) {
            goto fail;
        }
    }

    /* 7. Record migration completion */
    {
        int mfd = open(PABL_LAST_MIG_FILE, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (mfd >= 0) {
            dprintf(mfd, "from=%s\nto=%s\ntime=%lld\nstatus=OK\n",
                    slot_suffix(g_active_slot), slot_suffix(target_slot), (long long)time(NULL));
            fsync(mfd);
            close(mfd);
        }
    }

    clear_last_error();
    update_module_prop_description(slot_suffix(target_slot));
    log_msg("INFO", "=== MIGRATE -> %s SUCCEEDED ===", slot_suffix(target_slot));
    acquire_wakelock(0);
    pthread_mutex_unlock(&g_mig_lock);
    return 0;

fail:
    record_last_error(err);
    update_module_prop_description(NULL);
    log_msg("ERROR", "=== MIGRATE FAILED (fail-closed): %s ===", err);
    acquire_wakelock(0);
    pthread_mutex_unlock(&g_mig_lock);
    return -1;
}

static void *client_thread(void *arg)
{
    int cfd = (int)(intptr_t)arg;
    struct ucred cred;
    socklen_t clen = sizeof(cred);
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) != 0 || cred.uid != 0) {
        const char *msg = "ERR unauthorized peer\n";
        (void)write(cfd, msg, strlen(msg));
        close(cfd);
        return NULL;
    }

    char req[256] = {0};
    ssize_t n = read(cfd, req, sizeof(req) - 1);
    if (n <= 0) {
        close(cfd);
        return NULL;
    }
    req[n] = '\0';
    char *cmd = trim_ws(req);

    if (strncmp(cmd, "PREPARE_NS ", 11) == 0) {
        pid_t pid = (pid_t)atoi(cmd + 11);
        if (pid <= 1 || handle_prepare_ns(pid) != 0) {
            const char *msg = "ERR prepare_ns failed\n";
            (void)write(cfd, msg, strlen(msg));
        } else {
            const char *msg = "OK\n";
            (void)write(cfd, msg, strlen(msg));
        }
    } else if (strncmp(cmd, "MIGRATE ", 8) == 0) {
        int slot = atoi(cmd + 8);
        char err[384] = {0};
        if (handle_migrate(slot, err, sizeof(err)) != 0) {
            char resp[448];
            snprintf(resp, sizeof(resp), "ERR %s\n", err[0] ? err : "migration failed");
            (void)write(cfd, resp, strlen(resp));
        } else {
            const char *msg = "OK\n";
            (void)write(cfd, msg, strlen(msg));
        }
    } else if (strcmp(cmd, "PING") == 0) {
        const char *msg = "OK PONG\n";
        (void)write(cfd, msg, strlen(msg));
    } else {
        const char *msg = "ERR unknown command\n";
        (void)write(cfd, msg, strlen(msg));
    }

    close(cfd);
    return NULL;
}

static void on_sig(int sig)
{
    (void)sig;
    g_running = 0;
}

static int sync_misc_rtc_anchor(const char *misc_override, int force_write, int quiet_kmsg);

#ifdef __ANDROID__
static void powerctl_read_cb(void *cookie, const char *name, const char *value, uint32_t serial)
{
    (void)name;
    (void)serial;
    char *out = (char *)cookie;
    if (out && value) {
        snprintf(out, PROP_VALUE_MAX, "%s", value);
    }
}

static int check_prop_nonempty(const prop_info **ppi, const char *prop_name,
                               char *out, size_t out_sz)
{
    if (*ppi == NULL) {
        *ppi = __system_property_find(prop_name);
    }
    if (*ppi == NULL) {
        return 0;
    }
    out[0] = '\0';
    __system_property_read_callback(*ppi, powerctl_read_cb, out);
    (void)out_sz;
    return out[0] != '\0';
}

static void *powerctl_watch_thread(void *arg)
{
    (void)arg;
    const prop_info *pi_powerctl = NULL;
    const prop_info *pi_shutdown = NULL;
    const prop_info *pi_vold = NULL;
    uint32_t area_serial = 0;
    int saw_vold_running = 0;

    while (g_running) {
        char val[PROP_VALUE_MAX] = {0};
        const char *trigger_name = NULL;

        if (check_prop_nonempty(&pi_powerctl, "sys.powerctl", val, sizeof(val))) {
            trigger_name = "sys.powerctl";
        } else if (check_prop_nonempty(&pi_shutdown, "sys.shutdown.requested", val, sizeof(val))) {
            trigger_name = "sys.shutdown.requested";
        } else if (check_prop_nonempty(&pi_vold, "init.svc.vold", val, sizeof(val))) {
            if (strcmp(val, "running") == 0) {
                saw_vold_running = 1;
            } else if (saw_vold_running) {
                trigger_name = "init.svc.vold";
            }
        }

        if (trigger_name != NULL) {
            log_kmsg_only("pabl_otad: shutdown trigger (%s='%s') detected, detaching loops and exiting\n",
                          trigger_name, val);
            g_running = 0;
            int fd = g_listen_fd;
            if (fd >= 0) shutdown(fd, SHUT_RDWR);
            kill(getpid(), SIGTERM);
            break;
        }

        struct timespec ts = { 1, 0 };
        uint32_t next_serial = area_serial;
        if (__system_property_wait(NULL, area_serial, &next_serial, &ts)) {
            area_serial = next_serial;
        }
    }
    return NULL;
}
#endif

static int run_daemon(void)
{
    (void)chdir("/");
    ensure_dirs();
    load_config();
    g_active_slot = detect_active_slot();
    if (g_active_slot < 0) {
        log_msg("ERROR", "cannot detect active boot slot");
        return 1;
    }
    log_msg("INFO", "pabl_otad starting (active_slot=%s, pinned=%zu)",
            slot_suffix(g_active_slot), g_cfg.pinned_count);

    (void)capture_pinned_from_active(0, 1);

    g_holes_ready = 0;
    if (setup_shadow_devices() != 0) {
        log_msg("ERROR", "setup_shadow_devices failed; continuing socket listener for update_engine bind-mount (MIGRATE fail-closed)");
        record_last_error("shadow loop setup failed");
        update_module_prop_description(NULL);
    } else {
        g_holes_ready = 1;
        clear_last_error();
        update_module_prop_description(NULL);
    }

    unlink(PABL_SOCK_PATH);
    int sfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sfd < 0) {
        log_msg("ERROR", "socket failed: %s", strerror(errno));
        return 1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", PABL_SOCK_PATH);
    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(sfd, 16) != 0) {
        log_msg("ERROR", "bind/listen %s failed: %s", PABL_SOCK_PATH, strerror(errno));
        close(sfd);
        return 1;
    }
    chmod(PABL_SOCK_PATH, 0600);
    (void)lsetxattr(PABL_SOCK_PATH, "security.selinux", "u:object_r:device:s0", sizeof("u:object_r:device:s0"), 0);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* no SA_RESTART so SIGTERM interrupts accept4() immediately */
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    g_listen_fd = sfd;
#ifdef __ANDROID__
    {
        pthread_t pth;
        pthread_attr_t pattr;
        pthread_attr_init(&pattr);
        pthread_attr_setdetachstate(&pattr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&pth, &pattr, powerctl_watch_thread, NULL) != 0) {
            log_msg("WARN", "failed to start sys.powerctl watcher thread");
        }
        pthread_attr_destroy(&pattr);
    }
#endif

    log_msg("INFO", "listening on %s", PABL_SOCK_PATH);

    while (g_running) {
        int cfd = accept4(sfd, NULL, NULL, SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR) {
                if (!g_running) break;
                continue;
            }
            break;
        }
        pthread_t th;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &attr, client_thread, (void *)(intptr_t)cfd) != 0) {
            close(cfd);
        }
        pthread_attr_destroy(&attr);
    }

    g_listen_fd = -1;
    close(sfd);
    unlink(PABL_SOCK_PATH);
    pthread_mutex_lock(&g_mig_lock);
    detach_stale_loops();
    pthread_mutex_unlock(&g_mig_lock);
    (void)sync_misc_rtc_anchor(NULL, 0, 1);
    log_kmsg_only("pabl_otad: clean shutdown complete\n");
    return 0;
}

static int cmd_verify_boot(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "open %s failed: %s\n", path, strerror(errno));
        return 1;
    }

    pabl_trailing_boot_meta_t meta;
    uint64_t front_end = 0;
    int has_pk = 0;
    uint8_t pk[32];
    char err[256] = {0};

    if (pabl_inspect_phys_boot_fd(fd, &meta, &front_end, &has_pk, pk, err, sizeof(err)) == 0) {
        char pk_hex[65] = "none";
        if (has_pk) pabl_sha256_hex(pk, pk_hex);
        printf("Physical PABL-FB + TrailingBoot: %s\n", path);
        printf("  front_payload_end : 0x%llx (%llu B)\n",
               (unsigned long long)front_end, (unsigned long long)front_end);
        printf("  pabt_version      : %u\n", meta.version);
        printf("  payload_offset    : 0x%llx\n", (unsigned long long)meta.payload_offset);
        printf("  payload_size      : 0x%llx (%llu B)\n",
               (unsigned long long)meta.payload_size, (unsigned long long)meta.payload_size);
        printf("  flags             : 0x%x%s\n", meta.flags,
               (meta.flags & PABL_TB_FLAG_LOSSLESS_AVB) ? " (LOSSLESS_AVB)" : " (LEGACY_V1)");
        printf("  orig_image_size   : 0x%llx\n", (unsigned long long)meta.orig_image_size);
        printf("  orig_vbmeta_off   : 0x%llx\n", (unsigned long long)meta.orig_vbmeta_offset);
        printf("  orig_part_size    : 0x%llx\n", (unsigned long long)meta.orig_partition_size);
        printf("  oem_pubkey_sha256 : %s\n", pk_hex);

        if (meta.flags & PABL_TB_FLAG_LOSSLESS_AVB) {
            uint8_t rsha[32];
            if (pabl_reconstruct_stock_boot_fd(fd, -1, rsha, err, sizeof(err)) == 0) {
                char rhex[65];
                pabl_sha256_hex(rsha, rhex);
                printf("  lossless_stock_sha: %s (VERIFIED)\n", rhex);
            } else {
                printf("  lossless_recon    : FAILED (%s)\n", err);
            }
        }
        close(fd);
        return 0;
    }

    pabl_boot_avb_info_t info;
    if (pabl_inspect_stock_boot_fd(fd, &info, err, sizeof(err)) == 0) {
        char pk_hex[65] = "none";
        if (info.has_pubkey) pabl_sha256_hex(info.pubkey_sha256, pk_hex);
        printf("Stock Boot Image: %s\n", path);
        printf("  partition_size    : 0x%llx (%llu B)\n",
               (unsigned long long)info.partition_size, (unsigned long long)info.partition_size);
        printf("  header_version    : %u\n", info.header_version);
        printf("  pure_payload_end  : 0x%llx\n", (unsigned long long)info.pure_payload_end);
        printf("  orig_image_size   : 0x%llx\n", (unsigned long long)info.orig_image_size);
        printf("  orig_vbmeta_off   : 0x%llx\n", (unsigned long long)info.orig_vbmeta_offset);
        printf("  vbmeta_size       : 0x%llx\n", (unsigned long long)info.vbmeta_size);
        printf("  oem_pubkey_sha256 : %s\n", pk_hex);
        close(fd);
        return 0;
    }

    close(fd);
    fprintf(stderr, "verify-boot failed on %s: %s\n", path, err);
    return 1;
}

static int check_clean_stock_candidate(int slot, int active_slot, const char *part_base,
                                       const char *src_path, int native_noavb,
                                       char *err, size_t err_sz)
{
    if (!native_noavb && strncmp(src_path, "/dev/block/", 11) == 0) {
        snprintf(err, err_sz,
                 "REFUSED: dumping live %s (%s) creates a DIRTY stock baseline that breaks incremental OTA diffing! "
                 "Supply the unmodified stock image for your current OS build, use 'capture-pinned' + 1 Full OTA "
                 "to self-heal, or pass --stock-is-native-noavb if this build's stock %s natively supports NO_AVB.",
                 part_base, src_path, part_base);
        return -1;
    }

    uint8_t cand_sha[32];
    if (hash_path_sha256(src_path, cand_sha, err, err_sz) != 0) {
        return -1;
    }

    if (!native_noavb) {
        char pinned_path[PATH_MAX];
        snprintf(pinned_path, sizeof(pinned_path), "%s/%s.img", PABL_PINNED_DIR, part_base);
        uint8_t pinned_sha[32];
        if (access(pinned_path, R_OK) == 0 &&
            hash_path_sha256(pinned_path, pinned_sha, NULL, 0) == 0 &&
            memcmp(cand_sha, pinned_sha, 32) == 0) {
            snprintf(err, err_sz,
                     "REFUSED: %s matches pinned NO_AVB %s.img (dirty baseline)! "
                     "Supply unmodified stock %s for your current OS build, or rely on 1 Full OTA to self-heal.",
                     src_path, part_base, part_base);
            return -1;
        }

        if (slot == active_slot) {
            char part_slot[64], live_dev[PATH_MAX];
            snprintf(part_slot, sizeof(part_slot), "%s%s", part_base, slot_suffix(slot));
            uint8_t live_sha[32];
            if (resolve_real_part_dev(part_slot, live_dev, sizeof(live_dev)) == 0 &&
                hash_path_sha256(live_dev, live_sha, NULL, 0) == 0 &&
                memcmp(cand_sha, live_sha, 32) == 0) {
                snprintf(err, err_sz,
                         "REFUSED: %s is byte-identical to live booted %s (%s)! "
                         "Live booted %s is the replaced NO_AVB binary, not clean stock. "
                         "Use 'capture-pinned' + 1 Full OTA to self-heal, or pass --stock-is-native-noavb if confirmed native.",
                         src_path, part_slot, live_dev, part_base);
                return -1;
            }
        }
    }
    return 0;
}

static int cmd_init_baseline(int argc, char **argv)
{
    ensure_dirs();
    load_config();
    const char *slot_arg = NULL;
    const char *stock_abl = NULL, *stock_xbl = NULL, *stock_boot = NULL;
    const char *pinned_abl = NULL, *pinned_xbl = NULL, *pinned_pabl = NULL;
    int native_noavb = 0;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--slot") == 0 && i + 1 < argc) slot_arg = argv[++i];
        else if (strcmp(argv[i], "--stock-abl") == 0 && i + 1 < argc) stock_abl = argv[++i];
        else if (strcmp(argv[i], "--stock-xbl") == 0 && i + 1 < argc) stock_xbl = argv[++i];
        else if (strcmp(argv[i], "--stock-boot") == 0 && i + 1 < argc) stock_boot = argv[++i];
        else if (strcmp(argv[i], "--pinned-abl") == 0 && i + 1 < argc) pinned_abl = argv[++i];
        else if (strcmp(argv[i], "--pinned-xbl") == 0 && i + 1 < argc) pinned_xbl = argv[++i];
        else if (strcmp(argv[i], "--pinned-pabl-fb") == 0 && i + 1 < argc) pinned_pabl = argv[++i];
        else if (strcmp(argv[i], "--stock-is-native-noavb") == 0) native_noavb = 1;
        else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 1;
        }
    }

    int active_slot = detect_active_slot();
    int target_slot = -1;
    if (slot_arg) {
        if (strcmp(slot_arg, "a") == 0 || strcmp(slot_arg, "_a") == 0) target_slot = 0;
        else if (strcmp(slot_arg, "b") == 0 || strcmp(slot_arg, "_b") == 0) target_slot = 1;
        else {
            fprintf(stderr, "invalid --slot %s (expected a or b)\n", slot_arg);
            return 1;
        }
    } else {
        target_slot = active_slot;
        if (target_slot < 0) {
            fprintf(stderr, "cannot auto-detect active slot; specify --slot a|b\n");
            return 1;
        }
    }
    const char *sname = slot_name(target_slot);
    char err[512] = {0};

    if (!pinned_abl && !pinned_xbl) {
        (void)capture_pinned_from_active(0, 0);
    }

    if (pinned_abl) {
        char dst[PATH_MAX];
        snprintf(dst, sizeof(dst), "%s/abl.img", PABL_PINNED_DIR);
        if (atomic_backup_partition(pinned_abl, dst, err, sizeof(err)) != 0) {
            fprintf(stderr, "pinned-abl error: %s\n", err);
            return 1;
        }
        printf("Imported pinned abl -> %s\n", dst);
    }
    if (pinned_xbl) {
        char dst[PATH_MAX];
        snprintf(dst, sizeof(dst), "%s/xbl.img", PABL_PINNED_DIR);
        if (atomic_backup_partition(pinned_xbl, dst, err, sizeof(err)) != 0) {
            fprintf(stderr, "pinned-xbl error: %s\n", err);
            return 1;
        }
        printf("Imported pinned xbl -> %s\n", dst);
    }
    if (pinned_abl || pinned_xbl) {
        write_pinned_meta("user_import", -1);
    }
    if (pinned_pabl) {
        char dst[PATH_MAX];
        snprintf(dst, sizeof(dst), "%s/pabl_fb.img", PABL_PINNED_DIR);
        if (atomic_backup_partition(pinned_pabl, dst, err, sizeof(err)) != 0) {
            fprintf(stderr, "pinned-pabl-fb error: %s\n", err);
            return 1;
        }
        printf("Imported pinned pabl_fb -> %s\n", dst);
    }

    int imported_stock = 0;
    if (stock_abl) {
        if (check_clean_stock_candidate(target_slot, active_slot, "abl",
                                        stock_abl, native_noavb, err, sizeof(err)) != 0) {
            fprintf(stderr, "stock-abl error: %s\n", err);
            return 1;
        }
        char dst[PATH_MAX];
        snprintf(dst, sizeof(dst), "%s/%s/abl.img", PABL_STOCK_DIR, sname);
        if (atomic_backup_partition(stock_abl, dst, err, sizeof(err)) != 0) {
            fprintf(stderr, "stock-abl error: %s\n", err);
            return 1;
        }
        printf("Imported CLEAN stock abl -> %s\n", dst);
        imported_stock = 1;
    }
    if (stock_xbl) {
        if (check_clean_stock_candidate(target_slot, active_slot, "xbl",
                                        stock_xbl, native_noavb, err, sizeof(err)) != 0) {
            fprintf(stderr, "stock-xbl error: %s\n", err);
            return 1;
        }
        char dst[PATH_MAX];
        snprintf(dst, sizeof(dst), "%s/%s/xbl.img", PABL_STOCK_DIR, sname);
        if (atomic_backup_partition(stock_xbl, dst, err, sizeof(err)) != 0) {
            fprintf(stderr, "stock-xbl error: %s\n", err);
            return 1;
        }
        printf("Imported CLEAN stock xbl -> %s\n", dst);
        imported_stock = 1;
    }
    if (stock_boot) {
        char dst[PATH_MAX];
        snprintf(dst, sizeof(dst), "%s/%s/boot.img", PABL_STOCK_DIR, sname);
        if (atomic_backup_partition(stock_boot, dst, err, sizeof(err)) != 0) {
            fprintf(stderr, "stock-boot error: %s\n", err);
            return 1;
        }
        printf("Imported stock boot -> %s\n", dst);
    }

    if (imported_stock) {
        char clean_reason[128] = {0};
        char fp[256] = {0};
        get_build_fingerprint(fp, sizeof(fp));
        write_baseline_meta(target_slot, "CLEAN",
                            native_noavb ? "native_noavb_confirmed" : "user_clean_import", fp);
        if (is_stock_baseline_clean(target_slot, clean_reason, sizeof(clean_reason))) {
            printf("Baseline status (%s): %s\n", sname, clean_reason);
        }
        clear_last_error();
    }
    update_module_prop_description(NULL);
    return 0;
}

static int cmd_status(void);

static void read_android_prop_or_fallback(const char *prop_name, char *out, size_t out_sz)
{
    if (!out || out_sz == 0) return;
    out[0] = '\0';
#ifdef __ANDROID__
    if (__system_property_get(prop_name, out) > 0 && out[0]) {
        return;
    }
#endif
    char cmd[160];
    snprintf(cmd, sizeof(cmd), "getprop %s 2>/dev/null", prop_name);
    FILE *fp = popen(cmd, "r");
    if (fp) {
        char buf[256] = {0};
        if (fgets(buf, sizeof(buf), fp)) {
            char *t = trim_ws(buf);
            if (*t) snprintf(out, out_sz, "%s", t);
        }
        pclose(fp);
    }
}

static int parse_proc_kv_token(const char *buf, const char *key_bc, const char *key_cmd,
                               char *out, size_t out_sz)
{
    const char *p = strstr(buf, key_bc);
    if (p) {
        p += strlen(key_bc);
        while (*p && (*p == ' ' || *p == '=' || *p == '"')) p++;
        size_t i = 0;
        while (*p && *p != '"' && *p != '\n' && *p != '\r' && i + 1 < out_sz) {
            out[i++] = *p++;
        }
        out[i] = '\0';
        if (i > 0) return 0;
    }
    p = strstr(buf, key_cmd);
    if (p) {
        p += strlen(key_cmd);
        size_t i = 0;
        while (*p && !isspace((unsigned char)*p) && i + 1 < out_sz) {
            out[i++] = *p++;
        }
        out[i] = '\0';
        if (i > 0) return 0;
    }
    return -1;
}

static void detect_running_pabl_version(uint32_t *out_code, char *out_name, size_t name_sz)
{
    uint32_t code = 0;
    char code_buf[64] = {0};
    char name_buf[64] = {0};

    read_android_prop_or_fallback("ro.boot.pabl_fb.ver_code", code_buf, sizeof(code_buf));
    read_android_prop_or_fallback("ro.boot.pabl_fb.ver_name", name_buf, sizeof(name_buf));

    if (!code_buf[0] || !name_buf[0]) {
        const char *proc_paths[] = { "/proc/bootconfig", "/proc/cmdline" };
        for (size_t i = 0; i < 2; i++) {
            int fd = open(proc_paths[i], O_RDONLY | O_CLOEXEC);
            if (fd < 0) continue;
            char buf[8192];
            ssize_t n = read(fd, buf, sizeof(buf) - 1);
            close(fd);
            if (n <= 0) continue;
            buf[n] = '\0';
            if (!code_buf[0]) {
                (void)parse_proc_kv_token(buf, "androidboot.pabl_fb.ver_code",
                                          "androidboot.pabl_fb.ver_code=",
                                          code_buf, sizeof(code_buf));
            }
            if (!name_buf[0]) {
                (void)parse_proc_kv_token(buf, "androidboot.pabl_fb.ver_name",
                                          "androidboot.pabl_fb.ver_name=",
                                          name_buf, sizeof(name_buf));
            }
        }
    }

    if (code_buf[0]) {
        char *endp = NULL;
        unsigned long v = strtoul(code_buf, &endp, 10);
        if (endp != code_buf) {
            code = (uint32_t)v;
        }
    }
    if (out_code) *out_code = code;
    if (out_name && name_sz > 0) {
        snprintf(out_name, name_sz, "%s", name_buf[0] ? name_buf : "unknown");
    }
}

static void read_module_prop_meta(char *out_ver, size_t ver_sz,
                                  uint32_t *out_ver_code,
                                  char *out_update_json, size_t uj_sz)
{
    if (out_ver && ver_sz > 0) snprintf(out_ver, ver_sz, "unknown");
    if (out_ver_code) *out_ver_code = 0;
    if (out_update_json && uj_sz > 0) out_update_json[0] = '\0';

    const char *prop_path = getenv("PABL_MODULE_PROP");
    if (!prop_path || !prop_path[0]) {
        prop_path = PABL_DEFAULT_MODULE_PROP;
    }
    FILE *fp = fopen(prop_path, "r");
    if (!fp) return;

    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        char *s = trim_ws(line);
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim_ws(s);
        char *v = trim_ws(eq + 1);
        if (strcmp(k, "version") == 0 && out_ver && ver_sz > 0) {
            snprintf(out_ver, ver_sz, "%s", v);
        } else if (strcmp(k, "versionCode") == 0 && out_ver_code) {
            *out_ver_code = (uint32_t)strtoul(v, NULL, 10);
        } else if (strcmp(k, "updateJson") == 0 && out_update_json && uj_sz > 0) {
            snprintf(out_update_json, uj_sz, "%s", v);
        }
    }
    fclose(fp);
}

static int resolve_misc_target(const char *override_path, char *out_path, size_t out_sz)
{
    if (override_path && override_path[0]) {
        snprintf(out_path, out_sz, "%s", override_path);
        return 0;
    }
    return resolve_real_part_dev("misc", out_path, out_sz);
}

static int read_misc_update_hint_path(const char *misc_override, pabl_update_hint_t *out_hint,
                                      int *out_state, char *err, size_t err_sz)
{
    char path[PATH_MAX];
    if (resolve_misc_target(misc_override, path, sizeof(path)) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "cannot resolve misc partition");
        return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (err && err_sz) snprintf(err, err_sz, "open %s failed: %s", path, strerror(errno));
        return -1;
    }
    uint64_t sz = 0;
    if (get_fd_byte_size(fd, &sz) != 0 || sz < PABL_UPD_MISC_OFFSET + PABL_UPD_MISC_BLOCK_SIZE) {
        close(fd);
        if (err && err_sz) snprintf(err, err_sz, "%s too small for misc+0x2000", path);
        return -1;
    }
    int rc = pabl_read_update_hint_fd(fd, out_hint, out_state, err, err_sz);
    close(fd);
    return rc;
}

static int write_misc_update_hint_path(const char *misc_override, const pabl_update_hint_t *hint,
                                       char *err, size_t err_sz)
{
    char path[PATH_MAX];
    if (resolve_misc_target(misc_override, path, sizeof(path)) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "cannot resolve misc partition");
        return -1;
    }
    struct stat st;
    int is_blk = (stat(path, &st) == 0 && S_ISBLK(st.st_mode));
    int had_fro = 0, old_fro = 0, old_blkro = 0;
    if (is_blk) {
        prepare_block_rw(path, &had_fro, &old_fro, &old_blkro);
    }
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        if (is_blk) restore_block_ro(path, had_fro, old_fro, old_blkro);
        if (err && err_sz) snprintf(err, err_sz, "open %s R/W failed: %s", path, strerror(errno));
        return -1;
    }
    uint64_t sz = 0;
    if (get_fd_byte_size(fd, &sz) != 0 || sz < PABL_UPD_MISC_OFFSET + PABL_UPD_MISC_BLOCK_SIZE) {
        close(fd);
        if (is_blk) restore_block_ro(path, had_fro, old_fro, old_blkro);
        if (err && err_sz) snprintf(err, err_sz, "%s too small for misc+0x2000", path);
        return -1;
    }
    int rc = pabl_write_update_hint_fd(fd, hint, err, err_sz);
    close(fd);
    if (is_blk) {
        restore_block_ro(path, had_fro, old_fro, old_blkro);
    }
    return rc;
}

static int clear_misc_update_hint_path(const char *misc_override, char *err, size_t err_sz)
{
    char path[PATH_MAX];
    if (resolve_misc_target(misc_override, path, sizeof(path)) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "cannot resolve misc partition");
        return -1;
    }
    struct stat st;
    int is_blk = (stat(path, &st) == 0 && S_ISBLK(st.st_mode));
    int had_fro = 0, old_fro = 0, old_blkro = 0;
    if (is_blk) {
        prepare_block_rw(path, &had_fro, &old_fro, &old_blkro);
    }
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        if (is_blk) restore_block_ro(path, had_fro, old_fro, old_blkro);
        if (err && err_sz) snprintf(err, err_sz, "open %s R/W failed: %s", path, strerror(errno));
        return -1;
    }
    uint64_t sz = 0;
    if (get_fd_byte_size(fd, &sz) != 0 || sz < PABL_UPD_MISC_OFFSET + PABL_UPD_MISC_BLOCK_SIZE) {
        close(fd);
        if (is_blk) restore_block_ro(path, had_fro, old_fro, old_blkro);
        if (err && err_sz) snprintf(err, err_sz, "%s too small for misc+0x2000", path);
        return -1;
    }
    int rc = pabl_clear_update_hint_fd(fd, err, err_sz);
    close(fd);
    if (is_blk) {
        restore_block_ro(path, had_fro, old_fro, old_blkro);
    }
    return rc;
}

static int read_hw_rtc_raw_sec(uint32_t *out_sec)
{
    if (!out_sec) return -1;
    *out_sec = 0U;

    int sfd = open("/sys/class/rtc/rtc0/since_epoch", O_RDONLY | O_CLOEXEC);
    if (sfd >= 0) {
        char buf[64];
        ssize_t n = read(sfd, buf, sizeof(buf) - 1);
        close(sfd);
        if (n > 0) {
            buf[n] = '\0';
            char *endp = NULL;
            errno = 0;
            unsigned long long v = strtoull(buf, &endp, 10);
            if (errno == 0 && endp != buf && v > 0ULL && v <= (unsigned long long)UINT32_MAX) {
                *out_sec = (uint32_t)v;
                return 0;
            }
        }
    }

    int rfd = open("/dev/rtc0", O_RDONLY | O_CLOEXEC);
    if (rfd >= 0) {
        struct rtc_time rtm;
        memset(&rtm, 0, sizeof(rtm));
        int rc = ioctl(rfd, RTC_RD_TIME, &rtm);
        close(rfd);
        if (rc == 0) {
            struct tm tmv;
            memset(&tmv, 0, sizeof(tmv));
            tmv.tm_sec = rtm.tm_sec;
            tmv.tm_min = rtm.tm_min;
            tmv.tm_hour = rtm.tm_hour;
            tmv.tm_mday = rtm.tm_mday;
            tmv.tm_mon = rtm.tm_mon;
            tmv.tm_year = rtm.tm_year;
            tmv.tm_isdst = 0;
            time_t raw_t = timegm(&tmv);
            if (raw_t > 0 && (int64_t)raw_t <= (int64_t)UINT32_MAX) {
                *out_sec = (uint32_t)raw_t;
                return 0;
            }
        }
    }

    return -1;
}

static int read_current_local_time_info(int64_t *out_utc_sec, int32_t *out_tz_offset_sec)
{
    if (!out_utc_sec || !out_tz_offset_sec) return -1;
    tzset();
    time_t now = time(NULL);
    if ((int64_t)now < PABL_RTC_MIN_UTC_SEC) {
        return -1;
    }
    struct tm ltm;
    memset(&ltm, 0, sizeof(ltm));
    if (!localtime_r(&now, &ltm)) {
        return -1;
    }
    long gmtoff = ltm.tm_gmtoff;
    if (gmtoff < PABL_RTC_MIN_TZ_OFFSET_SEC || gmtoff > PABL_RTC_MAX_TZ_OFFSET_SEC) {
        return -1;
    }
    *out_utc_sec = (int64_t)now;
    *out_tz_offset_sec = (int32_t)gmtoff;
    return 0;
}

static int read_misc_rtc_anchor_path(const char *misc_override, pabl_rtc_anchor_t *out_anchor,
                                     int *out_state, char *err, size_t err_sz)
{
    char path[PATH_MAX];
    if (resolve_misc_target(misc_override, path, sizeof(path)) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "cannot resolve misc partition");
        return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (err && err_sz) snprintf(err, err_sz, "open %s failed: %s", path, strerror(errno));
        return -1;
    }
    uint64_t sz = 0;
    if (get_fd_byte_size(fd, &sz) != 0 || sz < PABL_UPD_MISC_OFFSET + PABL_UPD_MISC_BLOCK_SIZE) {
        close(fd);
        if (err && err_sz) snprintf(err, err_sz, "%s too small for misc+0x2100", path);
        return -1;
    }
    int rc = pabl_read_rtc_anchor_fd(fd, out_anchor, out_state, err, err_sz);
    close(fd);
    return rc;
}

static int write_misc_rtc_anchor_path(const char *misc_override, const pabl_rtc_anchor_t *anchor,
                                      char *err, size_t err_sz)
{
    char path[PATH_MAX];
    if (resolve_misc_target(misc_override, path, sizeof(path)) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "cannot resolve misc partition");
        return -1;
    }
    struct stat st;
    int is_blk = (stat(path, &st) == 0 && S_ISBLK(st.st_mode));
    int had_fro = 0, old_fro = 0, old_blkro = 0;
    if (is_blk) {
        prepare_block_rw(path, &had_fro, &old_fro, &old_blkro);
    }
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        if (is_blk) restore_block_ro(path, had_fro, old_fro, old_blkro);
        if (err && err_sz) snprintf(err, err_sz, "open %s R/W failed: %s", path, strerror(errno));
        return -1;
    }
    uint64_t sz = 0;
    if (get_fd_byte_size(fd, &sz) != 0 || sz < PABL_UPD_MISC_OFFSET + PABL_UPD_MISC_BLOCK_SIZE) {
        close(fd);
        if (is_blk) restore_block_ro(path, had_fro, old_fro, old_blkro);
        if (err && err_sz) snprintf(err, err_sz, "%s too small for misc+0x2100", path);
        return -1;
    }
    int rc = pabl_write_rtc_anchor_fd(fd, anchor, err, err_sz);
    close(fd);
    if (is_blk) {
        restore_block_ro(path, had_fro, old_fro, old_blkro);
    }
    return rc;
}

static int sync_misc_rtc_anchor(const char *misc_override, int force_write, int quiet_kmsg)
{
    uint32_t cur_rtc = 0U;
    int64_t cur_utc = 0;
    int32_t cur_tz = 0;

    if (read_hw_rtc_raw_sec(&cur_rtc) != 0) {
        if (quiet_kmsg) {
            log_kmsg_only("pabl_otad: sync_misc_rtc_anchor skipped (hw rtc unavailable/zero)\n");
        } else {
            log_msg("WARN", "sync-rtc-anchor skipped: hardware RTC unavailable or zeroed");
        }
        return -1;
    }
    if (read_current_local_time_info(&cur_utc, &cur_tz) != 0) {
        if (quiet_kmsg) {
            log_kmsg_only("pabl_otad: sync_misc_rtc_anchor skipped (system clock unsynced)\n");
        } else {
            log_msg("WARN", "sync-rtc-anchor skipped: system clock not synchronized");
        }
        return -1;
    }

    pabl_rtc_anchor_t prev;
    memset(&prev, 0, sizeof(prev));
    int prev_state = PABL_RTC_STATE_EMPTY;
    char err[256] = {0};
    if (!force_write &&
        read_misc_rtc_anchor_path(misc_override, &prev, &prev_state, err, sizeof(err)) == 0 &&
        prev_state == PABL_RTC_STATE_VALID &&
        cur_rtc >= prev.anchor_rtc_raw &&
        prev.tz_offset_sec == cur_tz) {
        int64_t predicted_utc = prev.anchor_utc_sec + (int64_t)(cur_rtc - prev.anchor_rtc_raw);
        if (llabs(predicted_utc - cur_utc) <= 60LL) {
            return 0;
        }
    }

    pabl_rtc_anchor_t next;
    memset(&next, 0, sizeof(next));
    next.flags = PABL_RTC_FLAG_VALID;
    next.anchor_rtc_raw = cur_rtc;
    next.tz_offset_sec = cur_tz;
    next.anchor_utc_sec = cur_utc;
    if (write_misc_rtc_anchor_path(misc_override, &next, err, sizeof(err)) != 0) {
        if (quiet_kmsg) {
            log_kmsg_only("pabl_otad: sync_misc_rtc_anchor write failed: %s\n", err);
        } else {
            log_msg("ERROR", "sync-rtc-anchor write failed: %s", err);
        }
        return -1;
    }

    if (quiet_kmsg) {
        log_kmsg_only("pabl_otad: synced misc+0x2100 RTC anchor (rtc=%u, utc=%lld, tz=%d)\n",
                      cur_rtc, (long long)cur_utc, cur_tz);
    } else {
        log_msg("INFO", "Synced misc+0x2100 RTC anchor (rtc=%u, utc=%lld, tz=%d)",
                cur_rtc, (long long)cur_utc, cur_tz);
    }
    return 0;
}

static void print_json_escaped(const char *s)
{
    putchar('"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            if (*p == '"' || *p == '\\') {
                putchar('\\');
                putchar((int)*p);
            } else if (*p == '\n') {
                fputs("\\n", stdout);
            } else if (*p == '\r') {
                fputs("\\r", stdout);
            } else if (*p == '\t') {
                fputs("\\t", stdout);
            } else if (*p < 0x20) {
                printf("\\u%04x", *p);
            } else {
                putchar((int)*p);
            }
        }
    }
    putchar('"');
}

static int parse_hex_sha256(const char *hex, uint8_t out[32])
{
    if (!hex || strlen(hex) != 64U) return -1;
    for (size_t i = 0; i < 32U; i++) {
        unsigned int b = 0;
        char c0 = hex[i * 2U];
        char c1 = hex[i * 2U + 1U];
        if (!isxdigit((unsigned char)c0) || !isxdigit((unsigned char)c1)) return -1;
        char pair[3] = { c0, c1, '\0' };
        if (sscanf(pair, "%02x", &b) != 1) return -1;
        out[i] = (uint8_t)b;
    }
    return 0;
}

static int probe_slot_has_pabl(const char *override_path, const char *slot_sfx,
                               int *out_has_trailing, uint64_t *out_trailing_sz)
{
    if (out_has_trailing) *out_has_trailing = 0;
    if (out_trailing_sz) *out_trailing_sz = 0;

    char path[PATH_MAX];
    if (override_path && override_path[0]) {
        snprintf(path, sizeof(path), "%s", override_path);
    } else {
        char part_name[32];
        snprintf(part_name, sizeof(part_name), "boot%s", slot_sfx);
        if (resolve_real_part_dev(part_name, path, sizeof(path)) != 0) {
            return 0;
        }
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;

    uint64_t front_end = 0;
    int had_trailing = 0;
    pabl_trailing_boot_meta_t meta;
    char err[128];
    int ok = (pabl_slot_hosts_pabl_fb_fd(fd, &front_end, &had_trailing, &meta, err, sizeof(err)) == 0);
    close(fd);

    if (ok) {
        if (out_has_trailing) *out_has_trailing = had_trailing;
        if (out_trailing_sz && had_trailing) *out_trailing_sz = meta.payload_size;
    }
    return ok;
}

static int read_pinned_pabl_hex(char out_hex[65])
{
    out_hex[0] = '\0';
    char ppath[PATH_MAX];
    snprintf(ppath, sizeof(ppath), "%s/pabl_fb.img", PABL_PINNED_DIR);
    if (access(ppath, R_OK) != 0) return -1;
    uint8_t sha[32];
    char err[128];
    if (verify_optional_sha256_sidecar(ppath, sha, err, sizeof(err)) != 0) {
        return -1;
    }
    pabl_sha256_hex(sha, out_hex);
    return 0;
}

static int update_pinned_pabl_fb(const char *pinned_dir, const uint8_t *buf, size_t len,
                                 uint8_t out_sha[32], char *err, size_t err_sz)
{
    if (!pinned_dir || !pinned_dir[0]) pinned_dir = PABL_PINNED_DIR;
    if (mkdir_p(pinned_dir, 0700) != 0) {
        snprintf(err, err_sz, "mkdir %s failed: %s", pinned_dir, strerror(errno));
        return -1;
    }

    char dst[PATH_MAX], tmp[PATH_MAX];
    snprintf(dst, sizeof(dst), "%s/pabl_fb.img", pinned_dir);
    snprintf(tmp, sizeof(tmp), "%s/pabl_fb.img.tmp", pinned_dir);

    int dfd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (dfd < 0) {
        snprintf(err, err_sz, "create %s failed: %s", tmp, strerror(errno));
        return -1;
    }
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(dfd, buf + done, len - done);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            close(dfd);
            unlink(tmp);
            snprintf(err, err_sz, "write %s failed: %s", tmp, strerror(errno));
            return -1;
        }
        done += (size_t)n;
    }
    if (fsync(dfd) != 0) {
        close(dfd);
        unlink(tmp);
        snprintf(err, err_sz, "fsync %s failed: %s", tmp, strerror(errno));
        return -1;
    }
    close(dfd);

    uint8_t sha[32];
    int vfd = open(tmp, O_RDONLY | O_CLOEXEC);
    if (vfd < 0 || pabl_sha256_fd(vfd, 0, (uint64_t)len, sha) != 0) {
        if (vfd >= 0) close(vfd);
        unlink(tmp);
        snprintf(err, err_sz, "hash %s failed", tmp);
        return -1;
    }
    close(vfd);

    if (rename(tmp, dst) != 0) {
        unlink(tmp);
        snprintf(err, err_sz, "rename %s -> %s failed: %s", tmp, dst, strerror(errno));
        return -1;
    }
    if (write_sha256_sidecar(dst, sha) != 0) {
        snprintf(err, err_sz, "write %s.sha256 failed", dst);
        return -1;
    }
    if (out_sha) memcpy(out_sha, sha, 32);
    return 0;
}

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int decode_b64_to_buf(const char *in, uint8_t *out, size_t out_cap, size_t *out_len)
{
    uint32_t acc = 0;
    int bits = 0;
    int pad = 0;
    size_t n = 0;

    for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
        if (isspace(*p)) continue;
        if (*p == '=') {
            pad++;
            continue;
        }
        if (pad > 0) return -1;
        int v = b64_val(*p);
        if (v < 0) return -1;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= out_cap) return -1;
            out[n++] = (uint8_t)((acc >> bits) & 0xFFU);
        }
    }
    if (pad > 2) return -1;
    *out_len = n;
    return 0;
}

static int cmd_stage_b64(int argc, char **argv)
{
    ensure_dirs();
    if (argc < 3) {
        fprintf(stderr, "Usage: %s stage-b64 <--begin b64|--append b64|--commit|--abort>\n", argv[0]);
        return 1;
    }

    if (strcmp(argv[2], "--abort") == 0) {
        unlink(PABL_STAGE_TMP_PATH);
        unlink(PABL_STAGE_IMG_PATH);
        printf("OK aborted\n");
        return 0;
    }

    if (strcmp(argv[2], "--commit") == 0) {
        int fd = open(PABL_STAGE_TMP_PATH, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            fprintf(stderr, "stage-b64 commit: open failed: %s\n", strerror(errno));
            return 1;
        }
        uint64_t sz = 0;
        uint8_t sha[32];
        if (get_fd_byte_size(fd, &sz) != 0 || sz == 0 || sz > PABL_BOOT_META_OFFSET ||
            pabl_sha256_fd(fd, 0, sz, sha) != 0) {
            close(fd);
            fprintf(stderr, "stage-b64 commit: invalid staged file\n");
            return 1;
        }
        (void)fsync(fd);
        close(fd);
        if (rename(PABL_STAGE_TMP_PATH, PABL_STAGE_IMG_PATH) != 0) {
            fprintf(stderr, "stage-b64 commit: rename failed: %s\n", strerror(errno));
            return 1;
        }
        char hex[65];
        pabl_sha256_hex(sha, hex);
        printf("OK size=%llu sha256=%s\n", (unsigned long long)sz, hex);
        return 0;
    }

    int is_begin = (strcmp(argv[2], "--begin") == 0);
    int is_append = (strcmp(argv[2], "--append") == 0);
    if ((!is_begin && !is_append) || argc < 4) {
        fprintf(stderr, "Usage: %s stage-b64 <--begin b64|--append b64|--commit|--abort>\n", argv[0]);
        return 1;
    }

    size_t in_len = strlen(argv[3]);
    size_t max_dec = (in_len / 4U + 1U) * 3U + 4U;
    uint8_t *dec = malloc(max_dec);
    if (!dec) {
        fprintf(stderr, "stage-b64: oom\n");
        return 1;
    }
    size_t dec_len = 0;
    if (decode_b64_to_buf(argv[3], dec, max_dec, &dec_len) != 0) {
        free(dec);
        fprintf(stderr, "stage-b64: invalid base64 payload\n");
        return 1;
    }

    int flags = O_WRONLY | O_CLOEXEC | (is_begin ? (O_CREAT | O_TRUNC) : O_APPEND);
    int fd = open(PABL_STAGE_TMP_PATH, flags, 0600);
    if (fd < 0) {
        free(dec);
        fprintf(stderr, "stage-b64: open %s failed: %s\n", PABL_STAGE_TMP_PATH, strerror(errno));
        return 1;
    }

    uint64_t cur_sz = 0;
    if (!is_begin && get_fd_byte_size(fd, &cur_sz) != 0) {
        close(fd);
        free(dec);
        fprintf(stderr, "stage-b64: stat failed\n");
        return 1;
    }
    if (cur_sz + dec_len > PABL_BOOT_META_OFFSET) {
        close(fd);
        free(dec);
        unlink(PABL_STAGE_TMP_PATH);
        fprintf(stderr, "stage-b64: staged size exceeds 0x%llx limit\n",
                (unsigned long long)PABL_BOOT_META_OFFSET);
        return 1;
    }

    size_t done = 0;
    while (done < dec_len) {
        ssize_t n = write(fd, dec + done, dec_len - done);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            close(fd);
            free(dec);
            fprintf(stderr, "stage-b64: write failed: %s\n", strerror(errno));
            return 1;
        }
        done += (size_t)n;
    }
    close(fd);
    free(dec);
    printf("OK total=%llu\n", (unsigned long long)(cur_sz + dec_len));
    return 0;
}

static int cmd_flash_pabl(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr,
                "Usage: %s flash-pabl <img_path> [--sha256 <64hex>] [--slot auto|a|b|ab] "
                "[--boot-a <path>] [--boot-b <path>] [--pinned-dir <dir>]\n",
                argv[0]);
        return 1;
    }

    const char *img_path = argv[2];
    const char *req_sha_hex = NULL;
    const char *slot_mode = "auto";
    const char *boot_a_ovr = NULL;
    const char *boot_b_ovr = NULL;
    const char *pinned_dir_ovr = NULL;

    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--sha256") == 0 && i + 1 < argc) {
            req_sha_hex = argv[++i];
        } else if (strcmp(argv[i], "--slot") == 0 && i + 1 < argc) {
            slot_mode = argv[++i];
        } else if (strcmp(argv[i], "--boot-a") == 0 && i + 1 < argc) {
            boot_a_ovr = argv[++i];
        } else if (strcmp(argv[i], "--boot-b") == 0 && i + 1 < argc) {
            boot_b_ovr = argv[++i];
        } else if (strcmp(argv[i], "--pinned-dir") == 0 && i + 1 < argc) {
            pinned_dir_ovr = argv[++i];
        } else {
            fprintf(stderr, "flash-pabl: unknown option %s\n", argv[i]);
            return 1;
        }
    }

    uint8_t exp_sha[32];
    if (req_sha_hex) {
        if (parse_hex_sha256(req_sha_hex, exp_sha) != 0) {
            fprintf(stderr, "flash-pabl: invalid --sha256 (expected 64 hex chars)\n");
            return 1;
        }
    }

    int sfd = open(img_path, O_RDONLY | O_CLOEXEC);
    if (sfd < 0) {
        fprintf(stderr, "flash-pabl: open %s failed: %s\n", img_path, strerror(errno));
        return 1;
    }
    uint64_t img_sz = 0;
    if (get_fd_byte_size(sfd, &img_sz) != 0 || img_sz < PABL_BOOT_PAGE_SIZE ||
        img_sz > 16ULL * 1024ULL * 1024ULL) {
        close(sfd);
        fprintf(stderr, "flash-pabl: invalid image size %llu B\n", (unsigned long long)img_sz);
        return 1;
    }

    uint8_t *img_buf = malloc((size_t)img_sz);
    if (!img_buf) {
        close(sfd);
        fprintf(stderr, "flash-pabl: oom allocating %llu B\n", (unsigned long long)img_sz);
        return 1;
    }
    size_t done = 0;
    while (done < (size_t)img_sz) {
        ssize_t n = read(sfd, img_buf + done, (size_t)img_sz - done);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            free(img_buf);
            close(sfd);
            fprintf(stderr, "flash-pabl: failed reading %s\n", img_path);
            return 1;
        }
        done += (size_t)n;
    }
    close(sfd);

    uint8_t file_sha[32];
    pabl_sha256_ctx_t ctx;
    pabl_sha256_init(&ctx);
    pabl_sha256_update(&ctx, img_buf, (size_t)img_sz);
    pabl_sha256_final(&ctx, file_sha);
    char file_sha_hex[65];
    pabl_sha256_hex(file_sha, file_sha_hex);

    if (req_sha_hex && memcmp(file_sha, exp_sha, 32) != 0) {
        free(img_buf);
        fprintf(stderr, "flash-pabl: SHA-256 mismatch! got=%s exp=%s\n",
                file_sha_hex, req_sha_hex);
        return 1;
    }

    char err[256] = {0};
    uint64_t pure_end = 0;
    uint32_t hdr_ver = 0;
    if (pabl_validate_front_pabl_buf(img_buf, (size_t)img_sz, &pure_end, &hdr_ver, err, sizeof(err)) != 0) {
        free(img_buf);
        fprintf(stderr, "flash-pabl: image validation failed: %s\n", err);
        return 1;
    }

    int active_slot = detect_active_slot();
    int want_a = 0, want_b = 0;
    if (strcmp(slot_mode, "auto") == 0) {
        want_a = probe_slot_has_pabl(boot_a_ovr, "_a", NULL, NULL);
        want_b = probe_slot_has_pabl(boot_b_ovr, "_b", NULL, NULL);
        if (!want_a && !want_b) {
            free(img_buf);
            fprintf(stderr, "flash-pabl: neither boot_a nor boot_b currently hosts PABL-FB\n");
            return 1;
        }
    } else if (strcmp(slot_mode, "a") == 0) {
        want_a = 1;
    } else if (strcmp(slot_mode, "b") == 0) {
        want_b = 1;
    } else if (strcmp(slot_mode, "ab") == 0) {
        want_a = 1;
        want_b = 1;
    } else {
        free(img_buf);
        fprintf(stderr, "flash-pabl: invalid --slot %s (expected auto|a|b|ab)\n", slot_mode);
        return 1;
    }

    /* Order inactive slot first, active slot second. */
    int order[2];
    size_t order_cnt = 0;
    if (active_slot == 0) {
        if (want_b) order[order_cnt++] = 1;
        if (want_a) order[order_cnt++] = 0;
    } else {
        if (want_a) order[order_cnt++] = 0;
        if (want_b) order[order_cnt++] = 1;
    }

    int flashed_active = 0;
    for (size_t i = 0; i < order_cnt; i++) {
        int s = order[i];
        const char *sfx = slot_suffix(s);
        const char *ovr = (s == 0) ? boot_a_ovr : boot_b_ovr;
        char part_path[PATH_MAX];
        if (ovr && ovr[0]) {
            snprintf(part_path, sizeof(part_path), "%s", ovr);
        } else {
            char pname[32];
            snprintf(pname, sizeof(pname), "boot%s", sfx);
            if (resolve_real_part_dev(pname, part_path, sizeof(part_path)) != 0) {
                free(img_buf);
                fprintf(stderr, "flash-pabl: cannot resolve %s\n", pname);
                return 1;
            }
        }

        struct stat st;
        int is_blk = (stat(part_path, &st) == 0 && S_ISBLK(st.st_mode));
        int had_fro = 0, old_fro = 0, old_blkro = 0;
        if (is_blk) {
            prepare_block_rw(part_path, &had_fro, &old_fro, &old_blkro);
        }

        int bfd = open(part_path, O_RDWR | O_CLOEXEC);
        if (bfd < 0) {
            if (is_blk) restore_block_ro(part_path, had_fro, old_fro, old_blkro);
            free(img_buf);
            fprintf(stderr, "flash-pabl: open %s R/W failed: %s\n", part_path, strerror(errno));
            return 1;
        }

        int preserved = 0;
        uint64_t trailing_sz = 0;
        int frc = pabl_flash_front_pabl_fd(bfd, img_buf, (size_t)img_sz, pure_end,
                                           &preserved, &trailing_sz, err, sizeof(err));
        close(bfd);
        if (is_blk) {
            restore_block_ro(part_path, had_fro, old_fro, old_blkro);
        }
        if (frc != 0) {
            free(img_buf);
            fprintf(stderr, "flash-pabl: failed on boot%s (%s): %s\n", sfx, part_path, err);
            return 1;
        }

        if (s == active_slot) flashed_active = 1;
        printf("Flashed PABL-FB to boot%s (%llu B, trailing=%s",
               sfx, (unsigned long long)pure_end,
               preserved ? "preserved" : "none");
        if (preserved) {
            printf(" %llu B", (unsigned long long)trailing_sz);
        }
        printf(")\n");
        log_msg("INFO", "Flashed PABL-FB to boot%s (%s, %llu B, trailing_preserved=%d, sha256=%s)",
                sfx, part_path, (unsigned long long)pure_end, preserved, file_sha_hex);
    }

    uint8_t pinned_sha[32];
    if (update_pinned_pabl_fb(pinned_dir_ovr, img_buf, (size_t)pure_end,
                              pinned_sha, err, sizeof(err)) != 0) {
        free(img_buf);
        fprintf(stderr, "flash-pabl: warning: slots flashed but pinned update failed: %s\n", err);
        return 1;
    }
    char pinned_hex[65];
    pabl_sha256_hex(pinned_sha, pinned_hex);
    printf("Updated pinned/pabl_fb.img (%llu B, sha256=%s)\n",
           (unsigned long long)pure_end, pinned_hex);
    log_msg("INFO", "Updated pinned/pabl_fb.img (%llu B, sha256=%s)",
            (unsigned long long)pure_end, pinned_hex);

    if (!pinned_dir_ovr && !boot_a_ovr && !boot_b_ovr && flashed_active) {
        unlink(PABL_SRC_BOOT_META_PATH);
    }

    free(img_buf);
    return 0;
}

static int cmd_update_hint_get(int argc, char **argv)
{
    int json_out = 0;
    const char *misc_override = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json_out = 1;
        } else if (strcmp(argv[i], "--misc-file") == 0 && i + 1 < argc) {
            misc_override = argv[++i];
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    load_config();
    uint32_t run_pabl_code = 0;
    char run_pabl_name[64] = {0};
    detect_running_pabl_version(&run_pabl_code, run_pabl_name, sizeof(run_pabl_name));

    char mod_ver[64] = {0}, mod_uj[512] = {0};
    uint32_t mod_code = 0;
    read_module_prop_meta(mod_ver, sizeof(mod_ver), &mod_code, mod_uj, sizeof(mod_uj));

    pabl_update_hint_t hint;
    memset(&hint, 0, sizeof(hint));
    int state = PABL_HINT_STATE_EMPTY;
    char err[256] = {0};
    int io_rc = read_misc_update_hint_path(misc_override, &hint, &state, err, sizeof(err));

    int valid = (io_rc == 0 && state == PABL_HINT_STATE_VALID);
    int update_active = (valid &&
                         (hint.flags & PABL_UPD_FLAG_ENABLED) != 0U &&
                         hint.latest_pabl_ver_code > run_pabl_code &&
                         hint.dismissed_ver_code < hint.latest_pabl_ver_code);

    int slot = detect_active_slot();
    int boot_a_pabl = probe_slot_has_pabl(NULL, "_a", NULL, NULL);
    int boot_b_pabl = probe_slot_has_pabl(NULL, "_b", NULL, NULL);
    char pinned_pabl_hex[65];
    (void)read_pinned_pabl_hex(pinned_pabl_hex);

    if (json_out) {
        printf("{");
        printf("\"io_ok\":%s,", (io_rc == 0) ? "true" : "false");
        printf("\"state\":%d,", state);
        printf("\"valid\":%s,", valid ? "true" : "false");
        printf("\"update_active\":%s,", update_active ? "true" : "false");
        printf("\"error\":"); print_json_escaped(err); printf(",");
        printf("\"manifest_url\":"); print_json_escaped(g_cfg.update_manifest_url); printf(",");
        printf("\"active_slot\":"); print_json_escaped((slot >= 0) ? slot_suffix(slot) : "unknown"); printf(",");
        printf("\"boot_a_has_pabl\":%s,", boot_a_pabl ? "true" : "false");
        printf("\"boot_b_has_pabl\":%s,", boot_b_pabl ? "true" : "false");
        printf("\"pinned_pabl_sha256\":"); print_json_escaped(pinned_pabl_hex); printf(",");
        printf("\"running_pabl_code\":%u,", run_pabl_code);
        printf("\"running_pabl_name\":"); print_json_escaped(run_pabl_name); printf(",");
        printf("\"module_version\":"); print_json_escaped(mod_ver); printf(",");
        printf("\"module_version_code\":%u,", mod_code);
        printf("\"module_update_json\":"); print_json_escaped(mod_uj); printf(",");
        printf("\"flags\":%u,", valid ? hint.flags : 0U);
        printf("\"latest_pabl_code\":%u,", valid ? hint.latest_pabl_ver_code : 0U);
        printf("\"latest_pabl_name\":"); print_json_escaped(valid ? hint.latest_pabl_ver_name : ""); printf(",");
        printf("\"dismissed_code\":%u,", valid ? hint.dismissed_ver_code : 0U);
        printf("\"latest_mod_code\":%u,", valid ? hint.latest_mod_ver_code : 0U);
        printf("\"latest_mod_name\":"); print_json_escaped(valid ? hint.latest_mod_ver_name : ""); printf(",");
        printf("\"checked_unix_time\":%u", valid ? hint.checked_unix_time : 0U);
        printf("}\n");
        return (io_rc == 0) ? 0 : 1;
    }

    printf("Module Version    : %s (#%u)\n", mod_ver, mod_code);
    printf("Running PABL-FB   : %s (#%u)\n", run_pabl_name, run_pabl_code);
    printf("Manifest URL      : %s\n", g_cfg.update_manifest_url);
    if (io_rc != 0) {
        fprintf(stderr, "misc+0x2000 Error : %s\n", err);
        return 1;
    }
    if (state == PABL_HINT_STATE_EMPTY) {
        printf("misc+0x2000 State : EMPTY (no PABU hint)\n");
    } else if (state == PABL_HINT_STATE_CORRUPT) {
        printf("misc+0x2000 State : CORRUPT (%s)\n", err);
    } else {
        printf("misc+0x2000 State : VALID (flags=0x%04x, active=%s)\n",
               hint.flags, update_active ? "YES" : "NO");
        printf("  Latest PABL-FB  : %s (#%u)\n", hint.latest_pabl_ver_name, hint.latest_pabl_ver_code);
        printf("  Dismissed Code  : %u\n", hint.dismissed_ver_code);
        printf("  Latest Module   : %s (#%u)\n", hint.latest_mod_ver_name, hint.latest_mod_ver_code);
        printf("  Checked Time    : %u\n", hint.checked_unix_time);
    }
    return 0;
}

static int cmd_update_hint_set(int argc, char **argv)
{
    uint32_t pabl_code = 0;
    int has_pabl_code = 0;
    const char *pabl_name = NULL;
    uint32_t mod_code = 0;
    int has_mod_code = 0;
    const char *mod_name = NULL;
    int module_upd = -1;
    int enabled = 1;
    int reset_dismiss = 0;
    const char *misc_override = NULL;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--pabl-code") == 0 && i + 1 < argc) {
            pabl_code = (uint32_t)strtoul(argv[++i], NULL, 10);
            has_pabl_code = 1;
        } else if (strcmp(argv[i], "--pabl-name") == 0 && i + 1 < argc) {
            pabl_name = argv[++i];
        } else if (strcmp(argv[i], "--mod-code") == 0 && i + 1 < argc) {
            mod_code = (uint32_t)strtoul(argv[++i], NULL, 10);
            has_mod_code = 1;
        } else if (strcmp(argv[i], "--mod-name") == 0 && i + 1 < argc) {
            mod_name = argv[++i];
        } else if (strcmp(argv[i], "--module-upd") == 0 && i + 1 < argc) {
            module_upd = (atoi(argv[++i]) != 0) ? 1 : 0;
        } else if (strcmp(argv[i], "--enabled") == 0 && i + 1 < argc) {
            enabled = (atoi(argv[++i]) != 0) ? 1 : 0;
        } else if (strcmp(argv[i], "--reset-dismiss") == 0) {
            reset_dismiss = 1;
        } else if (strcmp(argv[i], "--misc-file") == 0 && i + 1 < argc) {
            misc_override = argv[++i];
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    if (!has_pabl_code || !pabl_name || pabl_validate_ver_name(pabl_name, 0) != 0) {
        fprintf(stderr, "update-hint-set requires valid --pabl-code <u32> and --pabl-name <str>\n");
        return 1;
    }
    if (mod_name && pabl_validate_ver_name(mod_name, 1) != 0) {
        fprintf(stderr, "update-hint-set: invalid --mod-name\n");
        return 1;
    }

    pabl_update_hint_t prev;
    memset(&prev, 0, sizeof(prev));
    int prev_state = PABL_HINT_STATE_EMPTY;
    char err[256] = {0};
    if (read_misc_update_hint_path(misc_override, &prev, &prev_state, err, sizeof(err)) != 0) {
        fprintf(stderr, "update-hint-set: %s\n", err);
        return 1;
    }

    pabl_update_hint_t next;
    memset(&next, 0, sizeof(next));
    if (prev_state == PABL_HINT_STATE_VALID && !reset_dismiss) {
        next.dismissed_ver_code = prev.dismissed_ver_code;
        next.latest_mod_ver_code = prev.latest_mod_ver_code;
        snprintf(next.latest_mod_ver_name, sizeof(next.latest_mod_ver_name),
                 "%s", prev.latest_mod_ver_name);
    }

    next.flags = enabled ? PABL_UPD_FLAG_ENABLED : 0U;
    if (module_upd > 0 || (module_upd < 0 && prev_state == PABL_HINT_STATE_VALID &&
                           (prev.flags & PABL_UPD_FLAG_MODULE_UPD) != 0U)) {
        next.flags |= PABL_UPD_FLAG_MODULE_UPD;
    }
    next.latest_pabl_ver_code = pabl_code;
    snprintf(next.latest_pabl_ver_name, sizeof(next.latest_pabl_ver_name), "%s", pabl_name);
    if (has_mod_code) {
        next.latest_mod_ver_code = mod_code;
    }
    if (mod_name) {
        snprintf(next.latest_mod_ver_name, sizeof(next.latest_mod_ver_name), "%s", mod_name);
    }
    time_t now = time(NULL);
    next.checked_unix_time = (now > 0) ? (uint32_t)now : 0U;

    if (write_misc_update_hint_path(misc_override, &next, err, sizeof(err)) != 0) {
        fprintf(stderr, "update-hint-set write failed: %s\n", err);
        return 1;
    }

    log_msg("INFO", "Updated misc+0x2000 hint: pabl=%s (#%u), mod=%s (#%u), flags=0x%04x, dismissed=%u",
            next.latest_pabl_ver_name, next.latest_pabl_ver_code,
            next.latest_mod_ver_name, next.latest_mod_ver_code,
            next.flags, next.dismissed_ver_code);
    printf("OK: wrote misc+0x2000 hint pabl=%s (#%u)\n",
           next.latest_pabl_ver_name, next.latest_pabl_ver_code);
    return 0;
}

static int cmd_update_hint_dismiss(int argc, char **argv)
{
    uint32_t pabl_code = 0;
    int has_pabl_code = 0;
    const char *misc_override = NULL;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--pabl-code") == 0 && i + 1 < argc) {
            pabl_code = (uint32_t)strtoul(argv[++i], NULL, 10);
            has_pabl_code = 1;
        } else if (strcmp(argv[i], "--misc-file") == 0 && i + 1 < argc) {
            misc_override = argv[++i];
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    pabl_update_hint_t hint;
    int state = PABL_HINT_STATE_EMPTY;
    char err[256] = {0};
    if (read_misc_update_hint_path(misc_override, &hint, &state, err, sizeof(err)) != 0) {
        fprintf(stderr, "update-hint-dismiss: %s\n", err);
        return 1;
    }
    if (state != PABL_HINT_STATE_VALID) {
        if (!has_pabl_code) {
            fprintf(stderr, "update-hint-dismiss: no valid hint present (pass --pabl-code <u32>)\n");
            return 1;
        }
        memset(&hint, 0, sizeof(hint));
        hint.flags = PABL_UPD_FLAG_ENABLED;
        hint.latest_pabl_ver_code = pabl_code;
        snprintf(hint.latest_pabl_ver_name, sizeof(hint.latest_pabl_ver_name), "#%u", pabl_code);
    }

    uint32_t target_code = has_pabl_code ? pabl_code : hint.latest_pabl_ver_code;
    if (target_code > hint.dismissed_ver_code) {
        hint.dismissed_ver_code = target_code;
    }
    if (write_misc_update_hint_path(misc_override, &hint, err, sizeof(err)) != 0) {
        fprintf(stderr, "update-hint-dismiss write failed: %s\n", err);
        return 1;
    }
    log_msg("INFO", "Dismissed misc+0x2000 PABL-FB update up to #%u", hint.dismissed_ver_code);
    printf("OK: dismissed PABL-FB update #%u\n", hint.dismissed_ver_code);
    return 0;
}

static int cmd_update_hint_clear(int argc, char **argv)
{
    const char *misc_override = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--misc-file") == 0 && i + 1 < argc) {
            misc_override = argv[++i];
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }
    char err[256] = {0};
    if (clear_misc_update_hint_path(misc_override, err, sizeof(err)) != 0) {
        fprintf(stderr, "update-hint-clear failed: %s\n", err);
        return 1;
    }
    log_msg("INFO", "Cleared misc+0x2000 update hint");
    printf("OK: cleared misc+0x2000 update hint\n");
    return 0;
}

static int cmd_sync_rtc_anchor(int argc, char **argv)
{
    int force = 0;
    const char *misc_override = NULL;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--force") == 0) {
            force = 1;
        } else if (strcmp(argv[i], "--misc-file") == 0 && i + 1 < argc) {
            misc_override = argv[++i];
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    if (sync_misc_rtc_anchor(misc_override, force, 0) != 0) {
        fprintf(stderr, "sync-rtc-anchor failed (check /data/adb/pabl_ota/logs/otad.log)\n");
        return 1;
    }
    printf("OK: synced misc+0x2100 RTC anchor\n");
    return 0;
}

static int cmd_config_set_url(const char *url)
{
    if (!url || (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0)) {
        fprintf(stderr, "config-set-url: URL must start with https:// or http://\n");
        return 1;
    }
    size_t len = strlen(url);
    if (len >= 500) {
        fprintf(stderr, "config-set-url: URL too long\n");
        return 1;
    }
    for (size_t i = 0; i < len; i++) {
        uint8_t c = (uint8_t)url[i];
        if (c <= 0x20U || c > 0x7EU || c == '"' || c == '\'' || c == '\\') {
            fprintf(stderr, "config-set-url: URL contains invalid character\n");
            return 1;
        }
    }

    ensure_dirs();
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp", PABL_CONFIG_PATH);
    int out_fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (out_fd < 0) {
        fprintf(stderr, "config-set-url: failed to open %s: %s\n", tmp, strerror(errno));
        return 1;
    }

    int replaced = 0;
    FILE *in = fopen(PABL_CONFIG_PATH, "r");
    if (in) {
        char line[1024];
        while (fgets(line, sizeof(line), in)) {
            char copy[1024];
            snprintf(copy, sizeof(copy), "%s", line);
            char *s = trim_ws(copy);
            if (strncmp(s, "update_manifest_url", 19) == 0 &&
                (s[19] == '=' || isspace((unsigned char)s[19]))) {
                if (!replaced) {
                    dprintf(out_fd, "update_manifest_url=%s\n", url);
                    replaced = 1;
                }
            } else {
                size_t llen = strlen(line);
                (void)write(out_fd, line, llen);
                if (llen > 0 && line[llen - 1] != '\n') {
                    (void)write(out_fd, "\n", 1);
                }
            }
        }
        fclose(in);
    }
    if (!replaced) {
        dprintf(out_fd, "update_manifest_url=%s\n", url);
    }
    fsync(out_fd);
    close(out_fd);
    if (rename(tmp, PABL_CONFIG_PATH) != 0) {
        unlink(tmp);
        fprintf(stderr, "config-set-url: rename failed: %s\n", strerror(errno));
        return 1;
    }
    printf("OK: update_manifest_url=%s\n", url);
    return 0;
}

static int cmd_status(void)
{
    load_config();
    int slot = detect_active_slot();
    char fp[256] = {0};
    get_build_fingerprint(fp, sizeof(fp));
    printf("Active Slot       : %s\n", (slot >= 0) ? slot_suffix(slot) : "unknown");
    printf("Build Fingerprint : %s\n", fp);
    printf("Pinned Partitions :");
    for (size_t i = 0; i < g_cfg.pinned_count; i++) {
        printf(" %s", g_cfg.pinned[i].part_base);
    }
    printf("\n");

    char p_src[64], p_slot[32];
    read_pinned_meta(p_src, sizeof(p_src), p_slot, sizeof(p_slot));
    printf("Pinned Source     : %s (slot=%s)\n", p_src, p_slot);

    int all_pinned_ok = 1;
    for (size_t i = 0; i < g_cfg.pinned_count; i++) {
        char ppath[PATH_MAX];
        snprintf(ppath, sizeof(ppath), "%s/%s.img", PABL_PINNED_DIR, g_cfg.pinned[i].part_base);
        uint8_t sha[32];
        char err[128];
        if (access(ppath, R_OK) == 0 && verify_optional_sha256_sidecar(ppath, sha, err, sizeof(err)) == 0) {
            char hex[65];
            pabl_sha256_hex(sha, hex);
            printf("  pinned/%-8s : OK (sha256=%.16s...)\n", g_cfg.pinned[i].part_base, hex);
        } else {
            printf("  pinned/%-8s : MISSING\n", g_cfg.pinned[i].part_base);
            all_pinned_ok = 0;
        }
        if (slot >= 0) {
            char spath[PATH_MAX];
            snprintf(spath, sizeof(spath), "%s/%s/%s.img",
                     PABL_STOCK_DIR, slot_name(slot), g_cfg.pinned[i].part_base);
            if (access(spath, R_OK) == 0 && hash_path_sha256(spath, sha, NULL, 0) == 0) {
                char hex[65];
                pabl_sha256_hex(sha, hex);
                printf("  stock/%s/%-3s : PRESENT (sha256=%.16s...)\n",
                       slot_name(slot), g_cfg.pinned[i].part_base, hex);
            } else {
                printf("  stock/%s/%-3s : MISSING\n", slot_name(slot), g_cfg.pinned[i].part_base);
            }
        }
    }
    if (slot >= 0) {
        char ibpath[PATH_MAX];
        snprintf(ibpath, sizeof(ibpath), "%s/%s/init_boot.img", PABL_STOCK_DIR, slot_name(slot));
        uint8_t ib_sha[32];
        if (access(ibpath, R_OK) == 0 && hash_path_sha256(ibpath, ib_sha, NULL, 0) == 0) {
            char hex[65];
            pabl_sha256_hex(ib_sha, hex);
            printf("  stock/%s/init_boot : PRESENT (sha256=%.16s...)\n", slot_name(slot), hex);
        } else {
            printf("  stock/%s/init_boot : MISSING (will auto-archive on next OTA)\n", slot_name(slot));
        }
    }

    int boot_ok = 0;
    const char *boot_desc = "UNKNOWN";
    inspect_active_boot_state(slot, NULL, &boot_ok, &boot_desc);
    printf("Active Boot State : %s\n", boot_desc);

    uint32_t run_pabl_code = 0;
    char run_pabl_name[64] = {0};
    detect_running_pabl_version(&run_pabl_code, run_pabl_name, sizeof(run_pabl_name));
    printf("Running PABL-FB   : %s (#%u)\n", run_pabl_name, run_pabl_code);

    {
        char pinned_pabl_hex[65];
        int boot_a_pabl = probe_slot_has_pabl(NULL, "_a", NULL, NULL);
        int boot_b_pabl = probe_slot_has_pabl(NULL, "_b", NULL, NULL);
        printf("PABL-FB Slots     : boot_a=%s | boot_b=%s\n",
               boot_a_pabl ? "YES" : "NO", boot_b_pabl ? "YES" : "NO");
        if (read_pinned_pabl_hex(pinned_pabl_hex) == 0) {
            printf("Pinned PABL-FB    : OK (sha256=%.16s...)\n", pinned_pabl_hex);
        } else {
            printf("Pinned PABL-FB    : NOT SET (using active slot on OTA unless flashed)\n");
        }
    }

    pabl_update_hint_t hint;
    int hint_state = PABL_HINT_STATE_EMPTY;
    char hint_err[128] = {0};
    if (read_misc_update_hint_path(NULL, &hint, &hint_state, hint_err, sizeof(hint_err)) != 0) {
        printf("Update Hint (misc): UNAVAILABLE (%s)\n", hint_err);
    } else if (hint_state == PABL_HINT_STATE_EMPTY) {
        printf("Update Hint (misc): NONE\n");
    } else if (hint_state == PABL_HINT_STATE_CORRUPT) {
        printf("Update Hint (misc): CORRUPT (%s)\n", hint_err);
    } else {
        int active = ((hint.flags & PABL_UPD_FLAG_ENABLED) != 0U &&
                      hint.latest_pabl_ver_code > run_pabl_code &&
                      hint.dismissed_ver_code < hint.latest_pabl_ver_code);
        printf("Update Hint (misc): %s (#%u, dismissed=#%u, active=%s)\n",
               hint.latest_pabl_ver_name, hint.latest_pabl_ver_code,
               hint.dismissed_ver_code, active ? "YES" : "NO");
    }

    if (!g_cfg.ksud_patch_ota) {
        printf("KernelSU OTA Patch: DISABLED\n");
    } else {
        char kp[PATH_MAX] = {0}, kk[64] = {0}, kerr[128] = {0};
        if (resolve_ksud_path(kp, sizeof(kp)) != 0) {
            printf("KernelSU OTA Patch: MISSING ksud binary\n");
        } else if (detect_ksud_kmi(kp, kk, sizeof(kk), kerr, sizeof(kerr)) != 0) {
            printf("KernelSU OTA Patch: KMI ERROR (%s)\n", kerr);
        } else {
            printf("KernelSU OTA Patch: ENABLED (ksud=%s, kmi=%s)\n", kp, kk);
        }
    }

    char clean_reason[128] = "unknown";
    int stock_clean = (slot >= 0) ? is_stock_baseline_clean(slot, clean_reason, sizeof(clean_reason)) : 0;
    printf("Stock Baseline    : %s\n", clean_reason);
    char last_err[160] = {0};
    if (read_last_error(last_err, sizeof(last_err)) == 0) {
        printf("Last Error        : %s\n", last_err);
    }
    printf("Full OTA Ready    : %s\n",
           all_pinned_ok ? "READY (self-heals target slot to CLEAN)" : "NOT READY (run capture-pinned)");
    printf("Incr OTA Ready    : %s\n",
           (all_pinned_ok && stock_clean && boot_ok)
               ? "READY"
               : "NOT READY (requires CLEAN stock abl/xbl + lossless boot; 1 Full OTA self-heals)");

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int alive = 0;
    if (fd >= 0) {
        struct sockaddr_un addr;
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", PABL_SOCK_PATH);
        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            (void)write(fd, "PING\n", 5);
            char resp[64] = {0};
            if (read(fd, resp, sizeof(resp) - 1) > 0 && strncmp(resp, "OK", 2) == 0) {
                alive = 1;
            }
        }
        close(fd);
    }
    printf("Daemon Socket     : %s\n", alive ? "ONLINE" : "OFFLINE");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr,
                "Usage: %s <daemon|status|capture-pinned [--force]|update-prop|clear-error|"
                "verify-boot <path>|init-baseline ...|update-hint-get|update-hint-set|"
                "update-hint-dismiss|update-hint-clear|sync-rtc-anchor [--force]|"
                "config-set-url <url>|stage-b64 ...|flash-pabl <img_path>>\n",
                argv[0]);
        return 1;
    }
    if (strcmp(argv[1], "daemon") == 0) return run_daemon();
    if (strcmp(argv[1], "status") == 0) return cmd_status();
    if (strcmp(argv[1], "capture-pinned") == 0) {
        int force = (argc >= 3 && strcmp(argv[2], "--force") == 0);
        return capture_pinned_from_active(force, 0);
    }
    if (strcmp(argv[1], "update-prop") == 0) {
        ensure_dirs();
        update_module_prop_description(NULL);
        return 0;
    }
    if (strcmp(argv[1], "clear-error") == 0) {
        ensure_dirs();
        clear_last_error();
        update_module_prop_description(NULL);
        return 0;
    }
    if (strcmp(argv[1], "verify-boot") == 0 && argc >= 3) return cmd_verify_boot(argv[2]);
    if (strcmp(argv[1], "init-baseline") == 0) return cmd_init_baseline(argc, argv);
    if (strcmp(argv[1], "update-hint-get") == 0) return cmd_update_hint_get(argc, argv);
    if (strcmp(argv[1], "update-hint-set") == 0) return cmd_update_hint_set(argc, argv);
    if (strcmp(argv[1], "update-hint-dismiss") == 0) return cmd_update_hint_dismiss(argc, argv);
    if (strcmp(argv[1], "update-hint-clear") == 0) return cmd_update_hint_clear(argc, argv);
    if (strcmp(argv[1], "sync-rtc-anchor") == 0) return cmd_sync_rtc_anchor(argc, argv);
    if (strcmp(argv[1], "config-set-url") == 0 && argc >= 3) return cmd_config_set_url(argv[2]);
    if (strcmp(argv[1], "stage-b64") == 0) return cmd_stage_b64(argc, argv);
    if (strcmp(argv[1], "flash-pabl") == 0) return cmd_flash_pabl(argc, argv);
    fprintf(stderr, "Unknown subcommand: %s\n", argv[1]);
    return 1;
}
