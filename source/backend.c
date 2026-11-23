#define _DEFAULT_SOURCE
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#include "backend.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include "compat.h"
#include "reboot.h"

#define LIMIT (32u*1024u*1024u)
#define MAX_PACKAGES 100000u
#define PROGRESS_CHUNK 1024u
#define LIVE_LOG_LIMIT (64u*1024u)
#define ARCHIVE_CACHE "/opt/var/cache/package-manager"
#define ARCHIVE_CACHE_LIMIT (64u*1024u*1024u)
#define ARCHIVE_CACHE_FILES 128u
typedef struct { char *s; size_t n, cap; int failed; } Buffer;
typedef struct { PmPackage p; char *status, *architecture, *targets; } Record;
struct PmBackend {
    char *root, *opkg, *message, *log;
    const char *probe_path;
    PmCatalog catalog;
    PmPlan plan;
    uint64_t fingerprint, catalog_fingerprint;
    int error, reboot, fd, progress_fd, stage_fd, stream_output, stream_dry, catalog_valid;
    int percent, completed_steps, total_steps;
    size_t log_base;    /* live output bytes since the transaction started that precede log[0] */
    pid_t worker;
};
static void appendn(Buffer *b,const char *s,size_t n) {
    if(b->failed) return;
    if(n>LIMIT || b->n>LIMIT-n) {b->failed=1;return;}
    if(b->n+n+1>b->cap) {
        size_t cap=(b->n+n+1)*2; char *p=realloc(b->s,cap);
        if(!p) {b->failed=1;return;} b->s=p;b->cap=cap;
    }
    memcpy(b->s+b->n,s,n);b->n+=n;b->s[b->n]=0;
}
static void append(Buffer *b,const char *s) {if(s) appendn(b,s,strlen(s));}
static char *empty(Buffer *b) {if(!b->s) b->s=strdup("");return b->s;}
static void replace(char **p,const char *s) {char *q=strdup(s?s:"");if(q){free(*p);*p=q;}}
/* Optional progress is deliberately lossy. A hidden UI must never delay a
 * package transaction when this nonblocking datagram queue fills. Complete
 * output and the final result still travel through the authoritative snapshot. */
static void progress_send(PmBackend *b,char kind,const char *text,size_t length) {
    int channel=kind=='L'?b->progress_fd:b->stage_fd;
    if(channel<0)return;
    while(length) {
        char packet[PROGRESS_CHUNK+1];size_t n=length>PROGRESS_CHUNK?PROGRESS_CHUNK:length;
        packet[0]=kind;memcpy(packet+1,text,n);
        ssize_t sent=send(channel,packet,n+1,MSG_DONTWAIT|MSG_NOSIGNAL);
        if(sent<0)return;
        text+=n;length-=n;
    }
}
static void stage(PmBackend *b,const char *message) {
    if(b->message&&!strcmp(b->message,message))return;
    replace(&b->message,message);progress_send(b,'S',message,strlen(message));
}
static void completed_step(PmBackend *b) {
    if(b->total_steps<=0||b->completed_steps>=b->total_steps)return;
    b->completed_steps++;b->percent=b->completed_steps*100/b->total_steps;
    char value[4];int n=snprintf(value,sizeof(value),"%d",b->percent);
    if(n>0&&(size_t)n<sizeof(value))progress_send(b,'P',value,(size_t)n);
}
static char *path(const PmBackend *b,const char *p) {
    Buffer s={0};append(&s,b->root);append(&s,p);return empty(&s);
}
static void package_free(PmPackage *p) {
    free(p->name);free(p->version);free(p->installed);free(p->description);
    free(p->repository);free(p->depends);free(p->size);memset(p,0,sizeof(*p));
}
static void catalog_free(PmCatalog *c) {
    for(size_t i=0;i<c->count;i++) package_free(&c->items[i]);
    free(c->items);memset(c,0,sizeof(*c));
}
static PmPackage *lookup(PmCatalog *c,const char *name) {
    if(!name) return NULL;
    for(size_t i=0;i<c->count;i++) if(!strcmp(c->items[i].name,name)) return &c->items[i];
    return NULL;
}
static PmPackage *insert(PmCatalog *c,const char *name) {
    PmPackage *p=lookup(c,name);if(p) return p;
    if(c->count>=MAX_PACKAGES) return NULL;
    PmPackage *v=realloc(c->items,(c->count+1)*sizeof(*v));if(!v) return NULL;
    c->items=v;p=&v[c->count++];memset(p,0,sizeof(*p));p->name=strdup(name);return p;
}
static void metadata(PmPackage *p,const PmPackage *r) {
    replace(&p->version,r->version);replace(&p->description,r->description);
    replace(&p->depends,r->depends);replace(&p->size,r->size);
}
static int valid_name(const char *p) {
    if(!p || !isalnum((unsigned char)*p) || strlen(p)>=128) return 0;
    for(;*p;p++) if(!isalnum((unsigned char)*p)&&!strchr("+._-",*p)) return 0;
    return 1;
}
/* The optional root confines package scripts, absolute feeds and locking to a
 * disposable test root. No command string is evaluated by a shell. */
static void output_stage(PmBackend *b,const char *line) {
    if(!strncmp(line,"Downloading ",12))stage(b,"downloading packages");
    else if(!strncmp(line,"Copying " ARCHIVE_CACHE "/",sizeof("Copying " ARCHIVE_CACHE "/")-1))stage(b,"using cached packages");
    else if(!b->stream_dry) {
        if(!strncmp(line,"Configuring ",12))stage(b,"configuring");
        else if(!strncmp(line,"Installing ",11))stage(b,"installing");
        else if(!strncmp(line,"Upgrading ",10))stage(b,"updating");
        else if(!strncmp(line,"Removing package ",17))stage(b,"removing");
    }
}
static int output_terminal(int fds[2]) {
    int master=posix_openpt(O_RDWR|O_NOCTTY|O_CLOEXEC);if(master<0)return -1;
    if(grantpt(master)<0||unlockpt(master)<0){close(master);return -1;}
    char *name=ptsname(master);int slave=name?open(name,O_RDWR|O_NOCTTY|O_CLOEXEC):-1;
    if(slave<0){close(master);return -1;}
    struct termios term;
    if(tcgetattr(slave,&term)<0){close(slave);close(master);return -1;}
    term.c_oflag&=~OPOST;
    if(tcsetattr(slave,TCSANOW,&term)<0){close(slave);close(master);return -1;}
    fds[0]=master;fds[1]=slave;return 0;
}
static int command(PmBackend *b,const char *exe,char *const argv[],char **output) {
    int fds[2],terminal=b->stream_output&&output_terminal(fds)==0;
    if(!terminal&&pipe(fds)<0)return -1;
    pid_t pid=fork();if(pid<0){close(fds[0]);close(fds[1]);return -1;}
    if(!pid) {
        close(fds[0]);dup2(fds[1],1);dup2(fds[1],2);close(fds[1]);
        /* Native speech/audio adapters belong to the parent runtime. Entware
         * helpers use a separate loader/ABI; preserve configuration and proxies. */
        const char *loader[]={"LD_PRELOAD","LD_LIBRARY_PATH","LD_AUDIT","LD_DEBUG",
                              "LD_DEBUG_OUTPUT","GLIBC_TUNABLES","LD_BIND_NOW"};
        for(size_t i=0;i<sizeof(loader)/sizeof(loader[0]);i++)unsetenv(loader[i]);
        if(*b->root && (chroot(b->root)<0 || chdir("/")<0)) _exit(126);
        int in=open("/dev/null",O_RDONLY);if(in<0)_exit(126);dup2(in,0);if(in)close(in);
        setenv("PATH",b->probe_path?b->probe_path:"/opt/bin:/opt/sbin:/usr/sbin:/usr/bin:/sbin:/bin",1);
        execv(exe,argv);_exit(127);
    }
    close(fds[1]);Buffer out={0};char buf[8192],line[128];size_t used=0;ssize_t n;
    while((n=read(fds[0],buf,sizeof(buf)))!=0) {
        if(n<0){if(errno==EINTR)continue;if(terminal&&errno==EIO)break;out.failed=1;break;}
        appendn(&out,buf,(size_t)n); /* drain even after a size error */
        if(b->stream_output) {
            progress_send(b,'L',buf,(size_t)n);
            for(ssize_t i=0;i<n;i++) {
                if(buf[i]=='\n'){line[used]=0;output_stage(b,line);used=0;}
                else if(used<sizeof(line)-1)line[used++]=buf[i];
            }
        }
    }
    close(fds[0]);int status=0;while(waitpid(pid,&status,0)<0) if(errno!=EINTR){out.failed=1;break;}
    *output=empty(&out);
    if(out.failed) return -1;
    return WIFEXITED(status)?WEXITSTATUS(status):128;
}
static int installer_available(PmBackend *b,char **output) {
    char *lockpath=path(b,"/opt/tmp/opkg.lock");int lock=open(lockpath,O_RDWR);free(lockpath);
    if(lock>=0) {
        struct flock held={0};held.l_type=F_WRLCK;held.l_whence=SEEK_SET;
        int rc=fcntl(lock,F_GETLK,&held);close(lock);
        if(rc<0||held.l_type!=F_UNLCK){*output=strdup("opkg is locked by another package operation.\n");return -1;}
    } else if(errno!=ENOENT){*output=strdup("Unable to inspect opkg lock.\n");return -1;}
    return 0;
}
static int archive_cache(PmBackend *b) {
    const char *names[]={"/opt/var","/opt/var/cache",ARCHIVE_CACHE};
    for(size_t i=0;i<sizeof(names)/sizeof(names[0]);i++) {
        char *name=path(b,names[i]);struct stat st={0};
        int rc=mkdir(name,0700);if(rc<0&&errno!=EEXIST){free(name);return -1;}
        rc=lstat(name,&st);free(name);
        if(rc<0||!S_ISDIR(st.st_mode))return -1;
    }
    return 0;
}
/* Retain up to 64 MiB / 128 archives between reviewed transactions. A cold
 * review may temporarily exceed this budget; never truncate an archive or
 * evict it between that review and apply. Only this private cache is pruned. */
static int trim_archive_cache(PmBackend *b) {
    const char *parents[]={"/opt/var","/opt/var/cache"};
    for(size_t i=0;i<sizeof(parents)/sizeof(parents[0]);i++) {
        char *name=path(b,parents[i]);struct stat parent={0};
        int rc=lstat(name,&parent);free(name);
        if(rc<0)return errno==ENOENT?0:-1;
        if(!S_ISDIR(parent.st_mode))return -1;
    }
    char *directory=path(b,ARCHIVE_CACHE);struct stat st={0};
    if(lstat(directory,&st)<0){int rc=errno==ENOENT?0:-1;free(directory);return rc;}
    if(!S_ISDIR(st.st_mode)){free(directory);return -1;}
    for(;;) {
        DIR *dir=opendir(directory);if(!dir){free(directory);return -1;}
        uint64_t total=0;size_t count=0;char *oldest=NULL;time_t oldest_time=0;int bad=0;
        struct dirent *entry;
        while((entry=readdir(dir))) {
            if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,".."))continue;
            Buffer name={0};append(&name,directory);append(&name,"/");append(&name,entry->d_name);
            int rc=lstat(empty(&name),&st);
            if(rc<0||!S_ISREG(st.st_mode)||st.st_size<0){free(name.s);bad=1;break;}
            uint64_t size=(uint64_t)st.st_size;total=size>UINT64_MAX-total?UINT64_MAX:total+size;count++;
            if(!oldest||st.st_mtime<oldest_time){free(oldest);oldest=name.s;oldest_time=st.st_mtime;}
            else free(name.s);
        }
        closedir(dir);
        if(bad){free(oldest);free(directory);return -1;}
        if(total<=ARCHIVE_CACHE_LIMIT&&count<=ARCHIVE_CACHE_FILES){free(oldest);free(directory);return 0;}
        int rc=oldest?unlink(oldest):-1;free(oldest);
        if(rc<0){free(directory);return -1;}
    }
}
static int opkg(PmBackend *b,const char *arg,const char *pkg,int dry,char **output) {
    if(installer_available(b,output)<0)return -1;
    int cache=!b->probe_path&&(!strcmp(arg,"install")||!strcmp(arg,"upgrade"));
    if(cache&&archive_cache(b)<0){*output=strdup("Package archive cache is unavailable.\n");return -1;}
    char *argv[8];int n=0;argv[n++]=b->opkg;
    if(dry)argv[n++]="--noaction";
    argv[n++]=(char *)arg;if(pkg&&*pkg)argv[n++]=(char *)pkg;
    if(cache){argv[n++]="--cache";argv[n++]=ARCHIVE_CACHE;}
    argv[n]=NULL;
    int previous=b->stream_dry;b->stream_dry=dry;
    int rc=command(b,b->opkg,argv,output);b->stream_dry=previous;return rc;
}
static void addlog(PmBackend *b,const char *s) {
    Buffer log={0};append(&log,b->log);append(&log,s);
    if(log.failed){free(log.s);replace(&b->log,"Operation output exceeds 32 MiB; inspect opkg state.");}
    else {free(b->log);b->log=empty(&log);}
}
static void fail(PmBackend *b,const char *message) {b->error=1;b->catalog_valid=0;replace(&b->message,message);addlog(b,message);addlog(b,"\n");}
static void fail_detail(PmBackend *b,const char *message,const char *detail) {
    addlog(b,detail);addlog(b,"\n");fail(b,message);
}
/* Classify only failed command output. A script failure takes precedence over
 * download-looking text printed by that script; the complete output stays in log. */
static const char *failure_message(const char *out,const char *fallback) {
    if(!out)return fallback;
    if(strstr(out,"pkg_run_script:")&&strstr(out," script returned status "))return "script failed";
    if(strstr(out,"opkg is locked by another package operation.")||
       (strstr(out,"Could not lock ")&&strstr(out,"opkg.lock")))return "installer busy";
    if(strstr(out,"Failed to download "))return "download failed";
    return fallback;
}
static char *readfile(const char *p,size_t *length) {
    FILE *f=fopen(p,"rb");if(!f) return NULL;Buffer out={0};char buf[8192];size_t n;
    while((n=fread(buf,1,sizeof(buf),f)))appendn(&out,buf,n);
    if(ferror(f))out.failed=1;
    fclose(f);if(out.failed){free(out.s);errno=EFBIG;return NULL;}
    if(length)*length=out.n;
    return empty(&out);
}
typedef int (*RecordFn)(void *,Record *);
/* Complete control records retain all continuation lines and paragraph breaks. */
static int parse(const char *text,RecordFn fn,void *ctx) {
    char *copy=strdup(text?text:"");if(!copy)return -1;
    Record r={0};char **last=NULL;int rc=0;char *line=copy;
    for(;;) {
        char *next=strchr(line,'\n');if(next)*next++=0;
        size_t len=strlen(line);if(len&&line[len-1]=='\r')line[--len]=0;
        if(!len) {
            if(r.p.name && fn(ctx,&r)<0){rc=-1;break;}
            package_free(&r.p);free(r.status);free(r.architecture);free(r.targets);r.status=NULL;r.architecture=NULL;r.targets=NULL;last=NULL;
        } else if((*line==' '||*line=='\t')&&last) {
            Buffer value={0};append(&value,*last);append(&value,"\n");append(&value,!strcmp(line+1,".")?"":line+1);
            if(value.failed){free(value.s);rc=-1;break;}
            free(*last);*last=empty(&value);
        } else {
            char *colon=strchr(line,':');last=NULL;
            if(colon) {
                *colon++=0;while(*colon==' '||*colon=='\t')colon++;
                if(!strcmp(line,"Package"))last=&r.p.name;
                else if(!strcmp(line,"Version"))last=&r.p.version;
                else if(!strcmp(line,"Description"))last=&r.p.description;
                else if(!strcmp(line,"Depends"))last=&r.p.depends;
                else if(!strcmp(line,"Size"))last=&r.p.size;
                else if(!strcmp(line,"Status"))last=&r.status;
                else if(!strcmp(line,"Architecture"))last=&r.architecture;
                else if(!strcmp(line,"Bread-Targets"))last=&r.targets;
                else if(!strcmp(line,"Reboot-Required"))r.p.reboot=!strcmp(colon,"yes");
                if(last)replace(last,colon);
            }
        }
        if(!next) {if(r.p.name&&fn(ctx,&r)<0)rc=-1;break;}
        line=next;
    }
    package_free(&r.p);free(r.status);free(r.architecture);free(r.targets);free(copy);return rc;
}
static int installed_record(void *ctx,Record *r) {
    PmCatalog *c=ctx;
    if(!r->status || !strstr(r->status," installed"))return 0;
    if(!valid_name(r->p.name))return -1;
    PmPackage *p=insert(c,r->p.name);if(!p)return -1;
    replace(&p->installed,r->p.version);p->reboot|=r->p.reboot;
    if(!p->version)metadata(p,&r->p);
    return 0;
}
/* Unit targets come from a bread.conf that bread-target wrote, as
 * " target target ". NULL when no selector has managed the file. */
static int targets_match(const char *unit,const char *targets) {
    char *copy=strdup(targets),*save=NULL;int found=0;if(!copy)return 1;
    for(char *t=strtok_r(copy," \t\n",&save);t&&!found;t=strtok_r(NULL," \t\n",&save)) {
        size_t n=strlen(t);
        for(const char *p=strstr(unit,t);p;p=strstr(p+1,t))if(p[-1]==' '&&p[n]==' '){found=1;break;}
    }
    free(copy);return found;
}
typedef struct {PmCatalog *c;const char *unit;} Installed;
static int installed_control(void *ctx,Record *r) {
    Installed *in=ctx;PmPackage *p=lookup(in->c,r->p.name);
    if(!p||!p->installed||!r->p.version||strcmp(p->installed,r->p.version))return 0;
    if(!p->available)metadata(p,&r->p);
    if(r->targets){p->bread=1;p->mismatch=in->unit&&!targets_match(in->unit,r->targets);}
    p->reboot|=r->p.reboot;return 0;
}
typedef struct {const char *name;char *version;} Candidate;
typedef struct {PmBackend *b;PmCatalog *c;Candidate *candidates;size_t count;char *probe,*probe_path;} Load;
static char *selected_version(const char *out,const char *name) {
    Buffer prefix={0};append(&prefix,"Installing ");append(&prefix,name);append(&prefix," (");
    const char *p=strstr(out,empty(&prefix));free(prefix.s);
    if(p){p=strchr(p,'(')+1;const char *e=strchr(p,')');if(e)return strndup(p,(size_t)(e-p));}
    prefix=(Buffer){0};append(&prefix,"Upgrading ");append(&prefix,name);append(&prefix," on ");
    p=strstr(out,empty(&prefix));free(prefix.s);
    if(p&&(p=strstr(p," to "))) {p+=4;const char *e=strstr(p,"...");if(e)return strndup(p,(size_t)(e-p));}
    prefix=(Buffer){0};append(&prefix,"Package ");append(&prefix,name);append(&prefix," (");
    p=strstr(out,empty(&prefix));free(prefix.s);
    if(p){p=strchr(p,'(')+1;const char *e=strchr(p,')');if(e)return strndup(p,(size_t)(e-p));}
    return NULL;
}
/* This opkg version downloads archives even for --noaction. Catalog opening
 * must remain offline: let the actual solver choose a version, then deny any
 * transfer before it can contact a server. User reviews/applies use normal wget. */
static int candidate_probe(Load *load,const char *name,char **out) {
    if(!load->probe) {
        char *temporary=path(load->b,"/opt/tmp");struct stat st={0};
        int rc=lstat(temporary,&st);free(temporary);if(rc<0||!S_ISDIR(st.st_mode))return -1;
        load->probe=path(load->b,"/opt/tmp/package-manager-probe-XXXXXX");
        if(!mkdtemp(load->probe)){free(load->probe);load->probe=NULL;return -1;}
        Buffer file={0};append(&file,load->probe);append(&file,"/wget");
        int fd=open(empty(&file),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0700);free(file.s);
        if(fd<0)return -1;
        FILE *stream=fdopen(fd,"w");if(!stream){close(fd);return -1;}
        rc=fputs("#!/bin/sh\nexit 4\n",stream);if(fclose(stream)||rc<0)return -1;
        Buffer search={0};append(&search,load->probe+strlen(load->b->root));
        append(&search,":/opt/bin:/opt/sbin:/usr/sbin:/usr/bin:/sbin:/bin");
        if(search.failed){free(search.s);return -1;}load->probe_path=empty(&search);
    }
    const char *previous=load->b->probe_path;load->b->probe_path=load->probe_path;
    int rc=opkg(load->b,"install",name,1,out);load->b->probe_path=previous;return rc;
}
/* Ordinary one-version records come from opkg info; ambiguous versions use the
 * actual solver instead of a local version comparator or feed order. */
static int available_record(void *ctx,Record *r) {
    Load *l=ctx;if(!valid_name(r->p.name)||!r->p.version)return -1;
    PmPackage *p=insert(l->c,r->p.name);if(!p)return -1;
    if(!p->version)metadata(p,&r->p);
    else if(strcmp(p->version,r->p.version)) {
        Candidate *candidate=NULL;
        for(size_t i=0;i<l->count;i++)if(!strcmp(l->candidates[i].name,p->name)){candidate=&l->candidates[i];break;}
        if(!candidate) {
            Candidate *items=realloc(l->candidates,(l->count+1)*sizeof(*items));if(!items)return -1;
            l->candidates=items;candidate=&items[l->count++];
            candidate->name=p->name;candidate->version=NULL;
            char *out=NULL;candidate_probe(l,p->name,&out);
            if(out)candidate->version=selected_version(out,p->name);
            if(!candidate->version){addlog(l->b,out);free(out);return -1;}
            free(out);
        }
        if(candidate->version&&!strcmp(candidate->version,r->p.version))metadata(p,&r->p);
    }
    return installed_record(l->c,r);
}
typedef struct {PmCatalog *c;const char *origin,*architectures;int *priorities,bread;} Feed;
static int arch_priority(const char *text,const char *arch) {
    if(!arch)return 0;
    char *copy=strdup(text),*save=NULL,*line=strtok_r(copy,"\n",&save);int result=0;
    while(line){char name[256];int priority;if(sscanf(line,"arch %255s %d",name,&priority)==2&&!strcmp(name,arch))result=priority;line=strtok_r(NULL,"\n",&save);}
    free(copy);return result;
}
static int has_origin(const char *origins,const char *name) {
    size_t len=strlen(name);
    for(const char *p=origins;p&&*p;) {
        const char *end=strstr(p,", ");size_t n=end?(size_t)(end-p):strlen(p);
        if(n==len&&!memcmp(p,name,len))return 1;
        p=end?end+2:NULL;
    }
    return 0;
}
static int feed_record(void *ctx,Record *r) {
    Feed *f=ctx;PmPackage *p=lookup(f->c,r->p.name);
    if(!p||!p->version||!r->p.version||strcmp(p->version,r->p.version))return 0;
    int rank=arch_priority(f->architectures,r->architecture);if(rank<=0)return 0;
    size_t index=(size_t)(p-f->c->items);
    if(rank>=f->priorities[index]) {
        metadata(p,&r->p);p->reboot=r->p.reboot;f->priorities[index]=rank;
    }
    p->available=1;p->bread|=r->targets!=NULL;p->bread_feed|=f->bread;
    if(!p->repository)replace(&p->repository,f->origin);
    else if(!has_origin(p->repository,f->origin)) {
        Buffer origins={0};append(&origins,p->repository);append(&origins,", ");append(&origins,f->origin);
        free(p->repository);p->repository=empty(&origins);
    }
    return 0;
}
static int catalog_bounded(const PmCatalog *c) {
    size_t total=0;
    for(size_t i=0;i<c->count;i++) {
        const PmPackage *p=&c->items[i];const char *s[]={p->name,p->version,p->installed,p->description,p->repository,p->depends,p->size};
        for(size_t k=0;k<7;k++)if(s[k]){size_t n=strlen(s[k])+1;if(n>LIMIT-total)return 0;total+=n;}
    }
    return 1;
}
static int feeds_in_config(PmBackend *b,PmCatalog *c,const char *filename,const char *architectures,int *priorities,int bread) {
    char *text=readfile(filename,NULL);if(!text)return errno==ENOENT?0:-1;
    char *save=NULL,*line=strtok_r(text,"\n",&save);int rc=0;
    while(line) {
        char kind[16],name[256],url[2048];
        if(sscanf(line," %15s %255s %2047s",kind,name,url)==3 &&
           (!strcmp(kind,"src/gz")||!strcmp(kind,"src"))) {
            int safe=1;for(char *p=name;*p;p++)if(!isalnum((unsigned char)*p)&&!strchr("._-",*p))safe=0;
            if(!safe){rc=-1;break;}
            Buffer rel={0};append(&rel,"/opt/var/opkg-lists/");append(&rel,name);
            char *full=path(b,empty(&rel));size_t len=0;char *raw=readfile(full,&len);
            if(raw) {
                if(len>=2&&(unsigned char)raw[0]==0x1f&&(unsigned char)raw[1]==0x8b) {
                    free(raw);raw=NULL;
                    char *g=path(b,"/opt/bin/gzip");const char *exe=access(g,X_OK)==0?"/opt/bin/gzip":"/bin/gzip";free(g);
                    char *argv[]={(char *)exe,"-dc",rel.s,NULL};
                    if(command(b,exe,argv,&raw)!=0){free(raw);raw=NULL;rc=-1;}
                }
                if(raw){Feed f={c,name,architectures,priorities,bread};if(parse(raw,feed_record,&f)<0||!catalog_bounded(c))rc=-1;free(raw);}
            } else if(errno!=ENOENT)rc=-1;
            free(full);free(rel.s);
        }
        line=strtok_r(NULL,"\n",&save);
    }
    free(text);return rc;
}
static int name_compare(const void *a,const void *b) {return strcmp(((const PmPackage *)a)->name,((const PmPackage *)b)->name);}
static int same_catalog(const PmCatalog *a,const PmCatalog *b) {
    if(a->count!=b->count)return 0;
    for(size_t i=0;i<a->count;i++) {
        const PmPackage *p=&a->items[i],*q=&b->items[i];
        const char *left[]={p->name,p->version,p->installed,p->description,p->repository,p->depends,p->size};
        const char *right[]={q->name,q->version,q->installed,q->description,q->repository,q->depends,q->size};
        for(size_t k=0;k<7;k++)if(strcmp(left[k]?left[k]:"",right[k]?right[k]:""))return 0;
        if(p->available!=q->available||p->upgradable!=q->upgradable||p->reboot!=q->reboot||
           p->bread!=q->bread||p->bread_feed!=q->bread_feed||p->mismatch!=q->mismatch)return 0;
    }
    return 1;
}
static char *unit_targets(PmBackend *b) {
    char *file=path(b,"/opt/etc/opkg/bread.conf"),*text=readfile(file,NULL);free(file);
    if(!text||strncmp(text,"# Managed by bread-target for ",30)){free(text);return NULL;}
    Buffer unit={0};append(&unit," ");
    char *save=NULL;
    for(char *line=strtok_r(text,"\n",&save);line;line=strtok_r(NULL,"\n",&save)) {
        char name[256];
        if(sscanf(line,"src/gz bread-%255s",name)==1){append(&unit,name);append(&unit," ");}
    }
    free(text);if(unit.failed){free(unit.s);return NULL;}
    return empty(&unit);
}
static int fingerprint(PmBackend *b,uint64_t *value);
static int load_catalog(PmBackend *b) {
    stage(b,"reading packages");
    uint64_t before=0,after=0;b->catalog_valid=0;
    if(fingerprint(b,&before)<0)return -1;
    PmCatalog c={0};char *out=NULL;c.stale=b->catalog.stale;
    if(opkg(b,"info",NULL,0,&out)!=0){addlog(b,out);free(out);return -1;}
    /* The actual solver's answer is stable while parsing this one info result;
     * reuse it for further versions of the same package, never across loads. */
    Load load={.b=b,.c=&c};int rc=parse(out,available_record,&load);free(out);out=NULL;
    for(size_t i=0;i<load.count;i++)free(load.candidates[i].version);
    free(load.candidates);
    if(load.probe){
        Buffer file={0};append(&file,load.probe);append(&file,"/wget");unlink(empty(&file));free(file.s);
        rmdir(load.probe);free(load.probe);
    }
    free(load.probe_path);
    char *architectures=NULL;int *priorities=calloc(c.count?c.count:1,sizeof(int));
    if(!priorities||opkg(b,"print-architecture",NULL,0,&architectures)!=0)rc=-1;
    if(!rc) {
        char *file=path(b,"/opt/etc/opkg.conf");rc=feeds_in_config(b,&c,file,architectures,priorities,0);free(file);
        char *dir=path(b,"/opt/etc/opkg");struct dirent **entries=NULL;int n=scandir(dir,&entries,NULL,alphasort);
        for(int i=0;i<n;i++) {
            size_t len=strlen(entries[i]->d_name);
            if(len>5&&!strcmp(entries[i]->d_name+len-5,".conf")) {
                Buffer f={0};append(&f,dir);append(&f,"/");append(&f,entries[i]->d_name);
                if(feeds_in_config(b,&c,empty(&f),architectures,priorities,!strcmp(entries[i]->d_name,"bread.conf"))<0)rc=-1;
                free(f.s);
            }
            free(entries[i]);
        }
        free(entries);free(dir);
    }
    free(architectures);free(priorities);
    if(!rc) {
        if(opkg(b,"status",NULL,0,&out)!=0)rc=-1;else rc=parse(out,installed_record,&c);
        free(out);out=NULL;
    }
    if(!rc) {
        char *unit=unit_targets(b);Installed in={&c,unit};
        for(size_t i=0;i<c.count;i++) {
            PmPackage *p=&c.items[i];if(!p->installed||!*p->installed)continue;
            Buffer rel={0};append(&rel,"/opt/lib/opkg/info/");append(&rel,p->name);append(&rel,".control");
            char *file=path(b,empty(&rel)),*raw=readfile(file,NULL);free(file);free(rel.s);
            if(raw){if(parse(raw,installed_control,&in)<0||!catalog_bounded(&c))rc=-1;free(raw);}
            else if(errno!=ENOENT)rc=-1;
            if(rc)break;
        }
        free(unit);
    }
    if(!rc) {
        if(opkg(b,"list-upgradable",NULL,0,&out)!=0)rc=-1;
        else {
            char *save=NULL,*line=strtok_r(out,"\n",&save);
            while(line){char *sep=strstr(line," - ");if(sep){*sep=0;PmPackage *p=lookup(&c,line);if(p&&p->available)p->upgradable=1;}line=strtok_r(NULL,"\n",&save);}
        }
        free(out);
    }
    if(rc||!catalog_bounded(&c)){catalog_free(&c);return -1;}
    size_t kept=0;
    for(size_t i=0;i<c.count;i++) {
        PmPackage *p=&c.items[i];
        if(p->available||(p->installed&&*p->installed)) {
            if(kept!=i){c.items[kept]=*p;memset(p,0,sizeof(*p));}kept++;
        } else package_free(p);
    }
    c.count=kept;
    if(c.count)qsort(c.items,c.count,sizeof(*c.items),name_compare);
    if(fingerprint(b,&after)<0||before!=after) {
        addlog(b,"Package metadata changed while reading. Reload before preparing a plan.\n");
        catalog_free(&c);return -1;
    }
    c.revision=b->catalog.revision+!same_catalog(&c,&b->catalog);
    catalog_free(&b->catalog);b->catalog=c;b->catalog_fingerprint=after;b->catalog_valid=1;return 0;
}
static void hashbytes(uint64_t *h,const void *v,size_t n) {
    const unsigned char *p=v;while(n--){*h^=*p++;*h*=UINT64_C(1099511628211);}
}
static int hashpath(const char *p,uint64_t *h) {
    struct stat st={0};if(lstat(p,&st)<0){if(errno==ENOENT){hashbytes(h,"M",1);return 0;}return -1;}
    if(S_ISDIR(st.st_mode)) {
        hashbytes(h,"D",1);
        struct dirent **list=NULL;int n=scandir(p,&list,NULL,alphasort);if(n<0)return -1;
        int rc=0;for(int i=0;i<n;i++) {
            if(strcmp(list[i]->d_name,".")&&strcmp(list[i]->d_name,"..")) {
                Buffer child={0};append(&child,p);append(&child,"/");append(&child,list[i]->d_name);
                hashbytes(h,"N",1);hashbytes(h,list[i]->d_name,strlen(list[i]->d_name)+1);if(hashpath(empty(&child),h)<0)rc=-1;free(child.s);
            }
            free(list[i]);
        }
        free(list);hashbytes(h,"E",1);return rc;
    }
    if(!S_ISREG(st.st_mode))return -1;
    size_t len=0;char *data=readfile(p,&len);if(!data)return -1;
    uint64_t length=len;hashbytes(h,"F",1);hashbytes(h,&length,sizeof(length));hashbytes(h,data,len);free(data);return 0;
}
static int fingerprint(PmBackend *b,uint64_t *value) {
    const char *names[]={"/opt/etc/opkg.conf","/opt/etc/opkg","/opt/lib/opkg/status","/opt/lib/opkg/info","/opt/var/opkg-lists"};
    *value=UINT64_C(1469598103934665603);
    for(size_t i=0;i<sizeof(names)/sizeof(names[0]);i++){
        hashbytes(value,"R",1);hashbytes(value,names[i],strlen(names[i])+1);
        char *p=path(b,names[i]);int rc=hashpath(p,value);free(p);if(rc)return -1;
    }
    return 0;
}
static int select_target(PmBackend *b) {
    char *selector=path(b,"/opt/bin/bread-target");
    if(access(selector,X_OK)==0) {
        char *out=NULL;char *argv[]={"/opt/bin/bread-target","update",NULL};
        if(command(b,argv[0],argv,&out)!=0){addlog(b,out);free(out);free(selector);return -1;}
        addlog(b,out);free(out);
    }
    free(selector);
    return 0;
}
static int remove_directory(const char *dir) {
    struct dirent **entries=NULL;int n=scandir(dir,&entries,NULL,alphasort),rc=0;
    if(n<0)return errno==ENOENT?0:-1;
    for(int i=0;i<n;i++) {
        if(strcmp(entries[i]->d_name,".")&&strcmp(entries[i]->d_name,"..")) {
            Buffer p={0};append(&p,dir);append(&p,"/");append(&p,entries[i]->d_name);
            struct stat st;
            if(lstat(empty(&p),&st)<0)rc=-1;
            else if(S_ISDIR(st.st_mode)){if(remove_directory(p.s)<0)rc=-1;}
            else if(unlink(p.s)<0)rc=-1;
            free(p.s);
        }
        free(entries[i]);
    }
    free(entries);
    if(rmdir(dir)<0)rc=-1;
    return rc;
}
static int refresh(PmBackend *b,const char **failure) {
    stage(b,"refreshing feeds");
    *failure="refresh failed";
    /* Respect an already-held installer lock before touching its live cache.
     * opkg checks again before execution; this preflight is not an atomic lock. */
    char *preflight=NULL;
    if(installer_available(b,&preflight)<0) {
        *failure=failure_message(preflight,*failure);addlog(b,preflight);free(preflight);return -1;
    }
    /* Rename the old cache aside first: retained opkg's config lists_dir wins
     * over --lists-dir. Failed downloads never overwrite old cache bytes, and
     * restoring the directory by rename works even with a full filesystem. */
    char *old=path(b,"/opt/var/opkg-lists");
    if(mkdir(old,0755)<0&&errno!=EEXIST){free(old);return -1;}
    char *stage=path(b,"/opt/var/opkg-lists.refresh-XXXXXX");
    if(!mkdtemp(stage)){free(stage);free(old);return -1;}
    char *backup=path(b,"/opt/var/opkg-lists.previous-XXXXXX");
    int rc=-1;
    if(mkdtemp(backup)&&rmdir(backup)==0&&rename(old,backup)==0) {
        if(rename(stage,old)<0)rename(backup,old);
        else {
            char *out=NULL;b->stream_output=1;rc=opkg(b,"update",NULL,0,&out);b->stream_output=0;
            if(rc)*failure=failure_message(out,*failure);
            addlog(b,out);free(out);
            if(rc) {
                if(remove_directory(old)<0||rename(backup,old)<0)addlog(b,"Unable to restore cache directory; retained backup is available.\n");
            } else if(remove_directory(backup)<0)addlog(b,"Previous cache cleanup failed; package lists refreshed.\n");
        }
    }
    remove_directory(stage);free(stage);free(old);free(backup);return rc? -1:0;
}
static const char *verb(PmAction a) {return a==PM_PLAN_REMOVE?"remove":a==PM_PLAN_UPDATE||a==PM_PLAN_ALL?"upgrade":"install";}
static int subject(const char *text,const char *name) {
    const char *words[]={"Installing ","Upgrading ","Removing package "};
    for(size_t k=0;k<3;k++) {
        Buffer needle={0};append(&needle,words[k]);append(&needle,name);append(&needle," ");
        int found=strstr(text,empty(&needle))!=NULL;free(needle.s);if(found)return 1;
    }
    return 0;
}
static char *review(PmBackend *b,const char *text,PmAction action) {
    Buffer result={0};
    /* Cold and warm solver runs differ only in archive transport notices.
     * Keep those notices in the raw log, not in the reviewed dependency plan. */
    for(const char *line=text;line&&*line;) {
        const char *end=strchr(line,'\n');size_t length=end?(size_t)(end-line)+1:strlen(line);
        if(strncmp(line,"Downloading ",12)&&strncmp(line,"Copying " ARCHIVE_CACHE "/",sizeof("Copying " ARCHIVE_CACHE "/")-1))appendn(&result,line,length);
        line=end?end+1:NULL;
    }
    for(size_t i=0;i<b->catalog.count;i++) {
        PmPackage *p=&b->catalog.items[i];if(!subject(text,p->name))continue;
        append(&result,"\n");append(&result,p->name);append(&result," ");
        append(&result,action==PM_PLAN_REMOVE?p->installed:p->version);
        if(p->size&&*p->size){append(&result,"; download ");append(&result,p->size);append(&result," bytes");}
        append(&result,p->reboot?"; Reboot required: yes":"; Reboot requirement: unspecified");
    }
    append(&result,"\n");
    if(result.failed){free(result.s);return NULL;}
    return empty(&result);
}
static int plan_reboot(PmBackend *b,const char *text) {
    for(size_t i=0;i<b->catalog.count;i++) {
        PmPackage *p=&b->catalog.items[i];if(p->reboot&&subject(text,p->name))return 1;
    }
    return 0;
}
static int runtime_reboot(PmBackend *b) {return pm_reboot_pending(b->root);}
static void work(PmBackend *b,PmAction action,const char *package) {
    b->percent=0;b->completed_steps=0;b->total_steps=action==PM_LOAD?2:action==PM_REFRESH?3:6;
    b->error=0;replace(&b->log,"");replace(&b->message,"working");
    stage(b,"checking feeds");
    if(select_target(b)<0){
        b->plan.ready=0;int changed=0;
        for(size_t i=0;i<b->catalog.count;i++) {
            PmPackage *p=&b->catalog.items[i];changed|=p->available||p->upgradable;p->available=0;p->upgradable=0;
        }
        b->catalog.revision+=changed!=0;fail_detail(b,"feeds unavailable","Unable to select compatible Bread feeds.");return;
    }
    completed_step(b);
    if(action==PM_APPLY) {
        uint64_t current=0;char *out=NULL;PmAction planned=b->plan.action;int reboot=b->plan.reboot;b->plan.ready=0;
        stage(b,"checking package state");
        if(fingerprint(b,&current)<0||current!=b->fingerprint) {
            load_catalog(b);fail_detail(b,"state changed","Package lists or installed state changed. Review a new plan.");return;
        }
        completed_step(b);
        stage(b,"checking dependencies");
        b->stream_output=1;int rc=opkg(b,verb(planned),b->plan.package,1,&out);b->stream_output=0;
        char *reviewed=out?review(b,out,planned):NULL;
        int changed=!reviewed||strcmp(reviewed,b->plan.text?b->plan.text:"");free(reviewed);
        if(rc||changed) {
            const char *failure=rc?failure_message(out,"plan failed"):"plan changed";
            addlog(b,out);free(out);load_catalog(b);fail_detail(b,failure,"Package plan changed. Review a new plan.");return;
        }
        completed_step(b);
        free(out);out=NULL;
        stage(b,"checking package state");
        if(fingerprint(b,&current)<0||current!=b->fingerprint){load_catalog(b);fail_detail(b,"state changed","Package state changed during review.");return;}
        completed_step(b);
        stage(b,planned==PM_PLAN_REMOVE?"removing":planned==PM_PLAN_INSTALL?"installing":"updating");
        b->stream_output=1;rc=opkg(b,verb(planned),b->plan.package,0,&out);b->stream_output=0;
        const char *failure=failure_message(out,planned==PM_PLAN_REMOVE?"remove failed":planned==PM_PLAN_INSTALL?"install failed":"update failed");
        addlog(b,out);free(out);
        if(!rc)completed_step(b);
        if(reboot||runtime_reboot(b)) {
            b->reboot=1;
            if(pm_reboot_mark(b->root)<0)addlog(b,"Unable to persist reboot notice; reboot is still needed.\n");
        }
        int reload=load_catalog(b);
        if(reload<0)addlog(b,"Unable to reload installed state. See details.\n");
        else completed_step(b);
        if(rc)fail_detail(b,failure,"Package operation failed. See details.");
        else if(reload<0)fail(b,"reload failed");
        else {
            replace(&b->message,planned==PM_PLAN_REMOVE?"removed":planned==PM_PLAN_INSTALL?"installed":"updated");
        }
        return;
    }
    b->plan.ready=0;
    if(action==PM_REFRESH) {
        const char *failure=NULL;
        if(refresh(b,&failure)<0){load_catalog(b);fail_detail(b,failure,"Refresh failed. Old package lists retained.");b->catalog.stale=1;return;}
        completed_step(b);
    }
    uint64_t current_catalog=0;
    int reuse=action>=PM_PLAN_INSTALL&&action<=PM_PLAN_ALL&&b->catalog_valid&&
              fingerprint(b,&current_catalog)==0&&current_catalog==b->catalog_fingerprint;
    if(!reuse&&load_catalog(b)<0){fail_detail(b,failure_message(b->log,"read failed"),"Unable to read packages. See details.");return;}
    completed_step(b);
    if(action==PM_REFRESH)b->catalog.stale=0;
    if(runtime_reboot(b))b->reboot=1;
    if(action==PM_LOAD||action==PM_REFRESH) {replace(&b->message,b->catalog.count?"lists ready":"no packages");return;}
    char *out=NULL;uint64_t before=0,after=0;
    stage(b,"checking package state");
    if(fingerprint(b,&before)<0){fail_detail(b,"check failed","Unable to validate package state.");return;}
    if(!b->catalog_valid||before!=b->catalog_fingerprint){
        fail_detail(b,"state changed","Package metadata changed after loading. Reload before preparing a plan.");return;
    }
    completed_step(b);
    stage(b,"checking dependencies");
    b->stream_output=1;int rc=opkg(b,verb(action),action==PM_PLAN_ALL?NULL:package,1,&out);b->stream_output=0;addlog(b,out);
    if(rc||!out){const char *failure=failure_message(out,"plan failed");free(out);fail_detail(b,failure,"Cannot prepare package change. See details.");return;}
    completed_step(b);
    stage(b,"reviewing changes");
    if(fingerprint(b,&after)<0||before!=after){free(out);fail_detail(b,"state changed","Package state changed. Review a new plan.");return;}
    completed_step(b);
    char *reviewed=review(b,out,action);
    if(!reviewed){free(out);fail_detail(b,"plan too large","Package plan exceeds memory limit.");return;}
    free(b->plan.text);b->plan.text=reviewed;b->plan.action=action;
    b->plan.package[0]=0;if(package)memcpy(b->plan.package,package,strlen(package)+1);
    b->plan.reboot=plan_reboot(b,out);free(out);b->plan.ready=1;b->fingerprint=after;replace(&b->message,"review changes");
    completed_step(b);
}
/* Bounded snapshot in an unlinked private file avoids a full result pipe
 * blocking a worker while the user has left the manager view. */
static int put(FILE *f,const void *v,size_t n) {return fwrite(v,1,n,f)==n?0:-1;}
static int get(FILE *f,void *v,size_t n) {return fread(v,1,n,f)==n?0:-1;}
static int putstr(FILE *f,const char *s) {
    uint32_t n=s?(uint32_t)strlen(s):0;return put(f,&n,sizeof(n))||put(f,s?s:"",n)?-1:0;
}
static int getstr(FILE *f,char **s,size_t *budget) {
    uint32_t n;if(get(f,&n,sizeof(n))||n>*budget)return -1;
    char *p=malloc((size_t)n+1);if(!p)return -1;
    if(get(f,p,n)){free(p);return -1;}p[n]=0;*budget-=n;free(*s);*s=p;return 0;
}
static int serialize(PmBackend *b,FILE *f) {
    uint64_t count=b->catalog.count;
    if(put(f,&count,sizeof(count))||put(f,&b->catalog.revision,sizeof(b->catalog.revision))||put(f,&b->catalog.stale,sizeof(int)))return -1;
    for(size_t i=0;i<b->catalog.count;i++) {
        PmPackage *p=&b->catalog.items[i];const char *s[]={p->name,p->version,p->installed,p->description,p->repository,p->depends,p->size};
        for(size_t j=0;j<7;j++)if(putstr(f,s[j]))return -1;
        if(put(f,&p->available,sizeof(int))||put(f,&p->upgradable,sizeof(int))||put(f,&p->reboot,sizeof(int))||
           put(f,&p->bread,sizeof(int))||put(f,&p->bread_feed,sizeof(int))||put(f,&p->mismatch,sizeof(int)))return -1;
    }
    if(put(f,&b->plan.ready,sizeof(int))||put(f,&b->plan.reboot,sizeof(int))||put(f,&b->plan.action,sizeof(PmAction))||put(f,b->plan.package,sizeof(b->plan.package))||putstr(f,b->plan.text)||putstr(f,b->message)||putstr(f,b->log)||put(f,&b->fingerprint,sizeof(b->fingerprint))||put(f,&b->error,sizeof(int))||put(f,&b->reboot,sizeof(int))||put(f,&b->percent,sizeof(int)))return -1;
    if(put(f,&b->catalog_fingerprint,sizeof(b->catalog_fingerprint))||put(f,&b->catalog_valid,sizeof(b->catalog_valid)))return -1;
    return 0;
}
static int deserialize(PmBackend *b,FILE *f) {
    PmCatalog c={0};PmPlan plan={0};char *message=NULL,*log=NULL;uint64_t count,hash=0,catalog_hash=0;int error=0,reboot=0,percent=0,catalog_valid=0;size_t budget=LIMIT;
    /* Catalog, review and log each have their own producer-side LIMIT. A
     * review also appears in the log: sharing one budget rejects valid output.
     * Bound decoded text to 3*LIMIT + 1024 bytes, plus string terminators. */
    size_t plan_budget=LIMIT,log_budget=LIMIT,message_budget=1024;
    if(get(f,&count,sizeof(count))||count>MAX_PACKAGES||get(f,&c.revision,sizeof(c.revision))||get(f,&c.stale,sizeof(int)))goto bad;
    c.items=calloc((size_t)count,sizeof(*c.items));if(count&&!c.items)goto bad;c.count=(size_t)count;
    for(size_t i=0;i<c.count;i++) {
        PmPackage *p=&c.items[i];char **s[]={&p->name,&p->version,&p->installed,&p->description,&p->repository,&p->depends,&p->size};
        for(size_t j=0;j<7;j++)if(getstr(f,s[j],&budget))goto bad;
        if(get(f,&p->available,sizeof(int))||get(f,&p->upgradable,sizeof(int))||get(f,&p->reboot,sizeof(int))||
           get(f,&p->bread,sizeof(int))||get(f,&p->bread_feed,sizeof(int))||get(f,&p->mismatch,sizeof(int)))goto bad;
    }
    if(get(f,&plan.ready,sizeof(int))||get(f,&plan.reboot,sizeof(int))||get(f,&plan.action,sizeof(PmAction))||get(f,plan.package,sizeof(plan.package))||getstr(f,&plan.text,&plan_budget)||getstr(f,&message,&message_budget)||getstr(f,&log,&log_budget)||get(f,&hash,sizeof(hash))||get(f,&error,sizeof(int))||get(f,&reboot,sizeof(int))||get(f,&percent,sizeof(int))||percent<0||percent>100)goto bad;
    if(get(f,&catalog_hash,sizeof(catalog_hash))||get(f,&catalog_valid,sizeof(catalog_valid))||catalog_valid<0||catalog_valid>1)goto bad;
    catalog_free(&b->catalog);b->catalog=c;free(b->plan.text);b->plan=plan;
    free(b->message);b->message=message;free(b->log);b->log=log;b->fingerprint=hash;b->error=error;b->reboot|=reboot;b->percent=percent;
    b->catalog_fingerprint=catalog_hash;b->catalog_valid=catalog_valid;return 0;
bad:
    catalog_free(&c);free(plan.text);free(message);free(log);return -1;
}
PmBackend *pm_backend_open(const char *root,const char *executable) {
    PmBackend *b=calloc(1,sizeof(*b));if(!b)return NULL;
    b->root=strdup(root?root:"");b->opkg=strdup(executable?executable:"/opt/bin/opkg");b->fd=-1;b->progress_fd=-1;b->stage_fd=-1;
    if(!b->root||!b->opkg){pm_backend_close(b);return NULL;}
    size_t n=strlen(b->root);while(n&&b->root[n-1]=='/')b->root[--n]=0;return b;
}
int pm_backend_start(PmBackend *b,PmAction action,const char *package) {
    if(!b||action<PM_LOAD||action>PM_APPLY){errno=EINVAL;return -1;}
    if(b->worker){errno=EBUSY;return -1;}
    if(action==PM_APPLY&&!b->plan.ready){errno=EINVAL;return -1;}
    if(action>=PM_PLAN_INSTALL&&action<=PM_PLAN_UPDATE&&!valid_name(package)){errno=EINVAL;return -1;}
    if(action==PM_PLAN_ALL)package=NULL;
    char *lockpath=path(b,"/opt/tmp/package-manager.lock");
    int lock=open(lockpath,O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);free(lockpath);
    if(lock<0)return -1;
    if(flock(lock,LOCK_EX|LOCK_NB)<0){close(lock);errno=EBUSY;return -1;}
    char temp[]="/tmp/package-manager-XXXXXX";b->fd=mkstemp(temp);if(b->fd<0){close(lock);return -1;}
    unlink(temp);fcntl(b->fd,F_SETFD,FD_CLOEXEC);
    int channels[4];
    if(socketpair(AF_UNIX,SOCK_DGRAM,0,channels)<0){close(b->fd);close(lock);b->fd=-1;return -1;}
    /* Stage boundaries use a separate queue, independent of bulk log output.
     * Repeated notices for the same phase are collapsed by stage(). */
    if(socketpair(AF_UNIX,SOCK_DGRAM,0,channels+2)<0){close(channels[0]);close(channels[1]);close(b->fd);close(lock);b->fd=-1;return -1;}
    for(size_t i=0;i<4;i++) {
        if(fcntl(channels[i],F_SETFD,FD_CLOEXEC)<0||fcntl(channels[i],F_SETFL,O_NONBLOCK)<0) {
            for(size_t j=0;j<4;j++)close(channels[j]);
            close(b->fd);close(lock);b->fd=-1;return -1;
        }
    }
    pid_t pid=fork();if(pid<0){for(size_t i=0;i<4;i++)close(channels[i]);close(b->fd);close(lock);b->fd=-1;return -1;}
    if(!pid) {
        close(channels[0]);close(channels[2]);b->progress_fd=channels[1];b->stage_fd=channels[3];
        signal(SIGTERM,SIG_IGN);signal(SIGHUP,SIG_IGN);signal(SIGINT,SIG_IGN);
        work(b,action,package);
        if(!b->plan.ready&&trim_archive_cache(b)<0)addlog(b,"Archive cache cleanup failed; retained files may remain.\n");
        FILE *f=fdopen(b->fd,"wb");if(!f)_exit(1);
        int rc=serialize(b,f);if(fclose(f))rc=-1;_exit(rc?1:0);
    }
    close(channels[1]);close(channels[3]);b->progress_fd=channels[0];b->stage_fd=channels[2];
    close(lock);b->worker=pid;b->error=0;b->percent=0;replace(&b->log,"");b->log_base=0;if(action==PM_APPLY)b->plan.ready=0;
    replace(&b->message,"starting");return 0;
}
int pm_backend_poll(PmBackend *b) {
    if(!b||!b->worker)return 0;
    int status=0;pid_t rc=waitpid(b->worker,&status,WNOHANG);if(!rc)return 0;
    if(rc<0&&errno==EINTR)return 0;
    int signaled=rc>0&&WIFSIGNALED(status);
    if(signaled)pm_backend_progress(b);
    b->worker=0;if(b->progress_fd>=0){close(b->progress_fd);b->progress_fd=-1;}
    if(b->stage_fd>=0){close(b->stage_fd);b->stage_fd=-1;}
    lseek(b->fd,0,SEEK_SET);FILE *f=fdopen(b->fd,"rb");b->fd=-1;
    int bad=rc<0||!WIFEXITED(status)||WEXITSTATUS(status)||!f;
    if(!bad)bad=deserialize(b,f);
    if(f)fclose(f);
    if(bad){
        b->plan.ready=0;if(b->percent==100)b->percent=99;
        if(signaled){
            char detail[128];
            snprintf(detail,sizeof(detail),"Package worker killed by signal %d. Reload package state before retrying.",WTERMSIG(status));
            fail_detail(b,"worker killed",detail);
        } else fail_detail(b,"worker failed","Package worker failed. Reload package state before retrying.");
    }
    return 1;
}
int pm_backend_progress(PmBackend *b) {
    if(!b||!b->worker||b->progress_fd<0)return 0;
    int changed=0;Buffer logs={0};
    /* At most one queue's worth per UI tick, even if a noisy worker keeps
     * producing output while this function drains it. */
    for(size_t i=0;i<256;i++) {
        char packet[PROGRESS_CHUNK+2];ssize_t n=recv(b->progress_fd,packet,sizeof(packet)-1,MSG_DONTWAIT);
        if(n<0){if(errno==EINTR)continue;break;}
        if(n<2)continue;
        packet[n]=0;
        if(packet[0]=='L') {
            /* The log is a C string: drop NULs, so what is kept is exactly what is counted. */
            for(ssize_t j=1,from=1;j<=n;j++)if(j==n||!packet[j]){appendn(&logs,packet+from,(size_t)(j-from));from=j+1;}
            changed=1;
        }
    }
    if(logs.n) {
        Buffer combined={0};append(&combined,b->log);appendn(&combined,logs.s,logs.n);
        if(!combined.failed) {
            const char *start=empty(&combined),*tail=start;
            if(combined.n>LIVE_LOG_LIMIT) {
                tail+=combined.n-LIVE_LOG_LIMIT;
                /* The retained tail starts at a line, or, with no line break in it, on a complete
                 * UTF-8 sequence. */
                if(tail[-1]!='\n') {
                    const char *line=strchr(tail,'\n');
                    if(line)tail=line+1;
                    else while((*tail&0xc0)==0x80)tail++;
                }
            }
            replace(&b->log,tail);
            b->log_base+=(size_t)(tail-start);
        }
        free(combined.s);
    }
    free(logs.s);
    for(size_t i=0;i<32;i++) {
        char packet[PROGRESS_CHUNK+2];ssize_t n=recv(b->stage_fd,packet,sizeof(packet)-1,MSG_DONTWAIT);
        if(n<0){if(errno==EINTR)continue;break;}
        if(n<2)continue;
        packet[n]=0;
        if(packet[0]=='S'&&strcmp(pm_backend_message(b),packet+1)){replace(&b->message,packet+1);changed=1;}
        else if(packet[0]=='P'&&n<=4) {
            int value=0,valid=1;
            for(ssize_t j=1;j<n;j++) {
                if(packet[j]<'0'||packet[j]>'9'){valid=0;break;}
                value=value*10+packet[j]-'0';
            }
            if(valid&&value>=b->percent&&value<=100&&value!=b->percent){b->percent=value;changed=1;}
        }
    }
    return changed;
}
int pm_backend_busy(const PmBackend *b) {return b&&b->worker!=0;}
int pm_backend_percent(const PmBackend *b) {return b?b->percent:0;}
const PmCatalog *pm_backend_catalog(const PmBackend *b) {return b?&b->catalog:NULL;}
const PmPlan *pm_backend_plan(const PmBackend *b) {return b?&b->plan:NULL;}
const char *pm_backend_message(const PmBackend *b) {return b&&b->message?b->message:"";}
const char *pm_backend_log(const PmBackend *b) {return b&&b->log?b->log:"";}
size_t pm_backend_log_base(const PmBackend *b) {return b?b->log_base:0;}
int pm_backend_error(const PmBackend *b) {return b?b->error:1;}
int pm_backend_reboot_pending(const PmBackend *b) {return b?b->reboot:0;}
void pm_backend_cancel_plan(PmBackend *b) {if(b&&!b->worker)b->plan.ready=0;}
void pm_backend_close(PmBackend *b) {
    if(!b)return;
    if(b->worker){int status;while(waitpid(b->worker,&status,0)<0&&errno==EINTR){}}
    if(b->fd>=0)close(b->fd);
    if(b->progress_fd>=0)close(b->progress_fd);
    if(b->stage_fd>=0)close(b->stage_fd);
    catalog_free(&b->catalog);free(b->plan.text);free(b->root);free(b->opkg);free(b->message);free(b->log);free(b);
}
