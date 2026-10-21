package java.util;

public class FormatFlagsConversionMismatchException extends IllegalFormatException {
    private final String f;
    private final char c;
    public FormatFlagsConversionMismatchException(String f, char c) {
        this.f = f;
        this.c = c;
    }

    public String getMessage() {
        return "Conversion = " + c + ", Flags = " + f;
    }
}
