package java.util.stream;

import java.util.Iterator;
import java.util.NoSuchElementException;
import java.util.Objects;
import java.util.OptionalInt;
import java.util.OptionalDouble;
import java.util.PrimitiveIterator;
import java.util.IntSummaryStatistics;
import java.util.function.BiConsumer;
import java.util.function.IntBinaryOperator;
import java.util.function.IntConsumer;
import java.util.function.IntFunction;
import java.util.function.IntPredicate;
import java.util.function.IntSupplier;
import java.util.function.IntUnaryOperator;
import java.util.function.ObjIntConsumer;
import java.util.function.Supplier;
import java.util.function.IntToLongFunction;
import java.util.function.IntToDoubleFunction;
import java.util.function.IntFunction;

// A stream of ints, pulled through iterators like RefPipe's.
final class IntPipe implements IntStream {
    private final PrimitiveIterator.OfInt source;
    private boolean used;
    final Closer closer;

    IntPipe(PrimitiveIterator.OfInt source, Closer closer) {
        this.source = source;
        this.closer = closer;
    }

    PrimitiveIterator.OfInt take() {
        if (used) throw RefPipe.linked();
        used = true;
        return source;
    }

    private IntStream chain(PrimitiveIterator.OfInt it) {
        return new IntPipe(it, closer);
    }

    // a primitive iterator that computes its next element when asked
    abstract static class AheadInt implements PrimitiveIterator.OfInt {
        int item;
        private int state;

        abstract boolean compute();

        public boolean hasNext() {
            if (state == 0) state = compute() ? 1 : 2;
            return state == 1;
        }

        public int nextInt() {
            if (!hasNext()) throw new NoSuchElementException();
            state = 0;
            return item;
        }
    }

    public IntStream filter(IntPredicate predicate) {
        Objects.requireNonNull(predicate);
        PrimitiveIterator.OfInt up = take();
        return chain(new AheadInt() {
            boolean compute() {
                while (up.hasNext()) {
                    int v = up.nextInt();
                    if (predicate.test(v)) {
                        item = v;
                        return true;
                    }
                }
                return false;
            }
        });
    }

    public IntStream map(IntUnaryOperator mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfInt up = take();
        return chain(new PrimitiveIterator.OfInt() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public int nextInt() {
                return mapper.applyAsInt(up.nextInt());
            }
        });
    }

    public <U> Stream<U> mapToObj(IntFunction<? extends U> mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfInt up = take();
        return new RefPipe<U>(new Iterator<U>() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public U next() {
                return mapper.apply(up.nextInt());
            }
        }, closer);
    }

    public LongStream mapToLong(IntToLongFunction mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfInt up = take();
        return new LongPipe(new PrimitiveIterator.OfLong() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public long nextLong() {
                return mapper.applyAsLong(up.nextInt());
            }
        }, closer);
    }

    public DoubleStream mapToDouble(IntToDoubleFunction mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfInt up = take();
        return new DoublePipe(new PrimitiveIterator.OfDouble() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public double nextDouble() {
                return mapper.applyAsDouble(up.nextInt());
            }
        }, closer);
    }

    public IntStream flatMap(IntFunction<? extends IntStream> mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfInt up = take();
        return chain(new AheadInt() {
            PrimitiveIterator.OfInt inner;
            IntStream innerStream;

            boolean compute() {
                for (;;) {
                    if (inner != null && inner.hasNext()) {
                        item = inner.nextInt();
                        return true;
                    }
                    if (innerStream != null) {
                        innerStream.close();
                        innerStream = null;
                        inner = null;
                    }
                    if (!up.hasNext()) return false;
                    innerStream = mapper.apply(up.nextInt());
                    if (innerStream != null) inner = innerStream.iterator();
                }
            }
        });
    }

    public IntStream distinct() {
        return boxed().distinct().mapToInt(Integer::intValue);
    }

    public IntStream sorted() {
        PrimitiveIterator.OfInt up = take();
        return chain(new AheadInt() {
            int[] a;
            int i;

            boolean compute() {
                if (a == null) {
                    int[] buf = new int[16];
                    int n = 0;
                    while (up.hasNext()) {
                        if (n == buf.length) buf = java.util.Arrays.copyOf(buf, n * 2);
                        buf[n++] = up.nextInt();
                    }
                    a = java.util.Arrays.copyOf(buf, n);
                    java.util.Arrays.sort(a);
                }
                if (i >= a.length) return false;
                item = a[i++];
                return true;
            }
        });
    }

    public IntStream peek(IntConsumer action) {
        Objects.requireNonNull(action);
        PrimitiveIterator.OfInt up = take();
        return chain(new PrimitiveIterator.OfInt() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public int nextInt() {
                int v = up.nextInt();
                action.accept(v);
                return v;
            }
        });
    }

    public IntStream limit(long maxSize) {
        if (maxSize < 0) throw new IllegalArgumentException(Long.toString(maxSize));
        PrimitiveIterator.OfInt up = take();
        return chain(new PrimitiveIterator.OfInt() {
            long n;

            public boolean hasNext() {
                return n < maxSize && up.hasNext();
            }

            public int nextInt() {
                if (n >= maxSize) throw new NoSuchElementException();
                n++;
                return up.nextInt();
            }
        });
    }

    public IntStream skip(long n) {
        if (n < 0) throw new IllegalArgumentException(Long.toString(n));
        PrimitiveIterator.OfInt up = take();
        return chain(new AheadInt() {
            long skipped;

            boolean compute() {
                while (skipped < n && up.hasNext()) {
                    up.nextInt();
                    skipped++;
                }
                if (!up.hasNext()) return false;
                item = up.nextInt();
                return true;
            }
        });
    }

    public IntStream takeWhile(IntPredicate predicate) {
        Objects.requireNonNull(predicate);
        PrimitiveIterator.OfInt up = take();
        return chain(new AheadInt() {
            boolean done;

            boolean compute() {
                if (done || !up.hasNext()) return false;
                int v = up.nextInt();
                if (!predicate.test(v)) {
                    done = true;
                    return false;
                }
                item = v;
                return true;
            }
        });
    }

    public IntStream dropWhile(IntPredicate predicate) {
        Objects.requireNonNull(predicate);
        PrimitiveIterator.OfInt up = take();
        return chain(new AheadInt() {
            boolean dropping = true;

            boolean compute() {
                while (up.hasNext()) {
                    int v = up.nextInt();
                    if (dropping && predicate.test(v)) continue;
                    dropping = false;
                    item = v;
                    return true;
                }
                return false;
            }
        });
    }

    public void forEach(IntConsumer action) {
        Objects.requireNonNull(action);
        PrimitiveIterator.OfInt it = take();
        while (it.hasNext()) action.accept(it.nextInt());
    }

    public void forEachOrdered(IntConsumer action) {
        forEach(action);
    }

    public int[] toArray() {
        PrimitiveIterator.OfInt it = take();
        int[] buf = new int[16];
        int n = 0;
        while (it.hasNext()) {
            if (n == buf.length) buf = java.util.Arrays.copyOf(buf, n * 2);
            buf[n++] = it.nextInt();
        }
        return java.util.Arrays.copyOf(buf, n);
    }

    public int reduce(int identity, IntBinaryOperator op) {
        PrimitiveIterator.OfInt it = take();
        int r = identity;
        while (it.hasNext()) r = op.applyAsInt(r, it.nextInt());
        return r;
    }

    public OptionalInt reduce(IntBinaryOperator op) {
        Objects.requireNonNull(op);
        PrimitiveIterator.OfInt it = take();
        if (!it.hasNext()) return OptionalInt.empty();
        int r = it.nextInt();
        while (it.hasNext()) r = op.applyAsInt(r, it.nextInt());
        return OptionalInt.of(r);
    }

    public <R> R collect(Supplier<R> supplier, ObjIntConsumer<R> accumulator, BiConsumer<R, R> combiner) {
        Objects.requireNonNull(combiner);
        PrimitiveIterator.OfInt it = take();
        R r = supplier.get();
        while (it.hasNext()) accumulator.accept(r, it.nextInt());
        return r;
    }

    public int sum() {
        PrimitiveIterator.OfInt it = take();
        int s = 0;
        while (it.hasNext()) s += it.nextInt();
        return s;
    }

    public OptionalInt min() {
        return reduce(Math::min);
    }

    public OptionalInt max() {
        return reduce(Math::max);
    }

    public long count() {
        PrimitiveIterator.OfInt it = take();
        long n = 0;
        while (it.hasNext()) {
            it.nextInt();
            n++;
        }
        return n;
    }

    public OptionalDouble average() {
        long count = 0, sum = 0;
        PrimitiveIterator.OfInt it = take();
        while (it.hasNext()) {
            count++;
            sum += it.nextInt();
        }
        return count > 0 ? OptionalDouble.of((double) sum / count) : OptionalDouble.empty();
    }

    public IntSummaryStatistics summaryStatistics() {
        IntSummaryStatistics s = new IntSummaryStatistics();
        PrimitiveIterator.OfInt it = take();
        while (it.hasNext()) s.accept(it.nextInt());
        return s;
    }

    public boolean anyMatch(IntPredicate predicate) {
        PrimitiveIterator.OfInt it = take();
        while (it.hasNext())
            if (predicate.test(it.nextInt())) return true;
        return false;
    }

    public boolean allMatch(IntPredicate predicate) {
        PrimitiveIterator.OfInt it = take();
        while (it.hasNext())
            if (!predicate.test(it.nextInt())) return false;
        return true;
    }

    public boolean noneMatch(IntPredicate predicate) {
        return !anyMatch(predicate);
    }

    public OptionalInt findFirst() {
        PrimitiveIterator.OfInt it = take();
        return it.hasNext() ? OptionalInt.of(it.nextInt()) : OptionalInt.empty();
    }

    public OptionalInt findAny() {
        return findFirst();
    }

    public LongStream asLongStream() {
        return mapToLong(i -> (long) i);
    }

    public DoubleStream asDoubleStream() {
        return mapToDouble(i -> (double) i);
    }

    public Stream<Integer> boxed() {
        return mapToObj(Integer::valueOf);
    }

    public PrimitiveIterator.OfInt iterator() {
        return take();
    }

    public boolean isParallel() {
        return closer.parallel;
    }

    public IntStream sequential() {
        closer.parallel = false;
        return this;
    }

    public IntStream parallel() {
        closer.parallel = true;
        return this;
    }

    public IntStream unordered() {
        return this;
    }

    public IntStream onClose(Runnable closeHandler) {
        Objects.requireNonNull(closeHandler);
        if (used) throw RefPipe.linked();
        closer.add(closeHandler);
        return this;
    }

    public void close() {
        closer.close();
    }

    static final class PBuilder implements IntStream.Builder {
        private int[] items = new int[8];
        private int n;
        private boolean built;

        public void accept(int t) {
            if (built) throw new IllegalStateException();
            if (n == items.length) items = java.util.Arrays.copyOf(items, n * 2);
            items[n++] = t;
        }

        public IntStream build() {
            if (built) throw new IllegalStateException();
            built = true;
            return StreamSupport.ofInts(items, 0, n);
        }
    }
}
