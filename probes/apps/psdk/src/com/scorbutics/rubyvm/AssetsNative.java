package com.scorbutics.rubyvm;

// A stand-in for embedded-ruby-vm's class, with native methods its library exports.
public class AssetsNative {
  public static native int extractEmbeddedFiles(String installDir);
  public static native String bootstrap(String installDir);
  public static native void setAndroidAppDataDir(String dir);
}
