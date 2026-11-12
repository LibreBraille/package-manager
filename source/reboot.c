#define _GNU_SOURCE
#include "reboot.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include "compat.h"
#include "fs.h"

static int valid_id(const char *buf) {
  for (int i = 0; i < 36; i++) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (buf[i] != '-')
        return 0;
    } else if (!((buf[i] >= '0' && buf[i] <= '9') ||
                 (buf[i] >= 'a' && buf[i] <= 'f') ||
                 (buf[i] >= 'A' && buf[i] <= 'F')))
      return 0;
  }
  return 1;
}
static int boot_id(const char *root, char out[38]) {
  int d = directory(root, "/proc/sys/kernel/random", 0), fd;
  char buf[40];
  ssize_t n;
  if (d < 0)
    return -1;
  fd = openat(d, "boot_id", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  close(d);
  if (fd < 0)
    return -1;
  n = read(fd, buf, sizeof buf);
  close(fd);
  if (n != 36 && n != 37)
    return -1;
  if (n == 37 && buf[36] != '\n')
    return -1;
  if (!valid_id(buf))
    return -1;
  memcpy(out, buf, 36);
  out[36] = '\n';
  out[37] = 0;
  return 0;
}
static int state_read(int d, char out[40]) {
  int fd = openat(d, "reboot-required",
                  O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
  struct stat st;
  ssize_t n;
  if (fd < 0)
    return errno == ENOENT ? 0 : -1;
  if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
    close(fd);
    return -1;
  }
  n = read(fd, out, 39);
  close(fd);
  if (n < 0)
    return -1;
  out[n] = 0;
  return 1;
}
static int state_lock(int d) {
  int fd = openat(d, ".reboot.lock", O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC,
                  0600);
  if (fd >= 0 && flock(fd, LOCK_EX) < 0) {
    close(fd);
    return -1;
  }
  return fd;
}
static int mark_locked(const char *root, int d) {
  char current[38], old[40], temp[64];
  int has = state_read(d, old), known = boot_id(root, current) == 0, fd;
  size_t len;
  if (has < 0)
    return -1;
  if (has && (!known || !strcmp(current, old)))
    return 0;
  const char *data = known ? current : "unknown\n";
  len = strlen(data);
  static unsigned sequence;
  snprintf(temp, sizeof temp, ".reboot-%ld-%u", (long)getpid(), ++sequence);
  fd = openat(d, temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
              0600);
  if (fd < 0)
    return -1;
  int ok = write(fd, data, len) == (ssize_t)len && fsync(fd) == 0;
  if (close(fd) < 0)
    ok = 0;
  if (ok && renameat(d, temp, d, "reboot-required") == 0) {
    if (fsync(d) == 0)
      return 0;
  }
  unlinkat(d, temp, 0);
  return -1;
}
int pm_reboot_mark(const char *root) {
  int d = directory(root, "/opt/var/lib/package-manager", 1), l, rc;
  if (d < 0)
    return -1;
  l = state_lock(d);
  if (l < 0) {
    close(d);
    return -1;
  }
  rc = mark_locked(root, d);
  close(l);
  close(d);
  return rc;
}
static int runtime_marker(const char *root, const char *parent) {
  int d = directory(root, parent, 0);
  struct stat st;
  if (d < 0)
    return 0;
  int found = fstatat(d, "reboot-required", &st, AT_SYMLINK_NOFOLLOW) == 0;
  close(d);
  return found;
}
int pm_reboot_pending(const char *root) {
  if (runtime_marker(root, "/run") || runtime_marker(root, "/var/run") ||
      runtime_marker(root, "/opt/var/run")) {
    (void)pm_reboot_mark(root);
    return 1;
  }
  int d = directory(root, "/opt/var/lib/package-manager", 0), l;
  if (d < 0)
    return errno == ENOENT ? 0 : 1;
  l = state_lock(d);
  if (l < 0) {
    close(d);
    return 1;
  }
  char old[40], current[38];
  int has = state_read(d, old), pending = has != 0;
  /* Unknown/corrupt identity cannot prove that a reboot happened. */
  if (has > 0 && strlen(old) == 37 && old[36] == '\n' && valid_id(old) &&
      boot_id(root, current) == 0 && strcmp(old, current)) {
    if (unlinkat(d, "reboot-required", 0) == 0) {
      (void)fsync(d);
      pending = 0;
    }
  }
  close(l);
  close(d);
  return pending;
}
