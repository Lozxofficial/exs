package System.Collections.Generic;

import System.Rt;

public final class KeyValuePair<K, V> {
    private final K key;
    private final V value;

    public KeyValuePair(K key, V value) {
        this.key = key;
        this.value = value;
    }

    public K get_Key() { return key; }
    public V get_Value() { return value; }

    public void Deconstruct(K[] k, V[] v) {
        k[0] = key;
        v[0] = value;
    }

    @Override
    public String toString() {
        return "[" + Rt.Str(key) + ", " + Rt.Str(value) + "]";
    }

    @Override
    public boolean equals(Object o) {
        if (!(o instanceof KeyValuePair)) return false;
        KeyValuePair<?, ?> p = (KeyValuePair<?, ?>) o;
        return java.util.Objects.equals(key, p.key) && java.util.Objects.equals(value, p.value);
    }

    @Override
    public int hashCode() {
        return java.util.Objects.hashCode(key) * 31 + java.util.Objects.hashCode(value);
    }
}
