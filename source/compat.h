#ifndef PACKAGE_MANAGER_ARM_COMPAT_H
#define PACKAGE_MANAGER_ARM_COMPAT_H
#include <time.h>
#if defined(__arm__) && !defined(__aarch64__)
#include <sys/syscall.h>
#include <unistd.h>
#endif
static inline unsigned long pm_monotonic_tick(void) {
#if defined(__arm__) && !defined(__aarch64__)
    /* The vendor libc predates time64; monotonic uptime uses the kernel ABI. */
    struct {int seconds,nanoseconds;} value;
    if(syscall(SYS_clock_gettime,CLOCK_MONOTONIC,&value))return 0;
    return (unsigned long)value.seconds*8+(unsigned long)value.nanoseconds/125000000;
#else
    struct timespec value;if(clock_gettime(CLOCK_MONOTONIC,&value))return 0;
    return (unsigned long)value.tv_sec*8+(unsigned long)value.tv_nsec/125000000;
#endif
}
/* Include after system headers. The current cross headers use time64 structs;
 * this firmware supplies glibc 2.26. Read the ARM kernel stat64 layout through
 * syscalls rather than passing a modern struct stat to the old libc ABI. */
#if defined(__arm__) && !defined(__aarch64__)
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <stdarg.h>
#include <stddef.h>
#include <errno.h>
struct pm_kernel_stat64 {
    uint64_t dev;unsigned char pad0[4];uint32_t old_ino,mode,nlink,uid,gid;
    uint64_t rdev;unsigned char pad3[4];int64_t size;uint32_t blksize;
    uint64_t blocks;uint32_t atime_sec,atime_ns,mtime_sec,mtime_ns,ctime_sec,ctime_ns;
    uint64_t ino;
};
_Static_assert(sizeof(struct pm_kernel_stat64)==104,"ARM EABI kernel stat64 layout");
static inline void pm_stat_copy(struct stat *s,const struct pm_kernel_stat64 *k) {
    memset(s,0,sizeof *s);s->st_dev=k->dev;s->st_ino=k->ino;s->st_mode=k->mode;s->st_nlink=k->nlink;
    s->st_uid=k->uid;s->st_gid=k->gid;s->st_rdev=k->rdev;s->st_size=k->size;s->st_blksize=k->blksize;s->st_blocks=k->blocks;
    s->st_atim.tv_sec=k->atime_sec;s->st_atim.tv_nsec=k->atime_ns;
    s->st_mtim.tv_sec=k->mtime_sec;s->st_mtim.tv_nsec=k->mtime_ns;
    s->st_ctim.tv_sec=k->ctime_sec;s->st_ctim.tv_nsec=k->ctime_ns;
}
static inline int pm_stat_at(int dir,const char *p,struct stat *s,int flags) {
    struct pm_kernel_stat64 k;int rc=(int)syscall(SYS_fstatat64,dir,p,&k,flags);if(!rc)pm_stat_copy(s,&k);return rc;
}
static inline int pm_stat_fd(int fd,struct stat *s) {
    struct pm_kernel_stat64 k;int rc=(int)syscall(SYS_fstat64,fd,&k);if(!rc)pm_stat_copy(s,&k);return rc;
}
#define stat(p,s) pm_stat_at(AT_FDCWD,(p),(s),0)
#define lstat(p,s) pm_stat_at(AT_FDCWD,(p),(s),AT_SYMLINK_NOFOLLOW)
#define fstat(fd,s) pm_stat_fd((fd),(s))
#define fstatat(d,p,s,f) pm_stat_at((d),(p),(s),(f))
/* The manager queries whole-file locks at offset zero. Use the stable ARM
 * 32-bit flock syscall layout; retained QEMU 3.1 corrupts flock64 replies. */
extern int pm_old_fcntl(int,int,...) __asm__("fcntl");
_Static_assert(sizeof(struct flock)==32 && offsetof(struct flock,l_start)==8 && offsetof(struct flock,l_pid)==24,"ARM kernel flock64 layout");
static inline int pm_compat_fcntl(int fd,int command,...) {
    va_list args;va_start(args,command);int result;
    if(command==F_GETLK64) {
        struct flock *query=va_arg(args,struct flock *);
        struct {int16_t type,whence;int32_t start,length,pid;} old;
        _Static_assert(sizeof old==16,"ARM flock32 layout");
        if(query->l_start>INT32_MAX || query->l_start<INT32_MIN || query->l_len>INT32_MAX || query->l_len<INT32_MIN){errno=EOVERFLOW;result=-1;}
        else {
            old.type=query->l_type;old.whence=query->l_whence;old.start=(int32_t)query->l_start;old.length=(int32_t)query->l_len;old.pid=0;
            result=(int)syscall(SYS_fcntl,fd,5,&old); /* F_GETLK in the old ARM ABI */
            if(!result){query->l_type=old.type;query->l_whence=old.whence;query->l_start=old.start;query->l_len=old.length;query->l_pid=old.pid;}
        }
    }
    else if(command==F_GETFD || command==F_GETFL)result=pm_old_fcntl(fd,command);
    else if(command==F_SETFD || command==F_SETFL)result=pm_old_fcntl(fd,command,va_arg(args,int));
    else {errno=EINVAL;result=-1;}
    va_end(args);return result;
}
#define fcntl pm_compat_fcntl
#endif
#endif
