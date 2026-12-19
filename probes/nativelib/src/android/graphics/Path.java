package android.graphics;

/** Stand-in for android.graphics.Path: graphics-path's JNI_OnLoad looks up its mNativePath. */
public class Path {
  public long mNativePath;
}
