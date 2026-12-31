package System;

@FunctionalInterface
public interface Converter<TInput, TOutput> {
    TOutput Invoke(TInput input);
}
