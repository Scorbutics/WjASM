package androidx.graphics.path;

/** Stand-in with the native of androidx's ConicConverter (same class name and signature). */
public final class ConicConverter {
  public native int internalConicToQuadratics(float[] conic, int offset, float[] quads, float weight, float tolerance);
}
