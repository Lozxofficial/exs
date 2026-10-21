package java.lang;

// exs's JVM runs one thread. The main thread exists; starting another one
// throws UnsupportedOperationException.
public class Thread implements Runnable {
    public static final int MIN_PRIORITY = 1;
    public static final int NORM_PRIORITY = 5;
    public static final int MAX_PRIORITY = 10;

    private static final Thread main = new Thread(null, null, "main");
    private static int counter;
    private static UncaughtExceptionHandler defaultHandler;

    private final Runnable target;
    private String name;
    private boolean daemon, interrupted;
    private int priority = NORM_PRIORITY;
    private final long tid;
    private UncaughtExceptionHandler handler;

    @FunctionalInterface
    public interface UncaughtExceptionHandler {
        void uncaughtException(Thread t, Throwable e);
    }

    public enum State { NEW, RUNNABLE, BLOCKED, WAITING, TIMED_WAITING, TERMINATED }

    public Thread() {
        this(null, null, "Thread-" + counter++);
    }

    public Thread(Runnable task) {
        this(null, task, "Thread-" + counter++);
    }

    public Thread(String name) {
        this(null, null, name);
    }

    public Thread(Runnable task, String name) {
        this(null, task, name);
    }

    public Thread(ThreadGroup group, Runnable task) {
        this(group, task, "Thread-" + counter++);
    }

    public Thread(ThreadGroup group, Runnable task, String name) {
        this.target = task;
        this.name = name;
        this.tid = main == null ? 1 : counter + 1;
    }

    public static Thread currentThread() {
        return main;
    }

    private static native void sleep0(long millis);

    public static void sleep(long millis) throws InterruptedException {
        if (millis < 0) throw new IllegalArgumentException("timeout value is negative");
        sleep0(millis);
    }

    public static void sleep(long millis, int nanos) throws InterruptedException {
        sleep(millis + (nanos >= 500000 ? 1 : 0));
    }

    public static void yield() {}

    public static void onSpinWait() {}

    public static boolean interrupted() {
        boolean was = main.interrupted;
        main.interrupted = false;
        return was;
    }

    public void start() {
        throw new UnsupportedOperationException("exs's Java runs a single thread; threads cannot be started yet");
    }

    public void run() {
        if (target != null) target.run();
    }

    public void interrupt() {
        interrupted = true;
    }

    public boolean isInterrupted() {
        return interrupted;
    }

    public final boolean isAlive() {
        return this == main;
    }

    public final void join() throws InterruptedException {}

    public final void join(long millis) throws InterruptedException {}

    public final void setPriority(int newPriority) {
        priority = newPriority;
    }

    public final int getPriority() {
        return priority;
    }

    public final void setName(String name) {
        this.name = name;
    }

    public final String getName() {
        return name;
    }

    public final void setDaemon(boolean on) {
        daemon = on;
    }

    public final boolean isDaemon() {
        return daemon;
    }

    @Deprecated
    public long getId() {
        return tid;
    }

    public final long threadId() {
        return tid;
    }

    public final boolean isVirtual() {
        return false;
    }

    public State getState() {
        return this == main ? State.RUNNABLE : State.NEW;
    }

    public StackTraceElement[] getStackTrace() {
        return new Throwable().getStackTrace();
    }

    public static void dumpStack() {
        new Exception("Stack trace").printStackTrace();
    }

    public void setUncaughtExceptionHandler(UncaughtExceptionHandler ueh) {
        handler = ueh;
    }

    public UncaughtExceptionHandler getUncaughtExceptionHandler() {
        return handler;
    }

    public static void setDefaultUncaughtExceptionHandler(UncaughtExceptionHandler ueh) {
        defaultHandler = ueh;
    }

    public static UncaughtExceptionHandler getDefaultUncaughtExceptionHandler() {
        return defaultHandler;
    }

    public String toString() {
        return "Thread[#" + tid + "," + name + "," + priority + ",main]";
    }

    // the VM calls this with an exception main did not catch
    static void dispatchUncaughtException(Throwable e) {
        UncaughtExceptionHandler h = main.handler != null ? main.handler : defaultHandler;
        if (h != null) {
            h.uncaughtException(main, e);
            return;
        }
        System.out.flush();
        System.err.print("Exception in thread \"" + main.name + "\" ");
        e.printStackTrace(System.err);
    }
}
