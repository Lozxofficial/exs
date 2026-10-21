package java.nio.file.attribute;

// An attribute for a new file. exs files take none, and these are ignored.
public interface FileAttribute<T> {
    String name();

    T value();
}
