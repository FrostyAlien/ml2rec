#pragma once

#include <cstddef>

#if defined(__clang__) && defined(_LIBCPP_VERSION)
#define ML2REC_ATTRIBUTE(x) __attribute__((x))
#else
#define ML2REC_ATTRIBUTE(x)
#endif

#define GUARDED_BY(m) ML2REC_ATTRIBUTE(guarded_by(m))
#define PT_GUARDED_BY(m) ML2REC_ATTRIBUTE(pt_guarded_by(m))
#define REQUIRES(...) ML2REC_ATTRIBUTE(requires_capability(__VA_ARGS__))
#define REQUIRES_SHARED(...) ML2REC_ATTRIBUTE(requires_shared_capability(__VA_ARGS__))
#define ACQUIRED_BEFORE(...) ML2REC_ATTRIBUTE(acquired_before(__VA_ARGS__))
#define CAPABILITY(name) ML2REC_ATTRIBUTE(capability(name))
#define SCOPED_CAPABILITY ML2REC_ATTRIBUTE(scoped_lockable)
#define ACQUIRE_SHARED(m) ML2REC_ATTRIBUTE(acquire_shared_capability(m))
#define RELEASE() ML2REC_ATTRIBUTE(release_capability())
#define NO_THREAD_SAFETY_ANALYSIS ML2REC_ATTRIBUTE(no_thread_safety_analysis)
