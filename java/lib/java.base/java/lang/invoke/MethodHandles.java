package java.lang.invoke;

// The invokedynamic bootstraps run inside the exs JVM (vm/indy.c); these
// classes exist so that javac can compile the class library against them.
public class MethodHandles {
    private MethodHandles() {}

    public static Lookup lookup() {
        throw new UnsupportedOperationException("method handles");
    }

    public static final class Lookup {
        private Lookup() {}

        public Class<?> lookupClass() {
            throw new UnsupportedOperationException("method handles");
        }
    }
}
