// SPDX-License-Identifier: GPL-3.0-or-later

// File-descriptor BSD calls (kernel/bsd_fd.cpp), kept apart from the arm64 trap layer
// so tests/host can run them.
#pragma once
#include <cstddef>
#include <cstdint>

namespace idroid::bsd_fd {

// getdirentries64(2): reads fd's directory entries into out (cap bytes), each packed as
// Darwin's struct dirent (64-bit inode). base, when given, is set to the directory
// offset the block starts at - XNU's basep, which libc's telldir cookies are fixed up
// from. Returns the byte count, or -1 with *err a Darwin errno.
int64_t getdirentries64(int fd, uint8_t* out, size_t cap, int64_t* base, int* err);

// pathconf(2) and fpathconf(2) names (Darwin's unistd.h).
enum : int {
  kPcLinkMax = 1, kPcMaxCanon = 2, kPcMaxInput = 3, kPcNameMax = 4, kPcPathMax = 5,
  kPcPipeBuf = 6, kPcChownRestricted = 7, kPcNoTrunc = 8, kPcVdisable = 9,
  kPcNameCharsMax = 10, kPcCaseSensitive = 11, kPcCasePreserving = 12,
  kPcExtendedSecurity = 13, kPcAuthOpaque = 14,
};

// PIPE_BUF (Darwin's limits.h): the largest write a pipe takes atomically.
inline constexpr int64_t kPipeBuf = 512;

// fpathconf(2) of fd. XNU's sys_fpathconf (kern_descrip.c) looks the descriptor up
// first, so one that is not open is EBADF; a pipe or a socket answers only
// _PC_PIPE_BUF and is EINVAL for every other name; a vnode asks its file system.
// Returns 0 and *value, or a Darwin errno.
int fpathconf_answer(int fd, int name, int64_t* value);

// pathconf(2) of a path that resolved to a vnode: the file system's answer, as far as
// ikernel keeps it. Returns 0 and *value, or a Darwin errno.
int pathconf_vnode(int name, int64_t* value);

}  // namespace idroid::bsd_fd
