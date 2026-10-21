package java.lang.runtime;

import java.lang.invoke.CallSite;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

// Pattern switches: the JVM implements these bootstraps itself.
public class SwitchBootstraps {
    private SwitchBootstraps() {}

    public static CallSite typeSwitch(MethodHandles.Lookup lookup, String invocationName, MethodType invocationType,
            Object... labels) {
        throw new UnsupportedOperationException("method handles");
    }

    public static CallSite enumSwitch(MethodHandles.Lookup lookup, String invocationName, MethodType invocationType,
            Object... labels) {
        throw new UnsupportedOperationException("method handles");
    }
}
