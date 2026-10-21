package java.lang;

import java.util.ArrayList;

// Shutdown hooks run one after another (exs runs one thread), then the
// standard streams are flushed.
final class Shutdown {
    private static ArrayList<Thread> hooks = new ArrayList<>();
    private static boolean running;

    private Shutdown() {}

    static void add(Thread hook) {
        if (running) throw new IllegalStateException("Shutdown in progress");
        if (hooks.contains(hook)) throw new IllegalArgumentException("Hook previously registered");
        hooks.add(hook);
    }

    static boolean remove(Thread hook) {
        if (running) throw new IllegalStateException("Shutdown in progress");
        return hooks.remove(hook);
    }

    // called by the VM when main returns
    static void shutdown() {
        if (running) return;
        running = true;
        for (Thread t : hooks) {
            try {
                t.run();
            } catch (Throwable e) {
                Thread.dispatchUncaughtException(e);
            }
        }
        System.out.flush();
        System.err.flush();
    }

    static void exit(int status) {
        shutdown();
        System.halt0(status);
    }
}
