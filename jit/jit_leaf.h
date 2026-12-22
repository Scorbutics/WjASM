// What compiled code calls for JDK methods with a fixed meaning (vmIntrinsics.hpp) that are loops over arrays:
// HotSpot has stubs for them. LEAVES: they never park, throw, allocate or let a GC run, so compiled code calls
// them (through the function table) with raw references and has nothing to spill (jit/translate_intrinsics.inc).
// Arrays are given by their address: length at +8, elements at +12 (long[] at +16), which
// jit_intrinsics.inline.hpp checks against HotSpot's layout. The ranges are checked by the Java callers, as for
// HotSpot's stubs; jit/test/leaf.cpp compares each with the Java code it stands for, transcribed.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t wjit_ref;  // a reference: an address, or 0 (native tests: an offset from wjit_leaf_base)

// A leaf takes 6 ints, unused ones 0.
int wjit_equals_bytes(wjit_ref a, wjit_ref b, int, int, int, int);                       // StringLatin1.equals0
int wjit_array_equals(wjit_ref a, wjit_ref b, int, int, int, int);                       // Arrays.equals(byte[] / char[], ...), nulls too
int wjit_compare_latin1(wjit_ref a, wjit_ref b, int, int, int, int);                     // StringLatin1.compareTo0
int wjit_compare_utf16(wjit_ref a, wjit_ref b, int, int, int, int);                      // StringUTF16.compareTo0
int wjit_index_of_byte(wjit_ref a, int ch, int from, int max, int, int);                 // StringLatin1.indexOfChar0
int wjit_index_of_char(wjit_ref a, int ch, int from, int max, int, int);                 // StringUTF16.indexOfChar0
int wjit_index_of_latin1(wjit_ref a, int a_to, wjit_ref b, int b_to, int from, int);     // StringLatin1.indexOf0
int wjit_inflate(wjit_ref src, int src_off, wjit_ref dst, int dst_off, int len, int);    // StringLatin1.inflate0: 1
int wjit_compress(wjit_ref src, int src_off, wjit_ref dst, int dst_off, int len, int);   // StringUTF16.compress0, encodeISOArray0
int wjit_encode_ascii(wjit_ref src, int src_off, wjit_ref dst, int dst_off, int len, int);  // StringCoding.encodeAsciiArray0
int wjit_get_chars(wjit_ref src, int begin, int end, wjit_ref dst, int dst_begin, int);  // StringUTF16.getChars0: 1
int wjit_count_positives(wjit_ref a, int off, int len, int, int, int);                   // StringCoding.countPositives0
int wjit_hash_code(wjit_ref a, int from, int len, int h, int basic_type, int);           // ArraysSupport.vectorizedHashCode
int wjit_mismatch(wjit_ref a, int a_off, wjit_ref b, int b_off, int len, int shift);  // ArraysSupport.vectorizedMismatch
int wjit_crc32(int crc, int b, int, int, int, int);                                      // CRC32.update
int wjit_crc32_bytes(int crc, wjit_ref b, int off, int len, int, int);                   // CRC32.updateBytes
int wjit_crc32_memory(int crc, int address, int off, int len, int, int);                 // CRC32.updateByteBuffer
int wjit_crc32c_bytes(int crc, wjit_ref b, int off, int end, int, int);                  // CRC32C.updateBytes
int wjit_crc32c_memory(int crc, int address, int off, int end, int, int);                // CRC32C.updateDirectByteBuffer

// n bytes, the ranges overlapping or not, no element of up to 8 bytes torn when both ranges are aligned to it.
void wjit_move(uint8_t* to, const uint8_t* from, uint32_t n);

#ifndef __wasm__
extern uint8_t* wjit_leaf_base;
#endif

#ifdef __cplusplus
}
#endif
