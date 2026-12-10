// SPDX-License-Identifier: MIT
// One authenticated, unprivileged legacy shell stream at a time. No sync,
// port forwarding, key enrollment, root service or network listener.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <unistd.h>

#define TAG(a,b,c,d) ((uint32_t)(a) | ((uint32_t)(b)<<8) | ((uint32_t)(c)<<16) | ((uint32_t)(d)<<24))
#define CNXN TAG('C','N','X','N')
#define AUTH TAG('A','U','T','H')
#define OPEN TAG('O','P','E','N')
#define OKAY TAG('O','K','A','Y')
#define WRTE TAG('W','R','T','E')
#define CLSE TAG('C','L','S','E')
#define MAXDATA 4096
struct header { uint32_t cmd, a, b, len, sum, magic; };
struct packet { struct header h; unsigned char data[MAXDATA+1]; };
static int rx, tx;
static unsigned char pending[MAXDATA+512];
static size_t pos, end;
static uint32_t version;
extern void stage(const char *name, int value);

static int put(int fd, const void *p, size_t n)
{
    while (n) {
        ssize_t r = write(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p = (const unsigned char *)p + r;
        n -= r;
    }
    return 0;
}

static int take(void *p, size_t n)
{
    while (n) {
        if (pos == end) {
            ssize_t r = read(rx, pending, MAXDATA);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return -1;
            pos = 0;
            end = r;
        }
        size_t chunk = end-pos < n ? end-pos : n;
        memcpy(p, pending+pos, chunk);
        pos += chunk;
        p = (unsigned char *)p + chunk;
        n -= chunk;
    }
    return 0;
}

static uint32_t checksum(const unsigned char *p, size_t n)
{
    uint32_t sum = 0;
    while (n--) sum += *p++;
    return sum;
}

static int sendpkt(uint32_t cmd, uint32_t a, uint32_t b, const void *p, size_t n)
{
    struct header h = {cmd,a,b,n,checksum(p,n),~cmd};
    if (n > MAXDATA || put(tx,&h,sizeof(h))) return -1;
    return put(tx,p,n);
}

static int recvpacket(struct packet *p)
{
    struct header *h = &p->h;
    if (take(h,sizeof(*h)) || h->magic != ~h->cmd || h->len > MAXDATA ||
        take(p->data,h->len)) return -1;
    p->data[h->len] = 0;
    if (h->cmd == CNXN) version = h->a;
    if (version < 0x01000001 && checksum(p->data,h->len) != h->sum) return -1;
    return 0;
}

// ADB signs the 20-byte AUTH token as an already-computed SHA-1 digest.
static int authorized(EVP_PKEY *key, const unsigned char token[20], struct packet *p)
{
    if (p->h.cmd != AUTH || p->h.a != 2 || p->h.len != 256) return 0;
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new(key,NULL);
    int ok = ctx && EVP_PKEY_verify_init(ctx) > 0 &&
        EVP_PKEY_CTX_set_rsa_padding(ctx,RSA_PKCS1_PADDING) > 0 &&
        EVP_PKEY_CTX_set_signature_md(ctx,EVP_sha1()) > 0 &&
        EVP_PKEY_verify(ctx,p->data,p->h.len,token,20) == 1;
    EVP_PKEY_CTX_free(ctx);
    return ok;
}

static int shell_stream(uint32_t local, uint32_t remote, const char *command)
{
    int in[2], out[2];
    if (pipe2(in,O_CLOEXEC) || pipe2(out,O_CLOEXEC)) return -1;
    pid_t child = fork();
    if (child < 0) return -1;
    if (!child) {
        if (setpgid(0,0) || prctl(PR_SET_PDEATHSIG,SIGKILL) ||
            dup2(in[0],0)<0 || dup2(out[1],1)<0 || dup2(out[1],2)<0) _exit(125);
        if (prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)) _exit(125);
#ifndef TEST_STREAM
        if (setgroups(0,NULL) || setgid(2000) || setuid(2000) || getuid()!=2000 ||
            prctl(PR_SET_PDEATHSIG,SIGKILL)) _exit(125);
#endif
        const char *sh = "/bin/sh";
        signal(SIGPIPE,SIG_DFL);
        if (*command) execl(sh,"sh","-c",command,(char *)NULL);
        else execl(sh,"sh","-i",(char *)NULL);
        _exit(127);
    }
    setpgid(child,child);
    close(in[0]); close(out[1]);
    int failure = sendpkt(OKAY,local,remote,NULL,0), waiting = 0;
    int extra=-1;
    while (!failure) {
        struct pollfd fds[] = {{rx,POLLIN,0},{waiting ? -1 : out[0],POLLIN,0}};
        if (!waiting && extra>=0) {
            unsigned char byte=extra;
            failure=sendpkt(WRTE,local,remote,&byte,1);
            extra=-1;
            waiting=1;
            continue;
        }
        if (pos != end) fds[0].revents = POLLIN;
        else if (poll(fds,2,-1)<0) {
            if (errno==EINTR) continue;
            failure = -1;
            break;
        }
        if (fds[0].revents) {
            struct packet p;
            if (recvpacket(&p)) { failure=-1; break; }
            if (p.h.cmd == OPEN) {
                failure=sendpkt(CLSE,0,p.h.a,NULL,0);
                continue;
            }
            if (p.h.b != local) continue;
            if (p.h.cmd == CLSE) break;
            if (p.h.a != remote) { failure=-1; break; }
            if (p.h.cmd == OKAY) waiting=0;
            else if (p.h.cmd == WRTE) {
                if (put(in[1],p.data,p.h.len)) break;
                failure=sendpkt(OKAY,local,remote,NULL,0);
            } else { failure=-1; break; }
        }
        if (!failure && fds[1].revents) {
            // Avoid exact USB maxpacket multiples without changing payload.
            unsigned char data[4095];
            ssize_t n=read(out[0],data,sizeof(data));
            if (n<=0) break;
            if (n%64==0) extra=data[--n];
            failure=sendpkt(WRTE,local,remote,data,n);
            waiting=1;
        }
    }
    close(in[1]); close(out[0]);
    kill(-child,SIGKILL);
    kill(child,SIGKILL);
    while (waitpid(child,NULL,0)<0 && errno==EINTR) {}
    return failure ? -1 : sendpkt(CLSE,local,remote,NULL,0);
}

int serve_adb(int input, int output, const char *pem)
{
    FILE *f=fopen(pem,"re");
    if (!f) return 1;
    EVP_PKEY *key=PEM_read_PUBKEY(f,NULL,NULL,NULL);
    fclose(f);
    if (!key || EVP_PKEY_base_id(key)!=EVP_PKEY_RSA || EVP_PKEY_bits(key)!=2048) return 2;
    rx=input; tx=output; pos=end=0; version=0;
    signal(SIGPIPE,SIG_IGN);
    unsigned char token[20];
    unsigned int local=0;
    int authenticated=0, challenged=0;
    struct packet p;
    while (!recvpacket(&p)) {
        if (p.h.cmd==CNXN) {
            authenticated=challenged=0;
            stage("cnxn",0);
            if (version<0x01000000 || p.h.b<MAXDATA) return 3;
        } else if (!authenticated) {
            if (!challenged || p.h.cmd!=AUTH || p.h.a!=2) return 4;
            challenged=0;
            if (authorized(key,token,&p)) {
                static const char banner[]="device::ro.product.name=rmx2121;ro.product.model=RMX2121_diag;ro.product.device=rmx2121;features=;";
                authenticated=1;
                stage("authorized",1);
                if (sendpkt(CNXN,0x01000001,MAXDATA,banner,sizeof(banner))) return 5;
                continue;
            }
            stage("denied",0);
            usleep(200000);
        } else {
            if (p.h.cmd==CLSE || p.h.cmd==OKAY) continue;
            if (p.h.cmd!=OPEN || !p.h.a) return 6;
            if (strncmp((char *)p.data,"shell:",6) || !++local) {
                if (sendpkt(CLSE,0,p.h.a,NULL,0)) return 7;
                continue;
            }
            if (shell_stream(local,p.h.a,(char *)p.data+6)) return 8;
            continue;
        }
        if (getrandom(token,sizeof(token),0)!=sizeof(token) ||
            sendpkt(AUTH,1,0,token,sizeof(token))) return 9;
        challenged=1;
    }
    return 10;
}
