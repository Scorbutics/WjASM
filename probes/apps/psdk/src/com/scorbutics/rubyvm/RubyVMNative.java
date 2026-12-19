package com.scorbutics.rubyvm;

// A stand-in for embedded-ruby-vm's class, with native methods its library exports.
public class RubyVMNative {
  public static native long createInterpreter(String appPath, String rubyBaseDir, String nativeLibs, JNILogListener l);
  public static native long createScript(String content);
  public static native void destroyScript(long script);
  public static native void enqueueScript(long interpreter, long script, CompletionCallback callback);
}
