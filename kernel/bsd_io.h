// SPDX-License-Identifier: GPL-3.0-or-later

// Guest vectored reads: readv and preadv over the host's, with XNU's retry for a
// guest buffer a CoW snapshot holds read-only.
#pragma once
#include <sys/types.h>
#include <sys/uio.h>

#include <cstdint>

namespace idroid::bsd_io {

// memobj::prepare_write: unprotects the CoW snapshot ranges overlapping [addr, addr +
// len) so that a host read may write there, and says whether any was (memobj.h).
using PrepareWrite = bool (*)(uint64_t addr, uint64_t len);

// readv(2) into the guest's iovec list. Returns the bytes read, or -1 with the
// Darwin errno in *err.
ssize_t readv(int fd, iovec* iov, int cnt, PrepareWrite prepare, int* err);

// preadv(2): as readv, at offset, leaving the descriptor's offset where it is.
ssize_t preadv(int fd, iovec* iov, int cnt, off_t offset, PrepareWrite prepare, int* err);

}  // namespace idroid::bsd_io
