package java.lang;

import java.io.PrintStream;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.List;

public class Throwable implements java.io.Serializable {
    private String detailMessage;
    private Throwable cause = this;
    private StackTraceElement[] stackTrace;
    private List<Throwable> suppressed;
    private boolean writable = true, suppressible = true;

    private static final StackTraceElement[] EMPTY_TRACE = new StackTraceElement[0];

    public Throwable() {
        fillInStackTrace();
    }

    public Throwable(String message) {
        fillInStackTrace();
        detailMessage = message;
    }

    public Throwable(String message, Throwable cause) {
        fillInStackTrace();
        detailMessage = message;
        this.cause = cause;
    }

    public Throwable(Throwable cause) {
        fillInStackTrace();
        detailMessage = cause == null ? null : cause.toString();
        this.cause = cause;
    }

    protected Throwable(String message, Throwable cause, boolean enableSuppression, boolean writableStackTrace) {
        if (writableStackTrace) fillInStackTrace();
        else stackTrace = EMPTY_TRACE;
        writable = writableStackTrace;
        suppressible = enableSuppression;
        detailMessage = message;
        this.cause = cause;
    }

    private native StackTraceElement[] trace0();

    public synchronized Throwable fillInStackTrace() {
        if (writable) stackTrace = trace0();
        return this;
    }

    public String getMessage() {
        return detailMessage;
    }

    public String getLocalizedMessage() {
        return getMessage();
    }

    public synchronized Throwable getCause() {
        return cause == this ? null : cause;
    }

    public synchronized Throwable initCause(Throwable cause) {
        if (this.cause != this)
            throw new IllegalStateException("Can't overwrite cause with " + String.valueOf(cause), this);
        if (cause == this) throw new IllegalArgumentException("Self-causation not permitted", this);
        this.cause = cause;
        return this;
    }

    public String toString() {
        String s = getClass().getName();
        String message = getLocalizedMessage();
        return message != null ? s + ": " + message : s;
    }

    public StackTraceElement[] getStackTrace() {
        return stackTrace == null ? EMPTY_TRACE : stackTrace.clone();
    }

    public void setStackTrace(StackTraceElement[] stackTrace) {
        for (StackTraceElement e : stackTrace)
            if (e == null) throw new NullPointerException("stackTrace[i]");
        if (writable) this.stackTrace = stackTrace.clone();
    }

    public final synchronized void addSuppressed(Throwable exception) {
        if (exception == this) throw new IllegalArgumentException("Self-suppression not permitted", exception);
        if (exception == null) throw new NullPointerException("Cannot suppress a null exception.");
        if (!suppressible) return;
        if (suppressed == null) suppressed = new ArrayList<>(1);
        suppressed.add(exception);
    }

    public final synchronized Throwable[] getSuppressed() {
        if (suppressed == null) return new Throwable[0];
        return suppressed.toArray(new Throwable[0]);
    }

    public void printStackTrace() {
        printStackTrace(System.err);
    }

    public void printStackTrace(PrintStream s) {
        StringBuilder sb = new StringBuilder();
        describe(sb, null, "", "");
        s.print(sb);
        s.flush();
    }

    public void printStackTrace(PrintWriter s) {
        StringBuilder sb = new StringBuilder();
        describe(sb, null, "", "");
        s.print(sb);
        s.flush();
    }

    private void describe(StringBuilder sb, StackTraceElement[] enclosing, String caption, String prefix) {
        StackTraceElement[] trace = getStackTrace();
        int m = trace.length - 1;
        if (enclosing != null) {
            int n = enclosing.length - 1;
            while (m >= 0 && n >= 0 && trace[m].equals(enclosing[n])) {
                m--;
                n--;
            }
        }
        int inCommon = trace.length - 1 - m;
        sb.append(prefix).append(caption).append(this).append('\n');
        for (int i = 0; i <= m; i++) sb.append(prefix).append("\tat ").append(trace[i]).append('\n');
        if (inCommon != 0) sb.append(prefix).append("\t... ").append(inCommon).append(" more\n");
        for (Throwable se : getSuppressed()) se.describe(sb, trace, "Suppressed: ", prefix + "\t");
        Throwable ourCause = getCause();
        if (ourCause != null) ourCause.describe(sb, trace, "Caused by: ", prefix);
    }
}
