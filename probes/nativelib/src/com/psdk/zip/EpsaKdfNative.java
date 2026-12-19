package com.psdk.zip;

// A stand-in for PSDK's class, with the native method its libepsakdf.so exports
// (Java_com_psdk_zip_EpsaKdfNative_deriveV4Native).
public class EpsaKdfNative {
  public native byte[] deriveV4Native(byte[] cert, byte[] buildId, int version);
}
