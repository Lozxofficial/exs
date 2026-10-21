package java.lang.invoke;

// See MethodHandles: exs has no method handle objects.
public abstract class MethodHandle {
    MethodHandle() {}

    public MethodType type() {
        throw new UnsupportedOperationException("method handles");
    }
}
