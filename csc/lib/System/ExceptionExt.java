package System;

// members of Exception (java.lang.Throwable), with .NET names and messages
public final class ExceptionExt {
    private ExceptionExt() {}

    public static String get_Message(Throwable t) { return Rt.ExceptionMessage(t); }
    public static Throwable get_InnerException(Throwable t) { return t.getCause(); }
    public static String get_StackTrace(Throwable t) {
        StringBuilder sb = new StringBuilder();
        for (StackTraceElement e : t.getStackTrace()) {
            if (sb.length() > 0) sb.append('\n');
            sb.append("   at ").append(e.getClassName().replace('/', '.')).append('.').append(e.getMethodName()).append("()");
        }
        return sb.toString();
    }
    public static String get_Source(Throwable t) { return "Program"; }
    public static String ToString(Throwable t) { return Rt.ExceptionString(t); }
    public static Throwable GetBaseException(Throwable t) {
        while (t.getCause() != null) t = t.getCause();
        return t;
    }
}
