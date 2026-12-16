// Thread-local allocation guardrails for hot-path tests.
// no_alloc.cpp must be compiled directly into the test executable (never a static archive)
// so the linker always binds its global operator new/delete replacements.
#pragma once

#include <cstddef>

namespace ml2rec::test {

// True unless the sanitizer runtime exports strong global operator new/delete (Linux TSan).
bool allocatorHooksActive();

// Counts global operator new/new[] calls on the calling thread for its lifetime.
class ScopedNoAlloc {
 public:
  ScopedNoAlloc();
  ~ScopedNoAlloc();

  ScopedNoAlloc(const ScopedNoAlloc&) = delete;
  ScopedNoAlloc& operator=(const ScopedNoAlloc&) = delete;

  size_t allocations() const;

 private:
  size_t startCount_ = 0;
};

// Causes global operator new/new[] on the calling thread to fail with bad_alloc / nullptr.
class ScopedNoMemory {
 public:
  ScopedNoMemory();
  ~ScopedNoMemory();

  ScopedNoMemory(const ScopedNoMemory&) = delete;
  ScopedNoMemory& operator=(const ScopedNoMemory&) = delete;

 private:
  bool prev_ = false;
};

}  // namespace ml2rec::test
