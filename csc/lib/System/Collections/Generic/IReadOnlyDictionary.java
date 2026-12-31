package System.Collections.Generic;

public interface IReadOnlyDictionary<K, V> extends IReadOnlyCollection<KeyValuePair<K, V>> {
    V get_Item(K key);
    boolean ContainsKey(K key);
    boolean TryGetValue(K key, V[] value);
    Iterable<K> get_Keys();
    Iterable<V> get_Values();
}
