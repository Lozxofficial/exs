package System;

public class ArgumentNullException extends IllegalArgumentException {
    public ArgumentNullException() {
        super("Value cannot be null.");
    }

    public ArgumentNullException(String paramName) {
        super("Value cannot be null. (Parameter '" + paramName + "')");
    }

    public ArgumentNullException(String message, Throwable inner) {
        super(message, inner);
    }

    public String get_Message() {
        return getMessage();
    }
}
