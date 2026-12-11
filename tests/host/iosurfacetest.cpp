// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of IOSurface (kernel/iosurface.cpp): a surface made, looked up, locked and
// released; and the part of the surface RAM a surface keeps while the GPU's host still
// uses it, which the next surface gets back once the host has let go.
//   scripts/test-host.sh
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../../kernel/gpu.h"
#include "../../kernel/iosurface.h"
#include "../../kernel/ipc.h"
#include "../../kernel/log.h"
#include "../../kernel/path.h"
#include "../../kernel/shm.h"
#include "../../kernel/vm.h"

namespace idroid {
char g_exe_path[1024] = "/host/iosurfacetest";
uint32_t g_log_mask = 0;
void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc(10, stderr);
}
void vlogf(const char* fmt, va_list ap) { vfprintf(stderr, fmt, ap); }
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

namespace {
int g_ram_fd = -1;
uint64_t g_ram_size = 0x10000;  // two surfaces of this test
bool g_gone = false;           // whether the GPU's host has let go of the surface
char g_shm_dir[512] = "/tmp";
int g_failures = 0;
}  // namespace

// The rest of ikernel that kernel/iosurface.cpp borrows from, as the test needs it: a
// surface RAM file, a shm dir, an arena of the process's own, and a guest address space.
namespace idroid::gpu {
bool surface_ram(int* fd, uint64_t* size) {
  if (g_ram_fd < 0) return false;
  *fd = g_ram_fd;
  *size = g_ram_size;
  return true;
}
void surface_lock(uint32_t, bool) {}
bool surface_gone(uint32_t) { return g_gone; }
}  // namespace idroid::gpu

namespace idroid::ipc {
mig::Kobj kobject_of(uint32_t, uint64_t* data) {
  if (data) *data = 0;
  return mig::Kobj::kNone;
}
uint32_t kobject_port(mig::Kobj, uint64_t) { return 0x800; }
}  // namespace idroid::ipc

namespace idroid::path {
const char* shm_dir() { return g_shm_dir; }
}  // namespace idroid::path

namespace idroid::shm {
void* alloc(size_t n) { return calloc(1, n); }
void free(void* p) { ::free(p); }
void Lock::lock() {
  while (s_.exchange(1, std::memory_order_acquire)) {}
}
void Lock::unlock() { s_.store(0, std::memory_order_release); }
}  // namespace idroid::shm

namespace idroid::vm {
uint64_t allocate(uint64_t len, uint64_t, uint64_t) {
  void* p = mmap(nullptr, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  return p == MAP_FAILED ? 0 : reinterpret_cast<uint64_t>(p);
}
void release(uint64_t addr, uint64_t len) { munmap(reinterpret_cast<void*>(addr), len); }
}  // namespace idroid::vm

namespace {

struct Made {
  uint32_t id;
  uint64_t state;  // this process's mapping of the surface's state page
};

uint32_t u32(const std::vector<uint8_t>& v, size_t off) {
  uint32_t x;
  memcpy(&x, v.data() + off, 4);
  return x;
}
uint64_t u64(const std::vector<uint8_t>& v, size_t off) {
  uint64_t x;
  memcpy(&x, v.data() + off, 8);
  return x;
}

Made make(uint64_t width, uint64_t height) {
  iosurface::Props p{};
  p.width = width;
  p.height = height;
  std::vector<uint64_t> out;
  std::vector<uint8_t> data;
  if (iosurface::method(0, {0}, "", &p, out, data) != 0 || data.size() < 0x20) return {0, 0};
  return {u32(data, 0x18), u64(data, 0x08)};
}

// The framework's end of a client: trap 5 until it has no reference left.
void release(uint32_t id) {
  uint64_t args[3] = {id, 0, 0};
  while (iosurface::trap(5, args) == 0) {}
}

#define CHECK(cond)                                       \
  do {                                                    \
    if (!(cond)) {                                        \
      ++g_failures;                                       \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                     \
  } while (0)

}  // namespace

int main(int argc, char** argv) {
  (void)argc;
  // The shared memory files go beside the binary: writable wherever it runs.
  if (argv[0]) {
    snprintf(g_shm_dir, sizeof g_shm_dir, "%s", argv[0]);
    char* slash = strrchr(g_shm_dir, '/');
    if (slash) slash[1] = 0;
    else snprintf(g_shm_dir, sizeof g_shm_dir, ".");
  }
  strncat(g_shm_dir, "/iosurf-shm", sizeof g_shm_dir - strlen(g_shm_dir) - 1);
  mkdir(g_shm_dir, 0777);
  char ram[600];
  snprintf(ram, sizeof ram, "%s/ram", g_shm_dir);
  g_ram_fd = open(ram, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (g_ram_fd < 0 || ftruncate(g_ram_fd, static_cast<off_t>(g_ram_size)) != 0) {
    puts("no surface RAM file");
    return 1;
  }
  iosurface::init();

  // A surface: made, its seed changed by a write unlock and not by a read one.
  Made a = make(64, 64);
  CHECK(a.id != 0);
  uint32_t seed = 0;
  uint64_t lock_w[3] = {a.id, 0, reinterpret_cast<uint64_t>(&seed)};
  uint64_t lock_r[3] = {a.id, 1, reinterpret_cast<uint64_t>(&seed)};
  CHECK(iosurface::trap(2, lock_w) == 0);
  CHECK(seed == 1);
  CHECK(iosurface::trap(3, lock_w) == 0);
  CHECK(seed == 2);
  CHECK(iosurface::trap(2, lock_r) == 0);
  CHECK(seed == 2);
  CHECK(iosurface::trap(3, lock_r) == 0);
  CHECK(seed == 2);

  // Looked up by id: the same surface.
  {
    std::vector<uint64_t> out;
    std::vector<uint8_t> data;
    CHECK(iosurface::method(4, {a.id}, "", nullptr, out, data) == 0);
    CHECK(!data.empty() && u32(data, 0x18) == a.id);
  }

  // Its part of the surface RAM: the first, its pixels after its state page.
  uint64_t at = 0, length = 0;
  CHECK(iosurface::pages_for_gpu(a.id, a.state + vm::kPage, vm::kPage, &at, &length));
  CHECK(at == vm::kPage && length == vm::kPage);

  // Released while the GPU's host still uses it: the part is not given to the next surface.
  release(a.id);
  Made b = make(64, 64);
  CHECK(b.id != 0);
  CHECK(iosurface::pages_for_gpu(b.id, b.state + vm::kPage, vm::kPage, &at, &length));
  CHECK(at == 3 * vm::kPage);

  // The host lets go: with no room left, the next surface gets the part back, zeroed.
  g_gone = true;
  Made c = make(64, 64);
  CHECK(c.id != 0);
  CHECK(iosurface::pages_for_gpu(c.id, c.state + vm::kPage, vm::kPage, &at, &length));
  CHECK(at == vm::kPage);
  uint64_t registry = 0;
  CHECK(pread(g_ram_fd, &registry, sizeof registry, 0) == static_cast<ssize_t>(sizeof registry));
  CHECK(registry == 0x100001000ull + c.id);

  release(b.id);
  release(c.id);
  close(g_ram_fd);
  unlink(ram);
  rmdir(g_shm_dir);
  puts(g_failures ? "FAILED" : "done");
  return g_failures != 0;
}
