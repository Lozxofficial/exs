package java.util;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.PrintStream;
import java.io.PrintWriter;
import java.io.Reader;
import java.io.Writer;

public class Properties extends Hashtable<Object, Object> {
    protected volatile Properties defaults;

    public Properties() {
        this(null, 8);
    }

    public Properties(int initialCapacity) {
        this(null, initialCapacity);
    }

    public Properties(Properties defaults) {
        this(defaults, 8);
    }

    private Properties(Properties defaults, int initialCapacity) {
        super(initialCapacity);
        this.defaults = defaults;
    }

    public synchronized Object setProperty(String key, String value) {
        return put(key, value);
    }

    public String getProperty(String key) {
        Object oval = get(key);
        String sval = (oval instanceof String) ? (String) oval : null;
        Properties defaults;
        return ((sval == null) && ((defaults = this.defaults) != null)) ? defaults.getProperty(key) : sval;
    }

    public String getProperty(String key, String defaultValue) {
        String val = getProperty(key);
        return (val == null) ? defaultValue : val;
    }

    public Set<String> stringPropertyNames() {
        Set<String> names = new TreeSet<>();
        collect(names);
        return Collections.unmodifiableSet(names);
    }

    public Enumeration<?> propertyNames() {
        Set<String> names = new TreeSet<>();
        collect(names);
        return Collections.enumeration(names);
    }

    private void collect(Set<String> names) {
        if (defaults != null) defaults.collect(names);
        for (Map.Entry<Object, Object> e : entrySet())
            if (e.getKey() instanceof String k && e.getValue() instanceof String) names.add(k);
    }

    public synchronized void load(Reader reader) throws IOException {
        StringBuilder all = new StringBuilder();
        char[] buf = new char[4096];
        for (int n; (n = reader.read(buf)) > 0;) all.append(buf, 0, n);
        parse(all.toString());
    }

    public synchronized void load(InputStream inStream) throws IOException {
        byte[] data = inStream.readAllBytes();
        char[] cs = new char[data.length];
        for (int i = 0; i < data.length; i++) cs[i] = (char) (data[i] & 0xff);
        parse(new String(cs));
    }

    private void parse(String s) {
        String[] lines = s.split("\r\n|\r|\n", -1);
        for (int li = 0; li < lines.length; li++) {
            String line = lines[li].stripLeading();
            if (line.isEmpty() || line.charAt(0) == '#' || line.charAt(0) == '!') continue;
            // joined continuation lines
            while (endsWithOddBackslashes(line) && li + 1 < lines.length) line = line.substring(0, line.length() - 1) + lines[++li].stripLeading();
            int i = 0, n = line.length();
            StringBuilder key = new StringBuilder();
            while (i < n) {
                char c = line.charAt(i);
                if (c == '\\' && i + 1 < n) {
                    i = unescape(line, i, key);
                    continue;
                }
                if (c == '=' || c == ':' || c == ' ' || c == '\t' || c == '\f') break;
                key.append(c);
                i++;
            }
            while (i < n && (line.charAt(i) == ' ' || line.charAt(i) == '\t' || line.charAt(i) == '\f')) i++;
            if (i < n && (line.charAt(i) == '=' || line.charAt(i) == ':')) i++;
            while (i < n && (line.charAt(i) == ' ' || line.charAt(i) == '\t' || line.charAt(i) == '\f')) i++;
            StringBuilder value = new StringBuilder();
            while (i < n) {
                char c = line.charAt(i);
                if (c == '\\' && i + 1 < n) {
                    i = unescape(line, i, value);
                    continue;
                }
                value.append(c);
                i++;
            }
            put(key.toString(), value.toString());
        }
    }

    private static boolean endsWithOddBackslashes(String s) {
        int k = 0;
        for (int i = s.length() - 1; i >= 0 && s.charAt(i) == '\\'; i--) k++;
        return (k & 1) == 1;
    }

    private static int unescape(String s, int i, StringBuilder out) {
        char c = s.charAt(i + 1);
        switch (c) {
            case 't' -> out.append('\t');
            case 'n' -> out.append('\n');
            case 'r' -> out.append('\r');
            case 'f' -> out.append('\f');
            case 'u' -> {
                if (i + 6 > s.length()) throw new IllegalArgumentException("Malformed \\uxxxx encoding.");
                out.append((char) Integer.parseInt(s.substring(i + 2, i + 6), 16));
                return i + 6;
            }
            default -> out.append(c);
        }
        return i + 2;
    }

    public void store(Writer writer, String comments) throws IOException {
        StringBuilder sb = new StringBuilder();
        if (comments != null) sb.append('#').append(comments).append('\n');
        sb.append('#').append(new Date()).append('\n');
        for (Map.Entry<Object, Object> e : entrySet())
            sb.append(escape((String) e.getKey(), true)).append('=').append(escape((String) e.getValue(), false)).append('\n');
        writer.write(sb.toString());
        writer.flush();
    }

    public void store(OutputStream out, String comments) throws IOException {
        java.io.OutputStreamWriter w = new java.io.OutputStreamWriter(out, java.nio.charset.StandardCharsets.ISO_8859_1);
        store(w, comments);
    }

    private static String escape(String s, boolean key) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            switch (c) {
                case ' ' -> sb.append(i == 0 || key ? "\\ " : " ");
                case '\t' -> sb.append("\\t");
                case '\n' -> sb.append("\\n");
                case '\r' -> sb.append("\\r");
                case '\f' -> sb.append("\\f");
                case '=', ':', '#', '!', '\\' -> sb.append('\\').append(c);
                default -> {
                    if (c < 0x20 || c > 0x7e) sb.append(String.format("\\u%04X", (int) c));
                    else sb.append(c);
                }
            }
        }
        return sb.toString();
    }

    public void list(PrintStream out) {
        out.println("-- listing properties --");
        for (String key : stringPropertyNames()) {
            String val = getProperty(key);
            if (val.length() > 40) val = val.substring(0, 37) + "...";
            out.println(key + "=" + val);
        }
    }

    public void list(PrintWriter out) {
        out.println("-- listing properties --");
        for (String key : stringPropertyNames()) {
            String val = getProperty(key);
            if (val.length() > 40) val = val.substring(0, 37) + "...";
            out.println(key + "=" + val);
        }
    }
}
