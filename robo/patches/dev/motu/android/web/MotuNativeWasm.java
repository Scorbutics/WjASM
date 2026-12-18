package dev.motu.android.web;

/**
 * The browser's System.load for Robolectric's native runtime: the page (aosp-wasm/jni/motu_jni.mjs)
 * instantiates AOSP's libandroid_runtime compiled to WebAssembly and runs its JNI_OnLoad, resolving
 * classes through {@code loader} — the sandbox's, which is the one that holds the framework classes the
 * library registers its natives on.
 */
public final class MotuNativeWasm {
  private MotuNativeWasm() {}

  /** JNI_OnLoad's result (a JNI version), or a negative number when it failed. */
  public static native int load(ClassLoader loader);
}
