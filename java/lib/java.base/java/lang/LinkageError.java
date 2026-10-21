package java.lang;

public class LinkageError extends Error {
    public LinkageError() {}

    public LinkageError(String message) {
        super(message);
    }

    public LinkageError(Throwable cause) {
        super(cause);
    }

    public LinkageError(String message, Throwable cause) {
        super(message, cause);
    }
}
