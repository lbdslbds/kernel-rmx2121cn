// SPDX-License-Identifier: MIT
// Runner-only fixture builder. No paths from the caller or access to devices.
// stdin holds an empty disposable ext4 filesystem and its synthetic probe file.
// The only writable filesystem used by libext2fs is an anonymous memory file.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include <ext2fs/ext2fs.h>

#define BLOCK 4096U
#define DISK (8U * 1024U * 1024U)
#define PAYLOAD (6U * 1024U * 1024U + 65536U + 8192U * 14U)
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "shared-ext4: failed at line %d: %s\n", \
                                                __LINE__, #expr); exit(1); } } while (0)
static unsigned char image[DISK], marker[PAYLOAD];

int main(void)
{
    char path[64];
    ext2_ino_t ino;
    ext2_filsys fs;
    ext2_file_t f;
    struct ext2_inode inode;
    blk64_t first = 0, repeated = 0;
    unsigned written;
    int fd = memfd_create("synthetic-ext4", MFD_CLOEXEC);
    CHECK(fd >= 0 && fread(image, 1, DISK, stdin) == DISK);
    CHECK(fread(marker, 1, PAYLOAD, stdin) == PAYLOAD && fgetc(stdin) == EOF && !ferror(stdin));
    CHECK(write(fd, image, DISK) == DISK);
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    CHECK(!ext2fs_open(path, EXT2_FLAG_RW | EXT2_FLAG_64BITS | EXT2_FLAG_SHARE_DUP,
                       0, BLOCK, unix_io_manager, &fs));
    CHECK(fs->blocksize == BLOCK && ext2fs_blocks_count(fs->super) == DISK / BLOCK);
    CHECK(ext2fs_has_feature_shared_blocks(fs->super) && !ext2fs_has_feature_journal(fs->super));
    CHECK(!ext2fs_read_bitmaps(fs));
    CHECK(!ext2fs_namei(fs, EXT2_ROOT_INO, EXT2_ROOT_INO, "probe.bin", &ino));
    CHECK(!ext2fs_read_inode(fs, ino, &inode) && EXT2_I_SIZE(&inode) == 0);
    CHECK(!ext2fs_file_open(fs, ino, EXT2_FILE_WRITE, &f));
    CHECK(!ext2fs_file_write(f, marker, PAYLOAD, &written) && written == PAYLOAD);
    CHECK(!ext2fs_file_close(f));
    ext2fs_mark_super_dirty(fs);
    CHECK(!ext2fs_close(fs));

    // Reopen read-only to prove sharing was persisted, independently of the flag.
    CHECK(!ext2fs_open(path, EXT2_FLAG_64BITS, 0, BLOCK, unix_io_manager, &fs));
    CHECK(ext2fs_has_feature_shared_blocks(fs->super));
    CHECK(!ext2fs_read_inode(fs, ino, &inode) && EXT2_I_SIZE(&inode) == PAYLOAD);
    CHECK(!ext2fs_bmap2(fs, ino, &inode, NULL, 0, 0, NULL, &first));
    CHECK(!ext2fs_bmap2(fs, ino, &inode, NULL, 0, 7, NULL, &repeated));
    CHECK(first && first == repeated && first < DISK / BLOCK);
    CHECK(!ext2fs_close(fs));
    CHECK(pread(fd, image, DISK, 0) == DISK && !close(fd));
    CHECK(fwrite(image, 1, DISK, stdout) == DISK && !fflush(stdout));
    fprintf(stderr, "shared-ext4: logical blocks 0 and 7 share one physical block\n");
    return 0;
}
