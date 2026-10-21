package java.lang;

public class Runtime {
    private static final Runtime current = new Runtime();

    private Runtime() {}

    public static Runtime getRuntime() {
        return current;
    }

    public void exit(int status) {
        Shutdown.exit(status);
    }

    public void halt(int status) {
        System.halt0(status);
    }

    public void addShutdownHook(Thread hook) {
        Shutdown.add(hook);
    }

    public boolean removeShutdownHook(Thread hook) {
        return Shutdown.remove(hook);
    }

    public native int availableProcessors();

    public native long freeMemory();

    public native long totalMemory();

    public native long maxMemory();

    public native void gc();

    public void runFinalization() {}

    public static Version version() {
        return new Version();
    }

    public static final class Version {
        public int feature() {
            return 21;
        }

        public String toString() {
            return "21";
        }
    }
}
