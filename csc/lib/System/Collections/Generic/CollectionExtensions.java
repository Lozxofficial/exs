package System.Collections.Generic;

// extension methods on collections
public final class CollectionExtensions {
    private CollectionExtensions() {}

    public static <K, V> V GetValueOrDefault(IReadOnlyDictionary<K, V> d, K k) {
        @SuppressWarnings("unchecked")
        V[] out = (V[]) new Object[1];
        return d.TryGetValue(k, out) ? out[0] : null;
    }

    public static <K, V> V GetValueOrDefault(IReadOnlyDictionary<K, V> d, K k, V def) {
        @SuppressWarnings("unchecked")
        V[] out = (V[]) new Object[1];
        return d.TryGetValue(k, out) ? out[0] : def;
    }

    public static <T> IReadOnlyList<T> AsReadOnly(IList<T> l) {
        return l;
    }
}
