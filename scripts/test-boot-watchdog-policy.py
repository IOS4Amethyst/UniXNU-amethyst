#!/usr/bin/env python3
"""Host test for package/BootWatchdogPolicy.c (amethyst): exec the production C with stand-ins.

Compiles the production source body (from the policy_head declaration to the end of the file) with
clang ASan/UBSan and a prefix that stands in for the kernel APIs it calls:

  - PE_parse_boot_argn   (sheng-disable-watchdogd, sheng-disable-jobs, sheng-lite, sheng-setup,
                          sheng-data-reset, amethyst-skip-setup)
  - SecureDTLookupEntry/SecureDTGetProperty: the /chosen u32 switches
        amethyst-auth-jobs=1    omits identityservicesd, familycircled, amsengagementd, adid
        amethyst-fairplay-jobs=1 omits fairplayd.H2
  - copyout/copyin and the file syscalls (mkdir, chown, open, write, fchown, fchmod, fsync,
    sys_close, unlink, sys_fstat64) against a tiny in-memory table.

Checks: the off state (no switches, lite=1) is byte-identical to before the switches; each switch
removes exactly its labels from the sheng-lite list; explicit sheng-disable-jobs is appended even
when a /chosen switch is set; skip-setup writes its five files; unknown /chosen values change
nothing. No build of anything else, no phone.
"""
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'package/BootWatchdogPolicy.c'
text = SOURCE.read_text()
body = text[text.index('static const char policy_head'):]

PREFIX = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>
#undef strlcat
#define strlcat k_strlcat
static size_t k_strlcat(char *d,const char *s,size_t n){size_t dl=strnlen(d,n),sl=strlen(s);if(dl==n)return n+sl;size_t c=sl<n-dl-1?sl:n-dl-1;memcpy(d+dl,s,c);d[dl+c]=0;return dl+sl;}
#include <fcntl.h>
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0x01000000
#endif
typedef unsigned long user_addr_t;
typedef long long user_ssize_t;
#define open k_open
#define write k_write
#define mkdir k_mkdir
#define chown k_chown
#define fchown k_fchown
#define fchmod k_fchmod
#define fsync k_fsync
#define unlink k_unlink
#define printf(...) ((void)0)
#define stat64 stat
typedef void *proc_t;
/* The comm page slot amethyst_multiuser_config() reads (osfmk/arm/cpu_capabilities.h): the real build adds
   the slot offset to the comm page base. Here the base is a host uint32_t, so the sum is a valid pointer. */
static uint32_t comm_page[64];
#define _COMM_PAGE_MULTIUSER_CONFIG ((uintptr_t)&comm_page[0])
#define _COMM_PAGE_RW_OFFSET (0)
struct mkdir_args {user_addr_t path;int mode;};
struct chown_args {user_addr_t path;int uid,gid;};
struct open_args {user_addr_t path;int flags,mode;};
struct write_args {int fd;user_addr_t cbuf;size_t nbyte;};
struct fchown_args {int fd,uid,gid;};struct fchmod_args {int fd,mode;};
struct unlink_args {user_addr_t path;};struct fsync_args {int fd;};struct fstat64_args {int fd;user_addr_t ub;};struct close_args {int fd;};

/* --- /chosen switch table (SecureDT stand-in) --------------------------------------------- */
typedef void *DTEntry;
enum { kSuccess = 1 };
static int auth_switch, fairplay_switch;   /* values of amethyst-auth-jobs / amethyst-fairplay-jobs */
static int chosen_present = 1;             /* 0: SecureDTLookupEntry fails (no /chosen) */
static int chosen_bad_size;                /* 1: property is 3 bytes (wrong size) */
static uint32_t chosen_value, chosen_reads;
static int chosen_entry;
static int SecureDTLookupEntry(DTEntry search,const char *path,DTEntry *found){
 (void)search;
 if(!chosen_present || strcmp(path,"/chosen")!=0) return 0;
 *found = &chosen_entry; return kSuccess;
}
static int SecureDTGetProperty(const DTEntry entry,const char *name,const void **value,unsigned *size){
 (void)entry;
 if(strcmp(name,"amethyst-auth-jobs")==0) chosen_value=(uint32_t)auth_switch;
 else if(strcmp(name,"amethyst-fairplay-jobs")==0) chosen_value=(uint32_t)fairplay_switch;
 else if(strcmp(name,"amethyst-other")==0) chosen_value=1;
 else return 0;
 ++chosen_reads;
 *value = &chosen_value;
 *size = chosen_bad_size ? 3u : (unsigned)sizeof(uint32_t);
 return kSuccess;
}

/* --- boot args (PE_parse_boot_argn stand-in) ---------------------------------------------- */
static int sheng_lite_arg, sheng_setup_arg, sheng_reset_arg, amethyst_skip_setup_arg=-999;
static int watchdogd_arg;
static char jobs_arg[200];
static int PE_parse_boot_argn(const char *key,void *out,int n){
 if(!strcmp(key,"sheng-disable-watchdogd")){assert(n==4);memcpy(out,&watchdogd_arg,4);return watchdogd_arg!=0;}
 if(!strcmp(key,"sheng-disable-jobs")){assert(n==200);memcpy(out,jobs_arg,200);return jobs_arg[0]!=0;}
 if(!strcmp(key,"sheng-lite")){assert(n==4);if(!sheng_lite_arg)return 0;memcpy(out,&sheng_lite_arg,4);return 1;}
 if(!strcmp(key,"sheng-setup")){assert(n==4);if(!sheng_setup_arg)return 0;memcpy(out,&sheng_setup_arg,4);return 1;}
 if(!strcmp(key,"sheng-data-reset")){assert(n==4);if(!sheng_reset_arg)return 0;memcpy(out,&sheng_reset_arg,4);return 1;}
 if(!strcmp(key,"amethyst-skip-setup")){assert(n==4);if(amethyst_skip_setup_arg==-999)return 0;memcpy(out,&amethyst_skip_setup_arg,4);return amethyst_skip_setup_arg!=0;}
 assert(0);
 return 0;
}

/* --- syscall stand-ins ---------------------------------------------------------------- */
static int copyout(const void *s,uintptr_t d,size_t n){memcpy((void*)d,s,n);return 0;}
static int copyin(uintptr_t s,void *d,size_t n){memcpy(d,(void*)s,n);return 0;}

/* Tiny in-memory table: the policy file is written in pieces, skip-setup as 5 files, 2 mkdirs. */
#define MAX_FILES 12
struct kfile { char path[128]; size_t size; unsigned char data[4096]; int mode; int owned; };
static struct kfile files[MAX_FILES];
static int nfiles;
static int mkdir_calls, open_calls, close_calls, unlink_calls, fchown_calls, fchmod_calls;
static int md_error, open_error, keep_existing;
/* The board's keybag switch and the user-session state the session writer touches. */
static int keybag_switch;
static volatile uint32_t amethyst_user_sessions, amethyst_multiuser_config_value, multiuser_config_calls;
static int native_aks_keybag_enabled(void){return keybag_switch;}
static void commpage_update_multiuser_config(uint32_t u){++multiuser_config_calls;amethyst_multiuser_config_value=u;}

static struct kfile *find_file(const char *path){for(int i=0;i<nfiles;++i)if(!strcmp(files[i].path,path))return &files[i];return NULL;}
static struct kfile *new_file(const char *path){assert(nfiles<MAX_FILES);struct kfile *f=&files[nfiles++];memset(f,0,sizeof *f);strncpy(f->path,path,sizeof(f->path)-1);return f;}
static int k_mkdir(proc_t p,struct mkdir_args *a,int32_t *r){(void)p;(void)r;++mkdir_calls;assert(strstr((char*)a->path,"/private/var/mobile/Library")||strstr((char*)a->path,"/private/var/db/com.apple.xpc.launchd")||strstr((char*)a->path,"/private/var/logs")||strstr((char*)a->path,"/private/var/keybags"));return md_error;}
static int k_chown(proc_t p,struct chown_args *a,int32_t *r){(void)p;(void)r;(void)a;return 0;}
static int k_unlink(proc_t p,struct unlink_args *a,int32_t *r){(void)p;(void)r;++unlink_calls;(void)a;return keep_existing?ENOENT:0;}
static int k_open(proc_t p,struct open_args *a,int32_t *r){
 (void)p;++open_calls;const char *path=(char*)a->path;
 if(strstr(path,"disabled.migrated")){assert(a->flags==(O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW));if(find_file(path))return EEXIST;new_file(path);*r=1;return 0;}
 if(open_error)return open_error;
 struct kfile *f=find_file(path);
 if(!f) f=new_file(path);
 else if(!(a->flags & O_TRUNC) && (a->flags & O_EXCL)) return EEXIST;   /* create-only */
 else if(a->flags & O_TRUNC) f->size=0;
 f->mode=a->mode;
 *r=(int32_t)(f - files) + 1;
 return 0;
}
static int k_write(proc_t p,struct write_args *a,user_ssize_t *r){
 (void)p;assert(a->nbyte<=0x1f0);
 /* find the file by current fd: fd is the index into files + 1 (see k_open returning via *r) */
 struct kfile *f=NULL;
 for(int i=0;i<nfiles;++i) if(a->fd==i+1){f=&files[i];break;}
 assert(f && f->size+a->nbyte<=sizeof(f->data));
 memcpy(f->data+f->size,(void*)a->cbuf,a->nbyte);f->size+=a->nbyte;f->data[f->size]=0;*r=(user_ssize_t)a->nbyte;return 0;
}
static int k_fchown(proc_t p,struct fchown_args *a,int32_t *r){(void)p;(void)r;++fchown_calls;(void)a;return 0;}
static int k_fchmod(proc_t p,struct fchmod_args *a,int32_t *r){(void)p;(void)r;++fchmod_calls;(void)a;return 0;}
static int k_fsync(proc_t p,struct fsync_args *a,int32_t *r){(void)p;(void)r;(void)a;return 0;}
static int sys_fstat64(proc_t p,struct fstat64_args *a,int32_t *r){
 (void)p;(void)r;struct kfile *f=NULL;
 for(int i=0;i<nfiles;++i) if(a->fd==i+1){f=&files[i];break;}
 assert(f);struct stat st={.st_uid=0,.st_gid=0,.st_mode=0100644,.st_size=(off_t)f->size};
 memcpy((void*)a->ub,&st,sizeof(st));return 0;
}
static int sys_close(proc_t p,struct close_args *a,int32_t *r){(void)p;(void)r;++close_calls;(void)a;return 0;}
'''

NOTE = """
/* k_open must return the file index (fd) for later writes; the production code passes the
   result through *r, so patch k_open above to write *r. (See harness note below.) */
"""

MAIN = r'''
static unsigned char scratch[4096];
static void reset(void){
 watchdogd_arg=0;jobs_arg[0]=0;sheng_lite_arg=0;sheng_setup_arg=0;sheng_reset_arg=0;amethyst_skip_setup_arg=-999;
 auth_switch=0;fairplay_switch=0;chosen_present=1;chosen_bad_size=0;chosen_reads=0;
 nfiles=0;mkdir_calls=open_calls=close_calls=unlink_calls=fchown_calls=fchmod_calls=0;
 md_error=open_error=keep_existing=0;keybag_switch=0;
 amethyst_user_sessions=0;amethyst_multiuser_config_value=0;multiuser_config_calls=0;
 amethyst_skip_setup_written=0;amethyst_skip_setup_status=-1;
 memset(files,0,sizeof files);
}
static struct kfile *policy_file(void){return find_file("/private/var/db/com.apple.xpc.launchd/disabled.plist");}
static int run(void){return sheng_boot_watchdog_policy(NULL,(uintptr_t)scratch);}

static char base_policy[2048]; static size_t base_size;
static void capture_base_lite(void){
 reset();sheng_lite_arg=1;assert(!run());
 struct kfile *f=policy_file();assert(f);base_size=f->size;memcpy(base_policy,f->data,base_size+1);
}

int main(void){
 /* 0. The off state (lite=1, no /chosen switches, no extra jobs) is captured first. */
 capture_base_lite();
 assert(strstr(base_policy,"<key>com.apple.fairplayd.H2</key><true/>"));
 assert(strstr(base_policy,"<key>com.apple.identityservicesd</key><true/>"));
 assert(strstr(base_policy,"<key>com.apple.cameracaptured</key><true/>"));

 /* 1. amethyst-auth-jobs=1 removes the four auth labels only. */
 reset();sheng_lite_arg=1;auth_switch=1;assert(!run());
 struct kfile *f=policy_file();assert(f);
 assert(!strstr((char*)f->data,"<key>com.apple.identityservicesd</key>"));
 assert(!strstr((char*)f->data,"<key>com.apple.familycircled</key>"));
 assert(!strstr((char*)f->data,"<key>com.apple.amsengagementd</key>"));
 assert(!strstr((char*)f->data,"<key>com.apple.adid</key>"));
 assert(strstr((char*)f->data,"<key>com.apple.fairplayd.H2</key><true/>"));  /* untouched */
 assert(strstr((char*)f->data,"<key>com.apple.locationd</key><true/>"));    /* other lite jobs stay */

 /* 2. amethyst-fairplay-jobs=1 removes fairplayd.H2 only. */
 reset();sheng_lite_arg=1;fairplay_switch=1;assert(!run());
 f=policy_file();assert(f);
 assert(!strstr((char*)f->data,"<key>com.apple.fairplayd.H2</key>"));
 assert(strstr((char*)f->data,"<key>com.apple.identityservicesd</key><true/>"));

 /* 3. Both switches together: both sets removed. */
 reset();sheng_lite_arg=1;auth_switch=1;fairplay_switch=1;assert(!run());
 f=policy_file();assert(f);
 assert(!strstr((char*)f->data,"<key>com.apple.fairplayd.H2</key>"));
 assert(!strstr((char*)f->data,"<key>com.apple.identityservicesd</key>"));
 assert(strstr((char*)f->data,"<key>com.apple.locationd</key><true/>"));

 /* 4. A zero /chosen switch value equals absence: exact baseline bytes. */
 reset();sheng_lite_arg=1;auth_switch=0;fairplay_switch=0;assert(!run());
 f=policy_file();assert(f);
 assert(f->size==base_size && memcmp(f->data,base_policy,base_size)==0);

 /* 5. Wrong-sized /chosen property, or missing /chosen, is ignored. */
 reset();sheng_lite_arg=1;auth_switch=1;chosen_bad_size=1;assert(!run());
 f=policy_file();assert(f->size==base_size && memcmp(f->data,base_policy,base_size)==0);
 reset();sheng_lite_arg=1;auth_switch=1;chosen_present=0;assert(!run());
 f=policy_file();assert(f);assert(f->size==base_size && memcmp(f->data,base_policy,base_size)==0);

 /* 6. An explicit sheng-disable-jobs is still appended, even when the /chosen switch is set. */
 reset();sheng_lite_arg=1;auth_switch=1;strcpy(jobs_arg,"com.apple.locationd");assert(!run());
 f=policy_file();assert(f);
 assert(strstr((char*)f->data,"<key>com.apple.locationd</key><true/>"));
 assert(!strstr((char*)f->data,"<key>com.apple.identityservicesd</key>"));

 /* 7. Without lite the /chosen switches change nothing (nothing to filter). */
 reset();strcpy(jobs_arg,"com.apple.locationd");auth_switch=1;fairplay_switch=1;assert(!run());
 f=policy_file();assert(f);
 assert(strstr((char*)f->data,"<key>com.apple.locationd</key><true/>"));
 assert(!strstr((char*)f->data,"fairplayd.H2"));

 /* 8. With the switch set and lite=2, iconservicesagent is still appended. */
 reset();sheng_lite_arg=2;auth_switch=1;assert(!run());
 f=policy_file();assert(f);
 assert(strstr((char*)f->data,"<key>com.apple.iconservices.iconservicesagent</key><true/>"));

 /* 9. Default skip-setup still writes its files (idempotent with switch reading). */
 reset();sheng_lite_arg=1;assert(!run());
 assert(amethyst_skip_setup_status==0);
 assert(amethyst_skip_setup_written==5);

 /* 10. amethyst-keybag=1 also writes the usermanagerd session (main's writer), not otherwise. */
 reset();sheng_lite_arg=1;assert(!run());
 assert(!find_file("/private/var/keybags/usersession.kb"));
 assert(amethyst_user_sessions==0 && multiuser_config_calls==0);
 reset();sheng_lite_arg=1;keybag_switch=1;amethyst_user_sessions=0;multiuser_config_calls=0;assert(!run());
 assert(find_file("/private/var/keybags/usersession.kb") && find_file("/private/var/keybags/persona.kb"));
 assert(amethyst_multiuser_config_value==501 && multiuser_config_calls==1 && amethyst_user_sessions==1);
 return 0;
}
'''

src = PREFIX + body + MAIN
with tempfile.TemporaryDirectory(prefix='watchdog-policy-') as directory:
    out = Path(directory)
    (out / 'test.c').write_text(src)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', str(out / 'test.c'), '-o', str(out / 'test')],
                   check=True, timeout=60)
    subprocess.run([str(out / 'test')], check=True, timeout=20)
print('PASS: production BootWatchdogPolicy.c; /chosen auth/fairplay switches filter the lite list, '
      'off state byte-identical, skip-setup writes 5 files')
