package System;

public class OverflowException extends ArithmeticException {
    public OverflowException() {
        super("Arithmetic operation resulted in an overflow.");
    }

    public OverflowException(String message) {
        super(message);
    }

    public OverflowException(String message, Throwable inner) {
        super(message);
        initCause(inner);
    }

    public String get_Message() {
        return getMessage();
    }
}
