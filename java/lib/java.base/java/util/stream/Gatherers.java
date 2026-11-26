package java.util.stream;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Objects;
import java.util.function.BiConsumer;
import java.util.function.BiFunction;
import java.util.function.BinaryOperator;
import java.util.function.Function;
import java.util.function.Supplier;

// Java 24's ready-made gatherers. exs runs streams sequentially, so
// mapConcurrent maps one element at a time, in order.
public final class Gatherers {
    private Gatherers() {
    }

    static final Supplier<Object> DEFAULT_INITIALIZER = () -> null;
    static final BinaryOperator<Object> DEFAULT_COMBINER = (a, b) -> {
        throw new UnsupportedOperationException("This Gatherer cannot be used in parallel");
    };
    static final BiConsumer<Object, Gatherer.Downstream<?>> DEFAULT_FINISHER = (a, d) -> {
    };

    static BinaryOperator<Void> voidCombiner() {
        return (a, b) -> null;
    }

    record Simple<T, A, R>(Supplier<A> initializer, Gatherer.Integrator<A, T, R> integrator,
                           BinaryOperator<A> combiner, BiConsumer<A, Gatherer.Downstream<? super R>> finisher)
            implements Gatherer<T, A, R> {
    }

    // this, then that: what this pushes goes into that
    static <T, A, R, B, RR> Gatherer<T, ?, RR> compose(Gatherer<T, A, R> first,
                                                        Gatherer<? super R, B, ? extends RR> second) {
        @SuppressWarnings("unchecked")
        Gatherer<R, B, RR> g2 = (Gatherer<R, B, RR>) second;
        final class State {
            A a = first.initializer().get();
            B b = g2.initializer().get();
            boolean secondDone;
        }
        Gatherer.Integrator<A, T, R> i1 = first.integrator();
        Gatherer.Integrator<B, R, RR> i2 = g2.integrator();
        return Gatherer.<T, State, RR>ofSequential(State::new, (s, t, down) -> {
            if (s.secondDone) return false;
            boolean more = i1.integrate(s.a, t, r -> {
                if (s.secondDone || !i2.integrate(s.b, r, down)) {
                    s.secondDone = true;
                    return false;
                }
                return !down.isRejecting();
            });
            return more && !s.secondDone;
        }, (s, down) -> {
            if (!s.secondDone) first.finisher().accept(s.a, r -> {
                if (s.secondDone || !i2.integrate(s.b, r, down)) {
                    s.secondDone = true;
                    return false;
                }
                return true;
            });
            g2.finisher().accept(s.b, down);
        });
    }

    public static <T, R> Gatherer<T, ?, R> fold(Supplier<R> initial,
                                                BiFunction<? super R, ? super T, ? extends R> folder) {
        Objects.requireNonNull(initial);
        Objects.requireNonNull(folder);
        final class State {
            R value = initial.get();
        }
        return Gatherer.<T, State, R>ofSequential(State::new, Gatherer.Integrator.ofGreedy((s, t, down) -> {
            s.value = folder.apply(s.value, t);
            return true;
        }), (s, down) -> down.push(s.value));
    }

    public static <T, R> Gatherer<T, ?, R> scan(Supplier<R> initial,
                                                BiFunction<? super R, ? super T, ? extends R> scanner) {
        Objects.requireNonNull(initial);
        Objects.requireNonNull(scanner);
        final class State {
            R value = initial.get();
        }
        return Gatherer.<T, State, R>ofSequential(State::new, Gatherer.Integrator.ofGreedy((s, t, down) -> {
            s.value = scanner.apply(s.value, t);
            return down.push(s.value);
        }));
    }

    public static <TR> Gatherer<TR, ?, List<TR>> windowFixed(int windowSize) {
        if (windowSize < 1) throw new IllegalArgumentException("'windowSize' must be greater than zero");
        final class State {
            ArrayList<TR> window = new ArrayList<>(windowSize);
        }
        return Gatherer.<TR, State, List<TR>>ofSequential(State::new, Gatherer.Integrator.ofGreedy((s, t, down) -> {
            s.window.add(t);
            if (s.window.size() < windowSize) return true;
            List<TR> full = Collections.unmodifiableList(s.window);
            s.window = new ArrayList<>(windowSize);
            return down.push(full);
        }), (s, down) -> {
            if (!s.window.isEmpty() && !down.isRejecting()) down.push(Collections.unmodifiableList(s.window));
        });
    }

    public static <TR> Gatherer<TR, ?, List<TR>> windowSliding(int windowSize) {
        if (windowSize < 1) throw new IllegalArgumentException("'windowSize' must be greater than zero");
        final class State {
            ArrayList<TR> window = new ArrayList<>(windowSize);
            boolean pushed;
        }
        return Gatherer.<TR, State, List<TR>>ofSequential(State::new, Gatherer.Integrator.ofGreedy((s, t, down) -> {
            if (s.window.size() == windowSize) s.window.remove(0);
            s.window.add(t);
            if (s.window.size() < windowSize) return true;
            s.pushed = true;
            return down.push(Collections.unmodifiableList(new ArrayList<>(s.window)));
        }), (s, down) -> {
            // fewer elements than a window: they make the one window
            if (!s.pushed && !s.window.isEmpty() && !down.isRejecting())
                down.push(Collections.unmodifiableList(new ArrayList<>(s.window)));
        });
    }

    public static <T, R> Gatherer<T, ?, R> mapConcurrent(int maxConcurrency,
                                                         Function<? super T, ? extends R> mapper) {
        if (maxConcurrency < 1) throw new IllegalArgumentException("'maxConcurrency' must be greater than zero");
        Objects.requireNonNull(mapper);
        return Gatherer.<T, R>ofSequential((s, t, down) -> down.push(mapper.apply(t)));
    }
}
