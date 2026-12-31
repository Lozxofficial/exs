package System;

// static members of object (object.Equals, ReferenceEquals) and GetType
public final class ObjectExt {
    private ObjectExt() {}

    public static boolean Equals(Object a, Object b) {
        return a == b || (a != null && a.equals(b));
    }

    public static boolean ReferenceEquals(Object a, Object b) {
        return a == b;
    }

    public static Type GetType(Object o) {
        return new Type(o.getClass());
    }
}
