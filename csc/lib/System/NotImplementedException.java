package System;

public class NotImplementedException extends RuntimeException {
    public NotImplementedException() {
        super("The method or operation is not implemented.");
    }

    public NotImplementedException(String message) {
        super(message);
    }

    public NotImplementedException(String message, Throwable inner) {
        super(message, inner);
    }

    public String get_Message() {
        return getMessage();
    }
}
