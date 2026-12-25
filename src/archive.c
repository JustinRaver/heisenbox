#include "archive.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

bool read_whole_file(const char *path, text_t *out) {
  char part[1 << 16];
  FILE *f = fopen(path, "rb");
  if (!f) return false;
  for (size_t got; (got = fread(part, 1, sizeof part, f)) > 0;) text_append(out, part, got);
  bool ok = !ferror(f);
  fclose(f);
  return ok;
}

static char *copy_text(const char *from, size_t most) {
  size_t len = strnlen(from, most);
  char *s = malloc(len + 1);
  if (!s) abort();
  memcpy(s, from, len);
  s[len] = 0;
  return s;
}

// ---- writing cpio ----

static void pad(archive_t *a) {
  while (a->bytes.len % 4) text_append(&a->bytes, "", 1);
}

static uint64_t path_hash(const char *path, size_t len) {
  uint64_t h = 1;
  for (size_t i = 0; i < len; i++) h = mix(h, (uint8_t)path[i]);
  return h;
}

static void add_entry(archive_t *a, const char *path, file_info_t info, const void *data, size_t size) {
  char header[111];
  snprintf(header, sizeof header, "070701%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x", ++a->entries, info.mode,
           info.uid, info.gid, 1, 0, (unsigned)size, 0, 0, info.major, info.minor, (unsigned)strlen(path) + 1, 0);
  text_append(&a->bytes, header, 110);
  text_append(&a->bytes, path, strlen(path) + 1);
  pad(a);
  text_append(&a->bytes, data, size);
  pad(a);
}

static void add_missing_parents(archive_t *a, const char *path) {
  for (const char *slash = strchr(path, '/'); slash; slash = strchr(slash + 1, '/')) {
    uint32_t *known = map_put(&a->directories, path_hash(path, (size_t)(slash - path)));
    if (*known) continue;
    *known = 1;
    char *parent = copy_text(path, (size_t)(slash - path));
    add_entry(a, parent, (file_info_t){.mode = S_IFDIR | 0755}, NULL, 0);
    free(parent);
  }
}

static const char *inner_path(const char *path) {
  while (*path == '/' || (path[0] == '.' && path[1] == '/')) path += *path == '/' ? 1 : 2;
  return path;
}

void archive_add(archive_t *a, const char *path, file_info_t info, const void *data, size_t size) {
  path = inner_path(path);
  add_missing_parents(a, path);
  if (S_ISDIR(info.mode)) *map_put(&a->directories, path_hash(path, strlen(path))) = 1;
  add_entry(a, path, info, data, size);
}

void archive_finish(archive_t *a) {
  add_entry(a, "TRAILER!!!", (file_info_t){0}, NULL, 0);
  free(a->directories.entries);
  a->directories = (map_t){0};
}

// ---- reading tar ----

enum { BLOCK = 512 };

static uint64_t tar_number(const char *field, size_t len) {
  uint64_t v = 0;
  if (field[0] & 0x80) {  // GNU's binary form, for large files
    for (size_t i = 1; i < len; i++) v = v << 8 | (uint8_t)field[i];
    return v;
  }
  for (size_t i = 0; i < len && field[i]; i++)
    if (field[i] >= '0' && field[i] <= '7') v = v * 8 + (uint64_t)(field[i] - '0');
  return v;
}

// Reads the digits at the beginning and returns how many there are. Numbers that are too large become the largest one.
static size_t decimal(const char *text, size_t size, uint64_t *value) {
  size_t i = 0;
  for (*value = 0; i < size && text[i] >= '0' && text[i] <= '9'; i++)
    *value = *value > (UINT64_MAX - 9) / 10 ? UINT64_MAX : *value * 10 + (uint64_t)(text[i] - '0');
  return i;
}

// Records of a "pax" header look like "27 path=some/very/long/name\n".
static void read_pax(const char *data, size_t size, char **path, char **link, uint64_t *length, bool *has_length) {
  for (uint64_t at = 0, len; at < size; at += len) {
    size_t digits = decimal(data + at, size - at, &len);
    if (!digits || len > size - at || len < digits + 3 || data[at + digits] != ' ') return;
    const char *key = data + at + digits + 1, *newline = data + at + len - 1, *equals = memchr(key, '=', (size_t)(newline - key));
    if (!equals) return;
    const char *value = equals + 1;
    size_t key_len = (size_t)(equals - key), value_len = (size_t)(newline - value);
    if (key_len == 4 && !memcmp(key, "path", 4)) free(*path), *path = copy_text(value, value_len);
    if (key_len == 8 && !memcmp(key, "linkpath", 8)) free(*link), *link = copy_text(value, value_len);
    if (key_len == 4 && !memcmp(key, "size", 4)) *has_length = decimal(value, value_len, length) > 0;
  }
}

static uint64_t link_hash(const char *path) {
  path = inner_path(path);
  return path_hash(path, strlen(path));
}

// The regular files of a tar, for the hard links to them.
typedef struct {
  struct {
    const char *data;
    size_t size;
  } *list;
  uint32_t count, cap;
  map_t by_path;
} contents_t;

static void remember(contents_t *c, const char *path, const char *data, size_t size) {
  if (c->count == c->cap) {
    c->cap = c->cap ? c->cap * 2 : 256;
    c->list = realloc(c->list, c->cap * sizeof *c->list);
    if (!c->list) abort();
  }
  c->list[c->count].data = data;
  c->list[c->count].size = size;
  *map_put(&c->by_path, link_hash(path)) = ++c->count;
}

bool archive_add_tar(archive_t *a, const char *data, size_t size) {
  contents_t files = {0};
  char *path = NULL, *link = NULL;
  uint64_t length = 0;
  bool has_length = false, ok = true;
  for (size_t at = 0; at + BLOCK <= size && data[at];) {
    const char *h = data + at;
    if (memcmp(h + 257, "ustar", 5)) {
      ok = false;
      break;
    }
    if (!has_length) length = tar_number(h + 124, 12);
    char type = h[156];
    const char *body = h + BLOCK;
    if (length > size - at - BLOCK) {
      ok = false;
      break;
    }
    size_t next = at + BLOCK + (length + BLOCK - 1) / BLOCK * BLOCK;
    if (type == 'x') {
      has_length = false;
      read_pax(body, length, &path, &link, &length, &has_length);
      at = next;
      continue;
    }
    if (type == 'L' || type == 'K') {
      char **to = type == 'L' ? &path : &link;
      free(*to);
      *to = copy_text(body, length);
      at = next;
      continue;
    }
    if (type != 'g') {
      if (!path) {
        char *prefix = copy_text(h + 345, 155), *name = copy_text(h, 100);
        bool joined = *prefix && !memcmp(h + 257, "ustar\0", 6);
        size_t room = strlen(prefix) + strlen(name) + 2;
        path = malloc(room);
        if (!path) abort();
        snprintf(path, room, "%s%s%s", joined ? prefix : "", joined ? "/" : "", name);
        free(prefix);
        free(name);
      }
      if (!link) link = copy_text(h + 157, 100);
      file_info_t info = {.mode = (uint32_t)tar_number(h + 100, 8) & 07777, .uid = (uint32_t)tar_number(h + 108, 8),
                          .gid = (uint32_t)tar_number(h + 116, 8), .major = (uint32_t)tar_number(h + 329, 8),
                          .minor = (uint32_t)tar_number(h + 337, 8)};
      size_t len = strlen(path);
      while (len > 1 && path[len - 1] == '/') path[--len] = 0;
      const char *name = path;
      while (name[0] == '.' && name[1] == '/') name += 2;
      if (type == '1') {  // a hard link becomes a copy
        const uint32_t *original = map_get(&files.by_path, link_hash(link));
        if (original) {
          info.mode |= S_IFREG;
          archive_add(a, name, info, files.list[*original - 1].data, files.list[*original - 1].size);
          remember(&files, name, files.list[*original - 1].data, files.list[*original - 1].size);
        }
      } else if (type == '0' || type == 0) {
        info.mode |= S_IFREG;
        remember(&files, name, body, length);
        archive_add(a, name, info, body, length);
      } else if (type == '2') {
        info.mode |= S_IFLNK;
        archive_add(a, name, info, link, strlen(link));
      } else if (type == '5') {
        info.mode |= S_IFDIR;
        if (strcmp(name, ".") && *name) archive_add(a, name, info, NULL, 0);
      } else if (type == '3' || type == '4' || type == '6') {
        info.mode |= type == '3' ? S_IFCHR : type == '4' ? S_IFBLK : S_IFIFO;
        archive_add(a, name, info, NULL, 0);
      }
    }
    free(path), free(link);
    path = link = NULL;
    has_length = false;
    at = next;
  }
  free(path), free(link);
  free(files.list), free(files.by_path.entries);
  return ok;
}

// ---- files of the host ----

static bool add_path(archive_t *a, const char *host, const char *guest, bool follow);

static int by_name(const struct dirent **a, const struct dirent **b) { return strcmp((*a)->d_name, (*b)->d_name); }

static bool add_directory(archive_t *a, const char *host, const char *guest) {
  struct dirent **list;
  int n = scandir(host, &list, NULL, by_name);  // sorted, so that the box is the same every time
  bool ok = n >= 0;
  for (int i = 0; i < n; i++) {
    const char *name = list[i]->d_name;
    if (strcmp(name, ".") && strcmp(name, "..")) {
      char from[4096], to[4096];
      snprintf(from, sizeof from, "%s/%s", host, name);
      snprintf(to, sizeof to, "%s/%s", guest, name);
      ok &= add_path(a, from, to, false);
    }
    free(list[i]);
  }
  if (n >= 0) free(list);
  return ok;
}

static bool add_path(archive_t *a, const char *host, const char *guest, bool follow) {
  struct stat st;
  if (follow ? stat(host, &st) : lstat(host, &st)) return false;
  file_info_t info = {.mode = st.st_mode & (S_IFMT | 07777)};  // everything belongs to root in there
#ifdef __wasm__
  info.mode |= 0755;  // a browser knows no permissions
#endif
  if (S_ISDIR(st.st_mode)) {
    archive_add(a, guest, info, NULL, 0);
    return add_directory(a, host, guest);
  }
  if (S_ISLNK(st.st_mode)) {
    char target[4096];
    ssize_t len = readlink(host, target, sizeof target);
    if (len < 0) return false;
    info.mode = S_IFLNK | 0777;
    archive_add(a, guest, info, target, (size_t)len);
    return true;
  }
  if (!S_ISREG(st.st_mode)) return true;  // sockets and the like have no meaning in there
  text_t body = {0};
  bool ok = read_whole_file(host, &body);
  if (ok) archive_add(a, guest, info, body.data, body.len);
  free(body.data);
  return ok;
}

bool archive_add_host_path(archive_t *a, const char *host, const char *guest) { return add_path(a, host, guest, true); }
