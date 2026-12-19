package androidx.graphics.path;

/** Stand-in with the natives of androidx's PathIteratorPreApi34Impl (same class name and signatures). */
public final class PathIteratorPreApi34Impl {
  public native long createInternalPathIterator(android.graphics.Path path, int conicEvaluation, float tolerance);
  public native void destroyInternalPathIterator(long it);
  public native boolean internalPathIteratorHasNext(long it);
  public native int internalPathIteratorNext(long it, float[] points, int offset);
  public native int internalPathIteratorPeek(long it);
  public native int internalPathIteratorRawSize(long it);
  public native int internalPathIteratorSize(long it);
}
