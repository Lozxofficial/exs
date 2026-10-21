package java.lang;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.PrintStream;
import java.util.HashMap;
import java.util.Map;
import java.util.Properties;

public final class System {
    private System() {}

    public static final InputStream in;
    public static final PrintStream out;
    public static final PrintStream err;
    private static final Properties props = new Properties();
    private static Map<String, String> env;

    static {
        String[] p = initProperties();
        for (int i = 0; i + 1 < p.length; i += 2) props.setProperty(p[i], p[i + 1]);
        in = new BufferedInputStream(new FileInputStream(FileDescriptor.in));
        out = new PrintStream(new BufferedOutputStream(new FileOutputStream(FileDescriptor.out), 8192), true);
        err = new PrintStream(new BufferedOutputStream(new FileOutputStream(FileDescriptor.err), 512), true);
    }

    private static native String[] initProperties();
    private static native String getenv0(String name);
    private static native String[] getenvAll();
    static native void halt0(int status);
    private static native void setIn0(InputStream in);
    private static native void setOut0(PrintStream out);
    private static native void setErr0(PrintStream err);

    public static void setIn(InputStream in) {
        setIn0(in);
    }

    public static void setOut(PrintStream out) {
        setOut0(out);
    }

    public static void setErr(PrintStream err) {
        setErr0(err);
    }

    public static native long currentTimeMillis();

    public static native long nanoTime();

    public static native void arraycopy(Object src, int srcPos, Object dest, int destPos, int length);

    public static native int identityHashCode(Object x);

    public static Properties getProperties() {
        return props;
    }

    public static String lineSeparator() {
        return "\n";
    }

    public static String getProperty(String key) {
        checkKey(key);
        return props.getProperty(key);
    }

    public static String getProperty(String key, String def) {
        checkKey(key);
        return props.getProperty(key, def);
    }

    public static String setProperty(String key, String value) {
        checkKey(key);
        return (String) props.setProperty(key, value);
    }

    public static String clearProperty(String key) {
        checkKey(key);
        return (String) props.remove(key);
    }

    private static void checkKey(String key) {
        if (key == null) throw new NullPointerException("key can't be null");
        if (key.isEmpty()) throw new IllegalArgumentException("key can't be empty");
    }

    public static String getenv(String name) {
        if (name == null) throw new NullPointerException();
        return getenv0(name);
    }

    public static Map<String, String> getenv() {
        if (env == null) {
            Map<String, String> m = new HashMap<>();
            for (String kv : getenvAll()) {
                int eq = kv.indexOf('=');
                if (eq > 0) m.put(kv.substring(0, eq), kv.substring(eq + 1));
            }
            env = java.util.Collections.unmodifiableMap(m);
        }
        return env;
    }

    public static void exit(int status) {
        Runtime.getRuntime().exit(status);
    }

    public static void gc() {
        Runtime.getRuntime().gc();
    }

    public static void runFinalization() {}

    public static java.io.Console console() {
        return null;
    }

    public static SecurityManager getSecurityManager() {
        return null;
    }
}
