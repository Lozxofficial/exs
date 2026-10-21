package java.lang;

public class Object {
    public Object() {}

    public final native Class<?> getClass();

    public native int hashCode();

    public boolean equals(Object obj) {
        return this == obj;
    }

    protected native Object clone() throws CloneNotSupportedException;

    public String toString() {
        return getClass().getName() + "@" + Integer.toHexString(hashCode());
    }

    public final native void notify();

    public final native void notifyAll();

    public final void wait() throws InterruptedException {
        throw new IllegalMonitorStateException("exs runs one thread: nothing can notify");
    }

    public final void wait(long timeoutMillis) throws InterruptedException {
        Thread.sleep(timeoutMillis);
    }

    public final void wait(long timeoutMillis, int nanos) throws InterruptedException {
        Thread.sleep(timeoutMillis);
    }

    @Deprecated
    protected void finalize() throws Throwable {}
}
