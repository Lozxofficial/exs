package java.lang.runtime;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.TypeDescriptor;

// Records' toString, hashCode and equals: the JVM implements this bootstrap itself.
public class ObjectMethods {
    private ObjectMethods() {}

    public static Object bootstrap(MethodHandles.Lookup lookup, String methodName, TypeDescriptor type, Class<?> recordClass,
            String names, MethodHandle... getters) throws Throwable {
        throw new UnsupportedOperationException("method handles");
    }
}
