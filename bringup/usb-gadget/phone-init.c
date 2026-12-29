/* SPDX-License-Identifier: MIT */
/* PID 1 for the short, authenticated USB2 diagnostic. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usb/ch9.h>
#include <linux/usb/functionfs.h>
#include <linux/usbdevice_fs.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <signal.h>
#include <sys/prctl.h>
#include <unistd.h>

#define GADGET "/config/usb_gadget/rmx-device"
#define VENDOR "18d1"
#define PRODUCT "4ee7"
#define PATH_SIZE 256

extern int serve_adb(int, int, const char *);
#ifdef RMX_RO_HELPER
extern void rmx_ro_helper(void);
#endif

struct usb_layout {
    struct usb_interface_descriptor intf;
    struct usb_endpoint_descriptor_no_audio out;
    struct usb_endpoint_descriptor_no_audio in;
} __attribute__((packed));

#define DATA_LAYOUT(packet) { \
    { .bLength = USB_DT_INTERFACE_SIZE, .bDescriptorType = USB_DT_INTERFACE, \
      .bNumEndpoints = 2, .bInterfaceClass = USB_CLASS_VENDOR_SPEC, \
      .bInterfaceSubClass = 0x42, .bInterfaceProtocol = 1, .iInterface = 1 }, \
    { .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT, \
      .bEndpointAddress = USB_DIR_OUT | 1, .bmAttributes = USB_ENDPOINT_XFER_BULK, \
      .wMaxPacketSize = packet }, \
    { .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT, \
      .bEndpointAddress = USB_DIR_IN | 2, .bmAttributes = USB_ENDPOINT_XFER_BULK, \
      .wMaxPacketSize = packet }, \
}

static const struct {
    struct usb_functionfs_descs_head_v2 head;
    uint32_t fs_count;
    uint32_t hs_count;
    struct usb_layout fs;
    struct usb_layout hs;
} __attribute__((packed)) descriptors = {
    .head = { .magic = FUNCTIONFS_DESCRIPTORS_MAGIC_V2, .length = sizeof(descriptors),
              .flags = FUNCTIONFS_HAS_FS_DESC | FUNCTIONFS_HAS_HS_DESC },
    .fs_count = 3,
    .hs_count = 3,
    .fs = DATA_LAYOUT(64),
    .hs = DATA_LAYOUT(512),
};

static const struct {
    struct usb_functionfs_strings_head head;
    uint16_t language;
    char interface[sizeof("ADB Interface")];
} __attribute__((packed)) strings = {
    .head = { .magic = FUNCTIONFS_STRINGS_MAGIC, .length = sizeof(strings),
              .str_count = 1, .lang_count = 1 },
    .language = 0x0409,
    .interface = "ADB Interface",
};


// Repeated, checksummed milestones survive the observed warm-reset damage.
static int logfd=-1;
void stage(const char *name, int value)
{
    char text[40];
    static unsigned events;
    if (events++ >= 24) return;
    snprintf(text,sizeof(text),"%-16.16s:%08x",name,(unsigned)value);
    uint32_t crc=~0u;
    for (const char *p=text; *p; ++p) {
        crc^=(unsigned char)*p;
        for (int i=0;i<8;i++) crc=(crc>>1)^((crc&1)?0xedb88320u:0);
    }
    for (int i=0;i<31;i++)
        dprintf(logfd,"<6>RMXDEV1:%s:%08x:%02d%*s.\n",text,~crc,i,i%17,"");
}

static void stop(const char *step)
{
    stage(step,errno);
    for (;;) pause();
}

static void check(int ok, const char *step)
{
    if (!ok)
        stop(step);
}

static void mkdir_checked(const char *path)
{
    check(mkdir(path, 0755) == 0 || errno == EEXIST, path);
}

static int open_rw(const char *path)
{
    int fd = open(path, O_RDWR | O_CLOEXEC);
    check(fd >= 0, path);
    return fd;
}

static void set(const char *path, const char *value)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    check(fd >= 0 && write(fd, value, strlen(value)) == (ssize_t)strlen(value), path);
    check(close(fd) == 0, path);
}


static void controller(char *name, size_t size)
{
    for (int retry=0;retry<100;retry++) {
        DIR *dir=opendir("/sys/class/udc");
        if (dir) {
            struct dirent *e;
            while ((e=readdir(dir))) {
                if (e->d_name[0]=='.') continue;
                check(!*name && strlen(e->d_name)<size,"ambiguous-udc");
                strcpy(name,e->d_name);
            }
            closedir(dir);
            if (*name) return;
        }
        usleep(100000);
    }
    errno=ENODEV;
    stop("no-udc");
}

// FunctionFS bulk endpoints need blocking reads. Feed a pollable pipe so
// shell output never waits for another request from the host.
static void session(int out, int in)
{
    int channel[2];
    if (pipe2(channel,O_CLOEXEC)) _exit(110);
    pid_t reader=fork();
    if (reader<0) _exit(111);
    if (!reader) {
        prctl(PR_SET_PDEATHSIG,SIGKILL);
        close(channel[0]);
        unsigned char buf[4096];
        for (;;) {
            ssize_t n=read(out,buf,sizeof(buf));
            if (n<0 && errno==EINTR) continue;
            if (n<0) _exit(0);
            if (n && write(channel[1],buf,n)!=n) _exit(1);
        }
    }
    close(channel[1]);
    int result=serve_adb(channel[0],in,"/host.pem");
    stage("transport-end",result);
    kill(reader,SIGKILL);
    waitpid(reader,NULL,0);
    _exit(result);
}

int main(void)
{
    if (getpid()!=1) return 1;
    logfd=open("/dev/kmsg",O_WRONLY|O_CLOEXEC);
    stage("init",1);
    setenv("PATH","/bin",1);
    setenv("HOME","/",1);
    check(!mount("proc","/proc","proc",MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL),"mount-proc");
    check(!mount("sysfs","/sys","sysfs",MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL),"mount-sysfs");
    check(!mount("devtmpfs","/dev","devtmpfs",MS_NOSUID|MS_NOEXEC,NULL),"mount-dev");
    check(!mount("configfs","/config","configfs",0,NULL),"mount-config");
#ifdef RMX_RO_HELPER
    pid_t monitor=fork();
    check(monitor>=0,"storage-helper");
    if (!monitor) {
        rmx_ro_helper();
        _exit(0);
    }
#endif
    char udc[128]={0};
    controller(udc,sizeof(udc));
    stage("udc-found",1);
    mkdir_checked(GADGET);
    set(GADGET "/idVendor","0x" VENDOR);
    set(GADGET "/idProduct","0x" PRODUCT);
    set(GADGET "/max_speed","high-speed");
    mkdir_checked(GADGET "/strings/0x409");
    set(GADGET "/strings/0x409/serialnumber","RMX2121DIAG");
    set(GADGET "/strings/0x409/manufacturer","realme");
    set(GADGET "/strings/0x409/product","RMX2121 USB2 diagnostic");
    mkdir_checked(GADGET "/configs/c.1");
    set(GADGET "/configs/c.1/MaxPower","100");
    mkdir_checked(GADGET "/functions/ffs.adb");
    check(!mount("adb","/ffs","functionfs",0,NULL),"mount-ffs");
    int ep0=open_rw("/ffs/ep0");
    check(write(ep0,&descriptors,sizeof(descriptors))==sizeof(descriptors),"descriptors");
    check(write(ep0,&strings,sizeof(strings))==sizeof(strings),"strings");
    int out=open_rw("/ffs/ep1"), in=open_rw("/ffs/ep2");
    check(!symlink(GADGET "/functions/ffs.adb",GADGET "/configs/c.1/ffs.adb"),"link");
    set(GADGET "/UDC",udc);
    stage("udc-bound",1);
    pid_t worker=0;
    for (;;) {
        struct usb_functionfs_event e;
        ssize_t n=read(ep0,&e,sizeof(e));
        if (n<0 && errno==EINTR) continue;
        check(n==sizeof(e),"events");
        if (e.type==FUNCTIONFS_SETUP) {
            // Stall unsupported control requests in the opposite direction.
            ssize_t stall;
            do {
                stall = (e.u.setup.bRequestType & USB_DIR_IN) ?
                    read(ep0,NULL,0) : write(ep0,NULL,0);
            } while (stall < 0 && errno == EINTR);
            continue;
        }
        if (e.type!=FUNCTIONFS_ENABLE && e.type!=FUNCTIONFS_DISABLE && e.type!=FUNCTIONFS_UNBIND)
            continue;
        if (worker>0) {
            kill(worker,SIGKILL);
            waitpid(worker,NULL,0);
            worker=0;
        }
        while (waitpid(-1,NULL,WNOHANG)>0) {}
        if (e.type==FUNCTIONFS_ENABLE) {
            struct usb_endpoint_descriptor desc={0};
            check(!ioctl(out,FUNCTIONFS_ENDPOINT_DESC,&desc),"out-desc");
            stage("configured",desc.wMaxPacketSize);
            worker=fork();
            check(worker>=0,"fork");
            if (!worker) session(out,in);
        }
    }
}
