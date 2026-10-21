package java.util;

import java.io.Closeable;
import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.Reader;
import java.io.StringReader;
import java.math.BigDecimal;
import java.math.BigInteger;
import java.nio.charset.Charset;
import java.nio.file.Path;
import java.util.regex.MatchResult;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.stream.Stream;

// Tokens by a delimiter pattern, read as they are needed: an interactive
// program can prompt, then read a line.
public final class Scanner implements Iterator<String>, Closeable {
    private static final Pattern WHITESPACE = Pattern.compile("\\p{javaWhitespace}+");
    private static final Pattern INTEGER = Pattern.compile("[-+]?(\\d+|\\d{1,3}(,\\d{3})+)");
    private static final Pattern DECIMAL = Pattern.compile(
            "[-+]?((\\d+|\\d{1,3}(,\\d{3})+)(\\.\\d*)?|\\.\\d+)([eE][-+]?\\d+)?|[-+]?NaN|[-+]?Infinity");
    private static final Pattern BOOLEAN = Pattern.compile("true|false", Pattern.CASE_INSENSITIVE);

    private Reader source;
    private final StringBuilder buf = new StringBuilder();
    private int pos;
    private boolean eof;
    private boolean closed;
    private Pattern delim = WHITESPACE;
    private Locale locale = Locale.getDefault();
    private int radix = 10;
    private IOException lastException;
    private MatchResult lastMatch;

    public Scanner(Readable source) {
        if (!(source instanceof Reader r)) throw new UnsupportedOperationException("a Readable that is not a Reader");
        this.source = r;
    }

    public Scanner(InputStream source) {
        this.source = new InputStreamReader(Objects.requireNonNull(source, "source"));
    }

    public Scanner(InputStream source, String charsetName) {
        this(source, Charset.forName(charsetName));
    }

    public Scanner(InputStream source, Charset charset) {
        this.source = new InputStreamReader(Objects.requireNonNull(source, "source"), charset);
    }

    public Scanner(File source) throws FileNotFoundException {
        this(new java.io.FileInputStream(source));
    }

    public Scanner(File source, String charsetName) throws FileNotFoundException {
        this(new java.io.FileInputStream(source), charsetName);
    }

    public Scanner(Path source) throws IOException {
        this(java.nio.file.Files.newInputStream(source));
    }

    public Scanner(String source) {
        this.source = new StringReader(source);
    }

    // reads more input; false at the end
    private boolean fill() {
        if (eof) return false;
        if (pos > 8192 && pos > buf.length() / 2) {
            buf.delete(0, pos);
            pos = 0;
        }
        char[] cb = new char[4096];
        try {
            int n = source.read(cb);
            if (n < 0) {
                eof = true;
                return false;
            }
            buf.append(cb, 0, n);
            return true;
        } catch (IOException e) {
            lastException = e;
            eof = true;
            return false;
        }
    }

    private void ensureOpen() {
        if (closed) throw new IllegalStateException("Scanner closed");
    }

    private void skipDelimiters() {
        for (;;) {
            if (pos >= buf.length()) {
                if (!fill()) return;
                continue;
            }
            Matcher m = delim.matcher(buf);
            m.region(pos, buf.length());
            if (m.lookingAt()) {
                if (m.hitEnd() && !eof) {
                    if (fill()) continue;
                }
                if (m.end() == pos) return;
                pos = m.end();
                continue;
            }
            return;
        }
    }

    // the next token's end, or -1 when there is none
    private int tokenEnd() {
        skipDelimiters();
        if (pos >= buf.length()) return -1;
        for (;;) {
            Matcher m = delim.matcher(buf);
            m.region(pos, buf.length());
            boolean found = m.find();
            if (found && m.end() == pos) found = m.find();
            // the end of the token is known unless more input could undo the delimiter
            if (found && (!m.requireEnd() || eof)) return m.start();
            if (!found && eof) return buf.length();
            if (!fill()) {
                if (found) return m.start();
                return buf.length();
            }
        }
    }

    private String peekToken() {
        ensureOpen();
        int e = tokenEnd();
        return e < 0 ? null : buf.substring(pos, e);
    }

    private void consume(String token) {
        pos += token.length();
    }

    public boolean hasNext() {
        return peekToken() != null;
    }

    public String next() {
        String t = peekToken();
        if (t == null) throw new NoSuchElementException();
        consume(t);
        return t;
    }

    public void remove() {
        throw new UnsupportedOperationException();
    }

    public boolean hasNext(String pattern) {
        return hasNext(Pattern.compile(pattern));
    }

    public String next(String pattern) {
        return next(Pattern.compile(pattern));
    }

    public boolean hasNext(Pattern pattern) {
        String t = peekToken();
        return t != null && pattern.matcher(t).matches();
    }

    public String next(Pattern pattern) {
        String t = peekToken();
        if (t == null) throw new NoSuchElementException();
        if (!pattern.matcher(t).matches()) throw new InputMismatchException();
        consume(t);
        return t;
    }

    public boolean hasNextLine() {
        ensureOpen();
        while (pos >= buf.length()) {
            if (!fill()) return false;
        }
        return true;
    }

    public String nextLine() {
        ensureOpen();
        int i = pos;
        for (;;) {
            int n = buf.length();
            for (; i < n; i++) {
                char c = buf.charAt(i);
                if (c == '\n' || c == ' ' || c == ' ' || c == '\u0085') {
                    String line = buf.substring(pos, i);
                    pos = i + 1;
                    return line;
                }
                if (c == '\r') {
                    if (i + 1 >= buf.length() && !eof) {
                        int off = i - pos;
                        fill();
                        i = pos + off;
                    }
                    String line = buf.substring(pos, i);
                    pos = i + 1 < buf.length() && buf.charAt(i + 1) == '\n' ? i + 2 : i + 1;
                    return line;
                }
            }
            int off = i - pos;
            if (!fill()) {
                if (pos >= buf.length()) throw new NoSuchElementException("No line found");
                String line = buf.substring(pos);
                pos = buf.length();
                return line;
            }
            i = pos + off;
        }
    }

    private static String ungroup(String t) {
        return t.indexOf(',') >= 0 ? t.replace(",", "") : t;
    }

    private static String unplus(String t) {
        return t.startsWith("+") ? t.substring(1) : t;
    }

    private String integerToken(int radix) {
        String t = peekToken();
        if (t == null) throw new NoSuchElementException();
        if (radix == 10 ? !INTEGER.matcher(t).matches() : !validRadix(t, radix)) throw new InputMismatchException();
        return t;
    }

    private static boolean validRadix(String t, int radix) {
        int i = t.startsWith("-") || t.startsWith("+") ? 1 : 0;
        if (i >= t.length()) return false;
        for (; i < t.length(); i++)
            if (Character.digit(t.charAt(i), radix) < 0) return false;
        return true;
    }

    private boolean isInteger(int radix) {
        String t = peekToken();
        return t != null && (radix == 10 ? INTEGER.matcher(t).matches() : validRadix(t, radix));
    }

    public boolean hasNextInt() {
        return hasNextInt(radix);
    }

    public boolean hasNextInt(int radix) {
        if (!isInteger(radix)) return false;
        try {
            Integer.parseInt(unplus(ungroup(peekToken())), radix);
            return true;
        } catch (NumberFormatException e) {
            return false;
        }
    }

    public int nextInt() {
        return nextInt(radix);
    }

    public int nextInt(int radix) {
        String t = integerToken(radix);
        try {
            int v = Integer.parseInt(unplus(ungroup(t)), radix);
            consume(t);
            return v;
        } catch (NumberFormatException e) {
            throw new InputMismatchException(e.getMessage());
        }
    }

    public boolean hasNextLong() {
        if (!isInteger(radix)) return false;
        try {
            Long.parseLong(unplus(ungroup(peekToken())), radix);
            return true;
        } catch (NumberFormatException e) {
            return false;
        }
    }

    public long nextLong() {
        return nextLong(radix);
    }

    public long nextLong(int radix) {
        String t = integerToken(radix);
        try {
            long v = Long.parseLong(unplus(ungroup(t)), radix);
            consume(t);
            return v;
        } catch (NumberFormatException e) {
            throw new InputMismatchException(e.getMessage());
        }
    }

    public boolean hasNextShort() {
        if (!isInteger(radix)) return false;
        try {
            Short.parseShort(unplus(ungroup(peekToken())), radix);
            return true;
        } catch (NumberFormatException e) {
            return false;
        }
    }

    public short nextShort() {
        String t = integerToken(radix);
        try {
            short v = Short.parseShort(unplus(ungroup(t)), radix);
            consume(t);
            return v;
        } catch (NumberFormatException e) {
            throw new InputMismatchException(e.getMessage());
        }
    }

    public boolean hasNextByte() {
        if (!isInteger(radix)) return false;
        try {
            Byte.parseByte(unplus(ungroup(peekToken())), radix);
            return true;
        } catch (NumberFormatException e) {
            return false;
        }
    }

    public byte nextByte() {
        String t = integerToken(radix);
        try {
            byte v = Byte.parseByte(unplus(ungroup(t)), radix);
            consume(t);
            return v;
        } catch (NumberFormatException e) {
            throw new InputMismatchException(e.getMessage());
        }
    }

    public boolean hasNextBigInteger() {
        return isInteger(radix);
    }

    public BigInteger nextBigInteger() {
        String t = integerToken(radix);
        BigInteger v = new BigInteger(unplus(ungroup(t)), radix);
        consume(t);
        return v;
    }

    public boolean hasNextDouble() {
        String t = peekToken();
        return t != null && DECIMAL.matcher(t).matches();
    }

    public double nextDouble() {
        String t = peekToken();
        if (t == null) throw new NoSuchElementException();
        if (!DECIMAL.matcher(t).matches()) throw new InputMismatchException();
        double v = Double.parseDouble(ungroup(t));
        consume(t);
        return v;
    }

    public boolean hasNextFloat() {
        return hasNextDouble();
    }

    public float nextFloat() {
        String t = peekToken();
        if (t == null) throw new NoSuchElementException();
        if (!DECIMAL.matcher(t).matches()) throw new InputMismatchException();
        float v = Float.parseFloat(ungroup(t));
        consume(t);
        return v;
    }

    public boolean hasNextBigDecimal() {
        String t = peekToken();
        return t != null && DECIMAL.matcher(t).matches() && !t.contains("N") && !t.contains("I");
    }

    public BigDecimal nextBigDecimal() {
        String t = peekToken();
        if (t == null) throw new NoSuchElementException();
        if (!hasNextBigDecimal()) throw new InputMismatchException();
        BigDecimal v = new BigDecimal(unplus(ungroup(t)));
        consume(t);
        return v;
    }

    public boolean hasNextBoolean() {
        String t = peekToken();
        return t != null && BOOLEAN.matcher(t).matches();
    }

    public boolean nextBoolean() {
        String t = peekToken();
        if (t == null) throw new NoSuchElementException();
        if (!BOOLEAN.matcher(t).matches()) throw new InputMismatchException();
        consume(t);
        return Boolean.parseBoolean(t);
    }

    public String findInLine(String pattern) {
        return findInLine(Pattern.compile(pattern));
    }

    public String findInLine(Pattern pattern) {
        ensureOpen();
        // the rest of the current line
        int end = pos;
        for (;;) {
            while (end < buf.length() && buf.charAt(end) != '\n' && buf.charAt(end) != '\r') end++;
            if (end < buf.length() || !fill()) break;
        }
        Matcher m = pattern.matcher(buf);
        m.region(pos, end);
        if (m.find()) {
            lastMatch = m.toMatchResult();
            pos = m.end();
            return m.group();
        }
        return null;
    }

    public Scanner skip(String pattern) {
        return skip(Pattern.compile(pattern));
    }

    public Scanner skip(Pattern pattern) {
        ensureOpen();
        for (;;) {
            Matcher m = pattern.matcher(buf);
            m.region(pos, buf.length());
            if (m.lookingAt()) {
                if (m.hitEnd() && fill()) continue;
                lastMatch = m.toMatchResult();
                pos = m.end();
                return this;
            }
            if (m.hitEnd() && fill()) continue;
            throw new NoSuchElementException();
        }
    }

    public MatchResult match() {
        if (lastMatch == null) throw new IllegalStateException("No match result available");
        return lastMatch;
    }

    public Stream<String> tokens() {
        ensureOpen();
        List<String> list = new ArrayList<>();
        while (hasNext()) list.add(next());
        return list.stream();
    }

    public Pattern delimiter() {
        return delim;
    }

    public Scanner useDelimiter(Pattern pattern) {
        delim = pattern;
        return this;
    }

    public Scanner useDelimiter(String pattern) {
        delim = Pattern.compile(pattern);
        return this;
    }

    public Locale locale() {
        return locale;
    }

    public Scanner useLocale(Locale locale) {
        this.locale = Objects.requireNonNull(locale);
        return this;
    }

    public int radix() {
        return radix;
    }

    public Scanner useRadix(int radix) {
        if (radix < Character.MIN_RADIX || radix > Character.MAX_RADIX) throw new IllegalArgumentException("radix:" + radix);
        this.radix = radix;
        return this;
    }

    public Scanner reset() {
        delim = WHITESPACE;
        locale = Locale.getDefault();
        radix = 10;
        return this;
    }

    public IOException ioException() {
        return lastException;
    }

    public void close() {
        if (closed) return;
        try {
            source.close();
        } catch (IOException e) {
            lastException = e;
        }
        closed = true;
    }

    public String toString() {
        return "java.util.Scanner[delimiters=" + delim + "][position=" + pos + "][match valid=" + (lastMatch != null)
                + "][need input=false][source closed=" + eof + "][skipped=false][group separator=\\x{2c}][decimal separator=\\x{2e}]"
                + "[positive prefix=][negative prefix=\\Q-\\E][positive suffix=][negative suffix=][NaN string=\\QNaN\\E][infinity string=\\Q∞\\E]";
    }
}
