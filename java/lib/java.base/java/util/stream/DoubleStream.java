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

public interface DoubleStream extends BaseStream<Double, DoubleStream> {
    DoubleStream filter(DoublePredicate predicate);

    DoubleStream map(DoubleUnaryOperator mapper);

    <U> Stream<U> mapToObj(DoubleFunction<? extends U> mapper);

    IntStream mapToInt(DoubleToIntFunction mapper);

    LongStream mapToLong(DoubleToLongFunction mapper);

    DoubleStream flatMap(DoubleFunction<? extends DoubleStream> mapper);

    DoubleStream distinct();

    DoubleStream sorted();

    DoubleStream peek(DoubleConsumer action);

    DoubleStream limit(long maxSize);

    DoubleStream skip(long n);

    DoubleStream takeWhile(DoublePredicate predicate);

    DoubleStream dropWhile(DoublePredicate predicate);

    void forEach(DoubleConsumer action);

    void forEachOrdered(DoubleConsumer action);

    double[] toArray();

    double reduce(double identity, DoubleBinaryOperator op);

    OptionalDouble reduce(DoubleBinaryOperator op);

    <R> R collect(Supplier<R> supplier, ObjDoubleConsumer<R> accumulator, BiConsumer<R, R> combiner);

    double sum();

    OptionalDouble min();

    OptionalDouble max();

    long count();

    OptionalDouble average();

    DoubleSummaryStatistics summaryStatistics();

    boolean anyMatch(DoublePredicate predicate);

    boolean allMatch(DoublePredicate predicate);

    boolean noneMatch(DoublePredicate predicate);

    OptionalDouble findFirst();

    OptionalDouble findAny();

    Stream<Double> boxed();

    PrimitiveIterator.OfDouble iterator();

    public static Builder builder() {
        return new DoublePipe.PBuilder();
    }

    public static DoubleStream empty() {
        return of(new double[0]);
    }

    public static DoubleStream of(double t) {
        return of(new double[] {t});
    }

    public static DoubleStream of(double... values) {
        return java.util.Arrays.stream(values);
    }

    public static DoubleStream iterate(final double seed, final DoubleUnaryOperator f) {
        Objects.requireNonNull(f);
        return new DoublePipe(new PrimitiveIterator.OfDouble() {
            boolean started;
            double prev;

            public boolean hasNext() {
                return true;
            }

            public double nextDouble() {
                prev = started ? f.applyAsDouble(prev) : seed;
                started = true;
                return prev;
            }
        }, new Closer());
    }

    public static DoubleStream iterate(double seed, DoublePredicate hasNext, DoubleUnaryOperator next) {
        Objects.requireNonNull(next);
        Objects.requireNonNull(hasNext);
        return new DoublePipe(new PrimitiveIterator.OfDouble() {
            boolean started, finished, ready;
            double prev, item;

            public boolean hasNext() {
                if (ready) return true;
                if (finished) return false;
                double v = started ? next.applyAsDouble(prev) : seed;
                started = true;
                if (!hasNext.test(v)) {
                    finished = true;
                    return false;
                }
                item = prev = v;
                ready = true;
                return true;
            }

            public double nextDouble() {
                if (!hasNext()) throw new NoSuchElementException();
                ready = false;
                return item;
            }
        }, new Closer());
    }

    public static DoubleStream generate(DoubleSupplier s) {
        Objects.requireNonNull(s);
        return new DoublePipe(new PrimitiveIterator.OfDouble() {
            public boolean hasNext() {
                return true;
            }

            public double nextDouble() {
                return s.getAsDouble();
            }
        }, new Closer());
    }

    public static DoubleStream concat(DoubleStream a, DoubleStream b) {
        Objects.requireNonNull(a);
        Objects.requireNonNull(b);
        PrimitiveIterator.OfDouble ia = a.iterator(), ib = b.iterator();
        return new DoublePipe(new PrimitiveIterator.OfDouble() {
            public boolean hasNext() {
                return ia.hasNext() || ib.hasNext();
            }

            public double nextDouble() {
                return ia.hasNext() ? ia.nextDouble() : ib.nextDouble();
            }
        }, Closer.both(RefPipe.closerOf(a), RefPipe.closerOf(b)));
    }

    public interface Builder extends DoubleConsumer {
        void accept(double t);

        default Builder add(double t) {
            accept(t);
            return this;
        }

        DoubleStream build();
    }
}
