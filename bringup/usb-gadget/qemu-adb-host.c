// SPDX-License-Identifier: MIT
// Guest-only USB host for the dummy controller. Never included on the phone.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { dprintf(1,"RMX_TEST_FAIL file=%s line=%d errno=%d\n",__FILE__,__LINE__,errno); _exit(1); } } while (0)
static int fd, in, out;
static unsigned char data[4097];
#ifdef RMX_RO_TEST
static unsigned remote_id;
#endif
#ifdef RMX_UFS_LAB
#include "../ufs/guest.h"
static unsigned remote_id;
#endif

static int field(const char *node,const char *attr)
{
    char p[512],s[48];
    snprintf(p,sizeof(p),"/sys/bus/usb/devices/%s/%s",node,attr);
    FILE *f=fopen(p,"r");
    if (!f) return -1;
    int ok=fgets(s,sizeof(s),f)!=NULL;
    fclose(f);
    return ok ? strtol(s,NULL,!strncmp(attr,"id",2)?16:10) : -1;
}

static int locate(void)
{
    for (int i=0;i<500;i++) {
        DIR *d=opendir("/sys/bus/usb/devices");
        if (d) {
            struct dirent *e;
            while ((e=readdir(d))) {
                char *n=e->d_name;
                if (field(n,"idVendor")!=0x18d1 || field(n,"idProduct")!=0x4ee7) continue;
                CHECK(field(n,"speed")==480);
                char path[128];
                snprintf(path,sizeof(path),"/dev/bus/usb/%03d/%03d",field(n,"busnum"),field(n,"devnum"));
                int f=open(path,O_RDWR);
                if (f>=0) { closedir(d); return f; }
            }
            closedir(d);
        }
        usleep(50000);
    }
    return -1;
}

static void bulk(int ep,void *p,unsigned n)
{
    struct usbdevfs_bulktransfer b={.ep=ep,.data=p,.len=n,.timeout=12000};
    CHECK(ioctl(fd,USBDEVFS_BULK,&b)==(int)n);
}

static void sendpkt(const char *tag,unsigned a,unsigned b,void *p,unsigned n)
{
    unsigned h[6]={0,a,b,n,0,0};
    memcpy(h,tag,4); h[5]=~h[0];
    for (unsigned i=0;i<n;i++) h[4]+=((unsigned char *)p)[i];
    bulk(out,h,24);
    if (n) bulk(out,p,n);
}

static unsigned recvpacket(const char *tag,unsigned *a)
{
    unsigned h[6];
    bulk(in,h,24);
    CHECK(!memcmp(h,tag,4) && h[5]==~h[0] && h[3]<=4096);
#if defined(RMX_UFS_LAB) || defined(RMX_RO_TEST)
    remote_id=h[2];
#endif
    if (h[3]) bulk(in,data,h[3]);
    data[h[3]]=0; *a=h[1];
    return h[3];
}

#if defined(RMX_UFS_LAB) || defined(RMX_RO_TEST)
static unsigned followup(unsigned previous, char *cmd, const char *sentinel, char *reply, size_t room)
{
    unsigned a;
    sendpkt("OPEN",2,0,cmd,strlen(cmd)+1);
    CHECK(!recvpacket("OKAY",&a) && a!=previous && remote_id==2);
    unsigned local=a;
    reply[0]=0;
    while (!strstr(reply,sentinel)) {
        unsigned got=recvpacket("WRTE",&a);
        CHECK(a==local && remote_id==2 && got && !memchr(data,0,got) && strlen(reply)+got<room);
        strcat(reply,(char *)data);
        sendpkt("OKAY",2,local,NULL,0);
    }
    CHECK(!recvpacket("CLSE",&a) && a==local && remote_id==2);
    return local;
}
#endif

#ifdef RMX_UFS_LAB
// Stream actual binary data across the same authenticated dummy transport.
// Only digests and byte counts reach the console. No access to a raw volume.
static unsigned stream_file(unsigned previous, unsigned stream, const char *volume, unsigned mib)
{
    char command[128], hex[65];
    unsigned local, a, count=0, packets=0, length;
    unsigned bytes=mib*1024*1024 + 65536 + 8192*(sizeof("UFS ARM64 lab\n")-1);
    int n=snprintf(command,sizeof(command),"shell:test \"$(id -u)\" = 2000 && cat /%s/probe.bin",volume);
    CHECK(n>0 && n<(int)sizeof(command));
    sendpkt("OPEN",stream,0,command,n+1);
    CHECK(!recvpacket("OKAY",&local) && local>previous && remote_id==stream);
    EVP_MD_CTX *ctx=EVP_MD_CTX_new();
    CHECK(ctx && EVP_DigestInit_ex(ctx,EVP_sha256(),NULL));
    while (count<bytes) {
        unsigned got=recvpacket("WRTE",&a);
        CHECK(a==local && remote_id==stream && got && got<=bytes-count);
        CHECK(EVP_DigestUpdate(ctx,data,got));
        count+=got;
        packets++;
        sendpkt("OKAY",stream,local,NULL,0);
    }
    CHECK(!recvpacket("CLSE",&a) && a==local && remote_id==stream);
    unsigned char sum[32];
    CHECK(EVP_DigestFinal_ex(ctx,sum,&length) && length==32);
    EVP_MD_CTX_free(ctx);
    for (unsigned i=0;i<length;i++) snprintf(hex+2*i,3,"%02x",sum[i]);
    dprintf(1,"RMX_LP_STREAM %s bytes=%u packets=%u sha256=%s\n",volume,count,packets,hex);
    return local;
}
#endif

#ifdef RMX_RO_TEST
#include "../ufs/ro-adb-test.h"
#endif

int main(void)
{
    int child=fork();
    CHECK(child>=0);
    if (child) { execl("/init","init",(char *)NULL); CHECK(0); }
    fd=locate();
    CHECK(fd>=0);
#ifdef RMX_UFS_LAB
    enum guest_case scenario = check_ufs();
#endif
    int len=read(fd,data,4096), adb=0;
    for (int i=0;i+2<=len && data[i]>=2 && i+data[i]<=len;i+=data[i]) {
        if (data[i+1]==4 && data[i]>=9)
            adb=(data[i+5]==255 && data[i+6]==66 && data[i+7]==1);
        if (adb && data[i+1]==5 && data[i]>=7 && data[i+3]==2) {
            if (data[i+2]&128) in=data[i+2]; else out=data[i+2];
        }
    }
    CHECK(in && out);
    int iface=0;
    CHECK(ioctl(fd,USBDEVFS_CLAIMINTERFACE,&iface)==0);
    unsigned a;
    sendpkt("CNXN",0x01000001,4096,"host::",7);
    CHECK(recvpacket("AUTH",&a)==20 && a==1);
    FILE *f=fopen("/test-only.pem","r");
    CHECK(f);
    EVP_PKEY *key=PEM_read_PrivateKey(f,NULL,NULL,NULL);
    fclose(f);
    EVP_PKEY_CTX *ctx=EVP_PKEY_CTX_new(key,NULL);
    unsigned char sig[256];
    size_t n=sizeof(sig);
    CHECK(ctx && EVP_PKEY_sign_init(ctx)>0 && EVP_PKEY_CTX_set_rsa_padding(ctx,RSA_PKCS1_PADDING)>0 &&
          EVP_PKEY_CTX_set_signature_md(ctx,EVP_sha1())>0 && EVP_PKEY_sign(ctx,sig,&n,data,20)>0);
    sendpkt("AUTH",2,0,sig,n);
    CHECK(recvpacket("CNXN",&a)>0 && !strncmp((char *)data,"device::",8));
#ifdef RMX_RO_TEST
    return ro_exercise();
#endif
#ifdef RMX_UFS_LAB
    char cmd[]="shell:id -u; uname -r; "
               "for b in /sys/class/block/sd*; do d=${b##*/}; "
               "test -b /dev/$d && test \"$(cat $b/ro)\" = 1 || exit 2; "
               "if (exec 3</dev/$d) 2>/dev/null; then exit 3; fi; "
               "echo $d:ro:denied; done; echo UFS_DONE";
    const char *end="UFS_DONE\n";
#else
    char cmd[]="shell:id -u; uname -r";
    const char *end="6.18.33-rmx2121-usb-gadget-lab";
#endif
    sendpkt("OPEN",1,0,cmd,sizeof(cmd));
    CHECK(recvpacket("OKAY",&a)==0);
    unsigned local=a;
#ifdef RMX_UFS_LAB
    char reply[4096]={0};
#else
    char reply[512]={0};
#endif
    while (!strstr(reply,end)) {
        unsigned got=recvpacket("WRTE",&a);
        CHECK(a==local && got && strlen(reply)+got<sizeof(reply));
        strcat(reply,(char *)data);
        sendpkt("OKAY",1,local,NULL,0);
    }
    CHECK(!strncmp(reply,"2000\n",5));
#ifdef RMX_UFS_LAB
    CHECK(!strncmp(reply+5,"6.18.33-rmx2121-ufs-lab\n",strlen("6.18.33-rmx2121-ufs-lab\n")));
    dprintf(1,"RMX_UFS_ADB_BEGIN\n%s",reply);
    CHECK(!recvpacket("CLSE",&a) && a==local);
    if (scenario==IDLE) {
        struct timespec begin, end_time;
        CHECK(clock_gettime(CLOCK_MONOTONIC,&begin)==0);
        unsigned left=60;
        while (left) left=sleep(left);
        char again[]="shell:id -u; uname -r; cat /sys/class/block/sd?/ro; echo UFS_ALIVE";
        followup(local,again,"UFS_ALIVE\n",reply,sizeof(reply));
        CHECK(clock_gettime(CLOCK_MONOTONIC,&end_time)==0);
        CHECK(end_time.tv_sec-begin.tv_sec>=60);
        CHECK(!strcmp(reply,"2000\n6.18.33-rmx2121-ufs-lab\n1\n1\n1\nUFS_ALIVE\n"));
        dprintf(1,"RMX_UFS_ADB_SAME_TRANSPORT idle=60 uid=2000 ro=3\n");
    } else if (scenario==DYNAMIC || scenario==DENSE) {
        char lp[1024]="shell:id -u; "
                  "for d in dm-0 dm-1; do "
                  "test -b /dev/$d && test \"$(cat /sys/class/block/$d/ro)\" = 1 || exit 2; "
                  "if (exec 3</dev/$d) 2>/dev/null; then exit 3; fi; "
                  "echo $d:ro:denied; done; "
                  "sha256sum /system_lab/probe.bin /vendor_lab/probe.bin || exit 4; echo LP_DONE; ";
        const char names[] =
                    "for d in /dev/block/by-name/*; do test -b \"$d\" || exit 5; "
                    "if (exec 3<\"$d\") 2>/dev/null; then exit 6; fi; "
                    "echo ${d##*/}:denied; done; echo NAMES_DONE";
        if (scenario==DENSE) {
            CHECK(strlen(lp)+sizeof(names)<=sizeof(lp));
            strcat(lp,names);
        }
        local=followup(local,lp,scenario==DENSE?"NAMES_DONE\n":"LP_DONE\n",reply,sizeof(reply));
        dprintf(1,"RMX_LP_ADB_BEGIN\n%s",reply);
        if (scenario==DENSE) {
            local=stream_file(local,3,"system_lab",4);
            stream_file(local,4,"vendor_lab",6);
        }
    }
#endif
    dprintf(1,"RMX_TEST_OK high-speed AUTH uid=2000 uname=6.18.33\n");
    return 0;
}
