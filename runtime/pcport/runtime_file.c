/* Guest file system: PS4 mount points mapped onto host directories.
 *   /app0, /hostapp  -> game package root (read-only by convention)
 *   /temp0, /download0, /data, and mounts added by SaveData -> user directory
 * Guest descriptors are small integers in our own table; stdio 0-2 pass through.
 * Paths containing ".." components are rejected rather than normalized. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>
#include <sys/stat.h>
#ifdef B4S_ANDROID
#include "pkgfs.h"
#endif
#ifndef _WIN32
/* B4S, 2026-12-09: a deduplicated game folder or .pkg (b4s/dedupfs.c, B4S_DEDUP). */
#define B4S_DEDUP 1
#include "dedupfs.h"
#endif
#ifdef _WIN32
#include <windows.h>
/* 64-bit sizes and times; directories are never opened as CRT descriptors. */
typedef struct _stat64 HostStat;
#define host_stat(path,s) _stat64(path,s)
#define host_fstat(fd,s) _fstat64(fd,s)
#define host_lseek _lseeki64
#define O_DIRECTORY 0x40000000 /* engine marker, removed before _open */
#else
typedef struct stat HostStat;
#define host_stat(path,s) stat(path,s)
#define host_fstat(fd,s) fstat(fd,s)
#define host_lseek lseek
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif
#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
#define MAX_FILES 1024
#define MAX_MOUNTS 128

typedef struct { int64_t sec, nsec; } GuestTimespec;
typedef struct {
    uint32_t dev, ino;
    uint16_t mode, nlink;
    uint32_t uid, gid, rdev;
    GuestTimespec atime, mtime, ctime;
    int64_t size, blocks;
    uint32_t blksize, flags, gen;
    int32_t lspare;
    GuestTimespec birthtime;
} GuestStat;
_Static_assert(sizeof(GuestStat)==120,"FreeBSD stat layout");

typedef struct { char *names; size_t count, *offsets; unsigned char *types; } Listing;
/* commit: a save file opened for writing is written to a temporary copy (temp), which replaces
 * the file (commit) in one rename when closed: a crash or a kill mid-save leaves the old file. */
typedef struct { int used, host, dirty, save_logged; Listing *dir; size_t position; char path[512]; char *commit, *temp;
#ifdef B4S_ANDROID
    const B4sPkgNode *pk; uint64_t pk_pos; /* B4S: a file or folder of the game's .pkg files (b4s/pkgfs.c) */
#endif
#ifdef B4S_DEDUP
    const B4sDedupFile *dd; B4sDedupFds *dd_fds; uint64_t dd_pos; /* B4S: a file of the deduplicated game data (b4s/dedupfs.c) */
    uint64_t dd_reads, dd_bytes, dd_end; int dd_busy; /* B4S, 2026-12-09: what it read, read() calls under way (B4S_DEDUP_LOG) */
#endif
} File;
typedef struct { char guest[64]; char host[512]; } Mount;
static File files[MAX_FILES];
static Mount mounts[MAX_MOUNTS];
static size_t mount_count, opens, reads, writes, missing;
static uint64_t bytes_read;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
/* The last guest paths passed to open(), newest first: a crash report names the archive the
 * loading thread was working on (probe.c). Attempts count, not just successful opens. */
#define LAST_OPENED 4
static char last_opened[LAST_OPENED][512];
static unsigned last_opened_count, last_opened_next;
static pthread_mutex_t last_opened_lock=PTHREAD_MUTEX_INITIALIZER;
static void note_opened(const char *guest) {
    if (!guest || !*guest) return;
    pthread_mutex_lock(&last_opened_lock);
    snprintf(last_opened[last_opened_next],sizeof(last_opened[0]),"%s",guest);
    last_opened_next=(last_opened_next+1)%LAST_OPENED;
    if (last_opened_count<LAST_OPENED) ++last_opened_count;
    pthread_mutex_unlock(&last_opened_lock);
}
void runtime_file_last_opened(char *out,size_t size) {
    if (!out || !size) return;
    out[0]=0;
    size_t used=0;
    pthread_mutex_lock(&last_opened_lock);
    for (unsigned i=0;i<last_opened_count;++i) {
        const char *path=last_opened[(last_opened_next+LAST_OPENED-1-i)%LAST_OPENED];
        int n=snprintf(out+used,size-used,"%s%s",i ? " <- " : "",path);
        if (n<0 || (size_t)n>=size-used) break;
        used+=(size_t)n;
    }
    pthread_mutex_unlock(&last_opened_lock);
}

static int save_path(const char *p) { return p && !strncmp(p,"/savedata",9); }
static int temp_name(const char *name) {
    size_t n=strlen(name);
    return n>6 && !strcmp(name+n-6,".bbtmp");
}
/* Copies left by a crash (none of them open): removed when their directory is mounted. */
static void remove_stale_temps(const char *dir,int depth) {
    DIR *d=opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e=readdir(d));) {
        if (e->d_name[0]=='.') continue;
        char path[1024];
        if ((size_t)snprintf(path,sizeof(path),"%s/%s",dir,e->d_name)>=sizeof(path)) continue;
        if (temp_name(e->d_name)) {
            int open_now=0;
            for (int i=3;i<MAX_FILES;++i) if (files[i].used && files[i].temp && !strcmp(files[i].temp,path)) open_now=1;
            if (!open_now && !unlink(path)) printf("Runtime: removed %s (a save interrupted earlier; the file it would have replaced is intact)\n",path);
        } else if (depth<4) {
#ifdef _WIN32
            HostStat st; /* MinGW's dirent has no d_type */
            if (!host_stat(path,&st) && S_ISDIR(st.st_mode)) remove_stale_temps(path,depth+1);
#else
            if (e->d_type==DT_DIR) remove_stale_temps(path,depth+1);
#endif
        }
    }
    closedir(d);
}

int runtime_file_mount(const char *guest,const char *host) {
    pthread_mutex_lock(&lock);
    for (size_t i=0;i<mount_count;++i) if (!strcmp(mounts[i].guest,guest)) {
        snprintf(mounts[i].host,sizeof(mounts[i].host),"%s",host);
        pthread_mutex_unlock(&lock); return 0;
    }
    if (mount_count==MAX_MOUNTS || strlen(guest)>=64 || strlen(host)>=512) { pthread_mutex_unlock(&lock); return -1; }
    snprintf(mounts[mount_count].guest,64,"%s",guest);
    snprintf(mounts[mount_count].host,512,"%s",host);
    ++mount_count;
    if (save_path(guest)) remove_stale_temps(host,0);
    pthread_mutex_unlock(&lock);
    return 0;
}
void runtime_file_unmount(const char *guest) {
    pthread_mutex_lock(&lock);
    for (size_t i=0;i<mount_count;++i) if (!strcmp(mounts[i].guest,guest)) {
        mounts[i]=mounts[--mount_count]; break;
    }
    pthread_mutex_unlock(&lock);
}
static char user_root[512]="user";
const char *runtime_file_user_dir(void) { return user_root; }
void runtime_file_configure(const char *app0,const char *user) {
    char path[600];
    const char *game_dir=(app0 && *app0) ? app0 : "./extracted_game/app0";
    snprintf(user_root,sizeof(user_root),"%s",user);
    runtime_file_mount("/app0",game_dir);
    runtime_file_mount("/hostapp",game_dir);
    runtime_file_mount("/data",game_dir);
    runtime_file_mount("/addcont", "./extracted_game/addcont");
    runtime_file_mount("/addcont0", "./extracted_game/addcont");
    runtime_file_mount("/dlc", "./extracted_game/app0/dlc");
    const char *writable[]={"temp0","download0"};
    mkdir(user,0755);
    for (int i=0;i<2;++i) {
        snprintf(path,sizeof(path),"%s/%s",user,writable[i]);
        mkdir(path,0755);
        char guest[32]; snprintf(guest,sizeof(guest),"/%s",writable[i]);
        runtime_file_mount(guest,path);
    }
#ifdef B4S_DEDUP
    b4s_dedup_last_opens(runtime_file_last_opened); /* B4S, 2026-12-09: for B4S_DEDUP_LOG's summary */
    b4s_dedup_init(game_dir); /* <game>/b4s-dedup/index.b4sd, when there is one */
#endif
}
/* Resolve a guest path to a host path; returns 0 or a host errno. B4S: *from_mod (when given) is set
 * when a BB_MODS_DIR file replaces the game's. */
static int translate_mod(const char *guest,char *out,size_t size,int *from_mod) {
    if (from_mod) *from_mod=0;
    if (!guest || !*guest) return ENOENT;
    char buffer[1024];
    if (guest[0]!='/') snprintf(buffer,sizeof(buffer),"/app0/%s",guest);
    else snprintf(buffer,sizeof(buffer),"%s",guest);
    for (const char *p=buffer;(p=strstr(p,".."));p+=2)
        if ((p==buffer || p[-1]=='/') && (p[2]==0 || p[2]=='/')) return EACCES;
    pthread_mutex_lock(&lock);
    size_t best=0; const Mount *m=NULL;
    for (size_t i=0;i<mount_count;++i) {
        size_t n=strlen(mounts[i].guest);
        if (!strncmp(buffer,mounts[i].guest,n) && (buffer[n]=='/' || !buffer[n]) && n>best) { best=n; m=&mounts[i]; }
    }
    int result=0;
    if (!m) result=ENOENT;
    else if ((size_t)snprintf(out,size,"%s%s",m->host,buffer+best)>=size) result=ENAMETOOLONG;
    pthread_mutex_unlock(&lock);
    if (result==ENOENT || (result==0 && strstr(buffer, ".dlcp"))) {
        const char *slash = strrchr(buffer, '/');
        const char *fname = slash ? slash + 1 : buffer;
        if (strstr(fname, ".dlcp")) {
            char trial[1024];
            HostStat st;
            snprintf(trial, sizeof(trial), "extracted_game/addcont/%s", fname);
            if (!host_stat(trial, &st)) {
                snprintf(out, size, "%s", trial);
                result = 0;
            }
        }
    }
    if (result==ENOENT) fprintf(stderr,"Runtime: no mount for guest path %s\n",guest);
#ifdef B4S_ANDROID
    /* B4S, 2026-12-11 (mixed source, docs/research/mixed-source-2026-12-11.md): a game file the index places in a folder
     * layer (the player's extracted base game or update folder, laid with the other side's .pkg) is that folder's file,
     * opened, stat'ed and played (AvPlayer) as a game folder's. Folders stay the index's (one merged listing); a
     * BB_MODS_DIR file below still wins. */
    if (!result && b4s_pkgfs_active() && (!strncmp(buffer,"/app0/",6) || !strncmp(buffer,"/hostapp/",9))) {
        char host[1024];
        if (b4s_pkgfs_host_path(b4s_pkgfs_lookup_guest(buffer),host,sizeof(host)) &&
            (size_t)snprintf(out,size,"%s",host)>=size) result=ENAMETOOLONG;
    }
#endif
    /* B4S: BB_MODS_DIR=<dir> as a read-only overlay of /app0 (the PC port links mod files into
     * the game folder instead): <dir>/nativePS4/movie/RenderTargetTexture_ps4.rtex replaces that
     * file. Files only; one stat per lookup while it is set. */
    if (!result && !strncmp(buffer,"/app0/",6)) {
        static const char *mods;
        static int mods_read;
        if (!mods_read) { mods=getenv("BB_MODS_DIR"); mods_read=1; }
        char trial[1024];
        HostStat st;
        if (mods && *mods && (size_t)snprintf(trial,sizeof(trial),"%s%s",mods,buffer+5)<sizeof(trial) &&
            !host_stat(trial,&st) && S_ISREG(st.st_mode)) {
            snprintf(out,size,"%s",trial);
            if (from_mod) *from_mod=1;
        }
    }
    /* BB_FILE_TRACE=1: every guest path the game opens, stats or checks (mods, missing files). */
    static int trace=-1;
    if (trace<0) { const char *t=getenv("BB_FILE_TRACE"); trace=t && t[0]=='1'; }
    if (trace) printf("File trace: %s -> %s\n",guest,result ? "(no mount)" : out);
    return result;
}
static int translate(const char *guest,char *out,size_t size) { return translate_mod(guest,out,size,NULL); }
/* The PS4's file system ignores case, and the game asks for lower-case names
 * (adhoc/font/dbgfont14h.ccm): files from mods or dumps made elsewhere keep their own case.
 * After a miss, the host path is matched component by component ignoring case; true when it was
 * corrected (same length: only case differs). Only on misses: no cost for found files. */
static int fix_case(char *path) {
#ifdef _WIN32
    (void)path; return 0; /* the Windows file system ignores case already */
#endif
    if (path[0]!='/') return 0;
    char out[1024]="", trial[1024], part[256];
    const char *p=path;
    while (*p) {
        while (*p=='/') ++p;
        if (!*p) break;
        const char *end=strchr(p,'/');
        size_t len=end ? (size_t)(end-p) : strlen(p);
        if (len>=sizeof(part)) return 0;
        memcpy(part,p,len); part[len]=0;
        if ((size_t)snprintf(trial,sizeof(trial),"%s/%s",out,part)>=sizeof(trial)) return 0;
        if (access(trial,F_OK)) {
            DIR *d=opendir(out[0] ? out : "/");
            if (!d) return 0;
            int found=0;
            for (struct dirent *e;(e=readdir(d));)
                if (!strcasecmp(e->d_name,part)) { snprintf(trial,sizeof(trial),"%s/%s",out,e->d_name); found=1; break; }
            closedir(d);
            if (!found) return 0;
        }
        memcpy(out,trial,strlen(trial)+1);
        p+=len;
    }
    if (!strcmp(out,path) || strlen(out)!=strlen(path)) return 0;
    memcpy(path,out,strlen(out)+1);
    return 1;
}
static int host_flags(int flags) {
    int r;
    switch (flags&3) { case 0: r=O_RDONLY; break; case 1: r=O_WRONLY; break; default: r=O_RDWR; }
    if (flags&0x4) r|=O_NONBLOCK;
    if (flags&0x8) r|=O_APPEND;
    if (flags&0x80) r|=O_SYNC;
    if (flags&0x200) r|=O_CREAT;
    if (flags&0x400) r|=O_TRUNC;
    if (flags&0x800) r|=O_EXCL;
    if (flags&0x20000) r|=O_DIRECTORY;
#ifdef _WIN32
    r|=O_BINARY;
#endif
    return r|O_CLOEXEC;
}
static void free_listing(Listing *l) { if (l) { free(l->names); free(l->offsets); free(l->types); free(l); } }
static Listing *list_directory(const char *path) {
    DIR *d=opendir(path);
    if (!d) return NULL;
    Listing *l=calloc(1,sizeof(*l));
    size_t capacity=0,bytes=0,cap_names=0;
    struct dirent *e;
    while (l && (e=readdir(d))) {
        if (temp_name(e->d_name)) continue;
        size_t n=strlen(e->d_name)+1;
        if (l->count==capacity) {
            capacity=capacity ? capacity*2 : 64;
            l->offsets=realloc(l->offsets,capacity*sizeof(size_t));
            l->types=realloc(l->types,capacity);
        }
        if (bytes+n>cap_names) { cap_names=(bytes+n)*2; l->names=realloc(l->names,cap_names); }
        if (!l->offsets || !l->types || !l->names) { fputs("Out of memory listing directory\n",stderr); exit(1); }
        memcpy(l->names+bytes,e->d_name,n);
        l->offsets[l->count]=bytes;
#ifdef _WIN32
        /* MinGW's dirent has no d_type. */
        char child[1100]; HostStat entry;
        snprintf(child,sizeof(child),"%s/%s",path,e->d_name);
        l->types[l->count]=host_stat(child,&entry) ? 0 : S_ISDIR(entry.st_mode) ? 4 : S_ISREG(entry.st_mode) ? 8 : 0;
#else
        unsigned char type=e->d_type;
        if (type==DT_LNK || type==DT_UNKNOWN) {
            struct stat entry;
            if (!fstatat(dirfd(d),e->d_name,&entry,0))
                type=S_ISDIR(entry.st_mode) ? DT_DIR : S_ISREG(entry.st_mode) ? DT_REG : type;
        }
        l->types[l->count]=type==DT_DIR ? 4 : type==DT_REG ? 8 : type==DT_LNK ? 10 : 0;
#endif
        ++l->count; bytes+=n;
    }
    closedir(d);
    return l;
}
static void convert_stat(const HostStat *s,GuestStat *g) {
    memset(g,0,sizeof(*g));
    g->dev=(uint32_t)s->st_dev; g->ino=(uint32_t)s->st_ino;
    g->nlink=(uint16_t)s->st_nlink;
    g->size=s->st_size;
#ifdef _WIN32
    /* FreeBSD mode bits: directories rwxr-xr-x, files rw-r--r--. */
    g->mode=(uint16_t)(S_ISDIR(s->st_mode) ? 0040755 : 0100644);
    g->blocks=(s->st_size+511)/512; g->blksize=4096;
    g->atime=(GuestTimespec){s->st_atime,0};
    g->mtime=(GuestTimespec){s->st_mtime,0};
    g->ctime=(GuestTimespec){s->st_ctime,0};
#else
    g->mode=(uint16_t)s->st_mode;
    g->blocks=s->st_blocks; g->blksize=(uint32_t)s->st_blksize;
    g->atime=(GuestTimespec){s->st_atim.tv_sec,s->st_atim.tv_nsec};
    g->mtime=(GuestTimespec){s->st_mtim.tv_sec,s->st_mtim.tv_nsec};
    g->ctime=(GuestTimespec){s->st_ctim.tv_sec,s->st_ctim.tv_nsec};
#endif
    g->birthtime=g->ctime;
}
static File *get(int fd) {
    if (fd<3 || fd>=MAX_FILES || !files[fd].used) return NULL;
    return &files[fd];
}
#ifdef B4S_ANDROID
/* B4S, 2026-12-02: the game played straight from its .pkg files (b4s/pkgfs.c, B4S_PKG_INDEX from the
 * launcher). /app0 and /hostapp paths come from the packages; a BB_MODS_DIR file still replaces one, and
 * a path the packages lack falls back to the host folder (--app0: the launcher's copy of sce_sys). */
static int mod_file(const char *guest) {
    static const char *mods;
    static int mods_read;
    if (!mods_read) { mods=getenv("BB_MODS_DIR"); mods_read=1; }
    if (!mods || !*mods) return 0;
    const char *rel=guest[0]!='/' ? guest : !strncmp(guest,"/app0/",6) ? guest+5 : !strncmp(guest,"/hostapp/",9) ? guest+8 : NULL;
    if (!rel) return 0;
    char trial[1024]; HostStat st;
    return (size_t)snprintf(trial,sizeof(trial),"%s/%s",mods,rel[0]=='/' ? rel+1 : rel)<sizeof(trial) &&
           !host_stat(trial,&st) && S_ISREG(st.st_mode);
}
static const B4sPkgNode *pkg_node(const char *guest) {
    if (!b4s_pkgfs_active() || !guest || !*guest) return NULL;
    const B4sPkgNode *n=b4s_pkgfs_lookup_guest(guest);
    /* B4S, 2026-12-11 (mixed source): a file of a folder layer is the host file itself (translate_mod gives its path) */
    return n && !mod_file(guest) && !b4s_pkgfs_in_folder(n) ? n : NULL;
}
static void pkg_stat(const B4sPkgNode *n,GuestStat *g) {
    memset(g,0,sizeof(*g));
    const int dir=b4s_pkgfs_is_dir(n);
    g->ino=b4s_pkgfs_inode(n); g->nlink=1;
    g->mode=(uint16_t)(dir ? 0040555 : 0100444);
    g->size=dir ? 0x10000 : (int64_t)b4s_pkgfs_size(n);
    g->blocks=(g->size+511)/512; g->blksize=0x10000;
    g->atime=g->mtime=g->ctime=g->birthtime=(GuestTimespec){(int64_t)b4s_pkgfs_mtime(n),0};
}
static Listing *pkg_listing(const B4sPkgNode *dir) {
    Listing *l=calloc(1,sizeof(*l));
    size_t count=2, bytes=5;
    for (const B4sPkgNode *c=b4s_pkgfs_first_child(dir); c; c=b4s_pkgfs_next_sibling(c)) {
        size_t n; b4s_pkgfs_name(c,&n); ++count; bytes+=n+1;
    }
    if (l) { l->names=malloc(bytes); l->offsets=malloc(count*sizeof(size_t)); l->types=malloc(count); }
    if (!l || !l->names || !l->offsets || !l->types) { fputs("Out of memory listing directory\n",stderr); exit(1); }
    size_t at=0;
    for (int dot=0; dot<2; ++dot) {
        l->offsets[l->count]=at; l->types[l->count++]=4;
        memcpy(l->names+at,dot ? ".." : ".",(size_t)dot+2); at+=(size_t)dot+2;
    }
    for (const B4sPkgNode *c=b4s_pkgfs_first_child(dir); c; c=b4s_pkgfs_next_sibling(c)) {
        size_t n; const char *name=b4s_pkgfs_name(c,&n);
        l->offsets[l->count]=at; l->types[l->count++]=b4s_pkgfs_is_dir(c) ? 4 : 8;
        memcpy(l->names+at,name,n); l->names[at+n]=0; at+=n+1;
    }
    return l;
}
#endif
/* BB_AUDIO_TRACE=1: sound file opens and failed reads (missing game sounds). */
static int audio_trace(void) { static int v=-1; if (v<0) { const char *e=getenv("BB_AUDIO_TRACE"); v=e && e[0]=='1'; } return v; }
/* BB_SAVE_TRACE=1: every operation on save files (/savedataN). */
static int save_trace(void) { static int v=-1; if (v<0) { const char *e=getenv("BB_SAVE_TRACE"); v=e && e[0]=='1'; } return v; }
/* Game mounts (including linked mod overlays) are read-only. Saves use other mounts. */
static int game_path(const char *p) {
    if (!p || !*p) return 0;
    if (*p!='/') return 1;
    return (!strncmp(p,"/app0",5) && (!p[5] || p[5]=='/')) ||
           (!strncmp(p,"/hostapp",8) && (!p[8] || p[8]=='/'));
}
#ifdef B4S_DEDUP
/* B4S, 2026-12-09: a file of the deduplicated game folder or .pkg (b4s/dedupfs.c): a game path listed in the
 * dedup index, unless a BB_MODS_DIR file (from_mod) or a pkgfs file layer (update .pkg or folder layer) replaces it. */
static const char *game_relative(const char *guest) {
    if (!guest) return NULL;
    if (guest[0]!='/') return guest;
    if (!strncmp(guest,"/app0",5) && (!guest[5] || guest[5]=='/')) return guest+5;
    if (!strncmp(guest,"/hostapp",8) && (!guest[8] || guest[8]=='/')) return guest+8;
    return NULL;
}
static const B4sDedupFile *dedup_node(const char *guest,int from_mod) {
    if (from_mod || !b4s_dedup_active()) return NULL;
#ifdef B4S_ANDROID
    if (b4s_pkgfs_active()) {
        const B4sPkgNode *pn=b4s_pkgfs_lookup_guest(guest);
        if (pn && !b4s_pkgfs_is_dir(pn)) return NULL; /* a .pkg or folder layer file wins over dedup */
    }
#endif
    const char *rel=game_relative(guest);
    return rel ? b4s_dedup_lookup(rel) : NULL;
}
/* As stat shows a file of the same folder (the index's mode and block size), read-only. */
static void dedup_stat(const B4sDedupFile *n,GuestStat *g) {
    uint32_t mode=0100444, blksize=0;
    b4s_dedup_stat_like(&mode,&blksize);
    memset(g,0,sizeof(*g));
    g->ino=b4s_dedup_inode(n); g->nlink=1;
    g->mode=(uint16_t)((mode&~0222u&07777u)|0100000u);
    g->size=(int64_t)b4s_dedup_size(n);
    g->blocks=(g->size+511)/512; g->blksize=blksize ? blksize : 4096;
    g->atime=g->mtime=g->ctime=g->birthtime=(GuestTimespec){b4s_dedup_mtime(),0};
}
/* A host or package folder's listing gets the index's files in that folder too (the game lists folders through Fios).
 * Names already in the listing (e.g. a file present in an update .pkg layer as well as the dedup index) are skipped. */
typedef struct { Listing *l; size_t existing, count, bytes, at; } DedupListing;
static int listing_has_ci(const Listing *l,size_t existing,const char *name,size_t n) {
    for (size_t i=0;i<existing;++i) {
        const char *have=l->names+l->offsets[i];
        if (strlen(have)==n && !strncasecmp(have,name,n)) return 1;
    }
    return 0;
}
static void dedup_count_name(void *ctx,const char *name,size_t n) {
    DedupListing *a=ctx;
    if (listing_has_ci(a->l,a->existing,name,n)) return;
    ++a->count; a->bytes+=n+1;
}
static void dedup_add_name(void *ctx,const char *name,size_t n) {
    DedupListing *a=ctx;
    if (listing_has_ci(a->l,a->existing,name,n)) return;
    memcpy(a->l->names+a->at,name,n); a->l->names[a->at+n]=0;
    a->l->offsets[a->l->count]=a->at; a->l->types[a->l->count]=8;
    ++a->l->count; a->at+=n+1;
}
/* B4S, 2026-12-09: B4S_DEDUP_LOG names a stat, access or open that found nothing where files of the index lie below. */
static void dedup_folder_note(const char *guest,const char *how) {
    if (!b4s_dedup_log_on()) return;
    const char *rel=game_relative(guest);
    if (rel && b4s_dedup_is_folder(rel)) b4s_dedup_folder_missing(guest,how);
}
static void dedup_list_into(const char *guest,Listing *l) {
    const char *rel=game_relative(guest);
    if (!l || !rel || !b4s_dedup_active()) return;
    DedupListing a={l,l->count,0,0,0};
    b4s_dedup_list(rel,dedup_count_name,&a);
    if (b4s_dedup_log_on()) b4s_dedup_listed(guest,l->count,a.count); /* B4S, 2026-12-09: B4S_DEDUP_LOG */
    if (!a.count) return;
    if (l->count) a.at=l->offsets[l->count-1]+strlen(l->names+l->offsets[l->count-1])+1;
    char *names=realloc(l->names,a.at+a.bytes);
    size_t *offsets=names ? realloc(l->offsets,(l->count+a.count)*sizeof(size_t)) : NULL;
    unsigned char *types=offsets ? realloc(l->types,l->count+a.count) : NULL;
    if (names) l->names=names;
    if (offsets) l->offsets=offsets;
    if (!types) { fputs("Out of memory listing directory\n",stderr); exit(1); }
    l->types=types;
    b4s_dedup_list(rel,dedup_add_name,&a);
}
#endif
/* Saves (/savedataN): see File. The copy starts as the old file unless the open truncates. */
static unsigned temp_serial;
static int copy_contents(int from,int to) {
    char buffer[65536];
    for (;;) {
        ssize_t n=read(from,buffer,sizeof(buffer));
        if (n<0 && errno==EINTR) continue;
        if (n<=0) return n<0 ? -1 : 0;
        for (ssize_t done=0; done<n;) {
            ssize_t w=write(to,buffer+done,(size_t)(n-done));
            if (w<0 && errno==EINTR) continue;
            if (w<0) return -1;
            done+=w;
        }
    }
}
/* A save file open for writing is its copy to the operations by path too (the game stats the
 * file it is writing, which may not exist yet: it renames the old one to its backup first). */
static void current_copy(char *path,size_t size,int write) {
    pthread_mutex_lock(&lock);
    for (int i=3;i<MAX_FILES;++i)
        if (files[i].used && files[i].commit && !strcmp(files[i].commit,path)) { snprintf(path,size,"%s",files[i].temp); files[i].dirty|=write; break; }
    pthread_mutex_unlock(&lock);
}
/* Returns the descriptor of the copy, or -(errno). */
static int open_for_commit(const char *path,const char *source,int flags,int mode,char **commit,char **temp) {
    int hf=host_flags(flags);
    struct stat s;
    int exists=!stat(source,&s);
    if (exists && !S_ISREG(s.st_mode)) { int h=open(path,hf,mode ? mode : 0644); return h<0 ? -errno : h; }
    if (exists && (hf&O_CREAT) && (hf&O_EXCL)) return -EEXIST;
    if (!exists && !(hf&O_CREAT)) return -ENOENT;
    size_t n=strlen(path)+32;
    char *t=malloc(n), *c=strdup(path);
    if (!t || !c) { free(t); free(c); return -ENOMEM; }
    snprintf(t,n,"%s.%u.bbtmp",path,__atomic_add_fetch(&temp_serial,1,__ATOMIC_RELAXED));
    int out=open(t,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_BINARY,exists ? (int)(s.st_mode&07777) : mode ? mode : 0644);
    int e=out<0 ? errno : 0;
    if (!e && exists && !(hf&O_TRUNC)) {
        int in=open(source,O_RDONLY|O_CLOEXEC|O_BINARY);
        if (in<0 || copy_contents(in,out)) e=errno ? errno : EIO;
        if (in>=0) close(in);
    }
    if (out>=0) close(out);
    int host=e ? -1 : open(t,hf&~(O_CREAT|O_EXCL|O_TRUNC));
    if (host<0) {
        if (!e) e=errno;
        unlink(t); free(t); free(c);
        return -e;
    }
    *commit=c; *temp=t;
    return host;
}
static void sync_directory(const char *file) {
#ifdef _WIN32
    (void)file; return; /* NTFS: the rename is journaled; directories cannot be opened by the CRT */
#endif
    char dir[1024];
    snprintf(dir,sizeof(dir),"%s",file);
    char *slash=strrchr(dir,'/');
    if (!slash) return;
    *slash=0;
    int d=open(dir,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if (d>=0) { fsync(d); close(d); }
}
static int commit_file(const File *f) {
    if (!f->dirty) { close(f->host); unlink(f->temp); return 0; } /* opened for writing, not written */
    int e=fsync(f->host) ? errno : 0;
    close(f->host);
#ifdef _WIN32
    /* POSIX rename replaces the old save; the CRT's would fail. */
    if (!e && !MoveFileExA(f->temp,f->commit,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) e=compat_errno_from_win32(GetLastError());
#else
    if (!e && rename(f->temp,f->commit)) e=errno;
#endif
    if (e) {
        fprintf(stderr,"Runtime: save file %s not replaced (%s); the old one is kept\n",f->path,strerror(e));
        unlink(f->temp);
        return -e;
    }
    sync_directory(f->commit);
    return 0;
}
/* B4S, 2026-12-09: a game folder without some of its cutscene movies
 * (a nativePS4/movie/<name>.mp4 missing). The game asks for a movie through its resource manager first:
 * an rMovieOnDisk resource opens the file and keeps only its path (eboot v1.02 0xd4d6e0; the logs show an open and
 * a close, no read), and a file that cannot be opened leaves the resource failed (flag 0x10, 0xdc8600), which the
 * movie manager (0x9874e0, state 1) waits on for ever: the game would hang. With B4S_MOVIE_MISSING=skip (the
 * default) a missing movie opens, stats and passes access() as a small read-only stand-in file (one file in the user
 * folder); the AvPlayer (gpu/compat/avplayer_android.cpp) then plays a short black, silent clip in its place.
 * B4S_MOVIE_MISSING=off: not found, as before. Files that are there are never touched, but for empty ones.
 * B4S, 2026-12-09: the stand-in must not be empty. The resource
 * loader thread (0xdc7ea0) takes the opened file's size (0xdc830d, the fstat) and fails the resource when it is 0
 * (0xdc8316: flag 0x10, the same hang in state 1) before rMovieOnDisk sees it; the phone stopped there at every
 * missing stage intro (evp*) with the old empty stand-in, the AvPlayer never asked. Nothing reads the stand-in (the
 * AvPlayer opens the movie's own path, which is missing), so its bytes only need to be there; an empty movie file in
 * the game folder gets the stand-in too. */
static size_t movies_missing;
int runtime_file_movie_skip(void) {
    static int skip=-1;
    if (skip<0) { const char *e=getenv("B4S_MOVIE_MISSING"); skip=!(e && (!strcmp(e,"off") || !strcmp(e,"0"))); }
    return skip;
}
/* A movie of the game: nativePS4/movie/<name>.mp4 under /app0 or /hostapp (any case, no sub-folder). */
int runtime_file_is_movie(const char *guest) {
    if (!guest) return 0;
    const char *rel=guest[0]!='/' ? guest : !strncmp(guest,"/app0/",6) ? guest+6 : !strncmp(guest,"/hostapp/",9) ? guest+9 : NULL;
    if (!rel) return 0;
    while (*rel=='/') ++rel;
    if (strncasecmp(rel,"nativePS4/movie/",16)) return 0;
    const char *name=rel+16;
    const size_t n=strlen(name);
    return n>4 && !strchr(name,'/') && !strchr(name,'\\') && !strcasecmp(name+n-4,".mp4");
}
static char stand_in_movie[600];
static const char stand_in_text[]="B4S: a movie the game folder lacks; a short black clip plays in its place (B4S_MOVIE_MISSING)\n";
static void make_stand_in_movie(void) {
    char path[sizeof(stand_in_movie)];
    if ((size_t)snprintf(path,sizeof(path),"%s/b4s-missing-movie.empty",user_root)<sizeof(path)) unlink(path); /* the old, empty one */
    if ((size_t)snprintf(path,sizeof(path),"%s/b4s-missing-movie.stand-in",user_root)>=sizeof(path)) return;
    int h=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_BINARY,0644);
    if (h<0) { printf("Runtime: %s cannot be made (%s): missing movies stay missing\n",path,strerror(errno)); return; }
    const ssize_t n=write(h,stand_in_text,sizeof(stand_in_text)-1);
    close(h);
    if (n!=(ssize_t)sizeof(stand_in_text)-1) { printf("Runtime: %s cannot be written: missing movies stay missing\n",path); return; }
    memcpy(stand_in_movie,path,sizeof(path));
}
/* The file a missing movie opens as ("" when it cannot be made). */
static const char *stand_in_movie_path(void) {
    static pthread_once_t once=PTHREAD_ONCE_INIT;
    pthread_once(&once,make_stand_in_movie);
    return stand_in_movie;
}
/* A read of a missing (or empty: `why`) movie (`flags`: the guest's open flags) is served the stand-in: its host
 * descriptor, or -1. */
static int open_missing_movie(const char *guest,int flags,const char *why) {
    if ((flags&3) || !runtime_file_movie_skip() || !runtime_file_is_movie(guest) || !*stand_in_movie_path()) return -1;
    int h=open(stand_in_movie_path(),O_RDONLY|O_CLOEXEC|O_BINARY);
    if (h<0) return -1;
    __atomic_add_fetch(&movies_missing,1,__ATOMIC_RELAXED);
    printf("Runtime: %s is %s: opened as a %zu-byte stand-in (B4S_MOVIE_MISSING=skip: the movie is skipped)\n",guest,why,
           sizeof(stand_in_text)-1);
    return h;
}
/* stat() of a missing or empty movie: the stand-in's (0 when served; *s is left alone otherwise). */
static int stat_missing_movie(const char *guest,HostStat *s) {
    HostStat st;
    if (!runtime_file_movie_skip() || !runtime_file_is_movie(guest) || !*stand_in_movie_path() ||
        host_stat(stand_in_movie_path(),&st)) return -1;
    *s=st;
    return 0;
}

/* All operations return >=0 or -(host errno); wrappers adapt the convention. */
static int64_t do_open(const char *guest,int flags,int mode) {
    note_opened(guest);
    if (game_path(guest) && (flags & (3|0x8|0x200|0x400|0x800))) return -EROFS;
    char path[1024];
    int from_mod;
    int e=translate_mod(guest,path,sizeof(path),&from_mod);
    if (e) return -e;
#ifdef B4S_ANDROID
    const B4sPkgNode *pk=pkg_node(guest);
    if (pk) {
        if ((flags&0x20000) && !b4s_pkgfs_is_dir(pk)) return -ENOTDIR;
        Listing *listing=b4s_pkgfs_is_dir(pk) ? pkg_listing(pk) : NULL;
#ifdef B4S_DEDUP
        if (listing) dedup_list_into(guest,listing);
#endif
        pthread_mutex_lock(&lock);
        int fd=-1;
        for (int i=3;i<MAX_FILES;++i) if (!files[i].used) { fd=i; break; }
        if (fd<0) { pthread_mutex_unlock(&lock); free_listing(listing); return -EMFILE; }
        files[fd]=(File){.used=1,.host=-1,.dir=listing,.pk=pk};
        snprintf(files[fd].path,sizeof(files[fd].path),"%s",guest);
        ++opens;
        pthread_mutex_unlock(&lock);
        if (audio_trace() && strstr(guest,"sound/")) printf("Audio trace: open(%s) -> fd %d, %llu bytes (package)\n",guest,fd,(unsigned long long)b4s_pkgfs_size(pk));
        return fd;
    }
#endif
#ifdef B4S_DEDUP
    const B4sDedupFile *dd=dedup_node(guest,from_mod);
    if (dd) {
        b4s_dedup_delay(); /* B4S, 2026-12-09: B4S_DEDUP_DELAY_US (off by default) */
        if (flags&0x20000) return -ENOTDIR;
        B4sDedupFds *fds=b4s_dedup_fds_open();
        pthread_mutex_lock(&lock);
        int fd=-1;
        for (int i=3;i<MAX_FILES;++i) if (!files[i].used) { fd=i; break; }
        if (fd<0) { pthread_mutex_unlock(&lock); b4s_dedup_fds_close(fds); return -EMFILE; }
        files[fd]=(File){.used=1,.host=-1,.dd=dd,.dd_fds=fds};
        snprintf(files[fd].path,sizeof(files[fd].path),"%s",guest);
        ++opens;
        pthread_mutex_unlock(&lock);
        if (audio_trace() && strstr(guest,"sound/")) printf("Audio trace: open(%s) -> fd %d, %llu bytes (dedup)\n",guest,fd,(unsigned long long)b4s_dedup_size(dd));
        b4s_dedup_opened(dd,guest,fd); /* B4S_DEDUP_LOG, B4S_DEDUP_VERIFY */
        return fd;
    }
#endif
    char *commit=NULL, *temp=NULL, current[1024];
    snprintf(current,sizeof(current),"%s",path);
    if (save_path(guest)) current_copy(current,sizeof(current),0);
#ifdef _WIN32
    /* Windows cannot open a directory as a CRT descriptor: directories are listings only.
     * The file system ignores case, so fix_case is not needed. */
    HostStat s;
    Listing *dir=NULL;
    int host=-1;
    if (!host_stat(current,&s) && S_ISDIR(s.st_mode)) {
        if (flags&3) return -EISDIR;
        if (!(dir=list_directory(current))) return -EACCES;
    } else if (flags&0x20000) {
        e=errno==ENOENT ? ENOENT : ENOTDIR;
        if (e==ENOENT) { ++missing; printf("Runtime: open(%s) -> not found\n",guest); }
        return -e;
    } else {
        if (save_path(guest) && (flags&3)) {
            host=open_for_commit(path,current,flags,mode,&commit,&temp);
            if (host<0) { errno=-host; host=-1; }
        } else {
            host=open(current,host_flags(flags)&~O_DIRECTORY,_S_IREAD|_S_IWRITE);
        }
        if (save_trace() && save_path(guest))
            printf("Save trace: open(%s, flags 0x%x) -> host %d%s%s\n",guest,flags,host,temp ? ", copy " : "",temp ? temp : "");
        if (host<0 && errno==ENOENT) { host=open_missing_movie(guest,flags,"missing"); if (host<0) errno=ENOENT; } /* B4S */
        if (host<0) {
            e=errno;
            if (save_path(guest)) {
                fprintf(stderr, "[FileIO] do_open('%s', flags=0x%x) -> FAILED (errno=%d, %s)\n", guest, flags, e, strerror(e));
                fflush(stderr);
            }
            if (strstr(guest, ".mp4") || strstr(guest, "/movie/")) {
                fprintf(stderr, "[MovieIO] do_open('%s', flags=0x%x) -> FAILED (errno=%d, %s)\n", guest, flags, e, strerror(e));
                fflush(stderr);
            }
            if (e==ENOENT) { ++missing; printf("Runtime: open(%s) -> not found\n",guest); }
            return -e;
        }
        if (host_fstat(host,&s)) memset(&s,0,sizeof(s));
    }
#else
    int host;
    if (save_path(guest) && (flags&3)) {
        host=open_for_commit(path,current,flags,mode,&commit,&temp);
        if (host<0) { errno=-host; host=-1; }
    } else {
        host=open(current,host_flags(flags),mode ? mode : 0644);
        if (host<0 && errno==ENOENT && !(flags&0x200) && !save_path(guest) && fix_case(current)) {
            host=open(current,host_flags(flags),mode ? mode : 0644);
            snprintf(path,sizeof(path),"%s",current); // the directory listing below uses it
        }
    }
    if (save_trace() && save_path(guest))
        printf("Save trace: open(%s, flags 0x%x) -> host %d%s%s\n",guest,flags,host,temp ? ", copy " : "",temp ? temp : "");
    if (host<0 && errno==ENOENT) { host=open_missing_movie(guest,flags,"missing"); if (host<0) errno=ENOENT; } /* B4S */
    if (host<0) {
        e=errno;
        if (e==ENOENT) { ++missing; printf("Runtime: open(%s) -> not found\n",guest); }
#ifdef B4S_DEDUP
        if (e==ENOENT) dedup_folder_note(guest,"open");
#endif
        return -e;
    }
    struct stat s;
    Listing *dir=NULL;
    if (!fstat(host,&s) && S_ISDIR(s.st_mode)) dir=list_directory(path);
    else if (runtime_file_is_movie(guest) && !fstat(host,&s) && S_ISREG(s.st_mode) && !s.st_size) {
        /* B4S, 2026-12-09: an empty movie, as a missing one (B4S_MOVIE_MISSING) */
        const int stand_in=open_missing_movie(guest,flags,"empty");
        if (stand_in>=0) { close(host); host=stand_in; if (fstat(host,&s)) memset(&s,0,sizeof(s)); }
    }
#ifdef B4S_DEDUP
    if (dir) dedup_list_into(guest,dir);
#endif
#endif
    pthread_mutex_lock(&lock);
    int fd=-1;
    for (int i=3;i<MAX_FILES;++i) if (!files[i].used) { fd=i; break; }
    if (fd<0) {
        pthread_mutex_unlock(&lock); if (host>=0) close(host); free_listing(dir);
        if (temp) unlink(temp);
        free(commit); free(temp); return -EMFILE;
    }
    files[fd]=(File){.used=1,.host=host,.dir=dir,.commit=commit,.temp=temp};
    snprintf(files[fd].path,sizeof(files[fd].path),"%s",guest);
    ++opens;
    pthread_mutex_unlock(&lock);
    if (audio_trace() && strstr(guest,"sound/")) printf("Audio trace: open(%s) -> fd %d, %lld bytes\n",guest,fd,(long long)s.st_size);
    const char *mod_trace=getenv("BB_MOD_TRACE"), *mod_root=getenv("BB_MODS_DIR");
    if (mod_trace && mod_trace[0]=='1' && mod_root) {
        char actual[PATH_MAX],root[PATH_MAX];
        static unsigned traced;
        if (realpath(path,actual) && realpath(mod_root,root)) {
            size_t n=strlen(root);
            if (!strncmp(actual,root,n) && (actual[n]=='/' || actual[n]=='\\') &&
                __atomic_fetch_add(&traced,1,__ATOMIC_RELAXED)<32)
                printf("Mods: open %s -> %s\n",guest,actual);
        }
    }
    if (save_trace() && save_path(guest)) printf("Save trace: open(%s) -> fd %d\n",guest,fd);
    if (save_path(guest)) {
        fprintf(stderr, "[FileIO] do_open('%s', flags=0x%x, mode=0%o) -> fd %d\n", guest, flags, mode, fd);
        fflush(stderr);
    }
    if (strstr(guest, ".mp4") || strstr(guest, "/movie/")) {
        fprintf(stderr, "[MovieIO] do_open('%s', flags=0x%x, mode=0%o) -> fd %d\n", guest, flags, mode, fd);
        fflush(stderr);
    }
    return fd;
}
static int64_t do_close(int fd) {
    if (fd>=0 && fd<3) return 0;
    pthread_mutex_lock(&lock);
    File *f=get(fd);
    if (!f) { pthread_mutex_unlock(&lock); return -EBADF; }
    File closed=*f;
    *f=(File){0};
    pthread_mutex_unlock(&lock);
    free_listing(closed.dir);
#ifdef B4S_DEDUP
    b4s_dedup_fds_close(closed.dd_fds);
    if (closed.dd) b4s_dedup_closed(closed.dd,closed.path,fd,closed.dd_reads,closed.dd_bytes,closed.dd_end);
#endif
    int result=0;
    if (closed.temp) result=commit_file(&closed);
    else if (closed.host>=0) close(closed.host);
    if (save_trace() && save_path(closed.path))
        printf("Save trace: close(fd %d, %s)%s -> %d\n",fd,closed.path,closed.temp ? closed.dirty ? " commit" : " unwritten" : "",result);
    if (save_path(closed.path)) {
        fprintf(stderr, "[FileIO] do_close(fd=%d, '%s') -> %d\n", fd, closed.path, result);
        fflush(stderr);
    }
    if (strstr(closed.path, ".mp4") || strstr(closed.path, "/movie/")) {
        fprintf(stderr, "[MovieIO] do_close(fd=%d, '%s') -> %d\n", fd, closed.path, result);
        fflush(stderr);
    }
    free(closed.commit); free(closed.temp);
    return result;
}
static int host_fd(int fd) {
    if (fd>=0 && fd<3) return fd;
    File *f=get(fd);
    return f ? f->host : -1;
}
static int host_fd_written(int fd) {
    if (fd>=0 && fd<3) return fd;
    File *f=get(fd);
    if (!f) return -1;
    if (!f->dirty && save_trace() && save_path(f->path)) printf("Save trace: first write to fd %d (%s)\n",fd,f->path);
    f->dirty=1;
    return f->host;
}
/* The GPU side is told of the write first (runtime_memory_note_write: its tracking unprotects the
 * range). Pages protected again meanwhile would make the kernel's copy fail with EFAULT instead
 * of faulting to our handler: a user-mode write to each page first goes through the handler. */
#ifdef _WIN32
/* The CRT reads and writes at most INT_MAX bytes per call. */
static ssize_t host_read(int h,void *buffer,uint64_t size) { return read(h,buffer,(unsigned)(size>0x7ffff000 ? 0x7ffff000 : size)); }
static ssize_t host_write(int h,const void *buffer,uint64_t size) { return write(h,buffer,(unsigned)(size>0x7ffff000 ? 0x7ffff000 : size)); }
#else
#define host_read read
#define host_write write
#endif
/* B4S, 2026-12-11: the touch stops at the first page that cannot be written at all (no GPU trap claims its fault, so
 * the fault handler returns to runtime_fault_recover) and gives the bytes before it, or the whole size. It used to
 * touch every page of the size the guest asked for and ended the process on the first one past the buffer's memory
 * (Lite 1.2.0 on an OPPO CPH2603, the .pkg read in place: FATAL signal 11 in thread sSound::LoadThread, in pkg_read). */
static void touch_pages(uintptr_t start,uintptr_t end,volatile uintptr_t *writable) {
    for (uintptr_t p=start & ~(uintptr_t)4095; p<end; p+=4096) {
        volatile unsigned char *b=(volatile unsigned char *)(p<start ? start : p);
        *b=*b;
        *writable=end-p>4096 ? p+4096 : end; /* every byte below it took the write */
    }
}
static uint64_t touch_for_write(void *buffer,uint64_t size) {
    if (!size) return 0;
    volatile uintptr_t start=(uintptr_t)buffer, writable=start;
    sigjmp_buf recover;
    sigjmp_buf *volatile outer=runtime_fault_recover;
    if (!sigsetjmp(recover,0)) {
        runtime_fault_recover=&recover;
        touch_pages(start,start+size,&writable);
    }
    runtime_fault_recover=outer;
    return (uint64_t)(writable-start);
}
/* B4S, 2026-12-11: the bytes a read of `size` at `at` gives from a file of `file_size` bytes: none past its end, as
 * the PS4's kernel writes no byte of the buffer past what the file has. */
static uint64_t bytes_left(uint64_t file_size,uint64_t at,uint64_t size) {
    return at>=file_size ? 0 : size<file_size-at ? size : file_size-at;
}
/* B4S, 2026-12-11: the mapping (/proc/self/maps) that holds `address`, and where it ends (0: none found). */
static uintptr_t mapping_of(const void *address,char *line,size_t size) {
    snprintf(line,size,"?");
    uintptr_t end=0;
#ifndef _WIN32
    FILE *maps=fopen("/proc/self/maps","r");
    if (!maps) return 0;
    char text[512];
    while (fgets(text,sizeof text,maps)) {
        unsigned long long lo=0, hi=0;
        if (sscanf(text,"%llx-%llx",&lo,&hi)!=2 || (uintptr_t)address<lo || (uintptr_t)address>=hi) continue;
        text[strcspn(text,"\n")]=0;
        snprintf(line,size,"%s",text);
        end=(uintptr_t)hi;
        break;
    }
    fclose(maps);
#else
    (void)address;
#endif
    return end;
}
/* B4S, 2026-12-11: reads to log, the first few of each kind: a buffer writable for fewer bytes than the file gives
 * there (`want`), and a read that asks for more than the file has there (`asked` > `want`) into memory that ends
 * before `asked` bytes (where the old touch of all `asked` bytes crashed). */
static uint64_t short_buffers, past_end_reads, past_end_total; /* past_end_total: every read that asked past the end */
static void note_read(const char *kind,const char *path,const void *buffer,uint64_t asked,uint64_t at,uint64_t want,
                      uint64_t writable) {
    const int short_buffer=writable<want;
    if (short_buffer ? __atomic_add_fetch(&short_buffers,1,__ATOMIC_RELAXED)>16
                     : asked<=want || __atomic_add_fetch(&past_end_reads,1,__ATOMIC_RELAXED)>64) return;
    char mapping[512];
    const uintptr_t end=mapping_of(buffer,mapping,sizeof mapping);
    if (!short_buffer && end && end-(uintptr_t)buffer>=asked) return; /* the memory holds all it asked for */
    char thread[32]="?";
#if defined(__linux__) || defined(__ANDROID__)
    pthread_getname_np(pthread_self(),thread,sizeof thread);
#endif
    if (short_buffer)
        printf("Runtime: read of %s (%s file): %llu bytes asked at %llu, the file has %llu there, but the buffer at %p is "
               "writable for %llu bytes (thread %s, mapping %s): %s\n",path,kind,(unsigned long long)asked,
               (unsigned long long)at,(unsigned long long)want,buffer,(unsigned long long)writable,thread,mapping,
               writable ? "the read gives those bytes only" : "EFAULT");
    else
        printf("Runtime: read of %s (%s file): %llu bytes asked at %llu, the file has %llu there; the buffer at %p lies in "
               "memory that ends %llu bytes after it (thread %s, mapping %s): the read gives the file's %llu bytes\n",path,
               kind,(unsigned long long)asked,(unsigned long long)at,(unsigned long long)want,buffer,
               (unsigned long long)(end ? end-(uintptr_t)buffer : 0),thread,mapping,(unsigned long long)want);
    fflush(stdout);
}
/* The guest buffer of a read that gives `want` bytes: the GPU side is told, each page touched; the bytes of it the
 * read may fill (fewer when the buffer ends earlier, logged). */
static uint64_t prepare_buffer(const char *kind,const char *path,void *buffer,uint64_t asked,uint64_t at,uint64_t want) {
    if (!want) return 0;
    runtime_memory_note_write((uintptr_t)buffer,want);
    const uint64_t writable=touch_for_write(buffer,want);
    if (asked>want) __atomic_add_fetch(&past_end_total,1,__ATOMIC_RELAXED);
    if (writable<want || asked>want) note_read(kind,path,buffer,asked,at,want,writable);
    return writable;
}
/* The guest buffer of a read of a host file: told and touched as before. The kernel's copy stops at a page that is not
 * writable by itself (a short read, or EFAULT); a buffer that ends before what the file has there is logged. */
static void host_buffer(int fd,int h,void *buffer,uint64_t size,int64_t offset) {
    runtime_memory_note_write((uintptr_t)buffer,size);
    const uint64_t writable=touch_for_write(buffer,size);
    if (writable>=size) return;
    HostStat s;
    const int64_t at=offset>=0 ? offset : (int64_t)host_lseek(h,0,SEEK_CUR);
    if (at<0 || host_fstat(h,&s) || s.st_size<0) return;
    const uint64_t want=bytes_left((uint64_t)s.st_size,(uint64_t)at,size);
    File *f=get(fd);
    if (writable<want) note_read("host",f ? f->path : "?",buffer,size,(uint64_t)at,want,writable);
}
/* A page protected again between the touch and the kernel's copy (the GPU side re-arms its write
 * traps): EFAULT with nothing read. Touched again, the read is tried again a few times. */
static ssize_t read_retrying(int h,void *buffer,uint64_t size,int64_t offset,int positional) {
    ssize_t n=-1;
    for (int attempt=0; attempt<8; ++attempt) {
        n=positional ? pread(h,buffer,size,offset) : host_read(h,buffer,size);
        if (n>=0 || errno!=EFAULT) break;
        touch_for_write(buffer,size);
    }
    return n;
}
#ifdef B4S_ANDROID
/* A read of a package file: offset -1 reads at the descriptor's position and moves it. */
static int64_t pkg_read(File *f,void *buffer,uint64_t size,int64_t offset) {
    if (b4s_pkgfs_is_dir(f->pk)) return -EISDIR;
    const uint64_t at=offset<0 ? f->pk_pos : (uint64_t)offset;
    /* B4S, 2026-12-11: only the bytes the file has from `at` are touched and read (pkgfs copies into the buffer in user
     * mode: a page past the buffer's end was a crash, where the PS4's kernel writes nothing past the file's end). */
    const B4sPkgNode *const pk=f->pk; /* read once, as dedup_read's file */
    const uint64_t want=bytes_left(b4s_pkgfs_size(pk),at,size);
    const uint64_t room=prepare_buffer("package",f->path,buffer,size,at,want);
    if (want && !room) return -EFAULT;
    const int64_t n=b4s_pkgfs_read(pk,buffer,room<want ? room : size,at); /* as asked when it all fits (pkgfs ends it) */
    if (n<0) { if (audio_trace()) printf("Audio trace: package read(%s, %llu @%llu) failed, errno %d\n",f->path,(unsigned long long)size,(unsigned long long)at,(int)-n); return n; }
    if (n>0) runtime_memory_note_write((uintptr_t)buffer,(uint64_t)n);
    if (offset<0) f->pk_pos=at+(uint64_t)n;
    __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED); __atomic_add_fetch(&bytes_read,(uint64_t)n,__ATOMIC_RELAXED);
    return n;
}
#endif
#ifdef B4S_DEDUP
/* A read of a file of the deduplicated game data: offset -1 reads at the descriptor's position and moves it. The pack
 * reads are the kernel's copies into the buffer, so EFAULT is retried as read_retrying does. */
static int64_t dedup_read(File *f,void *buffer,uint64_t size,int64_t offset) {
    const uint64_t at=offset<0 ? f->dd_pos : (uint64_t)offset;
    /* B4S, 2026-12-11: as pkg_read, only the bytes the file has from `at` (the packs inside a .pkg are copied in user
     * mode). The file is read once: a close of this descriptor at the same time leaves NULL there (b4s_dedup_read's
     * EBADF, never a crash here). */
    const B4sDedupFile *const dd=f->dd;
    if (!dd) return -EBADF;
    const uint64_t want=bytes_left(b4s_dedup_size(dd),at,size);
    const uint64_t room=prepare_buffer("deduplicated",f->path,buffer,size,at,want), ask=room<want ? room : size;
    if (want && !room) return -EFAULT;
    int64_t n=b4s_dedup_read(dd,f->dd_fds,buffer,ask,at); /* as asked when it all fits (dedupfs ends it, B4S_DEDUP_LOG) */
    for (int attempt=1; attempt<8 && n==-EFAULT; ++attempt) {
        touch_for_write(buffer,room);
        n=b4s_dedup_read(dd,f->dd_fds,buffer,ask,at);
    }
    if (n<0) { if (audio_trace()) printf("Audio trace: dedup read(%s, %llu @%llu) failed, errno %d\n",f->path,(unsigned long long)size,(unsigned long long)at,(int)-n); return n; }
    if (n>0) runtime_memory_note_write((uintptr_t)buffer,(uint64_t)n);
    if (offset<0) f->dd_pos=at+(uint64_t)n;
    __atomic_add_fetch(&f->dd_reads,1,__ATOMIC_RELAXED); __atomic_add_fetch(&f->dd_bytes,(uint64_t)n,__ATOMIC_RELAXED);
    for (uint64_t end=at+(uint64_t)n, was=__atomic_load_n(&f->dd_end,__ATOMIC_RELAXED);
         end>was && !__atomic_compare_exchange_n(&f->dd_end,&was,end,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED);) {}
    if (n>0 && b4s_dedup_verify_on()) b4s_dedup_check_read(f->dd,buffer,(uint64_t)n,at);
    __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED); __atomic_add_fetch(&bytes_read,(uint64_t)n,__ATOMIC_RELAXED);
    return n;
}
#endif
static int64_t do_read_untimed(int fd,void *buffer,uint64_t size) {
#ifdef B4S_ANDROID
    { File *pf=get(fd); if (pf && pf->pk) return pkg_read(pf,buffer,size,-1); }
#endif
#ifdef B4S_DEDUP
    { File *df=get(fd); if (df && df->dd) {
        if (!b4s_dedup_log_on()) return dedup_read(df,buffer,size,-1);
        if (__atomic_fetch_add(&df->dd_busy,1,__ATOMIC_ACQ_REL)) b4s_dedup_position_race(df->path,fd);
        const int64_t n=dedup_read(df,buffer,size,-1);
        __atomic_sub_fetch(&df->dd_busy,1,__ATOMIC_ACQ_REL);
        return n;
    } }
#endif
    int h=host_fd(fd);
    if (h<0) return -EBADF;
    host_buffer(fd,h,buffer,size,-1);
    ssize_t n=read_retrying(h,buffer,size,0,0);
    if (n<0) { if (audio_trace()) printf("Audio trace: read(fd %d, %llu) failed, errno %d\n",fd,(unsigned long long)size,errno); return -errno; }
    if (n>0) runtime_memory_note_write((uintptr_t)buffer,(uint64_t)n); /* and once the data is there */
    File *rf = get(fd);
    if (rf && save_path(rf->path)) {
        fprintf(stderr, "[FileIO] do_read(fd=%d, '%s', size=%llu) -> %lld\n", fd, rf->path, (unsigned long long)size, (long long)n);
        fflush(stderr);
    }
    if (rf && (strstr(rf->path, ".mp4") || strstr(rf->path, "/movie/"))) {
        fprintf(stderr, "[MovieIO] do_read(fd=%d, '%s', size=%llu) -> %lld\n", fd, rf->path, (unsigned long long)size, (long long)n);
        fflush(stderr);
    }
    __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED); __atomic_add_fetch(&bytes_read,(uint64_t)n,__ATOMIC_RELAXED);
    return n;
}
static int64_t do_pread_untimed(int fd,void *buffer,uint64_t size,int64_t offset) {
#ifdef B4S_ANDROID
    { File *pf=get(fd); if (pf && pf->pk) return offset<0 ? -EINVAL : pkg_read(pf,buffer,size,offset); }
#endif
#ifdef B4S_DEDUP
    { File *df=get(fd); if (df && df->dd) return offset<0 ? -EINVAL : dedup_read(df,buffer,size,offset); }
#endif
    int h=host_fd(fd);
    if (h<0) return -EBADF;
    host_buffer(fd,h,buffer,size,offset);
    ssize_t n=read_retrying(h,buffer,size,offset,1);
    if (n<0) { if (audio_trace()) printf("Audio trace: pread(fd %d, %llu @%lld) failed, errno %d\n",fd,(unsigned long long)size,(long long)offset,errno); return -errno; }
    if (n>0) runtime_memory_note_write((uintptr_t)buffer,(uint64_t)n); /* and once the data is there */
    File *rf = get(fd);
    if (rf && save_path(rf->path)) {
        fprintf(stderr, "[FileIO] do_pread(fd=%d, '%s', size=%llu, offset=%lld) -> %lld\n", fd, rf->path, (unsigned long long)size, (long long)offset, (long long)n);
        fflush(stderr);
    }
    __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED); __atomic_add_fetch(&bytes_read,(uint64_t)n,__ATOMIC_RELAXED);
    return n;
}
/* B4S frame-gap report (gpu/shim/bbport_frame_gap.h): guest file reads, counted and timed (wall). */
static uint64_t total_reads, total_read_bytes, total_read_ns;
static uint64_t read_clock_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000000ull+(uint64_t)t.tv_nsec;
}
static int64_t timed_read(int64_t n,uint64_t start) {
    __atomic_add_fetch(&total_read_ns,read_clock_ns()-start,__ATOMIC_RELAXED);
    __atomic_add_fetch(&total_reads,1,__ATOMIC_RELAXED);
    if (n>0) __atomic_add_fetch(&total_read_bytes,(uint64_t)n,__ATOMIC_RELAXED);
    return n;
}
static int64_t do_read(int fd,void *buffer,uint64_t size) {
    const uint64_t start=read_clock_ns(); return timed_read(do_read_untimed(fd,buffer,size),start);
}
static int64_t do_pread(int fd,void *buffer,uint64_t size,int64_t offset) {
    const uint64_t start=read_clock_ns(); return timed_read(do_pread_untimed(fd,buffer,size,offset),start);
}
void runtime_file_totals(uint64_t *reads_out,uint64_t *bytes_out,uint64_t *ns_out) {
    *reads_out=__atomic_load_n(&total_reads,__ATOMIC_RELAXED);
    *bytes_out=__atomic_load_n(&total_read_bytes,__ATOMIC_RELAXED);
    *ns_out=__atomic_load_n(&total_read_ns,__ATOMIC_RELAXED);
}
/* Pages the GPU side keeps without access (data newer in VRAM, runtime_memory_trap reasons from
 * 16 up) would make the kernel's copy fail with EFAULT: a user-mode read of each page first goes
 * through the handler, which copies the data back. */
static void touch_for_read(const void *buffer,uint64_t size) {
    if (!size) return;
    uintptr_t p=(uintptr_t)buffer & ~(uintptr_t)4095, end=(uintptr_t)buffer+size;
    for (; p<end; p+=4096)
        (void)*(volatile const unsigned char *)(p<(uintptr_t)buffer ? (uintptr_t)buffer : p);
}
static int64_t do_write(int fd,const void *buffer,uint64_t size) {
    /* Engine: the first write into each opened save file is logged (plan milestone d). */
    { File *sf=get(fd); if (sf && !sf->save_logged && !strncmp(sf->path,"/savedata",9)) { sf->save_logged=1; printf("Runtime: save write: %s (%llu bytes)\n",sf->path,(unsigned long long)size); } }
    int h=host_fd_written(fd);
    if (h<0) return -EBADF;
    touch_for_read(buffer,size);
    ssize_t n=host_write(h,buffer,size);
    File *wf = get(fd);
    if (wf && save_path(wf->path)) {
        fprintf(stderr, "[FileIO] do_write(fd=%d, '%s', size=%llu) -> %lld\n", fd, wf->path, (unsigned long long)size, (long long)n);
        fflush(stderr);
    }
    if (n<0) return -errno;
    __atomic_add_fetch(&writes,1,__ATOMIC_RELAXED);
    return n;
}
static int64_t do_pwrite(int fd,const void *buffer,uint64_t size,int64_t offset) {
    int h=host_fd_written(fd);
    if (h<0) return -EBADF;
    touch_for_read(buffer,size);
    ssize_t n=pwrite(h,buffer,size,offset);
    File *wf = get(fd);
    if (wf && save_path(wf->path)) {
        fprintf(stderr, "[FileIO] do_pwrite(fd=%d, '%s', size=%llu, offset=%lld) -> %lld\n", fd, wf->path, (unsigned long long)size, (long long)offset, (long long)n);
        fflush(stderr);
    }
    return n<0 ? -errno : n;
}
static int64_t do_lseek(int fd,int64_t offset,int whence) {
    if (save_trace()) { File *t=get(fd); if (t && save_path(t->path)) printf("Save trace: lseek(fd %d, %lld, %d)\n",fd,(long long)offset,whence); }
    File *f=get(fd);
    if (!f) return -EBADF;
    if (whence<0 || whence>2) return -EINVAL;
    if (f->dir) {
        /* Directory offsets are entry indices for getdirentries. */
        if (whence==0 && offset>=0) { f->position=(size_t)offset; return offset; }
        return -EINVAL;
    }
#ifdef B4S_ANDROID
    if (f->pk) {
        const int64_t base=whence==0 ? 0 : whence==1 ? (int64_t)f->pk_pos : (int64_t)b4s_pkgfs_size(f->pk);
        if ((offset>0 && base>INT64_MAX-offset) || base+offset<0) return -EINVAL;
        f->pk_pos=(uint64_t)(base+offset);
        return base+offset;
    }
#endif
#ifdef B4S_DEDUP
    if (f->dd) {
        const int64_t base=whence==0 ? 0 : whence==1 ? (int64_t)f->dd_pos : (int64_t)b4s_dedup_size(f->dd);
        if ((offset>0 && base>INT64_MAX-offset) || base+offset<0) return -EINVAL;
        f->dd_pos=(uint64_t)(base+offset);
        return base+offset;
    }
#endif
    int64_t r=host_lseek(f->host,offset,whence);
    if (f && save_path(f->path)) {
        fprintf(stderr, "[FileIO] do_lseek(fd=%d, '%s', offset=%lld, whence=%d) -> %lld\n", fd, f->path, (long long)offset, whence, (long long)r);
        fflush(stderr);
    }
    return r<0 ? -errno : r;
}
static int64_t do_fstat(int fd,GuestStat *out) {
    if (save_trace()) { File *t=get(fd); if (t && save_path(t->path)) printf("Save trace: fstat(fd %d)\n",fd); }
#ifdef B4S_ANDROID
    { File *pf=get(fd); if (pf && pf->pk) { if (!out) return -EFAULT; pkg_stat(pf->pk,out); return 0; } }
#endif
#ifdef B4S_DEDUP
    { File *df=get(fd); if (df && df->dd) { if (!out) return -EFAULT; dedup_stat(df->dd,out); return 0; } }
#endif
    int h=host_fd(fd);
    HostStat s;
#ifdef _WIN32
    if (h<0) { /* directory: a listing only, stat the path it was opened with */
        File *f=get(fd); char path[1024];
        if (!f || !f->dir) return -EBADF;
        if (!out) return -EFAULT;
        if (translate(f->path,path,sizeof(path)) || host_stat(path,&s)) return -EBADF;
        convert_stat(&s,out);
        if (save_path(f->path)) {
            fprintf(stderr, "[FileIO] do_fstat(fd=%d, '%s', size=%lld) -> 0\n", fd, f->path, (long long)s.st_size);
            fflush(stderr);
        }
        return 0;
    }
#else
    if (h<0) return -EBADF;
#endif
    if (!out) return -EFAULT;
    if (host_fstat(h,&s)) return -errno;
    convert_stat(&s,out);
    File *sf = get(fd);
    if (sf && save_path(sf->path)) {
        fprintf(stderr, "[FileIO] do_fstat(fd=%d, '%s', size=%lld) -> 0\n", fd, sf->path, (long long)s.st_size);
        fflush(stderr);
    }
#ifdef B4S_DEDUP
    if (sf && b4s_dedup_log_on() && runtime_file_is_movie(sf->path)) {
        fprintf(stderr, "[MovieIO] do_fstat(fd=%d, '%s') -> size=%lld (B4S_DEDUP_LOG)\n", fd, sf->path, (long long)s.st_size);
        fflush(stderr);
    }
#endif
    return 0;
}
static int64_t do_stat(const char *guest,GuestStat *out) {
    char path[1024]; HostStat s;
    int from_mod;
    int e=translate_mod(guest,path,sizeof(path),&from_mod);
    if (e) return -e;
#ifdef B4S_ANDROID
    { const B4sPkgNode *pk=pkg_node(guest); if (pk) { if (!out) return -EFAULT; pkg_stat(pk,out); return 0; } }
#endif
#ifdef B4S_DEDUP
    { const B4sDedupFile *dd=dedup_node(guest,from_mod); if (dd) { b4s_dedup_delay(); if (!out) return -EFAULT; dedup_stat(dd,out); return 0; } }
#else
    (void)from_mod;
#endif
    if (save_path(guest)) current_copy(path,sizeof(path),0);
    if (!out) return -EFAULT;
    int r=host_stat(path,&s) ? -errno : 0;
    if (r==-ENOENT && !save_path(guest) && fix_case(path)) r=host_stat(path,&s) ? -errno : 0;
    if (r==-ENOENT && !stat_missing_movie(guest,&s)) r=0; /* B4S: B4S_MOVIE_MISSING */
    else if (!r && S_ISREG(s.st_mode) && !s.st_size) stat_missing_movie(guest,&s); /* B4S, 2026-12-09: an empty movie */
#ifdef B4S_DEDUP
    if (r==-ENOENT) dedup_folder_note(guest,"stat"); /* B4S, 2026-12-09: B4S_DEDUP_LOG */
    if (b4s_dedup_log_on() && runtime_file_is_movie(guest)) {
        fprintf(stderr, "[MovieIO] do_stat('%s') -> %d, size=%lld (B4S_DEDUP_LOG)\n", guest, r, r ? -1LL : (long long)s.st_size);
        fflush(stderr);
    }
#endif
    if (save_trace() && save_path(guest)) printf("Save trace: stat(%s) -> %d, %lld bytes\n",guest,r,r ? -1LL : (long long)s.st_size);
    if (save_path(guest)) {
        fprintf(stderr, "[FileIO] do_stat('%s') -> %d, size=%lld\n", guest, r, r ? -1LL : (long long)s.st_size);
        fflush(stderr);
    }
    if (r) return r;
    convert_stat(&s,out); return 0;
}
static int64_t do_getdents(int fd,char *buffer,uint64_t size,int64_t *basep) {
    pthread_mutex_lock(&lock);
    File *f=get(fd);
    int64_t result=0;
    if (!f) result=-EBADF;
    else if (!f->dir) result=-EINVAL;
    else if (!buffer) result=-EFAULT;
    else if (size<512) result=-EINVAL;
    else {
        if (basep) *basep=(int64_t)f->position;
        uint64_t written=0;
        while (f->position<f->dir->count) {
            const char *name=f->dir->names+f->dir->offsets[f->position];
            size_t n=strlen(name); if (n>255) n=255;
            uint16_t reclen=(uint16_t)((8+n+1+7)&~(size_t)7);
            if (written+reclen>size) break;
            char *p=buffer+written;
            memset(p,0,reclen);
            uint32_t ino=(uint32_t)f->position+1;
            memcpy(p,&ino,4); memcpy(p+4,&reclen,2);
            p[6]=(char)f->dir->types[f->position]; p[7]=(char)n;
            memcpy(p+8,name,n);
            written+=reclen; ++f->position;
        }
        result=(int64_t)written;
    }
    if (f && save_path(f->path)) {
        fprintf(stderr, "[FileIO] do_getdents(fd=%d, '%s') -> %lld\n", fd, f->path, (long long)result);
        fflush(stderr);
    }
    pthread_mutex_unlock(&lock);
    return result;
}
static int64_t path_op(const char *guest,int op,int mode) {
    if (game_path(guest)) return -EROFS;
    char path[1024];
    int e=translate(guest,path,sizeof(path));
    if (e) return -e;
    int r= op==0 ? mkdir(path,mode ? mode : 0755) : op==1 ? rmdir(path) : unlink(path);
    r=r ? -errno : 0;
    if (save_trace() && save_path(guest)) printf("Save trace: %s(%s) -> %d\n",op==0 ? "mkdir" : op==1 ? "rmdir" : "unlink",guest,r);
    return r;
}
static int64_t do_rename(const char *from,const char *to) {
    if (game_path(from) || game_path(to)) return -EROFS;
    char a[1024],b[1024];
    int e=translate(from,a,sizeof(a));
    if (!e) e=translate(to,b,sizeof(b));
    if (e) return -e;
#ifdef _WIN32
    /* POSIX rename replaces an existing target; the CRT's fails. */
    int r=MoveFileExA(a,b,MOVEFILE_REPLACE_EXISTING) ? 0 : -compat_errno_from_win32(GetLastError());
#else
    int r=rename(a,b) ? -errno : 0;
#endif
    if (save_trace() && (save_path(from) || save_path(to))) printf("Save trace: rename(%s, %s) -> %d\n",from,to,r);
    return r;
}
static int64_t do_ftruncate(int fd,int64_t length) {
    int h=host_fd_written(fd);
    if (h<0) return -EBADF;
#ifdef _WIN32
    return _chsize_s(h,length) ? -errno : 0;
#else
    return ftruncate(h,length) ? -errno : 0;
#endif
}
static int64_t do_truncate(const char *guest,int64_t length) {
    if (game_path(guest)) return -EROFS;
    char path[1024];
    int e=translate(guest,path,sizeof(path));
    if (e) return -e;
    if (save_path(guest)) current_copy(path,sizeof(path),1);
    if (save_trace() && save_path(guest)) printf("Save trace: truncate(%s, %lld)\n",guest,(long long)length);
#ifdef _WIN32
    int h=open(path,O_RDWR|O_BINARY);
    if (h<0) return -errno;
    int r=_chsize_s(h,length) ? -errno : 0;
    close(h);
    return r;
#else
    return truncate(path,length) ? -errno : 0;
#endif
}
static int64_t do_fsync(int fd) { int h=host_fd(fd); if (h<0) return -EBADF; return fsync(h) ? -errno : 0; }
static int64_t do_access(const char *guest,int mode) {
    char path[1024];
    int from_mod;
    int e=translate_mod(guest,path,sizeof(path),&from_mod);
    if (e) return -e;
#ifdef B4S_ANDROID
    if (pkg_node(guest)) return (mode&2) ? -EROFS : 0;
#endif
#ifdef B4S_DEDUP
    if (dedup_node(guest,from_mod)) { b4s_dedup_delay(); return (mode&2) ? -EROFS : 0; }
#else
    (void)from_mod;
#endif
    if (save_path(guest)) current_copy(path,sizeof(path),0);
#ifdef _WIN32
    int r=access(path,mode&6) ? -errno : 0; /* X_OK is invalid for the CRT */
#else
    int r=access(path,mode&7) ? -errno : 0;
    if (r==-ENOENT && !save_path(guest) && fix_case(path)) r=access(path,mode&7) ? -errno : 0;
#endif
    HostStat s;
    if (r==-ENOENT && !(mode&2) && !stat_missing_movie(guest,&s)) r=0; /* B4S: B4S_MOVIE_MISSING */
#ifdef B4S_DEDUP
    if (r==-ENOENT) dedup_folder_note(guest,"access"); /* B4S, 2026-12-09: B4S_DEDUP_LOG */
#endif
    return r;
}

/* Convention adapters: sceKernel* -> Orbis error codes, POSIX -> -1 + errno. */
static int64_t sce(int64_t r) { return r<0 ? ERR(runtime_guest_errno((int)-r)) : r; }
static int64_t posix(int64_t r) { if (r<0) { *runtime_errno()=runtime_guest_errno((int)-r); return -1; } return r; }
#define PAIR(name,params,args) \
    static ABI int64_t sce_##name params { return sce(do_##name args); } \
    static ABI int64_t posix_##name params { return posix(do_##name args); }
PAIR(open,(const char *p,int f,int m),(p,f,m))
PAIR(close,(int fd),(fd))
PAIR(read,(int fd,void *b,uint64_t n),(fd,b,n))
PAIR(pread,(int fd,void *b,uint64_t n,int64_t o),(fd,b,n,o))
PAIR(write,(int fd,const void *b,uint64_t n),(fd,b,n))
PAIR(pwrite,(int fd,const void *b,uint64_t n,int64_t o),(fd,b,n,o))
PAIR(lseek,(int fd,int64_t o,int w),(fd,o,w))
PAIR(fstat,(int fd,GuestStat *s),(fd,s))
PAIR(stat,(const char *p,GuestStat *s),(p,s))
PAIR(getdents,(int fd,char *b,uint64_t n,int64_t *base),(fd,b,n,base))
PAIR(rename,(const char *a,const char *b),(a,b))
PAIR(ftruncate,(int fd,int64_t l),(fd,l))
PAIR(truncate,(const char *p,int64_t l),(p,l))
PAIR(fsync,(int fd),(fd))
static ABI int64_t posix_access(const char *p,int m) { return posix(do_access(p,m)); }
static ABI int64_t sce_mkdir(const char *p,int m) { return sce(path_op(p,0,m)); }
static ABI int64_t posix_mkdir(const char *p,int m) { return posix(path_op(p,0,m)); }
static ABI int64_t sce_rmdir(const char *p) { return sce(path_op(p,1,0)); }
static ABI int64_t posix_rmdir(const char *p) { return posix(path_op(p,1,0)); }
static ABI int64_t sce_unlink(const char *p) { return sce(path_op(p,2,0)); }
static ABI int64_t posix_unlink(const char *p) { return posix(path_op(p,2,0)); }
/* Engine: sceKernelGetdents is getdirentries without the base pointer. */
static ABI int64_t sce_getdents_nobase(int fd,char *b,uint64_t n) { int64_t base=0; return sce(do_getdents(fd,b,n,&base)); }
static ABI int32_t sce_check_reachability(const char *p) {
    GuestStat s; return (int32_t)sce(do_stat(p,&s));
}

static const RuntimeExport exports[]={
    {"sceKernelOpen",sce_open}, {"open",posix_open}, {"_open",posix_open},
    {"sceKernelClose",sce_close}, {"close",posix_close}, {"_close",posix_close},
    {"sceKernelRead",sce_read}, {"read",posix_read}, {"_read",posix_read},
    {"sceKernelPread",sce_pread}, {"pread",posix_pread},
    {"sceKernelWrite",sce_write}, {"write",posix_write}, {"_write",posix_write},
    {"sceKernelPwrite",sce_pwrite}, {"pwrite",posix_pwrite},
    {"sceKernelLseek",sce_lseek}, {"lseek",posix_lseek},
    {"sceKernelFstat",sce_fstat}, {"fstat",posix_fstat},
    {"sceKernelStat",sce_stat}, {"stat",posix_stat},
    {"sceKernelGetdirentries",sce_getdents}, {"getdirentries",posix_getdents},
    {"sceKernelGetdents",sce_getdents_nobase},
    {"sceKernelRename",sce_rename}, {"rename",posix_rename},
    {"sceKernelFtruncate",sce_ftruncate}, {"ftruncate",posix_ftruncate},
    {"sceKernelTruncate",sce_truncate}, {"truncate",posix_truncate},
    {"sceKernelFsync",sce_fsync}, {"fsync",posix_fsync},
    {"access",posix_access}, {"sceKernelCheckReachability",sce_check_reachability},
    {"sceKernelMkdir",sce_mkdir}, {"mkdir",posix_mkdir},
    {"sceKernelRmdir",sce_rmdir}, {"rmdir",posix_rmdir},
    {"sceKernelUnlink",sce_unlink}, {"unlink",posix_unlink},
};
uintptr_t runtime_file_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
/* Host-side helpers for other modules (e.g. SaveData, Fios). */
int64_t runtime_file_open(const char *p,int f,int m) { return do_open(p,f,m); }
int64_t runtime_file_close(int fd) { return do_close(fd); }
int64_t runtime_file_read(int fd,void *b,uint64_t n) { return do_read(fd,b,n); }
int64_t runtime_file_pread(int fd,void *b,uint64_t n,int64_t o) { return do_pread(fd,b,n,o); }
int64_t runtime_file_write(int fd,const void *b,uint64_t n) { return do_write(fd,b,n); }
int64_t runtime_file_lseek(int fd,int64_t o,int w) { return do_lseek(fd,o,w); }
int64_t runtime_file_stat(const char *p,void *s) { return do_stat(p,s); }
int64_t runtime_file_fstat(int fd,void *s) { return do_fstat(fd,s); }
int64_t runtime_file_getdents(int fd,char *b,uint64_t n,int64_t *base) { return do_getdents(fd,b,n,base); }
int runtime_file_translate(const char *guest,char *out,size_t size) {
    int from_mod;
    const int r=translate_mod(guest,out,size,&from_mod);
#ifdef B4S_DEDUP
    /* B4S, 2026-12-09: the readers of host paths (the movie players) do not see files of the index: logged. */
    if (!r && dedup_node(guest,from_mod)) b4s_dedup_host_path(guest);
#endif
    return r;
}
void runtime_file_report(void) {
    printf("Runtime: files opened=%zu, reads=%zu (%llu bytes), writes=%zu, not found=%zu\n",
           opens,reads,(unsigned long long)bytes_read,writes,missing);
    if (movies_missing) printf("Runtime: %zu opens of missing movies served an empty file (B4S_MOVIE_MISSING=skip)\n",movies_missing);
    /* B4S, 2026-12-11: reads of a .pkg or deduplicated file that asked for more than the file had left, and buffers
     * writable for fewer bytes than the read gave (any file; each a short read or EFAULT instead of a crash) */
    if (past_end_total || short_buffers)
        printf("Runtime: %llu reads asked for more bytes than the file had left (filled with what it had); %llu buffers "
               "ended before the file's bytes (short reads)\n",(unsigned long long)past_end_total,
               (unsigned long long)short_buffers);
#ifdef B4S_DEDUP
    b4s_dedup_report();
#endif
#ifdef B4S_ANDROID
    b4s_pkgfs_report();
#endif
}

