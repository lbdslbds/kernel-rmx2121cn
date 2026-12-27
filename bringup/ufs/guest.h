// SPDX-License-Identifier: MIT
// Included only by the QEMU dummy host, never by the diagnostic /init.
#include <linux/fs.h>
#include <openssl/evp.h>
#include <sys/stat.h>
#include <time.h>

#define LAB_BLOCK 4096U
struct part {
    char label[32];
    unsigned number, start, blocks;
    char sha[65];
};
struct unit {
    unsigned blocks, parts;
    char sha[65];
    struct part part[64];
};

static void attr(const char *dev, const char *name, char *buf, size_t size)
{
    char path[256];
    CHECK(snprintf(path, sizeof(path), "/sys/class/block/%s/%s", dev, name) < (int)sizeof(path));
    int f = open(path, O_RDONLY | O_CLOEXEC);
    CHECK(f >= 0);
    ssize_t n = read(f, buf, size - 1);
    CHECK(n > 0 && n < (ssize_t)size - 1);
    buf[n] = 0;
    CHECK(!close(f));
}

static unsigned long number(const char *dev, const char *name)
{
    char s[64], *end;
    attr(dev, name, s, sizeof(s));
    unsigned long value = strtoul(s, &end, 0);
    CHECK(end != s && !strcmp(end, "\n"));
    return value;
}

static unsigned identify(char disk)
{
    char dev[] = "sda", path[] = "/sys/class/block/sda/device", link[512];
    dev[2] = disk;
    snprintf(path, sizeof(path), "/sys/class/block/%s/device", dev);
    ssize_t n = readlink(path, link, sizeof(link) - 1);
    CHECK(n > 0 && n < (ssize_t)sizeof(link) - 1);
    link[n] = 0;
    char *leaf = strrchr(link, '/');
    unsigned host, chan, target, lun;
    char extra;
    CHECK(leaf && sscanf(leaf + 1, "%u:%u:%u:%u%c", &host, &chan, &target, &lun, &extra) == 4);
    CHECK(chan == 0 && target == 0 && lun < 3);
    CHECK(number(dev, "device/../../../vendor") == 0x1b36);
    CHECK(number(dev, "device/../../../device") == 0x0013);
    CHECK(number(dev, "queue/logical_block_size") == LAB_BLOCK);
    return lun;
}

static void check_bytes(const char *dev, unsigned blocks, const char *sha)
{
    char path[64];
    snprintf(path, sizeof(path), "/dev/%s", dev);
    int f = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    int ro = 0, bs = 0;
    uint64_t bytes = 0;
    CHECK(f >= 0 && !fstat(f, &st) && S_ISBLK(st.st_mode));
    CHECK(!ioctl(f, BLKROGET, &ro) && ro == 1);
    CHECK(!ioctl(f, BLKSSZGET, &bs) && bs == LAB_BLOCK);
    CHECK(!ioctl(f, BLKGETSIZE64, &bytes) && bytes == (uint64_t)blocks * LAB_BLOCK);
    CHECK(number(dev, "ro") == 1 && number(dev, "size") == bytes / 512);
    // sd_open rejects write opens. dm_blk_open leaves the read-only check to
    // blkdev_write_iter. Exercise that check only on our two QEMU mappings.
    int denied = open(path, O_WRONLY | O_CLOEXEC);
    if (!strcmp(dev, "dm-0") || !strcmp(dev, "dm-1")) {
        struct stat mapped;
        unsigned char test[LAB_BLOCK];
        memset(test, 0x5a, sizeof(test));
        CHECK(denied >= 0 && !fstat(denied, &mapped) && mapped.st_rdev == st.st_rdev);
        CHECK(!ioctl(denied, BLKROGET, &ro) && ro == 1);
        CHECK(pwrite(denied, test, sizeof(test), 0) == -1 && errno == EPERM);
        CHECK(!close(denied));
        dprintf(1, "RMX_LP_DENIED %s pwrite=EPERM\n", dev);
    } else {
        CHECK(denied == -1 && (errno == EROFS || errno == EACCES || errno == EPERM));
    }
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    CHECK(ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL));
    unsigned char buf[65536], sum[32];
    uint64_t done = 0;
    ssize_t n;
    while ((n = read(f, buf, sizeof(buf))) > 0) {
        CHECK(EVP_DigestUpdate(ctx, buf, (size_t)n));
        done += (size_t)n;
    }
    unsigned int len = 0;
    CHECK(n == 0 && done == bytes && EVP_DigestFinal_ex(ctx, sum, &len) && len == 32);
    EVP_MD_CTX_free(ctx);
    char hex[65];
    for (unsigned i = 0; i < len; i++) snprintf(hex + 2 * i, 3, "%02x", sum[i]);
    CHECK(!strcmp(hex, sha) && !close(f));
    dprintf(1, "RMX_UFS_HASH %s %s\n", dev, hex);
}

#include "guest-lp.h"
#include "guest-alias.h"

enum guest_case { BASIC, IDLE, DYNAMIC, DENSE };

static enum guest_case check_ufs(void)
{
    struct unit info[3] = {0};
    char super_dev[16] = {0};
    unsigned units, total_parts = 0;
    FILE *f = fopen("/expected", "r");
    CHECK(f && fscanf(f, "%u", &units) == 1 && (units == 2 || units == 3));
    for (unsigned i = 0; i < units; i++) {
        struct unit *u = &info[i];
        unsigned lun;
        CHECK(fscanf(f, "%u %u %64s %u", &lun, &u->blocks, u->sha, &u->parts) == 4);
        CHECK(lun == i && (u->parts == 0 || u->parts == 2 || (i == 2 && (u->parts == 1 || u->parts == 64))));
        total_parts += u->parts;
        for (unsigned j = 0; j < u->parts; j++) {
            struct part *p = &u->part[j];
            CHECK(fscanf(f, "%31s %u %u %u %64s", p->label, &p->number, &p->start, &p->blocks, p->sha) == 5);
            CHECK(p->number && p->number <= 128 && (!j || u->part[j-1].number < p->number));
        }
    }
    CHECK(!fclose(f));
    for (int i = 0; i < 600; i++) {
        unsigned ready = 0;
        DIR *nodes = opendir("/sys/class/block");
        CHECK(nodes);
        struct dirent *entry;
        while ((entry = readdir(nodes))) {
            if (strncmp(entry->d_name, "sd", 2)) continue;
            char path[320];
            snprintf(path, sizeof(path), "/dev/%s", entry->d_name);
            if (!access(path, F_OK)) ready++;
        }
        CHECK(!closedir(nodes));
        if (ready == units + total_parts) break;
        usleep(50000);
    }
    unsigned seen = 0;
    for (unsigned j = 0; j < units; j++) {
        char disk = 'a' + j;
        unsigned lun = identify(disk);
        CHECK(lun < units && !(seen & (1U << lun)));
        seen |= 1U << lun;
        struct unit *u = &info[lun];
        char dev[] = "sda";
        dev[2] = disk;
        dprintf(1, "RMX_UFS_DISK %s lun=%u parts=%u\n", dev, lun, u->parts);
        check_bytes(dev, u->blocks, u->sha);
        for (unsigned i = 0; i < u->parts; i++) {
            char name[16], event[2048], label[64];
            struct part *p = &u->part[i];
            snprintf(name, sizeof(name), "sd%c%u", disk, p->number);
            CHECK(number(name, "partition") == p->number);
            CHECK(number(name, "start") == p->start * (LAB_BLOCK / 512));
            attr(name, "uevent", event, sizeof(event));
            snprintf(label, sizeof(label), "\nPARTNAME=%s\n", p->label);
            CHECK(strstr(event, label));
            check_bytes(name, p->blocks, p->sha);
            if (!strcmp(p->label, "super")) {
                CHECK(lun == 2 && !*super_dev);
                dprintf(1, "RMX_LP_SUPER %s entry=%u lun=2\n", name, p->number);
                strcpy(super_dev, name);
            }
        }
        if (u->parts == 64) {
            CHECK(lun == 2 && *super_dev);
            verify_aliases(u,disk);
        }
    }
    DIR *d = opendir("/sys/class/block");
    CHECK(d);
    struct dirent *e;
    unsigned count = 0;
    while ((e = readdir(d))) if (e->d_name[0] != '.') count++;
    CHECK(!closedir(d) && seen == (1U << units) - 1 && count == units + total_parts);
    dprintf(1, "RMX_UFS_OK devices=%u ro=1\n", count);
    if (*super_dev) {
        check_super(super_dev);
        return info[2].parts == 64 ? DENSE : DYNAMIC;
    }
    return units == 3 ? IDLE : BASIC;
}
