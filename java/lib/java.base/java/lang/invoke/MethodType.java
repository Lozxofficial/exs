package java.lang.invoke;

// See MethodHandles.
public final class MethodType implements TypeDescriptor {
    private MethodType() {}

    public String descriptorString() {
        throw new UnsupportedOperationException("method handles");
    }
}
