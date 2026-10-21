package java.lang.reflect;

public final class Array {
    private Array() {}

    private static native Object newInstance0(Class<?> componentType, int length);

    public static Object newInstance(Class<?> componentType, int length) throws NegativeArraySizeException {
        return newInstance0(componentType, length);
    }

    public static Object newInstance(Class<?> componentType, int... dimensions) {
        if (dimensions.length == 0) throw new IllegalArgumentException("Empty dimensions array");
        return make(componentType, dimensions, 0);
    }

    private static Object make(Class<?> c, int[] dims, int i) {
        if (i == dims.length - 1) return newInstance0(c, dims[i]);
        Class<?> inner = c;
        for (int k = i + 1; k < dims.length; k++) inner = newInstance0(inner, 0).getClass();
        Object[] a = (Object[]) newInstance0(inner, dims[i]);
        for (int k = 0; k < a.length; k++) a[k] = make(c, dims, i + 1);
        return a;
    }

    public static native int getLength(Object array);

    public static Object get(Object array, int index) {
        if (array instanceof Object[] a) return a[index];
        if (array instanceof int[] a) return a[index];
        if (array instanceof long[] a) return a[index];
        if (array instanceof double[] a) return a[index];
        if (array instanceof float[] a) return a[index];
        if (array instanceof char[] a) return a[index];
        if (array instanceof byte[] a) return a[index];
        if (array instanceof short[] a) return a[index];
        if (array instanceof boolean[] a) return a[index];
        throw new IllegalArgumentException("Argument is not an array");
    }

    public static void set(Object array, int index, Object value) {
        if (array instanceof Object[] a) a[index] = value;
        else if (array instanceof int[] a) a[index] = (Integer) value;
        else if (array instanceof long[] a) a[index] = (Long) value;
        else if (array instanceof double[] a) a[index] = (Double) value;
        else if (array instanceof float[] a) a[index] = (Float) value;
        else if (array instanceof char[] a) a[index] = (Character) value;
        else if (array instanceof byte[] a) a[index] = (Byte) value;
        else if (array instanceof short[] a) a[index] = (Short) value;
        else if (array instanceof boolean[] a) a[index] = (Boolean) value;
        else throw new IllegalArgumentException("Argument is not an array");
    }
}
