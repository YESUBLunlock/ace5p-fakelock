#define _GNU_SOURCE
#include "common.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

static void write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static size_t make_gzip(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap)
{
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    assert(deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
                        16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    zs.next_in = (Bytef *)(uintptr_t)in;
    zs.avail_in = (uInt)in_len;
    zs.next_out = out;
    zs.avail_out = (uInt)out_cap;
    assert(deflate(&zs, Z_FINISH) == Z_STREAM_END);
    size_t out_len = out_cap - zs.avail_out;
    deflateEnd(&zs);
    return out_len;
}

static size_t build_synth_pabl_v4(uint8_t *buf, size_t buf_cap, uint8_t fill_byte, int valid_uefi)
{
    memset(buf, 0, buf_cap);
    uint8_t raw[4096];
    for (size_t i = 0; i < sizeof(raw); i++) {
        raw[i] = (uint8_t)((i * 131U + fill_byte) & 0xFFU);
    }
    memcpy(raw + 0x38, "ARMd", 4);
    if (valid_uefi) {
        memcpy(raw + 0x98, "_FVH", 4);
    } else {
        memcpy(raw + 0x98, "NOPE", 4);
    }

    uint8_t gz[4096];
    size_t gz_len = make_gzip(raw, sizeof(raw), gz, sizeof(gz));
    assert(4096U + gz_len <= buf_cap);

    memcpy(buf, "ANDROID!", 8);
    write_le32(buf + 8, (uint32_t)gz_len);
    write_le32(buf + 12, 0U);      /* ramdisk_size = 0 */
    write_le32(buf + 20, 1584U);   /* v4 header_size */
    write_le32(buf + 40, 4U);      /* header_version = 4 */
    write_le32(buf + 1580, 0U);    /* signature_size = 0 */
    memcpy(buf + 4096, gz, gz_len);

    return (size_t)(4096U + ((gz_len + 4095U) & ~4095U));
}

int main(int argc, char **argv)
{
    char err[256] = {0};
    uint8_t old_front[32768];
    uint8_t new_front[32768];
    uint8_t bad_front[32768];

    size_t old_sz = build_synth_pabl_v4(old_front, sizeof(old_front), 0x11, 1);
    size_t new_sz = build_synth_pabl_v4(new_front, sizeof(new_front), 0x22, 1);
    size_t bad_sz = build_synth_pabl_v4(bad_front, sizeof(bad_front), 0x33, 0);

    uint64_t pure_end = 0;
    uint32_t hdr_ver = 0;

    /* 1. Valid synthetic PABL-FB v4 */
    assert(pabl_validate_front_pabl_buf(new_front, new_sz, &pure_end, &hdr_ver, err, sizeof(err)) == 0);
    assert(hdr_ver == 4U && pure_end == new_sz);

    /* 2. Reject missing _FVH, corrupt gzip, non-zero trailing, and oversized */
    assert(pabl_validate_front_pabl_buf(bad_front, bad_sz, &pure_end, &hdr_ver, err, sizeof(err)) != 0);

    uint8_t corrupt_gz[32768];
    memcpy(corrupt_gz, new_front, new_sz);
    corrupt_gz[4096 + 20] ^= 0xFFU;
    assert(pabl_validate_front_pabl_buf(corrupt_gz, new_sz, &pure_end, &hdr_ver, err, sizeof(err)) != 0);

    uint8_t nonzero_tail[32768];
    memcpy(nonzero_tail, new_front, new_sz);
    nonzero_tail[new_sz + 17] = 0xAAU;
    assert(pabl_validate_front_pabl_buf(nonzero_tail, new_sz + 4096, &pure_end, &hdr_ver, err, sizeof(err)) != 0);

    /* 3. Synthetic boot_a (PABL-FB + PABT + trailing) vs boot_b (stock Android) */
    const size_t part_sz = 10U * 1024U * 1024U;
    uint8_t *slot_a = calloc(1, part_sz);
    uint8_t *slot_b = calloc(1, part_sz);
    assert(slot_a && slot_b);

    memcpy(slot_a, old_front, old_sz);
    memset(slot_a + old_sz, 0xCC, 4096); /* dirty boundary sector that should be zeroed */

    /* Trailing payload at 0x800000 */
    const size_t tr_sz = 16384U;
    uint8_t *tr_orig = malloc(tr_sz);
    assert(tr_orig);
    for (size_t i = 0; i < tr_sz; i++) tr_orig[i] = (uint8_t)(i * 7U + 3U);
    memcpy(slot_a + PABL_BOOT_PAYLOAD_OFFSET, tr_orig, tr_sz);

    pabl_trailing_boot_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.magic = PABL_TRAILING_BOOT_MAGIC;
    meta.version = PABL_TRAILING_BOOT_VERSION;
    meta.header_size = (uint16_t)sizeof(meta);
    meta.payload_offset = PABL_BOOT_PAYLOAD_OFFSET;
    meta.payload_size = tr_sz;
    meta.header_version = 4U;
    meta.flags = PABL_TB_FLAG_ZERO_TRIMMED;
    meta.payload_crc32 = pabl_crc32_update(0U, tr_orig, tr_sz);
    meta.meta_crc32 = pabl_crc32_update(0U, &meta, offsetof(pabl_trailing_boot_meta_t, meta_crc32));
    memcpy(slot_a + PABL_BOOT_META_OFFSET, &meta, sizeof(meta));

    /* Stock boot_b (non-UEFI Android kernel + ramdisk) */
    memcpy(slot_b, "ANDROID!", 8);
    write_le32(slot_b + 8, 8192U);
    write_le32(slot_b + 12, 4096U);
    write_le32(slot_b + 20, 1584U);
    write_le32(slot_b + 40, 4U);
    memset(slot_b + 4096, 0x5A, 8192U);

    const char *pa = "/tmp/pabl_test_slot_a.img";
    const char *pb = "/tmp/pabl_test_slot_b.img";
    int fda = open(pa, O_RDWR | O_CREAT | O_TRUNC, 0600);
    int fdb = open(pb, O_RDWR | O_CREAT | O_TRUNC, 0600);
    assert(fda >= 0 && fdb >= 0);
    assert(write(fda, slot_a, part_sz) == (ssize_t)part_sz);
    assert(write(fdb, slot_b, part_sz) == (ssize_t)part_sz);
    fsync(fda);
    fsync(fdb);

    uint64_t f_end = 0;
    int had_tr = 0;
    pabl_trailing_boot_meta_t probed_meta;
    assert(pabl_slot_hosts_pabl_fb_fd(fda, &f_end, &had_tr, &probed_meta, err, sizeof(err)) == 0);
    assert(had_tr == 1 && f_end == old_sz);
    assert(pabl_slot_hosts_pabl_fb_fd(fdb, &f_end, &had_tr, &probed_meta, err, sizeof(err)) != 0);

    /* 4. Flash new front image onto boot_a and verify preservation */
    int preserved = 0;
    uint64_t tr_after = 0;
    assert(pabl_flash_front_pabl_fd(fda, new_front, new_sz, new_sz,
                                    &preserved, &tr_after, err, sizeof(err)) == 0);
    assert(preserved == 1 && tr_after == tr_sz);

    uint8_t *after = malloc(part_sz);
    assert(after);
    assert(pread(fda, after, part_sz, 0) == (ssize_t)part_sz);
    assert(memcmp(after, new_front, new_sz) == 0);
    for (size_t i = new_sz; i < new_sz + 4096U; i++) {
        assert(after[i] == 0);
    }
    assert(memcmp(after + PABL_BOOT_META_OFFSET, &meta, sizeof(meta)) == 0);
    assert(memcmp(after + PABL_BOOT_PAYLOAD_OFFSET, tr_orig, tr_sz) == 0);

    close(fda);
    close(fdb);
    unlink(pa);
    unlink(pb);
    free(after);
    free(tr_orig);
    free(slot_a);
    free(slot_b);

    /* Optional real-image roundtrip flash test */
    if (argc >= 3) {
        int rfd = open(argv[1], O_RDONLY);
        int sfd = open(argv[2], O_RDONLY);
        assert(rfd >= 0 && sfd >= 0);
        off_t rsz = lseek(rfd, 0, SEEK_END);
        off_t ssz = lseek(sfd, 0, SEEK_END);
        assert(rsz > 0 && ssz > (off_t)PABL_BOOT_PAYLOAD_OFFSET);
        lseek(rfd, 0, SEEK_SET);
        lseek(sfd, 0, SEEK_SET);
        uint8_t *rbuf = malloc((size_t)rsz);
        assert(rbuf && read(rfd, rbuf, (size_t)rsz) == rsz);
        close(rfd);

        uint64_t r_pure = 0;
        uint32_t r_ver = 0;
        assert(pabl_validate_front_pabl_buf(rbuf, (size_t)rsz, &r_pure, &r_ver, err, sizeof(err)) == 0);
        assert(r_ver == 4U && r_pure <= PABL_BOOT_META_OFFSET);

        uint8_t stock_sha[32];
        assert(pabl_sha256_fd(sfd, 0, (uint64_t)ssz, stock_sha) == 0);

        const char *rp = "/tmp/pabl_test_real_part.img";
        int pfd = open(rp, O_RDWR | O_CREAT | O_TRUNC, 0600);
        assert(pfd >= 0 && ftruncate(pfd, ssz) == 0);
        uint8_t recon_sha[32];
        assert(pabl_pack_lossless_trailing_boot(old_front, old_sz, sfd, pfd,
                                                NULL, recon_sha, err, sizeof(err)) == 0);
        assert(pabl_flash_front_pabl_fd(pfd, rbuf, (size_t)rsz, r_pure,
                                        &preserved, &tr_after, err, sizeof(err)) == 0);
        assert(preserved == 1);
        assert(pabl_reconstruct_stock_boot_fd(pfd, -1, recon_sha, err, sizeof(err)) == 0);
        assert(memcmp(recon_sha, stock_sha, 32) == 0);
        close(pfd);
        close(sfd);
        unlink(rp);
        free(rbuf);
        printf("test_flash_pabl: real-image test PASSED\n");
    }

    printf("test_flash_pabl: ALL PASSED\n");
    return 0;
}
