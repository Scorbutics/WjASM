import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.stream.*;
import javax.tools.*;

/**
 * Compiles generated programs (FuzzGen), runs them on HotSpot (interpreted, C1, C2: only what the three agree
 * on is compared) and on a WjASM site under several property sets, and reports what differs, down to the
 * method and the round; with FUZZ_REDUCE, down to a small program. Started by jit/test/fuzz.sh, which says how.
 */
public class FuzzRun {
  static final Path ROOT = Path.of(System.getProperty("fuzz.root")), B = Path.of(System.getProperty("fuzz.build"));
  static final String JAVA = Path.of(System.getProperty("java.home"), "bin", "java").toString();
  static String site;
  static String env(String k, String d) { String v = System.getenv(k); return v == null || v.isBlank() ? d : v.trim(); }
  static final int JOBS = Integer.parseInt(env("FUZZ_JOBS", "3")), BATCH = Integer.parseInt(env("FUZZ_BATCH", "12")), TIMEOUT = Integer.parseInt(env("FUZZ_TIMEOUT", "240"));
  static final String[] PROPS = env("FUZZ_PROPS", "").isEmpty() ? new String[0] : env("FUZZ_PROPS", "").split("\\s+");
  static final Set<String> FOCUS = new HashSet<>(Arrays.asList(env("FUZZ_ONLY", "").split("[,\\s]+")));
  static final String[] COMMON = {"--add-exports", "java.base/jdk.internal.misc=ALL-UNNAMED", "-Duser.language=en", "-Duser.country=US", "-Dfile.encoding=UTF-8", "-Dstdout.encoding=UTF-8", "-Dfuzz.strict=" + !env("FUZZ_STRICT", "").isEmpty()};

  /** The property sets. "snap" runs in threads that are parked, snapshotted and restored in a new process. */
  static final String SERIAL = "-XX:+UseSerialGC ";  // as bench/ and the page run; the JIT stores references in place only with it
  static final Map<String, String> CONFIGS = new LinkedHashMap<>();
  static {
    CONFIGS.put("inline", SERIAL + "-Djit.threshold=20 -Xmn2m");                        // the tier as it is, compiled early: little is resolved
    CONFIGS.put("late", SERIAL + "-Djit.threshold=600 -Xmn1m");                         // compiled when most is resolved
    CONFIGS.put("noinline", SERIAL + "-Djit.threshold=20 -Djit.inline=false -Xmn2m");
    CONFIGS.put("nocallees", SERIAL + "-Djit.threshold=200 -Djit.callees=false -Xmn2m");
    CONFIGS.put("eager", SERIAL + "-Djit.eager=true -Djit.only=F -Xmn2m");              // never interpreted, nothing resolved
    CONFIGS.put("jdk", SERIAL + "-Daot.off=true -Djit.only= -Djit.threshold=20 -Xmn4m");
    CONFIGS.put("tlab", SERIAL + "-Djit.threshold=100 -Xmn1m -XX:TLABSize=2k -XX:MinTLABSize=1k -XX:-ResizeTLAB");
    CONFIGS.put("g1", "-XX:+UseG1GC -Djit.threshold=20 -Xmn4m");               // HotSpot's default collector: no reference store in place
    CONFIGS.put("first", SERIAL + "-Djit.threshold=20 -Djit.only=F0First");     // with program 0: a process for each of FIRST shapes (F0First)
    CONFIGS.put("firsteager", SERIAL + "-Djit.eager=true -Djit.only=F0First");
    CONFIGS.put("snap", SERIAL + "-Djit.threshold=100 -Xmn2m");
    CONFIGS.put("snapjdk", SERIAL + "-Daot.off=true -Djit.only= -Djit.threshold=20 -Xmn2m");
  }

  record Result(int code, String out, String err, boolean timedOut) {
    /** id -> the rest of its line. */
    Map<String, String> lines() {
      Map<String, String> m = new LinkedHashMap<>();
      for (String l : out.split("\n")) if (l.matches("F\\d+\\.\\S+ .*") && !l.contains(" round ")) m.put(l.substring(0, l.indexOf(' ')), l.substring(l.indexOf(' ') + 1));
      return m;
    }
    boolean ended() { return out.endsWith("end\n"); }
  }
  /** A crash of HotSpot is written down outside the repository. */
  static final String CRASH = "-XX:ErrorFile=" + System.getProperty("java.io.tmpdir") + "/jit-fuzz-hs_err_%p.log";
  static final int FIRST = 24;
  static final Set<Process> LIVE = ConcurrentHashMap.newKeySet();
  static final java.util.concurrent.atomic.AtomicInteger TEMP = new java.util.concurrent.atomic.AtomicInteger();

  static Result exec(int seconds, List<String> cmd) throws Exception {
    Path o = B.resolve("run" + TEMP.incrementAndGet() + ".out"), e = Path.of(o + ".err");
    ProcessBuilder pb = new ProcessBuilder(cmd).redirectOutput(o.toFile()).redirectError(e.toFile()).directory(B.toFile());
    pb.environment().put("LC_ALL", "C.UTF-8");
    Process p = pb.start(); LIVE.add(p); p.getOutputStream().close();
    boolean done = p.waitFor(seconds, TimeUnit.SECONDS);
    if (!done) { p.destroyForcibly(); p.waitFor(); }
    LIVE.remove(p);
    Result r = new Result(done ? p.exitValue() : -1, Files.readString(o, StandardCharsets.ISO_8859_1), Files.readString(e, StandardCharsets.ISO_8859_1), !done);
    Files.delete(o); Files.delete(e);
    return r;
  }

  static List<String> list(Object... x) {
    List<String> l = new ArrayList<>();
    for (Object o : x) if (o instanceof String s) l.add(s); else if (o instanceof String[] a) l.addAll(Arrays.asList(a)); else for (Object s : (Collection<?>) o) l.add((String) s);
    return l;
  }
  static String[] words(String s) { return s.isBlank() ? new String[0] : s.trim().split("\\s+"); }

  static Result host(Path classes, String how, String[] extra, String mode, List<String> progs) throws Exception {
    return exec(TIMEOUT, list(JAVA, CRASH, words(how), "-Xmx256m", "-XX:+UseSerialGC", "-Xmn2m", "-XX:-OmitStackTraceInFastThrow",
      "-XX:+UnlockDiagnosticVMOptions", "-XX:-UseLibmIntrinsic", "-XX:DisableIntrinsic=_dsinh,_dtanh,_dcbrt,_arraycopy",  // Math.sin and the like: fdlibm's bits, as in WjASM; C2 leaves System.arraycopy out of some traces
      COMMON, extra, "-cp", classes.toString(), "Rt", mode, progs));
  }
  static Result wasm(Path classes, String config, String[] extra, List<String> progs) throws Exception {
    boolean snap = config.startsWith("snap");
    String node = ROOT.resolve("snap/jvm-node.js").toString();
    List<String> java = list("-Djit=true", words(CONFIGS.get(config)), PROPS, COMMON, extra, "-cp", "/work/host", "Rt", snap ? "snap" : "run", progs);
    if (!snap) return exec(TIMEOUT, list("node", node, "run", site, classes.toString(), java));
    Path file = B.resolve("snap" + TEMP.incrementAndGet() + ".snap");
    Result a = exec(TIMEOUT, list("node", node, "snapshot", site, classes.toString(), file.toString(), java));
    if (!Files.exists(file)) return new Result(a.code, a.out, "no snapshot was written\n" + a.err, a.timedOut);
    Result b = exec(TIMEOUT, list("node", node, "restore", site, classes.toString(), file.toString()));
    Files.deleteIfExists(file);
    return new Result(b.code, a.out + b.out, "taken: " + tail(a.err) + "\nrestored: " + b.err, b.timedOut);
  }
  static String tail(String s) { String[] l = s.strip().split("\n"); return String.join("\n", Arrays.copyOfRange(l, Math.max(0, l.length - 12), l.length)); }

  /** Compiles sources (name -> text); the names that javac refuses, with why. */
  static Map<String, String> compile(Path classes, Map<String, String> sources) throws IOException {
    if (sources.isEmpty()) return Map.of();
    Files.createDirectories(classes);
    JavaCompiler javac = ToolProvider.getSystemJavaCompiler(); DiagnosticCollector<JavaFileObject> d = new DiagnosticCollector<>();
    List<JavaFileObject> units = new ArrayList<>();
    for (var e : sources.entrySet()) units.add(new SimpleJavaFileObject(java.net.URI.create("mem:///" + e.getKey() + ".java"), JavaFileObject.Kind.SOURCE) { public CharSequence getCharContent(boolean i) { return e.getValue(); } });
    StandardJavaFileManager fm = javac.getStandardFileManager(d, null, null);
    boolean ok = javac.getTask(null, fm, d, List.of("-g", "-nowarn", "-Xlint:none", "-proc:none", "--add-exports", "java.base/jdk.internal.misc=ALL-UNNAMED", "-cp", B.resolve("rt").toString(), "-d", classes.toString()), null, units).call();
    Map<String, String> bad = new LinkedHashMap<>();
    if (!ok) for (var x : d.getDiagnostics()) if (x.getKind() == Diagnostic.Kind.ERROR && x.getSource() != null) bad.putIfAbsent(x.getSource().getName().replaceAll("^/|\\.java$", ""), "line " + x.getLineNumber() + ": " + x.getMessage(null));
    // javac itself failed (27.0.1 does for some switch expressions with a try in them), and says for no program.
    if (!ok && bad.isEmpty()) {
      if (sources.size() == 1) bad.put(sources.keySet().iterator().next(), "javac failed");
      else for (var e : sources.entrySet()) bad.putAll(compile(classes, Map.of(e.getKey(), e.getValue())));
    }
    return bad;
  }
  static void support(Path classes) throws IOException {
    Files.createDirectories(classes);
    try (var s = Files.list(B.resolve("rt"))) { for (Path p : s.toList()) Files.copy(p, classes.resolve(p.getFileName()), StandardCopyOption.REPLACE_EXISTING); }
  }
  static void delete(Path p) throws IOException {
    if (!p.startsWith(B) || p.equals(B) || !Files.exists(p)) return;
    try (var s = Files.walk(p)) { for (Path x : s.sorted(Comparator.reverseOrder()).toList()) Files.delete(x); }
  }

  static synchronized void say(String s) { System.out.println(s); System.out.flush(); }
  static String config(String c) { return "[" + c + ": " + CONFIGS.get(c) + (PROPS.length > 0 ? " " + String.join(" ", PROPS) : "") + "]"; }

  record Failure(String prog, String id, String config, String what, Result result) {}

  /** What a WjASM run did not answer as HotSpot did. `steady`: HotSpot's answers. */
  static List<Failure> compare(Map<String, String> steady, String config, List<String> progs, Result r) {
    List<Failure> l = new ArrayList<>(); Map<String, String> got = r.lines(); boolean dead = false;
    for (var e : steady.entrySet()) {
      String id = e.getKey(), prog = id.substring(0, id.indexOf('.'));
      if (!progs.contains(prog)) continue;
      String g = got.get(id);
      if (g == null) { if (!dead && !r.ended()) { dead = true; l.add(new Failure(prog, id, config, r.timedOut ? "no answer after " + TIMEOUT + " s" : "the JVM ended (exit " + r.code + ") before its answer", r)); } }
      else if (!g.equals(e.getValue())) l.add(new Failure(prog, id, config, "differs", r));
    }
    if (!dead && !r.ended() && l.isEmpty()) l.add(new Failure(progs.get(0), progs.get(0) + ".end", config, "did not end well (exit " + r.code + ")", r));
    return l;
  }

  static Map<String, String> steady(Path classes, String mode, List<String> progs, String[] extra, List<String> notes) throws Exception {
    Result[] r = new Result[3]; String[] how = {"-Xint", "-XX:TieredStopAtLevel=1", "-XX:-BackgroundCompilation"};
    for (int i = 0; i < 3; i++) {
      r[i] = host(classes, how[i], extra, mode, progs);
      if (!r[i].ended()) throw new IOException("HotSpot (" + how[i] + ") did not finish " + progs + ": exit " + r[i].code + "\n" + tail(r[i].err) + tail(r[i].out));
    }
    Map<String, String> a = r[0].lines(), b = r[1].lines(), c = r[2].lines();
    a.entrySet().removeIf(e -> {
      boolean same = e.getValue().equals(b.get(e.getKey())) && e.getValue().equals(c.get(e.getKey()));
      if (!same && notes != null) synchronized (notes) { notes.add(e.getKey()); }
      return !same;
    });
    return a;
  }

  public static void main(String[] args) throws Exception {
    Runtime.getRuntime().addShutdownHook(new Thread(() -> LIVE.forEach(Process::destroyForcibly)));
    site = Path.of(args[0]).toAbsolutePath().toString();
    if (!Files.exists(Path.of(site, "java.wasm"))) { say("no java.wasm in " + site); System.exit(2); }
    List<Integer> seeds = new ArrayList<>();
    if (args.length == 1) for (int i = 0; i <= 12; i++) seeds.add(i);
    else if (args.length == 2 && args[1].matches("\\d+")) for (int i = 0; i <= Integer.parseInt(args[1]); i++) seeds.add(i);
    else for (int i = 1; i < args.length; i++) {
      String[] ab = args[i].split("-"); int from = Integer.parseInt(ab[0]), to = ab.length > 1 ? Integer.parseInt(ab[1]) : from;
      for (int k = from; k <= to; k++) seeds.add(k);
    }
    List<String> configs = new ArrayList<>(Arrays.asList(env("FUZZ_CONFIGS", String.join(" ", CONFIGS.keySet())).split("[,\\s]+")));
    for (String c : configs) if (!CONFIGS.containsKey(c)) { say("no property set " + c + ": " + CONFIGS.keySet()); System.exit(2); }
    long t0 = System.nanoTime(); int code = 2;
    try { code = campaign(seeds, configs); } catch (Throwable t) { t.printStackTrace(System.out); }
    say(String.format("%.0f s", (System.nanoTime() - t0) / 1e9));
    System.exit(code);
  }

  static int campaign(List<Integer> seeds, List<String> configs) throws Exception {
    Path classes = B.resolve("classes"); delete(classes); support(classes);
    Map<String, FuzzGen> gens = new LinkedHashMap<>(); Map<String, String> sources = new LinkedHashMap<>();
    boolean fixed = seeds.remove((Integer) 0);
    for (int s : seeds) { FuzzGen g = new FuzzGen(s, FOCUS); gens.put(g.P, g); sources.put(g.P, g.source(new BitSet())); }
    for (Map<String, String> bad; !(bad = compile(classes, sources)).isEmpty(); ) {
      for (var e : bad.entrySet()) { say("not a Java program (the generator's fault, left out): " + e.getKey() + " " + e.getValue()); sources.remove(e.getKey()); gens.remove(e.getKey()); }
      if (sources.isEmpty()) return 2;
    }
    // FUZZ_SELFTEST=1: the site gets each program with one node replaced; that must be reported. host: HotSpot
    // stands for the site, which tells quickly how much of what programs compute is seen.
    boolean self = !env("FUZZ_SELFTEST", "").isEmpty(); Path theirs = classes;
    if (self) {
      theirs = B.resolve("mutants"); delete(theirs); support(theirs); Map<String, String> m = new LinkedHashMap<>();
      for (var e : gens.entrySet()) { BitSet cut = new BitSet(); cut.set(new Random(e.getValue().seed).nextInt(e.getValue().nodes())); m.put(e.getKey(), e.getValue().source(cut)); }
      compile(theirs, m);
    }
    final Path wasmClasses = theirs;

    List<List<String>> batches = new ArrayList<>(); List<String> names = new ArrayList<>(sources.keySet());
    for (int i = 0; i < names.size(); i += BATCH) batches.add(names.subList(i, Math.min(names.size(), i + BATCH)));
    if (fixed) batches.add(0, List.of("F0"));
    ExecutorService pool = Executors.newFixedThreadPool(JOBS); List<String> flaky = new ArrayList<>();
    List<Future<Map<String, String>>> run = new ArrayList<>(), snap = new ArrayList<>(); List<List<String>> snapProgs = new ArrayList<>();
    boolean anyRun = configs.stream().anyMatch(c -> !c.startsWith("snap") && !c.startsWith("first")), anySnap = configs.stream().anyMatch(c -> c.startsWith("snap"));
    for (List<String> b : batches) {
      run.add(pool.submit(() -> anyRun ? steady(classes, "run", b, new String[0], flaky) : Map.<String, String>of()));
      List<String> t = b.stream().filter(p -> gens.containsKey(p) && gens.get(p).mt).limit(6).toList(); snapProgs.add(t);
      snap.add(pool.submit(() -> anySnap && !t.isEmpty() ? steady(classes, "nosnap", t, new String[0], flaky) : Map.<String, String>of()));
    }
    List<Future<List<Failure>>> tests = new ArrayList<>(); Map<String, Integer> count = new ConcurrentHashMap<>();
    for (String c : configs) for (int i = 0; i < batches.size(); i++) {
      if (c.startsWith("first")) {
        if (i == 0 && fixed) for (int k = 0; k < FIRST; k++) { String shape = "" + k; tests.add(pool.submit(() -> {
          Map<String, String> w = exec(TIMEOUT, list(JAVA, CRASH, "-Xint", COMMON, "-cp", classes.toString(), "FirstRun", shape)).lines(); if (w.isEmpty()) throw new IOException("HotSpot did not run FirstRun " + shape);
          Result r = exec(TIMEOUT, list("node", ROOT.resolve("snap/jvm-node.js").toString(), "run", site, classes.toString(), "-Djit=true", words(CONFIGS.get(c)), PROPS, COMMON, "-cp", "/work/host", "FirstRun", shape));
          List<Failure> l = compare(w, c, List.of("F0"), r); if (l.isEmpty()) count.merge(c, 1, Integer::sum); return l;
        })); }
        continue;
      }
      boolean s = c.startsWith("snap"); List<String> progs = s ? snapProgs.get(i) : batches.get(i); if (progs.isEmpty()) continue;
      Future<Map<String, String>> want = (s ? snap : run).get(i);
      tests.add(pool.submit(() -> {
        Map<String, String> w = want.get(); Result r = env("FUZZ_SELFTEST", "").equals("host") ? host(wasmClasses, "-XX:TieredStopAtLevel=1", new String[0], s ? "nosnap" : "run", progs) : wasm(wasmClasses, c, new String[0], progs);
        List<Failure> l = compare(w, c, progs, r);
        int same = 0; Map<String, String> got = r.lines(); for (var e : w.entrySet()) if (e.getValue().equals(got.get(e.getKey()))) same++;
        count.merge(c, same, Integer::sum);
        // After a death nothing is known of the programs behind it: they go again without the one that died.
        while (!l.isEmpty() && l.get(l.size() - 1).what.contains("answer") && progs.size() > 1) {
          Failure f = l.get(l.size() - 1); int at = progs.indexOf(f.prog); if (at + 1 >= progs.size()) break;
          List<String> rest = progs.subList(at + 1, progs.size()); r = wasm(wasmClasses, c, new String[0], rest);
          List<Failure> more = compare(w, c, rest, r); l.addAll(more);
          if (more.isEmpty() || !more.get(more.size() - 1).what.contains("answer")) break;
          if (l.size() > 20) break;
        }
        return l;
      }));
    }
    List<Failure> all = new ArrayList<>();
    try { for (var f : tests) all.addAll(f.get()); } catch (ExecutionException e) { say("could not run: " + e.getCause()); pool.shutdownNow(); return 2; }
    if (!flaky.isEmpty()) say("left out, HotSpot does not answer the same twice: " + flaky);
    say((sources.size() + (fixed ? 1 : 0)) + " programs, " + gens.values().stream().mapToInt(g -> g.methods.size() + g.cases.size()).sum() + " methods, " + count.values().stream().mapToInt(x -> x).sum() + " answers the same: " + new TreeMap<>(count));
    if (count.values().stream().mapToInt(x -> x).sum() == 0 && !self) { say("nothing ran on " + site + ":"); if (!all.isEmpty()) say(tail(all.get(0).result.err)); pool.shutdownNow(); return 2; }
    if (self) {
      Set<String> seen = all.stream().map(f -> f.prog).collect(Collectors.toSet());
      say("self test: " + seen.size() + " of " + sources.size() + " programs with a replaced node reported; not: " + sources.keySet().stream().filter(x -> !seen.contains(x)).toList()); pool.shutdownNow(); return seen.isEmpty() ? 1 : 0;
    }
    if (all.isEmpty()) { say("all HotSpot's"); pool.shutdownNow(); return 0; }

    // One report a program and method, on the first property set that shows it.
    Map<String, List<Failure>> by = new LinkedHashMap<>();
    for (Failure f : all) by.computeIfAbsent(f.prog, k -> new ArrayList<>()).add(f);
    say(all.size() + " differences in " + by.size() + " programs");
    int shown = 0;
    for (var e : by.entrySet()) {
      Set<String> ids = new LinkedHashSet<>(), cs = new LinkedHashSet<>(); for (Failure f : e.getValue()) { ids.add(f.id); cs.add(f.config); }
      say("\nDIFFERENT seed " + e.getKey().substring(1) + ": " + ids + " under " + cs);
      if (shown++ < Integer.parseInt(env("FUZZ_SHOW", "4"))) explain(classes, gens.get(e.getKey()), e.getValue().get(0));
    }
    pool.shutdownNow();
    return 1;
  }

  /** Runs the one method alone, in full; keeps the source; makes it small when asked. */
  static void explain(Path classes, FuzzGen g, Failure f) throws Exception {
    Path dir = B.resolve("fail/" + f.prog); delete(dir); Files.createDirectories(dir);
    if (g != null) Files.writeString(dir.resolve(f.prog + ".java"), g.source(new BitSet())); Files.writeString(dir.resolve("stderr.txt"), f.result.err); Files.writeString(dir.resolve("stdout.txt"), f.result.out);
    say("  " + f.id + " " + f.what + " " + config(f.config) + "; kept in " + dir);
    if (!f.what.equals("differs")) say(tail(f.result.err).indent(4).stripTrailing());
    if (f.config.startsWith("first")) { say("  again: java FirstRun " + f.id.substring(8) + " with these options"); return; }
    String mode = f.config.startsWith("snap") ? "nosnap" : "run";
    for (String only : mode.equals("run") ? new String[]{"-Dfuzz.only=" + f.id, "-Dfuzz.all=1"} : new String[]{"-Dfuzz.all=1"}) {
      String[] x = {only, "-Dfuzz.verbose=" + f.id};
      Result h = host(classes, "-Xint", x, mode, List.of(f.prog)), w = wasm(classes, f.config, x, List.of(f.prog));
      List<String> aa = new ArrayList<>(Arrays.asList(h.out.split("\n"))), bb = new ArrayList<>(Arrays.asList(w.out.split("\n")));
      aa.removeIf(l -> !l.startsWith("F")); bb.removeIf(l -> !l.startsWith("F")); int i = 0;
      while (i < aa.size() && i < bb.size() && aa.get(i).equals(bb.get(i))) i++;
      if (i == aa.size() && i == bb.size()) { say("  alone (" + only + ") it answers as HotSpot does"); continue; }
      String p = i < aa.size() ? aa.get(i) : "(nothing)", q = i < bb.size() ? bb.get(i) : "(nothing: the JVM ended)"; int k = 0;
      while (k < p.length() && k < q.length() && p.charAt(k) == q.charAt(k)) k++;
      int from = Math.max(0, k - 60);
      say("  alone (" + only + "), first difference in: " + p.substring(0, p.indexOf(':') < 0 ? Math.min(p.length(), 60) : p.indexOf(':')) + "\n    HotSpot: ..." + p.substring(from, Math.min(p.length(), k + 160)) + "\n    WjASM:   ..." + q.substring(Math.min(from, q.length()), Math.min(q.length(), k + 160)));
      Files.writeString(dir.resolve("hotspot.txt"), h.out); Files.writeString(dir.resolve("wjasm.txt"), w.out); Files.writeString(dir.resolve("stderr.txt"), w.err);
      if (g != null && !env("FUZZ_REDUCE", "").isEmpty()) reduce(g, f, only.contains("only") ? new String[]{only} : new String[0], mode, dir);
      return;
    }
  }

  /** Does the program with these nodes replaced still answer otherwise? */
  static boolean fails(FuzzGen g, BitSet cut, Failure f, String[] extra, String mode) throws Exception {
    Path c = B.resolve("cand" + TEMP.incrementAndGet());
    try {
      support(c);
      if (!compile(c, Map.of(g.P, g.source(cut))).isEmpty()) return false;
      Result h = host(c, "-XX:TieredStopAtLevel=1", extra, mode, List.of(g.P)); if (!h.ended()) return false;
      Result w = wasm(c, f.config, extra, List.of(g.P));
      List<Failure> l = compare(h.lines(), f.config, List.of(g.P), w);
      if (l.isEmpty() || l.get(0).what.equals("differs") != f.what.equals("differs")) return false;
      Result h2 = host(c, "-Xint", extra, mode, List.of(g.P)); return h2.lines().equals(h.lines());
    } finally { delete(c); }
  }
  static void reduce(FuzzGen g, Failure f, String[] extra, String mode, Path dir) throws Exception {
    long end = System.nanoTime() + Long.parseLong(env("FUZZ_REDUCE", "300")) * 1_000_000_000L; int tried = 0;
    BitSet cut = new BitSet(); ExecutorService pool = Executors.newFixedThreadPool(JOBS);
    List<Integer> live = g.emitted(cut);
    for (int size = Math.max(1, live.size() / 2); System.nanoTime() < end; ) {
      boolean progress = false;
      for (int at = 0; at < live.size() && System.nanoTime() < end; ) {
        List<BitSet> tries = new ArrayList<>(); List<Future<Boolean>> r = new ArrayList<>();
        for (int k = 0; k < JOBS && at + k * size < live.size(); k++) {
          BitSet t = (BitSet) cut.clone(); for (int id : live.subList(at + k * size, Math.min(live.size(), at + (k + 1) * size))) t.set(id);
          tries.add(t); r.add(pool.submit(() -> fails(g, t, f, extra, mode)));
        }
        int hit = -1; for (int k = 0; k < r.size(); k++) { tried++; if (r.get(k).get() && hit < 0) hit = k; }
        if (hit >= 0) {
          List<Integer> before = new ArrayList<>(live.subList(0, at + hit * size)); cut = tries.get(hit); live = g.emitted(cut);
          before.retainAll(new HashSet<>(live)); at = before.size(); progress = true;
        } else at += r.size() * size;
      }
      if (size == 1 && !progress) break;
      size = Math.max(1, Math.min(size / 2, live.size() / 2));
    }
    pool.shutdownNow();
    Path small = dir.resolve("small"); support(small); String text = g.source(cut);
    Files.writeString(small.resolve(g.P + ".java"), text); compile(small, Map.of(g.P, text));
    say("  reduced from " + g.emitted(new BitSet()).size() + " nodes to " + live.size() + " in " + tried + " runs: " + small.resolve(g.P + ".java") + "\n  again with: cd " + small + " && node " + ROOT + "/snap/jvm-node.js run " + site + " . -Djit=true " + CONFIGS.get(f.config) + " " + String.join(" ", PROPS) + " " + String.join(" ", COMMON) + " " + String.join(" ", extra) + " -Dfuzz.verbose=" + f.id + " -cp /work/host Rt " + mode + " " + g.P);
    String m = f.id.substring(f.id.indexOf('.') + 1);
    for (String part : text.split("(?m)^(?=  (?:  )?[a-z ]*[A-Za-z\\[\\]0-9]+ [a-z0-9]+\\(S s)")) if (part.contains(" " + m + "(S s") && part.contains("fuel")) say(part.lines().filter(l -> !l.isBlank()).limit(40).collect(Collectors.joining("\n")).indent(4).stripTrailing());
  }
}
