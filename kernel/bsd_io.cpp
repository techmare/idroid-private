// SPDX-License-Identifier: GPL-3.0-or-later

// readv and preadv into guest memory. The guest's iovec list and its buffers are this
// process's memory, so the host's readv/preadv do the scatter; what is left is the
// fault XNU retries: a read into a page a CoW snapshot holds read-only fails EFAULT
// until prepare_write unprotects it (memobj.h), and then the read goes again.
#include "bsd_io.h"

#include <unistd.h>

#include <cerrno>

#include "darwin.h"

namespace idroid::bsd_io {
namespace d = idroid::darwin;

namespace {

// XNU's UIO_MAXIOV: the most vectors one call takes.
constexpr int kMaxIov = 1024;

ssize_t vectored(int fd, iovec* iov, int cnt, bool positioned, off_t offset,
                 PrepareWrite prepare, int* err) {
  auto once = [&] {
    return positioned ? ::preadv(fd, iov, cnt, offset) : ::readv(fd, iov, cnt);
  };
  ssize_t r = once();
  if (r < 0 && errno == EFAULT && prepare && cnt > 0 && cnt <= kMaxIov) {
    bool hit = false;
    for (int i = 0; i < cnt; ++i) {
      uint64_t base = reinterpret_cast<uint64_t>(iov[i].iov_base);
      if (iov[i].iov_len && prepare(base, iov[i].iov_len)) hit = true;
    }
    if (hit) r = once();
  }
  if (r < 0) {
    *err = d::err(errno);
    return -1;
  }
  return r;
}

}  // namespace

ssize_t readv(int fd, iovec* iov, int cnt, PrepareWrite prepare, int* err) {
  return vectored(fd, iov, cnt, false, 0, prepare, err);
}

ssize_t preadv(int fd, iovec* iov, int cnt, off_t offset, PrepareWrite prepare, int* err) {
  return vectored(fd, iov, cnt, true, offset, prepare, err);
}

}  // namespace idroid::bsd_io
