package nativelib;

/** Loads each library named on the command line, as an app would: its image, its static initialisers, its JNI_OnLoad. */
public class LoadLibs {
    public static void main(String[] args) {
        for (String lib : args) {
            long t = System.nanoTime();
            System.loadLibrary(lib);
            System.out.println("loaded " + lib + " in " + (System.nanoTime() - t) / 1000000 + " ms");
        }
    }
}
