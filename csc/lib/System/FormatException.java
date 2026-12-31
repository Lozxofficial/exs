package System;

public class FormatException extends IllegalArgumentException {
    public FormatException() {
        super("One of the identified items was in an invalid format.");
    }

    public FormatException(String message) {
        super(message);
    }

    public FormatException(String message, Throwable inner) {
        super(message, inner);
    }

    public String get_Message() {
        return getMessage();
    }
}
