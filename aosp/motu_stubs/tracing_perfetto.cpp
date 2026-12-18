// motu: libtracing_perfetto without perfetto. Every call reports that perfetto is not the tracer, so
// callers fall back to atrace, which on the host does nothing.
#include "tracing_perfetto.h"

namespace tracing_perfetto {
void registerWithPerfetto(bool) {}
Result traceBegin(uint64_t, const char*) { return Result::NOT_SUPPORTED; }
Result traceEnd(uint64_t) { return Result::NOT_SUPPORTED; }
Result traceAsyncBegin(uint64_t, const char*, int32_t) { return Result::NOT_SUPPORTED; }
Result traceAsyncEnd(uint64_t, const char*, int32_t) { return Result::NOT_SUPPORTED; }
Result traceAsyncBeginForTrack(uint64_t, const char*, const char*, int32_t) { return Result::NOT_SUPPORTED; }
Result traceAsyncEndForTrack(uint64_t, const char*, int32_t) { return Result::NOT_SUPPORTED; }
Result traceInstant(uint64_t, const char*) { return Result::NOT_SUPPORTED; }
Result traceInstantForTrack(uint64_t, const char*, const char*) { return Result::NOT_SUPPORTED; }
Result traceCounter(uint64_t, const char*, int64_t) { return Result::NOT_SUPPORTED; }
bool isTagEnabled(uint64_t) { return false; }
}  // namespace tracing_perfetto
