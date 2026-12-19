package dev.motu.android;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.UncheckedIOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.nio.file.StandardOpenOption;

/**
 * WjASM (robo/page-patches, PAGE=1): the natives of motu's page transport (PageTransport.kt), in Java,
 * so the renderer hands its frames over RAW, as it does to CheerpJ's page, instead of encoding a PNG,
 * hashing it and base64-ing it in the JVM and printing it on stdout (most of a live frame's time).
 *
 * Requests still come on stdin and replies still go out as "NRP " lines (small, and what the Node runner
 * reads). A frame is one record written to /dev/motu-frames, a device the page registers and reads on its
 * main thread: "MFRM" kind seq width height length (little-endian ints), then the pixels. Opened per
 * frame, so no snapshot ever holds it open.
 *
 * Same shape as the Kotlin object it replaces (static methods, INSTANCE), first on the classpath.
 */
public final class PageBridge {
    public static final PageBridge INSTANCE = new PageBridge();

    private PageBridge() {}

    private static final Path FRAMES = Paths.get("/dev/motu-frames");
    private static final Path GL = Paths.get("/dev/motu-gl");
    private static final int MAGIC = 0x4D52464D; // "MFRM"
    private static final BufferedReader IN = new BufferedReader(new InputStreamReader(System.in, StandardCharsets.UTF_8));
    private static ByteBuffer out = ByteBuffer.allocateDirect(0);

    public static String poll() {
        try {
            while (true) {
                String line = IN.readLine();
                if (line == null) { Thread.sleep(Long.MAX_VALUE); continue; } // input closed: nothing more comes
                if (!line.isBlank()) return line;
            }
        } catch (IOException e) {
            throw new UncheckedIOException(e);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            throw new IllegalStateException(e);
        }
    }

    public static void send(String message) {
        synchronized (System.out) {
            System.out.println("NRP " + message);
            System.out.flush();
        }
    }

    /** Unpremultiplied 0xAARRGGBB, a picture a reply names. */
    public static void frame(int seq, String slot, int width, int height, int[] pixels) {
        write(1, seq, width, height, pixels, null);
    }

    /** A live frame: the surface's pixels, BGRA in memory, premultiplied (the window is opaque). */
    public static void frameRgba(int seq, int width, int height, int[] rgba) {
        write(2, seq, width, height, rgba, null);
    }

    public static void frameBytes(int seq, int width, int height, byte[] bytes) {
        write(3, seq, width, height, null, bytes);
    }

    /**
     * Whether the live view's renderer, made next, draws on the GPU: asked of the page (/dev/motu-gl,
     * snap/frames-device.js), which arms that pipeline when it answers yes. Its frames then reach the
     * page from hwui's render thread, and a tick names them "gl". No device (the Node runner): no.
     */
    public static boolean liveOnCanvas() {
        try (java.io.InputStream in = java.nio.file.Files.newInputStream(GL)) {
            return in.read() == '1';
        } catch (IOException | RuntimeException e) {
            return false;
        }
    }

    public static void mark(String phase) {}

    private static synchronized void write(int kind, int seq, int width, int height, int[] ints, byte[] bytes) {
        int n = ints != null ? ints.length * 4 : bytes.length;
        if (out.capacity() < 24 + n) out = ByteBuffer.allocateDirect(24 + n);
        out.clear();
        out.order(ByteOrder.LITTLE_ENDIAN);
        out.putInt(MAGIC).putInt(kind).putInt(seq).putInt(width).putInt(height).putInt(n);
        // One bulk copy each (no loop over pixels in the JVM).
        if (ints != null) out.asIntBuffer().put(ints);
        else out.put(bytes);
        out.position(24 + n);
        out.flip();
        try (FileChannel c = FileChannel.open(FRAMES, StandardOpenOption.WRITE)) {
            while (out.hasRemaining()) c.write(out);
        } catch (IOException e) {
            throw new UncheckedIOException(e);
        }
    }
}
