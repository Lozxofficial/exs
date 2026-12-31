package System.Collections.Generic;

public interface IDictionary<K, V> extends IReadOnlyDictionary<K, V> {
    void set_Item(K key, V value);
    void Add(K key, V value);
    boolean Remove(K key);
    void Clear();
}
