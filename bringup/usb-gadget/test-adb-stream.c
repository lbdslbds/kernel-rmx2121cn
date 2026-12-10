// SPDX-License-Identifier: MIT
// CI only. The Python harness passes a connected socket, never a listener.
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
extern int serve_adb(int, int, const char *);
void stage(const char *name, int value) { fprintf(stderr,"%s %d\n",name,value); }
int main(int argc,char **argv)
{
    if (argc!=3) return 1;
    int fd=atoi(argv[1]);
    if (fcntl(fd,F_SETFD,FD_CLOEXEC)) return 2;
    return serve_adb(fd,fd,argv[2]);
}
