import java.io.FileOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.Enumeration;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;
import org.robolectric.internal.bytecode.MotuClassFix;
import org.robolectric.internal.bytecode.MotuDirect;

/**
 * Staging, on the desktop JDK: runs MotuClassFix over every class of the android-all jar once, so the
 * browser's sandbox loader need not (~6 s of a CheerpJ boot). Writes META-INF/MOTU-PREFIXED, which
 * the loader checks for, holding how many delegators were rewritten.
 *
 * <p>usage: MotuPrefix in.jar out.jar
 */
public final class MotuPrefix {
  public static void main(String[] args) throws Exception {
    long start = System.nanoTime();
    int classes = 0;
    try (ZipFile in = new ZipFile(args[0]);
        ZipOutputStream out = new ZipOutputStream(new FileOutputStream(args[1]))) {
      for (Enumeration<? extends ZipEntry> e = in.entries(); e.hasMoreElements(); ) {
        ZipEntry entry = e.nextElement();
        byte[] bytes;
        try (InputStream s = in.getInputStream(entry)) {
          bytes = s.readAllBytes();
        }
        if (entry.getName().endsWith(".class")) {
          bytes = MotuClassFix.fix(bytes);
          classes++;
        }
        out.putNextEntry(new ZipEntry(entry.getName()));
        out.write(bytes);
        out.closeEntry();
      }
      out.putNextEntry(new ZipEntry("META-INF/MOTU-PREFIXED"));
      out.write(Long.toString(MotuDirect.rewrittenMethods).getBytes(StandardCharsets.UTF_8));
      out.closeEntry();
    }
    System.out.println("prefixed " + classes + " classes (" + MotuClassFix.fixed + " changed, "
        + MotuDirect.rewrittenMethods + " delegators) in " + (System.nanoTime() - start) / 1_000_000 + " ms");
  }
}
