#define _GNU_SOURCE
#include "common.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <front_pabl_img> <stock_boot_img>...\n", argv[0]);
        return 2;
    }

    int ffd = open(argv[1], O_RDONLY);
    if (ffd < 0) {
        perror("open front_pabl_img");
        return 1;
    }
    struct stat fst;
    if (fstat(ffd, &fst) != 0 || fst.st_size <= 0) {
        perror("fstat front_pabl_img");
        close(ffd);
        return 1;
    }
    uint8_t *fbuf = malloc((size_t)fst.st_size);
    if (!fbuf || read(ffd, fbuf, (size_t)fst.st_size) != fst.st_size) {
        fprintf(stderr, "read front_pabl_img failed\n");
        free(fbuf);
        close(ffd);
        return 1;
    }
    close(ffd);

    for (int i = 2; i < argc; i++) {
        const char *stock_path = argv[i];
        int sfd = open(stock_path, O_RDONLY);
        if (sfd < 0) {
            perror(stock_path);
            free(fbuf);
            return 1;
        }
        struct stat sst;
        if (fstat(sfd, &sst) != 0 || sst.st_size <= 0) {
            perror("fstat stock_boot");
            close(sfd);
            free(fbuf);
            return 1;
        }

        uint8_t stock_sha[32];
        if (pabl_sha256_fd(sfd, 0, (uint64_t)sst.st_size, stock_sha) != 0) {
            fprintf(stderr, "sha256 stock failed: %s\n", stock_path);
            close(sfd);
            free(fbuf);
            return 1;
        }

        char tmp_path[256];
        snprintf(tmp_path, sizeof(tmp_path), "/tmp/pabl_test_part_%d.img", i);
        int tfd = open(tmp_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
        if (tfd < 0 || ftruncate(tfd, sst.st_size) != 0) {
            perror("create temp part");
            if (tfd >= 0) close(tfd);
            close(sfd);
            free(fbuf);
            return 1;
        }

        char err[256] = {0};
        uint8_t recon_sha[32];
        if (pabl_pack_lossless_trailing_boot(fbuf, (size_t)fst.st_size, sfd, tfd,
                                             NULL, recon_sha, err, sizeof(err)) != 0) {
            fprintf(stderr, "FAIL pack %s: %s\n", stock_path, err);
            close(tfd);
            close(sfd);
            unlink(tmp_path);
            free(fbuf);
            return 1;
        }

        /* Verify fast physical metadata fingerprint reader */
        pabl_trailing_boot_meta_t fast_meta;
        uint8_t fp1[32], fp2[32];
        if (pabl_read_phys_boot_meta_fast(tfd, &fast_meta, fp1, err, sizeof(err)) != 0 ||
            pabl_read_phys_boot_meta_fast(tfd, NULL, fp2, err, sizeof(err)) != 0 ||
            memcmp(fp1, fp2, 32) != 0 ||
            fast_meta.orig_partition_size != (uint64_t)sst.st_size) {
            fprintf(stderr, "FAIL fast meta read %s: %s\n", stock_path, err);
            close(tfd);
            close(sfd);
            unlink(tmp_path);
            free(fbuf);
            return 1;
        }
        uint8_t dummy_fp[32];
        char bad_err[128] = {0};
        if (pabl_read_phys_boot_meta_fast(sfd, NULL, dummy_fp, bad_err, sizeof(bad_err)) == 0) {
            fprintf(stderr, "FAIL fast meta accepted non-trailing stock boot %s\n", stock_path);
            close(tfd);
            close(sfd);
            unlink(tmp_path);
            free(fbuf);
            return 1;
        }

        /* Also reconstruct to a separate sparse file and verify byte-exact file hash */
        char recon_path[256];
        snprintf(recon_path, sizeof(recon_path), "/tmp/pabl_test_recon_%d.img", i);
        int rfd = open(recon_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
        uint8_t recon_file_sha[32];
        if (rfd < 0 || pabl_reconstruct_stock_boot_fd(tfd, rfd, recon_file_sha, err, sizeof(err)) != 0) {
            fprintf(stderr, "FAIL reconstruct %s: %s\n", stock_path, err);
            if (rfd >= 0) close(rfd);
            close(tfd);
            close(sfd);
            unlink(tmp_path);
            unlink(recon_path);
            free(fbuf);
            return 1;
        }
        uint8_t disk_sha[32];
        if (pabl_sha256_fd(rfd, 0, (uint64_t)sst.st_size, disk_sha) != 0) {
            fprintf(stderr, "FAIL hash reconstructed file %s\n", recon_path);
            close(rfd);
            close(tfd);
            close(sfd);
            unlink(tmp_path);
            unlink(recon_path);
            free(fbuf);
            return 1;
        }

        close(rfd);
        close(tfd);
        close(sfd);
        unlink(tmp_path);
        unlink(recon_path);

        if (memcmp(stock_sha, recon_sha, 32) != 0 || memcmp(stock_sha, disk_sha, 32) != 0) {
            fprintf(stderr, "FAIL SHA-256 mismatch on %s\n", stock_path);
            free(fbuf);
            return 1;
        }

        char hex[65];
        pabl_sha256_hex(stock_sha, hex);
        printf("PASS %s -> lossless round-trip exact SHA-256=%s\n", stock_path, hex);
    }

    free(fbuf);
    return 0;
}
