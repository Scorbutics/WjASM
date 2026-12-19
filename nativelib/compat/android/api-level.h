// Stand-in for bionic's <android/api-level.h> when graphics-path is built outside Android (wasm, the
// host): android_get_device_api_level() reads the value the program sets.
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
extern int harness_api_level;
static inline int android_get_device_api_level(void) { return harness_api_level; }
#ifdef __cplusplus
}
#endif
