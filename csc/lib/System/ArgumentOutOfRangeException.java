package System;

public class ArgumentOutOfRangeException extends IllegalArgumentException {
    public ArgumentOutOfRangeException() {
        super("Specified argument was out of the range of valid values.");
    }

    public ArgumentOutOfRangeException(String paramName) {
        super("Specified argument was out of the range of valid values. (Parameter '" + paramName + "')");
    }

    public ArgumentOutOfRangeException(String paramName, String message) {
        super(message + " (Parameter '" + paramName + "')");
    }

    public ArgumentOutOfRangeException(String message, Throwable inner) {
        super(message, inner);
    }

    public String get_Message() {
        return getMessage();
    }
}
