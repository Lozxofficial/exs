package System.IO;

public class StringWriter extends TextWriter {
    private final StringBuilder sb = new StringBuilder();

    public StringWriter() {
        super();
    }

    @Override
    protected void WriteString(String s) {
        sb.append(s);
    }

    @Override
    public void Flush() {}

    @Override
    public String toString() {
        return sb.toString();
    }
}
