// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the guest's vectored reads (kernel/bsd_io.cpp): readv scatters a file
// over its vectors, preadv reads at an offset and leaves the descriptor's where it
// was, and a pipe, which cannot seek, answers preadv ESPIPE as XNU's
// valid_for_random_access does. On a non-blocking pipe a read gives what it has (a
// partial count) or EAGAIN with nothing. A read into a page a CoW snapshot holds
// read-only fails EFAULT; prepare_write unprotects it and XNU's readv_uio goes again.
//   scripts/test-host.sh
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../kernel/bsd_io.h"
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

// What a CoW snapshot does to a guest page: it is mapped read-only though its logical
// protection allows writes. unprotect is memobj::prepare_write's undoing of that.
static uint8_t* held;
static size_t held_len;
static int prepare_calls;

static bool unprotect(uint64_t addr, uint64_t len) {
  ++prepare_calls;
  if (!held) return false;
  uint64_t lo = reinterpret_cast<uint64_t>(held);
  if (addr + len <= lo || addr >= lo + held_len) return false;
  return mprotect(held, held_len, PROT_READ | PROT_WRITE) == 0;
}

int main() {
  int err = 0;

  // A file of known bytes.
  char name[] = "/tmp/iotest.XXXXXX";
  int fd = mkstemp(name);
  if (fd < 0) {
    perror("mkstemp");
    return 2;
  }
  unlink(name);
  const char data[] = "abcdefghij";
  if (write(fd, data, sizeof data - 1) != sizeof data - 1) return 2;
  if (lseek(fd, 0, SEEK_SET) != 0) return 2;

  // readv scatters over the vectors in order, and moves the offset.
  char a[2] = {}, b[3] = {}, c[5] = {};
  iovec va[] = {{a, sizeof a}, {b, sizeof b}, {c, sizeof c}};
  check(bsd_io::readv(fd, va, 3, unprotect, &err) == 10, "readv reads every vector");
  check(!memcmp(a, "ab", 2) && !memcmp(b, "cde", 3) && !memcmp(c, "fghij", 5),
        "readv scatters in order");
  check(lseek(fd, 0, SEEK_CUR) == 10, "readv moves the offset");

  // preadv reads at the offset, and leaves the offset alone.
  check(lseek(fd, 0, SEEK_SET) == 0, "rewind");
  char d[4] = {}, e[6] = {};
  iovec vb[] = {{d, sizeof d}, {e, sizeof e}};
  check(bsd_io::preadv(fd, vb, 2, 2, unprotect, &err) == 8, "preadv reads at the offset");
  check(!memcmp(d, "cdef", 4) && !memcmp(e, "ghij", 4), "preadv scatters from the offset");
  check(lseek(fd, 0, SEEK_CUR) == 0, "preadv leaves the offset");

  // At the end, 0; a negative offset, EINVAL.
  char f[1] = {};
  iovec vc[] = {{f, sizeof f}};
  check(bsd_io::preadv(fd, vc, 1, 10, unprotect, &err) == 0, "preadv at the end is 0");
  err = 0;
  check(bsd_io::preadv(fd, vc, 1, -1, unprotect, &err) == -1 && err == darwin::EINVAL_,
        "preadv at a negative offset is EINVAL");

  // A pipe cannot seek: preadv is ESPIPE (XNU's valid_for_random_access), readv works.
  int p[2];
  if (pipe(p) != 0) return 2;
  err = 0;
  check(bsd_io::preadv(p[0], vc, 1, 0, unprotect, &err) == -1 && err == darwin::ESPIPE_,
        "preadv on a pipe is ESPIPE");
  check(write(p[1], "x", 1) == 1, "write a byte");
  check(bsd_io::readv(p[0], vc, 1, unprotect, &err) == 1 && f[0] == 'x', "readv on a pipe reads");

  // Non-blocking: what is there comes back as a partial count; nothing is EAGAIN.
  if (fcntl(p[0], F_SETFL, O_NONBLOCK) != 0) return 2;
  check(write(p[1], "hello", 5) == 5, "write five bytes");
  char g[2] = {}, h[10] = {};
  iovec vd[] = {{g, sizeof g}, {h, sizeof h}};
  check(bsd_io::readv(p[0], vd, 2, unprotect, &err) == 5, "a non-blocking read is what is there");
  check(!memcmp(g, "he", 2) && !memcmp(h, "llo", 3), "the partial read fills in order");
  err = 0;
  check(bsd_io::readv(p[0], vd, 2, unprotect, &err) == -1 && err == darwin::EAGAIN_,
        "an empty non-blocking pipe is EAGAIN");

  // A read into a page held read-only is EFAULT; prepare_write unprotects it and the
  // read goes again, as XNU's readv_uio does after a CoW fault.
  check(lseek(fd, 0, SEEK_SET) == 0, "rewind for the held page");
  held_len = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  held = static_cast<uint8_t*>(
      mmap(nullptr, held_len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  if (held == MAP_FAILED) return 2;
  if (mprotect(held, held_len, PROT_READ) != 0) return 2;
  char want[10] = {};
  iovec ve[] = {{held, sizeof want}};
  err = 0;
  check(bsd_io::readv(fd, ve, 1, nullptr, &err) == -1 && err == darwin::EFAULT_,
        "without prepare_write a held page is EFAULT");
  err = 0;
  prepare_calls = 0;
  check(bsd_io::readv(fd, ve, 1, unprotect, &err) == 10, "the read goes again after prepare_write");
  check(prepare_calls > 0, "prepare_write was asked");
  check(!memcmp(held, data, 10), "the data landed in the page");

  close(fd);
  close(p[0]);
  close(p[1]);
  munmap(held, held_len);
  if (failures) {
    fprintf(stderr, "iotest: %d failed\n", failures);
    return 1;
  }
  printf("iotest: all ok\n");
  return 0;
}
