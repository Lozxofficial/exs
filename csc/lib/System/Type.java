package System;

// what GetType() returns: the name of a class
public final class Type {
    private final Class<?> c;

    public Type(Class<?> c) {
        this.c = c;
    }

    public String get_Name() {
        if (Throwable.class.isAssignableFrom(c) && c.getName().startsWith("java.")) {
            String f = get_FullName();
            return f.substring(f.lastIndexOf('.') + 1);
        }
        String n = c.getName();
        n = n.substring(n.lastIndexOf('.') + 1);
        n = n.substring(n.lastIndexOf('$') + 1);
        switch (c.getName()) {
        case "java.lang.Integer": return "Int32";
        case "java.lang.Long": return "Int64";
        case "java.lang.Double": return "Double";
        case "java.lang.Boolean": return "Boolean";
        case "java.lang.Character": return "Char";
        case "java.lang.Float": return "Single";
        case "java.lang.Throwable": return "Exception";
        }
        return n;
    }

    public String get_FullName() {
        if (Throwable.class.isAssignableFrom(c) && c.getName().startsWith("java.")) {
            switch (c.getName()) {
            case "java.lang.Throwable": return "System.Exception";
            case "java.lang.RuntimeException": return "System.SystemException";
            case "java.lang.IllegalArgumentException": return "System.ArgumentException";
            case "java.lang.IllegalStateException": return "System.InvalidOperationException";
            case "java.lang.UnsupportedOperationException": return "System.NotSupportedException";
            case "java.lang.ArithmeticException": return "System.DivideByZeroException";
            case "java.lang.ArrayIndexOutOfBoundsException":
            case "java.lang.StringIndexOutOfBoundsException":
            case "java.lang.IndexOutOfBoundsException": return "System.IndexOutOfRangeException";
            case "java.lang.NullPointerException": return "System.NullReferenceException";
            case "java.lang.ClassCastException": return "System.InvalidCastException";
            case "java.lang.NumberFormatException": return "System.FormatException";
            }
        }
        switch (c.getName()) {
        case "java.lang.Integer": return "System.Int32";
        case "java.lang.String": return "System.String";
        case "java.lang.Double": return "System.Double";
        case "java.lang.Throwable": return "System.Exception";
        }
        return c.getName().replace('$', '+');
    }

    @Override
    public String toString() {
        return get_FullName();
    }

    @Override
    public boolean equals(Object o) {
        return o instanceof Type && ((Type) o).c == c;
    }

    @Override
    public int hashCode() {
        return c.hashCode();
    }
}
