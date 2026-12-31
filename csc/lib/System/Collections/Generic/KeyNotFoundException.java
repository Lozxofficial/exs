package System.Collections.Generic;

public class KeyNotFoundException extends RuntimeException {
    public KeyNotFoundException() {
        super("The given key was not present in the dictionary.");
    }

    public KeyNotFoundException(String message) {
        super(message);
    }

    public KeyNotFoundException(String message, Throwable inner) {
        super(message, inner);
    }

    public String get_Message() {
        return getMessage();
    }
}
