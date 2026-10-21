package java.lang;

public class ExceptionInInitializerError extends LinkageError {
    private final Throwable exception;

    public ExceptionInInitializerError() {
        exception = null;
    }

    public ExceptionInInitializerError(Throwable thrown) {
        super(null, thrown);
        exception = thrown;
    }

    public ExceptionInInitializerError(String s) {
        super(s);
        exception = null;
    }

    public Throwable getException() {
        return exception;
    }
}
