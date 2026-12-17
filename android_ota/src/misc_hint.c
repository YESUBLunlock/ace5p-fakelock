#define _GNU_SOURCE
#include "common.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int pread_full(int fd, void *buf, size_t len, uint64_t off)
{
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done, (off_t)(off + done));
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

static int pwrite_full(int fd, const void *buf, size_t len, uint64_t off)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = pwrite(fd, p + done, len - done, (off_t)(off + done));
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

int pabl_validate_ver_name(const char *s, int allow_empty)
{
    if (!s) return -1;
    size_t len = strlen(s);
    if (len == 0) {
        return allow_empty ? 0 : -1;
    }
    if (len >= 32) {
        return -1;
    }
    for (size_t i = 0; i < len; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x20U || c > 0x7EU || c == '"' || c == '\\') {
            return -1;
        }
    }
    return 0;
}

void pabl_sanitize_ver_name(char *s, size_t sz)
{
    if (!s || sz == 0) return;
    for (size_t i = 0; i < sz - 1; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c == 0U) break;
        if (c < 0x20U || c > 0x7EU) {
            s[i] = '\0';
            break;
        }
    }
    s[sz - 1] = '\0';
}

int pabl_read_update_hint_fd(int fd, pabl_update_hint_t *out_hint, int *out_state,
                             char *err, size_t err_sz)
{
    if (out_state) *out_state = PABL_HINT_STATE_EMPTY;
    if (out_hint) memset(out_hint, 0, sizeof(*out_hint));
    if (fd < 0) {
        if (err && err_sz) snprintf(err, err_sz, "invalid fd");
        return -1;
    }

    uint8_t blk[PABL_UPD_MISC_BLOCK_SIZE];
    if (pread_full(fd, blk, sizeof(blk), PABL_UPD_MISC_OFFSET) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "pread misc+0x%llx failed: %s",
                     (unsigned long long)PABL_UPD_MISC_OFFSET, strerror(errno));
        }
        return -1;
    }

    pabl_update_hint_t h;
    memcpy(&h, blk, sizeof(h));

    if (h.magic != PABL_UPD_MISC_MAGIC) {
        if (out_state) *out_state = PABL_HINT_STATE_EMPTY;
        return 0;
    }

    if (h.struct_version != PABL_UPD_MISC_VERSION) {
        if (out_state) *out_state = PABL_HINT_STATE_CORRUPT;
        if (err && err_sz) {
            snprintf(err, err_sz, "unsupported hint version %u", h.struct_version);
        }
        return 0;
    }

    uint32_t calc_crc = pabl_crc32_update(0U, &h, offsetof(pabl_update_hint_t, crc32));
    if (calc_crc != h.crc32) {
        if (out_state) *out_state = PABL_HINT_STATE_CORRUPT;
        if (err && err_sz) {
            snprintf(err, err_sz, "hint CRC mismatch (got 0x%08x, expected 0x%08x)",
                     calc_crc, h.crc32);
        }
        return 0;
    }

    pabl_sanitize_ver_name(h.latest_pabl_ver_name, sizeof(h.latest_pabl_ver_name));
    pabl_sanitize_ver_name(h.latest_mod_ver_name, sizeof(h.latest_mod_ver_name));

    if (out_hint) *out_hint = h;
    if (out_state) *out_state = PABL_HINT_STATE_VALID;
    return 0;
}

int pabl_write_update_hint_fd(int fd, const pabl_update_hint_t *hint_in,
                              char *err, size_t err_sz)
{
    if (fd < 0 || !hint_in) {
        if (err && err_sz) snprintf(err, err_sz, "invalid argument");
        return -1;
    }
    if (pabl_validate_ver_name(hint_in->latest_pabl_ver_name, 1) != 0 ||
        pabl_validate_ver_name(hint_in->latest_mod_ver_name, 1) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "invalid version name string");
        return -1;
    }

    uint8_t blk[PABL_UPD_MISC_BLOCK_SIZE];
    if (pread_full(fd, blk, sizeof(blk), PABL_UPD_MISC_OFFSET) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "pread misc+0x%llx failed: %s",
                     (unsigned long long)PABL_UPD_MISC_OFFSET, strerror(errno));
        }
        return -1;
    }

    pabl_update_hint_t h;
    memset(&h, 0, sizeof(h));
    h.magic = PABL_UPD_MISC_MAGIC;
    h.struct_version = PABL_UPD_MISC_VERSION;
    h.flags = hint_in->flags;
    h.latest_pabl_ver_code = hint_in->latest_pabl_ver_code;
    h.dismissed_ver_code = hint_in->dismissed_ver_code;
    h.latest_mod_ver_code = hint_in->latest_mod_ver_code;
    h.checked_unix_time = hint_in->checked_unix_time;
    snprintf(h.latest_pabl_ver_name, sizeof(h.latest_pabl_ver_name), "%s",
             hint_in->latest_pabl_ver_name);
    snprintf(h.latest_mod_ver_name, sizeof(h.latest_mod_ver_name), "%s",
             hint_in->latest_mod_ver_name);
    h.crc32 = pabl_crc32_update(0U, &h, offsetof(pabl_update_hint_t, crc32));

    memcpy(blk, &h, sizeof(h));
    if (pwrite_full(fd, blk, sizeof(blk), PABL_UPD_MISC_OFFSET) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "pwrite misc+0x%llx failed: %s",
                     (unsigned long long)PABL_UPD_MISC_OFFSET, strerror(errno));
        }
        return -1;
    }
    if (fsync(fd) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "fsync misc failed: %s", strerror(errno));
        }
        return -1;
    }

    pabl_update_hint_t verify;
    int state = PABL_HINT_STATE_EMPTY;
    if (pabl_read_update_hint_fd(fd, &verify, &state, err, err_sz) != 0 ||
        state != PABL_HINT_STATE_VALID ||
        memcmp(&verify, &h, sizeof(h)) != 0) {
        if (err && err_sz && err[0] == '\0') {
            snprintf(err, err_sz, "read-back verification mismatch");
        }
        return -1;
    }
    return 0;
}

int pabl_clear_update_hint_fd(int fd, char *err, size_t err_sz)
{
    if (fd < 0) {
        if (err && err_sz) snprintf(err, err_sz, "invalid fd");
        return -1;
    }

    uint8_t blk[PABL_UPD_MISC_BLOCK_SIZE];
    if (pread_full(fd, blk, sizeof(blk), PABL_UPD_MISC_OFFSET) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "pread misc+0x%llx failed: %s",
                     (unsigned long long)PABL_UPD_MISC_OFFSET, strerror(errno));
        }
        return -1;
    }

    memset(blk, 0, sizeof(pabl_update_hint_t));
    if (pwrite_full(fd, blk, sizeof(blk), PABL_UPD_MISC_OFFSET) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "pwrite misc+0x%llx failed: %s",
                     (unsigned long long)PABL_UPD_MISC_OFFSET, strerror(errno));
        }
        return -1;
    }
    if (fsync(fd) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "fsync misc failed: %s", strerror(errno));
        }
        return -1;
    }

    pabl_update_hint_t verify;
    int state = PABL_HINT_STATE_CORRUPT;
    if (pabl_read_update_hint_fd(fd, &verify, &state, err, err_sz) != 0 ||
        state != PABL_HINT_STATE_EMPTY) {
        if (err && err_sz && err[0] == '\0') {
            snprintf(err, err_sz, "clear verification failed");
        }
        return -1;
    }
    return 0;
}

#define PABL_RTC_OFFSET_IN_BLOCK (PABL_RTC_MISC_OFFSET - PABL_UPD_MISC_OFFSET)

static int validate_rtc_anchor_fields(const pabl_rtc_anchor_t *a, char *err, size_t err_sz)
{
    if (!a) {
        if (err && err_sz) snprintf(err, err_sz, "invalid argument");
        return -1;
    }
    if ((a->flags & PABL_RTC_FLAG_VALID) == 0U) {
        if (err && err_sz) snprintf(err, err_sz, "RTC anchor valid flag missing");
        return -1;
    }
    if (a->anchor_rtc_raw == 0U) {
        if (err && err_sz) snprintf(err, err_sz, "anchor_rtc_raw cannot be 0");
        return -1;
    }
    if (a->anchor_utc_sec < PABL_RTC_MIN_UTC_SEC) {
        if (err && err_sz) {
            snprintf(err, err_sz, "anchor_utc_sec %lld out of valid range",
                     (long long)a->anchor_utc_sec);
        }
        return -1;
    }
    if (a->tz_offset_sec < PABL_RTC_MIN_TZ_OFFSET_SEC ||
        a->tz_offset_sec > PABL_RTC_MAX_TZ_OFFSET_SEC) {
        if (err && err_sz) {
            snprintf(err, err_sz, "tz_offset_sec %d out of range", a->tz_offset_sec);
        }
        return -1;
    }
    return 0;
}

int pabl_read_rtc_anchor_fd(int fd, pabl_rtc_anchor_t *out_anchor, int *out_state,
                            char *err, size_t err_sz)
{
    if (out_state) *out_state = PABL_RTC_STATE_EMPTY;
    if (out_anchor) memset(out_anchor, 0, sizeof(*out_anchor));
    if (fd < 0) {
        if (err && err_sz) snprintf(err, err_sz, "invalid fd");
        return -1;
    }

    uint8_t blk[PABL_UPD_MISC_BLOCK_SIZE];
    if (pread_full(fd, blk, sizeof(blk), PABL_UPD_MISC_OFFSET) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "pread misc+0x%llx failed: %s",
                     (unsigned long long)PABL_UPD_MISC_OFFSET, strerror(errno));
        }
        return -1;
    }

    pabl_rtc_anchor_t a;
    memcpy(&a, blk + PABL_RTC_OFFSET_IN_BLOCK, sizeof(a));

    if (a.magic != PABL_RTC_MISC_MAGIC) {
        if (out_state) *out_state = PABL_RTC_STATE_EMPTY;
        return 0;
    }

    if (a.struct_version != PABL_RTC_MISC_VERSION) {
        if (out_state) *out_state = PABL_RTC_STATE_CORRUPT;
        if (err && err_sz) {
            snprintf(err, err_sz, "unsupported RTC anchor version %u", a.struct_version);
        }
        return 0;
    }

    uint32_t calc_crc = pabl_crc32_update(0U, &a, offsetof(pabl_rtc_anchor_t, crc32));
    if (calc_crc != a.crc32) {
        if (out_state) *out_state = PABL_RTC_STATE_CORRUPT;
        if (err && err_sz) {
            snprintf(err, err_sz, "RTC anchor CRC mismatch (got 0x%08x, expected 0x%08x)",
                     calc_crc, a.crc32);
        }
        return 0;
    }

    if (validate_rtc_anchor_fields(&a, err, err_sz) != 0) {
        if (out_state) *out_state = PABL_RTC_STATE_CORRUPT;
        return 0;
    }

    if (out_anchor) *out_anchor = a;
    if (out_state) *out_state = PABL_RTC_STATE_VALID;
    return 0;
}

int pabl_write_rtc_anchor_fd(int fd, const pabl_rtc_anchor_t *anchor_in,
                             char *err, size_t err_sz)
{
    if (fd < 0 || !anchor_in) {
        if (err && err_sz) snprintf(err, err_sz, "invalid argument");
        return -1;
    }

    pabl_rtc_anchor_t a;
    memset(&a, 0, sizeof(a));
    a.magic = PABL_RTC_MISC_MAGIC;
    a.struct_version = PABL_RTC_MISC_VERSION;
    a.flags = (uint16_t)(anchor_in->flags | PABL_RTC_FLAG_VALID);
    a.anchor_rtc_raw = anchor_in->anchor_rtc_raw;
    a.tz_offset_sec = anchor_in->tz_offset_sec;
    a.anchor_utc_sec = anchor_in->anchor_utc_sec;
    if (validate_rtc_anchor_fields(&a, err, err_sz) != 0) {
        return -1;
    }
    a.crc32 = pabl_crc32_update(0U, &a, offsetof(pabl_rtc_anchor_t, crc32));

    uint8_t blk[PABL_UPD_MISC_BLOCK_SIZE];
    if (pread_full(fd, blk, sizeof(blk), PABL_UPD_MISC_OFFSET) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "pread misc+0x%llx failed: %s",
                     (unsigned long long)PABL_UPD_MISC_OFFSET, strerror(errno));
        }
        return -1;
    }

    memcpy(blk + PABL_RTC_OFFSET_IN_BLOCK, &a, sizeof(a));
    if (pwrite_full(fd, blk, sizeof(blk), PABL_UPD_MISC_OFFSET) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "pwrite misc+0x%llx failed: %s",
                     (unsigned long long)PABL_UPD_MISC_OFFSET, strerror(errno));
        }
        return -1;
    }
    if (fsync(fd) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "fsync misc failed: %s", strerror(errno));
        }
        return -1;
    }

    pabl_rtc_anchor_t verify;
    int state = PABL_RTC_STATE_EMPTY;
    if (pabl_read_rtc_anchor_fd(fd, &verify, &state, err, err_sz) != 0 ||
        state != PABL_RTC_STATE_VALID ||
        memcmp(&verify, &a, sizeof(a)) != 0) {
        if (err && err_sz && err[0] == '\0') {
            snprintf(err, err_sz, "RTC anchor read-back verification mismatch");
        }
        return -1;
    }
    return 0;
}

int pabl_clear_rtc_anchor_fd(int fd, char *err, size_t err_sz)
{
    if (fd < 0) {
        if (err && err_sz) snprintf(err, err_sz, "invalid fd");
        return -1;
    }

    uint8_t blk[PABL_UPD_MISC_BLOCK_SIZE];
    if (pread_full(fd, blk, sizeof(blk), PABL_UPD_MISC_OFFSET) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "pread misc+0x%llx failed: %s",
                     (unsigned long long)PABL_UPD_MISC_OFFSET, strerror(errno));
        }
        return -1;
    }

    memset(blk + PABL_RTC_OFFSET_IN_BLOCK, 0, sizeof(pabl_rtc_anchor_t));
    if (pwrite_full(fd, blk, sizeof(blk), PABL_UPD_MISC_OFFSET) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "pwrite misc+0x%llx failed: %s",
                     (unsigned long long)PABL_UPD_MISC_OFFSET, strerror(errno));
        }
        return -1;
    }
    if (fsync(fd) != 0) {
        if (err && err_sz) {
            snprintf(err, err_sz, "fsync misc failed: %s", strerror(errno));
        }
        return -1;
    }

    pabl_rtc_anchor_t verify;
    int state = PABL_RTC_STATE_CORRUPT;
    if (pabl_read_rtc_anchor_fd(fd, &verify, &state, err, err_sz) != 0 ||
        state != PABL_RTC_STATE_EMPTY) {
        if (err && err_sz && err[0] == '\0') {
            snprintf(err, err_sz, "RTC anchor clear verification failed");
        }
        return -1;
    }
    return 0;
}
