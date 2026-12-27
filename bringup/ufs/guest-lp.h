// SPDX-License-Identifier: MIT
// QEMU-only control process. Only the fixed, generated LP layout is accepted.
#include <linux/dm-ioctl.h>
#include <sys/mount.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>

#define META_BYTES (3U * 4096U + 4U * 65536U)
#define SUPER_SECTORS 32768U
#define DM_BUFFER 4096U

static uint32_t le32(const unsigned char *p)
{
    uint32_t n;
    memcpy(&n, p, sizeof(n));
    return le32toh(n);
}

static uint64_t le64(const unsigned char *p)
{
    uint64_t n;
    memcpy(&n, p, sizeof(n));
    return le64toh(n);
}

static struct dm_ioctl *dm_request(unsigned char *buf, const char *name)
{
    memset(buf, 0, DM_BUFFER);
    struct dm_ioctl *io = (void *)buf;
    io->version[0] = 4;
    io->data_size = DM_BUFFER;
    io->data_start = sizeof(*io);
    io->flags = DM_READONLY_FLAG;
    CHECK(strlen(name) < sizeof(io->name));
    strcpy(io->name, name);
    return io;
}

static void map_readonly(int ctl, dev_t device, const char *name, const unsigned char *extents,
                         unsigned count, unsigned expected_sectors)
{
    _Alignas(8) unsigned char buf[DM_BUFFER];
    struct dm_ioctl *io = dm_request(buf, name);
    CHECK(!ioctl(ctl, DM_DEV_CREATE, io));
    io = dm_request(buf, name);
    io->target_count = count;
    unsigned next = io->data_start;
    uint64_t logical = 0;
    for (unsigned i = 0; i < count; i++) {
        const unsigned char *e = extents + 24*i;
        uint64_t n = le64(e), physical = le64(e+12);
        CHECK(le32(e+8) == 0 && le32(e+20) == 0); // Linear on device zero.
        CHECK(n && physical >= 2048 && physical < SUPER_SECTORS && n <= SUPER_SECTORS - physical);
        CHECK(!((n|physical)&7) && logical+n <= expected_sectors);
        CHECK(next + sizeof(struct dm_target_spec) + 72 < DM_BUFFER);
        struct dm_target_spec *target = (void *)(buf+next);
        target->sector_start = logical;
        target->length = n;
        strcpy(target->target_type, "linear");
        int len = snprintf((char *)(target+1), 64, "%u:%u %llu", major(device), minor(device),
                           (unsigned long long)physical);
        CHECK(len > 0 && len < 64);
        target->next = (sizeof(*target) + len + 1 + 7) & ~7U;
        logical += n;
        next += target->next;
    }
    CHECK(logical == expected_sectors);
    CHECK(!ioctl(ctl, DM_TABLE_LOAD, io));
    io = dm_request(buf, name);
    CHECK(!ioctl(ctl, DM_DEV_SUSPEND, io)); // Resume the new read-only table.
    io = dm_request(buf, name);
    CHECK(!ioctl(ctl, DM_DEV_STATUS, io));
    CHECK((io->flags & DM_ACTIVE_PRESENT_FLAG) && (io->flags & DM_READONLY_FLAG) &&
          !(io->flags & DM_SUSPEND_FLAG) && io->target_count == count);
}

static void check_super(const char *dev)
{
    char path[64], expected[65], hex[65];
    FILE *manifest = fopen("/lp-expected","r");
    CHECK(manifest && fscanf(manifest,"%64s",expected)==1);
    snprintf(path,sizeof(path),"/dev/%s",dev);
    int block = open(path,O_RDONLY|O_CLOEXEC);
    struct stat st;
    uint64_t bytes = 0;
    CHECK(block >= 0 && !fstat(block,&st) && S_ISBLK(st.st_mode) && number(dev,"ro")==1);
    CHECK(!ioctl(block,BLKGETSIZE64,&bytes) && bytes == SUPER_SECTORS*512U);
    unsigned char *raw = malloc(META_BYTES), sum[32];
    unsigned len = 0;
    CHECK(raw && pread(block,raw,META_BYTES,0)==META_BYTES);
    CHECK(EVP_Digest(raw,META_BYTES,sum,&len,EVP_sha256(),NULL) && len == 32);
    for (unsigned i=0;i<32;i++) snprintf(hex+2*i,3,"%02x",sum[i]);
    CHECK(!strcmp(hex,expected));
    // The host has already verified both slots, their copies and all extent bounds.
    // Derive the actual target sectors from the UFS read, not from the host manifest.
    const unsigned char *geo = raw+4096, *h = raw+3*4096;
    CHECK(le32(geo)==0x616c4467 && le32(geo+4)==52 && le32(geo+40)==65536 &&
          le32(geo+44)==2 && le32(geo+48)==4096 && !memcmp(geo,geo+4096,4096));
    CHECK(le32(h)==0x414c5030 && le32(h+4)==10 && le32(h+8)==128 && le32(h+44)==432);
    CHECK(le32(h+80)==0 && le32(h+84)==2 && le32(h+88)==52);
    CHECK(le32(h+92)==104 && le32(h+96)==9 && le32(h+100)==24);
    CHECK(!memcmp(h,h+2*65536,2*65536));
    int ctl = open("/dev/mapper/control",O_RDWR|O_CLOEXEC);
    CHECK(ctl >= 0);
    const char *names[] = {"system_lab","vendor_lab"};
    const char *types[] = {"erofs","ext4"};
    for (unsigned i=0; i<2; i++) {
        const unsigned char *p = h+128+i*52;
        char name[36], image_sha[65], dm[16], node[48], mountpoint[48], current[64];
        unsigned blocks;
        CHECK(fscanf(manifest,"%35s %u %64s",name,&blocks,image_sha)==3);
        CHECK(!strcmp(name,names[i]) && !memcmp(p,name,strlen(name)+1) && le32(p+36)==1);
        unsigned start=le32(p+40), count=le32(p+44);
        CHECK(start==(i?5U:0U) && count==(i?4U:5U) && blocks==(i?2048U:1280U));
        map_readonly(ctl,st.st_rdev,name,h+128+104+start*24,count,blocks*8);
        snprintf(dm,sizeof(dm),"dm-%u",i);
        snprintf(node,sizeof(node),"/dev/%s",dm);
        for (int retry=0;retry<100 && access(node,F_OK);retry++) usleep(10000);
        attr(dm,"dm/name",current,sizeof(current));
        current[strcspn(current,"\n")]=0;
        CHECK(!strcmp(current,name));
        check_bytes(dm,blocks,image_sha);
        snprintf(mountpoint,sizeof(mountpoint),"/%s",name);
        CHECK(!mkdir(mountpoint,0755));
        CHECK(!mount(node,mountpoint,types[i],MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC,i?"noload":NULL));
        struct statvfs mounted;
        CHECK(!statvfs(mountpoint,&mounted) && (mounted.f_flag & ST_RDONLY));
        dprintf(1,"RMX_LP_MOUNT %s %s extents=%u ro=1\n",name,types[i],count);
    }
    free(raw);
    CHECK(!fclose(manifest) && !close(ctl) && !close(block));
    dprintf(1,"RMX_LP_OK metadata=verified volumes=2 ro=1\n");
}
