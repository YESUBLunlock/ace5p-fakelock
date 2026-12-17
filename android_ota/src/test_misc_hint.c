#define _GNU_SOURCE
#include "common.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
    const char *tmp_path = "/tmp/pabl_test_misc_hint.bin";
    uint8_t orig[65536];
    for (size_t i = 0; i < sizeof(orig); i++) {
        orig[i] = (uint8_t)((i * 37U + 13U) & 0xFFU);
    }
    /* Plant sentinel signatures at 0x0000 (BCB), 0x1000 (PABL cfg), 0x8000 (VAB) */
    memcpy(orig + 0x0000, "bootonce-bootloader", 19);
    memcpy(orig + 0x1000, "PABL_SENTINEL_1000", 18);
    memcpy(orig + 0x8000, "VAB_SENTINEL_8000", 17);

    int fd = open(tmp_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    assert(fd >= 0);
    assert(write(fd, orig, sizeof(orig)) == (ssize_t)sizeof(orig));
    fsync(fd);

    char err[256] = {0};
    pabl_update_hint_t out;
    int state = -99;

    /* 1. Uninitialized region (magic != PABU) -> EMPTY */
    assert(pabl_read_update_hint_fd(fd, &out, &state, err, sizeof(err)) == 0);
    assert(state == PABL_HINT_STATE_EMPTY);

    /* 2. Write hint and verify round-trip */
    pabl_update_hint_t in;
    memset(&in, 0, sizeof(in));
    in.flags = PABL_UPD_FLAG_ENABLED | PABL_UPD_FLAG_MODULE_UPD;
    in.latest_pabl_ver_code = 123U;
    in.dismissed_ver_code = 0U;
    in.latest_mod_ver_code = 124U;
    in.checked_unix_time = 1797350400U;
    snprintf(in.latest_pabl_ver_name, sizeof(in.latest_pabl_ver_name), "v0.4.0-rc1");
    snprintf(in.latest_mod_ver_name, sizeof(in.latest_mod_ver_name), "v0.4.0");
    assert(pabl_write_update_hint_fd(fd, &in, err, sizeof(err)) == 0);

    assert(pabl_read_update_hint_fd(fd, &out, &state, err, sizeof(err)) == 0);
    assert(state == PABL_HINT_STATE_VALID);
    assert(out.magic == PABL_UPD_MISC_MAGIC);
    assert(out.struct_version == PABL_UPD_MISC_VERSION);
    assert(out.flags == in.flags);
    assert(out.latest_pabl_ver_code == 123U);
    assert(out.dismissed_ver_code == 0U);
    assert(out.latest_mod_ver_code == 124U);
    assert(out.checked_unix_time == 1797350400U);
    assert(strcmp(out.latest_pabl_ver_name, "v0.4.0-rc1") == 0);
    assert(strcmp(out.latest_mod_ver_name, "v0.4.0") == 0);

    /* 3. Update dismiss field */
    in.dismissed_ver_code = 123U;
    assert(pabl_write_update_hint_fd(fd, &in, err, sizeof(err)) == 0);
    assert(pabl_read_update_hint_fd(fd, &out, &state, err, sizeof(err)) == 0);
    assert(state == PABL_HINT_STATE_VALID);
    assert(out.dismissed_ver_code == 123U);

    /* 4. Reject invalid version name */
    pabl_update_hint_t bad = in;
    snprintf(bad.latest_pabl_ver_name, sizeof(bad.latest_pabl_ver_name), "v0.4.0\"bad");
    assert(pabl_write_update_hint_fd(fd, &bad, err, sizeof(err)) != 0);

    /* 5. Verify bytes outside [0x2000 .. 0x207F] are completely untouched */
    uint8_t cur[65536];
    assert(pread(fd, cur, sizeof(cur), 0) == (ssize_t)sizeof(cur));
    assert(memcmp(cur, orig, PABL_UPD_MISC_OFFSET) == 0);
    assert(memcmp(cur + PABL_UPD_MISC_OFFSET + sizeof(pabl_update_hint_t),
                  orig + PABL_UPD_MISC_OFFSET + sizeof(pabl_update_hint_t),
                  sizeof(orig) - (PABL_UPD_MISC_OFFSET + sizeof(pabl_update_hint_t))) == 0);

    /* 6. Corrupt one byte inside hint -> CORRUPT */
    uint8_t byte_flip = cur[PABL_UPD_MISC_OFFSET + 12] ^ 0x01U;
    assert(pwrite(fd, &byte_flip, 1, PABL_UPD_MISC_OFFSET + 12) == 1);
    assert(pabl_read_update_hint_fd(fd, &out, &state, err, sizeof(err)) == 0);
    assert(state == PABL_HINT_STATE_CORRUPT);

    /* 7. Clear hint -> EMPTY and outside bytes still untouched */
    assert(pabl_clear_update_hint_fd(fd, err, sizeof(err)) == 0);
    assert(pabl_read_update_hint_fd(fd, &out, &state, err, sizeof(err)) == 0);
    assert(state == PABL_HINT_STATE_EMPTY);
    assert(pread(fd, cur, sizeof(cur), 0) == (ssize_t)sizeof(cur));
    assert(memcmp(cur, orig, PABL_UPD_MISC_OFFSET) == 0);
    assert(memcmp(cur + PABL_UPD_MISC_OFFSET + sizeof(pabl_update_hint_t),
                  orig + PABL_UPD_MISC_OFFSET + sizeof(pabl_update_hint_t),
                  sizeof(orig) - (PABL_UPD_MISC_OFFSET + sizeof(pabl_update_hint_t))) == 0);

    /* 8. RTC anchor uninitialized -> EMPTY */
    pabl_rtc_anchor_t rtc_out;
    int rtc_state = -99;
    assert(pabl_read_rtc_anchor_fd(fd, &rtc_out, &rtc_state, err, sizeof(err)) == 0);
    assert(rtc_state == PABL_RTC_STATE_EMPTY);

    /* 9. Write RTC anchor alongside update hint and verify coexistence */
    assert(pabl_write_update_hint_fd(fd, &in, err, sizeof(err)) == 0);

    pabl_rtc_anchor_t rtc_in;
    memset(&rtc_in, 0, sizeof(rtc_in));
    rtc_in.flags = PABL_RTC_FLAG_VALID;
    rtc_in.anchor_rtc_raw = 123456789U;
    rtc_in.tz_offset_sec = 28800;
    rtc_in.anchor_utc_sec = 1797358897LL;
    assert(pabl_write_rtc_anchor_fd(fd, &rtc_in, err, sizeof(err)) == 0);

    assert(pabl_read_rtc_anchor_fd(fd, &rtc_out, &rtc_state, err, sizeof(err)) == 0);
    assert(rtc_state == PABL_RTC_STATE_VALID);
    assert(rtc_out.magic == PABL_RTC_MISC_MAGIC);
    assert(rtc_out.struct_version == PABL_RTC_MISC_VERSION);
    assert(rtc_out.flags == PABL_RTC_FLAG_VALID);
    assert(rtc_out.anchor_rtc_raw == 123456789U);
    assert(rtc_out.tz_offset_sec == 28800);
    assert(rtc_out.anchor_utc_sec == 1797358897LL);

    /* Update hint at 0x2000 must still be valid and clearing it must keep RTC anchor at 0x2100 */
    assert(pabl_read_update_hint_fd(fd, &out, &state, err, sizeof(err)) == 0);
    assert(state == PABL_HINT_STATE_VALID);
    assert(pabl_clear_update_hint_fd(fd, err, sizeof(err)) == 0);
    assert(pabl_read_rtc_anchor_fd(fd, &rtc_out, &rtc_state, err, sizeof(err)) == 0);
    assert(rtc_state == PABL_RTC_STATE_VALID);
    assert(rtc_out.anchor_utc_sec == 1797358897LL);

    /* 10. Reject invalid RTC anchor inputs */
    pabl_rtc_anchor_t bad_rtc = rtc_in;
    bad_rtc.anchor_rtc_raw = 0U;
    assert(pabl_write_rtc_anchor_fd(fd, &bad_rtc, err, sizeof(err)) != 0);
    bad_rtc = rtc_in;
    bad_rtc.anchor_utc_sec = 1000LL;
    assert(pabl_write_rtc_anchor_fd(fd, &bad_rtc, err, sizeof(err)) != 0);
    bad_rtc = rtc_in;
    bad_rtc.tz_offset_sec = 99999;
    assert(pabl_write_rtc_anchor_fd(fd, &bad_rtc, err, sizeof(err)) != 0);

    /* 11. Corrupt one byte inside RTC anchor -> CORRUPT */
    assert(pread(fd, cur, sizeof(cur), 0) == (ssize_t)sizeof(cur));
    uint8_t rtc_flip = cur[PABL_RTC_MISC_OFFSET + 8] ^ 0x01U;
    assert(pwrite(fd, &rtc_flip, 1, PABL_RTC_MISC_OFFSET + 8) == 1);
    assert(pabl_read_rtc_anchor_fd(fd, &rtc_out, &rtc_state, err, sizeof(err)) == 0);
    assert(rtc_state == PABL_RTC_STATE_CORRUPT);

    /* 12. Clear RTC anchor -> EMPTY, update hint intact, outside [0x2000..0x213F] untouched */
    assert(pabl_write_update_hint_fd(fd, &in, err, sizeof(err)) == 0);
    assert(pabl_write_rtc_anchor_fd(fd, &rtc_in, err, sizeof(err)) == 0);
    assert(pabl_clear_rtc_anchor_fd(fd, err, sizeof(err)) == 0);
    assert(pabl_read_rtc_anchor_fd(fd, &rtc_out, &rtc_state, err, sizeof(err)) == 0);
    assert(rtc_state == PABL_RTC_STATE_EMPTY);
    assert(pabl_read_update_hint_fd(fd, &out, &state, err, sizeof(err)) == 0);
    assert(state == PABL_HINT_STATE_VALID);
    assert(pabl_clear_update_hint_fd(fd, err, sizeof(err)) == 0);

    assert(pread(fd, cur, sizeof(cur), 0) == (ssize_t)sizeof(cur));
    assert(memcmp(cur, orig, PABL_UPD_MISC_OFFSET) == 0);
    assert(memcmp(cur + PABL_UPD_MISC_OFFSET + sizeof(pabl_update_hint_t),
                  orig + PABL_UPD_MISC_OFFSET + sizeof(pabl_update_hint_t),
                  PABL_RTC_MISC_OFFSET - (PABL_UPD_MISC_OFFSET + sizeof(pabl_update_hint_t))) == 0);
    assert(memcmp(cur + PABL_RTC_MISC_OFFSET + sizeof(pabl_rtc_anchor_t),
                  orig + PABL_RTC_MISC_OFFSET + sizeof(pabl_rtc_anchor_t),
                  sizeof(orig) - (PABL_RTC_MISC_OFFSET + sizeof(pabl_rtc_anchor_t))) == 0);

    close(fd);
    unlink(tmp_path);
    printf("test_misc_hint: ALL PASSED\n");
    return 0;
}
