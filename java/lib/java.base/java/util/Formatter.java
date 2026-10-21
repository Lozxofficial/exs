package java.util;

import java.io.Closeable;
import java.io.Flushable;
import java.io.IOException;
import java.math.BigDecimal;
import java.math.BigInteger;

// printf-style formatting, as the JDK does it for Locale.US. Floating-point
// values are rounded half-up from their shortest decimal digits, as the JDK
// rounds them (so %.1f of 0.15 is 0.2, where C's printf gives 0.1).
public final class Formatter implements Closeable, Flushable {
    private Appendable a;
    private final Locale l;
    private IOException lastException;
    private boolean closed;

    public Formatter() {
        this(new StringBuilder(), Locale.getDefault());
    }

    public Formatter(Appendable a) {
        this(a == null ? new StringBuilder() : a, Locale.getDefault());
    }

    public Formatter(Locale l) {
        this(new StringBuilder(), l);
    }

    public Formatter(Appendable a, Locale l) {
        this.a = a == null ? new StringBuilder() : a;
        this.l = l;
    }

    public Formatter(java.io.PrintStream ps) {
        this((Appendable) Objects.requireNonNull(ps), Locale.getDefault());
    }

    public Formatter(java.io.OutputStream os) {
        this(new java.io.OutputStreamWriter(os), Locale.getDefault());
    }

    public Formatter(String fileName) throws java.io.FileNotFoundException {
        this(new java.io.OutputStreamWriter(new java.io.FileOutputStream(fileName)), Locale.getDefault());
    }

    public Locale locale() {
        ensureOpen();
        return l;
    }

    public Appendable out() {
        ensureOpen();
        return a;
    }

    public String toString() {
        ensureOpen();
        return a.toString();
    }

    public void flush() {
        ensureOpen();
        if (a instanceof Flushable f) {
            try {
                f.flush();
            } catch (IOException ioe) {
                lastException = ioe;
            }
        }
    }

    public void close() {
        if (closed) return;
        closed = true;
        if (a instanceof Closeable c) {
            try {
                c.close();
            } catch (IOException ioe) {
                lastException = ioe;
            }
        }
    }

    private void ensureOpen() {
        if (closed) throw new FormatterClosedException();
    }

    public IOException ioException() {
        return lastException;
    }

    public Formatter format(String format, Object... args) {
        return format(l, format, args);
    }

    public Formatter format(Locale l, String format, Object... args) {
        ensureOpen();
        try {
            run(format, args);
        } catch (IOException e) {
            lastException = e;
        }
        return this;
    }

    // --- parsing ---

    private static final int LEFT = 1, ALT = 2, PLUS = 4, SPACE = 8, ZERO = 16, GROUP = 32, PAREN = 64, PREVIOUS = 128;

    private void run(String s, Object[] args) throws IOException {
        int ordinary = -1, last = -1;
        int n = s.length();
        int i = 0;
        while (i < n) {
            int pct = s.indexOf('%', i);
            if (pct < 0) {
                a.append(s, i, n);
                break;
            }
            if (pct > i) a.append(s, i, pct);
            int start = pct;
            int j = pct + 1;
            // argument index or width: digits, then '$' for an index
            int index = 0;
            int k = j;
            while (k < n && isDigit(s.charAt(k))) k++;
            if (k < n && s.charAt(k) == '$' && k > j) {
                index = Integer.parseInt(s.substring(j, k));
                j = k + 1;
            }
            int flags = 0;
            String flagChars = "";
            for (; j < n; j++) {
                char c = s.charAt(j);
                int f = switch (c) {
                    case '-' -> LEFT;
                    case '#' -> ALT;
                    case '+' -> PLUS;
                    case ' ' -> SPACE;
                    case '0' -> ZERO;
                    case ',' -> GROUP;
                    case '(' -> PAREN;
                    case '<' -> PREVIOUS;
                    default -> 0;
                };
                if (f == 0) break;
                if ((flags & f) != 0) throw new DuplicateFormatFlagsException(String.valueOf(c));
                flags |= f;
                flagChars += c;
            }
            int width = -1;
            k = j;
            while (k < n && isDigit(s.charAt(k))) k++;
            if (k > j) {
                width = Integer.parseInt(s.substring(j, k));
                j = k;
            }
            int precision = -1;
            if (j < n && s.charAt(j) == '.') {
                k = j + 1;
                while (k < n && isDigit(s.charAt(k))) k++;
                if (k == j + 1) throw new IllegalFormatPrecisionException(-1);
                precision = Integer.parseInt(s.substring(j + 1, k));
                j = k;
            }
            if (j >= n) throw new UnknownFormatConversionException("%");
            char conv = s.charAt(j);
            boolean time = false;
            if (conv == 't' || conv == 'T') {
                time = true;
                if (j + 1 >= n) throw new UnknownFormatConversionException(String.valueOf(conv));
                j++;
            }
            String spec = s.substring(start, j + 1);
            i = j + 1;
            if (conv == 'n') {
                checkNoFlags(flags, flagChars, conv, width, precision);
                a.append(System.lineSeparator());
                continue;
            }
            if (conv == '%') {
                if (precision != -1) throw new IllegalFormatPrecisionException(precision);
                if ((flags & ~LEFT) != 0) throw new IllegalFormatFlagsException(flagChars);
                if ((flags & LEFT) != 0 && width == -1) throw new MissingFormatWidthException(spec);
                justify("%", flags, width);
                continue;
            }
            if (!time && "bBhHsScCdoxXeEfgGaA".indexOf(conv) < 0) throw new UnknownFormatConversionException(String.valueOf(conv));
            if ((flags & LEFT) != 0 && width == -1) throw new MissingFormatWidthException(spec);
            if ((flags & ZERO) != 0 && width == -1) throw new MissingFormatWidthException(spec);
            if ((flags & (LEFT | ZERO)) == (LEFT | ZERO) || (flags & (PLUS | SPACE)) == (PLUS | SPACE))
                throw new IllegalFormatFlagsException(flagChars.replace("<", ""));
            Object arg;
            if ((flags & PREVIOUS) != 0) {
                if (last < 0 || last >= args.length) throw new MissingFormatArgumentException(spec);
                arg = args[last];
            } else if (index > 0) {
                if (args == null || index > args.length) throw new MissingFormatArgumentException(spec);
                last = index - 1;
                arg = args[last];
            } else {
                ordinary++;
                last = ordinary;
                if (args == null || ordinary >= args.length) throw new MissingFormatArgumentException(spec);
                arg = args[ordinary];
            }
            if (time) {
                throw new UnknownFormatConversionException(spec.substring(spec.length() - 2));
            }
            print(conv, arg, flags & ~PREVIOUS, flagChars, width, precision);
        }
    }

    private static boolean isDigit(char c) {
        return c >= '0' && c <= '9';
    }

    private static void checkNoFlags(int flags, String flagChars, char conv, int width, int precision) {
        if (precision != -1) throw new IllegalFormatPrecisionException(precision);
        if (width != -1) throw new IllegalFormatWidthException(width);
        if (flags != 0) throw new IllegalFormatFlagsException(flagChars);
    }

    private static void failMismatch(int flags, int bad, String flagChars, char c) {
        int f = flags & bad;
        if (f == 0) return;
        String names = "-#+ 0,(";
        int[] bits = {LEFT, ALT, PLUS, SPACE, ZERO, GROUP, PAREN};
        for (int i = 0; i < bits.length; i++)
            if ((f & bits[i]) != 0) throw new FormatFlagsConversionMismatchException(String.valueOf(names.charAt(i)), c);
    }

    // --- printing ---

    private void print(char conv, Object arg, int flags, String flagChars, int width, int precision) throws IOException {
        boolean upper = Character.isUpperCase(conv);
        switch (Character.toLowerCase(conv)) {
            case 'b' -> {
                failMismatch(flags, ALT | PLUS | SPACE | ZERO | GROUP | PAREN, flagChars, conv);
                String s = arg == null ? "false" : arg instanceof Boolean b ? b.toString() : "true";
                text(s, flags, width, precision, upper);
            }
            case 'h' -> {
                failMismatch(flags, ALT | PLUS | SPACE | ZERO | GROUP | PAREN, flagChars, conv);
                text(arg == null ? "null" : Integer.toHexString(arg.hashCode()), flags, width, precision, upper);
            }
            case 's' -> {
                failMismatch(flags, PLUS | SPACE | ZERO | GROUP | PAREN, flagChars, conv);
                if ((flags & ALT) != 0) throw new FormatFlagsConversionMismatchException("#", conv);
                text(String.valueOf(arg), flags, width, precision, upper);
            }
            case 'c' -> {
                failMismatch(flags, ALT | PLUS | SPACE | ZERO | GROUP | PAREN, flagChars, conv);
                if (precision != -1) throw new IllegalFormatPrecisionException(precision);
                String s;
                if (arg == null) s = "null";
                else if (arg instanceof Character ch) s = String.valueOf(ch.charValue());
                else if (arg instanceof Byte b && Character.isValidCodePoint(b)) s = new String(Character.toChars(b & 0xff));
                else if (arg instanceof Short sh && Character.isValidCodePoint(sh)) s = new String(Character.toChars(sh & 0xffff));
                else if (arg instanceof Integer in) {
                    if (!Character.isValidCodePoint(in)) throw new IllegalFormatCodePointException(in);
                    s = new String(Character.toChars(in));
                } else throw new IllegalFormatConversionException(conv, arg.getClass());
                text(s, flags, width, -1, upper);
            }
            case 'd' -> integer(conv, arg, flags, flagChars, width, precision, 10, upper);
            case 'o' -> integer(conv, arg, flags, flagChars, width, precision, 8, upper);
            case 'x' -> integer(conv, arg, flags, flagChars, width, precision, 16, upper);
            case 'e', 'f', 'g', 'a' -> floating(Character.toLowerCase(conv), conv, arg, flags, flagChars, width, precision, upper);
            default -> throw new UnknownFormatConversionException(String.valueOf(conv));
        }
    }

    private void text(String s, int flags, int width, int precision, boolean upper) throws IOException {
        if (precision != -1 && precision < s.length()) s = s.substring(0, precision);
        if (upper) s = s.toUpperCase(Locale.ROOT);
        justify(s, flags, width);
    }

    private void justify(String s, int flags, int width) throws IOException {
        int pad = width - s.length();
        if (pad <= 0) {
            a.append(s);
            return;
        }
        if ((flags & LEFT) != 0) {
            a.append(s);
            spaces(pad);
        } else {
            spaces(pad);
            a.append(s);
        }
    }

    private void spaces(int n) throws IOException {
        for (int i = 0; i < n; i++) a.append(' ');
    }

    private void integer(char conv, Object arg, int flags, String flagChars, int width, int precision, int radix,
            boolean upper) throws IOException {
        if (precision != -1) throw new IllegalFormatPrecisionException(precision);
        if (arg == null) {
            text("null", flags, width, -1, upper);
            return;
        }
        boolean neg;
        String digits;
        if (arg instanceof BigInteger bi) {
            if (radix == 10) failMismatch(flags, ALT, flagChars, conv);
            neg = bi.signum() < 0;
            digits = bi.abs().toString(radix);
        } else {
            long v;
            int bits;
            if (arg instanceof Integer x) {
                v = x;
                bits = 32;
            } else if (arg instanceof Long x) {
                v = x;
                bits = 64;
            } else if (arg instanceof Short x) {
                v = x;
                bits = 16;
            } else if (arg instanceof Byte x) {
                v = x;
                bits = 8;
            } else {
                throw new IllegalFormatConversionException(conv, arg.getClass());
            }
            if (radix == 10) {
                failMismatch(flags, ALT, flagChars, conv);
                neg = v < 0;
                digits = neg ? (v == Long.MIN_VALUE ? "9223372036854775808" : Long.toString(-v)) : Long.toString(v);
            } else {
                // two's complement for the argument's width
                failMismatch(flags, PLUS | SPACE | PAREN | GROUP, flagChars, conv);
                neg = false;
                if (bits < 64 && v < 0) v += 1L << bits;
                digits = radix == 16 ? Long.toHexString(v) : Long.toOctalString(v);
            }
        }
        if ((flags & GROUP) != 0 && radix == 10) digits = group(digits);
        String prefix = "";
        if (radix != 10 && (flags & ALT) != 0) prefix = radix == 16 ? "0x" : "0";
        number(neg, prefix, digits, "", flags, width, upper);
    }

    private static String group(String digits) {
        int n = digits.length();
        if (n <= 3) return digits;
        StringBuilder sb = new StringBuilder();
        int first = n % 3 == 0 ? 3 : n % 3;
        sb.append(digits, 0, first);
        for (int i = first; i < n; i += 3) sb.append(',').append(digits, i, i + 3);
        return sb.toString();
    }

    // sign, prefix and zero padding, then justification
    private void number(boolean neg, String prefix, String body, String suffix, int flags, int width, boolean upper)
            throws IOException {
        StringBuilder sb = new StringBuilder();
        if (neg) sb.append((flags & PAREN) != 0 ? '(' : '-');
        else if ((flags & PLUS) != 0) sb.append('+');
        else if ((flags & SPACE) != 0) sb.append(' ');
        sb.append(prefix);
        String tail = body + suffix + (neg && (flags & PAREN) != 0 ? ")" : "");
        if ((flags & ZERO) != 0)
            for (int i = sb.length() + tail.length(); i < width; i++) sb.append('0');
        sb.append(tail);
        String s = sb.toString();
        if (upper) s = s.toUpperCase(Locale.ROOT);
        justify(s, flags, width);
    }

    private void floating(char kind, char conv, Object arg, int flags, String flagChars, int width, int precision,
            boolean upper) throws IOException {
        if (arg == null) {
            text("null", flags, width, -1, upper);
            return;
        }
        if (arg instanceof BigDecimal bd) {
            bigDecimal(kind, conv, bd, flags, flagChars, width, precision, upper);
            return;
        }
        double v;
        if (arg instanceof Double d) v = d;
        else if (arg instanceof Float f) v = f;
        else throw new IllegalFormatConversionException(conv, arg.getClass());
        if (kind == 'e' || kind == 'a') failMismatch(flags, GROUP, flagChars, conv);
        if (kind == 'g') failMismatch(flags, ALT, flagChars, conv);
        if (Double.isNaN(v) || Double.isInfinite(v)) {
            boolean neg = v < 0;
            String s = Double.isNaN(v) ? "NaN" : "Infinity";
            if (Double.isNaN(v)) {
                justify(upper ? "NAN" : s, flags & LEFT, width);
            } else {
                number(neg, "", upper ? "INFINITY" : s, "", flags & ~ZERO, width, upper);
            }
            return;
        }
        boolean neg = Double.compare(v, 0.0) < 0;
        double mag = Math.abs(v);
        if (kind == 'a') {
            // the precision is not applied
            String h = Double.toHexString(mag);
            number(neg, "", h, "", flags, width, upper);
            return;
        }
        String sd = jdk.internal.exs.OS.shortestDigits(mag, false);
        int colon = sd.indexOf(':');
        String digits = sd.substring(0, colon);
        int exp = Integer.parseInt(sd.substring(colon + 1));
        boolean zero = mag == 0.0;
        String body;
        if (precision == -1) precision = 6;
        switch (kind) {
            case 'f' -> body = fixed(digits, exp, precision, flags);
            case 'e' -> body = scientific(digits, exp, precision, zero, flags);
            default -> {
                int p = precision == 0 ? 1 : precision;
                if (zero) {
                    body = fixed(digits, exp, p - 1, flags);
                } else {
                    int[] e = {exp};
                    round(digits, p, e);
                    int x = e[0] - 1;
                    if (x >= -4 && x < p) body = fixed(digits, exp, p - 1 - x, flags);
                    else body = scientific(digits, exp, p - 1, false, flags & ~GROUP);
                }
            }
        }
        number(neg, "", body, "", flags, width, upper);
    }

    // 0.digits * 10^exp[0], rounded half-up to n digits (zero-padded if
    // there are fewer); a carry out of the first digit raises exp[0]
    static String round(String digits, int n, int[] exp) {
        if (n < 0) {
            exp[0] = 0;
            return "";
        }
        if (n >= digits.length()) return digits + "0".repeat(n - digits.length());
        char[] c = digits.substring(0, n).toCharArray();
        if (digits.charAt(n) >= '5') {
            int i = n - 1;
            while (i >= 0 && c[i] == '9') c[i--] = '0';
            if (i < 0) {
                exp[0]++;
                return "1" + new String(c);
            }
            c[i]++;
        }
        return new String(c);
    }

    private static String fixed(String digits, int exp, int precision, int flags) {
        int[] e = {exp};
        String d = round(digits, exp + precision, e);
        int x = e[0];
        StringBuilder sb = new StringBuilder();
        String intPart;
        if (x <= 0) intPart = "0";
        else if (d.length() >= x) intPart = d.substring(0, x);
        else intPart = d + "0".repeat(x - d.length());
        if (intPart.isEmpty()) intPart = "0";
        sb.append((flags & GROUP) != 0 ? group(intPart) : intPart);
        if (precision > 0 || (flags & ALT) != 0) sb.append('.');
        if (precision > 0) {
            StringBuilder frac = new StringBuilder();
            for (int i = x; i < 0 && frac.length() < precision; i++) frac.append('0');
            int from = Math.max(x, 0);
            if (from < d.length()) frac.append(d, from, Math.min(d.length(), from + precision - frac.length()));
            while (frac.length() < precision) frac.append('0');
            sb.append(frac);
        }
        return sb.toString();
    }

    private static String scientific(String digits, int exp, int precision, boolean zero, int flags) {
        int[] e = {exp};
        String d = zero ? "0".repeat(precision + 1) : round(digits, precision + 1, e);
        int x = zero ? 0 : e[0] - 1;
        StringBuilder sb = new StringBuilder();
        sb.append(d.charAt(0));
        if (precision > 0 || (flags & ALT) != 0) sb.append('.');
        sb.append(d, 1, precision + 1);
        sb.append('e').append(x < 0 ? '-' : '+');
        int ax = Math.abs(x);
        if (ax < 10) sb.append('0');
        sb.append(ax);
        return sb.toString();
    }

    private void bigDecimal(char kind, char conv, BigDecimal bd, int flags, String flagChars, int width, int precision,
            boolean upper) throws IOException {
        if (kind == 'a') throw new IllegalFormatConversionException(conv, bd.getClass());
        if (precision == -1) precision = 6;
        boolean neg = bd.signum() < 0;
        BigInteger unscaled = bd.unscaledValue().abs();
        String digits = unscaled.toString();
        boolean zero = unscaled.signum() == 0;
        // 0.digits * 10^exp
        int exp = digits.length() - bd.scale();
        String body;
        switch (kind) {
            case 'f' -> body = zero ? fixed("0", 1, precision, flags) : fixed(digits, exp, precision, flags);
            case 'e' -> body = scientific(digits, exp, precision, zero, flags);
            default -> {
                int p = precision == 0 ? 1 : precision;
                if (zero) {
                    body = fixed("0", 1, p - 1, flags);
                } else {
                    int[] e = {exp};
                    round(digits, p, e);
                    int x = e[0] - 1;
                    if (x >= -4 && x < p) body = fixed(digits, exp, p - 1 - x, flags);
                    else body = scientific(digits, exp, p - 1, false, flags & ~GROUP);
                }
            }
        }
        number(neg, "", body, "", flags, width, upper);
    }

    public enum BigDecimalLayoutForm {
        SCIENTIFIC,
        DECIMAL_FLOAT
    }
}
