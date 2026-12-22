import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.ObjectInputStream;
import java.io.ObjectOutputStream;
import java.io.Serializable;
import java.io.StringReader;
import java.io.StringWriter;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Proxy;
import java.math.BigInteger;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.time.LocalDate;
import java.time.format.DateTimeFormatter;
import java.util.*;
import java.util.concurrent.*;
import java.util.function.Function;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.stream.Collectors;
import java.util.stream.IntStream;
import java.util.zip.CRC32;
import java.util.zip.GZIPInputStream;
import java.util.zip.GZIPOutputStream;
import javax.tools.*;

/**
 * Whole programs on the JDK's own code, of the kinds real ones are made of, none of them Android's or
 * motu's: a compiler, parsers, collections, text, streams, reflection, threads, a GC under load.
 * Their input is made here from a fixed seed, and one unit is one run of the program.
 */
final class Programs {
  static long hash(long h, long v) { return (h ^ v) * 0x100000001b3L; }
  static long hash(String s) { long h = 0xcbf29ce484222325L; for (int i = 0; i < s.length(); i++) h = hash(h, s.charAt(i)); return h; }
  static RuntimeException wrap(Exception e) { return new RuntimeException(e); }

  // ---- javac: a large real program (megabytes of bytecode, little of it hot)
  static final class Source extends SimpleJavaFileObject {
    final String text;
    Source(String name, String text) { super(URI.create("string:///" + name + ".java"), Kind.SOURCE); this.text = text; }
    @Override public CharSequence getCharContent(boolean ignore) { return text; }
  }
  static final class Classes extends ForwardingJavaFileManager<JavaFileManager> {
    final Map<String, ByteArrayOutputStream> out = new TreeMap<>();
    Classes(JavaFileManager m) { super(m); }
    @Override public JavaFileObject getJavaFileForOutput(Location l, String name, JavaFileObject.Kind k, FileObject from) {
      return new SimpleJavaFileObject(URI.create("mem:///" + name + k.extension), k) {
        @Override public java.io.OutputStream openOutputStream() { ByteArrayOutputStream b = new ByteArrayOutputStream(); out.put(name, b); return b; }
      };
    }
  }
  static String program(int classes) {
    StringBuilder s = new StringBuilder("import java.util.*; import java.util.function.*;\npublic class Gen {\n");
    for (int i = 0; i < classes; i++)
      s.append("  record P").append(i).append("(int a, String b) implements Comparable<P").append(i).append("> { public int compareTo(P").append(i).append(" o) { return Integer.compare(a, o.a); } }\n")
       .append("  static <T extends Comparable<T>> T max").append(i).append("(List<? extends T> l) { T m = null; for (T t : l) if (m == null || t.compareTo(m) > 0) m = t; return m; }\n")
       .append("  static String f").append(i).append("(Map<String, List<Integer>> m, int k) { StringBuilder b = new StringBuilder(); m.forEach((x, y) -> { switch (y.size() % 4) { case 0 -> b.append(x); case 1 -> b.append(y); default -> { for (int j = 0; j < k; j++) b.append(j * ").append(i).append("); } } }); Function<Integer, Integer> g = z -> z + k; return b.append(g.apply(").append(i).append(")).toString() + max").append(i).append("(List.of(new P").append(i).append("(1, \"a\"), new P").append(i).append("(2, \"b\"))); }\n");
    return s.append("}\n").toString();
  }
  static long javac(String text) {
    JavaCompiler c = ToolProvider.getSystemJavaCompiler();
    StringWriter log = new StringWriter();
    try (Classes m = new Classes(c.getStandardFileManager(null, Locale.ROOT, StandardCharsets.UTF_8))) {
      if (!c.getTask(log, m, null, List.of("-proc:none", "-g:none"), null, List.of(new Source("Gen", text))).call()) throw new IllegalStateException(log.toString());
      long h = 7;
      for (Map.Entry<String, ByteArrayOutputStream> e : m.out.entrySet()) h = hash(hash(h, hash(e.getKey())), Arrays.hashCode(e.getValue().toByteArray()));
      return h;
    } catch (java.io.IOException e) { throw wrap(e); }
  }

  // ---- XML: parsed to a tree, queried
  static String xml(int n) {
    Random r = new Random(5);
    StringBuilder s = new StringBuilder("<?xml version=\"1.0\"?><library>");
    for (int i = 0; i < n; i++) s.append("<book id=\"b").append(i).append("\" year=\"").append(1950 + r.nextInt(70)).append("\"><title>Title &amp; ").append(i).append("</title><price>").append(r.nextInt(5000) / 100.0).append("</price></book>");
    return s.append("</library>").toString();
  }
  static long xmlDom(String text) {
    try {
      org.w3c.dom.Document d = javax.xml.parsers.DocumentBuilderFactory.newInstance().newDocumentBuilder().parse(new org.xml.sax.InputSource(new StringReader(text)));
      org.w3c.dom.NodeList books = d.getElementsByTagName("book");
      long h = books.getLength();
      for (int i = 0; i < books.getLength(); i++) {
        org.w3c.dom.Element e = (org.w3c.dom.Element) books.item(i);
        h = hash(h, hash(e.getAttribute("year") + e.getElementsByTagName("title").item(0).getTextContent()));
      }
      return h;
    } catch (Exception e) { throw wrap(e); }
  }

  // ---- JSON: a hand-written parser and printer, as libraries do it
  static final class Json {
    final String s; int i;
    Json(String s) { this.s = s; }
    Object value() {
      ws();
      char c = s.charAt(i);
      if (c == '{') { i++; Map<String, Object> m = new LinkedHashMap<>(); ws(); if (s.charAt(i) == '}') { i++; return m; } do { ws(); String k = string(); ws(); expect(':'); m.put(k, value()); ws(); } while (s.charAt(i++) == ','); return m; }
      if (c == '[') { i++; List<Object> l = new ArrayList<>(); ws(); if (s.charAt(i) == ']') { i++; return l; } do { l.add(value()); ws(); } while (s.charAt(i++) == ','); return l; }
      if (c == '"') return string();
      if (s.startsWith("true", i)) { i += 4; return true; }
      if (s.startsWith("false", i)) { i += 5; return false; }
      if (s.startsWith("null", i)) { i += 4; return null; }
      int from = i; while (i < s.length() && "+-.eE0123456789".indexOf(s.charAt(i)) >= 0) i++;
      return Double.valueOf(s.substring(from, i));
    }
    void ws() { while (i < s.length() && Character.isWhitespace(s.charAt(i))) i++; }
    void expect(char c) { if (s.charAt(i++) != c) throw new IllegalStateException("at " + i); }
    String string() { expect('"'); StringBuilder b = new StringBuilder(); for (char c; (c = s.charAt(i++)) != '"';) b.append(c == '\\' ? s.charAt(i++) : c); return b.toString(); }
    static void print(Object o, StringBuilder b) {
      switch (o) {
        case null -> b.append("null");
        case String t -> { b.append('"'); for (int k = 0; k < t.length(); k++) { char c = t.charAt(k); if (c == '"' || c == '\\') b.append('\\'); b.append(c); } b.append('"'); }
        case Map<?, ?> m -> { b.append('{'); String sep = ""; for (Map.Entry<?, ?> e : m.entrySet()) { b.append(sep); print(e.getKey(), b); b.append(':'); print(e.getValue(), b); sep = ","; } b.append('}'); }
        case List<?> l -> { b.append('['); String sep = ""; for (Object x : l) { b.append(sep); print(x, b); sep = ","; } b.append(']'); }
        default -> b.append(o);
      }
    }
  }
  static String json(int n) {
    Random r = new Random(9);
    StringBuilder s = new StringBuilder("[");
    for (int i = 0; i < n; i++) s.append(i == 0 ? "" : ", ").append("{\"id\": ").append(i).append(", \"name\": \"user \\\"").append(i).append("\\\"\", \"score\": ").append(r.nextInt(1000) / 8.0).append(", \"tags\": [\"a\", \"b").append(i % 7).append("\"], \"on\": ").append(i % 3 == 0).append(", \"next\": null}");
    return s.append("]").toString();
  }

  static long regex(String text) {
    Pattern word = Pattern.compile("\\b([a-z]+)@([a-z]+)\\.(com|org|net)\\b", Pattern.CASE_INSENSITIVE);
    Matcher m = word.matcher(text);
    long h = 3; int n = 0;
    while (m.find()) { h = hash(h, hash(m.group(2))); n++; }
    return hash(h, hash(text.replaceAll("(\\d+)-(\\d+)", "$2:$1"))) + n;
  }
  static String mails(int n) { Random r = new Random(3); StringBuilder s = new StringBuilder(); String[] d = { "com", "org", "net", "xyz" }; for (int i = 0; i < n; i++) s.append("write to someone").append((char) ('a' + r.nextInt(26))).append("@host").append((char) ('a' + r.nextInt(26))).append('.').append(d[r.nextInt(4)]).append(" on ").append(r.nextInt(99)).append('-').append(r.nextInt(99)).append("; "); return s.toString(); }

  static long gzip(byte[] data) {
    try {
      ByteArrayOutputStream b = new ByteArrayOutputStream();
      try (GZIPOutputStream g = new GZIPOutputStream(b)) { g.write(data); }
      byte[] back = new GZIPInputStream(new ByteArrayInputStream(b.toByteArray())).readAllBytes();
      CRC32 c = new CRC32(); c.update(back); // of the content: the packed size is the zlib build's
      return c.getValue();
    } catch (java.io.IOException e) { throw wrap(e); }
  }
  /** SHA-256 in Java code (the JDK's is, where the VM has no intrinsic for it), through its provider. */
  static long digest(byte[] data) { try { return new BigInteger(MessageDigest.getInstance("SHA-256").digest(data)).longValue(); } catch (Exception e) { throw wrap(e); } }

  static long collections(int n) {
    Random r = new Random(11);
    Map<String, Integer> count = new HashMap<>();
    TreeMap<Integer, String> tree = new TreeMap<>();
    ArrayDeque<Integer> queue = new ArrayDeque<>();
    PriorityQueue<Integer> heap = new PriorityQueue<>(Comparator.reverseOrder());
    for (int i = 0; i < n; i++) { int v = r.nextInt(n); count.merge("k" + v % 97, 1, Integer::sum); tree.put(v, "v" + i); queue.addLast(v); if ((i & 3) == 0) queue.pollFirst(); heap.add(v); if (heap.size() > 64) heap.poll(); }
    long h = 1;
    for (Map.Entry<Integer, String> e : tree.entrySet()) h = hash(h, e.getKey() + hash(e.getValue()));
    for (String k : new TreeSet<>(count.keySet())) h = hash(h, count.get(k));
    while (!heap.isEmpty()) h = hash(h, heap.poll());
    return hash(h, queue.size());
  }
  record Person(String name, int age, String city) implements Serializable {}
  static List<Person> people(int n) { Random r = new Random(17); List<Person> l = new ArrayList<>(); for (int i = 0; i < n; i++) l.add(new Person("name" + r.nextInt(n), r.nextInt(90), "city" + r.nextInt(12))); return l; }
  static long streams(List<Person> p) {
    Map<String, Double> by = p.stream().filter(x -> x.age() > 17).collect(Collectors.groupingBy(Person::city, TreeMap::new, Collectors.averagingInt(Person::age)));
    String names = p.stream().sorted(Comparator.comparing(Person::age).thenComparing(Person::name)).limit(50).map(Person::name).collect(Collectors.joining(","));
    return hash(hash(names), by.values().stream().mapToLong(Double::doubleToLongBits).reduce(5, Programs::hash)) + IntStream.range(0, p.size()).filter(i -> i % 3 == 0).sum();
  }
  static long text(int n) {
    StringBuilder b = new StringBuilder();
    DateTimeFormatter f = DateTimeFormatter.ofPattern("yyyy-MM-dd EEE", Locale.ROOT);
    for (int i = 0; i < n; i++) b.append(String.format(Locale.ROOT, "%05d %8.3f %s|", i, i / 7.0, LocalDate.of(2020, 1, 1).plusDays(i).format(f))).append(Double.toString(i * 0.37)).append(' ').append("row " + i + " of " + n);
    return hash(b.toString().toUpperCase(Locale.ROOT).replace("ROW", "line")) + b.toString().split(" ").length;
  }
  static long bigNumbers(int digits) { BigInteger a = BigInteger.ONE, b = BigInteger.ONE; for (int i = 0; i < digits; i++) { BigInteger c = a.add(b); a = b; b = c; } return b.modPow(BigInteger.valueOf(65537), a.shiftRight(3).setBit(0)).hashCode(); }

  // ---- numbers in loops: what a JIT is best at
  static long matrices(int n) {
    double[][] a = new double[n][n], b = new double[n][n], c = new double[n][n];
    for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) { a[i][j] = i + j; b[i][j] = i - j; }
    for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) { double s = 0; for (int k = 0; k < n; k++) s += a[i][k] * b[k][j]; c[i][j] = s; }
    long h = 1; for (double[] r : c) for (double v : r) h = hash(h, Double.doubleToLongBits(v));
    return h;
  }
  static int queens(int n, int row, int cols, int d1, int d2) { if (row == n) return 1; int c = 0; for (int free = ((1 << n) - 1) & ~(cols | d1 | d2); free != 0;) { int bit = free & -free; free ^= bit; c += queens(n, row + 1, cols | bit, (d1 | bit) << 1, (d2 | bit) >> 1); } return c; }

  // ---- what frameworks do: proxies, reflection, serialization, small objects, locks
  interface Service { int call(String s, int k); }
  static long proxies(int n) {
    Map<String, Function<Object[], Object>> table = Map.of("call", x -> ((String) x[0]).length() + (Integer) x[1]);
    InvocationHandler h = (p, m, x) -> table.get(m.getName()).apply(x);
    Service s = (Service) Proxy.newProxyInstance(Programs.class.getClassLoader(), new Class<?>[] { Service.class }, h);
    long t = 0; for (int i = 0; i < n; i++) t = hash(t, s.call("abc", i));
    return t;
  }
  static long serialize(List<Person> p) {
    try {
      ByteArrayOutputStream b = new ByteArrayOutputStream();
      try (ObjectOutputStream o = new ObjectOutputStream(b)) { o.writeObject(new ArrayList<>(p)); }
      List<?> back = (List<?>) new ObjectInputStream(new ByteArrayInputStream(b.toByteArray())).readObject();
      long h = 1; for (Object o : back) h = hash(h, hash(o.toString()));
      return h;
    } catch (Exception e) { throw wrap(e); }
  }
  record Node(Node left, Node right) {}
  static Node tree(int depth) { return depth == 0 ? new Node(null, null) : new Node(tree(depth - 1), tree(depth - 1)); }
  static int size(Node n) { return n.left == null ? 1 : 1 + size(n.left) + size(n.right); }
  static long garbage(int rounds) { Node kept = tree(13); long t = 0; for (int i = 0; i < rounds; i++) t += size(tree(4 + i % 9)); return t + size(kept); }
  static long threads(int tasks) {
    ExecutorService pool = Executors.newFixedThreadPool(3);
    try {
      ConcurrentHashMap<Integer, Integer> m = new ConcurrentHashMap<>();
      List<Future<Integer>> all = new ArrayList<>();
      for (int i = 0; i < tasks; i++) { int k = i; all.add(pool.submit(() -> { int t = 0; for (int j = 0; j < 200; j++) { m.merge(j % 31, 1, Integer::sum); t += j ^ k; } return t; })); }
      long h = 1; for (Future<Integer> f : all) h = hash(h, f.get());
      for (int k = 0; k < 31; k++) h = hash(h, m.get(k));
      return h;
    } catch (Exception e) { throw wrap(e); } finally { pool.shutdown(); }
  }

  static void register() {
    String src = program(12), xml = xml(300), json = json(400), mails = mails(600);
    byte[] data = (xml + json + mails).getBytes(StandardCharsets.UTF_8);
    List<Person> people = people(1500);
    Bench.add("javac", 1, k -> javac(src));
    Bench.add("xml-dom", 1, k -> xmlDom(xml));
    Bench.add("json", 1, k -> { StringBuilder b = new StringBuilder(); Json.print(new Json(json).value(), b); return hash(b.toString()); });
    Bench.add("regex", 1, k -> regex(mails));
    Bench.add("gzip", 1, k -> gzip(data));
    Bench.add("sha-256", 1, k -> digest(data));
    Bench.add("collections", 1, k -> collections(4000));
    Bench.add("streams", 1, k -> streams(people));
    Bench.add("text-format", 1, k -> text(250));
    Bench.add("big-integers", 1, k -> bigNumbers(1500));
    Bench.add("matrix-multiply", 1, k -> matrices(64));
    Bench.add("n-queens", 1, k -> queens(8, 0, 0, 0, 0));
    Bench.add("proxies", 1, k -> proxies(3000));
    Bench.add("serialization", 1, k -> serialize(people));
    Bench.add("garbage", 1, k -> garbage(60));
    Bench.add("threads", 1, k -> threads(60));
  }
}
