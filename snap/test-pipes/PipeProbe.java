// An open pipe through a snapshot: bytes written before it are read after it, both ends still work, and an
// end closed before it is still closed (the reader sees the end of the stream).
// Once it is ready it waits for a line on its standard input: plugin.js snapshots there, or lets it go on.
import java.nio.ByteBuffer;
import java.nio.channels.Pipe;

public class PipeProbe {
  static String read(Pipe p) throws Exception {
    ByteBuffer b = ByteBuffer.allocate(64);
    int n = p.source().read(b);
    return n < 0 ? "end" : new String(b.array(), 0, n);
  }
  public static void main(String[] a) throws Exception {
    Pipe both = Pipe.open(), shut = Pipe.open();
    both.sink().write(ByteBuffer.wrap("before".getBytes()));
    shut.sink().write(ByteBuffer.wrap("last".getBytes()));
    shut.sink().close();
    System.out.println("ready");
    System.in.read();
    System.out.println("pipe: " + read(both));
    both.sink().write(ByteBuffer.wrap("after".getBytes()));
    System.out.println("pipe: " + read(both));
    System.out.println("pipe: " + read(shut) + ", " + read(shut));
    System.exit(0);
  }
}
