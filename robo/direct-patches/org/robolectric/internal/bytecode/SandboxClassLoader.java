// Modified copy of Robolectric 4.18.1 SandboxClassLoader (Apache License 2.0, https://github.com/robolectric/robolectric).
// Browser-only, first on the CheerpJ classpath. motu changes: classes pass through MotuClassFix before
// defineClass (a CheerpJ bug), and the loader records what it is loading for the watchdog (motu*).

package org.robolectric.internal.bytecode;

import static com.google.common.base.StandardSystemProperty.JAVA_CLASS_PATH;
import static com.google.common.base.StandardSystemProperty.PATH_SEPARATOR;

import com.google.common.base.Splitter;
import com.google.common.base.Strings;
import com.google.common.collect.ImmutableList;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.net.MalformedURLException;
import java.net.URI;
import java.net.URISyntaxException;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.Collections;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;
import javax.inject.Inject;
import org.robolectric.internal.ClassTracker;
import org.robolectric.util.Logger;
import org.robolectric.util.PerfStatsCollector;

/**
 * Class loader that modifies the bytecode of Android classes to insert calls to Robolectric's
 * shadow classes.
 */
public class SandboxClassLoader extends URLClassLoader implements ClassTracker {
  static {
    MotuSnapGc.start(); // spike: zeroes the free heap before a snapshot (-Dmotu.snapgc=true)
  }
  // The directory where instrumented class files will be dumped
  private static final String DUMP_CLASSES_PROPERTY = "robolectric.dumpClassesDirectory";

  // Whether to log resources abd classes loaded from android-all jars.
  private static final boolean LOG_RESOURCE_USAGE = false;

  private static final AtomicInteger DUMP_CLASSES_COUNTER = new AtomicInteger();

  private final InstrumentationConfiguration config;
  private final ResourceProvider resourceProvider;
  private final ClassInstrumentor classInstrumentor;
  private final ClassNodeProvider classNodeProvider;
  private final String dumpClassesDirectory;
  // Set robolectric.cacheServiceLoaderResources=false if descriptor locations in the sandbox or its
  // parent class loader change. The cache stores URLs, so changes to the contents of an existing
  // descriptor remain visible.
  private final boolean cacheServiceLoaderResources =
      Boolean.parseBoolean(System.getProperty("robolectric.cacheServiceLoaderResources", "true"));
  private final Map<String, List<URL>> serviceLoaderResources = new HashMap<>();
  // Names that isClassLoaded found loaded. A class stays loaded for the life of its loader, and
  // Shadows.reset asks about the same classes after every test.
  private final Set<String> loadedClassNames = ConcurrentHashMap.newKeySet();
  private boolean isClosed;

  /** Constructor for use by tests. */
  SandboxClassLoader(InstrumentationConfiguration config) {
    this(config, new UrlResourceProvider(), new ClassInstrumentor(new ShadowDecorator()));
  }

  @Inject
  public SandboxClassLoader(
      InstrumentationConfiguration config,
      ResourceProvider resourceProvider,
      ClassInstrumentor classInstrumentor) {
    this(
        Thread.currentThread().getContextClassLoader(),
        config,
        resourceProvider,
        classInstrumentor);
  }

  public SandboxClassLoader(
      ClassLoader erstwhileClassLoader,
      InstrumentationConfiguration config,
      ResourceProvider resourceProvider,
      ClassInstrumentor classInstrumentor) {
    super(getClassPathUrls(erstwhileClassLoader), erstwhileClassLoader);

    this.config = config;
    this.resourceProvider = resourceProvider;

    this.classInstrumentor = classInstrumentor;

    classNodeProvider =
        new ClassNodeProvider() {
          @Override
          protected byte[] getClassBytes(String internalClassName) throws ClassNotFoundException {
            return getByteCode(internalClassName);
          }
        };
    this.dumpClassesDirectory = System.getProperty(DUMP_CLASSES_PROPERTY, "");
  }

  private static URL[] getClassPathUrls(ClassLoader classloader) {
    URL[] urls = null;
    if (classloader instanceof URLClassLoader) {
      urls = ((URLClassLoader) classloader).getURLs();
    } else {
      urls = parseJavaClassPath();
    }
    PerfStatsCollector.getInstance()
        .recordCount("SandboxClassLoader.getClassPathUrls", urls.length);
    return urls;
  }

  // TODO(https://github.com/google/guava/issues/2956): Use a public API once one is available.
  private static URL[] parseJavaClassPath() {
    ImmutableList.Builder<URL> urls = ImmutableList.builder();
    for (String entry : Splitter.on(PATH_SEPARATOR.value()).split(JAVA_CLASS_PATH.value())) {
      try {
        try {
          urls.add(new File(entry).toURI().toURL());
        } catch (SecurityException e) { // File.toURI checks to see if the file is a directory
          urls.add(new URI("file", null, new File(entry).getAbsolutePath()).toURL());
        }
      } catch (MalformedURLException | URISyntaxException e) {
        Logger.strict("malformed classpath entry: " + entry, e);
      }
    }
    return urls.build().toArray(new URL[0]);
  }

  @Override
  public Enumeration<URL> getResources(String name) throws IOException {
    if (!cacheServiceLoaderResources || !name.startsWith("META-INF/services/")) {
      return super.getResources(name);
    }
    synchronized (serviceLoaderResources) {
      if (isClosed) {
        return super.getResources(name);
      }
      List<URL> resources = serviceLoaderResources.get(name);
      if (resources == null) {
        resources = Collections.list(super.getResources(name));
        serviceLoaderResources.put(name, resources);
      }
      // Only the URLs are cached. Each ServiceLoader reads the descriptors through its own cursor.
      return Collections.enumeration(resources);
    }
  }

  @Override
  protected void addURL(URL url) {
    synchronized (serviceLoaderResources) {
      super.addURL(url);
      serviceLoaderResources.clear();
    }
  }

  @Override
  public URL getResource(String name) {
    if (config.shouldAcquireResource(name)) {
      return getResourceUrl(name);
    }

    // Some tools (e.g. Android Studio Coverage) load Android class files as resources to perform
    // instrumentation on them. If this occurs, we want to ensure to use the classes in android-all.
    // See https://github.com/robolectric/robolectric/issues/3023 for more details.
    URL fromLocal = getResourceUrl(name);
    if (fromLocal != null && name.endsWith(".class")) {
      // Remove the ".class" suffix and convert to fully qualified name.
      String className = name.substring(0, name.length() - 6).replace('/', '.');
      if (config.shouldAcquire(className)) {
        return fromLocal;
      }
    }

    URL fromParent = super.getResource(name);
    if (fromParent != null) {
      return fromParent;
    }
    return fromLocal;
  }

  protected URL getResourceUrl(String name) {
    URL result = resourceProvider.getResource(name);
    if (LOG_RESOURCE_USAGE && result != null) {
      PerfStatsCollector.getInstance().incrementCount("SandboxClassLoader.getResource " + name);
    }
    return result;
  }

  private InputStream getClassBytesAsStreamPreferringLocalUrls(String className) {
    String resName = className.replace('.', '/') + ".class";
    long tf = System.nanoTime();
    InputStream fromUrlsClassLoader = resourceProvider.getResourceAsStream(resName);
    motuFindNs += System.nanoTime() - tf;
    motuFromUrls = fromUrlsClassLoader != null;
    if (fromUrlsClassLoader != null) {
      if (LOG_RESOURCE_USAGE) {
        String packageName = className.replace('/', '.');
        int lastDotIndex = packageName.lastIndexOf('.');
        if (lastDotIndex != -1) {
          packageName = packageName.substring(0, lastDotIndex);
        }
        PerfStatsCollector.getInstance()
            .incrementCount("SandboxClassLoader.packageLoaded " + packageName);
      }
      return fromUrlsClassLoader;
    }
    InputStream fromAlternateClassLoader = getClassBytesFromAlternateClassLoader(resName);
    if (fromAlternateClassLoader != null) {
      return fromAlternateClassLoader;
    }
    return super.getResourceAsStream(resName);
  }

  /**
   * This exists to be overridden by the simulator class loader. It allows the simulator class
   * loader to prefer classes from the deploy jar (e.g. compiled resource jars) over classes from
   * the runtime classpath.
   */
  protected InputStream getClassBytesFromAlternateClassLoader(String classResName) {
    return null;
  }

  @Override
  public Class<?> loadClass(String name, boolean resolve) throws ClassNotFoundException {
    synchronized (getClassLoadingLock(name)) {
      Class<?> loadedClass = findLoadedClass(name);
      if (loadedClass != null) {
        return loadedClass;
      }
      if (isClosed) {
        throw new ClassNotFoundException("This ClassLoader is closed");
      }
      if (config.shouldAcquire(name)) {
        loadedClass =
            PerfStatsCollector.getInstance()
                .measure("load sandboxed class", () -> maybeInstrumentClass(name));
      } else {
        loadedClass = getParent().loadClass(name);
      }

      if (resolve) {
        resolveClass(loadedClass);
      }

      return loadedClass;
    }
  }

  @Override
  public boolean isClassLoaded(String className) {
    if (className == null) {
      return false;
    }
    if (loadedClassNames.contains(className)) {
      return true;
    }
    if (findLoadedClass(className) == null) {
      return false;
    }
    loadedClassNames.add(className);
    return true;
  }

  // motu browser spike: what this loader is doing right now, for a JVM that cannot show stacks.
  public static volatile String motuLoading = "";
  public static volatile String motuPhase = "";
  public static volatile long motuSince;
  public static final String[] MOTU_RECENT = new String[32];
  public static int motuRecentAt;
  // Boot accounting: classes this loader defined, and the time each step of maybeInstrumentClass took.
  public static volatile int motuClasses;
  public static volatile long motuReadNs, motuDetailsNs, motuInstrumentNs, motuFixNs, motuDefineNs, motuPackageNs, motuFindNs;
  public static volatile int motuFixed;

  private boolean motuFromUrls;
  private int motuPrefixedState; // 0 unknown, 1 yes, 2 no

  /** Whether the framework jar this loader reads was staged through MotuPrefix (it says so in META-INF). */
  private boolean motuPrefixed() {
    if (motuPrefixedState == 0) {
      motuPrefixedState = 2;
      try (InputStream marker = resourceProvider.getResourceAsStream("META-INF/MOTU-PREFIXED")) {
        if (marker != null) {
          MotuDirect.rewrittenMethods += Long.parseLong(new String(marker.readAllBytes(), "UTF-8").trim());
          motuPrefixedState = 1;
        }
      } catch (IOException | NumberFormatException e) {
        // not prefixed: fix at load time, as before
      }
    }
    return motuPrefixedState == 1;
  }

  public static String motuLoaderStats() {
    return motuClasses + " classes · read " + motuReadNs / 1_000_000 + "ms · details " + motuDetailsNs / 1_000_000
        + "ms · instrument " + motuInstrumentNs / 1_000_000 + "ms · fix " + motuFixNs / 1_000_000
        + "ms (package " + motuPackageNs / 1_000_000 + "ms, " + motuFixed + " fixed) · define " + motuDefineNs / 1_000_000
        + "ms · find " + motuFindNs / 1_000_000 + "ms of read · from the boot archive " + MotuBootClasses.used
        + " in " + MotuBootClasses.usedNs / 1_000_000 + "ms";
  }

  private static void motuPhase(String name, String phase) {
    motuLoading = name;
    motuPhase = phase;
    motuSince = System.currentTimeMillis();
  }

  private Class<?> maybeInstrumentClass(String className) throws ClassNotFoundException {
    // motu: a direct-call stub (MotuDirect), generated now that its target is known. Not instrumented.
    byte[] stub = MotuDirect.stubBytes(className);
    if (stub != null) {
      ensurePackage(className);
      return defineClass(className, stub, 0, stub.length);
    }
    // motu: the boot class archive (MotuBootClasses) holds what this method would define for a class
    // it does not instrument — found as below, already fixed. Robolectric still decides.
    byte[] archived = MotuNativeCount.ON ? null : MotuBootClasses.get(className);
    if (archived != null) {
      long ta = System.nanoTime();
      if (!config.shouldInstrument(new ClassDetails(archived))) {
        motuPrefixed(); // its marker carries the delegator count the summary reports
        ensurePackage(className);
        Class<?> c = defineClass(className, archived, 0, archived.length);
        MotuBootClasses.used++;
        MotuBootClasses.usedNs += System.nanoTime() - ta;
        motuClasses++;
        MOTU_RECENT[motuRecentAt++ & 31] = className;
        return c;
      }
    }
    String outer = motuLoading, outerPhase = motuPhase;
    long t0 = System.nanoTime();
    motuPhase(className, "read");
    byte[] classBytes = getByteCode(className);
    long t1 = System.nanoTime();
    motuPhase(className, "details");
    ClassDetails classDetails = new ClassDetails(classBytes);
    boolean instrument = config.shouldInstrument(classDetails);
    long t2 = System.nanoTime();
    if (instrument) {
      motuPhase(className, "instrument");
      classBytes = classInstrumentor.instrument(classDetails, config, classNodeProvider);
      maybeDumpClassBytes(classDetails, classBytes);
    }
    long t3 = System.nanoTime();
    ensurePackage(className);
    motuPackageNs += System.nanoTime() - t3;
    motuPhase(className, "fix");
    // The android-all jar staged by MotuPrefix already went through MotuClassFix; a class this loader
    // instrumented itself, or one from elsewhere, did not. (Fixing twice is harmless, only slow: a
    // rewritten delegator no longer matches, and the countNatives probe needs this pass.)
    if (!(motuFromUrls && !instrument && motuPrefixed() && !MotuNativeCount.ON)) {
      classBytes = MotuClassFix.fix(classBytes);
      motuFixed++;
    }
    if (!instrument) MotuBootClasses.record(className);
    long t4 = System.nanoTime();
    motuPhase(className, "define " + classBytes.length + "b");
    Class<?> c = defineClass(className, classBytes, 0, classBytes.length);
    long t5 = System.nanoTime();
    motuReadNs += t1 - t0;
    motuDetailsNs += t2 - t1;
    motuInstrumentNs += t3 - t2;
    motuFixNs += t4 - t3;
    motuDefineNs += t5 - t4;
    motuClasses++;
    MOTU_RECENT[motuRecentAt++ & 31] = className;
    motuPhase(outer, outerPhase);
    return c;
  }

  private void maybeDumpClassBytes(ClassDetails classDetails, byte[] classBytes) {
    if (!Strings.isNullOrEmpty(dumpClassesDirectory)) {
      String outputClassName =
          classDetails.getName() + "-robo-instrumented-" + DUMP_CLASSES_COUNTER.getAndIncrement();
      Path path = Paths.get(dumpClassesDirectory, outputClassName + ".class");
      try {
        Files.write(path, classBytes);
      } catch (IOException e) {
        throw new AssertionError(e);
      }
    }
  }

  private byte[] getByteCode(String className) throws ClassNotFoundException {
    try (InputStream classBytesStream = getClassBytesAsStreamPreferringLocalUrls(className)) {
      if (classBytesStream == null) {
        throw new ClassNotFoundException(className);
      }

      return classBytesStream.readAllBytes();
    } catch (IOException e) {
      throw new ClassNotFoundException("couldn't load " + className, e);
    }
  }

  private void ensurePackage(final String className) {
    int lastDotIndex = className.lastIndexOf('.');
    if (lastDotIndex != -1) {
      String pckgName = className.substring(0, lastDotIndex);
      Package pckg = getPackage(pckgName);
      if (pckg == null) {
        definePackage(pckgName, null, null, null, null, null, null, null);
      }
    }
  }

  @Override
  public void close() throws IOException {
    synchronized (serviceLoaderResources) {
      try {
        super.close();
        resourceProvider.close();
      } finally {
        // A resource-provider failure can follow a successful URLClassLoader close.
        isClosed = true;
        serviceLoaderResources.clear();
      }
    }
  }
}
