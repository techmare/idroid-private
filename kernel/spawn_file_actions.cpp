// SPDX-License-Identifier: GPL-3.0-or-later

#include "spawn_file_actions.h"

#include <fcntl.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>

#include "darwin.h"
#include "log.h"
#include "path.h"

namespace idroid::spawn {
namespace {

namespace d = idroid::darwin;

// XNU's _posix_spawn_file_actions and _psfa_action_t: the allocation and action counts,
// then per action its type, descriptor and arguments (a path is PATH_MAX bytes).
constexpr int kActionSize = 1040;
constexpr int kMaxActions = 256;  // a job's list is short; the rest would be a runaway guest
constexpr int kMaxFd = 1024;

enum : int {
  kOpen = 0,
  kClose = 1,
  kDup2 = 2,
  kInherit = 3,
  kFileportDup2 = 4,
  kChdir = 5,
  kFchdir = 6,
};

}  // namespace

void apply_file_actions(const void* actions, bool cloexec_default, int log_fd) {
  bool keep[kMaxFd] = {};
  if (actions) {
    int count;
    memcpy(&count, static_cast<const uint8_t*>(actions) + 4, 4);
    for (int i = 0; i < count && i < kMaxActions; ++i) {
      const uint8_t* act = static_cast<const uint8_t*>(actions) + 8 + i * kActionSize;
      int type, fd;
      memcpy(&type, act, 4);
      memcpy(&fd, act + 4, 4);
      // What the action names for inheritance: the descriptor it creates or hands on.
      // XNU marks open's, dup2's new one and inherit's; close closes one, and chdir and
      // fchdir only use theirs (kern_exec.c: "Although PSFA_FCHDIR does have a file
      // descriptor, it is not *creating* one, thus we do not automatically mark it for
      // inheritance"). Marking by the union's descriptor instead would keep whatever a
      // chdir action leaves there - its path is the union's other member - and leak
      // that descriptor into the child.
      switch (type) {
        case kOpen:
        case kInherit:
          if (fd >= 0 && fd < kMaxFd) keep[fd] = true;
          break;
        case kDup2: {
          int nfd;
          memcpy(&nfd, act + 8, 4);
          if (nfd >= 0 && nfd < kMaxFd) keep[nfd] = true;
          break;
        }
        default: break;
      }
      switch (type) {
        case kOpen: {
          int oflag;
          uint16_t mode;
          memcpy(&oflag, act + 8, 4);
          memcpy(&mode, act + 12, 2);
          char hp[path::kMax];
          if (path::resolve(reinterpret_cast<const char*>(act + 14), !(oflag & d::O_NOFOLLOW_), hp) == 0) {
            int nfd = open(hp, d::open_flags_to_linux(oflag), mode);
            if (nfd >= 0 && nfd != fd) {
              dup2(nfd, fd);
              close(nfd);
            }
          }
          break;
        }
        case kClose: close(fd); break;
        case kDup2: {
          int nfd;
          memcpy(&nfd, act + 8, 4);
          dup2(fd, nfd);
          break;
        }
        case kInherit: {
          int fl = fcntl(fd, F_GETFD);
          if (fl >= 0) fcntl(fd, F_SETFD, fl & ~FD_CLOEXEC);
          break;
        }
        case kChdir: path::chdir(reinterpret_cast<const char*>(act + 8)); break;
        default: ILOG(kMissing, "posix_spawn file action %d", type); break;
      }
    }
  }
  if (!cloexec_default) return;
  for (int fd = 0; fd < kMaxFd; ++fd)
    if (!keep[fd] && fd != log_fd) close(fd);
}

}  // namespace idroid::spawn
