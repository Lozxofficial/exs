package java.lang;

public class EnumConstantNotPresentException extends RuntimeException {
    public EnumConstantNotPresentException() {}

    public EnumConstantNotPresentException(String message) {
        super(message);
    }
}
