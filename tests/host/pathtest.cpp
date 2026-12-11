// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of path::resolve (built for Android, run on the device): a guest path keeps
// what the file system call decides on. A path that ends in a slash names a directory,
// and the host lookup only knows that if the slash is still there when it sees it.
//   scripts/test-host.sh
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../kernel/path.h"

namespace {

int g_failures = 0;

void check(bool ok, const char* what, const char* detail = "") {
  printf("%s: %s%s%s\n", ok ? "ok" : "FAIL", what, ok || !detail[0] ? "" : " -> ", detail);
  if (!ok) ++g_failures;
}

bool ends_with(const char* s, const char* end) {
  size_t n = strlen(s), m = strlen(end);
  return n >= m && strcmp(s + n - m, end) == 0;
}

// Resolves p, then opens the host path; the errno (0 when it opened) is the result.
int resolve_open(const char* p, bool follow, char* host, int flags = O_RDONLY) {
  int e = idroid::path::resolve(p, follow, host);
  if (e) return e;
  int fd = open(host, flags);
  int result = fd < 0 ? errno : 0;
  if (fd >= 0) close(fd);
  return result;
}

}  // namespace

int main() {
  // A scratch tree beside this program (writable where the test runs: a device's
  // /data/local/tmp/idroid, or the checkout on a local target).
  char root[4096];
  ssize_t n = readlink("/proc/self/exe", root, sizeof root - 1);
  if (n <= 0) { printf("FAIL: /proc/self/exe\n"); return 1; }
  root[n] = 0;
  char* slash = strrchr(root, '/');
  if (!slash) { printf("FAIL: /proc/self/exe\n"); return 1; }
  strcpy(slash + 1, "pathtest.XXXXXX");
  if (!mkdtemp(root)) { printf("FAIL: mkdtemp\n"); return 1; }
  idroid::path::set_root(root);
  char p[sizeof root + 64];
  auto at = [&](const char* name) {
    snprintf(p, sizeof p, "%s/%s", root, name);
    return p;
  };
  mkdir(at("d"), 0755);
  int f = open(at("f"), O_CREAT | O_WRONLY, 0644);
  if (f >= 0) close(f);
  snprintf(p, sizeof p, "%s/%s", root, "lf");
  if (symlink("f", p) != 0) { printf("FAIL: symlink lf\n"); return 1; }
  snprintf(p, sizeof p, "%s/%s", root, "ld");
  if (symlink("d", p) != 0) { printf("FAIL: symlink ld\n"); return 1; }

  char host[4096];
  // A file with a trailing slash is not a directory, and the lookup says so.
  check(resolve_open("f/", true, host) == ENOTDIR, "open f/ is ENOTDIR", host);
  check(ends_with(host, "/f/"), "f/ keeps its slash", host);
  // So is a link to one: the slash makes the link the directory it names.
  check(resolve_open("lf/", true, host) == ENOTDIR, "open lf/ is ENOTDIR", host);
  check(ends_with(host, "/f/"), "lf/ resolves through the link", host);
  // A directory with a slash is one.
  check(resolve_open("d/", true, host, O_RDONLY | O_DIRECTORY) == 0, "open d/ works", host);
  // Without a slash nothing changes.
  check(resolve_open("f", true, host) == 0, "open f works", host);
  check(ends_with(host, "/f"), "f has no slash added", host);
  // Many slashes are one.
  check(resolve_open("d//", true, host, O_RDONLY | O_DIRECTORY) == 0, "open d// works", host);
  check(ends_with(host, "/d/") && !ends_with(host, "//"), "d// has one slash", host);
  // The operations that do not follow a last link still see the slash: unlink(2) of
  // "lf/" fails ENOTDIR, and the link stays.
  {
    int e = idroid::path::resolve("lf/", false, host);
    if (e) check(false, "resolve lf/ without following", strerror(e));
    else {
      int r = unlink(host);
      bool notdir = r != 0 && errno == ENOTDIR;
      check(notdir, "unlink lf/ is ENOTDIR", notdir ? "" : (r == 0 ? "unlinked" : strerror(errno)));
      struct stat st;
      snprintf(p, sizeof p, "%s/%s", root, "lf");
      check(lstat(p, &st) == 0, "the link is still there");
    }
  }
  // A new name with a slash can still be made: mkdir(2) makes the directory.
  {
    int e = idroid::path::resolve("new/", false, host);
    if (e) check(false, "resolve new/", strerror(e));
    else {
      check(ends_with(host, "/new/"), "new/ keeps its slash", host);
      int r = mkdir(host, 0755);
      check(r == 0, "mkdir new/ works", r == 0 ? "" : strerror(errno));
    }
  }
  // The root itself is already a slash.
  {
    int e = idroid::path::resolve("/", true, host);
    check(e == 0 && ends_with(host, "/") && !ends_with(host, "//"), "the root has one slash",
          e ? strerror(e) : host);
  }

  snprintf(p, sizeof p, "rm -rf %s", root);
  if (system(p) != 0) printf("note: could not remove %s\n", root);
  printf(g_failures ? "FAILED\n" : "done\n");
  return g_failures != 0;
}
