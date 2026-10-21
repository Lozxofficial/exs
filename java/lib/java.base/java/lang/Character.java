package java.lang;

// Character classification covers ASCII, Latin-1 and the common alphabets
// (Latin Extended, Greek, Cyrillic, Armenian, Hebrew, Arabic, CJK, Hangul) by
// ranges, rather than the whole Unicode database.
public final class Character implements java.io.Serializable, Comparable<Character> {
    public static final int MIN_RADIX = 2;
    public static final int MAX_RADIX = 36;
    public static final char MIN_VALUE = '\u0000';
    public static final char MAX_VALUE = '￿';
    public static final char MIN_HIGH_SURROGATE = '\uD800';
    public static final char MAX_HIGH_SURROGATE = '\uDBFF';
    public static final char MIN_LOW_SURROGATE = '\uDC00';
    public static final char MAX_LOW_SURROGATE = '\uDFFF';
    public static final char MIN_SURROGATE = MIN_HIGH_SURROGATE;
    public static final char MAX_SURROGATE = MAX_LOW_SURROGATE;
    public static final int MIN_SUPPLEMENTARY_CODE_POINT = 0x010000;
    public static final int MIN_CODE_POINT = 0x000000;
    public static final int MAX_CODE_POINT = 0X10FFFF;
    public static final int SIZE = 16;
    public static final int BYTES = 2;
    @SuppressWarnings("unchecked")
    public static final Class<Character> TYPE = (Class<Character>) Class.getPrimitiveClass("char");

    public static final byte UNASSIGNED = 0, UPPERCASE_LETTER = 1, LOWERCASE_LETTER = 2, TITLECASE_LETTER = 3,
            MODIFIER_LETTER = 4, OTHER_LETTER = 5, NON_SPACING_MARK = 6, ENCLOSING_MARK = 7, COMBINING_SPACING_MARK = 8,
            DECIMAL_DIGIT_NUMBER = 9, LETTER_NUMBER = 10, OTHER_NUMBER = 11, SPACE_SEPARATOR = 12, LINE_SEPARATOR = 13,
            PARAGRAPH_SEPARATOR = 14, CONTROL = 15, FORMAT = 16, PRIVATE_USE = 18, SURROGATE = 19, DASH_PUNCTUATION = 20,
            START_PUNCTUATION = 21, END_PUNCTUATION = 22, CONNECTOR_PUNCTUATION = 23, OTHER_PUNCTUATION = 24,
            MATH_SYMBOL = 25, CURRENCY_SYMBOL = 26, MODIFIER_SYMBOL = 27, OTHER_SYMBOL = 28,
            INITIAL_QUOTE_PUNCTUATION = 29, FINAL_QUOTE_PUNCTUATION = 30;

    // the general category of U+0000 to U+00FF, as '0' + the category number
    private static final String LATIN1_TYPES = "????????????????????????????????<HHHJHHHEFHIHDHH9999999999HHIIIHH11111111111111111111111111EHFKGK22222222222222222222222222EIFI?????????????????????????????????<HJJJJLHKL5MI@LKLI;;K2HHK;5N;;;H11111111111111111111111I1111111222222222222222222222222I22222222";

    private final char value;
    private static final Character[] cache = new Character[128];

    @Deprecated
    public Character(char value) {
        this.value = value;
    }

    public static Character valueOf(char c) {
        if (c < 128) {
            Character ch = cache[c];
            if (ch == null) cache[c] = ch = new Character(c);
            return ch;
        }
        return new Character(c);
    }

    public char charValue() {
        return value;
    }

    public int hashCode() {
        return value;
    }

    public static int hashCode(char value) {
        return value;
    }

    public boolean equals(Object obj) {
        return obj instanceof Character c && value == c.value;
    }

    public String toString() {
        return String.valueOf(value);
    }

    public static String toString(char c) {
        return String.valueOf(c);
    }

    public static String toString(int codePoint) {
        return new String(toChars(codePoint));
    }

    public int compareTo(Character anotherCharacter) {
        return compare(value, anotherCharacter.value);
    }

    public static int compare(char x, char y) {
        return x - y;
    }

    // --- code points and surrogates ---

    public static boolean isValidCodePoint(int codePoint) {
        return codePoint >= 0 && codePoint <= MAX_CODE_POINT;
    }

    public static boolean isBmpCodePoint(int codePoint) {
        return codePoint >>> 16 == 0;
    }

    public static boolean isSupplementaryCodePoint(int codePoint) {
        return codePoint >= MIN_SUPPLEMENTARY_CODE_POINT && codePoint <= MAX_CODE_POINT;
    }

    public static boolean isHighSurrogate(char ch) {
        return ch >= MIN_HIGH_SURROGATE && ch <= MAX_HIGH_SURROGATE;
    }

    public static boolean isLowSurrogate(char ch) {
        return ch >= MIN_LOW_SURROGATE && ch <= MAX_LOW_SURROGATE;
    }

    public static boolean isSurrogate(char ch) {
        return ch >= MIN_SURROGATE && ch <= MAX_SURROGATE;
    }

    public static boolean isSurrogatePair(char high, char low) {
        return isHighSurrogate(high) && isLowSurrogate(low);
    }

    public static int charCount(int codePoint) {
        return codePoint >= MIN_SUPPLEMENTARY_CODE_POINT ? 2 : 1;
    }

    public static int toCodePoint(char high, char low) {
        return ((high - MIN_HIGH_SURROGATE) << 10) + (low - MIN_LOW_SURROGATE) + MIN_SUPPLEMENTARY_CODE_POINT;
    }

    public static char highSurrogate(int codePoint) {
        return (char) ((codePoint >>> 10) + (MIN_HIGH_SURROGATE - (MIN_SUPPLEMENTARY_CODE_POINT >>> 10)));
    }

    public static char lowSurrogate(int codePoint) {
        return (char) ((codePoint & 0x3ff) + MIN_LOW_SURROGATE);
    }

    public static int codePointAt(CharSequence seq, int index) {
        char c1 = seq.charAt(index);
        if (isHighSurrogate(c1) && ++index < seq.length()) {
            char c2 = seq.charAt(index);
            if (isLowSurrogate(c2)) return toCodePoint(c1, c2);
        }
        return c1;
    }

    public static int codePointAt(char[] a, int index) {
        return codePointAt(a, index, a.length);
    }

    public static int codePointAt(char[] a, int index, int limit) {
        char c1 = a[index];
        if (isHighSurrogate(c1) && ++index < limit) {
            char c2 = a[index];
            if (isLowSurrogate(c2)) return toCodePoint(c1, c2);
        }
        return c1;
    }

    public static int codePointBefore(CharSequence seq, int index) {
        char c2 = seq.charAt(--index);
        if (isLowSurrogate(c2) && index > 0) {
            char c1 = seq.charAt(--index);
            if (isHighSurrogate(c1)) return toCodePoint(c1, c2);
        }
        return c2;
    }

    public static char[] toChars(int codePoint) {
        if (isBmpCodePoint(codePoint)) return new char[] {(char) codePoint};
        if (!isValidCodePoint(codePoint))
            throw new IllegalArgumentException(String.format("Not a valid Unicode code point: 0x%X", codePoint));
        return new char[] {highSurrogate(codePoint), lowSurrogate(codePoint)};
    }

    public static int toChars(int codePoint, char[] dst, int dstIndex) {
        char[] c = toChars(codePoint);
        System.arraycopy(c, 0, dst, dstIndex, c.length);
        return c.length;
    }

    // --- classification ---

    public static boolean isLowerCase(char ch) {
        return isLowerCase((int) ch);
    }

    public static boolean isLowerCase(int ch) {
        if (ch < 128) return ch >= 'a' && ch <= 'z';
        return toUpperCase(ch) != ch || ch == 0xDF || ch == 0xAA || ch == 0xBA;
    }

    public static boolean isUpperCase(char ch) {
        return isUpperCase((int) ch);
    }

    public static boolean isUpperCase(int ch) {
        if (ch < 128) return ch >= 'A' && ch <= 'Z';
        return toLowerCase(ch) != ch;
    }

    public static boolean isTitleCase(char ch) {
        return ch == 0x01C5 || ch == 0x01C8 || ch == 0x01CB || ch == 0x01F2;
    }

    public static boolean isDigit(char ch) {
        return isDigit((int) ch);
    }

    public static boolean isDigit(int ch) {
        if (ch < 128) return ch >= '0' && ch <= '9';
        return digitValue(ch) >= 0;
    }

    // the value of a decimal digit in the common Unicode digit blocks, or -1
    private static int digitValue(int ch) {
        int[] zeros = {0x0660, 0x06F0, 0x07C0, 0x0966, 0x09E6, 0x0A66, 0x0AE6, 0x0B66, 0x0BE6, 0x0C66, 0x0CE6,
                0x0D66, 0x0E50, 0x0ED0, 0x0F20, 0x1040, 0x17E0, 0x1810, 0xFF10};
        for (int z : zeros)
            if (ch >= z && ch <= z + 9) return ch - z;
        return -1;
    }

    public static boolean isDefined(char ch) {
        return true;
    }

    public static boolean isDefined(int ch) {
        return isValidCodePoint(ch);
    }

    public static boolean isLetter(char ch) {
        return isLetter((int) ch);
    }

    public static boolean isLetter(int ch) {
        if (ch < 128) return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
        if (ch < 0x100) return ch == 0xAA || ch == 0xB5 || ch == 0xBA || (ch >= 0xC0 && ch != 0xD7 && ch != 0xF7);
        if (ch <= 0x02AF) return true; // Latin Extended, IPA
        if (ch >= 0x0370 && ch <= 0x03FF) return ch != 0x0375 && ch != 0x037E && ch != 0x0384 && ch != 0x0385 && ch != 0x0387;
        if (ch >= 0x0400 && ch <= 0x052F) return ch < 0x0482 || ch > 0x0489;
        if (ch >= 0x0531 && ch <= 0x0587) return ch < 0x0557 || ch > 0x0560;
        if (ch >= 0x05D0 && ch <= 0x05EA) return true;
        if (ch >= 0x0620 && ch <= 0x064A) return true;
        if (ch >= 0x1E00 && ch <= 0x1FFF) return true;
        if (ch >= 0x3040 && ch <= 0x30FF) return ch != 0x30FB;
        if (ch >= 0x3400 && ch <= 0x9FFF) return true;
        if (ch >= 0xAC00 && ch <= 0xD7A3) return true;
        if (ch >= 0xF900 && ch <= 0xFAFF) return true;
        if (ch >= 0xFF21 && ch <= 0xFF3A) return true;
        if (ch >= 0xFF41 && ch <= 0xFF5A) return true;
        return ch >= 0x20000 && ch <= 0x3134F;
    }

    public static boolean isLetterOrDigit(char ch) {
        return isLetter(ch) || isDigit(ch);
    }

    public static boolean isLetterOrDigit(int ch) {
        return isLetter(ch) || isDigit(ch);
    }

    public static boolean isAlphabetic(int codePoint) {
        return isLetter(codePoint);
    }

    public static boolean isIdeographic(int ch) {
        return (ch >= 0x3400 && ch <= 0x9FFF) || (ch >= 0xF900 && ch <= 0xFAFF) || (ch >= 0x20000 && ch <= 0x3134F);
    }

    public static boolean isJavaIdentifierStart(char ch) {
        return isJavaIdentifierStart((int) ch);
    }

    public static boolean isJavaIdentifierStart(int ch) {
        return isLetter(ch) || ch == '$' || ch == '_';
    }

    public static boolean isJavaIdentifierPart(char ch) {
        return isJavaIdentifierPart((int) ch);
    }

    public static boolean isJavaIdentifierPart(int ch) {
        return isLetterOrDigit(ch) || ch == '$' || ch == '_' || (ch >= 0 && ch <= 8) || (ch >= 0x0E && ch <= 0x1B)
                || (ch >= 0x7F && ch <= 0x9F);
    }

    public static boolean isUnicodeIdentifierStart(int ch) {
        return isLetter(ch);
    }

    public static boolean isUnicodeIdentifierPart(int ch) {
        return isLetterOrDigit(ch) || ch == '_';
    }

    public static boolean isSpaceChar(char ch) {
        return isSpaceChar((int) ch);
    }

    public static boolean isSpaceChar(int ch) {
        return ch == ' ' || ch == 0xA0 || ch == 0x1680 || (ch >= 0x2000 && ch <= 0x200A) || ch == 0x2028
                || ch == 0x2029 || ch == 0x202F || ch == 0x205F || ch == 0x3000;
    }

    public static boolean isWhitespace(char ch) {
        return isWhitespace((int) ch);
    }

    public static boolean isWhitespace(int ch) {
        if (ch == 0xA0 || ch == 0x2007 || ch == 0x202F) return false;
        return (ch >= 0x09 && ch <= 0x0D) || (ch >= 0x1C && ch <= 0x1F) || isSpaceChar(ch);
    }

    public static boolean isISOControl(char ch) {
        return isISOControl((int) ch);
    }

    public static boolean isISOControl(int ch) {
        return ch <= 0x9F && (ch >= 0x7F || (ch >>> 5 == 0));
    }

    public static int getType(char ch) {
        return getType((int) ch);
    }

    public static int getType(int ch) {
        if (ch >= 0 && ch < 0x100) return LATIN1_TYPES.charAt(ch) - '0';
        if (ch >= 0xD800 && ch <= 0xDFFF) return SURROGATE;
        if ((ch >= 0xE000 && ch <= 0xF8FF) || ch >= 0xF0000) return PRIVATE_USE;
        if (ch == 0x2028) return LINE_SEPARATOR;
        if (ch == 0x2029) return PARAGRAPH_SEPARATOR;
        if (ch >= 0x0300 && ch <= 0x036F) return NON_SPACING_MARK;
        if (ch >= 0x2010 && ch <= 0x2015) return DASH_PUNCTUATION;
        if (ch == 0x2018 || ch == 0x201C) return INITIAL_QUOTE_PUNCTUATION;
        if (ch == 0x2019 || ch == 0x201D) return FINAL_QUOTE_PUNCTUATION;
        if (ch >= 0x200B && ch <= 0x200F) return FORMAT;
        if (ch >= 0x20A0 && ch <= 0x20C0) return CURRENCY_SYMBOL;
        if ((ch >= 0x2190 && ch <= 0x21FF) || (ch >= 0x2200 && ch <= 0x22FF)) return MATH_SYMBOL;
        if (ch >= 0x2500 && ch <= 0x27BF) return OTHER_SYMBOL;
        if (ch >= 0x1F300 && ch <= 0x1FAFF) return OTHER_SYMBOL;
        if (isTitleCase((char) ch)) return TITLECASE_LETTER;
        if (isUpperCase(ch)) return UPPERCASE_LETTER;
        if (isLowerCase(ch)) return LOWERCASE_LETTER;
        if (isLetter(ch)) return OTHER_LETTER;
        if (isDigit(ch)) return DECIMAL_DIGIT_NUMBER;
        if (isSpaceChar(ch)) return SPACE_SEPARATOR;
        if (isISOControl(ch)) return CONTROL;
        return OTHER_PUNCTUATION;
    }

    // --- case ---

    public static char toLowerCase(char ch) {
        return (char) toLowerCase((int) ch);
    }

    public static int toLowerCase(int ch) {
        if (ch < 128) return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch;
        if ((ch >= 0xC0 && ch <= 0xDE && ch != 0xD7)) return ch + 32;
        if (ch >= 0x0100 && ch <= 0x017F) {
            if (ch == 0x0130) return 'i';
            if (ch >= 0x0139 && ch <= 0x0148 || ch >= 0x0179 && ch <= 0x017E) return (ch & 1) == 1 ? ch + 1 : ch;
            if (ch == 0x0178) return 0xFF;
            if (ch != 0x0131 && ch != 0x0138 && ch != 0x0149 && ch != 0x017F) return (ch & 1) == 0 ? ch + 1 : ch;
            return ch;
        }
        if (ch >= 0x0391 && ch <= 0x03AB && ch != 0x03A2) return ch + 32;
        if (ch >= 0x0410 && ch <= 0x042F) return ch + 32;
        if (ch >= 0x0400 && ch <= 0x040F) return ch + 80;
        if (ch >= 0x0460 && ch <= 0x04FF && ch != 0x0482 && (ch < 0x0483 || ch > 0x0489)) {
            if (ch == 0x04C0) return 0x04CF;
            if (ch >= 0x04C1 && ch <= 0x04CE) return (ch & 1) == 1 ? ch + 1 : ch;
            return (ch & 1) == 0 ? ch + 1 : ch;
        }
        if (ch >= 0x0531 && ch <= 0x0556) return ch + 48;
        if (ch >= 0x1E00 && ch <= 0x1EFF && ch != 0x1E9E) return (ch & 1) == 0 ? ch + 1 : ch;
        if (ch == 0x1E9E) return 0xDF;
        if (ch >= 0xFF21 && ch <= 0xFF3A) return ch + 32;
        return ch;
    }

    public static char toUpperCase(char ch) {
        return (char) toUpperCase((int) ch);
    }

    public static int toUpperCase(int ch) {
        if (ch < 128) return ch >= 'a' && ch <= 'z' ? ch - 32 : ch;
        if (ch >= 0xE0 && ch <= 0xFE && ch != 0xF7) return ch - 32;
        if (ch == 0xFF) return 0x0178;
        if (ch == 0xB5) return 0x039C;
        if (ch >= 0x0100 && ch <= 0x017F) {
            if (ch == 0x0131) return 'I';
            if (ch == 0x017F) return 'S';
            if (ch >= 0x0139 && ch <= 0x0148 || ch >= 0x0179 && ch <= 0x017E) return (ch & 1) == 0 ? ch - 1 : ch;
            if (ch != 0x0130 && ch != 0x0138 && ch != 0x0149 && ch != 0x0178) return (ch & 1) == 1 ? ch - 1 : ch;
            return ch;
        }
        if (ch >= 0x03B1 && ch <= 0x03CB && ch != 0x03C2) return ch - 32;
        if (ch == 0x03C2) return 0x03A3;
        if (ch >= 0x0430 && ch <= 0x044F) return ch - 32;
        if (ch >= 0x0450 && ch <= 0x045F) return ch - 80;
        if (ch >= 0x0460 && ch <= 0x04FF && ch != 0x0482 && (ch < 0x0483 || ch > 0x0489)) {
            if (ch == 0x04CF) return 0x04C0;
            if (ch >= 0x04C1 && ch <= 0x04CE) return (ch & 1) == 0 ? ch - 1 : ch;
            return (ch & 1) == 1 ? ch - 1 : ch;
        }
        if (ch >= 0x0561 && ch <= 0x0586) return ch - 48;
        if (ch >= 0x1E00 && ch <= 0x1EFF && ch != 0x1E9E && ch < 0x1E96 || ch >= 0x1EA0 && ch <= 0x1EFF)
            return (ch & 1) == 1 ? ch - 1 : ch;
        if (ch >= 0xFF41 && ch <= 0xFF5A) return ch - 32;
        return ch;
    }

    public static char toTitleCase(char ch) {
        return toUpperCase(ch);
    }

    public static int toTitleCase(int ch) {
        return toUpperCase(ch);
    }

    // --- digits ---

    public static int digit(char ch, int radix) {
        return digit((int) ch, radix);
    }

    public static int digit(int ch, int radix) {
        if (radix < MIN_RADIX || radix > MAX_RADIX) return -1;
        int v;
        if (ch >= '0' && ch <= '9') v = ch - '0';
        else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'Z') v = ch - 'A' + 10;
        else if (ch >= 0xFF21 && ch <= 0xFF3A) v = ch - 0xFF21 + 10;
        else if (ch >= 0xFF41 && ch <= 0xFF5A) v = ch - 0xFF41 + 10;
        else v = digitValue(ch);
        return v >= 0 && v < radix ? v : -1;
    }

    public static int getNumericValue(char ch) {
        return getNumericValue((int) ch);
    }

    public static int getNumericValue(int ch) {
        int d = digit(ch, MAX_RADIX);
        return d;
    }

    public static char forDigit(int digit, int radix) {
        if (digit >= radix || digit < 0 || radix < MIN_RADIX || radix > MAX_RADIX) return '\0';
        return (char) (digit < 10 ? '0' + digit : 'a' - 10 + digit);
    }

    public static char reverseBytes(char ch) {
        return (char) (((ch & 0xFF00) >> 8) | (ch << 8));
    }

    public static String getName(int codePoint) {
        return null;
    }
}
