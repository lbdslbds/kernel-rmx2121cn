/* SPDX-License-Identifier: MIT */
/* PID 1 for the QEMU-only FunctionFS loopback test. */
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
#include <unistd.h>

#define GADGET "/config/usb_gadget/rmx-test"
#define VENDOR "1d6b"
#define PRODUCT "0104"
#define PATH_SIZE 256

static const unsigned char ping[] = "rmx2121-functionfs";

struct usb_layout {
    struct usb_interface_descriptor intf;
    struct usb_endpoint_descriptor_no_audio out;
    struct usb_endpoint_descriptor_no_audio in;
} __attribute__((packed));

#define DATA_LAYOUT(packet) { \
    { .bLength = USB_DT_INTERFACE_SIZE, .bDescriptorType = USB_DT_INTERFACE, \
      .bNumEndpoints = 2, .bInterfaceClass = USB_CLASS_VENDOR_SPEC, \
      .iInterface = 1 }, \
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
    char interface[sizeof("RMX2121 diagnostic loopback")];
} __attribute__((packed)) strings = {
    .head = { .magic = FUNCTIONFS_STRINGS_MAGIC, .length = sizeof(strings),
              .str_count = 1, .lang_count = 1 },
    .language = 0x0409,
    .interface = "RMX2121 diagnostic loopback",
};

static void stop(const char *step)
{
    dprintf(STDOUT_FILENO, "rmx-usb: FAIL %s errno=%d\n", step, errno);
    while (1)
        pause();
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

static int read_field(const char *node, const char *name, char *buffer, size_t size)
{
    char path[PATH_SIZE];
    int length = snprintf(path, sizeof(path), "/sys/bus/usb/devices/%s/%s", node, name);
    if (length < 0 || (size_t)length >= sizeof(path))
        return 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t bytes = read(fd, buffer, size - 1);
    close(fd);
    if (bytes <= 0)
        return 0;
    buffer[bytes] = 0;
    buffer[strcspn(buffer, "\n")] = 0;
    return 1;
}

static int find_host_dev(void)
{
    for (int attempt = 0; attempt < 100; ++attempt) {
        DIR *dir = opendir("/sys/bus/usb/devices");
        check(dir != NULL, "open-usb-sysfs");
        struct dirent *item;
        int fd = -1;
        while ((item = readdir(dir)) != NULL) {
            char vendor[16], product[16], bus[16], number[16], speed[16], path[PATH_SIZE];
            if (!read_field(item->d_name, "idVendor", vendor, sizeof(vendor)) ||
                !read_field(item->d_name, "idProduct", product, sizeof(product)) ||
                strcmp(vendor, VENDOR) || strcmp(product, PRODUCT))
                continue;
            if (!read_field(item->d_name, "speed", speed, sizeof(speed)) || strcmp(speed, "480") ||
                !read_field(item->d_name, "busnum", bus, sizeof(bus)) ||
                !read_field(item->d_name, "devnum", number, sizeof(number)))
                continue;
            snprintf(path, sizeof(path), "/dev/bus/usb/%03d/%03d", atoi(bus), atoi(number));
            fd = open(path, O_RDWR | O_CLOEXEC);
            if (fd >= 0)
                break;
        }
        closedir(dir);
        if (fd >= 0)
            return fd;
        usleep(50000);
    }
    stop("host-enumeration");
    return -1;
}

static void wait_enabled(int ep0)
{
    for (int attempt = 0; attempt < 10; ++attempt) {
        struct pollfd fd = { .fd = ep0, .events = POLLIN };
        if (poll(&fd, 1, 500) <= 0)
            continue;
        struct usb_functionfs_event event;
        check(read(ep0, &event, sizeof(event)) == (ssize_t)sizeof(event), "functionfs-event");
        if (event.type == FUNCTIONFS_ENABLE)
            return;
    }
    stop("functionfs-enable");
}

static void endpoint_loop(int out, int in)
{
    unsigned char bytes[64];
    ssize_t count = read(out, bytes, sizeof(bytes));
    if (count != (ssize_t)sizeof(ping) || memcmp(bytes, ping, sizeof(ping)))
        _exit(1);
    for (ssize_t i = 0; i < count; ++i)
        bytes[i] ^= 0x5a;
    _exit(write(in, bytes, count) == count ? 0 : 2);
}

int main(void)
{
    check(mount("sysfs", "/sys", "sysfs", 0, NULL) == 0, "mount-sysfs");
    check(mount("devtmpfs", "/dev", "devtmpfs", 0, NULL) == 0, "mount-devtmpfs");
    mkdir_checked("/config");
    mkdir_checked("/ffs");
    check(mount("configfs", "/config", "configfs", 0, NULL) == 0, "mount-configfs");
    mkdir_checked(GADGET);
    set(GADGET "/idVendor", "0x" VENDOR);
    set(GADGET "/idProduct", "0x" PRODUCT);
    set(GADGET "/max_speed", "high-speed");
    mkdir_checked(GADGET "/configs/c.1");
    mkdir_checked(GADGET "/functions/ffs.rmx");
    check(mount("rmx", "/ffs", "functionfs", 0, NULL) == 0, "mount-functionfs");
    int ep0 = open_rw("/ffs/ep0");
    check(write(ep0, &descriptors, sizeof(descriptors)) == (ssize_t)sizeof(descriptors), "descriptors");
    check(write(ep0, &strings, sizeof(strings)) == (ssize_t)sizeof(strings), "strings");
    int out = open_rw("/ffs/ep1");
    int in = open_rw("/ffs/ep2");
    check(symlink(GADGET "/functions/ffs.rmx", GADGET "/configs/c.1/ffs.rmx") == 0, "link-function");
    set(GADGET "/UDC", "dummy_udc.0");
    int host = find_host_dev();
    dprintf(STDOUT_FILENO, "rmx-usb: enumerated-high-speed\n");
    int iface = 0;
    check(ioctl(host, USBDEVFS_CLAIMINTERFACE, &iface) == 0, "claim-interface");
    wait_enabled(ep0);
    struct usb_endpoint_descriptor out_desc = {0}, in_desc = {0};
    check(ioctl(out, FUNCTIONFS_ENDPOINT_DESC, &out_desc) == 0, "describe-bulk-out");
    check(ioctl(in, FUNCTIONFS_ENDPOINT_DESC, &in_desc) == 0, "describe-bulk-in");
    check(usb_endpoint_xfer_bulk(&out_desc) && usb_endpoint_dir_out(&out_desc) &&
          usb_endpoint_xfer_bulk(&in_desc) && usb_endpoint_dir_in(&in_desc), "endpoint-directions");
    pid_t child = fork();
    check(child >= 0, "fork-loopback");
    if (child == 0)
        endpoint_loop(out, in);

    unsigned char buffer[sizeof(ping)];
    memcpy(buffer, ping, sizeof(buffer));
    struct usbdevfs_bulktransfer transfer = {
        .ep = out_desc.bEndpointAddress, .len = sizeof(buffer), .timeout = 3000, .data = buffer,
    };
    check(ioctl(host, USBDEVFS_BULK, &transfer) == (int)sizeof(buffer), "host-bulk-out");
    transfer.ep = in_desc.bEndpointAddress;
    check(ioctl(host, USBDEVFS_BULK, &transfer) == (int)sizeof(buffer), "host-bulk-in");
    for (size_t i = 0; i < sizeof(buffer); ++i)
        check(buffer[i] == (ping[i] ^ 0x5a), "bulk-payload");
    int status;
    check(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
          WEXITSTATUS(status) == 0, "device-loopback-exit");
    dprintf(STDOUT_FILENO, "rmx-usb: functionfs-bulk-roundtrip-passed\n");
    while (1)
        pause();
}
