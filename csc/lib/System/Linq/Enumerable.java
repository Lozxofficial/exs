package System.Linq;

import java.util.ArrayList;
import java.util.Comparator;
import java.util.Iterator;
import java.util.LinkedHashSet;
import System.*;
import System.Collections.Generic.Dictionary;
import System.Collections.Generic.HashSet;
import System.Collections.Generic.KeyValuePair;
import System.Collections.Generic.List;
import System.Collections.Generic.IReadOnlyCollection;

// LINQ to objects. Overloads that differ only in generic arguments (Sum over
// int and over double) are named Sum, Sum$1, ...: the compiler sees them all as Sum.
public final class Enumerable {
    private Enumerable() {}

    static void nn(Object o, String name) {
        if (o == null) throw new ArgumentNullException(name);
    }

    static InvalidOp empty() {
        return new InvalidOp("Sequence contains no elements");
    }

    static final class InvalidOp extends IllegalStateException {
        InvalidOp(String m) { super(m); }
    }

    static <T> ArrayList<T> buffer(Iterable<T> s) {
        ArrayList<T> a = new ArrayList<>();
        for (T t : s) a.add(t);
        return a;
    }

    // ---- generation ----
    public static Iterable<Integer> Range(final int start, final int count) {
        if (count < 0) throw new ArgumentOutOfRangeException("count");
        return new Seq<Integer>(() -> new Seq.Gen<Integer>() {
            int i;
            boolean step() { return i < count && yield(start + i++); }
        });
    }

    public static <T> Iterable<T> Repeat(final T v, final int count) {
        return new Seq<T>(() -> new Seq.Gen<T>() {
            int i;
            boolean step() { return i++ < count && yield(v); }
        });
    }

    public static <T> Iterable<T> Empty() {
        return new ArrayList<T>();
    }

    // ---- filtering and projection ----
    public static <T> Iterable<T> Where(final Iterable<T> s, final Func$2<T, java.lang.Boolean> p) {
        nn(s, "source");
        return new Seq<T>(() -> new Seq.Gen<T>() {
            Iterator<T> it = s.iterator();
            boolean step() {
                while (it.hasNext()) {
                    T t = it.next();
                    if (p.Invoke(t)) return yield(t);
                }
                return false;
            }
        });
    }

    public static <T> Iterable<T> Where$1(final Iterable<T> s, final Func$3<T, Integer, java.lang.Boolean> p) {
        return new Seq<T>(() -> new Seq.Gen<T>() {
            Iterator<T> it = s.iterator();
            int i;
            boolean step() {
                while (it.hasNext()) {
                    T t = it.next();
                    if (p.Invoke(t, i++)) return yield(t);
                }
                return false;
            }
        });
    }

    public static <T, R> Iterable<R> Select(final Iterable<T> s, final Func$2<T, R> f) {
        nn(s, "source");
        return new Seq<R>(() -> new Seq.Gen<R>() {
            Iterator<T> it = s.iterator();
            boolean step() { return it.hasNext() && yield(f.Invoke(it.next())); }
        });
    }

    public static <T, R> Iterable<R> Select$1(final Iterable<T> s, final Func$3<T, Integer, R> f) {
        return new Seq<R>(() -> new Seq.Gen<R>() {
            Iterator<T> it = s.iterator();
            int i;
            boolean step() { return it.hasNext() && yield(f.Invoke(it.next(), i++)); }
        });
    }

    public static <T, R> Iterable<R> SelectMany(final Iterable<T> s, final Func$2<T, Iterable<R>> f) {
        return new Seq<R>(() -> new Seq.Gen<R>() {
            Iterator<T> it = s.iterator();
            Iterator<R> in;
            boolean step() {
                while (in == null || !in.hasNext()) {
                    if (!it.hasNext()) return false;
                    in = f.Invoke(it.next()).iterator();
                }
                return yield(in.next());
            }
        });
    }

    public static <T, C, R> Iterable<R> SelectMany(final Iterable<T> s, final Func$2<T, Iterable<C>> f, final Func$3<T, C, R> g) {
        return new Seq<R>(() -> new Seq.Gen<R>() {
            Iterator<T> it = s.iterator();
            T cur;
            Iterator<C> in;
            boolean step() {
                while (in == null || !in.hasNext()) {
                    if (!it.hasNext()) return false;
                    cur = it.next();
                    in = f.Invoke(cur).iterator();
                }
                return yield(g.Invoke(cur, in.next()));
            }
        });
    }

    public static <R> Iterable<R> Cast(final Iterable<Object> s) {
        @SuppressWarnings("unchecked")
        Iterable<R> r = (Iterable<R>) s;
        return r;
    }

    public static <T> Iterable<T> AsEnumerable(Iterable<T> s) {
        return s;
    }

    // ---- partitioning ----
    public static <T> Iterable<T> Take(final Iterable<T> s, final int n) {
        return new Seq<T>(() -> new Seq.Gen<T>() {
            Iterator<T> it = s.iterator();
            int i;
            boolean step() { return i++ < n && it.hasNext() && yield(it.next()); }
        });
    }

    public static <T> Iterable<T> Skip(final Iterable<T> s, final int n) {
        return new Seq<T>(() -> new Seq.Gen<T>() {
            Iterator<T> it = s.iterator();
            int i;
            boolean step() {
                while (i < n && it.hasNext()) {
                    it.next();
                    i++;
                }
                return it.hasNext() && yield(it.next());
            }
        });
    }

    public static <T> Iterable<T> TakeWhile(final Iterable<T> s, final Func$2<T, java.lang.Boolean> p) {
        return new Seq<T>(() -> new Seq.Gen<T>() {
            Iterator<T> it = s.iterator();
            boolean done;
            boolean step() {
                if (done || !it.hasNext()) return false;
                T t = it.next();
                if (!p.Invoke(t)) {
                    done = true;
                    return false;
                }
                return yield(t);
            }
        });
    }

    public static <T> Iterable<T> SkipWhile(final Iterable<T> s, final Func$2<T, java.lang.Boolean> p) {
        return new Seq<T>(() -> new Seq.Gen<T>() {
            Iterator<T> it = s.iterator();
            boolean skipping = true;
            boolean step() {
                while (it.hasNext()) {
                    T t = it.next();
                    if (skipping && p.Invoke(t)) continue;
                    skipping = false;
                    return yield(t);
                }
                return false;
            }
        });
    }

    public static <T> Iterable<T> TakeLast(Iterable<T> s, int n) {
        ArrayList<T> a = buffer(s);
        return new ArrayList<T>(a.subList(java.lang.Math.max(0, a.size() - n), a.size()));
    }

    public static <T> Iterable<T> SkipLast(Iterable<T> s, int n) {
        ArrayList<T> a = buffer(s);
        return new ArrayList<T>(a.subList(0, java.lang.Math.max(0, a.size() - n)));
    }

    public static <T> Iterable<T[]> Chunk(Iterable<T> s, int size) {
        ArrayList<T[]> r = new ArrayList<>();
        ArrayList<T> cur = new ArrayList<>();
        for (T t : s) {
            cur.add(t);
            if (cur.size() == size) {
                r.add(toArray(cur));
                cur.clear();
            }
        }
        if (!cur.isEmpty()) r.add(toArray(cur));
        return r;
    }

    @SuppressWarnings("unchecked")
    static <T> T[] toArray(ArrayList<T> a) {
        return (T[]) a.toArray();
    }

    // ---- ordering ----
    static <T, K> Comparator<T> by(final Func$2<T, K> key) {
        return (a, b) -> Rt.CompareTo(key.Invoke(a), key.Invoke(b));
    }

    static <T, K> Comparator<T> by(final Func$2<T, K> key, final Comparator<K> c) {
        return (a, b) -> c.compare(key.Invoke(a), key.Invoke(b));
    }

    public static <T, K> IOrderedEnumerable<T> OrderBy(Iterable<T> s, Func$2<T, K> key) {
        nn(s, "source");
        return new Ordered<T>(s, by(key));
    }

    public static <T, K> IOrderedEnumerable<T> OrderBy(Iterable<T> s, Func$2<T, K> key, Comparator<K> c) {
        return new Ordered<T>(s, by(key, c));
    }

    public static <T, K> IOrderedEnumerable<T> OrderByDescending(Iterable<T> s, Func$2<T, K> key) {
        return new Ordered<T>(s, by(key).reversed());
    }

    public static <T, K> IOrderedEnumerable<T> OrderByDescending(Iterable<T> s, Func$2<T, K> key, Comparator<K> c) {
        return new Ordered<T>(s, by(key, c).reversed());
    }

    public static <T, K> IOrderedEnumerable<T> ThenBy(IOrderedEnumerable<T> s, Func$2<T, K> key) {
        return new Ordered<T>(s.source(), s.comparer().thenComparing(by(key)));
    }

    public static <T, K> IOrderedEnumerable<T> ThenByDescending(IOrderedEnumerable<T> s, Func$2<T, K> key) {
        return new Ordered<T>(s.source(), s.comparer().thenComparing(by(key).reversed()));
    }

    public static <T> IOrderedEnumerable<T> Order(Iterable<T> s) {
        return new Ordered<T>(s, (a, b) -> Rt.CompareTo(a, b));
    }

    public static <T> IOrderedEnumerable<T> OrderDescending(Iterable<T> s) {
        return new Ordered<T>(s, (a, b) -> Rt.CompareTo(b, a));
    }

    public static <T> Iterable<T> Reverse(Iterable<T> s) {
        ArrayList<T> a = buffer(s);
        java.util.Collections.reverse(a);
        return a;
    }

    // ---- sets ----
    public static <T> Iterable<T> Distinct(final Iterable<T> s) {
        return new Seq<T>(() -> new Seq.Gen<T>() {
            Iterator<T> it = s.iterator();
            java.util.HashSet<T> seen = new java.util.HashSet<>();
            boolean step() {
                while (it.hasNext()) {
                    T t = it.next();
                    if (seen.add(t)) return yield(t);
                }
                return false;
            }
        });
    }

    public static <T, K> Iterable<T> DistinctBy(final Iterable<T> s, final Func$2<T, K> key) {
        return new Seq<T>(() -> new Seq.Gen<T>() {
            Iterator<T> it = s.iterator();
            java.util.HashSet<K> seen = new java.util.HashSet<>();
            boolean step() {
                while (it.hasNext()) {
                    T t = it.next();
                    if (seen.add(key.Invoke(t))) return yield(t);
                }
                return false;
            }
        });
    }

    public static <T> Iterable<T> Union(Iterable<T> a, Iterable<T> b) {
        return Distinct(Concat(a, b));
    }

    public static <T> Iterable<T> Intersect(Iterable<T> a, Iterable<T> b) {
        java.util.HashSet<T> in = new java.util.HashSet<>(buffer(b));
        LinkedHashSet<T> r = new LinkedHashSet<>();
        for (T t : a)
            if (in.contains(t)) r.add(t);
        return new ArrayList<T>(r);
    }

    public static <T> Iterable<T> Except(Iterable<T> a, Iterable<T> b) {
        java.util.HashSet<T> out = new java.util.HashSet<>(buffer(b));
        LinkedHashSet<T> r = new LinkedHashSet<>();
        for (T t : a)
            if (!out.contains(t)) r.add(t);
        return new ArrayList<T>(r);
    }

    public static <T> Iterable<T> Concat(final Iterable<T> a, final Iterable<T> b) {
        return new Seq<T>(() -> new Seq.Gen<T>() {
            Iterator<T> it = a.iterator();
            boolean second;
            boolean step() {
                while (!it.hasNext()) {
                    if (second) return false;
                    second = true;
                    it = b.iterator();
                }
                return yield(it.next());
            }
        });
    }

    public static <T> Iterable<T> Append(Iterable<T> a, T v) {
        ArrayList<T> r = buffer(a);
        r.add(v);
        return r;
    }

    public static <T> Iterable<T> Prepend(Iterable<T> a, T v) {
        ArrayList<T> r = new ArrayList<>();
        r.add(v);
        for (T t : a) r.add(t);
        return r;
    }

    public static <A, B, R> Iterable<R> Zip(final Iterable<A> a, final Iterable<B> b, final Func$3<A, B, R> f) {
        return new Seq<R>(() -> new Seq.Gen<R>() {
            Iterator<A> x = a.iterator();
            Iterator<B> y = b.iterator();
            boolean step() { return x.hasNext() && y.hasNext() && yield(f.Invoke(x.next(), y.next())); }
        });
    }

    // ---- grouping and joins ----
    public static <T, K> Iterable<IGrouping<K, T>> GroupBy(Iterable<T> s, Func$2<T, K> key) {
        Lookup<K, T> l = new Lookup<>();
        for (T t : s) l.group(key.Invoke(t)).items.add(t);
        return l;
    }

    public static <T, K, E> Iterable<IGrouping<K, E>> GroupBy(Iterable<T> s, Func$2<T, K> key, Func$2<T, E> elem) {
        Lookup<K, E> l = new Lookup<>();
        for (T t : s) l.group(key.Invoke(t)).items.add(elem.Invoke(t));
        return l;
    }

    public static <T, K, R> Iterable<R> GroupBy$1(Iterable<T> s, Func$2<T, K> key, Func$3<K, Iterable<T>, R> res) {
        ArrayList<R> r = new ArrayList<>();
        for (IGrouping<K, T> g : GroupBy(s, key)) r.add(res.Invoke(g.get_Key(), g));
        return r;
    }

    public static <T, K> ILookup<K, T> ToLookup(Iterable<T> s, Func$2<T, K> key) {
        Lookup<K, T> l = new Lookup<>();
        for (T t : s) l.group(key.Invoke(t)).items.add(t);
        return l;
    }

    public static <A, B, K, R> Iterable<R> Join(Iterable<A> outer, Iterable<B> inner, Func$2<A, K> ok, Func$2<B, K> ik, Func$3<A, B, R> res) {
        Lookup<K, B> l = new Lookup<>();
        for (B b : inner) l.group(ik.Invoke(b)).items.add(b);
        ArrayList<R> r = new ArrayList<>();
        for (A a : outer)
            for (B b : l.get_Item(ok.Invoke(a))) r.add(res.Invoke(a, b));
        return r;
    }

    public static <A, B, K, R> Iterable<R> GroupJoin(Iterable<A> outer, Iterable<B> inner, Func$2<A, K> ok, Func$2<B, K> ik, Func$3<A, Iterable<B>, R> res) {
        Lookup<K, B> l = new Lookup<>();
        for (B b : inner) l.group(ik.Invoke(b)).items.add(b);
        ArrayList<R> r = new ArrayList<>();
        for (A a : outer) r.add(res.Invoke(a, l.get_Item(ok.Invoke(a))));
        return r;
    }

    // ---- conversion ----
    public static <T> List<T> ToList(Iterable<T> s) {
        nn(s, "source");
        return new List<T>(s);
    }

    @SuppressWarnings("unchecked")
    public static <T> T[] ToArray(Iterable<T> s) {
        nn(s, "source");
        return (T[]) buffer(s).toArray();
    }

    public static <T, K> Dictionary<K, T> ToDictionary(Iterable<T> s, Func$2<T, K> key) {
        Dictionary<K, T> d = new Dictionary<>();
        for (T t : s) d.Add(key.Invoke(t), t);
        return d;
    }

    public static <T, K, V> Dictionary<K, V> ToDictionary(Iterable<T> s, Func$2<T, K> key, Func$2<T, V> val) {
        Dictionary<K, V> d = new Dictionary<>();
        for (T t : s) d.Add(key.Invoke(t), val.Invoke(t));
        return d;
    }

    public static <K, V> Dictionary<K, V> ToDictionary$1(Iterable<KeyValuePair<K, V>> s) {
        Dictionary<K, V> d = new Dictionary<>();
        for (KeyValuePair<K, V> p : s) d.Add(p.get_Key(), p.get_Value());
        return d;
    }

    public static <T> HashSet<T> ToHashSet(Iterable<T> s) {
        return new HashSet<T>(s);
    }

    // ---- elements ----
    public static <T> T First(Iterable<T> s) {
        nn(s, "source");
        Iterator<T> it = s.iterator();
        if (!it.hasNext()) throw empty();
        return it.next();
    }

    public static <T> T First(Iterable<T> s, Func$2<T, java.lang.Boolean> p) {
        for (T t : s)
            if (p.Invoke(t)) return t;
        throw new InvalidOp("Sequence contains no matching element");
    }

    public static <T> T FirstOrDefault(Iterable<T> s) {
        Iterator<T> it = s.iterator();
        return it.hasNext() ? it.next() : null;
    }

    public static <T> T FirstOrDefault(Iterable<T> s, Func$2<T, java.lang.Boolean> p) {
        for (T t : s)
            if (p.Invoke(t)) return t;
        return null;
    }

    public static <T> T FirstOrDefault(Iterable<T> s, T d) {
        Iterator<T> it = s.iterator();
        return it.hasNext() ? it.next() : d;
    }

    public static <T> T Last(Iterable<T> s) {
        Iterator<T> it = s.iterator();
        if (!it.hasNext()) throw empty();
        T r = null;
        while (it.hasNext()) r = it.next();
        return r;
    }

    public static <T> T Last(Iterable<T> s, Func$2<T, java.lang.Boolean> p) {
        T r = null;
        boolean found = false;
        for (T t : s)
            if (p.Invoke(t)) {
                r = t;
                found = true;
            }
        if (!found) throw new InvalidOp("Sequence contains no matching element");
        return r;
    }

    public static <T> T LastOrDefault(Iterable<T> s) {
        T r = null;
        for (T t : s) r = t;
        return r;
    }

    public static <T> T LastOrDefault(Iterable<T> s, Func$2<T, java.lang.Boolean> p) {
        T r = null;
        for (T t : s)
            if (p.Invoke(t)) r = t;
        return r;
    }

    public static <T> T Single(Iterable<T> s) {
        Iterator<T> it = s.iterator();
        if (!it.hasNext()) throw empty();
        T r = it.next();
        if (it.hasNext()) throw new InvalidOp("Sequence contains more than one element");
        return r;
    }

    public static <T> T Single(Iterable<T> s, Func$2<T, java.lang.Boolean> p) {
        T r = null;
        int n = 0;
        for (T t : s)
            if (p.Invoke(t)) {
                r = t;
                n++;
            }
        if (n == 0) throw new InvalidOp("Sequence contains no matching element");
        if (n > 1) throw new InvalidOp("Sequence contains more than one matching element");
        return r;
    }

    public static <T> T SingleOrDefault(Iterable<T> s) {
        Iterator<T> it = s.iterator();
        if (!it.hasNext()) return null;
        T r = it.next();
        if (it.hasNext()) throw new InvalidOp("Sequence contains more than one element");
        return r;
    }

    public static <T> T SingleOrDefault(Iterable<T> s, Func$2<T, java.lang.Boolean> p) {
        T r = null;
        int n = 0;
        for (T t : s)
            if (p.Invoke(t)) {
                r = t;
                n++;
            }
        if (n > 1) throw new InvalidOp("Sequence contains more than one matching element");
        return r;
    }

    public static <T> T ElementAt(Iterable<T> s, int i) {
        if (i >= 0) {
            int k = 0;
            for (T t : s)
                if (k++ == i) return t;
        }
        throw new ArgumentOutOfRangeException("index", "Index was out of range. Must be non-negative and less than the size of the collection.");
    }

    public static <T> T ElementAtOrDefault(Iterable<T> s, int i) {
        int k = 0;
        for (T t : s)
            if (k++ == i) return t;
        return null;
    }

    public static <T> Iterable<T> DefaultIfEmpty(Iterable<T> s) {
        ArrayList<T> a = buffer(s);
        if (a.isEmpty()) a.add(null);
        return a;
    }

    // ---- quantifiers and counting ----
    public static <T> boolean Any(Iterable<T> s) {
        nn(s, "source");
        return s.iterator().hasNext();
    }

    public static <T> boolean Any(Iterable<T> s, Func$2<T, java.lang.Boolean> p) {
        for (T t : s)
            if (p.Invoke(t)) return true;
        return false;
    }

    public static <T> boolean All(Iterable<T> s, Func$2<T, java.lang.Boolean> p) {
        for (T t : s)
            if (!p.Invoke(t)) return false;
        return true;
    }

    public static <T> boolean Contains(Iterable<T> s, T v) {
        for (T t : s)
            if (java.util.Objects.equals(t, v)) return true;
        return false;
    }

    public static <T> int Count(Iterable<T> s) {
        nn(s, "source");
        if (s instanceof IReadOnlyCollection)
            return ((IReadOnlyCollection<?>) s).get_Count();
        int n = 0;
        for (Iterator<T> it = s.iterator(); it.hasNext(); it.next()) n++;
        return n;
    }

    public static <T> int Count(Iterable<T> s, Func$2<T, java.lang.Boolean> p) {
        int n = 0;
        for (T t : s)
            if (p.Invoke(t)) n++;
        return n;
    }

    public static <T> long LongCount(Iterable<T> s) {
        return Count(s);
    }

    public static <T> boolean SequenceEqual(Iterable<T> a, Iterable<T> b) {
        Iterator<T> x = a.iterator(), y = b.iterator();
        while (x.hasNext() && y.hasNext())
            if (!java.util.Objects.equals(x.next(), y.next())) return false;
        return !x.hasNext() && !y.hasNext();
    }

    public static <T, K> Iterable<KeyValuePair<K, Integer>> CountBy(Iterable<T> s, Func$2<T, K> key) {
        Dictionary<K, Integer> d = new Dictionary<>();
        for (T t : s) {
            K k = key.Invoke(t);
            d.set_Item(k, d.ContainsKey(k) ? d.get_Item(k) + 1 : 1);
        }
        return d;
    }

    // ---- aggregation ----
    public static <T> T Aggregate(Iterable<T> s, Func$3<T, T, T> f) {
        Iterator<T> it = s.iterator();
        if (!it.hasNext()) throw empty();
        T acc = it.next();
        while (it.hasNext()) acc = f.Invoke(acc, it.next());
        return acc;
    }

    public static <T, A> A Aggregate(Iterable<T> s, A seed, Func$3<A, T, A> f) {
        A acc = seed;
        for (T t : s) acc = f.Invoke(acc, t);
        return acc;
    }

    public static <T, A, R> R Aggregate(Iterable<T> s, A seed, Func$3<A, T, A> f, Func$2<A, R> res) {
        return res.Invoke(Aggregate(s, seed, f));
    }

    public static <T, K> T MinBy(Iterable<T> s, Func$2<T, K> key) {
        T r = null;
        K best = null;
        boolean any = false;
        for (T t : s) {
            K k = key.Invoke(t);
            if (!any || Rt.CompareTo(k, best) < 0) {
                r = t;
                best = k;
            }
            any = true;
        }
        if (!any) throw empty();
        return r;
    }

    public static <T, K> T MaxBy(Iterable<T> s, Func$2<T, K> key) {
        T r = null;
        K best = null;
        boolean any = false;
        for (T t : s) {
            K k = key.Invoke(t);
            if (!any || Rt.CompareTo(k, best) > 0) {
                r = t;
                best = k;
            }
            any = true;
        }
        if (!any) throw empty();
        return r;
    }

    public static int Sum(Iterable<Integer> s) {
        int r = 0;
        for (Integer v : s) r = java.lang.Math.addExact(r, v);
        return (int) r;
    }

    public static double Average(Iterable<Integer> s) {
        double r = 0;
        long n = 0;
        for (Integer v : s) {
            r += v;
            n++;
        }
        if (n == 0) throw empty();
        return (double) (r / n);
    }

    public static int Min(Iterable<Integer> s) {
        boolean any = false;
        int r = 0;
        for (Integer v : s) {
            if (!any || v < r) r = v;
            any = true;
        }
        if (!any) throw empty();
        return r;
    }

    public static int Max(Iterable<Integer> s) {
        boolean any = false;
        int r = 0;
        for (Integer v : s) {
            if (!any || v > r) r = v;
            any = true;
        }
        if (!any) throw empty();
        return r;
    }

    public static long Sum$1(Iterable<Long> s) {
        long r = 0;
        for (Long v : s) r = java.lang.Math.addExact(r, v);
        return (long) r;
    }

    public static double Average$1(Iterable<Long> s) {
        double r = 0;
        long n = 0;
        for (Long v : s) {
            r += v;
            n++;
        }
        if (n == 0) throw empty();
        return (double) (r / n);
    }

    public static long Min$1(Iterable<Long> s) {
        boolean any = false;
        long r = 0L;
        for (Long v : s) {
            if (!any || v < r) r = v;
            any = true;
        }
        if (!any) throw empty();
        return r;
    }

    public static long Max$1(Iterable<Long> s) {
        boolean any = false;
        long r = 0L;
        for (Long v : s) {
            if (!any || v > r) r = v;
            any = true;
        }
        if (!any) throw empty();
        return r;
    }

    public static double Sum$2(Iterable<java.lang.Double> s) {
        double r = 0;
        for (java.lang.Double v : s) r = r + v;
        return (double) r;
    }

    public static double Average$2(Iterable<java.lang.Double> s) {
        double r = 0;
        long n = 0;
        for (java.lang.Double v : s) {
            r += v;
            n++;
        }
        if (n == 0) throw empty();
        return (double) (r / n);
    }

    public static double Min$2(Iterable<java.lang.Double> s) {
        boolean any = false;
        double r = 0.0;
        for (java.lang.Double v : s) {
            if (!any || v < r || java.lang.Double.isNaN(v)) r = v;
            any = true;
        }
        if (!any) throw empty();
        return r;
    }

    public static double Max$2(Iterable<java.lang.Double> s) {
        boolean any = false;
        double r = 0.0;
        for (java.lang.Double v : s) {
            if (!any || v > r || java.lang.Double.isNaN(r)) r = v;
            any = true;
        }
        if (!any) throw empty();
        return r;
    }

    public static float Sum$3(Iterable<Float> s) {
        double r = 0;
        for (Float v : s) r = r + v;
        return (float) r;
    }

    public static float Average$3(Iterable<Float> s) {
        double r = 0;
        long n = 0;
        for (Float v : s) {
            r += v;
            n++;
        }
        if (n == 0) throw empty();
        return (float) (r / n);
    }

    public static float Min$3(Iterable<Float> s) {
        boolean any = false;
        float r = 0f;
        for (Float v : s) {
            if (!any || v < r || Float.isNaN(v)) r = v;
            any = true;
        }
        if (!any) throw empty();
        return r;
    }

    public static float Max$3(Iterable<Float> s) {
        boolean any = false;
        float r = 0f;
        for (Float v : s) {
            if (!any || v > r || Float.isNaN(r)) r = v;
            any = true;
        }
        if (!any) throw empty();
        return r;
    }

    public static <T> int Sum$4(Iterable<T> s, Func$2<T, Integer> f) {
        return Sum(Select(s, f));
    }

    public static <T> double Average$4(Iterable<T> s, Func$2<T, Integer> f) {
        return Average(Select(s, f));
    }

    public static <T> int Min$4(Iterable<T> s, Func$2<T, Integer> f) {
        return Min(Select(s, f));
    }

    public static <T> int Max$4(Iterable<T> s, Func$2<T, Integer> f) {
        return Max(Select(s, f));
    }

    public static <T> long Sum$5(Iterable<T> s, Func$2<T, Long> f) {
        return Sum$1(Select(s, f));
    }

    public static <T> double Average$5(Iterable<T> s, Func$2<T, Long> f) {
        return Average$1(Select(s, f));
    }

    public static <T> long Min$5(Iterable<T> s, Func$2<T, Long> f) {
        return Min$1(Select(s, f));
    }

    public static <T> long Max$5(Iterable<T> s, Func$2<T, Long> f) {
        return Max$1(Select(s, f));
    }

    public static <T> double Sum$6(Iterable<T> s, Func$2<T, java.lang.Double> f) {
        return Sum$2(Select(s, f));
    }

    public static <T> double Average$6(Iterable<T> s, Func$2<T, java.lang.Double> f) {
        return Average$2(Select(s, f));
    }

    public static <T> double Min$6(Iterable<T> s, Func$2<T, java.lang.Double> f) {
        return Min$2(Select(s, f));
    }

    public static <T> double Max$6(Iterable<T> s, Func$2<T, java.lang.Double> f) {
        return Max$2(Select(s, f));
    }

    public static <T> float Sum$7(Iterable<T> s, Func$2<T, Float> f) {
        return Sum$3(Select(s, f));
    }

    public static <T> float Average$7(Iterable<T> s, Func$2<T, Float> f) {
        return Average$3(Select(s, f));
    }

    public static <T> float Min$7(Iterable<T> s, Func$2<T, Float> f) {
        return Min$3(Select(s, f));
    }

    public static <T> float Max$7(Iterable<T> s, Func$2<T, Float> f) {
        return Max$3(Select(s, f));
    }

    public static <T> T Min$20(Iterable<T> s) {
        T r = null;
        boolean any = false;
        for (T t : s) {
            if (t == null) continue;
            if (!any || Rt.CompareTo(t, r) < 0) r = t;
            any = true;
        }
        if (!any && !s.iterator().hasNext()) throw empty();
        return r;
    }

    public static <T> T Max$20(Iterable<T> s) {
        T r = null;
        boolean any = false;
        for (T t : s) {
            if (t == null) continue;
            if (!any || Rt.CompareTo(t, r) > 0) r = t;
            any = true;
        }
        if (!any && !s.iterator().hasNext()) throw empty();
        return r;
    }

    public static <T, R> R Min$21(Iterable<T> s, Func$2<T, R> f) {
        return Min$20(Select(s, f));
    }

    public static <T, R> R Max$21(Iterable<T> s, Func$2<T, R> f) {
        return Max$20(Select(s, f));
    }

}
