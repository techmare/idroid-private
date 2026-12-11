// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of local (AF_UNIX) sockets through kernel/bsd_net.cpp (built for Android, run
// on the device, or on arm64 Linux): getsockopt(SO_TYPE / SO_ERROR) answers the socket's
// own, as XNU, instead of an advisory zero; and a bound socket's name comes back.
//   scripts/test-host.sh
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>

#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "gen/trap_names.inc"
#include "kevent.h"
#include "log.h"
#include "memobj.h"
#include "path.h"
#include "trap.h"

namespace idroid {
char g_exe_path[1024] = "/tests/host/localsock";
uint32_t g_log_mask = 0;
void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc(10, stderr);
}
namespace memobj {
bool prepare_write(uint64_t, uint64_t) { return false; }
}
namespace kevent {
void socket_connecting(int) {}
}
}  // namespace idroid

namespace idroid::trap {
bool net_call(int n, const uint64_t* a, Sys* out);
}

using namespace idroid;
using namespace idroid::gen;

// The guest's memory is the host's here, at an address in the guest range.
static uint8_t* gmem;
static uint64_t G(size_t off) { return reinterpret_cast<uint64_t>(gmem + off); }
template <typename T>
static T* P(size_t off) { return reinterpret_cast<T*>(gmem + off); }

constexpr size_t kOpt = 0, kLen = 256, kAddr = 512;
static int failures;

static void check(const char* what, bool ok) {
  printf("%s: %s\n", what, ok ? "ok" : "FAILED");
  if (!ok) ++failures;
}

static bool guest_map() {
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
  const uint64_t hints[] = {0x100000000ull, 0x200000000ull, 0x400000000ull, 0x800000000ull};
  for (uint64_t hint : hints) {
    void* p = mmap(reinterpret_cast<void*>(hint), 1 << 20, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != MAP_FAILED) {
      gmem = static_cast<uint8_t*>(p);
      return true;
    }
  }
  perror("mmap guest memory");
  return false;
}

static trap::Sys call(int n, std::initializer_list<uint64_t> args) {
  uint64_t a[8] = {};
  size_t i = 0;
  for (uint64_t v : args) a[i++] = v;
  trap::Sys r;
  if (!trap::net_call(n, a, &r)) return trap::Sys::fail(-1);
  return r;
}

// getsockopt of an int option with a buffer of `room` bytes; *value is what the kernel
// wrote, *out_len what it said it wrote.
static int get_option(int fd, int level, int opt, socklen_t room, int* value, socklen_t* out_len) {
  *P<socklen_t>(kLen) = room;
  memset(P<void>(kOpt), 0xaa, sizeof(int));
  trap::Sys r = call(B_getsockopt, {static_cast<uint64_t>(fd), static_cast<uint64_t>(level),
                                   static_cast<uint64_t>(opt), G(kOpt), G(kLen)});
  *out_len = *P<socklen_t>(kLen);
  memcpy(value, P<void>(kOpt), sizeof *value);
  return r.err;
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  if (!guest_map()) return 1;
  char root[] = "/tmp/idroid-localsock-XXXXXX";
  if (!mkdtemp(root)) {
    perror("mkdtemp");
    return 1;
  }
  path::set_root(root);

  int stream = static_cast<int>(call(B_socket, {1, SOCK_STREAM, 0}).v0);
  int dgram = static_cast<int>(call(B_socket, {1, SOCK_DGRAM, 0}).v0);
  check("socket(AF_UNIX, SOCK_STREAM)", stream >= 0);
  check("socket(AF_UNIX, SOCK_DGRAM)", dgram >= 0);

  int value = 0;
  socklen_t len = 0;
  check("SO_TYPE of a local stream socket is SOCK_STREAM",
        get_option(stream, 0xffff, 0x1008, sizeof value, &value, &len) == 0 &&
            value == SOCK_STREAM && len == sizeof value);
  check("SO_TYPE of a local datagram socket is SOCK_DGRAM",
        get_option(dgram, 0xffff, 0x1008, sizeof value, &value, &len) == 0 &&
            value == SOCK_DGRAM && len == sizeof value);
  check("SO_ERROR of a new local socket is 0",
        get_option(stream, 0xffff, 0x1007, sizeof value, &value, &len) == 0 && value == 0 &&
            len == sizeof value);

  // As XNU's sooptcopyout: at most the int asked for, and the length says how much.
  uint16_t half = 0;
  get_option(dgram, 0xffff, 0x1008, 2, &value, &len);
  memcpy(&half, P<void>(kOpt), sizeof half);
  check("SO_TYPE in 2 bytes says 2, truncated", len == 2 && half == SOCK_DGRAM);
  get_option(dgram, 0xffff, 0x1008, 8, &value, &len);
  check("SO_TYPE in 8 bytes says 4", len == sizeof value && value == SOCK_DGRAM);

  // An Internet socket's answer is unchanged.
  int inet = static_cast<int>(call(B_socket, {2, SOCK_DGRAM, 0}).v0);
  check("SO_TYPE of an Internet datagram socket is SOCK_DGRAM",
        inet >= 0 && get_option(inet, 0xffff, 0x1008, sizeof value, &value, &len) == 0 &&
            value == SOCK_DGRAM);

  // A bound local socket's name comes back as the guest path (address conversion).
  struct Sun {
    uint8_t len;
    uint8_t family;
    char path[104];
  };
  mkdir((std::string(root) + "/var").c_str(), 0755);
  mkdir((std::string(root) + "/var/run").c_str(), 0755);
  const char* name = "/var/run/localsock.sock";
  Sun* sun = P<Sun>(kAddr);
  memset(sun, 0, sizeof *sun);
  sun->len = static_cast<uint8_t>(2 + strlen(name) + 1);
  sun->family = 1;
  memcpy(sun->path, name, strlen(name));
  check("bind a local socket",
        call(B_bind, {static_cast<uint64_t>(stream), G(kAddr),
                      static_cast<uint64_t>(sun->len)}).err == 0);
  *P<socklen_t>(kLen) = sizeof(Sun);
  memset(sun, 0, sizeof *sun);
  check("getsockname of a bound local socket",
        call(B_getsockname, {static_cast<uint64_t>(stream), G(kAddr), G(kLen)}).err == 0);
  check("its name is the bound path",
        *P<socklen_t>(kLen) == 2 + strlen(name) + 1 && sun->len == 2 + strlen(name) + 1 &&
            sun->family == 1 && strncmp(sun->path, name, strlen(name)) == 0);

  printf(failures ? "FAILED\n" : "done\n");
  return failures != 0;
}
