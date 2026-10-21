package java.util.stream;

import java.util.ArrayList;
import java.util.List;

// a pipeline's close handlers, shared by all its stages
final class Closer {
    private List<Runnable> handlers;
    private boolean closed;
    boolean parallel;

    void add(Runnable r) {
        if (closed) throw new IllegalStateException("stream has already been operated upon or closed");
        if (handlers == null) handlers = new ArrayList<>();
        handlers.add(r);
    }

    void close() {
        if (closed) return;
        closed = true;
        if (handlers == null) return;
        Throwable first = null;
        for (Runnable r : handlers) {
            try {
                r.run();
            } catch (Throwable t) {
                if (first == null) first = t;
                else if (first != t) first.addSuppressed(t);
            }
        }
        if (first instanceof RuntimeException re) throw re;
        if (first instanceof Error e) throw e;
    }

    static Closer both(Closer a, Closer b) {
        Closer c = new Closer();
        c.add(() -> {
            try {
                a.close();
            } finally {
                b.close();
            }
        });
        return c;
    }
}
