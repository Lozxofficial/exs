package System.IO;

public class InvalidDataException extends RuntimeException {
    public InvalidDataException() {
        super("Found invalid data while decoding.");
    }

    public InvalidDataException(String message) {
        super(message);
    }

    public InvalidDataException(String message, Throwable inner) {
        super(message, inner);
    }

    public String get_Message() {
        return getMessage();
    }
}
