#ifndef PACKAGE_MANAGER_FS_H
#define PACKAGE_MANAGER_FS_H

/* Include after compat.h so ARM stat calls use the firmware's ABI. */
static inline int directory(const char *root, const char *tail, int create) {
  static const char entware[] = "/mnt/user/privatedata/entware";
  char path[4096], anchor[4096], target[4096], mapped[4096], *p, *save;
  struct stat st;
  int fd, next;
  const char *prefix = root ? root : "";
  const char *storage = "";
  if (!strncmp(tail, "/opt", 4) && (!tail[4] || tail[4] == '/')) {
    if (snprintf(anchor, sizeof anchor, "%s/opt", prefix) >=
        (int)sizeof anchor) {
      errno = ENAMETOOLONG;
      return -1;
    }
    if (lstat(anchor, &st) == 0) {
      if (S_ISLNK(st.st_mode)) {
        /* Only the exact link installed by ssh-unlock is an allowed anchor.
         * A host fixture may express its target with the fixture root. */
        uid_t expected_uid = *prefix && strcmp(prefix, "/") ? geteuid() : 0;
        if (st.st_uid != expected_uid) {
          errno = EPERM;
          return -1;
        }
        ssize_t len = readlink(anchor, target, sizeof target - 1);
        if (len < 0)
          return -1;
        target[len] = 0;
        if (snprintf(mapped, sizeof mapped, "%s%s", prefix, entware) >=
            (int)sizeof mapped) {
          errno = ENAMETOOLONG;
          return -1;
        }
        if (strcmp(target, entware) && strcmp(target, mapped)) {
          errno = ELOOP;
          return -1;
        }
        storage = entware;
        tail += 4;
      }
    } else if (errno != ENOENT) {
      return -1;
    }
  }
  if (snprintf(path, sizeof path, "%s%s%s", prefix, storage, tail) >=
      (int)sizeof path) {
    errno = ENAMETOOLONG;
    return -1;
  }
  /* Rewrite the verified anchor instead of following it: all physical
   * components, including Entware's parents, must still be real directories. */
  fd = open(path[0] == '/' ? "/" : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0)
    return -1;
  for (p = strtok_r(path, "/", &save); p; p = strtok_r(NULL, "/", &save)) {
    if (!strcmp(p, "..")) {
      close(fd);
      errno = EINVAL;
      return -1;
    }
    next = openat(fd, p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (next < 0 && errno == ENOENT && create) {
      if (mkdirat(fd, p, 0755) < 0 && errno != EEXIST) {
        close(fd);
        return -1;
      }
      next = openat(fd, p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    }
    close(fd);
    if (next < 0)
      return -1;
    fd = next;
  }
  return fd;
}

#endif
