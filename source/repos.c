#define _GNU_SOURCE
#include "repos.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "compat.h"
#include "fs.h"

#define MAX_FILE (256u * 1024u)
#define MAX_FILES 64
#define MAX_REPOS 512
#define EXTRA "package-manager.conf"
typedef struct {
  char *data;
  size_t len;
  struct stat st;
  unsigned long long hash;
} File;
typedef struct {
  char name[128], url[2048];
  int enabled;
  size_t url_start, url_end, comment;
} Parsed;
static int errorf(char *e, size_t n, const char *fmt, ...) {
  if (e && n) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e, n, fmt, ap);
    va_end(ap);
  }
  return -1;
}
static int valid_name(const char *s) {
  size_t n = s ? strlen(s) : 0;
  if (!n || n >= 128 || !(isalnum((unsigned char)s[0]) || s[0] == '_'))
    return 0;
  for (size_t i = 0; i < n; i++)
    if (!(isalnum((unsigned char)s[i]) || s[i] == '_' || s[i] == '-' ||
          s[i] == '.'))
      return 0;
  return 1;
}
static int valid_url(const char *s) {
  size_t n = s ? strlen(s) : 0;
  if (!n || n >= 2048)
    return 0;
  for (size_t i = 0; i < n; i++)
    if ((unsigned char)s[i] <= 32 || (unsigned char)s[i] >= 127)
      return 0;
  if (!strncmp(s, "https://", 8))
    return s[8] && s[8] != '/';
  if (!strncmp(s, "http://", 7))
    return s[7] && s[7] != '/';
  return !strncmp(s, "file:///", 8);
}
static uint64_t hash_bytes(uint64_t h, const void *p, size_t n) {
  const unsigned char *s = p;
  for (size_t i = 0; i < n; i++) {
    h ^= s[i];
    h *= UINT64_C(1099511628211);
  }
  return h;
}
static int read_file(int d, const char *name, File *f) {
  memset(f, 0, sizeof *f);
  int fd = openat(d, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0)
    return -1;
  if (fstat(fd, &f->st) < 0 || !S_ISREG(f->st.st_mode) || f->st.st_nlink != 1 ||
      f->st.st_size < 0 || f->st.st_size > MAX_FILE) {
    close(fd);
    errno = EINVAL;
    return -1;
  }
  f->data = malloc(MAX_FILE + 1);
  if (!f->data) {
    close(fd);
    return -1;
  }
  while (f->len < MAX_FILE + 1) {
    ssize_t n = read(fd, f->data + f->len, MAX_FILE + 1 - f->len);
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0) {
      free(f->data);
      f->data = NULL;
      close(fd);
      return -1;
    }
    if (!n)
      break;
    f->len += (size_t)n;
  }
  close(fd);
  if (f->len > MAX_FILE || memchr(f->data, 0, f->len)) {
    free(f->data);
    f->data = NULL;
    errno = EFBIG;
    return -1;
  }
  f->data[f->len] = 0;
  uint64_t h = hash_bytes(UINT64_C(1469598103934665603), f->data, f->len);
  h = hash_bytes(h, &f->st.st_ino, sizeof f->st.st_ino);
  h = hash_bytes(h, &f->st.st_dev, sizeof f->st.st_dev);
  h = hash_bytes(h, &f->st.st_mtim, sizeof f->st.st_mtim);
  h = hash_bytes(h, &f->st.st_ctim, sizeof f->st.st_ctim);
  f->hash = h;
  return 0;
}
/* Return 1 for a feed, 0 for unrelated syntax, -1 for malformed feed syntax. */
static int parse(const char *s, size_t n, Parsed *p) {
  size_t i = 0, start, end;
  memset(p, 0, sizeof *p);
  p->enabled = 1;
  while (i < n && (s[i] == ' ' || s[i] == '\t'))
    i++;
  if (i == n || s[i] == '\r')
    return 0;
  if (s[i] == '#') {
    p->enabled = 0;
    p->comment = i++;
    while (i < n && (s[i] == ' ' || s[i] == '\t'))
      i++;
  }
  start = i;
  while (i < n && !isspace((unsigned char)s[i]))
    i++;
  size_t kind = i - start;
  if (!((kind == 3 && !memcmp(s + start, "src", 3)) ||
        (kind == 6 && !memcmp(s + start, "src/gz", 6)))) {
    if (p->enabled && kind >= 3 && !memcmp(s + start, "src", 3))
      return -1;
    return 0;
  }
  while (i < n && (s[i] == ' ' || s[i] == '\t'))
    i++;
  start = i;
  while (i < n && !isspace((unsigned char)s[i]))
    i++;
  end = i;
  if (end - start >= sizeof p->name)
    return -1;
  memcpy(p->name, s + start, end - start);
  p->name[end - start] = 0;
  if (!valid_name(p->name))
    return -1;
  while (i < n && (s[i] == ' ' || s[i] == '\t'))
    i++;
  p->url_start = i;
  while (i < n && !isspace((unsigned char)s[i]))
    i++;
  p->url_end = i;
  if (i - p->url_start >= sizeof p->url)
    return -1;
  memcpy(p->url, s + p->url_start, i - p->url_start);
  p->url[i - p->url_start] = 0;
  if (!valid_url(p->url))
    return -1;
  while (i < n && isspace((unsigned char)s[i]))
    i++;
  if (i < n && s[i] != '#')
    return -1;
  return 1;
}
static int append(PmRepos *r, const PmRepo *p, char *e, size_t n) {
  if (r->count >= MAX_REPOS)
    return errorf(e, n, "Too many repository entries (maximum %d)", MAX_REPOS);
  PmRepo *items = realloc(r->items, (r->count + 1) * sizeof *items);
  if (!items)
    return errorf(e, n, "Out of memory reading repositories");
  r->items = items;
  r->items[r->count++] = *p;
  return 0;
}
static int scan_file(int d, const char *name, const char *logical, PmRepos *r,
                     char *e, size_t n) {
  File f;
  if (read_file(d, name, &f) < 0)
    return errorf(e, n, "Cannot read regular repository file %s: %s", logical,
                  strerror(errno));
  size_t first = r->count, line = 0;
  int bread = !strcmp(logical, "/opt/etc/opkg/bread.conf"), marker = 0,
      other = 0;
  PmRepo managed = {0};
  for (size_t start = 0; start < f.len; line++) {
    size_t end = start;
    while (end < f.len && f.data[end] != '\n')
      end++;
    Parsed p;
    int rc = parse(f.data + start, end - start, &p);
    if (rc < 0) {
      free(f.data);
      return errorf(e, n, "Malformed or overlong feed in %s line %zu", logical,
                    line + 1);
    }
    if (bread && end - start >= 30 &&
        !memcmp(f.data + start, "# Managed by bread-target for ", 30))
      marker = 1;
    if (rc) {
      PmRepo entry = {0};
      strcpy(entry.name, p.name);
      strcpy(entry.url, p.url);
      strcpy(entry.path, logical);
      entry.enabled = p.enabled;
      entry.writable = 1;
      entry.line = line;
      entry.snapshot = f.hash;
      if (append(r, &entry, e, n) < 0) {
        free(f.data);
        return -1;
      }
    } else {
      size_t k = start;
      while (k < end && isspace((unsigned char)f.data[k]))
        k++;
      if (k < end && f.data[k] != '#')
        other = 1;
    }
    start = end < f.len ? end + 1 : end;
  }
  int bread_entries = 0;
  for (size_t i = first; i < r->count; i++)
    if (!strncmp(r->items[i].name, "bread-", 6))
      bread_entries++;
  if (bread && bread_entries) {
    int all = 0, good = marker && !other, enabled = 1;
    strcpy(managed.name, "Bread");
    strcpy(managed.path, logical);
    managed.managed = 1;
    managed.snapshot = f.hash;
    for (size_t i = first; i < r->count; i++) {
      PmRepo *p = &r->items[i];
      if (strncmp(p->name, "bread-", 6)) {
        good = 0;
        continue;
      }
      if (!p->enabled)
        enabled = 0;
      if (!strcmp(p->name, "bread-all")) {
        size_t len = strlen(p->url);
        if (len > 4 && !strcmp(p->url + len - 4, "/all")) {
          memcpy(managed.url, p->url, len - 4);
          managed.url[len - 4] = 0;
          all = 1;
        }
      }
    }
    if (!all) {
      for (size_t i = first; i < r->count; i++)
        if (!strncmp(r->items[i].name, "bread-", 6)) {
          strcpy(managed.url, r->items[i].url);
          break;
        }
      good = 0;
    }
    for (size_t i = first; i < r->count && good; i++) {
      char want[2048];
      int len = snprintf(want, sizeof want, "%s/%s", managed.url,
                         r->items[i].name + 6);
      if (len >= (int)sizeof want || strcmp(want, r->items[i].url))
        good = 0;
    }
    managed.enabled = enabled;
    managed.writable = good && enabled;
    size_t kept = first;
    for (size_t i = first; i < r->count; i++)
      if (strncmp(r->items[i].name, "bread-", 6))
        r->items[kept++] = r->items[i];
    r->count = kept;
    if (append(r, &managed, e, n) < 0) {
      free(f.data);
      return -1;
    }
  }
  free(f.data);
  return 0;
}
void pm_repos_free(PmRepos *r) {
  if (r) {
    free(r->items);
    r->items = NULL;
    r->count = 0;
  }
}
int pm_repos_load(const char *root, PmRepos *r, char *e, size_t n) {
  if (!r)
    return errorf(e, n, "Missing repository output");
  memset(r, 0, sizeof *r);
  if (e && n)
    e[0] = 0;
  int d = directory(root, "/opt/etc", 0);
  if (d >= 0) {
    struct stat st;
    if (fstatat(d, "opkg.conf", &st, AT_SYMLINK_NOFOLLOW) == 0) {
      if (scan_file(d, "opkg.conf", "/opt/etc/opkg.conf", r, e, n) < 0) {
        close(d);
        goto fail;
      }
    } else if (errno != ENOENT) {
      close(d);
      errorf(e, n, "Cannot inspect opkg.conf");
      goto fail;
    }
    close(d);
  } else if (errno != ENOENT) {
    errorf(e, n, "Unsafe or inaccessible /opt/etc");
    goto fail;
  }
  d = directory(root, "/opt/etc/opkg", 0);
  if (d < 0) {
    if (errno == ENOENT)
      return 0;
    errorf(e, n, "Unsafe or inaccessible opkg configuration directory");
    goto fail;
  }
  DIR *dir = fdopendir(d);
  if (!dir) {
    close(d);
    errorf(e, n, "Cannot list opkg configuration");
    goto fail;
  }
  struct dirent *de;
  char names[MAX_FILES][256];
  size_t count = 0;
  errno = 0;
  while ((de = readdir(dir))) {
    size_t len = strlen(de->d_name);
    if (len < 6 || strcmp(de->d_name + len - 5, ".conf"))
      continue;
    if (count == MAX_FILES) {
      closedir(dir);
      errorf(e, n, "Too many repository files (maximum %d)", MAX_FILES);
      goto fail;
    }
    strcpy(names[count++], de->d_name);
  }
  if (errno) {
    closedir(dir);
    errorf(e, n, "Cannot enumerate all repository files");
    goto fail;
  }
  for (size_t i = 0; i < count; i++)
    for (size_t j = i + 1; j < count; j++)
      if (strcmp(names[i], names[j]) > 0) {
        char tmp[256];
        strcpy(tmp, names[i]);
        strcpy(names[i], names[j]);
        strcpy(names[j], tmp);
      }
  for (size_t i = 0; i < count; i++) {
    char logical[4096];
    snprintf(logical, sizeof logical, "/opt/etc/opkg/%.255s", names[i]);
    if (scan_file(dirfd(dir), names[i], logical, r, e, n) < 0) {
      closedir(dir);
      goto fail;
    }
  }
  closedir(dir);
  return 0;
fail:
  pm_repos_free(r);
  return -1;
}
static int lock_config(const char *root, char *e, size_t n) {
  int d = directory(root, "/opt/etc/opkg", 1);
  if (d < 0)
    return errorf(e, n, "Cannot open safe repository directory: %s",
                  strerror(errno));
  int fd = openat(d, ".package-manager.lock",
                  O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
  close(d);
  struct stat st;
  if (fd < 0)
    return errorf(e, n, "Cannot open repository lock");
  if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
      flock(fd, LOCK_EX | LOCK_NB) < 0) {
    close(fd);
    return errorf(e, n, "Repository configuration is busy or unsafe");
  }
  return fd;
}
static int config_location(const char *root, const char *path, int *d,
                           const char **name) {
  if (!strcmp(path, "/opt/etc/opkg.conf")) {
    *name = "opkg.conf";
    *d = directory(root, "/opt/etc", 0);
    return *d < 0 ? -1 : 0;
  }
  const char *prefix = "/opt/etc/opkg/";
  if (strncmp(path, prefix, strlen(prefix)))
    return -1;
  *name = path + strlen(prefix);
  size_t len = strlen(*name);
  if (len < 6 || strchr(*name, '/') || strcmp(*name + len - 5, ".conf") ||
      !strcmp(*name, ".."))
    return -1;
  *d = directory(root, "/opt/etc/opkg", 0);
  return *d < 0 ? -1 : 0;
}
static int write_atomic(int d, const char *name, const File *old,
                        const char *data, size_t len, char *e, size_t n) {
  char temp[96];
  static unsigned seq;
  snprintf(temp, sizeof temp, ".package-manager-%ld-%u", (long)getpid(), ++seq);
  int fd = openat(d, temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                  0600);
  if (fd < 0)
    return errorf(e, n, "Cannot create repository temporary file: %s",
                  strerror(errno));
  int rc = -1;
  if (old && fchown(fd, old->st.st_uid, old->st.st_gid) < 0)
    goto done;
  if (fchmod(fd, old ? (old->st.st_mode & 0777) : 0644) < 0)
    goto done;
  for (size_t off = 0; off < len;) {
    ssize_t wrote = write(fd, data + off, len - off);
    if (wrote < 0 && errno == EINTR)
      continue;
    if (wrote <= 0)
      goto done;
    off += (size_t)wrote;
  }
  if (fsync(fd) < 0)
    goto done;
  if (old) {
    File current;
    if (read_file(d, name, &current) < 0)
      goto done;
    int same = current.hash == old->hash;
    free(current.data);
    if (!same) {
      errno = ESTALE;
      goto done;
    }
  } else {
    struct stat st;
    if (fstatat(d, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
      errno = EEXIST;
      goto done;
    }
    if (errno != ENOENT)
      goto done;
  }
  if (renameat(d, temp, d, name) < 0)
    goto done;
  if (fsync(d) < 0)
    goto done;
  rc = 0;
done: {
  int saved = errno;
  close(fd);
  if (rc < 0) {
    unlinkat(d, temp, 0);
    errorf(e, n, "Cannot safely save repository configuration: %s",
           strerror(saved));
  }
}
  return rc;
}
static int duplicate(const char *root, const PmRepos *r, const PmRepo *except,
                     const char *name, const char *url, char *e, size_t n) {
  for (size_t i = 0; i < r->count; i++) {
    const PmRepo *p = &r->items[i];
    if (except && !strcmp(p->path, except->path) && p->line == except->line)
      continue;
    if ((name && !strcmp(p->name, name)) || (url && !strcmp(p->url, url)))
      return errorf(e, n,
                    "Repository name or address already exists (including "
                    "disabled feeds)");
    /* Logical grouping must not hide generated names/URLs from validation. */
    if (p->managed) {
      int d;
      const char *file;
      if (config_location(root, p->path, &d, &file) < 0)
        return errorf(e, n, "Cannot inspect managed feed addresses");
      File f;
      int rc = read_file(d, file, &f);
      close(d);
      if (rc < 0)
        return errorf(e, n, "Cannot inspect managed feed addresses");
      for (size_t start = 0; start < f.len;) {
        size_t end = start;
        while (end < f.len && f.data[end] != '\n')
          end++;
        Parsed parsed;
        if (parse(f.data + start, end - start, &parsed) == 1 &&
            ((name && !strcmp(parsed.name, name)) ||
             (url && !strcmp(parsed.url, url)))) {
          free(f.data);
          return errorf(e, n,
                        "Generated repository name or address already exists");
        }
        start = end < f.len ? end + 1 : end;
      }
      free(f.data);
    }
  }
  return 0;
}
int pm_repos_add(const char *root, const char *name, const char *url, char *e,
                 size_t n) {
  if (!valid_name(name) || !valid_url(url))
    return errorf(e, n,
                  "Use a simple repository name and an http, https or file URL "
                  "without whitespace");
  int lock = lock_config(root, e, n);
  if (lock < 0)
    return -1;
  PmRepos r;
  int rc = -1, d = -1;
  File old = {0};
  if (pm_repos_load(root, &r, e, n) < 0)
    goto done;
  if (duplicate(root, &r, NULL, name, url, e, n) < 0) {
    pm_repos_free(&r);
    goto done;
  }
  if (r.count >= MAX_REPOS) {
    pm_repos_free(&r);
    errorf(e, n, "Repository limit reached");
    goto done;
  }
  pm_repos_free(&r);
  d = directory(root, "/opt/etc/opkg", 0);
  if (d < 0)
    goto done;
  int exists = read_file(d, EXTRA, &old) == 0;
  if (!exists && errno != ENOENT) {
    errorf(e, n, "Cannot read additional repository configuration");
    goto done;
  }
  size_t cap = old.len + strlen(name) + strlen(url) + 16;
  if (cap > MAX_FILE) {
    errorf(e, n, "Additional repository file is too large");
    goto done;
  }
  char *text = malloc(cap);
  if (!text) {
    errorf(e, n, "Out of memory");
    goto done;
  }
  if (old.len)
    memcpy(text, old.data, old.len);
  size_t off = old.len;
  if (off && text[off - 1] != '\n')
    text[off++] = '\n';
  int more = snprintf(text + off, cap - off, "src/gz %s %s\n", name, url);
  rc = write_atomic(d, EXTRA, exists ? &old : NULL, text, off + (size_t)more, e,
                    n);
  free(text);
done:
  free(old.data);
  if (d >= 0)
    close(d);
  close(lock);
  return rc;
}
static int managed_address(const char *root, int d, const PmRepo *p,
                           const File *old, const char *url, char *e,
                           size_t n) {
  struct stat st;
  if (!p->writable)
    return errorf(
        e, n,
        "Bread configuration is not a complete generated target selection");
  size_t base_len = strlen(url);
  if (base_len && url[base_len - 1] == '/')
    base_len--;
  for (size_t start = 0; start < old->len;) {
    size_t end = start;
    while (end < old->len && old->data[end] != '\n')
      end++;
    Parsed parsed;
    if (parse(old->data + start, end - start, &parsed) == 1 &&
        base_len + 1 + strlen(parsed.name + 6) >= sizeof parsed.url)
      return errorf(e, n,
                    "Bread address is too long for generated target URLs");
    start = end < old->len ? end + 1 : end;
  }
  if (fstat(d, &st) < 0 || st.st_uid != geteuid() || (st.st_mode & 0022))
    return errorf(
        e, n,
        "Bread configuration directory has unsafe user ID or permissions");
  if (fstatat(d, "bread.conf.new", &st, AT_SYMLINK_NOFOLLOW) == 0 ||
      errno != ENOENT)
    return errorf(e, n,
                  "Bread selector temporary path already exists or is unsafe");
  char exe[4096];
  if (snprintf(exe, sizeof exe, "%s/opt/bin/bread-target", root ? root : "") >=
      (int)sizeof exe)
    return errorf(e, n, "Selector path is too long");
  pid_t pid = fork();
  if (pid < 0)
    return errorf(e, n, "Cannot start Bread selector");
  if (pid == 0) {
    if (root && *root) {
      if (setenv("BREAD_ROOT", root, 1) < 0)
        _exit(126);
    } else
      unsetenv("BREAD_ROOT");
    char *argv[] = {exe, "update", (char *)url, NULL};
    execv(exe, argv);
    _exit(127);
  }
  int status;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno == EINTR)
      continue;
    return errorf(e, n, "Cannot wait for Bread selector");
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status))
    return errorf(e, n,
                  "Bread selector failed; inspect target compatibility and "
                  "selector output");
  PmRepos selected = {0};
  if (pm_repos_load(root, &selected, e, n) < 0)
    return -1;
  int valid = 0;
  for (size_t i = 0; i < selected.count; i++) {
    const PmRepo *item = &selected.items[i];
    if (item->managed && item->writable && strlen(item->url) == base_len &&
        !memcmp(item->url, url, base_len))
      valid = 1;
  }
  pm_repos_free(&selected);
  if (!valid)
    return errorf(
        e, n,
        "Bread selector produced an unexpected or incomplete configuration");
  File result;
  if (read_file(d, "bread.conf", &result) < 0)
    return errorf(e, n, "Bread selector did not produce a safe configuration");
  int fd = openat(d, "bread.conf", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  free(result.data);
  if (fd < 0)
    return errorf(e, n, "Cannot sync selected Bread feeds");
  int rc = fsync(fd);
  close(fd);
  if (rc < 0 || fsync(d) < 0)
    return errorf(e, n, "Cannot sync selected Bread feeds");
  return 0;
}
static int edit(const char *root, const PmRepo *given, const char *url,
                int action, char *e, size_t n) {
  if (!given || !memchr(given->path, 0, sizeof given->path) ||
      !memchr(given->name, 0, sizeof given->name) ||
      !memchr(given->url, 0, sizeof given->url))
    return errorf(e, n, "Invalid repository selection");
  if (action == 2 && !valid_url(url))
    return errorf(e, n,
                  "Address must use http, https or file without whitespace");
  int lock = lock_config(root, e, n);
  if (lock < 0)
    return -1;
  PmRepos r = {0};
  int rc = -1, d = -1;
  File old = {0};
  const char *name;
  if (pm_repos_load(root, &r, e, n) < 0)
    goto done;
  const PmRepo *p = NULL;
  for (size_t i = 0; i < r.count; i++)
    if (!strcmp(r.items[i].path, given->path) &&
        r.items[i].line == given->line) {
      p = &r.items[i];
      break;
    }
  if (!p || p->snapshot != given->snapshot || strcmp(p->name, given->name) ||
      strcmp(p->url, given->url) || p->enabled != given->enabled ||
      p->managed != given->managed) {
    errorf(e, n, "Repository changed; reload before editing");
    goto done;
  }
  if (p->managed && action != 2) {
    errorf(e, n, "Bread target feeds are managed together by bread-target");
    goto done;
  }
  if (!p->writable) {
    errorf(e, n, "Repository configuration cannot be safely edited");
    goto done;
  }
  if (action == 2 && duplicate(root, &r, p, NULL, url, e, n) < 0)
    goto done;
  if (config_location(root, p->path, &d, &name) < 0) {
    errorf(e, n, "Unsafe repository path");
    goto done;
  }
  if (read_file(d, name, &old) < 0 || old.hash != p->snapshot) {
    errorf(e, n, "Repository file changed; reload before editing");
    goto done;
  }
  if (p->managed) {
    rc = managed_address(root, d, p, &old, url, e, n);
    goto done;
  }
  size_t start = 0, line = 0;
  while (start < old.len && line < p->line) {
    if (old.data[start++] == '\n')
      line++;
  }
  size_t end = start;
  while (end < old.len && old.data[end] != '\n')
    end++;
  Parsed parsed;
  if (start == old.len || parse(old.data + start, end - start, &parsed) != 1) {
    errorf(e, n, "Repository line changed");
    goto done;
  }
  size_t from, to;
  const char *insert = "";
  size_t added = 0;
  if (action == 1) {
    from = start;
    to = end < old.len ? end + 1 : end;
  } else if (action == 2) {
    from = start + parsed.url_start;
    to = start + parsed.url_end;
    insert = url;
    added = strlen(url);
  } else if (parsed.enabled) {
    from = to = start;
    insert = "# ";
    added = 2;
  } else {
    from = start + parsed.comment;
    to = from + 1;
    if (to < end && old.data[to] == ' ')
      to++;
  }
  size_t len = old.len - (to - from) + added;
  if (len > MAX_FILE) {
    errorf(e, n, "Repository configuration is too large");
    goto done;
  }
  char *text = malloc(len + 1);
  if (!text) {
    errorf(e, n, "Out of memory");
    goto done;
  }
  memcpy(text, old.data, from);
  memcpy(text + from, insert, added);
  memcpy(text + from + added, old.data + to, old.len - to);
  text[len] = 0;
  rc = write_atomic(d, name, &old, text, len, e, n);
  free(text);
done:
  free(old.data);
  pm_repos_free(&r);
  if (d >= 0)
    close(d);
  close(lock);
  return rc;
}
int pm_repos_toggle(const char *root, const PmRepo *p, char *e, size_t n) {
  return edit(root, p, NULL, 0, e, n);
}
int pm_repos_remove(const char *root, const PmRepo *p, char *e, size_t n) {
  return edit(root, p, NULL, 1, e, n);
}
int pm_repos_address(const char *root, const PmRepo *p, const char *url,
                     char *e, size_t n) {
  return edit(root, p, url, 2, e, n);
}
