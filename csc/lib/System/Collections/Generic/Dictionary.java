package System.Collections.Generic;

import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;
import System.*;

public class Dictionary<K, V> implements IDictionary<K, V> {
    final LinkedHashMap<K, V> m = new LinkedHashMap<>();
    int version;

    public Dictionary() {}
    public Dictionary(int capacity) {}
    public Dictionary(IReadOnlyDictionary<K, V> other) {
        for (KeyValuePair<K, V> p : other) m.put(p.get_Key(), p.get_Value());
    }
    public Dictionary(Iterable<KeyValuePair<K, V>> other) {
        for (KeyValuePair<K, V> p : other) m.put(p.get_Key(), p.get_Value());
    }
    public Dictionary(java.util.Comparator<K> comparer) {}

    static void nullKey(Object k) {
        if (k == null) throw new ArgumentNullException("key");
    }

    public int get_Count() { return m.size(); }

    public V get_Item(K k) {
        nullKey(k);
        V v = m.get(k);
        if (v == null && !m.containsKey(k))
            throw new KeyNotFoundException("The given key '" + Rt.Str(k) + "' was not present in the dictionary.");
        return v;
    }

    public void set_Item(K k, V v) {
        nullKey(k);
        m.put(k, v);
        version++;
    }

    public void Add(K k, V v) {
        nullKey(k);
        if (m.containsKey(k)) throw new IllegalArgumentException("An item with the same key has already been added. Key: " + Rt.Str(k));
        m.put(k, v);
        version++;
    }

    public boolean TryAdd(K k, V v) {
        nullKey(k);
        if (m.containsKey(k)) return false;
        m.put(k, v);
        version++;
        return true;
    }

    public boolean ContainsKey(K k) { return m.containsKey(k); }
    public boolean ContainsValue(V v) { return m.containsValue(v); }

    public boolean Remove(K k) {
        nullKey(k);
        if (!m.containsKey(k)) return false;
        m.remove(k);
        version++;
        return true;
    }

    public boolean Remove(K k, V[] value) {
        if (!m.containsKey(k)) {
            value[0] = null;
            return false;
        }
        value[0] = m.remove(k);
        version++;
        return true;
    }

    public void Clear() {
        m.clear();
        version++;
    }

    public boolean TryGetValue(K k, V[] out) {
        nullKey(k);
        if (m.containsKey(k)) {
            out[0] = m.get(k);
            return true;
        }
        out[0] = null;
        return false;
    }

    public V GetValueOrDefault(K k) { return m.get(k); }
    public V GetValueOrDefault(K k, V d) { return m.containsKey(k) ? m.get(k) : d; }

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
        final int v = version;
        return new Iterator<KeyValuePair<K, V>>() {
            public boolean hasNext() {
                if (v != version) throw new IllegalStateException("Collection was modified; enumeration operation may not execute.");
                return it.hasNext();
            }
            public KeyValuePair<K, V> next() {
                if (v != version) throw new IllegalStateException("Collection was modified; enumeration operation may not execute.");
                Map.Entry<K, V> e = it.next();
                return new KeyValuePair<>(e.getKey(), e.getValue());
            }
        };
    }

    @Override
    public String toString() {
        return "System.Collections.Generic.Dictionary`2[" + Generic.typeArg(m.keySet()) + "," + Generic.typeArg(m.values()) + "]";
    }
}
