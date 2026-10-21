package java.util;

public class IllegalFormatConversionException extends IllegalFormatException {
    private final char c;
    private final Class<?> arg;
    public IllegalFormatConversionException(char c, Class<?> arg) {
        this.c = c;
        this.arg = arg;
    }

    public String getMessage() {
        return c + " != " + arg.getName();
    }
}
