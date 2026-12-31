// Composite formatting ("{0,5:F2}") and standard/custom numeric formats.
package System;

import java.math.BigDecimal;
import java.math.BigInteger;
import java.math.RoundingMode;

public final class Format {
    private Format() {}

    public static String Align(String s, int align) {
        if (align == 0 || java.lang.Math.abs(align) <= s.length()) return s;
        StringBuilder sb = new StringBuilder();
        int pad = java.lang.Math.abs(align) - s.length();
        if (align < 0) sb.append(s);
        for (int i = 0; i < pad; i++) sb.append(' ');
        if (align > 0) sb.append(s);
        return sb.toString();
    }

    // string.Format / Console.WriteLine(format, args)
    public static String Composite(String fmt, Object[] args) {
        if (fmt == null) throw new ArgumentNullException("format");
        if (args == null) args = new Object[] {null};
        StringBuilder sb = new StringBuilder();
        int n = fmt.length();
        for (int i = 0; i < n; i++) {
            char c = fmt.charAt(i);
            if (c == '{') {
                if (i + 1 < n && fmt.charAt(i + 1) == '{') {
                    sb.append('{');
                    i++;
                    continue;
                }
                int j = i + 1;
                int idx = 0;
                boolean digits = false;
                while (j < n && Character.isDigit(fmt.charAt(j))) {
                    idx = idx * 10 + fmt.charAt(j) - '0';
                    j++;
                    digits = true;
                }
                while (j < n && fmt.charAt(j) == ' ') j++;
                if (!digits) throw new FormatException("Input string was not in a correct format.");
                int align = 0;
                if (j < n && fmt.charAt(j) == ',') {
                    j++;
                    while (j < n && fmt.charAt(j) == ' ') j++;
                    boolean neg = false;
                    if (j < n && fmt.charAt(j) == '-') {
                        neg = true;
                        j++;
                    }
                    while (j < n && Character.isDigit(fmt.charAt(j))) {
                        align = align * 10 + fmt.charAt(j) - '0';
                        j++;
                    }
                    if (neg) align = -align;
                    while (j < n && fmt.charAt(j) == ' ') j++;
                }
                String spec = null;
                if (j < n && fmt.charAt(j) == ':') {
                    int k = j + 1;
                    StringBuilder sp = new StringBuilder();
                    while (k < n && fmt.charAt(k) != '}') {
                        sp.append(fmt.charAt(k));
                        k++;
                    }
                    spec = sp.toString();
                    j = k;
                }
                if (j >= n || fmt.charAt(j) != '}') throw new FormatException("Input string was not in a correct format.");
                if (idx >= args.length)
                    throw new FormatException("Index (zero based) must be greater than or equal to zero and less than the size of the argument list.");
                sb.append(Align(FormatOne(args[idx], spec), align));
                i = j;
                continue;
            }
            if (c == '}') {
                if (i + 1 < n && fmt.charAt(i + 1) == '}') i++;
                else throw new FormatException("Input string was not in a correct format.");
            }
            sb.append(c);
        }
        return sb.toString();
    }

    public static String FormatOne(Object v, String spec) {
        if (v == null) return "";
        if (spec == null || spec.isEmpty()) return Rt.Str(v);
        if (v instanceof IFormattable) return ((IFormattable) v).ToString(spec, null);
        if (v instanceof Number) return Number((Number) v, spec);
        if (v instanceof Character && spec.length() > 0) return Rt.Str(v);
        return Rt.Str(v);
    }

    static boolean isIntegral(Number n) {
        return n instanceof Integer || n instanceof Long || n instanceof Short || n instanceof Byte;
    }

    public static String Number(Number n, String spec) {
        char f = spec.charAt(0);
        int prec = -1;
        boolean standard = Character.isLetter(f);
        if (standard && spec.length() > 1) {
            try {
                prec = Integer.parseInt(spec.substring(1));
            } catch (NumberFormatException e) {
                standard = false;
            }
        }
        if (!standard) return Custom(n, spec);
        boolean integral = isIntegral(n);
        double d = n.doubleValue();
        switch (Character.toUpperCase(f)) {
        case 'D': {
            if (!integral) throw new FormatException("Format specifier was invalid.");
            long v = n.longValue();
            String s = Long.toString(java.lang.Math.abs(v));
            if (v == Long.MIN_VALUE) s = "9223372036854775808";
            StringBuilder sb = new StringBuilder();
            if (v < 0) sb.append('-');
            for (int i = s.length(); i < prec; i++) sb.append('0');
            return sb.append(s).toString();
        }
        case 'X': {
            if (!integral) throw new FormatException("Format specifier was invalid.");
            String s = n instanceof Long ? Long.toHexString(n.longValue()) : Integer.toHexString(n.intValue());
            if (n instanceof Short) s = Integer.toHexString(n.intValue() & 0xFFFF);
            if (n instanceof Byte) s = Integer.toHexString(n.intValue() & 0xFF);
            if (f == 'X') s = s.toUpperCase();
            StringBuilder sb = new StringBuilder();
            for (int i = s.length(); i < prec; i++) sb.append('0');
            return sb.append(s).toString();
        }
        case 'B': {
            String s = Long.toBinaryString(n.longValue());
            if (n instanceof Integer) s = Integer.toBinaryString(n.intValue());
            StringBuilder sb = new StringBuilder();
            for (int i = s.length(); i < prec; i++) sb.append('0');
            return sb.append(s).toString();
        }
        case 'F':
            return Fixed(n, prec < 0 ? 2 : prec, false);
        case 'N':
            return Fixed(n, prec < 0 ? 2 : prec, true);
        case 'C': {
            String s = Fixed(n, prec < 0 ? 2 : prec, true);
            return s.startsWith("-") ? "-$" + s.substring(1) : "$" + s;
        }
        case 'P': {
            BigDecimal b = exact(n).multiply(BigDecimal.valueOf(100));
            String s = Fixed(b, prec < 0 ? 2 : prec, true);
            return s + "%";
        }
        case 'E': {
            return Exp(d, prec < 0 ? 6 : prec, f == 'e', 3);
        }
        case 'G': {
            if (prec <= 0) return Rt.Str(n);
            if (integral) {
                String s = Long.toString(n.longValue());
                if (s.replace("-", "").length() <= prec) return s;
            }
            BigDecimal b = exact(n).round(new java.math.MathContext(prec, RoundingMode.HALF_EVEN));
            double r = b.doubleValue();
            int exp = r == 0 ? 0 : (int) java.lang.Math.floor(java.lang.Math.log10(java.lang.Math.abs(r)));
            if (exp >= prec || exp < -5) {
                String m = b.unscaledValue().abs().toString();
                while (m.length() > 1 && m.endsWith("0")) m = m.substring(0, m.length() - 1);
                StringBuilder sb = new StringBuilder();
                if (r < 0) sb.append('-');
                sb.append(m.charAt(0));
                if (m.length() > 1) sb.append('.').append(m.substring(1));
                sb.append(f == 'g' ? 'e' : 'E').append(exp < 0 ? '-' : '+');
                if (java.lang.Math.abs(exp) < 10) sb.append('0');
                sb.append(java.lang.Math.abs(exp));
                return sb.toString();
            }
            String s = b.stripTrailingZeros().toPlainString();
            if (s.equals("-0")) s = "0";
            return s;
        }
        case 'R':
            return Rt.Str(n);
        }
        throw new FormatException("Format specifier was invalid.");
    }

    static BigDecimal exact(Number n) {
        if (n instanceof BigDecimal) return (BigDecimal) n;
        if (isIntegral(n)) return BigDecimal.valueOf(n.longValue());
        if (n instanceof java.lang.Float) return new BigDecimal(Rt.Str(n.floatValue()).replace("E+", "E"));
        return new BigDecimal(n.doubleValue());
    }

    static String Fixed(Number n, int prec, boolean group) {
        double d = n.doubleValue();
        if (!isIntegral(n) && !(n instanceof BigDecimal)) {
            if (java.lang.Double.isNaN(d)) return "NaN";
            if (java.lang.Double.isInfinite(d)) return d > 0 ? "\u221E" : "-\u221E";
        }
        BigDecimal b = exact(n).setScale(prec, RoundingMode.HALF_UP);
        String s = b.toPlainString();
        boolean neg = s.startsWith("-");
        if (neg) s = s.substring(1);
        if (group) {
            int dot = s.indexOf('.');
            String ip = dot >= 0 ? s.substring(0, dot) : s;
            String fp = dot >= 0 ? s.substring(dot) : "";
            StringBuilder g = new StringBuilder();
            for (int i = 0; i < ip.length(); i++) {
                if (i > 0 && (ip.length() - i) % 3 == 0) g.append(',');
                g.append(ip.charAt(i));
            }
            s = g + fp;
        }
        if (neg && b.signum() != 0) s = "-" + s;
        return s;
    }

    static String Exp(double d, int prec, boolean lower, int expDigits) {
        if (d == 0) {
            StringBuilder sb = new StringBuilder("0");
            if (prec > 0) {
                sb.append('.');
                for (int i = 0; i < prec; i++) sb.append('0');
            }
            sb.append(lower ? "e+" : "E+");
            for (int i = 0; i < expDigits; i++) sb.append('0');
            return sb.toString();
        }
        BigDecimal b = new BigDecimal(d).round(new java.math.MathContext(prec + 1, RoundingMode.HALF_UP));
        String m = b.unscaledValue().abs().toString();
        int exp = m.length() - 1 - b.scale();
        while (m.length() < prec + 1) m = m + "0";
        StringBuilder sb = new StringBuilder();
        if (d < 0) sb.append('-');
        sb.append(m.charAt(0));
        if (prec > 0) sb.append('.').append(m, 1, prec + 1);
        sb.append(lower ? 'e' : 'E').append(exp < 0 ? '-' : '+');
        String es = Integer.toString(java.lang.Math.abs(exp));
        for (int i = es.length(); i < expDigits; i++) sb.append('0');
        sb.append(es);
        return sb.toString();
    }

    // custom formats: 0 # . , % and literals
    static String Custom(Number n, String spec) {
        // sections: positive;negative;zero
        String[] sections = spec.split(";", -1);
        double d = n.doubleValue();
        String sec = sections[0];
        boolean negSection = false;
        if (d < 0 && sections.length > 1 && !sections[1].isEmpty()) {
            sec = sections[1];
            negSection = true;
        } else if (d == 0 && sections.length > 2 && !sections[2].isEmpty()) sec = sections[2];
        BigDecimal v = exact(n);
        if (negSection) v = v.abs();
        // percent
        if (sec.indexOf('%') >= 0) v = v.multiply(BigDecimal.valueOf(100));
        // count digits
        int dot = -1;
        for (int i = 0; i < sec.length(); i++) {
            char c = sec.charAt(i);
            if (c == '\\') {
                i++;
                continue;
            }
            if (c == '\'' || c == '"') {
                int e = sec.indexOf(c, i + 1);
                i = e < 0 ? sec.length() : e;
                continue;
            }
            if (c == '.') {
                dot = i;
                break;
            }
        }
        String ipat = dot >= 0 ? sec.substring(0, dot) : sec;
        String fpat = dot >= 0 ? sec.substring(dot + 1) : "";
        // trailing commas scale by 1000
        int scale = 0;
        String ip = ipat;
        while (ip.endsWith(",")) {
            scale++;
            ip = ip.substring(0, ip.length() - 1);
        }
        for (int i = 0; i < scale; i++) v = v.divide(BigDecimal.valueOf(1000));
        boolean group = ip.indexOf(',') >= 0;
        int minInt = 0, maxFrac = 0, minFrac = 0;
        for (char c : ip.toCharArray())
            if (c == '0') minInt++;
        for (char c : fpat.toCharArray()) {
            if (c == '0') {
                maxFrac++;
                minFrac = maxFrac;
            } else if (c == '#') maxFrac++;
        }
        BigDecimal r = v.setScale(maxFrac, RoundingMode.HALF_UP);
        boolean neg = r.signum() < 0;
        String plain = r.abs().toPlainString();
        int pd = plain.indexOf('.');
        String idig = pd >= 0 ? plain.substring(0, pd) : plain;
        String fdig = pd >= 0 ? plain.substring(pd + 1) : "";
        while (fdig.length() > minFrac && fdig.endsWith("0")) fdig = fdig.substring(0, fdig.length() - 1);
        if (idig.equals("0") && minInt == 0) idig = "";
        while (idig.length() < minInt) idig = "0" + idig;
        if (group && idig.length() > 3) {
            StringBuilder g = new StringBuilder();
            for (int i = 0; i < idig.length(); i++) {
                if (i > 0 && (idig.length() - i) % 3 == 0) g.append(',');
                g.append(idig.charAt(i));
            }
            idig = g.toString();
        }
        // place the integer digits at the first digit placeholder of ip
        StringBuilder out = new StringBuilder();
        if (neg && !negSection) out.append('-');
        boolean placed = false;
        for (int i = 0; i < ip.length(); i++) {
            char c = ip.charAt(i);
            if (c == '0' || c == '#' || c == ',') {
                if (!placed) {
                    out.append(idig);
                    placed = true;
                }
                continue;
            }
            if (c == '\\' && i + 1 < ip.length()) {
                out.append(ip.charAt(++i));
                continue;
            }
            if (c == '\'' || c == '"') {
                int e = ip.indexOf(c, i + 1);
                if (e < 0) e = ip.length();
                out.append(ip, i + 1, e);
                i = e;
                continue;
            }
            out.append(c);
        }
        if (!placed) out.append(idig);
        if (!fdig.isEmpty()) {
            out.append('.');
            int k = 0;
            boolean placedF = false;
            for (int i = 0; i < fpat.length(); i++) {
                char c = fpat.charAt(i);
                if (c == '0' || c == '#') {
                    if (!placedF) {
                        out.append(fdig);
                        placedF = true;
                    }
                    k++;
                    continue;
                }
                if (c == '\'' || c == '"') {
                    int e = fpat.indexOf(c, i + 1);
                    if (e < 0) e = fpat.length();
                    out.append(fpat, i + 1, e);
                    i = e;
                    continue;
                }
                out.append(c);
            }
            if (!placedF) out.append(fdig);
        } else {
            // literals after the digits in the fraction pattern (e.g. "0.##%")
            for (int i = 0; i < fpat.length(); i++) {
                char c = fpat.charAt(i);
                if (c != '0' && c != '#') out.append(c);
            }
        }
        String s = out.toString();
        if (s.isEmpty() || s.equals("-")) s = "0";
        return s;
    }
}
