// SPDX-License-Identifier: MIT
// Explicit temporary bring-up policy for an unavailable watchdog backend.
// Runs after writable scratch Data mounts, before the unchanged launchd exec.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/sysproto.h>
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <pexpert/pexpert.h>
#include <arm/cpu_capabilities.h>   // the comm page address of multiuser_config
#include <pexpert/device_tree.h>

static const char policy_head[] =
 "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
 "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
 "<plist version=\"1.0\"><dict>";
static const char policy_watchdogd[]="<key>com.apple.watchdogd</key><true/>";
// Bring-up isolation: hardware stacks show identityservicesd, contextstored and locationd in a
// cycle of synchronous XPC waits. A disabled job makes its Mach service lookups fail instead of hang.
// sheng-disable-jobs=<label>[,<label>...] (restricted label characters, bounded length).
static const char policy_tail[]="</dict></plist>\n";
// sheng-lite=1: jobs that only reach for the network, iCloud or the photo library and have nothing to do on this tablet (no radios, no accounts),
// all of which start at the first boot of a fresh Data and compete with SpringBoard for the CPU and for memory. The first three are the
// cycle of synchronous XPC waits the isolation work found. Labels are the ones in the target's own LaunchDaemons.
static const char lite_jobs[]=
 "com.apple.identityservicesd,com.apple.locationd,com.apple.CommCenter,"
 "com.apple.photoanalysisd,com.apple.mediaanalysisd,com.apple.mediastream.mstreamd,com.apple.icloud.searchpartyd,"
 "com.apple.findmy.findmybeaconingd,com.apple.familycircled,com.apple.financed,com.apple.softwareupdateservicesd,"
 "com.apple.ndoagent,com.apple.biomesyncd,com.apple.email.maild,com.apple.amsengagementd,com.apple.adid,com.apple.eyereliefd,"
 // Crash or respawn loops seen on hardware (int-176): fairplayd is KeepAlive and exits at once (22 launches in 6 minutes), passd crashes,
 // (it is fairplayd.H2 on the iPhone17,2 system, fairplayd.A2 on the iPad; while launchd holds its port, lockdownd waits for it in create_cesm_context,
 // never posts com.apple.mobile.lockdown, and configd never describes the USB device: gpu42-16kaud123)
 // obliteration is a data-wipe daemon with nothing to do here. iconservicesagent also dies in CI::GLContext::init, but disabling it leaves
 // the icons missing (seen on hardware), so the usual lite policy keeps it enabled. coreduetd keeps one thread above 50 % of a core for the whole boot
 // (the kernel's "burning CPU" report in i480 to i556), holding a big core and the P domain at its top clock.
 "com.apple.fairplayd.H2,com.apple.passd,com.apple.mobile.obliteration,com.apple.coreduetd,"
 // Advice and statistics services with nothing to advise on here (untagged-3f2bd680: PerfPowerServices alone held 1.8 of 7 CPUs while it
 // wrote its power database, BackgroundShortcutRunner 0.3 to 0.5 all boot, duetexpertd 0.17 in Safari). Temporarily disabled to measure.
 "com.apple.PerfPowerServices,com.apple.PerfPowerServicesExtended,com.apple.perfpowermetricd,com.apple.siriinferenced,"
 // Not siriactionsd: the Control Center buttons of Clock, Calculator, Code Scanner and the launcher ask it to pack their action, and their
 // extensions abort without it ("Can't create CHSIntentReference", gpu42-16kaud17w).
 "com.apple.siriknowledged,com.apple.duetexpertd,com.apple.modelcatalogd,"
 // No camera driver. The D94 kernel has no PE_builtin_boot_args hook, so the builtin sheng-disable-jobs below never applied:
 // gpu42-16kaud's cpu-top rows show cameracaptured at 80-100 % of a core (peak 194 %) from 20 s to 226 s, including while the
 // keyboard froze (all CPUs 330-500 % busy).
 "com.apple.cameracaptured";
// The board's always-on switches (pexpert/gen/bootargs.c reads them after the command line, which wins), so the boot loader's line,
// at most 1000 bytes, carries only what changes between images: the staged system apps' view over /Applications (their icons), the
// data-protection class kept on the unencrypted Data volume (PosterBoard's wallpaper store), and the camera daemon off (no camera:
// it held a GPU client and wrote denied trace files every 5 s). The scheduler hygiene checks of a development kernel trace instead
// of panicking, as a shipping (release) kernel has none: an interrupts-off window of 786 us in a work queue thread's priority change
// panicked the board (untagged-203fd45bf).
char PE_builtin_boot_args[]="owner-staged-apps=1 owner-dataprotect=1 sheng-disable-jobs=com.apple.cameracaptured sched_preemption_disable_debug_mode=1 interrupt-masked-debug-mode=1";
static char policy[2048],jobs[200];
volatile int sheng_watchdog_policy_status=-1;

// sheng-setup=1 or sheng-data-reset=2 (the install entry's "show Hello" choice): remove Setup's completion flags once, so this boot shows the Hello page.
// iPadOS writes them again when Setup finishes, so later boots do not show it. Absent files are fine.
static int sheng_boot_setup_reset(proc_t p,uint64_t scratch) {
 static const char *const files[]={
  "/private/var/mobile/Library/Preferences/com.apple.purplebuddy.plist",
  "/private/var/mobile/Library/Preferences/com.apple.purplebuddy.notbackedup.plist"};
 for(unsigned i=0;i<sizeof(files)/sizeof(files[0]);++i) {
  int32_t result=0;
  int error=copyout(files[i],scratch,strlen(files[i])+1);
  if(error)return error;
  struct unlink_args rm={.path=scratch};
  error=unlink(p,&rm,&result);
  if(error && error!=ENOENT)return error;
 }
 return 0;
}

// amethyst-skip-setup (default 1): Setup's completion preferences written before launchd, on every boot, so a RAM-only boot (fresh Data each time,
// sheng-data-persist=0) goes to the lock screen instead of the Hello page. The values are UniXNU scripts/seed-data-skip-setup.py's (the
// sheng port's seed tool, which needs macOS to edit the image); here the kernel writes them as XML plists owned by mobile, mode 0600.
// The purplebuddy pair is rewritten each boot; the others are created only when absent, keeping anything the seed already has.
#define SKIP_PLIST_HEAD "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" " \
 "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\"><dict>"
#define SKIP_PLIST_TAIL "</dict></plist>\n"
static const struct {const char *path; const char *body; int replace;} skip_setup_files[]={
 {"/private/var/mobile/Library/Preferences/com.apple.purplebuddy.plist",
  SKIP_PLIST_HEAD "<key>SetupDone</key><true/><key>SetupFinishedAllSteps</key><true/><key>SetupVersion</key><integer>11</integer>"
  "<key>daemonizeNeedsToRun</key><false/>" SKIP_PLIST_TAIL,1},
 {"/private/var/mobile/Library/Preferences/com.apple.purplebuddy.notbackedup.plist",
  SKIP_PLIST_HEAD "<key>ShouldRunDiagnosticsMiniBuddy</key><false/><key>ShouldRunHSA2MiniBuddy</key><false/>"
  "<key>ShouldRunKeychainSyncMiniBuddy</key><false/><key>ShouldRunMesaMiniBuddy</key><false/><key>ShouldRunPaymentMiniBuddy</key><false/>"
  "<key>ShouldRunStandardMiniBuddy</key><false/><key>SilentICDPUpgrade</key><false/>" SKIP_PLIST_TAIL,1},
 {"/private/var/mobile/Library/Preferences/com.apple.migration.plist",
  SKIP_PLIST_HEAD "<key>LastSystemVersion</key><string>24A446</string><key>DMUserDataDisposition</key><dict>"
  "<key>SyntheticDidUpgrade</key><false/><key>buildVersion</key><string>24A446</string></dict>" SKIP_PLIST_TAIL,0},
 {"/private/var/mobile/Library/Preferences/com.apple.managedconfiguration.notbackedup.plist",
  SKIP_PLIST_HEAD "<key>LockdownActivationIndicatesCloudConfigurationAvailable</key><false/>" SKIP_PLIST_TAIL,0},
 {"/private/var/mobile/Library/Preferences/com.apple.springboard.plist",
  SKIP_PLIST_HEAD "<key>BKNoWatchdogs</key><true/><key>FBLaunchWatchdogExceptions</key><dict><key>com.apple.purplebuddy</key>"
  "<real>100</real></dict><key>MCForceShowCloudConfigurationUI</key><false/>" SKIP_PLIST_TAIL,0},
};
volatile int amethyst_skip_setup_status=-1;   // -1 off, 0 written, else the first error; amethyst_skip_setup_written counts files
volatile int amethyst_skip_setup_written;

static int skip_setup_mkdir(proc_t p,uint64_t scratch,const char *path,int owner) {
 int32_t result=0;
 int error=copyout(path,scratch,strlen(path)+1);
 if(error)return error;
 struct mkdir_args md={.path=scratch,.mode=0755};
 error=mkdir(p,&md,&result);
 if(error==EEXIST)return 0;
 if(error)return error;
 struct chown_args ch={.path=scratch,.uid=owner,.gid=owner};
 return chown(p,&ch,&result);
}
static int skip_setup_write(proc_t p,uint64_t scratch,const char *path,const char *body,int replace,int owned) {
 int32_t result=0;int fd=-1;
 int error=copyout(path,scratch,strlen(path)+1);
 if(error)return error;
 struct open_args op={.path=scratch,.flags=O_WRONLY|O_CREAT|O_NOFOLLOW|(replace?O_TRUNC:O_EXCL),.mode=0600};
 error=open(p,&op,&result);
 if(error==EEXIST && !replace)return 0;
 if(error)return error;
 fd=result;
 for(size_t sent=0,total=strlen(body);sent<total;) {
  size_t piece=total-sent<0x1f0?total-sent:0x1f0;
  if((error=copyout(body+sent,scratch+0x200,piece)))goto done;
  struct write_args wr={.fd=fd,.cbuf=scratch+0x200,.nbyte=piece};
  user_ssize_t written=0;
  if((error=write(p,&wr,&written)))goto done;
  if(written!=(user_ssize_t)piece){error=EIO;goto done;}
  sent+=piece;
 }
 {struct fchown_args owner={.fd=fd,.uid=owned,.gid=owned};if((error=fchown(p,&owner,&result)))goto done;}
 {struct fchmod_args mode={.fd=fd,.mode=0600};if((error=fchmod(p,&mode,&result)))goto done;}
 {struct fsync_args sync={.fd=fd};error=fsync(p,&sync,&result);}
 if(!error)amethyst_skip_setup_written=amethyst_skip_setup_written+1;
 done:
 {struct close_args cl={.fd=fd};int e=sys_close(p,&cl,&result);if(!error)error=e;}
 return error;
}
static int amethyst_skip_setup(proc_t p,uint64_t scratch) {
 int error=skip_setup_mkdir(p,scratch,"/private/var/mobile/Library",501);
 if(!error)error=skip_setup_mkdir(p,scratch,"/private/var/mobile/Library/Preferences",501);
 for(unsigned i=0;!error && i<sizeof(skip_setup_files)/sizeof(skip_setup_files[0]);++i)
  error=skip_setup_write(p,scratch,skip_setup_files[i].path,skip_setup_files[i].body,skip_setup_files[i].replace,501);
 amethyst_skip_setup_status=error;
 printf("amethyst skip-setup: %d (%d files written)\n",error,amethyst_skip_setup_written);
 return error;
}

// Passcode mode only (/chosen amethyst-keybag=1): the user session usermanagerd keeps for user 501. It makes one itself only on a device with
// /filesystems e-apfs, a property this board must not have: with it usermanagerd also binds, unmounts and deletes user volumes, and mount looks
// for volumes that are not here. Without a session usermanagerd has no place for the public passcode data (keyboard type, code length), and the
// lock screen shows the full keyboard for every code ("getUserSessionKeybagData: could not find the requested session", kaud154).
// The file is usermanagerd's own format: NUMENT entries in BLOB, itself a plist array (scripts/test-user-session.py decodes it). The entry needs
// the ID, group, libinfo home and short name: the daemon copies them without a check. Written once; the daemon rewrites it afterwards.
#define USER_SESSION_DIR "/private/var/keybags"
#define USER_SESSION_FILE USER_SESSION_DIR "/usersession.kb"
#define USER_SESSION_UID 501
static const char user_session_body[]=SKIP_PLIST_HEAD "<key>NUMENT</key><integer>1</integer><key>DEVICECONFIG</key><integer>0</integer>"
 "<key>BOOTEDUSER</key><integer>501</integer><key>BLOB</key><data>"
  "PD94bWwgdmVyc2lvbj0iMS4wIiBlbmNvZGluZz0iVVRGLTgiPz4KPCFET0NUWVBFIHBsaXN0IFBVQkxJQyAiLS8vQXBwbGUvL0RURCBQTElTVCAxLjAvL0VO"
  "IiAiaHR0cDovL3d3dy5hcHBsZS5jb20vRFREcy9Qcm9wZXJ0eUxpc3QtMS4wLmR0ZCI+CjxwbGlzdCB2ZXJzaW9uPSIxLjAiPjxhcnJheT48ZGljdD48a2V5"
  "Pk1LQlVzZXJTZXNzaW9uSUQ8L2tleT48aW50ZWdlcj41MDE8L2ludGVnZXI+PGtleT5NS0JVc2VyU2Vzc2lvbkdyb3VwSUQ8L2tleT48aW50ZWdlcj41MDE8"
  "L2ludGVnZXI+PGtleT5NS0JVc2VyU2Vzc2lvbk5hbWU8L2tleT48c3RyaW5nPm1vYmlsZTwvc3RyaW5nPjxrZXk+TUtCVXNlclNlc3Npb25TaG9ydE5hbWU8"
  "L2tleT48c3RyaW5nPm1vYmlsZTwvc3RyaW5nPjxrZXk+TUtCVXNlclNlc3Npb25Ib21lRGlyPC9rZXk+PHN0cmluZz4vcHJpdmF0ZS92YXIvbW9iaWxlPC9z"
  "dHJpbmc+PGtleT5NS0JVc2VyU2Vzc2lvbkxpYmluZm9Ib21lRGlyPC9rZXk+PHN0cmluZz4vdmFyL21vYmlsZTwvc3RyaW5nPjxrZXk+TUtCVXNlclNlc3Np"
  "b25Gb3JlZ3JvdW5kPC9rZXk+PHRydWUvPjxrZXk+TUtCVXNlclNlc3Npb25pc1ByaW1hcnk8L2tleT48dHJ1ZS8+PC9kaWN0PjwvYXJyYXk+PC9wbGlzdD4K"
 "</data>" SKIP_PLIST_TAIL;
// usermanagerd's list of personas. The daemon aborts without this file once it loads its sessions; a list without users is its own "first creation"
// case and leaves things as they are (no persona on this phone).
#define USER_PERSONA_FILE USER_SESSION_DIR "/persona.kb"
static const char user_persona_body[]=SKIP_PLIST_HEAD "<key>UsePersonaManifestVersion</key><integer>1</integer>"
 "<key>UsePersonaGenerationID</key><integer>1</integer><key>UserPersonaDictionary</key><dict/>" SKIP_PLIST_TAIL;
extern volatile uint32_t amethyst_user_sessions;   // kern_mib.c (native-d94-user-sessions.patch)
extern int native_aks_keybag_enabled(void);
extern void commpage_update_multiuser_config(uint32_t);
volatile int amethyst_user_session_status=-1;   // -1 off, 0 file there, else the first error; us= in the [keystore] row
// What UserManagement's currentUser reads; usermanagerd can change it.
uint32_t amethyst_multiuser_config(void) {return *(volatile uint32_t *)(_COMM_PAGE_MULTIUSER_CONFIG+_COMM_PAGE_RW_OFFSET);}
static void amethyst_user_session(proc_t p,uint64_t scratch) {
 if(native_aks_keybag_enabled()<=0)return;
 // The user in front, without the multi-user bit: UserManagement takes an ID of 500 or less as "no user".
 commpage_update_multiuser_config(USER_SESSION_UID);
 // usermanagerd's own log: a fresh Data has no such folder, and the daemon does not make it.
 (void)skip_setup_mkdir(p,scratch,"/private/var/logs",0);
 int error=skip_setup_mkdir(p,scratch,USER_SESSION_DIR,0);
 if(!error)error=skip_setup_write(p,scratch,USER_SESSION_FILE,user_session_body,0,0);
 if(!error)error=skip_setup_write(p,scratch,USER_PERSONA_FILE,user_persona_body,0,0);
 amethyst_user_session_status=error;
 // Only with both files there may the daemon load them: until now it skipped its sessions, because this phone's storage is called temporary.
 if(!error)amethyst_user_sessions=1;
}

// Mobile data for iOS (/chosen amethyst-cellnet, modem/cell/AmethystCellNet.cpp): configd sets up an interface it has not seen before only on a
// first boot, or with its own setting ConfigureNewInterfaces (Apple's InterfaceNamer, what `scutil --configure-new-interfaces 1` stores). Without it
// en8 got its link but no service, so nobody asked it for an address (kernel m9). Written once, before configd starts; en0 keeps its service.
extern uint32_t amethyst_cellnet_limit(void) __attribute__((weak_import));
static void amethyst_new_interfaces(proc_t p,uint64_t scratch) {
 if(!amethyst_cellnet_limit || !amethyst_cellnet_limit())return;
 int error=skip_setup_mkdir(p,scratch,"/private/var/preferences",0);
 if(!error)error=skip_setup_mkdir(p,scratch,"/private/var/preferences/SystemConfiguration",0);
 if(!error)error=skip_setup_write(p,scratch,"/private/var/preferences/SystemConfiguration/com.apple.InterfaceNamer.control.plist",
  SKIP_PLIST_HEAD "<key>ConfigureNewInterfaces</key><true/>" SKIP_PLIST_TAIL,0,0);
 printf("amethyst cellnet: new interfaces setting %d\n",error);
}

// One comma-separated label at *c into the policy as a disabled key; advances *c past it.
static int append_job(const char **cursor) {
 const char *c=*cursor,*e=c;while(*e && *e!=',')++e;
 if(e>c) {
  if(strlcat(policy,"<key>",sizeof(policy))>=sizeof(policy))return EINVAL;
  size_t at=strlen(policy);if(at+(size_t)(e-c)+1>=sizeof(policy))return EINVAL;
  memcpy(policy+at,c,(size_t)(e-c));policy[at+(size_t)(e-c)]=0;
  if(strlcat(policy,"</key><true/>",sizeof(policy))>=sizeof(policy))return EINVAL;
 }
 *cursor=*e?e+1:e;return 0;
}

// amethyst /chosen switches (u32, set with scripts/adt-chosen-u32.py): amethyst-auth-jobs=1 leaves the Apple ID/iCloud jobs
// enabled (identityservicesd, familycircled, amsengagementd, adid) so Settings and the account daemons can reach the network;
// amethyst-fairplay-jobs=1 leaves fairplayd.H2 enabled. Off by default: a missing, zero or wrong-sized property changes nothing,
// so the shipped sheng-lite policy stays byte-identical. read_chosen_u32 returns 0 when absent/invalid.
static int read_chosen_u32(const char *name) {
 DTEntry chosen=NULL;const void *value=NULL;unsigned size=0;uint32_t u=0;
 if(SecureDTLookupEntry(NULL,"/chosen",&chosen)==kSuccess &&
    SecureDTGetProperty(chosen,name,&value,&size)==kSuccess && value!=NULL && size==sizeof(uint32_t)) {
  memcpy(&u,value,sizeof(u));
 }
 return (int)u;
}
// The labels amethyst-auth-jobs=1 drops from lite_jobs (the Apple ID / iCloud account daemons).
static int is_auth_job(const char *c,size_t n) {
 static const char *const names[]={"com.apple.identityservicesd","com.apple.familycircled","com.apple.amsengagementd","com.apple.adid"};
 for(unsigned i=0;i<sizeof(names)/sizeof(names[0]);++i)
  if(strlen(names[i])==n && memcmp(names[i],c,n)==0)return 1;
 return 0;
}
// The one label amethyst-fairplay-jobs=1 drops (fairplayd.H2; the A2 it is on the iPad is not in lite_jobs).
static int is_fairplay_job(const char *c,size_t n) {
 static const char name[]="com.apple.fairplayd.H2";
 return strlen(name)==n && memcmp(name,c,n)==0;
}
// append_job for the lite list, skipping the labels the /chosen switches leave enabled.
static int append_lite_job(const char **cursor,int omit_auth,int omit_fairplay) {
 const char *c=*cursor,*e=c;while(*e && *e!=',')++e;
 size_t n=(size_t)(e-c);
 if(n && ((omit_auth && is_auth_job(c,n)) || (omit_fairplay && is_fairplay_job(c,n)))) {
  *cursor=*e?e+1:e;return 0;
 }
 return append_job(cursor);
}

int sheng_boot_watchdog_policy(void *process, uint64_t scratch) {
 proc_t p=process;
 int enabled=0,error=0,fd=-1;int32_t result=0;
 PE_parse_boot_argn("sheng-disable-watchdogd",&enabled,sizeof(enabled));
 if(!PE_parse_boot_argn("sheng-disable-jobs",jobs,sizeof(jobs)))jobs[0]=0;jobs[sizeof(jobs)-1]=0;
 int lite=0;PE_parse_boot_argn("sheng-lite",&lite,sizeof(lite));if(lite!=1 && lite!=2)lite=0;
 if(enabled!=1)enabled=0;
 for(const char *c=jobs;*c;++c)if(!((*c>='a'&&*c<='z')||(*c>='A'&&*c<='Z')||(*c>='0'&&*c<='9')||*c=='.'||*c=='-'||*c==','))return EINVAL;
 int setup=0,reset=0;
 PE_parse_boot_argn("sheng-setup",&setup,sizeof(setup));
 PE_parse_boot_argn("sheng-data-reset",&reset,sizeof(reset));   // 2 = erase Data and show the Hello page; 1 = erase Data, Setup stays skipped
 if(reset==2)setup=1;
 if(setup==1 && (error=sheng_boot_setup_reset(p,scratch))) {
  sheng_watchdog_policy_status=error;
  printf("sheng setup flags reset failed: %d\n",error);
  return error;
 }
 if(setup==1)printf("sheng setup flags reset: Hello page on this boot\n");
 // Not fatal: a failure leaves the Hello page and the launch policy below still applies.
 // On by default (boot arguments are at the 1023-byte limit); amethyst-skip-setup=0 shows the Hello page.
 int skip=1;PE_parse_boot_argn("amethyst-skip-setup",&skip,sizeof(skip));
 if(skip==1 && setup!=1)(void)amethyst_skip_setup(p,scratch);
 amethyst_user_session(p,scratch);   // not fatal either: without it every passcode gets the full keyboard
 amethyst_new_interfaces(p,scratch);   // nor this: without it only mobile data is missing
 if(!enabled && !jobs[0] && !lite)return 0;
 policy[0]=0;strlcat(policy,policy_head,sizeof(policy));
 if(enabled)strlcat(policy,policy_watchdogd,sizeof(policy));
 // amethyst /chosen switches: leave auth / fairplayd.H2 jobs enabled in the lite list when set, else the policy is unchanged.
 int omit_auth=read_chosen_u32("amethyst-auth-jobs")!=0;
 int omit_fairplay=read_chosen_u32("amethyst-fairplay-jobs")!=0;
 if(lite)for(const char *c=lite_jobs;*c;) {if((error=append_lite_job(&c,omit_auth,omit_fairplay)))return error;}
 if(lite==2) {
  const char *icon_agent="com.apple.iconservices.iconservicesagent";
  if((error=append_job(&icon_agent)))return error;
 }
 for(const char *c=jobs;*c;) {if((error=append_job(&c)))return error;}
 strlcat(policy,policy_tail,sizeof(policy));
 const char *directory="/private/var/db/com.apple.xpc.launchd";
 const char *path="/private/var/db/com.apple.xpc.launchd/disabled.plist";
 if((error=copyout(directory,scratch,strlen(directory)+1)))goto done;
 struct mkdir_args md={.path=scratch,.mode=0755};
 error=mkdir(p,&md,&result);
 if(error && error!=EEXIST)goto done;
 if((error=copyout(path,scratch,strlen(path)+1)))goto done;
 // With persistent Data the previous boot's file is there: this policy is rewritten in place on every boot (it must follow the
 // boot arguments). Symlinks are still refused (O_NOFOLLOW) and the fstat check below insists on a root-owned regular file.
 struct open_args op={.path=scratch,.flags=O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,.mode=0644};
 if((error=open(p,&op,&result)))goto done;
 fd=result;
 // The scratch page keeps the cache-mount environment slots at +0x400, so the policy (the lite list makes it longer than 0x200 bytes) goes
 // out in pieces through the 0x200 bytes at +0x200.
 for(size_t sent=0,total=strlen(policy);sent<total;) {
  size_t piece=total-sent<0x1f0?total-sent:0x1f0;
  if((error=copyout(policy+sent,scratch+0x200,piece)))goto done;
  struct write_args wr={.fd=fd,.cbuf=scratch+0x200,.nbyte=piece};
  user_ssize_t written=0;
  if((error=write(p,&wr,&written)))goto done;
  if(written!=(user_ssize_t)piece){error=EIO;goto done;}
  sent+=piece;
 }
 struct fchown_args owner={.fd=fd,.uid=0,.gid=0};
 if((error=fchown(p,&owner,&result)))goto done;
 struct fchmod_args mode={.fd=fd,.mode=0644};
 if((error=fchmod(p,&mode,&result)))goto done;
 struct fsync_args sync={.fd=fd};
 if((error=fsync(p,&sync,&result)))goto done;
 // Preserve the cache-mount environment slots at +0x400, +0x500, +0x600.
 struct fstat64_args sa={.fd=fd,.ub=scratch+0x800};struct stat64 st={0};
 if((error=sys_fstat64(p,&sa,&result)) || (error=copyin(sa.ub,&st,sizeof(st))))goto done;
 if(st.st_uid!=0 || st.st_gid!=0 || !S_ISREG(st.st_mode) || (st.st_mode&0777)!=0644 || st.st_size!=(off_t)(strlen(policy)))error=EINVAL;
 done:
 if(fd>=0){struct close_args cl={.fd=fd};int e=sys_close(p,&cl,&result);if(!error)error=e;}
 // A real empty migration marker selects the qualified modern override loader.
 if(!error) {
  const char *marker="/private/var/db/com.apple.xpc.launchd/disabled.migrated";
  error=copyout(marker,scratch,strlen(marker)+1);
  if(!error) {
   struct open_args mark={.path=scratch,.flags=O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,.mode=0644};
   error=open(p,&mark,&result);
   if(!error){struct close_args cl={.fd=result};error=sys_close(p,&cl,&result);}
   else if(error==EEXIST)error=0;
  }
 }
 sheng_watchdog_policy_status=error;
 if(lite==2 && !error)printf("sheng launch policy: disabled com.apple.iconservices.iconservicesagent\n");
 printf("sheng bring-up watchdogd launch policy: %d (hardware watchdog not implemented)\n",error);
 return error;
}
