// SPDX-License-Identifier: MIT
// Private initramfs worker. The authenticated UID 2000 shell can write only
// a fixed-size step, token and nonce. No path, LBA, CDB or mount arguments.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/dm-ioctl.h>
#include <linux/fs.h>
#include <openssl/evp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#include "ro-policy.h"

#define PAGE_BYTES 4096U
#define CHUNK 131072U
#define MP "/system_root"
#define CTL "/dev/mapper/control"
#define STEP "/sys/kernel/rmx_ro_step"
#define NAME "system"
#define PIPE "/proof/request"
static struct rmx_ro_range r;
static unsigned partno, step;
static char disk[8], super[24], dm[24], token[33], challenge[33], *output;
static unsigned char nonce[16], expected[32];
static bool mapped, mounted, attempted;
static dev_t super_id, dm_id;
static unsigned char *buffer;
static FILE *proof;
static EVP_MD_CTX *metadata;

static int control(const char *cmd)
{
    int f = open(STEP,O_WRONLY|O_NOFOLLOW|O_CLOEXEC);
    if (f < 0) return -1;
    ssize_t n = write(f,cmd,strlen(cmd));
    int saved = errno;
    if (close(f)) return -1;
    errno = saved;
    return n == (ssize_t)strlen(cmd) ? 0 : -1;
}

static struct dm_ioctl *request(unsigned char *buf)
{
    memset(buf,0,PAGE_BYTES);
    struct dm_ioctl *io = (void *)buf;
    io->version[0] = 4;
    io->data_size = PAGE_BYTES;
    io->data_start = sizeof(*io);
    io->flags = DM_READONLY_FLAG;
    strcpy(io->name,NAME);
    return io;
}

static int teardown(void)
{
    if (mounted) {
        if (umount2(MP,0)) return -1;
        mounted = false;
    }
    if (mapped) {
        _Alignas(8) unsigned char buf[PAGE_BYTES];
        int ctl = open(CTL,O_RDWR|O_CLOEXEC|O_NOFOLLOW);
        if (ctl < 0) return -1;
        int rc = -1;
        for (int i=0; i<100; i++) {
            rc = ioctl(ctl,DM_DEV_REMOVE,request(buf));
            if (!rc || errno != EBUSY) break;
            usleep(10000);
        }
        close(ctl);
        if (rc) return -1;
        mapped = false;
    }
    if (attempted) {
        if (control("9")) return -1;
        attempted = false;
    }
    return 0;
}

static _Noreturn void fail(int line)
{
    int saved = errno;
    // Release any local block and file descriptors before the final attempt.
    close_range(3,~0U,0);
    int rc = teardown();
    int fd = open("/proof/failed.tmp",O_CREAT|O_WRONLY|O_EXCL|O_CLOEXEC,0444);
    if (fd >= 0) {
        dprintf(fd,"RMXFAIL1 step=%u line=%d errno=%d cleanup=%d mapped=%d mounted=%d\n",
                step,line,saved,rc,mapped,mounted);
        close(fd);
        rename("/proof/failed.tmp","/proof/failed");
    }
    _exit(1);
}
#define NEED(x) do { if (!(x)) fail(__LINE__); } while (0)

static void hex(const u8 *b, unsigned n, char *out)
{
    for (unsigned i=0; i<n; i++) snprintf(out+2*i,3,"%02x",b[i]);
}

static uint32_t le32(const u8 *p)
{
    uint32_t v;
    memcpy(&v,p,sizeof(v));
    return le32toh(v);
}

static uint64_t le64(const u8 *p)
{
    uint64_t v;
    memcpy(&v,p,sizeof(v));
    return le64toh(v);
}

static EVP_MD_CTX *start_hash(void)
{
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    NEED(ctx && EVP_DigestInit_ex(ctx,EVP_sha256(),NULL) == 1);
    return ctx;
}

static void add(EVP_MD_CTX *c, const void *d, size_t n)
{
    NEED(EVP_DigestUpdate(c,d,n) == 1);
}

static void finish(EVP_MD_CTX *ctx, char out[65], const unsigned char *match)
{
    u8 sum[32];
    unsigned n;
    NEED(EVP_DigestFinal_ex(ctx,sum,&n) == 1 && n == 32);
    EVP_MD_CTX_free(ctx);
    if (match) NEED(!memcmp(sum,match,32));
    hex(sum,32,out);
}

static void publish(void)
{
    char path[48];
    NEED(!fclose(proof));
    snprintf(path,sizeof(path),"/proof/%u",step);
    int f = open("/proof/building",O_CREAT|O_WRONLY|O_CLOEXEC|O_EXCL,0444);
    NEED(f >= 0 && strlen(output) < 3500 && write(f,output,strlen(output)) == (ssize_t)strlen(output));
    NEED(!close(f) && !rename("/proof/building",path));
    free(output);
    output = NULL;
}

static void plan(void)
{
    u8 data[81] = {0}, zero[16] = {0};
    int f = open("/ufs.plan",O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    struct stat st;
    NEED(f >= 0 && !fstat(f,&st) && S_ISREG(st.st_mode) && !(st.st_uid|st.st_gid) &&
         (st.st_mode & 07777) == 0400 && st.st_size == 80 && read(f,data,81) == 80 && !close(f));
    NEED(!memcmp(data,"RMXMAP01",8) && memcmp(data+8,zero,16));
    hex(data+8,16,token);
    r = (struct rmx_ro_range){rmx_read_be32(data+24),rmx_read_be32(data+28),
        rmx_read_be32(data+32),rmx_read_be32(data+36),rmx_read_be32(data+40)};
    partno = rmx_read_be32(data+44);
    NEED(rmx_range_valid(&r) && partno >= 1 && partno <= 128);
    memcpy(expected,data+48,32);
    explicit_bzero(data,sizeof(data));
    NEED(!posix_memalign((void **)&buffer,PAGE_BYTES,CHUNK));
}

static void attr(const char *dev, const char *key, char *out, size_t size)
{
    char path[160];
    NEED(snprintf(path,sizeof(path),"/sys/class/block/%s/%s",dev,key) < (int)sizeof(path));
    int f = open(path,O_RDONLY|O_CLOEXEC);
    NEED(f >= 0);
    ssize_t n = read(f,out,size-1);
    NEED(n > 0 && n < (ssize_t)size-1 && !close(f));
    out[n] = 0;
}

static u64 number(const char *dev, const char *key)
{
    char b[64], *end;
    attr(dev,key,b,sizeof(b));
    unsigned long long v = strtoull(b,&end,10);
    NEED(end != b && !strcmp(end,"\n"));
    return v;
}

static int open_block(const char *name, u32 blocks, dev_t *id)
{
    char path[80], spec[48], val[48];
    NEED(snprintf(path,sizeof(path),"/dev/%s",name) < (int)sizeof(path));
    int f = open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_DIRECT);
    struct stat st;
    int ro = 0, bs = 0;
    uint64_t size = 0;
    NEED(f >= 0 && !fstat(f,&st) && S_ISBLK(st.st_mode) && !(st.st_mode & 0007));
    NEED(!ioctl(f,BLKROGET,&ro) && ro == 1 && number(name,"ro") == 1);
    NEED(!ioctl(f,BLKSSZGET,&bs) && bs == PAGE_BYTES);
    NEED(!ioctl(f,BLKGETSIZE64,&size) && size == (u64)blocks*PAGE_BYTES &&
         number(name,"size") == (u64)blocks*8);
    snprintf(spec,sizeof(spec),"%u:%u\n",major(st.st_rdev),minor(st.st_rdev));
    attr(name,"dev",val,sizeof(val));
    NEED(!strcmp(spec,val));
    if (*id) NEED(*id == st.st_rdev);
    *id = st.st_rdev;
    return f;
}

static void identify(void)
{
    for (int retry=0; retry<500 && !*disk; retry++) {
        for (char letter='a'; letter<='z'; letter++) {
            char link[512], path[100], extra;
            snprintf(path,sizeof(path),"/sys/class/block/sd%c/device",letter);
            ssize_t n = readlink(path,link,sizeof(link)-1);
            if (n < 0) continue;
            NEED(n && n < (ssize_t)sizeof(link)-1);
            link[n] = 0;
            unsigned h,c,t,l;
            char *leaf = strrchr(link,'/');
            NEED(leaf && sscanf(leaf+1,"%u:%u:%u:%u%c",&h,&c,&t,&l,&extra) == 4);
            if (l != 2) continue;
            NEED(!*disk && !c && !t);
            snprintf(path,sizeof(path),"/dev/sd%c%u",letter,partno);
            if (!access(path,F_OK)) snprintf(disk,sizeof(disk),"sd%c",letter);
        }
        if (!*disk) usleep(10000);
    }
    NEED(*disk && number(disk,"queue/logical_block_size") == PAGE_BYTES);
    snprintf(super,sizeof(super),"%s%u",disk,partno);
    NEED(number(super,"partition") == partno && number(super,"start") == (u64)r.super*8);
    char events[1024];
    attr(super,"uevent",events,sizeof(events));
    NEED(strstr(events,"\nPARTNAME=super\n"));
    dev_t id = 0;
    int f = open_block(disk,r.blocks,&id);
    metadata = start_hash();
    EVP_MD_CTX *gpt = start_hash();
    for (u32 i=0; i<11; i++) {
        u32 b = i < 6 ? i : i == 10 ? r.blocks-1 : r.blocks-8+(i-6);
        u32 key = htobe32(b);
        NEED(pread(f,buffer,PAGE_BYTES,(off_t)b*PAGE_BYTES) == PAGE_BYTES);
        add(metadata,&key,4);
        add(metadata,buffer,PAGE_BYTES);
        add(gpt,&key,4);
        add(gpt,buffer,PAGE_BYTES);
    }
    NEED(!close(f));
    char digest[65];
    finish(gpt,digest,NULL);
    f = open_block(super,r.span,&super_id);
    NEED(!close(f));
    fprintf(proof,"disk=%s lun=2 blocks=%u super=%s start=%u span=%u ro=1 gpt=%s\n",
            disk,r.blocks,super,r.super,r.span,digest);
}

static void read_layout(void)
{
    static const u32 pages[6] = {1,2,3,19,35,51};
    int f = open_block(super,r.span,&super_id);
    for (unsigned i=0; i<6; i++) {
        u32 key = htobe32(r.super+pages[i]);
        u8 *p = buffer + i*PAGE_BYTES;
        NEED(pread(f,p,PAGE_BYTES,(off_t)pages[i]*PAGE_BYTES) == PAGE_BYTES);
        add(metadata,&key,4);
        add(metadata,p,PAGE_BYTES);
    }
    NEED(!close(f));
    char digest[65];
    finish(metadata,digest,expected);
    metadata = NULL;
    // All 17 pages are bound to the locally verified GPT and LP copies.
    NEED(le32(buffer) == 0x616c4467 && le32(buffer+4) == 52 &&
         le32(buffer+40) == 65536 && le32(buffer+44) == 2 &&
         le32(buffer+48) == PAGE_BYTES && !memcmp(buffer,buffer+PAGE_BYTES,52));
    const u8 *h = buffer+2*PAGE_BYTES;
    u32 bytes = le32(h+44);
    NEED(le32(h) == 0x414c5030 && le32(h+4) == 10 && le32(h+8) == 128 &&
         bytes && bytes <= PAGE_BYTES-128);
    for (unsigned i=1; i<4; i++) NEED(!memcmp(h,h+i*PAGE_BYTES,128+bytes));
    u32 parts = le32(h+84), eo = le32(h+92), extents = le32(h+96);
    NEED(!le32(h+80) && parts && parts <= bytes/52 && le32(h+88) == 52 &&
         eo == 52*parts && extents && extents <= (bytes-eo)/24 && le32(h+100) == 24);
    const u8 *extent = NULL;
    static const char target[36] = NAME;
    for (u32 i=0; i<parts; i++) {
        const u8 *p = h + 128 + 52*i;
        if (memcmp(p,target,sizeof(target))) continue;
        NEED(!extent && le32(p+36) == 1 && le32(p+40) < extents && le32(p+44) == 1);
        extent = h + 128 + eo + 24*le32(p+40);
    }
    NEED(extent && !le32(extent+8) && !le32(extent+20));
    u64 start = le64(extent+12), length = le64(extent);
    NEED(start == (u64)r.offset*8 && length == (u64)r.count*8);
    r.offset = start/8;
    r.count = length/8;
    fprintf(proof,"metadata=%s name=system copies=4 extents=1 offset=%u blocks=%u readonly=1\n",
            digest,r.offset,r.count);
}

static void map_system(void)
{
    _Alignas(8) unsigned char buf[PAGE_BYTES];
    int ctl = open(CTL,O_RDWR|O_CLOEXEC|O_NOFOLLOW);
    NEED(ctl >= 0 && !mapped && access("/dev/dm-0",F_OK));
    struct dm_ioctl *io = request(buf);
    NEED(!ioctl(ctl,DM_DEV_CREATE,io));
    mapped = true;
    io = request(buf);
    io->target_count = 1;
    struct dm_target_spec *t = (void *)(buf + io->data_start);
    t->length = (u64)r.count*8;
    strcpy(t->target_type,"linear");
    char params[80];
    int n = snprintf(params,sizeof(params),"%u:%u %llu",major(super_id),minor(super_id),
                     (unsigned long long)r.offset*8);
    NEED(n > 0 && n < (int)sizeof(params));
    memcpy(t+1,params,n+1);
    t->next = (sizeof(*t) + n + 1 + 7) & ~7U;
    NEED(!ioctl(ctl,DM_TABLE_LOAD,io));
    NEED(!ioctl(ctl,DM_DEV_SUSPEND,request(buf)));
    io = request(buf);
    NEED(!ioctl(ctl,DM_DEV_STATUS,io) && io->target_count == 1 &&
         (io->flags & DM_ACTIVE_PRESENT_FLAG) && (io->flags & DM_READONLY_FLAG) &&
         !(io->flags & DM_SUSPEND_FLAG));
    io = request(buf);
    io->flags |= DM_STATUS_TABLE_FLAG;
    NEED(!ioctl(ctl,DM_TABLE_STATUS,io) && io->target_count == 1 &&
         !(io->flags & DM_BUFFER_FULL_FLAG) && io->data_start <= PAGE_BYTES-sizeof(*t)-sizeof(params));
    t = (void *)(buf+io->data_start);
    NEED(!t->sector_start && t->length == (u64)r.count*8 && !strcmp(t->target_type,"linear") &&
         !memcmp(t+1,params,n+1));
    NEED(!close(ctl));
    strcpy(dm,"dm-0");
    for (int i=0; i<100 && access("/dev/dm-0",F_OK); i++) usleep(10000);
    char name[80];
    attr(dm,"dm/name",name,sizeof(name));
    NEED(!strcmp(name,NAME "\n"));
    int f = open_block(dm,r.count,&dm_id);
    NEED(pread(f,buffer,PAGE_BYTES,0) == PAGE_BYTES && !close(f));
    NEED(le32(buffer+1024) == 0xe0f5e1e2 && buffer[1024+12] == 12);
    fprintf(proof,"dm=%s id=%u:%u source=%u:%u offset512=%llu sectors=%llu target=linear ro=1\n",
            dm,major(dm_id),minor(dm_id),major(super_id),minor(super_id),
            (unsigned long long)r.offset*8,(unsigned long long)r.count*8);
}

static void attest(int fd, const char *label, u64 length)
{
    EVP_MD_CTX *plain = start_hash(), *bound = start_hash();
    add(bound,nonce,sizeof(nonce));
    add(bound,label,strlen(label)+1);
    u64 done = 0;
    while (done < length) {
        size_t want = length-done < CHUNK ? (size_t)(length-done) : CHUNK;
        ssize_t got = read(fd,buffer,want);
        NEED(got > 0 && (size_t)got <= want);
        add(plain,buffer,got);
        add(bound,buffer,got);
        done += (size_t)got;
    }
    NEED(read(fd,buffer,PAGE_BYTES) == 0 && !close(fd));
    char one[65], two[65];
    finish(plain,one,NULL);
    finish(bound,two,NULL);
    fprintf(proof,"object=%s bytes=%llu sha256=%s bound=%s\n",label,(unsigned long long)done,one,two);
}

static void check_mount(void)
{
    struct statfs fs;
    struct stat st;
    struct statvfs v;
    NEED(!stat(MP,&st) && st.st_dev == dm_id && !statfs(MP,&fs) && fs.f_type == 0xe0f5e1e2);
    unsigned long flags = ST_RDONLY | ST_NODEV | ST_NOEXEC | ST_NOSUID;
    NEED(!statvfs(MP,&v) && (v.f_flag & flags) == flags);
    fprintf(proof,"path=" MP " type=erofs ro=1 nosuid=1 nodev=1 noexec=1 blocksize=%lu\n",
            (unsigned long)v.f_bsize);
}

static void mount_system(void)
{
    map_system();
    NEED(!mkdir(MP,0755));
    NEED(!mount("/dev/dm-0",MP,"erofs",MS_RDONLY|MS_NODEV|MS_NOSUID|MS_NOEXEC,NULL));
    mounted = true;
    check_mount();
    char dest[64] = {0};
    NEED(readlink(MP "/init",dest,sizeof(dest)-1) == 16 && !strcmp(dest,"/system/bin/init"));
    fprintf(proof,"link=/init target=%s\n",dest);
    const char *const names[] = {"/system/etc/hosts","/system/bin/init","/system/build.prop","/system/bin/sh"};
    for (unsigned i=0; i<sizeof(names)/sizeof(names[0]); i++) {
        char path[96];
        NEED(snprintf(path,sizeof(path),MP "%s",names[i]) < (int)sizeof(path));
        int fd = open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
        struct stat s;
        NEED(fd >= 0 && !fstat(fd,&s) && S_ISREG(s.st_mode) && s.st_dev == dm_id &&
             s.st_size > 0 && s.st_size <= 32*1024*1024);
        attest(fd,names[i],s.st_size);
    }
}

static void perform(unsigned target)
{
    size_t count = 0;
    step = target;
    proof = open_memstream(&output,&count);
    NEED(proof);
    fprintf(proof,"RMXMAP1 step=%u\n",step);
    if (step == 1) {
        fprintf(proof,"ready=1\n");
    } else if (step == 2) {
        char b[80];
        int n = snprintf(b,sizeof(b),"2 %u %u %u %u %u",r.blocks,r.super,r.span,r.offset,r.count);
        NEED(n > 0 && n <= 64 && !control(b));
        fprintf(proof,"survey=1\n");
    } else if (step == 3) {
        attempted = true;
        NEED(!control("3"));
        identify();
    } else if (step == 4) {
        NEED(!control("4"));
        read_layout();
    } else if (step == 5) {
        NEED(!control("5"));
        mount_system();
    } else if (step == 6) {
        check_mount();
        /* An authenticated idle boundary while the mount is still live. */
        NEED(!control("6"));
        check_mount();
        attest(open_block(dm,r.count,&dm_id),"system",(u64)r.count*PAGE_BYTES);
        check_mount();
    } else {
        NEED(step == 9 && !teardown());
        fprintf(proof,"mounted=0 mapped=0 stopped=1\n");
    }
    publish();
}

static bool accept(const char rec[68])
{
    int n = rec[0]-'0';
    if (rec[1] != ' ' || rec[34] != ' ' || rec[67] != '\n' || memcmp(rec+2,token,32))
        return false;
    if (!((step < 6 && n == (int)step+1) || (step >= 3 && n == 9))) return false;
    for (int i=35; i<67; i++) {
        if (!((rec[i] >= '0' && rec[i] <= '9') || (rec[i] >= 'a' && rec[i] <= 'f'))) return false;
    }
    if (step == 1) {
        if (!memcmp(rec+35,token,32) || !memcmp(rec+35,"00000000000000000000000000000000",32)) return false;
        memcpy(challenge,rec+35,32);
        for (unsigned i=0; i<16; i++) NEED(sscanf(challenge+2*i,"%2hhx",&nonce[i]) == 1);
    }
    return !memcmp(challenge,rec+35,32);
}

void rmx_ro_helper(void)
{
    NEED(!prctl(PR_SET_DUMPABLE,0) && !getuid());
    umask(0);
    NEED(!mkdir("/proof",0755));
    plan();
    NEED(!mkfifo(PIPE,0020) && !chown(PIPE,0,2000));
    int pipefd = open(PIPE,O_RDWR|O_NOFOLLOW|O_CLOEXEC);
    NEED(pipefd >= 0);
    perform(1);
    while (step < 9) {
        char rec[68];
        size_t done = 0;
        while (done < sizeof(rec)) {
            ssize_t n = read(pipefd,rec+done,sizeof(rec)-done);
            if (n < 0 && errno == EINTR) continue;
            NEED(n > 0);
            done += (size_t)n;
        }
        if (accept(rec)) perform(rec[0]-'0');
        explicit_bzero(rec,sizeof(rec));
    }
    close(pipefd);
    unlink(PIPE);
}
