// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of fpathconf_answer and pathconf_vnode (kernel/bsd_fd.cpp): XNU's
// sys_fpathconf (bsd/kern/kern_descrip.c) looks the descriptor up first, so a closed
// one is EBADF; a pipe or a socket answers only _PC_PIPE_BUF (PIPE_BUF, 512) and is
// EINVAL for every other name; a vnode asks its file system. ikernel answered one
// fixed table for every name on every descriptor, open or not.
//   scripts/test-host.sh
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../kernel/bsd_fd.h"
#include "../../kernel/darwin.h"

namespace idroid {
uint32_t g_log_mask = 0;
void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc(10, stderr);
}
[[noreturn]] void fatal(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc(10, stderr);
  abort();
}
}  // namespace idroid

using namespace idroid;

static int failures;

static void check(bool ok, const char* what) {
  if (!ok) {
    fprintf(stderr, "FAIL %s\n", what);
    ++failures;
  } else {
    printf("ok %s\n", what);
  }
}

// fpathconf_answer(fd, name) has to be want_err, or 0 with want_val.
static void expect(int fd, int name, int want_err, int64_t want_val, const char* what) {
  int64_t v = -1;
  int r = bsd_fd::fpathconf_answer(fd, name, &v);
  char msg[256];
  snprintf(msg, sizeof msg, "%s (got r=%d v=%lld, want r=%d v=%lld)", what, r,
           static_cast<long long>(v), want_err, static_cast<long long>(want_val));
  check(r == want_err && (want_err != 0 || v == want_val), msg);
}

int main() {
  const char* tmp = getenv("TMPDIR");
  if (!tmp || !*tmp) tmp = access("/data/local/tmp", W_OK) == 0 ? "/data/local/tmp" : "/tmp";
  char root[512];
  snprintf(root, sizeof root, "%s/pathconftest.XXXXXX", tmp);
  if (!mkdtemp(root)) {
    perror("mkdtemp");
    return 2;
  }

  // A pipe: only _PC_PIPE_BUF, on either end.
  int p[2];
  if (pipe(p) != 0) {
    perror("pipe");
    return 2;
  }
  expect(p[0], bsd_fd::kPcPipeBuf, 0, bsd_fd::kPipeBuf, "a pipe: _PC_PIPE_BUF");
  expect(p[1], bsd_fd::kPcPipeBuf, 0, bsd_fd::kPipeBuf, "a pipe, write end: _PC_PIPE_BUF");
  expect(p[0], bsd_fd::kPcNameMax, darwin::EINVAL_, 0, "a pipe: _PC_NAME_MAX is EINVAL");
  expect(p[0], bsd_fd::kPcMaxCanon, darwin::EINVAL_, 0, "a pipe: _PC_MAX_CANON is EINVAL");

  // A socket: the same two answers.
  int s[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, s) != 0) {
    perror("socketpair");
    return 2;
  }
  expect(s[0], bsd_fd::kPcPipeBuf, 0, bsd_fd::kPipeBuf, "a socket: _PC_PIPE_BUF");
  expect(s[0], bsd_fd::kPcNameMax, darwin::EINVAL_, 0, "a socket: _PC_NAME_MAX is EINVAL");

  // A FIFO is a vnode, not an anonymous pipe: the file system answers.
  char fifo[600];
  snprintf(fifo, sizeof fifo, "%s/fifo", root);
  if (mkfifo(fifo, 0600) != 0) {
    perror("mkfifo");
    return 2;
  }
  int ff = open(fifo, O_RDWR | O_NONBLOCK);
  if (ff < 0) {
    perror("open fifo");
    return 2;
  }
  expect(ff, bsd_fd::kPcNameMax, 0, 255, "a FIFO: _PC_NAME_MAX of its vnode");

  // A directory (a regular vnode).
  int dir = open(root, O_RDONLY | O_DIRECTORY);
  if (dir < 0) {
    perror("open dir");
    return 2;
  }
  expect(dir, bsd_fd::kPcPathMax, 0, 1024, "a directory: _PC_PATH_MAX");

  // No file system behind it: XNU's default is EINVAL.
  int ev = eventfd(0, 0);
  if (ev < 0) {
    perror("eventfd");
    return 2;
  }
  expect(ev, bsd_fd::kPcPipeBuf, darwin::EINVAL_, 0, "an eventfd: _PC_PIPE_BUF is EINVAL");
  expect(ev, bsd_fd::kPcNameMax, darwin::EINVAL_, 0, "an eventfd: _PC_NAME_MAX is EINVAL");

  // Not open: EBADF, before any name is looked at.
  close(p[0]);
  expect(p[0], bsd_fd::kPcPipeBuf, darwin::EBADF_, 0, "a closed descriptor: EBADF");

  // pathconf of a vnode.
  int64_t v = -1;
  check(bsd_fd::pathconf_vnode(bsd_fd::kPcNameMax, &v) == 0 && v == 255, "pathconf: _PC_NAME_MAX");
  check(bsd_fd::pathconf_vnode(bsd_fd::kPcPipeBuf, &v) == 0 && v == bsd_fd::kPipeBuf,
        "pathconf: _PC_PIPE_BUF");
  check(bsd_fd::pathconf_vnode(99, &v) == darwin::EINVAL_, "pathconf: an unknown name is EINVAL");

  close(p[1]);
  close(s[0]);
  close(s[1]);
  close(ff);
  close(dir);
  close(ev);
  unlink(fifo);
  rmdir(root);

  if (failures) {
    fprintf(stderr, "%d failed\n", failures);
    return 1;
  }
  printf("done\n");
  return 0;
}
