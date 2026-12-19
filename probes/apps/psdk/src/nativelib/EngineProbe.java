package nativelib;

import com.scorbutics.rubyvm.AssetsNative;
import com.scorbutics.rubyvm.RubyVMNative;
import java.io.File;
import java.io.FileOutputStream;
import java.io.PrintStream;
import java.util.List;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * PSDK's engine, translated, in the JVM, started the way the app does it: its embedded Ruby files extracted, an
 * interpreter created, scripts queued; what Ruby prints comes back through the Java listener.
 */
public class EngineProbe {
  /** Its own file: the engine takes over the process's descriptors 1 and 2, for its log. */
  static final PrintStream out = open();
  static int failed;
  static final List<String> log = new CopyOnWriteArrayList<>();

  static PrintStream open() {
    try {
      return new PrintStream(new FileOutputStream("probe.txt"), true);
    } catch (java.io.IOException e) {
      throw new RuntimeException(e);
    }
  }

  static void check(String what, boolean ok, Object got) {
    if (!ok) failed++;
    out.println((ok ? "ok   " : "FAIL ") + what + ": " + got);
  }

  static String field(String json, String name) {
    int at = json.indexOf("\"" + name + "\":\"") + name.length() + 4;
    return json.substring(at, json.indexOf('"', at));
  }

  static int run(long vm, String code) throws Exception {
    long script = RubyVMNative.createScript(code);
    int[] exit = {-999};
    CountDownLatch done = new CountDownLatch(1);
    RubyVMNative.enqueueScript(vm, script, c -> { exit[0] = c; done.countDown(); });
    if (!done.await(120, TimeUnit.SECONDS)) return -1000;
    RubyVMNative.destroyScript(script);
    return exit[0];
  }

  /** Runs code that prints "<tag>=value" and gives the value as the listener got it. */
  static void ruby(long vm, String tag, String code, String want) throws Exception {
    long t = System.nanoTime();
    int exit = run(vm, "$stdout.sync = true\nputs \"" + tag + "=#{(" + code + ")}\"");
    String got = null;
    for (int i = 0; i < 100 && got == null; i++) {  // the log arrives on a thread of its own
      for (String l : log) if (l.contains(tag + "=")) got = l.substring(l.indexOf(tag + "=") + tag.length() + 1).trim();
      if (got == null) Thread.sleep(50);
    }
    check(tag, exit == 0 && want.equals(got), got + " (exit " + exit + ", " + (System.nanoTime() - t) / 1000000 + " ms)");
  }

  public static void main(String[] a) throws Exception {
    long t = System.nanoTime();
    System.loadLibrary("rgss_runtime");
    out.println("loaded in " + (System.nanoTime() - t) / 1000000 + " ms");
    File dir = new File("/tmp/ruby-vm");
    dir.mkdirs();
    AssetsNative.setAndroidAppDataDir(dir.getPath());
    t = System.nanoTime();
    int r = AssetsNative.extractEmbeddedFiles(dir.getPath());
    String at = AssetsNative.bootstrap(dir.getPath());
    check("files", at != null, r + " " + at + " (" + (System.nanoTime() - t) / 1000000 + " ms)");
    if (at == null) System.exit(1);
    long vm = RubyVMNative.createInterpreter(".", field(at, "ruby_stdlib_path"), field(at, "native_libs_dir"),
        (message, source, level, id) -> {
          log.add(message);
          if (a.length > 0) out.println("  [" + source + "/" + level + "/" + id + "] " + message);
        });
    check("interpreter", vm != 0, vm != 0);
    ruby(vm, "version", "RUBY_VERSION + ' ' + RUBY_PLATFORM", "3.0.7 aarch64-linux-android-android");
    ruby(vm, "sum", "(1..20).reduce(:*)", "2432902008176640000");
    ruby(vm, "rescue", "begin; Integer('x'); rescue ArgumentError => e; e.message.size; end", "32");
    ruby(vm, "fiber", "f = Fiber.new { 3.times { |i| Fiber.yield i }; :end }; 4.times.map { f.resume }.inspect", "[0, 1, 2, :end]");
    ruby(vm, "events", "class Ev; def initialize; @log = []; @f = Fiber.new { 3.times { |i| @log << i; 2.times { Fiber.yield } }; @f = nil } end; "
        + "def update; @f&.resume; @f ? true : false end; attr_reader :log end; e = Ev.new; t = 0; t += 1 while e.update; [t, e.log].inspect", "[6, [0, 1, 2]]");
    ruby(vm, "thread", "Thread.new { f = Fiber.new { 100.times { |i| Fiber.yield i }; 0 }; 101.times.sum { f.resume } }.value", "4950");
    ruby(vm, "file", "File.write('/tmp/x.txt', 'abc' * 3); File.read('/tmp/x.txt').size", "9");
    ruby(vm, "engine", "require 'LiteRGSS'; LiteRGSS::Color.new(1, 2, 3, 4).green", "2");
    check("a script that raises", run(vm, "raise 'on purpose'") != 0, "reported");
    long looping = log.stream().filter(l -> l.contains("callback failed")).count();
    check("the log does not feed itself", looping == 0 && log.size() < 200, log.size() + " lines");
    out.println(failed == 0 ? "all ok" : failed + " failed");
    out.flush();
    System.exit(failed == 0 ? 0 : 1);
  }
}
