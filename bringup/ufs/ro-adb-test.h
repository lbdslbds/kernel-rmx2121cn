// SPDX-License-Identifier: MIT
// Included only in the separate dummy USB host, never in the phone init.
#include <sys/mount.h>

#ifdef RMX_RO_REAL_QUEUE
#define LAB_RELEASE "6.18.33-rmx2121-ro-sim"
static void status_line(void)
{
    char line[1024];
    FILE *fp = fopen("/sys/kernel/rmx_ro","re");
    CHECK(fp && fgets(line,sizeof(line),fp));
    fclose(fp);
    dprintf(1,"%s",line);
}
#else
#define LAB_RELEASE "6.18.33-rmx2121-ufs-lab"
static void status_line(void) {}
#endif

static int ro_exercise(void)
{
    static const char token[] = "0102030405060708090a0b0c0d0e0f10";
    static const char nonce[] = "101112131415161718191a1b1c1d1e1f";
    char cmd[2048], reply[4096];
    unsigned previous = 0;
    int negative = !access("/invalid-metadata",F_OK);
    // Existing PCI lab kernel has its own SCSI/management filter. Supply
    // only a stage-write sink, not any simulated block nodes or data.
#ifndef RMX_RO_REAL_QUEUE
    CHECK(!mount("/simulated","/sys/kernel",NULL,MS_BIND,NULL));
#endif
    status_line();
    snprintf(cmd,sizeof(cmd),"shell:id -u; uname -r; cat /proof/1; "
             "test ! -r /ufs.plan && test ! -w /sys/kernel/rmx_ro_step && test -w /proof/request "
             "&& echo private; echo '5 %s %s' > /proof/request; "
             "echo '2 %s %s' > /proof/request; sleep 0.1; "
             "test ! -e /proof/2 && test ! -e /proof/5 && echo rejected; echo END1",
             token,nonce,nonce,nonce);
    previous = followup(previous,cmd,"END1\n",reply,sizeof(reply));
    dprintf(1,"%s",reply);
    CHECK(!strcmp(reply,"2000\n" LAB_RELEASE "\nRMXMAP1 step=1\nready=1\nprivate\nrejected\nEND1\n"));
    const int stages[] = {2,3,4,5,6,9};
    for (unsigned i=0; i<sizeof(stages)/sizeof(stages[0]); i++) {
        int s = stages[i];
        const char *extra = s == 5 ?
            "for d in /dev/sd* /dev/dm-0; do if (exec 3<\"$d\") 2>/dev/null; then echo LEAK; fi; done; "
            "sha256sum /system_root/system/etc/hosts /system_root/system/bin/init; "
            "grep ' /system_root ' /proc/self/mountinfo; " :
            s == 9 ? "test ! -e /dev/dm-0 && ! grep -q ' /system_root ' /proc/self/mountinfo && echo CLEAN; " : "";
        snprintf(cmd,sizeof(cmd),"shell:echo '%d %s %s' > /proof/request; "
                 "while test ! -e /proof/%d && test ! -e /proof/failed; do sleep 0.05; done; "
                 "if test -e /proof/failed; then cat /proof/failed; else cat /proof/%d; %sfi; echo ENDX",
                 s,token,nonce,s,s,extra);
        previous = followup(previous,cmd,"ENDX\n",reply,sizeof(reply));
        dprintf(1,"%s",reply);
        status_line();
        if (negative && s == 4) {
            CHECK(strstr(reply,"RMXFAIL1 step=4 ") && strstr(reply,"cleanup=0 mapped=0 mounted=0"));
            CHECK(access("/dev/dm-0",F_OK) && access("/system_root",F_OK));
            dprintf(1,"RMX_NEGATIVE_OK rejected metadata\n");
            return 0;
        }
        CHECK(strstr(reply,"RMXMAP1 step=") && !strstr(reply,"LEAK"));
        if (s == 5) CHECK(strstr(reply," - erofs /dev/dm-0 ro") && strstr(reply,"ro,nosuid,nodev,noexec"));
        if (s == 9) CHECK(strstr(reply,"CLEAN\n"));
    }
    dprintf(1,"RMX_RO_TEST_OK uid=2000 USB_AUTH\n");
    return 0;
}
