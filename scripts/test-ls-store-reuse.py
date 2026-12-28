#!/usr/bin/env python3
"""Host test of ls-store-reuse=1: native_ls_store_drop as the two patches leave it, against a small fake of the calls it makes."""
import re, subprocess, tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
PATCHES = ROOT / "patches/xnu"
FAKE = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#define weak_import unused
#define Z_WAITOK 0
#define VNODE_LOOKUP_NOFOLLOW 1
typedef void *proc_t; typedef uint64_t user_addr_t; typedef void *vnode_t; typedef void *vfs_context_t;
#define NULLVP ((vnode_t)0)
struct sem_open_args {user_addr_t name; int oflag, mode, value;}; struct sem_close_args {user_addr_t sem;}; struct unlink_args {user_addr_t path;};
static vfs_context_t vfs_context_current(void) {return 0;}
static void *kalloc_data(size_t n, int f) {return malloc(n);}
static void kfree_data(void *p, size_t n) {free(p);}
#define SCRATCH 0x1000
static char user[0x2000]; static int argument, sem_error, unlink_error, semaphores, open_fds, marker, stores;
volatile uint32_t native_data_persist_state = 2; volatile int native_staged_union_status, native_ls_store_status;
static int copyout(const void *s, user_addr_t d, size_t n) {memcpy(user + d - SCRATCH, s, n); return 0;}
static int PE_parse_boot_argn(const char *n, void *v, int s) {if (strcmp(n, "ls-store-reuse")) abort(); if (argument < 0) return 0; memcpy(v, &argument, 4); return 1;}
static int vnode_lookup(const char *p, int f, vnode_t *v, vfs_context_t c) {if (strcmp(p, "/private/var/ngpu/ls-store-reuse-1")) abort(); if (!marker) return ENOENT; *v = user; return 0;}
static void vnode_put(vnode_t v) {if (v != user) abort();}
static int native_gpu_addon_write(const char *p, const uint8_t *d, uint64_t n, uint32_t m, vfs_context_t c) {marker = 1; return 0;}
static int sem_open(proc_t p, struct sem_open_args *a, user_addr_t *r) {
    if (strcmp(user + a->name - SCRATCH, "com.apple.lsd.firstboot") || !(a->oflag & O_CREAT) || !(a->mode & 0004) || a->value) abort();
    if (sem_error) return sem_error; semaphores = 1; open_fds++; *r = 7; return 0;}
static int sem_close(proc_t p, struct sem_close_args *a, int32_t *r) {if (a->sem != 7) abort(); open_fds--; return 0;}
static int unlink_(proc_t p, struct unlink_args *a, int32_t *r) {
    const char *path = user + a->path - SCRATCH;
    if (!strcmp(path, "/private/var/ngpu/ls-store-reuse-1")) {if (!marker) return ENOENT; marker = 0; return 0;}
    if (!strstr(path, "/Library/Caches/com.apple.LaunchServices-")) {printf("removed %s\n", path); exit(1);}
    if (unlink_error) return unlink_error; stores--; return 0;}
#define unlink unlink_
static int native_ls_store_names(const char *path, const char *prefix, char (*names)[64], unsigned max, unsigned *found) {
    *found = 0; if (!strcmp(path, "/private/var/mobile/Containers/Data/InternalDaemon")) {strcpy(names[0], "A"); strcpy(names[1], "B"); *found = 2; return 0;}
    if (strstr(path, "InternalDaemon/A/")) {if (strcmp(prefix, "com.apple.LaunchServices-")) abort(); if (stores) {strcpy(names[0], "com.apple.LaunchServices-5019-v2.csstore"); *found = 1;} return 0;}
    return ENOENT;}
'''
MAIN = r'''
static int line;
static void boot(int l, int arg, int union_status, int want_status, int want_sem, int want_stores, int want_marker) {
    argument = arg; native_staged_union_status = union_status; semaphores = 0; native_ls_store_status = -1; line = l;
    native_ls_store_drop(0, SCRATCH);
    if (native_ls_store_status != want_status || semaphores != want_sem || stores != want_stores || marker != want_marker || open_fds) {
        printf("FAIL line %d: status %d semaphore %d stores %d marker %d fds %d\n", l, native_ls_store_status, semaphores, stores, marker, open_fds); exit(1);}
    stores = 1;  /* lsd writes a new one, or goes on with the old */
}
#define BOOT(...) boot(__LINE__, __VA_ARGS__)
int main(void) {
    stores = 1;
    BOOT(-1, 0, 1001, 0, 0, 0);          /* no argument: as before, whatever the state */
    BOOT(0, 0, 1001, 0, 0, 0);
    BOOT(1, 0, 1001, 0, 0, 1);           /* first boot with it: a database of unknown origin goes */
    BOOT(1, 0, 1000001, 1, 1, 1);        /* then it stays, and lsd is told */
    BOOT(1, 0, 1000001, 1, 1, 1);
    BOOT(1, 22, 1001, 0, 0, 0);          /* staged apps not in view: removed, and what lsd builds now is not reused */
    BOOT(1, 0, 1001, 0, 0, 1);
    sem_error = EACCES; BOOT(1, 0, 1001, 0, 0, 1); sem_error = 0;   /* no semaphore, no reuse */
    BOOT(1, 0, 1000001, 1, 1, 1);
    BOOT(-1, 0, 1001, 0, 0, 0);          /* everyday image in between */
    unlink_error = EPERM; BOOT(1, 0, 1, 0, 1, 0); unlink_error = 0; /* an old one that stays is never marked good */
    BOOT(1, 0, 1001, 0, 0, 1);
    stores = 0; BOOT(1, 0, 1, 1, 0, 1);  /* nothing there: lsd scans everything */
    native_data_persist_state = 1; marker = 0; BOOT(1, 0, -2, 0, 1, 0);
    puts("ls-store-reuse: PASS"); return 0;
}
'''
with tempfile.TemporaryDirectory() as folder:
    work = Path(folder); target = work / "bsd/kern/kern_exec.c"; target.parent.mkdir(parents=True)
    hunk = re.split(r"^@@.*\n", (PATCHES / "native-ls-store-persist.patch").read_text(), flags=re.M)[-1]
    after = "".join(l[1:] for l in hunk.splitlines(True) if l[:1] in "+ ")
    end = after.index("static void\nnative_gpu_addon_prepare")
    target.write_text(after[:end])
    subprocess.run(["patch", "-p1", "-s", "--no-backup-if-mismatch", "-i", str(PATCHES / "native-ls-store-reuse.patch")], cwd=work, check=True)
    text = target.read_text(); text = text[text.index("/* amethyst: ls-store-reuse=1"):]
    (work / "test.c").write_text(FAKE + text + MAIN)
    subprocess.run(["clang", "-std=gnu11", "-Wall", "-Wno-unused-parameter", "-Wno-tautological-pointer-compare", "-Wno-pointer-bool-conversion", "-fsanitize=address,undefined", "-g", "test.c", "-o", "test"], cwd=work, check=True)
    raise SystemExit(subprocess.run([str(work / "test")]).returncode)
