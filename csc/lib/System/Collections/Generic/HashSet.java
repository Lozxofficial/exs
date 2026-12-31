package System.Collections.Generic;

import java.util.Iterator;
import java.util.LinkedHashSet;
import System.*;

public class HashSet<T> implements ISet<T> {
    final java.util.Set<T> s;

    public HashSet() { s = new LinkedHashSet<>(); }
    public HashSet(Iterable<T> items) {
        this();
        for (T t : items) s.add(t);
    }
    protected HashSet(java.util.Set<T> s) { this.s = s; }

    public int get_Count() { return s.size(); }
    public boolean Add$1(T v) { return s.add(v); }
    public void Add(T v) { s.add(v); }
    public boolean Remove(T v) { return s.remove(v); }
    public boolean Contains(T v) { return s.contains(v); }
    public void Clear() { s.clear(); }

    public void UnionWith(Iterable<T> o) { for (T t : o) s.add(t); }
    public void IntersectWith(Iterable<T> o) {
        java.util.HashSet<T> keep = new java.util.HashSet<>();
        for (T t : o) keep.add(t);
        s.retainAll(keep);
    }
    public void ExceptWith(Iterable<T> o) { for (T t : o) s.remove(t); }
    public void SymmetricExceptWith(Iterable<T> o) {
        for (T t : o)
            if (!s.remove(t)) s.add(t);
    }
    public boolean IsSubsetOf(Iterable<T> o) {
        java.util.HashSet<T> other = new java.util.HashSet<>();
        for (T t : o) other.add(t);
        return other.containsAll(s);
    }
    public boolean IsSupersetOf(Iterable<T> o) {
        for (T t : o)
            if (!s.contains(t)) return false;
        return true;
    }
    public boolean Overlaps(Iterable<T> o) {
        for (T t : o)
            if (s.contains(t)) return true;
        return false;
    }
    public boolean SetEquals(Iterable<T> o) {
        java.util.HashSet<T> other = new java.util.HashSet<>();
        for (T t : o) other.add(t);
        return other.equals(new java.util.HashSet<>(s));
    }
    public int RemoveWhere(Predicate<T> p) {
        int n = s.size();
        s.removeIf(x -> p.Invoke(x));
        return n - s.size();
    }
    public boolean TryGetValue(T v, T[] out) {
        if (s.contains(v)) {
            out[0] = v;
            return true;
        }
        return false;
    }

    public Iterator<T> iterator() { return s.iterator(); }
}
