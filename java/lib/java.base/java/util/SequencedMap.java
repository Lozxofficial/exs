package java.util;

public interface SequencedMap<K, V> extends Map<K, V> {
    SequencedMap<K, V> reversed();

    default Map.Entry<K, V> firstEntry() {
        var it = entrySet().iterator();
        return it.hasNext() ? new AbstractMap.SimpleImmutableEntry<>(it.next()) : null;
    }

    default Map.Entry<K, V> lastEntry() {
        var it = reversed().entrySet().iterator();
        return it.hasNext() ? new AbstractMap.SimpleImmutableEntry<>(it.next()) : null;
    }

    default Map.Entry<K, V> pollFirstEntry() {
        var it = entrySet().iterator();
        if (it.hasNext()) {
            var entry = new AbstractMap.SimpleImmutableEntry<>(it.next());
            it.remove();
            return entry;
        }
        return null;
    }

    default Map.Entry<K, V> pollLastEntry() {
        var it = reversed().entrySet().iterator();
        if (it.hasNext()) {
            var entry = new AbstractMap.SimpleImmutableEntry<>(it.next());
            it.remove();
            return entry;
        }
        return null;
    }

    default V putFirst(K k, V v) {
        throw new UnsupportedOperationException();
    }

    default V putLast(K k, V v) {
        throw new UnsupportedOperationException();
    }

    default SequencedSet<K> sequencedKeySet() {
        throw new UnsupportedOperationException();
    }

    default SequencedCollection<V> sequencedValues() {
        throw new UnsupportedOperationException();
    }

    default SequencedSet<Map.Entry<K, V>> sequencedEntrySet() {
        throw new UnsupportedOperationException();
    }
}
