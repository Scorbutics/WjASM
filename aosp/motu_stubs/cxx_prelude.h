// motu wasm build, force-included in every C++ file: headers AOSP code reaches through other headers
// with the libc++ it ships, and that emscripten's libc++ no longer includes transitively.
#pragma once
#include <algorithm>
#include <cmath>
#include <iterator>
#include <memory>
#include <type_traits>
#include <utility>
