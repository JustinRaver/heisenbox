// Builds the file system of the guest: a cpio archive ("newc"), which Linux unpacks at boot,
// put together from an exported container image, directories and single files.
#ifndef HEISENBOX_ARCHIVE_H
#define HEISENBOX_ARCHIVE_H

#include <stdbool.h>
#include <stdint.h>

#include "machine.h"
#include "map.h"

typedef struct {
  text_t bytes;
  uint32_t entries;
  map_t directories;  // by the hash of their path
} archive_t;

typedef struct {
  uint32_t mode, uid, gid;  // mode includes the type of the file
  uint32_t major, minor;
} file_info_t;

// Paths are those of the guest. A later entry replaces an earlier one with the same path.
// Directories that a path needs are made if they are missing.
void archive_add(archive_t *a, const char *path, file_info_t info, const void *data, size_t size);
bool archive_add_tar(archive_t *a, const char *data, size_t size);

// If `host` is a symbolic link, what it leads to is added. Links in directories stay links.
bool archive_add_host_path(archive_t *a, const char *host, const char *guest);
void archive_finish(archive_t *a);

bool read_whole_file(const char *path, text_t *out);

#endif
