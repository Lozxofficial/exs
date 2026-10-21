package java.util.stream;

import java.util.Iterator;
import java.util.NoSuchElementException;
import java.util.Objects;
import java.util.OptionalDouble;
import java.util.OptionalDouble;
import java.util.PrimitiveIterator;
import java.util.DoubleSummaryStatistics;
import java.util.function.BiConsumer;
import java.util.function.DoubleBinaryOperator;
import java.util.function.DoubleConsumer;
import java.util.function.DoubleFunction;
import java.util.function.DoublePredicate;
import java.util.function.DoubleSupplier;
import java.util.function.DoubleUnaryOperator;
import java.util.function.ObjDoubleConsumer;
import java.util.function.Supplier;
import java.util.function.DoubleToIntFunction;
import java.util.function.DoubleToLongFunction;
import java.util.function.DoubleFunction;

// A stream of doubles, pulled through iterators like RefPipe's.
final class DoublePipe implements DoubleStream {
    private final PrimitiveIterator.OfDouble source;
    private boolean used;
    final Closer closer;

    DoublePipe(PrimitiveIterator.OfDouble source, Closer closer) {
        this.source = source;
        this.closer = closer;
    }

    PrimitiveIterator.OfDouble take() {
        if (used) throw RefPipe.linked();
        used = true;
        return source;
    }

    private DoubleStream chain(PrimitiveIterator.OfDouble it) {
        return new DoublePipe(it, closer);
    }

    // a primitive iterator that computes its next element when asked
    abstract static class AheadDouble implements PrimitiveIterator.OfDouble {
        double item;
        private int state;

        abstract boolean compute();

        public boolean hasNext() {
            if (state == 0) state = compute() ? 1 : 2;
            return state == 1;
        }

        public double nextDouble() {
            if (!hasNext()) throw new NoSuchElementException();
            state = 0;
            return item;
        }
    }

    public DoubleStream filter(DoublePredicate predicate) {
        Objects.requireNonNull(predicate);
        PrimitiveIterator.OfDouble up = take();
        return chain(new AheadDouble() {
            boolean compute() {
                while (up.hasNext()) {
                    double v = up.nextDouble();
                    if (predicate.test(v)) {
                        item = v;
                        return true;
                    }
                }
                return false;
            }
        });
    }

    public DoubleStream map(DoubleUnaryOperator mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfDouble up = take();
        return chain(new PrimitiveIterator.OfDouble() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public double nextDouble() {
                return mapper.applyAsDouble(up.nextDouble());
            }
        });
    }

    public <U> Stream<U> mapToObj(DoubleFunction<? extends U> mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfDouble up = take();
        return new RefPipe<U>(new Iterator<U>() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public U next() {
                return mapper.apply(up.nextDouble());
            }
        }, closer);
    }

    public IntStream mapToInt(DoubleToIntFunction mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfDouble up = take();
        return new IntPipe(new PrimitiveIterator.OfInt() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public int nextInt() {
                return mapper.applyAsInt(up.nextDouble());
            }
        }, closer);
    }

    public LongStream mapToLong(DoubleToLongFunction mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfDouble up = take();
        return new LongPipe(new PrimitiveIterator.OfLong() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public long nextLong() {
                return mapper.applyAsLong(up.nextDouble());
            }
        }, closer);
    }

    public DoubleStream flatMap(DoubleFunction<? extends DoubleStream> mapper) {
        Objects.requireNonNull(mapper);
        PrimitiveIterator.OfDouble up = take();
        return chain(new AheadDouble() {
            PrimitiveIterator.OfDouble inner;
            DoubleStream innerStream;

            boolean compute() {
                for (;;) {
                    if (inner != null && inner.hasNext()) {
                        item = inner.nextDouble();
                        return true;
                    }
                    if (innerStream != null) {
                        innerStream.close();
                        innerStream = null;
                        inner = null;
                    }
                    if (!up.hasNext()) return false;
                    innerStream = mapper.apply(up.nextDouble());
                    if (innerStream != null) inner = innerStream.iterator();
                }
            }
        });
    }

    public DoubleStream distinct() {
        return boxed().distinct().mapToDouble(Double::doubleValue);
    }

    public DoubleStream sorted() {
        PrimitiveIterator.OfDouble up = take();
        return chain(new AheadDouble() {
            double[] a;
            int i;

            boolean compute() {
                if (a == null) {
                    double[] buf = new double[16];
                    int n = 0;
                    while (up.hasNext()) {
                        if (n == buf.length) buf = java.util.Arrays.copyOf(buf, n * 2);
                        buf[n++] = up.nextDouble();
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

    public DoubleStream peek(DoubleConsumer action) {
        Objects.requireNonNull(action);
        PrimitiveIterator.OfDouble up = take();
        return chain(new PrimitiveIterator.OfDouble() {
            public boolean hasNext() {
                return up.hasNext();
            }

            public double nextDouble() {
                double v = up.nextDouble();
                action.accept(v);
                return v;
            }
        });
    }

    public DoubleStream limit(long maxSize) {
        if (maxSize < 0) throw new IllegalArgumentException(Long.toString(maxSize));
        PrimitiveIterator.OfDouble up = take();
        return chain(new PrimitiveIterator.OfDouble() {
            long n;

            public boolean hasNext() {
                return n < maxSize && up.hasNext();
            }

            public double nextDouble() {
                if (n >= maxSize) throw new NoSuchElementException();
                n++;
                return up.nextDouble();
            }
        });
    }

    public DoubleStream skip(long n) {
        if (n < 0) throw new IllegalArgumentException(Long.toString(n));
        PrimitiveIterator.OfDouble up = take();
        return chain(new AheadDouble() {
            long skipped;

            boolean compute() {
                while (skipped < n && up.hasNext()) {
                    up.nextDouble();
                    skipped++;
                }
                if (!up.hasNext()) return false;
                item = up.nextDouble();
                return true;
            }
        });
    }

    public DoubleStream takeWhile(DoublePredicate predicate) {
        Objects.requireNonNull(predicate);
        PrimitiveIterator.OfDouble up = take();
        return chain(new AheadDouble() {
            boolean done;

            boolean compute() {
                if (done || !up.hasNext()) return false;
                double v = up.nextDouble();
                if (!predicate.test(v)) {
                    done = true;
                    return false;
                }
                item = v;
                return true;
            }
        });
    }

    public DoubleStream dropWhile(DoublePredicate predicate) {
        Objects.requireNonNull(predicate);
        PrimitiveIterator.OfDouble up = take();
        return chain(new AheadDouble() {
            boolean dropping = true;

            boolean compute() {
                while (up.hasNext()) {
                    double v = up.nextDouble();
                    if (dropping && predicate.test(v)) continue;
                    dropping = false;
                    item = v;
                    return true;
                }
                return false;
            }
        });
    }

    public void forEach(DoubleConsumer action) {
        Objects.requireNonNull(action);
        PrimitiveIterator.OfDouble it = take();
        while (it.hasNext()) action.accept(it.nextDouble());
    }

    public void forEachOrdered(DoubleConsumer action) {
        forEach(action);
    }

    public double[] toArray() {
        PrimitiveIterator.OfDouble it = take();
        double[] buf = new double[16];
        int n = 0;
        while (it.hasNext()) {
            if (n == buf.length) buf = java.util.Arrays.copyOf(buf, n * 2);
            buf[n++] = it.nextDouble();
        }
        return java.util.Arrays.copyOf(buf, n);
    }

    public double reduce(double identity, DoubleBinaryOperator op) {
        PrimitiveIterator.OfDouble it = take();
        double r = identity;
        while (it.hasNext()) r = op.applyAsDouble(r, it.nextDouble());
        return r;
    }

    public OptionalDouble reduce(DoubleBinaryOperator op) {
        Objects.requireNonNull(op);
        PrimitiveIterator.OfDouble it = take();
        if (!it.hasNext()) return OptionalDouble.empty();
        double r = it.nextDouble();
        while (it.hasNext()) r = op.applyAsDouble(r, it.nextDouble());
        return OptionalDouble.of(r);
    }

    public <R> R collect(Supplier<R> supplier, ObjDoubleConsumer<R> accumulator, BiConsumer<R, R> combiner) {
        Objects.requireNonNull(combiner);
        PrimitiveIterator.OfDouble it = take();
        R r = supplier.get();
        while (it.hasNext()) accumulator.accept(r, it.nextDouble());
        return r;
    }

    public double sum() {
        // compensated (Kahan) summation, as the JDK does
        double[] s = new double[3];
        PrimitiveIterator.OfDouble it = take();
        while (it.hasNext()) {
            double d = it.nextDouble();
            Collectors.sumWithCompensation(s, d);
            s[2] += d;
        }
        return Collectors.computeFinalSum(s);
    }

    public OptionalDouble min() {
        return reduce(Math::min);
    }

    public OptionalDouble max() {
        return reduce(Math::max);
    }

    public long count() {
        PrimitiveIterator.OfDouble it = take();
        long n = 0;
        while (it.hasNext()) {
            it.nextDouble();
            n++;
        }
        return n;
    }

    public OptionalDouble average() {
        double[] s = new double[4];
        PrimitiveIterator.OfDouble it = take();
        while (it.hasNext()) {
            double d = it.nextDouble();
            s[2]++;
            Collectors.sumWithCompensation(s, d);
            s[3] += d;
        }
        return s[2] > 0 ? OptionalDouble.of(Collectors.computeFinalSum(s) / s[2]) : OptionalDouble.empty();
    }

    public DoubleSummaryStatistics summaryStatistics() {
        DoubleSummaryStatistics s = new DoubleSummaryStatistics();
        PrimitiveIterator.OfDouble it = take();
        while (it.hasNext()) s.accept(it.nextDouble());
        return s;
    }

    public boolean anyMatch(DoublePredicate predicate) {
        PrimitiveIterator.OfDouble it = take();
        while (it.hasNext())
            if (predicate.test(it.nextDouble())) return true;
        return false;
    }

    public boolean allMatch(DoublePredicate predicate) {
        PrimitiveIterator.OfDouble it = take();
        while (it.hasNext())
            if (!predicate.test(it.nextDouble())) return false;
        return true;
    }

    public boolean noneMatch(DoublePredicate predicate) {
        return !anyMatch(predicate);
    }

    public OptionalDouble findFirst() {
        PrimitiveIterator.OfDouble it = take();
        return it.hasNext() ? OptionalDouble.of(it.nextDouble()) : OptionalDouble.empty();
    }

    public OptionalDouble findAny() {
        return findFirst();
    }

    public Stream<Double> boxed() {
        return mapToObj(Double::valueOf);
    }

    public PrimitiveIterator.OfDouble iterator() {
        return take();
    }

    public boolean isParallel() {
        return closer.parallel;
    }

    public DoubleStream sequential() {
        closer.parallel = false;
        return this;
    }

    public DoubleStream parallel() {
        closer.parallel = true;
        return this;
    }

    public DoubleStream unordered() {
        return this;
    }

    public DoubleStream onClose(Runnable closeHandler) {
        Objects.requireNonNull(closeHandler);
        if (used) throw RefPipe.linked();
        closer.add(closeHandler);
        return this;
    }

    public void close() {
        closer.close();
    }

    static final class PBuilder implements DoubleStream.Builder {
        private double[] items = new double[8];
        private int n;
        private boolean built;

        public void accept(double t) {
            if (built) throw new IllegalStateException();
            if (n == items.length) items = java.util.Arrays.copyOf(items, n * 2);
            items[n++] = t;
        }

        public DoubleStream build() {
            if (built) throw new IllegalStateException();
            built = true;
            return StreamSupport.ofDoubles(items, 0, n);
        }
    }
}
