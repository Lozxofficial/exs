package java.util;

public class MissingFormatWidthException extends IllegalFormatException {
    private final String s;
    public MissingFormatWidthException(String s) {
        this.s = s;
    }

    public String getMessage() {
        return s;
    }
}
