import java.math.*;
import java.util.*;
import java.util.regex.*;

// Formatter, regex, Scanner, BigInteger and BigDecimal.
public class Text {
    public static void main(String[] args) {
        double[] ds = {0, -0.0, 1, -1.5, 3.14159265358979, 2.5, 0.125, 1e-7, 123456.789, 1e100, 0.005, 0.015, 1.005, 9.995, Double.NaN, Double.POSITIVE_INFINITY, Double.MAX_VALUE, 5e-324};
        for (double d : ds)
            System.out.println(String.format("%f|%.2f|%10.3f|%-10.1f|%e|%.3E|%g|%.0f|%+.1f|%(.2f|%a", d, d, d, d, d, d, d, d, d, d, d));
        System.out.println(String.format("%,.2f %,d %08.3f %s %S %c %b %B %h %%", 1234567.891, -9876543210L, -3.5, null, "up", 'x', null, true, "hi"));
        System.out.println(String.format("%5s|%-5s|%.2s|%3$s %1$s|%<s|%x|%X|%#x|%#o|%010d|%-8d|% d|%+d", "ab", "cd", "efgh", 255, 255, 255, 8, -42, 7, 42, 42));
        System.out.println(String.format("%d %d %d %d %s %s", (byte) -1, (short) 300, Long.MAX_VALUE, new BigInteger("123456789012345678901234567890"), List.of(1), new int[0].length));
        System.out.println(String.format("%x %x %o %c %.3f %10.2e %s", (byte) -1, -1L, -8, 0x1F600, 1.0f / 3, 12345.6789f, 1.0f / 3));
        System.out.println(String.format("%.3f %.10f %.15f %.1f %.1f %.1f %.2f", 0.1, 0.1, 0.1, 0.25, 0.35, 0.45, 2.675));
        System.out.println(String.format("%.20f %.17g %g %g %g %.3g", 1.1, 2.0 / 3, 0.0001, 123456789.0, 1e-5, 99.99));
        System.out.println(String.format("%s %10.4s| %b %o", new BigDecimal("1.50"), "abcdefg", "x", 0));
        try {
            String.format("%d", "s");
        } catch (IllegalFormatConversionException e) {
            System.out.println(e.getMessage());
        }
        try {
            String.format("%q", 1);
        } catch (UnknownFormatConversionException e) {
            System.out.println(e.getMessage());
        }
        try {
            String.format("%s %s", 1);
        } catch (MissingFormatArgumentException e) {
            System.out.println(e.getMessage());
        }
        // regex
        Pattern p = Pattern.compile("(?<user>[\\w.]+)@(?<host>[\\w-]+(\\.[\\w-]+)+)");
        Matcher m = p.matcher("mail ann.lee@example.com, bob@mail.co.uk and bad@x");
        while (m.find()) System.out.println(m.group() + " user=" + m.group("user") + " host=" + m.group(2) + " last=" + m.group(3) + " at " + m.start() + "-" + m.end());
        System.out.println("2024-01-15".matches("\\d{4}-\\d{2}-\\d{2}") + " " + "aaa".matches("a{2}") + " " + Pattern.matches("(ab)*c", "ababc"));
        System.out.println("one  two\tthree".split("\\s+").length + " " + Arrays.toString("a:b::c".split(":", -1)) + " " + Arrays.toString("a:b::c".split(":", 2)) + " " + Arrays.toString("".split(",")));
        System.out.println("Hello World".replaceAll("(\\w)(\\w*)", "$2$1ay") + " " + "x1y22z333".replaceAll("[0-9]+", "#") + " " + "aaa".replaceFirst("a", "b") + " " + "tab\there".replaceAll("\\t", "\\\\t"));
        System.out.println(Pattern.compile("^(\\w+)$", Pattern.MULTILINE).matcher("one\ntwo\nthree").results().map(MatchResult::group).toList());
        System.out.println(Pattern.compile("hello", Pattern.CASE_INSENSITIVE).matcher("HeLLo").matches() + " " + Pattern.compile("a.c", Pattern.DOTALL).matcher("a\nc").matches() + " " + "a.c".matches("a.c") + " " + Pattern.quote("1+1") + " " + "1+1=2".matches(Pattern.quote("1+1") + "=2"));
        System.out.println("<b>bold</b><i>it</i>".replaceAll("<(\\w)>(.*?)</\\1>", "[$1:$2]") + " " + "aaa bbb".replaceAll("(?=b)", "^") + " " + "price: $100".replaceAll("\\$(\\d+)", "\\$$1.00") + " " + "foobar".replaceAll("(?<=foo)bar", "BAR"));
        System.out.println("x".repeat(3).matches("(x+)+") + " " + "abcabc".matches("(abc)\\1") + " " + "AbC".matches("(?i)abc") + " " + "café".matches("\\p{L}+") + " " + "ABC def".replaceAll("\\p{Upper}", "_") + " " + "a1 b2".replaceAll("[^\\p{Alpha}]", ""));
        Matcher mm = Pattern.compile("(\\d+)").matcher("a1b22c333");
        StringBuilder sb = new StringBuilder();
        while (mm.find()) mm.appendReplacement(sb, String.valueOf(Integer.parseInt(mm.group(1)) * 2));
        mm.appendTail(sb);
        System.out.println(sb + " " + Pattern.compile("\\d").matcher("a1b2").replaceAll(r -> "<" + r.group() + ">") + " " + Pattern.compile(",").splitAsStream("a,b,c").toList() + " " + mm.reset().lookingAt());
        System.out.println("aaa".replaceAll("a*", "X") + " " + "abc".replaceAll("", "-") + " " + "a+b".split("\\+").length + " " + "2+3*4".split("(?<=[-+*/])|(?=[-+*/])").length + " " + "word".matches("[a-z&&[^aeiou]]+") + " " + "été".length());
        try {
            Pattern.compile("(unclosed");
        } catch (PatternSyntaxException e) {
            System.out.println("PSE " + e.getDescription() + " at " + e.getIndex());
        }
        // Scanner
        Scanner sc = new Scanner("3 4.5 hello\nsecond line here\n42 true 0x1F\n-7,8,9");
        System.out.println(sc.nextInt() + " " + sc.nextDouble() + " " + sc.next() + " [" + sc.nextLine() + "] [" + sc.nextLine() + "] " + sc.hasNextInt() + " " + sc.nextInt() + " " + sc.nextBoolean() + " " + sc.hasNextInt() + " " + sc.next());
        sc.useDelimiter("[,\\s]+");
        int tot = 0;
        while (sc.hasNextInt()) tot += sc.nextInt();
        System.out.println(tot + " " + sc.hasNext());
        Scanner lines = new Scanner("a b\n\nc\n");
        while (lines.hasNextLine()) System.out.print("[" + lines.nextLine() + "]");
        System.out.println();
        try {
            new Scanner("abc").nextInt();
        } catch (InputMismatchException e) {
            System.out.println("IME " + e.getMessage());
        }
        // BigInteger
        BigInteger f = BigInteger.ONE;
        for (int i = 2; i <= 50; i++) f = f.multiply(BigInteger.valueOf(i));
        System.out.println(f + " " + f.bitLength() + " " + f.mod(BigInteger.valueOf(1_000_000_007)) + " " + f.toString(16) + " " + f.sqrt());
        BigInteger a = new BigInteger("-123456789012345678901234567890"), b = new BigInteger("987654321987654321");
        System.out.println(a.add(b) + " " + a.subtract(b) + " " + a.multiply(b) + " " + a.divide(b) + " " + a.remainder(b) + " " + a.mod(b) + " " + Arrays.toString(a.divideAndRemainder(b)));
        System.out.println(a.gcd(b) + " " + b.pow(5) + " " + BigInteger.TWO.modPow(BigInteger.valueOf(1000), b) + " " + BigInteger.valueOf(17).modInverse(BigInteger.valueOf(3120)) + " " + a.negate().shiftRight(7) + " " + a.shiftLeft(13) + " " + a.shiftRight(5));
        System.out.println(a.and(b) + " " + a.or(b) + " " + a.xor(b) + " " + a.not() + " " + a.andNot(b) + " " + a.testBit(3) + " " + b.bitCount() + " " + a.signum() + " " + a.abs().compareTo(b) + " " + a.longValue() + " " + b.intValue() + " " + a.doubleValue());
        System.out.println(BigInteger.valueOf(97).isProbablePrime(20) + " " + new BigInteger("1000000000000000000000000000057").isProbablePrime(30) + " " + BigInteger.valueOf(1000).nextProbablePrime() + " " + new BigInteger("ff", 16) + " " + Arrays.toString(BigInteger.valueOf(-129).toByteArray()) + " " + new BigInteger(new byte[]{1, 0, 0}) + " " + BigInteger.TEN.equals(BigInteger.valueOf(10)) + " " + BigInteger.valueOf(Long.MIN_VALUE).negate());
        // BigDecimal
        BigDecimal x = new BigDecimal("123.4500"), y = new BigDecimal("7.2");
        System.out.println(x.add(y) + " " + x.subtract(y) + " " + x.multiply(y) + " " + x.divide(y, 10, RoundingMode.HALF_UP) + " " + x.divide(y, MathContext.DECIMAL64) + " " + x.stripTrailingZeros() + " " + x.scale() + " " + x.precision() + " " + x.unscaledValue());
        System.out.println(new BigDecimal("1E+5") + " " + new BigDecimal("1E+5").toPlainString() + " " + new BigDecimal("0.000001234") + " " + new BigDecimal("0.0000001234") + " " + new BigDecimal(0.1) + " " + BigDecimal.valueOf(0.1) + " " + BigDecimal.valueOf(100, -3) + " " + new BigDecimal("-0.00"));
        for (RoundingMode rm : RoundingMode.values()) {
            if (rm == RoundingMode.UNNECESSARY) continue;
            System.out.print(rm + ":");
            for (String v : new String[]{"5.5", "2.5", "1.6", "1.1", "-1.1", "-2.5", "-5.5"}) System.out.print(" " + new BigDecimal(v).setScale(0, rm));
            System.out.println();
        }
        System.out.println(new BigDecimal("10").divide(new BigDecimal("4")) + " " + new BigDecimal("2.50").compareTo(new BigDecimal("2.5")) + " " + new BigDecimal("2.50").equals(new BigDecimal("2.5")) + " " + new BigDecimal("1234.5678").round(new MathContext(3)) + " " + new BigDecimal("9.99").setScale(1, RoundingMode.HALF_EVEN) + " " + new BigDecimal("1.23E-10").doubleValue() + " " + new BigDecimal("3.7").intValue() + " " + new BigDecimal("2").sqrt(MathContext.DECIMAL32) + " " + new BigDecimal("1.5").pow(3) + " " + new BigDecimal("-7.5").remainder(new BigDecimal("2")) + " " + BigDecimal.ONE.movePointLeft(3) + " " + new BigDecimal("12.3").movePointRight(4));
        try {
            BigDecimal.ONE.divide(new BigDecimal("3"));
        } catch (ArithmeticException e) {
            System.out.println(e.getMessage());
        }
    }
}
