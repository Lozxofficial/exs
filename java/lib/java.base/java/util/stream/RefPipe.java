package java.util.stream;

import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashSet;
import java.util.Iterator;
import java.util.List;
import java.util.NoSuchElementException;
import java.util.Objects;
import java.util.Optional;
import java.util.PrimitiveIterator;
import java.util.function.BiConsumer;
import java.util.function.BiFunction;
import java.util.function.BinaryOperator;
import java.util.function.Consumer;
import java.util.function.Function;
import java.util.function.IntFunction;
import java.util.function.Predicate;
import java.util.function.Supplier;
import java.util.function.ToDoubleFunction;
import java.util.function.ToIntFunction;
import java.util.function.ToLongFunction;

// A stream of objects: each stage pulls from the one before through an
// iterator, element by element, so side effects happen in the order the
// JDK's sequential streams give them.
final class RefPipe<T> implements Stream<T> {
    private final Iterator<T> source;
    private boolean used;
    final Closer closer;

    RefPipe(Iterator<T> source, Closer closer) {
        this.source = source;
        this.closer = closer;
    }

    static IllegalStateException linked() {
        return new IllegalStateException("stream has already been operated upon or closed");
    }

    Iterator<T> take() {
        if (used) throw linked();
        used = true;
        return source;
    }

    private <R> Stream<R> chain(Iterator<R> it) {
        return new RefPipe<>(it, closer);
    }

    static <T> Stream<T> concat(Stream<? extends T> a, Stream<? extends T> b) {
        Iterator<? extends T> ia = a.iterator(), ib = b.iterator();
        Closer c = Closer.both(closerOf(a), closerOf(b));
        if (a.isParallel() || b.isParallel()) c.parallel = true;
        return new RefPipe<>(new Ahead<T>() {
            boolean compute() {
                if (ia.hasNext()) {
                    item = ia.next();
                    return true;
                }
                if (ib.hasNext()) {
                    item = ib.next();
                    return true;
                }
                return false;
            }
        }, c);
    }

    static Closer closerOf(BaseStream<?, ?> s) {
        if (s instanceof RefPipe<?> r) return r.closer;
        if (s instanceof IntPipe r) return r.closer;
        if (s instanceof LongPipe r) return r.closer;
        if (s instanceof DoublePipe r) return r.closer;
        Closer c = new Closer();
        c.add(s::close);
        return c;
    }

    // --- intermediate operations ---

    public Stream<T> filter(Predicate<? super T> predicate) {
        Objects.requireNonNull(predicate);
        Iterator<T> up = take();
        return chain(new Ahead<T>() {
            boolean compute() {
                while (up.hasNext()) {
                    T t = up.next();
                    if (predicate.test(t)) {
                        item = t;
                        return true;
                    }
                }
                return false;
            }
        });
    }

    public <R> Stream<R> map(Function<? super T, ? extends R> mapper) {
        Objects.requireNonNull(mapper);
        Iterator<T> up = take();
        return chain(new Iterator<R>() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public R next() {
                return mapper.apply(up.next());
            }
        });
    }

    public IntStream mapToInt(ToIntFunction<? super T> mapper) {
        Objects.requireNonNull(mapper);
        Iterator<T> up = take();
        return new IntPipe(new PrimitiveIterator.OfInt() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public int nextInt() {
                return mapper.applyAsInt(up.next());
            }
        }, closer);
    }

    public LongStream mapToLong(ToLongFunction<? super T> mapper) {
        Objects.requireNonNull(mapper);
        Iterator<T> up = take();
        return new LongPipe(new PrimitiveIterator.OfLong() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public long nextLong() {
                return mapper.applyAsLong(up.next());
            }
        }, closer);
    }

    public DoubleStream mapToDouble(ToDoubleFunction<? super T> mapper) {
        Objects.requireNonNull(mapper);
        Iterator<T> up = take();
        return new DoublePipe(new PrimitiveIterator.OfDouble() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public double nextDouble() {
                return mapper.applyAsDouble(up.next());
            }
        }, closer);
    }

    public <R> Stream<R> flatMap(Function<? super T, ? extends Stream<? extends R>> mapper) {
        Objects.requireNonNull(mapper);
        Iterator<T> up = take();
        return chain(new Ahead<R>() {
            Iterator<? extends R> inner;
            Stream<? extends R> innerStream;

            boolean compute() {
                for (;;) {
                    if (inner != null && inner.hasNext()) {
                        item = inner.next();
                        return true;
                    }
                    if (innerStream != null) {
                        innerStream.close();
                        innerStream = null;
                        inner = null;
                    }
                    if (!up.hasNext()) return false;
                    innerStream = mapper.apply(up.next());
                    if (innerStream != null) inner = innerStream.iterator();
                }
            }
        });
    }

    public IntStream flatMapToInt(Function<? super T, ? extends IntStream> mapper) {
        return flatMap(t -> {
            IntStream s = mapper.apply(t);
            return s == null ? null : s.boxed();
        }).mapToInt(Integer::intValue);
    }

    public LongStream flatMapToLong(Function<? super T, ? extends LongStream> mapper) {
        return flatMap(t -> {
            LongStream s = mapper.apply(t);
            return s == null ? null : s.boxed();
        }).mapToLong(Long::longValue);
    }

    public DoubleStream flatMapToDouble(Function<? super T, ? extends DoubleStream> mapper) {
        return flatMap(t -> {
            DoubleStream s = mapper.apply(t);
            return s == null ? null : s.boxed();
        }).mapToDouble(Double::doubleValue);
    }

    // Pulls elements through the gatherer's integrator until it has pushed
    // something (or wants no more), then its finisher at the end.
    public <R> Stream<R> gather(Gatherer<? super T, ?, R> gatherer) {
        Objects.requireNonNull(gatherer);
        return gatherWith(gatherer);
    }

    private <A, R> Stream<R> gatherWith(Gatherer<? super T, A, R> gatherer) {
        Iterator<T> up = take();
        A state = gatherer.initializer().get();
        Gatherer.Integrator<A, ? super T, R> integrator = gatherer.integrator();
        java.util.ArrayDeque<Object> out = new java.util.ArrayDeque<>();
        Object nul = new Object(); // stands for a pushed null in the queue
        Gatherer.Downstream<R> down = r -> {
            out.add(r == null ? nul : r);
            return true;
        };
        return chain(new Ahead<R>() {
            boolean upDone, finished;

            @SuppressWarnings("unchecked")
            boolean compute() {
                while (out.isEmpty()) {
                    if (finished) return false;
                    if (!upDone && up.hasNext()) {
                        if (!integrator.integrate(state, up.next(), down)) upDone = true;
                    } else {
                        upDone = true;
                        finished = true;
                        gatherer.finisher().accept(state, down);
                    }
                }
                Object o = out.poll();
                item = o == nul ? null : (R) o;
                return true;
            }
        });
    }

    public <R> Stream<R> mapMulti(BiConsumer<? super T, ? super Consumer<R>> mapper) {
        Objects.requireNonNull(mapper);
        return flatMap(t -> {
            List<R> buffer = new ArrayList<>();
            mapper.accept(t, (Consumer<R>) buffer::add);
            return buffer.stream();
        });
    }

    public Stream<T> distinct() {
        Iterator<T> up = take();
        HashSet<T> seen = new HashSet<>();
        return chain(new Ahead<T>() {
            boolean compute() {
                while (up.hasNext()) {
                    T t = up.next();
                    if (seen.add(t)) {
                        item = t;
                        return true;
                    }
                }
                return false;
            }
        });
    }

    @SuppressWarnings("unchecked")
    public Stream<T> sorted() {
        return sorted((Comparator<? super T>) Comparator.naturalOrder());
    }

    public Stream<T> sorted(Comparator<? super T> comparator) {
        Iterator<T> up = take();
        return chain(new Ahead<T>() {
            Iterator<T> sortedIt;

            boolean compute() {
                if (sortedIt == null) {
                    ArrayList<T> all = new ArrayList<>();
                    while (up.hasNext()) all.add(up.next());
                    all.sort(comparator);
                    sortedIt = all.iterator();
                }
                if (!sortedIt.hasNext()) return false;
                item = sortedIt.next();
                return true;
            }
        });
    }

    public Stream<T> peek(Consumer<? super T> action) {
        Objects.requireNonNull(action);
        Iterator<T> up = take();
        return chain(new Iterator<T>() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public T next() {
                T t = up.next();
                action.accept(t);
                return t;
            }
        });
    }

    public Stream<T> limit(long maxSize) {
        if (maxSize < 0) throw new IllegalArgumentException(Long.toString(maxSize));
        Iterator<T> up = take();
        return chain(new Iterator<T>() {
            long n;

            public boolean hasNext() {
                return n < maxSize && up.hasNext();
            }

            public T next() {
                if (n >= maxSize) throw new NoSuchElementException();
                n++;
                return up.next();
            }
        });
    }

    public Stream<T> skip(long n) {
        if (n < 0) throw new IllegalArgumentException(Long.toString(n));
        Iterator<T> up = take();
        return chain(new Ahead<T>() {
            long skipped;

            boolean compute() {
                while (skipped < n && up.hasNext()) {
                    up.next();
                    skipped++;
                }
                if (!up.hasNext()) return false;
                item = up.next();
                return true;
            }
        });
    }

    public Stream<T> takeWhile(Predicate<? super T> predicate) {
        Objects.requireNonNull(predicate);
        Iterator<T> up = take();
        return chain(new Ahead<T>() {
            boolean done;

            boolean compute() {
                if (done || !up.hasNext()) return false;
                T t = up.next();
                if (!predicate.test(t)) {
                    done = true;
                    return false;
                }
                item = t;
                return true;
            }
        });
    }

    public Stream<T> dropWhile(Predicate<? super T> predicate) {
        Objects.requireNonNull(predicate);
        Iterator<T> up = take();
        return chain(new Ahead<T>() {
            boolean dropping = true;

            boolean compute() {
                while (up.hasNext()) {
                    T t = up.next();
                    if (dropping && predicate.test(t)) continue;
                    dropping = false;
                    item = t;
                    return true;
                }
                return false;
            }
        });
    }

    // --- terminal operations ---

    public void forEach(Consumer<? super T> action) {
        Objects.requireNonNull(action);
        Iterator<T> it = take();
        while (it.hasNext()) action.accept(it.next());
    }

    public void forEachOrdered(Consumer<? super T> action) {
        forEach(action);
    }

    private ArrayList<T> drain() {
        Iterator<T> it = take();
        ArrayList<T> list = new ArrayList<>();
        while (it.hasNext()) list.add(it.next());
        return list;
    }

    public Object[] toArray() {
        return drain().toArray();
    }

    public <A> A[] toArray(IntFunction<A[]> generator) {
        ArrayList<T> list = drain();
        A[] a = generator.apply(list.size());
        if (a.length != list.size()) throw new IllegalStateException("Begin size " + list.size() + " is not equal to fixed size " + a.length);
        Object[] src = list.toArray();
        System.arraycopy(src, 0, a, 0, src.length);
        return a;
    }

    public T reduce(T identity, BinaryOperator<T> accumulator) {
        Iterator<T> it = take();
        T result = identity;
        while (it.hasNext()) result = accumulator.apply(result, it.next());
        return result;
    }

    public Optional<T> reduce(BinaryOperator<T> accumulator) {
        Objects.requireNonNull(accumulator);
        Iterator<T> it = take();
        if (!it.hasNext()) return Optional.empty();
        T result = it.next();
        while (it.hasNext()) result = accumulator.apply(result, it.next());
        return Optional.of(result);
    }

    public <U> U reduce(U identity, BiFunction<U, ? super T, U> accumulator, BinaryOperator<U> combiner) {
        Objects.requireNonNull(accumulator);
        Objects.requireNonNull(combiner);
        Iterator<T> it = take();
        U result = identity;
        while (it.hasNext()) result = accumulator.apply(result, it.next());
        return result;
    }

    public <R> R collect(Supplier<R> supplier, BiConsumer<R, ? super T> accumulator, BiConsumer<R, R> combiner) {
        Objects.requireNonNull(combiner);
        Iterator<T> it = take();
        R container = supplier.get();
        while (it.hasNext()) accumulator.accept(container, it.next());
        return container;
    }

    @SuppressWarnings("unchecked")
    public <R, A> R collect(Collector<? super T, A, R> collector) {
        Iterator<T> it = take();
        A container = collector.supplier().get();
        BiConsumer<A, ? super T> acc = collector.accumulator();
        while (it.hasNext()) acc.accept(container, it.next());
        return collector.characteristics().contains(Collector.Characteristics.IDENTITY_FINISH) ? (R) container
                : collector.finisher().apply(container);
    }

    public List<T> toList() {
        return Collections.unmodifiableList(drain());
    }

    public Optional<T> min(Comparator<? super T> comparator) {
        Objects.requireNonNull(comparator);
        return reduce((a, b) -> comparator.compare(a, b) <= 0 ? a : b);
    }

    public Optional<T> max(Comparator<? super T> comparator) {
        Objects.requireNonNull(comparator);
        return reduce((a, b) -> comparator.compare(a, b) >= 0 ? a : b);
    }

    public long count() {
        Iterator<T> it = take();
        long n = 0;
        while (it.hasNext()) {
            it.next();
            n++;
        }
        return n;
    }

    public boolean anyMatch(Predicate<? super T> predicate) {
        Iterator<T> it = take();
        while (it.hasNext())
            if (predicate.test(it.next())) return true;
        return false;
    }

    public boolean allMatch(Predicate<? super T> predicate) {
        Iterator<T> it = take();
        while (it.hasNext())
            if (!predicate.test(it.next())) return false;
        return true;
    }

    public boolean noneMatch(Predicate<? super T> predicate) {
        return !anyMatch(predicate);
    }

    public Optional<T> findFirst() {
        Iterator<T> it = take();
        return it.hasNext() ? Optional.of(it.next()) : Optional.empty();
    }

    public Optional<T> findAny() {
        return findFirst();
    }

    // --- BaseStream ---

    public Iterator<T> iterator() {
        return take();
    }

    public boolean isParallel() {
        return closer.parallel;
    }

    public Stream<T> sequential() {
        closer.parallel = false;
        return this;
    }

    public Stream<T> parallel() {
        closer.parallel = true;
        return this;
    }

    public Stream<T> unordered() {
        return this;
    }

    public Stream<T> onClose(Runnable closeHandler) {
        Objects.requireNonNull(closeHandler);
        if (used) throw linked();
        closer.add(closeHandler);
        return this;
    }

    public void close() {
        closer.close();
    }

    static final class StreamBuilder<T> implements Stream.Builder<T> {
        private ArrayList<T> items = new ArrayList<>();

        public void accept(T t) {
            if (items == null) throw new IllegalStateException();
            items.add(t);
        }

        public Stream<T> build() {
            if (items == null) throw new IllegalStateException();
            Stream<T> s = StreamSupport.fromIterator(items.iterator());
            items = null;
            return s;
        }
    }
}
