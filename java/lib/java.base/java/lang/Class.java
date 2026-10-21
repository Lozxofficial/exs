package java.lang;

public final class Class<T> implements java.io.Serializable, java.lang.reflect.Type {
    private long vmref; // the VM's class
    private String name;

    private Class() {}

    private native String getName0();
    private native String getSimpleName0();
    private native boolean isEnum0();
    private native boolean isRecord0();
    private native Object[] getEnumConstants0();
    private native Class<?>[] getInterfaces0();
    private native Object newInstance0();
    private static native Class<?> forName0(String name, boolean initialize);
    static native Class<?> getPrimitiveClass(String name);

    public String getName() {
        if (name == null) name = getName0();
        return name;
    }

    public String getSimpleName() {
        return getSimpleName0();
    }

    public String getTypeName() {
        if (isArray()) return getComponentType().getTypeName() + "[]";
        return getName();
    }

    public String getCanonicalName() {
        if (isArray()) return getComponentType().getCanonicalName() + "[]";
        return getName().replace('$', '.');
    }

    public String getPackageName() {
        Class<?> c = this;
        while (c.isArray()) c = c.getComponentType();
        if (c.isPrimitive()) return "java.lang";
        String n = c.getName();
        int dot = n.lastIndexOf('.');
        return dot < 0 ? "" : n.substring(0, dot);
    }

    public native Class<? super T> getSuperclass();
    public native boolean isInstance(Object obj);
    public native boolean isAssignableFrom(Class<?> cls);
    public native boolean isArray();
    public native boolean isPrimitive();
    public native boolean isInterface();
    public native int getModifiers();
    public native Class<?> getComponentType();
    public native boolean desiredAssertionStatus();

    public Class<?> componentType() {
        return getComponentType();
    }

    public Class<?>[] getInterfaces() {
        return getInterfaces0();
    }

    public boolean isEnum() {
        return isEnum0();
    }

    public boolean isRecord() {
        return isRecord0();
    }

    public boolean isAnnotation() {
        return false;
    }

    public boolean isSealed() {
        return false;
    }

    public boolean isHidden() {
        return getName().contains("$$Lambda");
    }

    public boolean isAnonymousClass() {
        return !isArray() && getSimpleName().isEmpty();
    }

    @SuppressWarnings("unchecked")
    public T[] getEnumConstants() {
        Object[] values = isEnum() ? getEnumConstants0() : null;
        return values == null ? null : (T[]) values.clone();
    }

    @SuppressWarnings("unchecked")
    public T cast(Object obj) {
        if (obj != null && !isInstance(obj))
            throw new ClassCastException("Cannot cast " + obj.getClass().getName() + " to " + getName());
        return (T) obj;
    }

    @SuppressWarnings("unchecked")
    @Deprecated
    public T newInstance() throws InstantiationException, IllegalAccessException {
        return (T) newInstance0();
    }

    public static Class<?> forName(String className) throws ClassNotFoundException {
        return forName0(className, true);
    }

    public static Class<?> forName(String name, boolean initialize, ClassLoader loader) throws ClassNotFoundException {
        return forName0(name, initialize);
    }

    public ClassLoader getClassLoader() {
        return null;
    }

    public String toString() {
        return (isInterface() ? "interface " : isPrimitive() ? "" : "class ") + getName();
    }

    public String toGenericString() {
        return toString();
    }

    public String descriptorString() {
        if (isPrimitive()) {
            return switch (getName()) {
                case "boolean" -> "Z";
                case "byte" -> "B";
                case "char" -> "C";
                case "short" -> "S";
                case "int" -> "I";
                case "long" -> "J";
                case "float" -> "F";
                case "double" -> "D";
                default -> "V";
            };
        }
        if (isArray()) return getName().replace('.', '/');
        return "L" + getName().replace('.', '/') + ";";
    }
}
