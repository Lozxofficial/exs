package java.math;

// unscaledValue * 10^-scale, on BigInteger.
public class BigDecimal extends Number implements Comparable<BigDecimal> {
    private final BigInteger intVal;
    private final int scale;

    public static final BigDecimal ZERO = new BigDecimal(BigInteger.ZERO, 0);
    public static final BigDecimal ONE = new BigDecimal(BigInteger.ONE, 0);
    public static final BigDecimal TWO = new BigDecimal(BigInteger.TWO, 0);
    public static final BigDecimal TEN = new BigDecimal(BigInteger.TEN, 0);

    public static final int ROUND_UP = 0;
    public static final int ROUND_DOWN = 1;
    public static final int ROUND_CEILING = 2;
    public static final int ROUND_FLOOR = 3;
    public static final int ROUND_HALF_UP = 4;
    public static final int ROUND_HALF_DOWN = 5;
    public static final int ROUND_HALF_EVEN = 6;
    public static final int ROUND_UNNECESSARY = 7;

    public BigDecimal(BigInteger unscaledVal, int scale) {
        this.intVal = unscaledVal;
        this.scale = scale;
    }

    public BigDecimal(BigInteger val) {
        this(val, 0);
    }

    public BigDecimal(BigInteger unscaledVal, int scale, MathContext mc) {
        BigDecimal r = new BigDecimal(unscaledVal, scale).round(mc);
        intVal = r.intVal;
        this.scale = r.scale;
    }

    public BigDecimal(int val) {
        this(BigInteger.valueOf(val), 0);
    }

    public BigDecimal(long val) {
        this(BigInteger.valueOf(val), 0);
    }

    public BigDecimal(char[] in) {
        this(new String(in));
    }

    public BigDecimal(char[] in, int offset, int len) {
        this(new String(in, offset, len));
    }

    public BigDecimal(String val, MathContext mc) {
        BigDecimal r = new BigDecimal(val).round(mc);
        intVal = r.intVal;
        scale = r.scale;
    }

    public BigDecimal(String val) {
        int len = val.length();
        int i = 0;
        StringBuilder digits = new StringBuilder();
        boolean neg = false;
        if (len > 0 && (val.charAt(0) == '-' || val.charAt(0) == '+')) {
            neg = val.charAt(0) == '-';
            i = 1;
        }
        int fraction = 0;
        boolean dot = false, any = false;
        long exp = 0;
        for (; i < len; i++) {
            char c = val.charAt(i);
            if (c >= '0' && c <= '9') {
                digits.append(c);
                any = true;
                if (dot) fraction++;
            } else if (c == '.' && !dot) {
                dot = true;
            } else if (c == 'e' || c == 'E') {
                String e = val.substring(i + 1);
                if (e.isEmpty() || !any) throw bad(val);
                try {
                    exp = Long.parseLong(e.charAt(0) == '+' ? e.substring(1) : e);
                } catch (NumberFormatException ex) {
                    throw bad(val);
                }
                break;
            } else {
                throw bad(val);
            }
        }
        if (!any) throw bad(val);
        long sc = fraction - exp;
        if (sc > Integer.MAX_VALUE || sc < Integer.MIN_VALUE) throw new NumberFormatException("Scale out of range.");
        BigInteger u = new BigInteger(digits.toString());
        intVal = neg ? u.negate() : u;
        scale = (int) sc;
    }

    private static NumberFormatException bad(String val) {
        return new NumberFormatException(
                "Character " + firstBad(val) + " is neither a decimal digit number, decimal point, nor \"e\" notation exponential mark.");
    }

    private static String firstBad(String val) {
        for (int i = 0; i < val.length(); i++) {
            char c = val.charAt(i);
            if (!(c >= '0' && c <= '9') && c != '.' && c != 'e' && c != 'E' && c != '-' && c != '+') return String.valueOf(c);
        }
        return val.isEmpty() ? "" : String.valueOf(val.charAt(val.length() - 1));
    }

    // the exact value of the double
    public BigDecimal(double val) {
        if (Double.isInfinite(val) || Double.isNaN(val)) throw new NumberFormatException("Infinite or NaN");
        long bits = Double.doubleToLongBits(val);
        int sign = (bits >> 63) == 0 ? 1 : -1;
        int exponent = (int) ((bits >> 52) & 0x7ffL);
        long significand = (exponent == 0 ? (bits & ((1L << 52) - 1)) << 1 : (bits & ((1L << 52) - 1)) | (1L << 52));
        exponent -= 1075;
        if (significand == 0) {
            intVal = BigInteger.ZERO;
            scale = 0;
            return;
        }
        while ((significand & 1) == 0) {
            significand >>= 1;
            exponent++;
        }
        BigInteger u;
        int sc;
        if (exponent >= 0) {
            u = BigInteger.valueOf(significand).shiftLeft(exponent);
            sc = 0;
        } else {
            u = BigInteger.valueOf(significand).multiply(BigInteger.valueOf(5).pow(-exponent));
            sc = -exponent;
        }
        intVal = sign < 0 ? u.negate() : u;
        scale = sc;
    }

    public BigDecimal(double val, MathContext mc) {
        BigDecimal r = new BigDecimal(val).round(mc);
        intVal = r.intVal;
        scale = r.scale;
    }

    public static BigDecimal valueOf(long unscaledVal, int scale) {
        return new BigDecimal(BigInteger.valueOf(unscaledVal), scale);
    }

    public static BigDecimal valueOf(long val) {
        return new BigDecimal(BigInteger.valueOf(val), 0);
    }

    public static BigDecimal valueOf(double val) {
        return new BigDecimal(Double.toString(val));
    }

    private static BigInteger tenPow(int n) {
        return BigInteger.TEN.pow(n);
    }

    // this with its unscaled value at the given (larger) scale
    private BigInteger at(int newScale) {
        return newScale == scale ? intVal : intVal.multiply(tenPow(newScale - scale));
    }

    public BigDecimal add(BigDecimal augend) {
        int s = Math.max(scale, augend.scale);
        return new BigDecimal(at(s).add(augend.at(s)), s);
    }

    public BigDecimal add(BigDecimal augend, MathContext mc) {
        return add(augend).round(mc);
    }

    public BigDecimal subtract(BigDecimal subtrahend) {
        return add(subtrahend.negate());
    }

    public BigDecimal subtract(BigDecimal subtrahend, MathContext mc) {
        return subtract(subtrahend).round(mc);
    }

    public BigDecimal multiply(BigDecimal multiplicand) {
        return new BigDecimal(intVal.multiply(multiplicand.intVal), checkScale((long) scale + multiplicand.scale));
    }

    public BigDecimal multiply(BigDecimal multiplicand, MathContext mc) {
        return multiply(multiplicand).round(mc);
    }

    private static int checkScale(long s) {
        if (s > Integer.MAX_VALUE || s < Integer.MIN_VALUE) throw new ArithmeticException(s > 0 ? "Underflow" : "Overflow");
        return (int) s;
    }

    // n / d rounded to an integer
    private static BigInteger divideRound(BigInteger n, BigInteger d, RoundingMode rm) {
        BigInteger[] qr = n.divideAndRemainder(d);
        BigInteger q = qr[0], r = qr[1];
        if (r.signum() == 0) return q;
        int sign = n.signum() * d.signum();
        boolean up;
        int half = r.abs().shiftLeft(1).compareTo(d.abs());
        switch (rm) {
            case UNNECESSARY -> throw new ArithmeticException("Rounding necessary");
            case UP -> up = true;
            case DOWN -> up = false;
            case CEILING -> up = sign > 0;
            case FLOOR -> up = sign < 0;
            case HALF_UP -> up = half >= 0;
            case HALF_DOWN -> up = half > 0;
            default -> up = half > 0 || (half == 0 && q.testBit(0));
        }
        return up ? q.add(BigInteger.valueOf(sign)) : q;
    }

    public BigDecimal divide(BigDecimal divisor, int scale, RoundingMode roundingMode) {
        if (divisor.signum() == 0) throw new ArithmeticException(signum() == 0 ? "Division undefined" : "Division by zero");
        // this / divisor * 10^scale
        long shift = (long) scale - this.scale + divisor.scale;
        BigInteger n = intVal, d = divisor.intVal;
        if (shift >= 0) n = n.multiply(tenPow((int) shift));
        else d = d.multiply(tenPow((int) -shift));
        return new BigDecimal(divideRound(n, d, roundingMode), scale);
    }

    @Deprecated
    public BigDecimal divide(BigDecimal divisor, int scale, int roundingMode) {
        return divide(divisor, scale, RoundingMode.valueOf(roundingMode));
    }

    public BigDecimal divide(BigDecimal divisor, RoundingMode roundingMode) {
        return divide(divisor, scale, roundingMode);
    }

    @Deprecated
    public BigDecimal divide(BigDecimal divisor, int roundingMode) {
        return divide(divisor, scale, RoundingMode.valueOf(roundingMode));
    }

    // the exact quotient, at the smallest scale that holds it but no smaller
    // than this.scale - divisor.scale
    public BigDecimal divide(BigDecimal divisor) {
        if (divisor.signum() == 0) throw new ArithmeticException(signum() == 0 ? "Division undefined" : "Division by zero");
        int preferred = checkScale((long) scale - divisor.scale);
        if (signum() == 0) return new BigDecimal(BigInteger.ZERO, preferred);
        BigInteger a = intVal, b = divisor.intVal;
        BigInteger g = a.gcd(b);
        a = a.divide(g);
        b = b.divide(g);
        if (b.signum() < 0) {
            a = a.negate();
            b = b.negate();
        }
        int twos = b.getLowestSetBit();
        b = b.shiftRight(twos);
        int fives = 0;
        BigInteger five = BigInteger.valueOf(5);
        while (true) {
            BigInteger[] qr = b.divideAndRemainder(five);
            if (qr[1].signum() != 0) break;
            b = qr[0];
            fives++;
        }
        if (!b.equals(BigInteger.ONE)) throw new ArithmeticException("Non-terminating decimal expansion; no exact representable decimal result.");
        int k = Math.max(twos, fives);
        BigInteger mul = BigInteger.TWO.pow(k - twos).multiply(five.pow(k - fives));
        return new BigDecimal(a.multiply(mul), checkScale((long) preferred + k));
    }

    public BigDecimal divide(BigDecimal divisor, MathContext mc) {
        if (mc.precision == 0) return divide(divisor);
        if (divisor.signum() == 0) throw new ArithmeticException(signum() == 0 ? "Division undefined" : "Division by zero");
        int preferred = checkScale((long) scale - divisor.scale);
        if (signum() == 0) return new BigDecimal(BigInteger.ZERO, preferred);
        // enough digits: precision + 3 more than the quotient's integer part needs
        int extra = mc.precision + 3 + divisor.intVal.abs().toString().length();
        BigDecimal q = divide(divisor, checkScale((long) preferred + extra), RoundingMode.DOWN);
        // the dropped remainder decides ties: if it is not exact, nudge the last digit
        BigDecimal back = q.multiply(divisor);
        boolean exact = back.compareTo(this) == 0;
        BigInteger u = q.intVal.multiply(BigInteger.TEN);
        int sc = q.scale + 1;
        if (!exact) u = u.add(BigInteger.valueOf(q.signum() != 0 ? q.signum() : signum() * divisor.signum()));
        BigDecimal r = new BigDecimal(u, sc).round(mc);
        // trailing zeros down to the preferred scale
        return r.stripZerosTo(preferred);
    }

    private BigDecimal stripZerosTo(int preferredScale) {
        BigInteger u = intVal;
        int s = scale;
        while (s > preferredScale && u.signum() != 0) {
            BigInteger[] qr = u.divideAndRemainder(BigInteger.TEN);
            if (qr[1].signum() != 0) break;
            u = qr[0];
            s--;
        }
        return new BigDecimal(u, s);
    }

    public BigDecimal divideToIntegralValue(BigDecimal divisor) {
        BigDecimal q = divide(divisor, 0, RoundingMode.DOWN);
        int preferred = checkScale((long) scale - divisor.scale);
        return preferred >= 0 ? q.setScale(Math.max(0, preferred)) : q.stripZerosTo(preferred);
    }

    public BigDecimal remainder(BigDecimal divisor) {
        BigDecimal q = divide(divisor, 0, RoundingMode.DOWN);
        return subtract(q.multiply(divisor));
    }

    public BigDecimal[] divideAndRemainder(BigDecimal divisor) {
        BigDecimal q = divideToIntegralValue(divisor);
        return new BigDecimal[] {q, subtract(q.multiply(divisor))};
    }

    public BigDecimal sqrt(MathContext mc) {
        if (signum() < 0) throw new ArithmeticException("Attempted square root of negative BigDecimal");
        if (signum() == 0) return valueOf(0L, scale / 2);
        int prec = mc.precision == 0 ? precision() / 2 + 1 : mc.precision;
        // integer square root at a scale with enough digits
        int workScale = prec + 2 + Math.max(0, -scale) - (precision() - scale) / 2;
        workScale = Math.max(workScale, (scale + 1) / 2 + prec + 2);
        BigInteger n = at(2 * workScale);
        BigInteger s = n.sqrt();
        BigDecimal r = new BigDecimal(s, workScale);
        if (mc.precision == 0) {
            if (r.multiply(r).compareTo(this) != 0) throw new ArithmeticException("Computed square root not exact.");
            return r.stripZerosTo(scale / 2);
        }
        return r.round(mc).stripZerosTo(scale / 2);
    }

    public BigDecimal pow(int n) {
        if (n < 0 || n > 999999999) throw new ArithmeticException("Invalid operation");
        return new BigDecimal(intVal.pow(n), checkScale((long) scale * n));
    }

    public BigDecimal pow(int n, MathContext mc) {
        if (n < 0) return ONE.divide(pow(-n), mc);
        return pow(n).round(mc);
    }

    public BigDecimal abs() {
        return signum() < 0 ? negate() : this;
    }

    public BigDecimal abs(MathContext mc) {
        return abs().round(mc);
    }

    public BigDecimal negate() {
        return new BigDecimal(intVal.negate(), scale);
    }

    public BigDecimal negate(MathContext mc) {
        return negate().round(mc);
    }

    public BigDecimal plus() {
        return this;
    }

    public BigDecimal plus(MathContext mc) {
        return round(mc);
    }

    public int signum() {
        return intVal.signum();
    }

    public int scale() {
        return scale;
    }

    public int precision() {
        return intVal.signum() == 0 ? 1 : intVal.abs().toString().length();
    }

    public BigInteger unscaledValue() {
        return intVal;
    }

    public BigDecimal round(MathContext mc) {
        int p = mc.precision;
        if (p == 0) return this;
        int drop = precision() - p;
        if (drop <= 0) return this;
        BigInteger u = divideRound(intVal, tenPow(drop), mc.roundingMode);
        BigDecimal r = new BigDecimal(u, checkScale((long) scale - drop));
        // a carry can add a digit: 9.99 -> 10.0
        return r.precision() > p ? r.round(mc) : r;
    }

    public BigDecimal setScale(int newScale, RoundingMode roundingMode) {
        if (newScale == scale) return this;
        if (newScale > scale) return new BigDecimal(at(newScale), newScale);
        return new BigDecimal(divideRound(intVal, tenPow(scale - newScale), roundingMode), newScale);
    }

    @Deprecated
    public BigDecimal setScale(int newScale, int roundingMode) {
        return setScale(newScale, RoundingMode.valueOf(roundingMode));
    }

    public BigDecimal setScale(int newScale) {
        return setScale(newScale, RoundingMode.UNNECESSARY);
    }

    public BigDecimal movePointLeft(int n) {
        BigDecimal r = new BigDecimal(intVal, checkScale((long) scale + n));
        return r.scale < 0 ? r.setScale(0) : r;
    }

    public BigDecimal movePointRight(int n) {
        BigDecimal r = new BigDecimal(intVal, checkScale((long) scale - n));
        return r.scale < 0 ? r.setScale(0) : r;
    }

    public BigDecimal scaleByPowerOfTen(int n) {
        return new BigDecimal(intVal, checkScale((long) scale - n));
    }

    public BigDecimal stripTrailingZeros() {
        if (intVal.signum() == 0) return ZERO;
        return stripZerosTo(Integer.MIN_VALUE);
    }

    public int compareTo(BigDecimal val) {
        if (signum() != val.signum()) return signum() < val.signum() ? -1 : 1;
        int s = Math.max(scale, val.scale);
        return at(s).compareTo(val.at(s));
    }

    public boolean equals(Object x) {
        return x == this || (x instanceof BigDecimal b && scale == b.scale && intVal.equals(b.intVal));
    }

    public BigDecimal min(BigDecimal val) {
        return compareTo(val) <= 0 ? this : val;
    }

    public BigDecimal max(BigDecimal val) {
        return compareTo(val) >= 0 ? this : val;
    }

    public int hashCode() {
        return 31 * intVal.hashCode() + scale;
    }

    public String toString() {
        String coeff = intVal.abs().toString();
        StringBuilder sb = new StringBuilder();
        if (signum() < 0) sb.append('-');
        long adjusted = -(long) scale + (coeff.length() - 1);
        if (scale >= 0 && adjusted >= -6) {
            plain(sb, coeff);
            return sb.toString();
        }
        sb.append(coeff.charAt(0));
        if (coeff.length() > 1) sb.append('.').append(coeff, 1, coeff.length());
        if (adjusted != 0) {
            sb.append('E');
            if (adjusted > 0) sb.append('+');
            sb.append(adjusted);
        }
        return sb.toString();
    }

    public String toEngineeringString() {
        return toString();
    }

    private void plain(StringBuilder sb, String coeff) {
        if (scale <= 0) {
            sb.append(coeff);
            if (intVal.signum() != 0) sb.append("0".repeat(-scale));
        } else if (coeff.length() > scale) {
            sb.append(coeff, 0, coeff.length() - scale).append('.').append(coeff, coeff.length() - scale, coeff.length());
        } else {
            sb.append("0.").append("0".repeat(scale - coeff.length())).append(coeff);
        }
    }

    public String toPlainString() {
        StringBuilder sb = new StringBuilder();
        if (signum() < 0) sb.append('-');
        String coeff = intVal.abs().toString();
        if (scale < 0 && intVal.signum() == 0) {
            sb.append('0');
            return sb.toString();
        }
        plain(sb, coeff);
        return sb.toString();
    }

    public BigInteger toBigInteger() {
        return setScale(0, RoundingMode.DOWN).intVal;
    }

    public BigInteger toBigIntegerExact() {
        return setScale(0, RoundingMode.UNNECESSARY).intVal;
    }

    public long longValue() {
        return toBigInteger().longValue();
    }

    public long longValueExact() {
        return toBigIntegerExact().longValueExact();
    }

    public int intValue() {
        return toBigInteger().intValue();
    }

    public int intValueExact() {
        return toBigIntegerExact().intValueExact();
    }

    public float floatValue() {
        return Float.parseFloat(toString());
    }

    public double doubleValue() {
        return Double.parseDouble(toString());
    }

    public BigDecimal ulp() {
        return new BigDecimal(BigInteger.ONE, scale);
    }
}
