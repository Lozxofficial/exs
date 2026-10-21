package java.lang;

public class InternalError extends VirtualMachineError {
    public InternalError() {}

    public InternalError(String message) {
        super(message);
    }

    public InternalError(Throwable cause) {
        super(cause);
    }

    public InternalError(String message, Throwable cause) {
        super(message, cause);
    }
}
