package System;

public class ObjectDisposedException extends IllegalStateException {
    public ObjectDisposedException() {
        super("Cannot access a disposed object.");
    }

    public ObjectDisposedException(String message) {
        super(message);
    }

    public ObjectDisposedException(String message, Throwable inner) {
        super(message, inner);
    }

    public String get_Message() {
        return getMessage();
    }
}
