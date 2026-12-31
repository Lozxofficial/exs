package System.Collections.Generic;

import java.util.Iterator;
import java.util.Map;
import java.util.TreeMap;
import System.*;

public class SortedDictionary<K, V> implements IDictionary<K, V> {
    final TreeMap<K, V> m;

    public SortedDictionary() { m = new TreeMap<>(Comparers.natural()); }
    public SortedDictionary(java.util.Comparator<K> c) { m = new TreeMap<>(Comparers.of(c)); }
    public SortedDictionary(IReadOnlyDictionary<K, V> other) {
        this();
        for (KeyValuePair<K, V> p : other) m.put(p.get_Key(), p.get_Value());
    }

    public int get_Count() { return m.size(); }

    public V get_Item(K k) {
        if (!m.containsKey(k)) throw new KeyNotFoundException("The given key '" + Rt.Str(k) + "' was not present in the dictionary.");
        return m.get(k);
    }

    public void set_Item(K k, V v) { m.put(k, v); }

    public void Add(K k, V v) {
        if (m.containsKey(k)) throw new IllegalArgumentException("An item with the same key has already been added. Key: " + Rt.Str(k));
        m.put(k, v);
    }

    public boolean TryAdd(K k, V v) {
        if (m.containsKey(k)) return false;
        m.put(k, v);
        return true;
    }

    public boolean ContainsKey(K k) { return m.containsKey(k); }
    public boolean ContainsValue(V v) { return m.containsValue(v); }
    public boolean Remove(K k) { return m.remove(k) != null || false; }
    public void Clear() { m.clear(); }

    public boolean TryGetValue(K k, V[] out) {
        if (m.containsKey(k)) {
            out[0] = m.get(k);
            return true;
        }
        out[0] = null;
        return false;
    }

    public V GetValueOrDefault(K k) { return m.get(k); }

    public List<K> get_Keys() {
        List<K> r = new List<>();
        r.a.addAll(m.keySet());
        return r;
    }

    public List<V> get_Values() {
        List<V> r = new List<>();
        r.a.addAll(m.values());
        return r;
    }

    public Iterator<KeyValuePair<K, V>> iterator() {
        final Iterator<Map.Entry<K, V>> it = m.entrySet().iterator();
        return new Iterator<KeyValuePair<K, V>>() {
            public boolean hasNext() { return it.hasNext(); }
            public KeyValuePair<K, V> next() {
                Map.Entry<K, V> e = it.next();
                return new KeyValuePair<>(e.getKey(), e.getValue());
            }
        };
    }
}
