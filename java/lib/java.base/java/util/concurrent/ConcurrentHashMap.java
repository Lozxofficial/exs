package java.util.concurrent;

import java.util.AbstractMap;
import java.util.Collection;
import java.util.HashMap;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.function.BiFunction;
import java.util.function.Function;

// One thread runs at a time on exs, so this is a HashMap that refuses nulls.
public class ConcurrentHashMap<K, V> extends AbstractMap<K, V> implements ConcurrentMap<K, V>, java.io.Serializable {
    private final HashMap<K, V> m;

    public ConcurrentHashMap() {
        m = new HashMap<>();
    }

    public ConcurrentHashMap(int initialCapacity) {
        if (initialCapacity < 0) throw new IllegalArgumentException();
        m = new HashMap<>(initialCapacity + (initialCapacity >>> 1) + 1);
    }

    public ConcurrentHashMap(int initialCapacity, float loadFactor) {
        this(initialCapacity);
    }

    public ConcurrentHashMap(int initialCapacity, float loadFactor, int concurrencyLevel) {
        this(initialCapacity);
    }

    public ConcurrentHashMap(Map<? extends K, ? extends V> map) {
        m = new HashMap<>();
        putAll(map);
    }

    public int size() {
        return m.size();
    }

    public boolean isEmpty() {
        return m.isEmpty();
    }

    public V get(Object key) {
        return m.get(Objects.requireNonNull(key));
    }

    public boolean containsKey(Object key) {
        return m.containsKey(Objects.requireNonNull(key));
    }

    public boolean containsValue(Object value) {
        return m.containsValue(Objects.requireNonNull(value));
    }

    public boolean contains(Object value) {
        return containsValue(value);
    }

    public V put(K key, V value) {
        return m.put(Objects.requireNonNull(key), Objects.requireNonNull(value));
    }

    public void putAll(Map<? extends K, ? extends V> map) {
        for (Map.Entry<? extends K, ? extends V> e : map.entrySet()) put(e.getKey(), e.getValue());
    }

    public V remove(Object key) {
        return m.remove(Objects.requireNonNull(key));
    }

    public void clear() {
        m.clear();
    }

    public Set<K> keySet() {
        return m.keySet();
    }

    public Collection<V> values() {
        return m.values();
    }

    public Set<Map.Entry<K, V>> entrySet() {
        return m.entrySet();
    }

    public V getOrDefault(Object key, V defaultValue) {
        V v = get(key);
        return v == null ? defaultValue : v;
    }

    public V putIfAbsent(K key, V value) {
        return m.putIfAbsent(Objects.requireNonNull(key), Objects.requireNonNull(value));
    }

    public boolean remove(Object key, Object value) {
        Objects.requireNonNull(key);
        return value != null && m.remove(key, value);
    }

    public boolean replace(K key, V oldValue, V newValue) {
        return m.replace(Objects.requireNonNull(key), Objects.requireNonNull(oldValue), Objects.requireNonNull(newValue));
    }

    public V replace(K key, V value) {
        return m.replace(Objects.requireNonNull(key), Objects.requireNonNull(value));
    }

    public V computeIfAbsent(K key, Function<? super K, ? extends V> mappingFunction) {
        return m.computeIfAbsent(Objects.requireNonNull(key), mappingFunction);
    }

    public V computeIfPresent(K key, BiFunction<? super K, ? super V, ? extends V> remappingFunction) {
        return m.computeIfPresent(Objects.requireNonNull(key), remappingFunction);
    }

    public V compute(K key, BiFunction<? super K, ? super V, ? extends V> remappingFunction) {
        return m.compute(Objects.requireNonNull(key), remappingFunction);
    }

    public V merge(K key, V value, BiFunction<? super V, ? super V, ? extends V> remappingFunction) {
        return m.merge(Objects.requireNonNull(key), Objects.requireNonNull(value), remappingFunction);
    }

    public long mappingCount() {
        return m.size();
    }

    public static <K> Set<K> newKeySet() {
        return java.util.Collections.newSetFromMap(new ConcurrentHashMap<>());
    }
}
