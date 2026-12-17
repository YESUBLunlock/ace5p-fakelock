#define _GNU_SOURCE
#include "common.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#ifdef __linux__
#include <linux/fs.h>
#endif

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t read_be64(const uint8_t *p)
{
    return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) | ((uint64_t)p[2] << 40) |
           ((uint64_t)p[3] << 32) | ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
           ((uint64_t)p[6] << 8)  | (uint64_t)p[7];
}

static void write_be64(uint8_t *p, uint64_t v)
{
    p[0] = (uint8_t)(v >> 56);
    p[1] = (uint8_t)(v >> 48);
    p[2] = (uint8_t)(v >> 40);
    p[3] = (uint8_t)(v >> 32);
    p[4] = (uint8_t)(v >> 24);
    p[5] = (uint8_t)(v >> 16);
    p[6] = (uint8_t)(v >> 8);
    p[7] = (uint8_t)(v);
}

static uint64_t align_up_u64(uint64_t v, uint64_t a)
{
    return (v + a - 1ULL) & ~(a - 1ULL);
}

static int pread_full(int fd, void *buf, size_t len, uint64_t off)
{
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        size_t chunk = (len - done > 65536U) ? 65536U : (len - done);
        ssize_t n = pread(fd, p + done, chunk, (off_t)(off + done));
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
        size_t chunk = (len - done > 65536U) ? 65536U : (len - done);
        ssize_t n = pwrite(fd, p + done, chunk, (off_t)(off + done));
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

static int get_fd_size(int fd, uint64_t *out_sz)
{
    struct stat st;
    if (fstat(fd, &st) != 0) {
        return -1;
    }
    if (S_ISBLK(st.st_mode)) {
#ifdef BLKGETSIZE64
        uint64_t bsz = 0;
        if (ioctl(fd, BLKGETSIZE64, &bsz) == 0) {
            *out_sz = bsz;
            return 0;
        }
#endif
    }
    if (st.st_size > 0) {
        *out_sz = (uint64_t)st.st_size;
        return 0;
    }
    off_t end = lseek(fd, 0, SEEK_END);
    if (end < 0) {
        return -1;
    }
    *out_sz = (uint64_t)end;
    return 0;
}

static int is_all_zero(const uint8_t *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != 0) return 0;
    }
    return 1;
}

static int is_fd_region_zero(int fd, uint64_t off, uint64_t len)
{
    uint8_t buf[65536];
    uint64_t rem = len;
    uint64_t pos = off;
    while (rem > 0) {
        size_t chunk = (rem > sizeof(buf)) ? sizeof(buf) : (size_t)rem;
        if (pread_full(fd, buf, chunk, pos) != 0) {
            return -1;
        }
        if (!is_all_zero(buf, chunk)) {
            return 0;
        }
        pos += chunk;
        rem -= chunk;
    }
    return 1;
}

static int compute_boot_payload_end_hdr(const uint8_t *hdr, uint64_t total_size,
                                        uint64_t *out_pure_end, uint32_t *out_hdr_ver,
                                        char *err, size_t err_sz)
{
    if (!hdr || total_size < PABL_BOOT_PAGE_SIZE || !out_pure_end || !out_hdr_ver) {
        snprintf(err, err_sz, "invalid boot header buffer");
        return -1;
    }
    if (memcmp(hdr, "ANDROID!", 8) != 0) {
        snprintf(err, err_sz, "missing ANDROID! magic");
        return -1;
    }
    uint32_t ksz = read_le32(hdr + 8);
    uint32_t ver = read_le32(hdr + 40);
    if (ver > 4U) {
        snprintf(err, err_sz, "unsupported boot header_version %u", ver);
        return -1;
    }

    uint64_t total = 0;
    if (ver <= 2U) {
        uint32_t rsz = read_le32(hdr + 16);
        uint32_t ssz = read_le32(hdr + 24);
        uint32_t pg  = read_le32(hdr + 36);
        if (pg < 2048U || pg > 65536U || (pg & (pg - 1U)) != 0 || ksz == 0) {
            snprintf(err, err_sz, "invalid v0-v2 boot header");
            return -1;
        }
        total = (uint64_t)pg + align_up_u64(ksz, pg) + align_up_u64(rsz, pg) + align_up_u64(ssz, pg);
        if (ver >= 1U) total += align_up_u64(read_le32(hdr + 1632), pg);
        if (ver == 2U) total += align_up_u64(read_le32(hdr + 1648), pg);
    } else {
        uint32_t rsz = read_le32(hdr + 12);
        uint32_t hsz = read_le32(hdr + 20);
        if (ksz == 0) {
            snprintf(err, err_sz, "boot v3/v4 kernel_size is 0");
            return -1;
        }
        total = 4096ULL + align_up_u64(ksz, 4096ULL) + align_up_u64(rsz, 4096ULL);
        if (ver == 4U) {
            if (hsz < 1584U) {
                snprintf(err, err_sz, "invalid v4 header_size %u", hsz);
                return -1;
            }
            total += align_up_u64(read_le32(hdr + 1580), 4096ULL);
        }
    }

    if (total > total_size) {
        snprintf(err, err_sz, "truncated boot image: need 0x%llx got 0x%llx",
                 (unsigned long long)total, (unsigned long long)total_size);
        return -1;
    }

    *out_pure_end = total;
    *out_hdr_ver = ver;
    return 0;
}

int pabl_parse_front_boot(const uint8_t *buf, size_t size, uint64_t *out_pure_end,
                          uint32_t *out_hdr_ver, char *err, size_t err_sz)
{
    return compute_boot_payload_end_hdr(buf, (uint64_t)size, out_pure_end, out_hdr_ver, err, err_sz);
}

static int parse_avb0_pubkey(const uint8_t *vb, size_t vb_sz, uint8_t out_pk_sha256[32],
                             char *err, size_t err_sz)
{
    if (vb_sz < 256 || memcmp(vb, AVB_VBMETA_MAGIC, 4) != 0) {
        snprintf(err, err_sz, "invalid AVB0 header");
        return -1;
    }
    uint64_t auth_sz = read_be64(vb + 12);
    uint64_t aux_sz  = read_be64(vb + 20);
    uint64_t pk_off  = read_be64(vb + 64);
    uint64_t pk_sz   = read_be64(vb + 72);
    if (256ULL + auth_sz + aux_sz > vb_sz || pk_off + pk_sz > aux_sz || pk_sz == 0) {
        snprintf(err, err_sz, "AVB0 pubkey bounds invalid (auth=0x%llx aux=0x%llx pk=0x%llx+0x%llx)",
                 (unsigned long long)auth_sz, (unsigned long long)aux_sz,
                 (unsigned long long)pk_off, (unsigned long long)pk_sz);
        return -1;
    }
    pabl_sha256_ctx_t ctx;
    pabl_sha256_init(&ctx);
    pabl_sha256_update(&ctx, vb + 256 + auth_sz + pk_off, (size_t)pk_sz);
    pabl_sha256_final(&ctx, out_pk_sha256);
    return 0;
}

int pabl_inspect_stock_boot_fd(int fd, pabl_boot_avb_info_t *info, char *err, size_t err_sz)
{
    memset(info, 0, sizeof(*info));
    uint64_t fsz = 0;
    if (get_fd_size(fd, &fsz) != 0 || fsz < PABL_BOOT_PAGE_SIZE) {
        snprintf(err, err_sz, "failed to stat stock boot fd");
        return -1;
    }
    info->partition_size = fsz;

    uint8_t hdr[PABL_BOOT_PAGE_SIZE];
    if (pread_full(fd, hdr, sizeof(hdr), 0) != 0) {
        snprintf(err, err_sz, "failed to read stock boot header");
        return -1;
    }
    uint64_t pure_end = 0;
    uint32_t ver = 0;
    if (compute_boot_payload_end_hdr(hdr, fsz, &pure_end, &ver, err, err_sz) != 0) {
        return -1;
    }
    info->pure_payload_end = pure_end;
    info->header_version = ver;

    if (fsz < pure_end + AVB_FOOTER_SIZE) {
        return 0;
    }

    uint8_t footer[AVB_FOOTER_SIZE];
    if (pread_full(fd, footer, sizeof(footer), fsz - AVB_FOOTER_SIZE) != 0) {
        snprintf(err, err_sz, "failed reading AVB footer");
        return -1;
    }
    if (memcmp(footer, AVB_FOOTER_MAGIC, 4) != 0) {
        return 0;
    }

    uint32_t vmaj = read_be32(footer + 4);
    uint64_t orig_sz = read_be64(footer + 12);
    uint64_t vb_off = read_be64(footer + 20);
    uint64_t vb_sz = read_be64(footer + 28);
    uint64_t footer_start = fsz - AVB_FOOTER_SIZE;

    if (vmaj != 1U || orig_sz < pure_end || vb_off < orig_sz ||
        vb_sz < 256ULL || vb_sz > PABL_TB_MAX_VBMETA_SIZE ||
        vb_off > footer_start || vb_sz > (footer_start - vb_off)) {
        snprintf(err, err_sz, "invalid AVB footer (orig=0x%llx vb=0x%llx+0x%llx)",
                 (unsigned long long)orig_sz, (unsigned long long)vb_off, (unsigned long long)vb_sz);
        return -1;
    }

    if (orig_sz > pure_end) {
        uint64_t gap = orig_sz - pure_end;
        if (gap > AVB_GKI_MAX_EXTRA_SIZE || (gap & 0xFFFULL) != 0) {
            snprintf(err, err_sz, "unexpected pre-AVB gap 0x%llx", (unsigned long long)gap);
            return -1;
        }
    }

    if (is_fd_region_zero(fd, orig_sz, vb_off - orig_sz) != 1 ||
        is_fd_region_zero(fd, vb_off + vb_sz, footer_start - (vb_off + vb_sz)) != 1) {
        snprintf(err, err_sz, "non-zero bytes outside payload/vbmeta/footer in stock boot");
        return -1;
    }

    uint8_t *vb = (uint8_t *)malloc((size_t)vb_sz);
    if (!vb) {
        snprintf(err, err_sz, "oom allocating vbmeta");
        return -1;
    }
    if (pread_full(fd, vb, (size_t)vb_sz, vb_off) != 0) {
        free(vb);
        snprintf(err, err_sz, "failed reading vbmeta");
        return -1;
    }
    if (parse_avb0_pubkey(vb, (size_t)vb_sz, info->pubkey_sha256, err, err_sz) != 0) {
        free(vb);
        return -1;
    }
    free(vb);

    info->has_avb_footer = 1;
    info->has_pubkey = 1;
    info->orig_image_size = orig_sz;
    info->orig_vbmeta_offset = vb_off;
    info->vbmeta_size = vb_sz;
    return 0;
}

static int verify_meta_block(int phys_fd, pabl_trailing_boot_meta_t *meta, char *err, size_t err_sz)
{
    uint8_t blk[PABL_SECTOR_SIZE];
    if (pread_full(phys_fd, blk, sizeof(blk), PABL_BOOT_META_OFFSET) != 0) {
        snprintf(err, err_sz, "failed reading PABT meta block");
        return -1;
    }
    memcpy(meta, blk, sizeof(*meta));
    if (meta->magic != PABL_TRAILING_BOOT_MAGIC || meta->version != PABL_TRAILING_BOOT_VERSION ||
        meta->header_size != sizeof(*meta)) {
        snprintf(err, err_sz, "invalid PABT magic/version (0x%08x)", meta->magic);
        return -1;
    }
    uint32_t calc = pabl_crc32_update(0U, meta, offsetof(pabl_trailing_boot_meta_t, meta_crc32));
    if (calc != meta->meta_crc32) {
        snprintf(err, err_sz, "PABT meta CRC mismatch (got 0x%08x exp 0x%08x)", calc, meta->meta_crc32);
        return -1;
    }
    if (meta->payload_offset != PABL_BOOT_PAYLOAD_OFFSET || meta->payload_size < PABL_BOOT_PAGE_SIZE) {
        snprintf(err, err_sz, "PABT payload offset/size invalid");
        return -1;
    }
    return 0;
}

int pabl_inspect_phys_boot_fd(int fd, pabl_trailing_boot_meta_t *out_meta,
                              uint64_t *out_front_end, int *out_has_pk,
                              uint8_t out_pk_sha256[32], char *err, size_t err_sz)
{
    if (out_has_pk) *out_has_pk = 0;

    uint8_t front_hdr[PABL_BOOT_PAGE_SIZE];
    if (pread_full(fd, front_hdr, sizeof(front_hdr), 0) != 0) {
        snprintf(err, err_sz, "failed reading front PABL-FB header");
        return -1;
    }
    uint64_t f_end = 0;
    uint32_t f_ver = 0;
    if (compute_boot_payload_end_hdr(front_hdr, PABL_BOOT_META_OFFSET, &f_end, &f_ver, err, err_sz) != 0) {
        return -1;
    }
    (void)f_ver;
    if (out_front_end) *out_front_end = f_end;

    pabl_trailing_boot_meta_t meta;
    if (verify_meta_block(fd, &meta, err, err_sz) != 0) {
        return -1;
    }

    uint8_t buf[65536];
    uint32_t crc = 0;
    uint64_t rem = meta.payload_size;
    uint64_t pos = meta.payload_offset;
    while (rem > 0) {
        size_t chunk = (rem > sizeof(buf)) ? sizeof(buf) : (size_t)rem;
        if (pread_full(fd, buf, chunk, pos) != 0) {
            snprintf(err, err_sz, "failed reading trailing payload for CRC");
            return -1;
        }
        crc = pabl_crc32_update(crc, buf, chunk);
        pos += chunk;
        rem -= chunk;
    }
    if (crc != meta.payload_crc32) {
        snprintf(err, err_sz, "trailing payload CRC mismatch (got 0x%08x exp 0x%08x)",
                 crc, meta.payload_crc32);
        return -1;
    }

    if ((meta.flags & PABL_TB_FLAG_AVB_COMPACTED) && meta.payload_size >= AVB_FOOTER_SIZE) {
        uint8_t footer[AVB_FOOTER_SIZE];
        if (pread_full(fd, footer, sizeof(footer), meta.payload_offset + meta.payload_size - AVB_FOOTER_SIZE) == 0 &&
            memcmp(footer, AVB_FOOTER_MAGIC, 4) == 0) {
            uint64_t vb_off = read_be64(footer + 20);
            uint64_t vb_sz = read_be64(footer + 28);
            if (vb_sz >= 256ULL && vb_sz <= PABL_TB_MAX_VBMETA_SIZE &&
                vb_off + vb_sz <= meta.payload_size - AVB_FOOTER_SIZE) {
                uint8_t *vb = (uint8_t *)malloc((size_t)vb_sz);
                if (vb && pread_full(fd, vb, (size_t)vb_sz, meta.payload_offset + vb_off) == 0) {
                    char tmp_err[128];
                    if (out_pk_sha256 && parse_avb0_pubkey(vb, (size_t)vb_sz, out_pk_sha256, tmp_err, sizeof(tmp_err)) == 0) {
                        if (out_has_pk) *out_has_pk = 1;
                    }
                }
                free(vb);
            }
        }
    }

    if (out_meta) *out_meta = meta;
    return 0;
}

static void sha256_update_zeros(pabl_sha256_ctx_t *ctx, uint64_t count)
{
    static uint8_t zbuf[65536];
    while (count > 0) {
        size_t chunk = (count > sizeof(zbuf)) ? sizeof(zbuf) : (size_t)count;
        pabl_sha256_update(ctx, zbuf, chunk);
        count -= chunk;
    }
}

int pabl_read_phys_boot_meta_fast(int phys_fd, pabl_trailing_boot_meta_t *out_meta,
                                  uint8_t out_fp_sha256[32], char *err, size_t err_sz)
{
    pabl_trailing_boot_meta_t meta;
    if (verify_meta_block(phys_fd, &meta, err, err_sz) != 0) {
        return -1;
    }
    if ((meta.flags & (PABL_TB_FLAG_LOSSLESS_AVB | PABL_TB_FLAG_AVB_COMPACTED)) !=
        (PABL_TB_FLAG_LOSSLESS_AVB | PABL_TB_FLAG_AVB_COMPACTED)) {
        snprintf(err, err_sz, "trailing boot is legacy lossy v1 (flags=0x%x), cannot reconstruct lossless",
                 meta.flags);
        return -1;
    }
    if (meta.orig_image_size < PABL_BOOT_PAGE_SIZE ||
        meta.orig_partition_size < meta.orig_vbmeta_offset + 256ULL + AVB_FOOTER_SIZE ||
        meta.orig_vbmeta_offset < meta.orig_image_size ||
        meta.payload_size <= meta.orig_image_size + AVB_FOOTER_SIZE) {
        snprintf(err, err_sz, "invalid lossless metadata bounds");
        return -1;
    }
    uint64_t vb_sz = meta.payload_size - meta.orig_image_size - AVB_FOOTER_SIZE;
    if (vb_sz < 256ULL || vb_sz > PABL_TB_MAX_VBMETA_SIZE ||
        meta.orig_vbmeta_offset + vb_sz > meta.orig_partition_size - AVB_FOOTER_SIZE) {
        snprintf(err, err_sz, "invalid vbmeta size 0x%llx in lossless meta", (unsigned long long)vb_sz);
        return -1;
    }

    uint8_t hdr[PABL_BOOT_PAGE_SIZE];
    if (pread_full(phys_fd, hdr, sizeof(hdr), meta.payload_offset) != 0) {
        snprintf(err, err_sz, "failed reading trailing boot header");
        return -1;
    }
    uint8_t footer[AVB_FOOTER_SIZE];
    if (pread_full(phys_fd, footer, sizeof(footer),
                   meta.payload_offset + meta.orig_image_size + vb_sz) != 0) {
        snprintf(err, err_sz, "failed reading trailing AVB footer");
        return -1;
    }

    if (out_fp_sha256) {
        pabl_sha256_ctx_t ctx;
        pabl_sha256_init(&ctx);
        pabl_sha256_update(&ctx, &meta, sizeof(meta));
        pabl_sha256_update(&ctx, hdr, sizeof(hdr));
        pabl_sha256_update(&ctx, footer, sizeof(footer));
        pabl_sha256_final(&ctx, out_fp_sha256);
    }
    if (out_meta) {
        *out_meta = meta;
    }
    return 0;
}

int pabl_reconstruct_stock_boot_fd(int phys_fd, int out_fd, uint8_t out_sha256[32],
                                   char *err, size_t err_sz)
{
    pabl_trailing_boot_meta_t meta;
    if (verify_meta_block(phys_fd, &meta, err, err_sz) != 0) {
        return -1;
    }
    if ((meta.flags & (PABL_TB_FLAG_LOSSLESS_AVB | PABL_TB_FLAG_AVB_COMPACTED)) !=
        (PABL_TB_FLAG_LOSSLESS_AVB | PABL_TB_FLAG_AVB_COMPACTED)) {
        snprintf(err, err_sz, "trailing boot is legacy lossy v1 (flags=0x%x), cannot reconstruct lossless",
                 meta.flags);
        return -1;
    }
    if (meta.orig_image_size < PABL_BOOT_PAGE_SIZE ||
        meta.orig_partition_size < meta.orig_vbmeta_offset + 256ULL + AVB_FOOTER_SIZE ||
        meta.orig_vbmeta_offset < meta.orig_image_size ||
        meta.payload_size <= meta.orig_image_size + AVB_FOOTER_SIZE) {
        snprintf(err, err_sz, "invalid lossless metadata bounds");
        return -1;
    }

    uint64_t vb_sz = meta.payload_size - meta.orig_image_size - AVB_FOOTER_SIZE;
    if (vb_sz < 256ULL || vb_sz > PABL_TB_MAX_VBMETA_SIZE ||
        meta.orig_vbmeta_offset + vb_sz > meta.orig_partition_size - AVB_FOOTER_SIZE) {
        snprintf(err, err_sz, "invalid vbmeta size 0x%llx in lossless meta", (unsigned long long)vb_sz);
        return -1;
    }

    if (out_fd >= 0) {
        if (ftruncate(out_fd, 0) != 0 || ftruncate(out_fd, (off_t)meta.orig_partition_size) != 0) {
            snprintf(err, err_sz, "ftruncate out_fd failed: %s", strerror(errno));
            return -1;
        }
    }

    pabl_sha256_ctx_t sctx;
    pabl_sha256_init(&sctx);
    uint32_t crc = 0;

    /* 1. Copy [0 .. orig_image_size) */
    uint8_t buf[65536];
    uint64_t rem = meta.orig_image_size;
    uint64_t src_pos = meta.payload_offset;
    uint64_t dst_pos = 0;
    while (rem > 0) {
        size_t chunk = (rem > sizeof(buf)) ? sizeof(buf) : (size_t)rem;
        if (pread_full(phys_fd, buf, chunk, src_pos) != 0) {
            snprintf(err, err_sz, "read error during stock reconstruction");
            return -1;
        }
        crc = pabl_crc32_update(crc, buf, chunk);
        pabl_sha256_update(&sctx, buf, chunk);
        if (out_fd >= 0 && pwrite_full(out_fd, buf, chunk, dst_pos) != 0) {
            snprintf(err, err_sz, "write error during stock reconstruction");
            return -1;
        }
        src_pos += chunk;
        dst_pos += chunk;
        rem -= chunk;
    }

    /* 2. Zero gap [orig_image_size .. orig_vbmeta_offset) */
    sha256_update_zeros(&sctx, meta.orig_vbmeta_offset - meta.orig_image_size);

    /* 3. Copy vbmeta */
    uint8_t *vb = (uint8_t *)malloc((size_t)vb_sz);
    if (!vb) {
        snprintf(err, err_sz, "oom reading vbmeta");
        return -1;
    }
    if (pread_full(phys_fd, vb, (size_t)vb_sz, meta.payload_offset + meta.orig_image_size) != 0) {
        free(vb);
        snprintf(err, err_sz, "read vbmeta failed");
        return -1;
    }
    crc = pabl_crc32_update(crc, vb, (size_t)vb_sz);
    pabl_sha256_update(&sctx, vb, (size_t)vb_sz);
    if (out_fd >= 0 && pwrite_full(out_fd, vb, (size_t)vb_sz, meta.orig_vbmeta_offset) != 0) {
        free(vb);
        snprintf(err, err_sz, "write vbmeta failed");
        return -1;
    }
    free(vb);

    /* 4. Zero gap [orig_vbmeta_offset + vb_sz .. orig_partition_size - 64) */
    uint64_t footer_start = meta.orig_partition_size - AVB_FOOTER_SIZE;
    sha256_update_zeros(&sctx, footer_start - (meta.orig_vbmeta_offset + vb_sz));

    /* 5. Reconstruct original AVBf footer */
    uint8_t footer[AVB_FOOTER_SIZE];
    if (pread_full(phys_fd, footer, sizeof(footer),
                   meta.payload_offset + meta.orig_image_size + vb_sz) != 0) {
        snprintf(err, err_sz, "read AVB footer failed");
        return -1;
    }
    crc = pabl_crc32_update(crc, footer, sizeof(footer));
    if (crc != meta.payload_crc32) {
        snprintf(err, err_sz, "payload CRC mismatch during reconstruction (got 0x%08x exp 0x%08x)",
                 crc, meta.payload_crc32);
        return -1;
    }
    write_be64(footer + 12, meta.orig_image_size);
    write_be64(footer + 20, meta.orig_vbmeta_offset);
    pabl_sha256_update(&sctx, footer, sizeof(footer));
    if (out_fd >= 0 && pwrite_full(out_fd, footer, sizeof(footer), footer_start) != 0) {
        snprintf(err, err_sz, "write reconstructed AVB footer failed");
        return -1;
    }
    if (out_fd >= 0 && fsync(out_fd) != 0) {
        snprintf(err, err_sz, "fsync reconstructed boot failed");
        return -1;
    }

    pabl_sha256_final(&sctx, out_sha256);
    return 0;
}

int pabl_pack_lossless_trailing_boot(const uint8_t *front_buf, size_t front_len,
                                     int stock_fd, int target_fd,
                                     const uint8_t *expected_pk_sha256,
                                     uint8_t out_reconstructed_sha256[32],
                                     char *err, size_t err_sz)
{
    uint64_t front_pure_end = 0;
    uint32_t front_ver = 0;
    if (pabl_parse_front_boot(front_buf, front_len, &front_pure_end, &front_ver, err, err_sz) != 0) {
        return -1;
    }
    uint64_t front_aligned = align_up_u64(front_pure_end, PABL_SECTOR_SIZE);
    if (front_aligned > PABL_BOOT_META_OFFSET) {
        snprintf(err, err_sz, "front PABL-FB 0x%llx exceeds 0x%llx",
                 (unsigned long long)front_aligned, (unsigned long long)PABL_BOOT_META_OFFSET);
        return -1;
    }

    pabl_boot_avb_info_t sinfo;
    if (pabl_inspect_stock_boot_fd(stock_fd, &sinfo, err, err_sz) != 0) {
        return -1;
    }
    if (!sinfo.has_avb_footer || !sinfo.has_pubkey) {
        snprintf(err, err_sz, "stock boot missing AVBf/AVB0 pubkey");
        return -1;
    }
    if (expected_pk_sha256 && memcmp(expected_pk_sha256, sinfo.pubkey_sha256, 32) != 0) {
        char ehex[65], ghex[65];
        pabl_sha256_hex(expected_pk_sha256, ehex);
        pabl_sha256_hex(sinfo.pubkey_sha256, ghex);
        snprintf(err, err_sz, "OEM AVB pubkey mismatch! expected=%s got=%s (FBE protection)", ehex, ghex);
        return -1;
    }

    uint64_t target_sz = 0;
    if (get_fd_size(target_fd, &target_sz) != 0 || target_sz < sinfo.partition_size) {
        snprintf(err, err_sz, "target boot size 0x%llx < stock size 0x%llx",
                 (unsigned long long)target_sz, (unsigned long long)sinfo.partition_size);
        return -1;
    }

    {
        struct stat st_in, st_out;
        if (fstat(stock_fd, &st_in) == 0 && fstat(target_fd, &st_out) == 0) {
            if ((S_ISBLK(st_in.st_mode) && S_ISBLK(st_out.st_mode) && st_in.st_rdev == st_out.st_rdev) ||
                (!S_ISBLK(st_in.st_mode) && !S_ISBLK(st_out.st_mode) &&
                 st_in.st_dev == st_out.st_dev && st_in.st_ino == st_out.st_ino)) {
                snprintf(err, err_sz, "stock_fd and target_fd must not alias the same file/device");
                return -1;
            }
        }
    }

    uint64_t stored_sz = sinfo.orig_image_size + sinfo.vbmeta_size + AVB_FOOTER_SIZE;
    uint64_t aligned_stored = align_up_u64(stored_sz, PABL_SECTOR_SIZE);
    if (PABL_BOOT_PAYLOAD_OFFSET + aligned_stored > target_sz) {
        snprintf(err, err_sz, "packed trailing size 0x%llx exceeds target boot capacity",
                 (unsigned long long)aligned_stored);
        return -1;
    }

    uint8_t stock_sha[32];
    if (pabl_sha256_fd(stock_fd, 0, sinfo.partition_size, stock_sha) != 0) {
        snprintf(err, err_sz, "failed hashing stock boot");
        return -1;
    }

    /* Read rewritten footer from stock_fd and patch offsets to compact position */
    uint8_t footer[AVB_FOOTER_SIZE];
    if (pread_full(stock_fd, footer, sizeof(footer), sinfo.partition_size - AVB_FOOTER_SIZE) != 0) {
        snprintf(err, err_sz, "failed reading stock footer");
        return -1;
    }
    write_be64(footer + 12, sinfo.orig_image_size);
    write_be64(footer + 20, sinfo.orig_image_size);

    /* 1. Write front PABL-FB padded to 4K + 4K boundary clear if room remains */
    uint64_t full_front = (front_pure_end / PABL_SECTOR_SIZE) * PABL_SECTOR_SIZE;
    if (full_front > 0 && pwrite_full(target_fd, front_buf, (size_t)full_front, 0) != 0) {
        snprintf(err, err_sz, "failed writing front PABL-FB: %s", strerror(errno));
        return -1;
    }
    uint8_t zblk[PABL_SECTOR_SIZE];
    if (front_pure_end > full_front) {
        memset(zblk, 0, sizeof(zblk));
        memcpy(zblk, front_buf + full_front, (size_t)(front_pure_end - full_front));
        if (pwrite_full(target_fd, zblk, sizeof(zblk), full_front) != 0) {
            snprintf(err, err_sz, "failed writing front PABL-FB tail: %s", strerror(errno));
            return -1;
        }
    }
    if (front_aligned + PABL_SECTOR_SIZE <= PABL_BOOT_META_OFFSET) {
        memset(zblk, 0, sizeof(zblk));
        if (pwrite_full(target_fd, zblk, sizeof(zblk), front_aligned) != 0) {
            snprintf(err, err_sz, "failed clearing front boundary block: %s", strerror(errno));
            return -1;
        }
    }

    /* 2. Copy [0 .. orig_image_size) from stock_fd -> target_fd @ PABL_BOOT_PAYLOAD_OFFSET */
    uint32_t payload_crc = 0;
    uint8_t buf[65536];
    uint64_t full_base = (sinfo.orig_image_size / PABL_SECTOR_SIZE) * PABL_SECTOR_SIZE;
    uint64_t rem_base = sinfo.orig_image_size - full_base;
    uint64_t pos = 0;
    while (pos < full_base) {
        size_t chunk = ((full_base - pos) > sizeof(buf)) ? sizeof(buf) : (size_t)(full_base - pos);
        if (pread_full(stock_fd, buf, chunk, pos) != 0) {
            snprintf(err, err_sz, "failed reading stock boot body: %s", strerror(errno));
            return -1;
        }
        payload_crc = pabl_crc32_update(payload_crc, buf, chunk);
        if (pwrite_full(target_fd, buf, chunk, PABL_BOOT_PAYLOAD_OFFSET + pos) != 0) {
            snprintf(err, err_sz, "failed writing trailing boot body: %s", strerror(errno));
            return -1;
        }
        pos += chunk;
    }

    uint64_t trailer_len = rem_base + sinfo.vbmeta_size + AVB_FOOTER_SIZE;
    uint64_t aligned_trailer = align_up_u64(trailer_len, PABL_SECTOR_SIZE);
    uint8_t *trailer = (uint8_t *)calloc(1, (size_t)aligned_trailer);
    if (!trailer) {
        snprintf(err, err_sz, "oom allocating trailer");
        return -1;
    }
    if (rem_base > 0 && pread_full(stock_fd, trailer, (size_t)rem_base, full_base) != 0) {
        free(trailer);
        snprintf(err, err_sz, "failed reading stock base remainder");
        return -1;
    }
    if (pread_full(stock_fd, trailer + rem_base, (size_t)sinfo.vbmeta_size, sinfo.orig_vbmeta_offset) != 0) {
        free(trailer);
        snprintf(err, err_sz, "failed reading stock vbmeta");
        return -1;
    }
    memcpy(trailer + rem_base + sinfo.vbmeta_size, footer, AVB_FOOTER_SIZE);
    payload_crc = pabl_crc32_update(payload_crc, trailer, (size_t)trailer_len);

    if (pwrite_full(target_fd, trailer, (size_t)aligned_trailer,
                    PABL_BOOT_PAYLOAD_OFFSET + full_base) != 0) {
        int saved_errno = errno;
        free(trailer);
        snprintf(err, err_sz, "failed writing trailing tail+AVB: %s", strerror(saved_errno));
        return -1;
    }
    free(trailer);

    /* 3. Clear post-payload block and partition tail block (remove stale AVBf) */
    memset(zblk, 0, sizeof(zblk));
    if (PABL_BOOT_PAYLOAD_OFFSET + aligned_stored + PABL_SECTOR_SIZE <= target_sz) {
        if (pwrite_full(target_fd, zblk, sizeof(zblk),
                        PABL_BOOT_PAYLOAD_OFFSET + aligned_stored) != 0) {
            snprintf(err, err_sz, "failed clearing post-payload block: %s", strerror(errno));
            return -1;
        }
    }
    if (target_sz >= PABL_SECTOR_SIZE &&
        (target_sz - PABL_SECTOR_SIZE) > (PABL_BOOT_PAYLOAD_OFFSET + aligned_stored)) {
        if (pwrite_full(target_fd, zblk, sizeof(zblk), target_sz - PABL_SECTOR_SIZE) != 0) {
            snprintf(err, err_sz, "failed clearing target partition tail: %s", strerror(errno));
            return -1;
        }
    }

    /* 4. Write PABT metadata block last */
    pabl_trailing_boot_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.magic = PABL_TRAILING_BOOT_MAGIC;
    meta.version = PABL_TRAILING_BOOT_VERSION;
    meta.header_size = (uint16_t)sizeof(meta);
    meta.payload_offset = PABL_BOOT_PAYLOAD_OFFSET;
    meta.payload_size = stored_sz;
    meta.header_version = sinfo.header_version;
    meta.flags = PABL_TB_FLAG_AVB_COMPACTED | PABL_TB_FLAG_ZERO_TRIMMED | PABL_TB_FLAG_LOSSLESS_AVB;
    meta.payload_crc32 = payload_crc;
    meta.orig_image_size = sinfo.orig_image_size;
    meta.orig_vbmeta_offset = sinfo.orig_vbmeta_offset;
    meta.orig_partition_size = sinfo.partition_size;
    meta.meta_crc32 = pabl_crc32_update(0U, &meta, offsetof(pabl_trailing_boot_meta_t, meta_crc32));

    memset(zblk, 0, sizeof(zblk));
    memcpy(zblk, &meta, sizeof(meta));
    if (pwrite_full(target_fd, zblk, sizeof(zblk), PABL_BOOT_META_OFFSET) != 0 ||
        fsync(target_fd) != 0) {
        snprintf(err, err_sz, "failed writing/syncing PABT metadata: %s", strerror(errno));
        return -1;
    }

    /* 5. Read-back lossless round-trip proof */
    uint8_t recon_sha[32];
    if (pabl_reconstruct_stock_boot_fd(target_fd, -1, recon_sha, err, err_sz) != 0) {
        return -1;
    }
    if (memcmp(recon_sha, stock_sha, 32) != 0) {
        char shex[65], rhex[65];
        pabl_sha256_hex(stock_sha, shex);
        pabl_sha256_hex(recon_sha, rhex);
        snprintf(err, err_sz, "lossless readback mismatch! stock=%s recon=%s", shex, rhex);
        return -1;
    }
    if (out_reconstructed_sha256) {
        memcpy(out_reconstructed_sha256, recon_sha, 32);
    }
    return 0;
}

static int verify_pabl_uefi_kernel_magic(const uint8_t *kbuf, size_t ksz, char *err, size_t err_sz)
{
    if (!kbuf || ksz < 18U) {
        snprintf(err, err_sz, "kernel payload too small (%zu B)", ksz);
        return -1;
    }

    uint8_t hdr[256];
    size_t hdr_len = 0;

    if (kbuf[0] == 0x1FU && kbuf[1] == 0x8BU && kbuf[2] == 0x08U) {
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) {
            snprintf(err, err_sz, "zlib inflateInit2 failed");
            return -1;
        }
        zs.next_in = (Bytef *)(uintptr_t)kbuf;
        zs.avail_in = (uInt)ksz;

        uint8_t chunk[32768];
        int zrc = Z_OK;
        while (zrc == Z_OK) {
            zs.next_out = chunk;
            zs.avail_out = sizeof(chunk);
            zrc = inflate(&zs, Z_NO_FLUSH);
            size_t got = sizeof(chunk) - zs.avail_out;
            if (got > 0 && hdr_len < sizeof(hdr)) {
                size_t cp = sizeof(hdr) - hdr_len;
                if (cp > got) cp = got;
                memcpy(hdr + hdr_len, chunk, cp);
                hdr_len += cp;
            }
            if (zrc == Z_STREAM_END) {
                break;
            }
            if (zrc != Z_OK) {
                inflateEnd(&zs);
                snprintf(err, err_sz, "corrupt gzip UEFI payload (zlib=%d)", zrc);
                return -1;
            }
        }
        inflateEnd(&zs);
        if (zrc != Z_STREAM_END) {
            snprintf(err, err_sz, "truncated gzip UEFI payload");
            return -1;
        }
    } else {
        hdr_len = (ksz < sizeof(hdr)) ? ksz : sizeof(hdr);
        memcpy(hdr, kbuf, hdr_len);
    }

    if (hdr_len < 0xA0U) {
        snprintf(err, err_sz, "decompressed UEFI payload too small (%zu B)", hdr_len);
        return -1;
    }
    if (memcmp(hdr + 0x38, "ARMd", 4) != 0) {
        snprintf(err, err_sz, "missing BootShim ARM64 magic at +0x38");
        return -1;
    }
    if (memcmp(hdr + 0x98, "_FVH", 4) != 0) {
        snprintf(err, err_sz, "missing UEFI _FVH firmware volume header at +0x98");
        return -1;
    }
    return 0;
}

int pabl_validate_front_pabl_buf(const uint8_t *buf, size_t size, uint64_t *out_pure_end,
                                 uint32_t *out_hdr_ver, char *err, size_t err_sz)
{
    uint64_t pure_end = 0;
    uint32_t hdr_ver = 0;
    if (pabl_parse_front_boot(buf, size, &pure_end, &hdr_ver, err, err_sz) != 0) {
        return -1;
    }
    if (hdr_ver != 3U && hdr_ver != 4U) {
        snprintf(err, err_sz, "PABL-FB requires BootImg v3/v4 (got v%u)", hdr_ver);
        return -1;
    }
    uint32_t ksz = read_le32(buf + 8);
    uint32_t rsz = read_le32(buf + 12);
    if (ksz == 0 || rsz != 0) {
        snprintf(err, err_sz, "invalid PABL-FB v%u layout (ksz=%u rsz=%u)", hdr_ver, ksz, rsz);
        return -1;
    }
    if (pure_end > PABL_BOOT_META_OFFSET) {
        snprintf(err, err_sz, "PABL-FB payload 0x%llx exceeds front slot 0x%llx",
                 (unsigned long long)pure_end, (unsigned long long)PABL_BOOT_META_OFFSET);
        return -1;
    }
    if (size > pure_end && !is_all_zero(buf + pure_end, size - (size_t)pure_end)) {
        snprintf(err, err_sz, "non-zero trailing bytes after PABL-FB payload (0x%llx)",
                 (unsigned long long)pure_end);
        return -1;
    }
    if ((uint64_t)PABL_BOOT_PAGE_SIZE + ksz > pure_end) {
        snprintf(err, err_sz, "kernel_size out of bounds");
        return -1;
    }
    if (verify_pabl_uefi_kernel_magic(buf + PABL_BOOT_PAGE_SIZE, ksz, err, err_sz) != 0) {
        return -1;
    }
    if (out_pure_end) *out_pure_end = pure_end;
    if (out_hdr_ver) *out_hdr_ver = hdr_ver;
    return 0;
}

int pabl_slot_hosts_pabl_fb_fd(int fd, uint64_t *out_front_end, int *out_had_trailing,
                               pabl_trailing_boot_meta_t *out_meta, char *err, size_t err_sz)
{
    if (out_front_end) *out_front_end = 0;
    if (out_had_trailing) *out_had_trailing = 0;
    if (out_meta) memset(out_meta, 0, sizeof(*out_meta));

    uint64_t fsz = 0;
    if (get_fd_size(fd, &fsz) != 0 || fsz <= PABL_BOOT_PAYLOAD_OFFSET) {
        snprintf(err, err_sz, "slot partition size invalid for PABL-FB");
        return -1;
    }

    uint8_t hdr[PABL_BOOT_PAGE_SIZE];
    if (pread_full(fd, hdr, sizeof(hdr), 0) != 0) {
        snprintf(err, err_sz, "failed reading slot boot header");
        return -1;
    }

    uint64_t front_end = 0;
    uint32_t hdr_ver = 0;
    if (compute_boot_payload_end_hdr(hdr, PABL_BOOT_META_OFFSET, &front_end, &hdr_ver, err, err_sz) != 0) {
        return -1;
    }
    if (hdr_ver != 3U && hdr_ver != 4U) {
        snprintf(err, err_sz, "slot front header is v%u, not PABL-FB v3/v4", hdr_ver);
        return -1;
    }
    uint32_t ksz = read_le32(hdr + 8);
    uint32_t rsz = read_le32(hdr + 12);
    if (ksz == 0 || rsz != 0 || (uint64_t)PABL_BOOT_PAGE_SIZE + ksz > front_end) {
        snprintf(err, err_sz, "slot front boot is not PABL-FB (ksz=%u rsz=%u)", ksz, rsz);
        return -1;
    }

    uint8_t *kbuf = (uint8_t *)malloc(ksz);
    if (!kbuf) {
        snprintf(err, err_sz, "oom reading slot front kernel");
        return -1;
    }
    if (pread_full(fd, kbuf, ksz, PABL_BOOT_PAGE_SIZE) != 0) {
        free(kbuf);
        snprintf(err, err_sz, "failed reading slot front kernel");
        return -1;
    }
    int mrc = verify_pabl_uefi_kernel_magic(kbuf, ksz, err, err_sz);
    free(kbuf);
    if (mrc != 0) {
        return -1;
    }

    pabl_trailing_boot_meta_t meta;
    char tmp_err[128];
    if (verify_meta_block(fd, &meta, tmp_err, sizeof(tmp_err)) == 0) {
        if (out_had_trailing) *out_had_trailing = 1;
        if (out_meta) *out_meta = meta;
    }

    if (out_front_end) *out_front_end = front_end;
    return 0;
}

int pabl_flash_front_pabl_fd(int fd, const uint8_t *img_buf, size_t img_size, uint64_t pure_end,
                             int *out_trailing_preserved, uint64_t *out_trailing_size,
                             char *err, size_t err_sz)
{
    if (out_trailing_preserved) *out_trailing_preserved = 0;
    if (out_trailing_size) *out_trailing_size = 0;

    if (!img_buf || pure_end == 0 || pure_end > img_size || pure_end > PABL_BOOT_META_OFFSET) {
        snprintf(err, err_sz, "invalid front PABL-FB buffer parameters");
        return -1;
    }

    uint64_t old_front_end = 0;
    int had_trailing = 0;
    pabl_trailing_boot_meta_t old_meta;
    if (pabl_slot_hosts_pabl_fb_fd(fd, &old_front_end, &had_trailing, &old_meta, err, err_sz) != 0) {
        return -1;
    }

    uint64_t aligned_size = align_up_u64(pure_end, PABL_SECTOR_SIZE);
    if (aligned_size == 0 || aligned_size > PABL_BOOT_META_OFFSET) {
        snprintf(err, err_sz, "aligned PABL-FB size 0x%llx exceeds 0x%llx",
                 (unsigned long long)aligned_size, (unsigned long long)PABL_BOOT_META_OFFSET);
        return -1;
    }

    uint64_t max_touch = (old_front_end > aligned_size) ? old_front_end : aligned_size;
    uint64_t backup_len = align_up_u64(max_touch, PABL_SECTOR_SIZE) + PABL_SECTOR_SIZE;
    if (backup_len > PABL_BOOT_META_OFFSET) {
        backup_len = PABL_BOOT_META_OFFSET;
    }

    uint8_t *backup_buf = (uint8_t *)malloc((size_t)backup_len);
    uint8_t *write_buf = (uint8_t *)calloc(1U, (size_t)aligned_size);
    if (!backup_buf || !write_buf) {
        free(backup_buf);
        free(write_buf);
        snprintf(err, err_sz, "oom allocating front flash buffers");
        return -1;
    }

    if (pread_full(fd, backup_buf, (size_t)backup_len, 0) != 0) {
        free(backup_buf);
        free(write_buf);
        snprintf(err, err_sz, "failed backing up old front PABL-FB");
        return -1;
    }

    memcpy(write_buf, img_buf, (size_t)pure_end);

    uint8_t expected_sha[32];
    pabl_sha256_ctx_t sctx;
    pabl_sha256_init(&sctx);
    pabl_sha256_update(&sctx, write_buf, (size_t)aligned_size);
    pabl_sha256_final(&sctx, expected_sha);

    if (pwrite_full(fd, write_buf, (size_t)aligned_size, 0) != 0) {
        (void)pwrite_full(fd, backup_buf, (size_t)backup_len, 0);
        (void)fsync(fd);
        free(backup_buf);
        free(write_buf);
        snprintf(err, err_sz, "write front PABL-FB failed (restored old front)");
        return -1;
    }
    free(write_buf);

    if (aligned_size + PABL_SECTOR_SIZE <= PABL_BOOT_META_OFFSET) {
        uint8_t zblk[PABL_SECTOR_SIZE];
        memset(zblk, 0, sizeof(zblk));
        if (pwrite_full(fd, zblk, sizeof(zblk), aligned_size) != 0) {
            (void)pwrite_full(fd, backup_buf, (size_t)backup_len, 0);
            (void)fsync(fd);
            free(backup_buf);
            snprintf(err, err_sz, "write front boundary zero failed (restored old front)");
            return -1;
        }
    }

    if (fsync(fd) != 0) {
        (void)pwrite_full(fd, backup_buf, (size_t)backup_len, 0);
        (void)fsync(fd);
        free(backup_buf);
        snprintf(err, err_sz, "fsync front PABL-FB failed (restored old front)");
        return -1;
    }

    uint8_t rb_sha[32];
    if (pabl_sha256_fd(fd, 0, aligned_size, rb_sha) != 0 ||
        memcmp(rb_sha, expected_sha, 32) != 0) {
        (void)pwrite_full(fd, backup_buf, (size_t)backup_len, 0);
        (void)fsync(fd);
        free(backup_buf);
        snprintf(err, err_sz, "read-back SHA-256 mismatch (restored old front)");
        return -1;
    }

    if (had_trailing) {
        pabl_trailing_boot_meta_t after_meta;
        char meta_err[128];
        if (verify_meta_block(fd, &after_meta, meta_err, sizeof(meta_err)) != 0 ||
            memcmp(&after_meta, &old_meta, sizeof(old_meta)) != 0) {
            (void)pwrite_full(fd, backup_buf, (size_t)backup_len, 0);
            (void)fsync(fd);
            free(backup_buf);
            snprintf(err, err_sz, "PABT trailing meta check failed after flash (restored old front)");
            return -1;
        }
        if (out_trailing_preserved) *out_trailing_preserved = 1;
        if (out_trailing_size) *out_trailing_size = after_meta.payload_size;
    }

    free(backup_buf);
    return 0;
}
