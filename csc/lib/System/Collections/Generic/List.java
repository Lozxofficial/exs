package System.Collections.Generic;

import java.util.ArrayList;
import java.util.Iterator;
import System.*;

public class List<T> implements IList<T> {
    final ArrayList<T> a;
    int version;

    public List() { a = new ArrayList<>(); }
    public List(int capacity) { a = new ArrayList<>(java.lang.Math.max(capacity, 0)); }
    public List(Iterable<T> items) {
        a = new ArrayList<>();
        for (T t : items) a.add(t);
    }

    public int get_Count() { return a.size(); }
    public int get_Capacity() { return java.lang.Math.max(a.size(), 4); }
    public void set_Capacity(int c) {}

    void check(int i) {
        if (i < 0 || i >= a.size())
            throw new ArgumentOutOfRangeException("index", "Index was out of range. Must be non-negative and less than the size of the collection.");
    }

    public T get_Item(int i) {
        check(i);
        return a.get(i);
    }

    public void set_Item(int i, T v) {
        check(i);
        a.set(i, v);
        version++;
    }

    public void Add(T v) {
        a.add(v);
        version++;
    }

    public void AddRange(Iterable<T> items) {
        if (items == this) {
            a.addAll(new ArrayList<>(a));
        } else for (T t : items) a.add(t);
        version++;
    }

    public void Insert(int i, T v) {
        if (i < 0 || i > a.size()) throw new ArgumentOutOfRangeException("index", "Index must be within the bounds of the List.");
        a.add(i, v);
        version++;
    }

    public void InsertRange(int i, Iterable<T> items) {
        ArrayList<T> tmp = new ArrayList<>();
        for (T t : items) tmp.add(t);
        a.addAll(i, tmp);
        version++;
    }

    public boolean Remove(T v) {
        int i = IndexOf(v);
        if (i < 0) return false;
        a.remove(i);
        version++;
        return true;
    }

    public void RemoveAt(int i) {
        check(i);
        a.remove(i);
        version++;
    }

    public void RemoveRange(int i, int n) {
        for (int k = 0; k < n; k++) a.remove(i);
        version++;
    }

    public int RemoveAll(Predicate<T> p) {
        int before = a.size();
        a.removeIf(x -> p.Invoke(x));
        version++;
        return before - a.size();
    }

    public void Clear() {
        a.clear();
        version++;
    }

    public boolean Contains(T v) { return IndexOf(v) >= 0; }

    public int IndexOf(T v) {
        for (int i = 0; i < a.size(); i++)
            if (java.util.Objects.equals(a.get(i), v)) return i;
        return -1;
    }

    public int IndexOf(T v, int start) {
        for (int i = start; i < a.size(); i++)
            if (java.util.Objects.equals(a.get(i), v)) return i;
        return -1;
    }

    public int LastIndexOf(T v) {
        for (int i = a.size() - 1; i >= 0; i--)
            if (java.util.Objects.equals(a.get(i), v)) return i;
        return -1;
    }

    public void Sort() {
        a.sort(Comparers.natural());
        version++;
    }

    public void Sort(Comparison<T> c) {
        a.sort(Comparers.of(c));
        version++;
    }

    public void Sort(java.util.Comparator<T> c) {
        a.sort(Comparers.of(c));
        version++;
    }

    public void Reverse() {
        java.util.Collections.reverse(a);
        version++;
    }

    public void Reverse(int index, int count) {
        java.util.Collections.reverse(a.subList(index, index + count));
        version++;
    }

    public T[] ToArray() {
        @SuppressWarnings("unchecked")
        T[] r = (T[]) a.toArray();
        return r;
    }

    public void ForEach(Action$1<T> f) {
        int v = version;
        for (int i = 0; i < a.size(); i++) {
            f.Invoke(a.get(i));
            if (v != version) throw new IllegalStateException("Collection was modified; enumeration operation may not execute.");
        }
    }

    public T Find(Predicate<T> p) {
        for (T t : a)
            if (p.Invoke(t)) return t;
        return null;
    }

    public T FindLast(Predicate<T> p) {
        for (int i = a.size() - 1; i >= 0; i--)
            if (p.Invoke(a.get(i))) return a.get(i);
        return null;
    }

    public int FindIndex(Predicate<T> p) {
        for (int i = 0; i < a.size(); i++)
            if (p.Invoke(a.get(i))) return i;
        return -1;
    }

    public int FindLastIndex(Predicate<T> p) {
        for (int i = a.size() - 1; i >= 0; i--)
            if (p.Invoke(a.get(i))) return i;
        return -1;
    }

    public List<T> FindAll(Predicate<T> p) {
        List<T> r = new List<>();
        for (T t : a)
            if (p.Invoke(t)) r.a.add(t);
        return r;
    }

    public boolean Exists(Predicate<T> p) { return FindIndex(p) >= 0; }

    public boolean TrueForAll(Predicate<T> p) {
        for (T t : a)
            if (!p.Invoke(t)) return false;
        return true;
    }

    public <R> List<R> ConvertAll(Converter<T, R> f) {
        List<R> r = new List<>();
        for (T t : a) r.a.add(f.Invoke(t));
        return r;
    }

    public List<T> GetRange(int i, int n) {
        if (i < 0 || n < 0 || i + n > a.size()) throw new IllegalArgumentException("Offset and length were out of bounds for the array or count is greater than the number of elements from index to the end of the source collection.");
        List<T> r = new List<>();
        r.a.addAll(a.subList(i, i + n));
        return r;
    }

    public List<T> Slice(int i, int n) { return GetRange(i, n); }

    public int BinarySearch(T v) {
        int lo = 0, hi = a.size() - 1;
        while (lo <= hi) {
            int mid = (lo + hi) >>> 1;
            int c = Rt.CompareTo(a.get(mid), v);
            if (c == 0) return mid;
            if (c < 0) lo = mid + 1;
            else hi = mid - 1;
        }
        return ~lo;
    }

    public void CopyTo(T[] dst) {
        for (int i = 0; i < a.size(); i++) dst[i] = a.get(i);
    }

    public void TrimExcess() {}

    public java.util.Iterator<T> iterator() {
        final int v = version;
        return new Iterator<T>() {
            int i;
            public boolean hasNext() {
                if (v != version) throw new IllegalStateException("Collection was modified; enumeration operation may not execute.");
                return i < a.size();
            }
            public T next() {
                if (v != version) throw new IllegalStateException("Collection was modified; enumeration operation may not execute.");
                return a.get(i++);
            }
        };
    }

    @Override
    public String toString() {
        return "System.Collections.Generic.List`1[" + Generic.typeArg(a) + "]";
    }
}
