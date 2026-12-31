package System;

public class TimeoutException extends RuntimeException {
    public TimeoutException() {
        super("The operation has timed out.");
    }

    public TimeoutException(String message) {
        super(message);
    }

    public TimeoutException(String message, Throwable inner) {
        super(message, inner);
    }

    public String get_Message() {
        return getMessage();
    }
}
