// The snapshot runtime's Java side (snap/snap_jni.c).
class Snap {
  static native int take();
  static native int generation();
}
