package java.util.regex;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.function.Predicate;
import java.util.stream.Stream;

// A backtracking matcher for Java's regular expression syntax. The pattern
// compiles to a graph of nodes, each of which matches itself and then calls
// its successor, as the JDK's does; repetitions of single characters loop
// rather than recurse.
public final class Pattern implements java.io.Serializable {
    public static final int UNIX_LINES = 0x01;
    public static final int CASE_INSENSITIVE = 0x02;
    public static final int COMMENTS = 0x04;
    public static final int MULTILINE = 0x08;
    public static final int LITERAL = 0x10;
    public static final int DOTALL = 0x20;
    public static final int UNICODE_CASE = 0x40;
    public static final int CANON_EQ = 0x80;
    public static final int UNICODE_CHARACTER_CLASS = 0x100;

    private final String pattern;
    private final int flags;
    transient Node root;      // tries each start position
    transient Node matchRoot; // from the start position only
    transient int capturingGroupCount; // including group 0
    transient int localCount;
    transient Map<String, Integer> namedGroups;
    transient int minLength;

    private Pattern(String p, int f) {
        if ((f & ~0x1FF) != 0) throw new IllegalArgumentException("Unknown flag 0x" + Integer.toHexString(f));
        pattern = p;
        flags = f;
        new Parser(this, p, f).compile();
    }

    public static Pattern compile(String regex) {
        return new Pattern(regex, 0);
    }

    public static Pattern compile(String regex, int flags) {
        return new Pattern(regex, flags);
    }

    public String pattern() {
        return pattern;
    }

    public String toString() {
        return pattern;
    }

    public int flags() {
        return flags;
    }

    public Matcher matcher(CharSequence input) {
        return new Matcher(this, input);
    }

    public static boolean matches(String regex, CharSequence input) {
        return compile(regex).matcher(input).matches();
    }

    public Map<String, Integer> namedGroups() {
        return java.util.Collections.unmodifiableMap(namedGroups);
    }

    public String[] split(CharSequence input) {
        return split(input, 0);
    }

    public String[] split(CharSequence input, int limit) {
        int index = 0;
        boolean matchLimited = limit > 0;
        ArrayList<String> matchList = new ArrayList<>();
        Matcher m = matcher(input);
        while (m.find()) {
            if (!matchLimited || matchList.size() < limit - 1) {
                if (index == 0 && index == m.start() && m.start() == m.end()) continue;
                matchList.add(input.subSequence(index, m.start()).toString());
                index = m.end();
            } else if (matchList.size() == limit - 1) {
                matchList.add(input.subSequence(index, input.length()).toString());
                index = m.end();
            }
        }
        if (index == 0) return new String[] {input.toString()};
        if (!matchLimited || matchList.size() < limit) matchList.add(input.subSequence(index, input.length()).toString());
        int resultSize = matchList.size();
        if (limit == 0)
            while (resultSize > 0 && matchList.get(resultSize - 1).isEmpty()) resultSize--;
        String[] result = new String[resultSize];
        return matchList.subList(0, resultSize).toArray(result);
    }

    public String[] splitWithDelimiters(CharSequence input, int limit) {
        int index = 0;
        boolean matchLimited = limit > 0;
        ArrayList<String> matchList = new ArrayList<>();
        Matcher m = matcher(input);
        while (m.find()) {
            if (!matchLimited || matchList.size() < 2 * (limit - 1)) {
                if (index == 0 && index == m.start() && m.start() == m.end()) continue;
                matchList.add(input.subSequence(index, m.start()).toString());
                matchList.add(input.subSequence(m.start(), m.end()).toString());
                index = m.end();
            }
        }
        if (index == 0) return new String[] {input.toString()};
        matchList.add(input.subSequence(index, input.length()).toString());
        int resultSize = matchList.size();
        if (limit == 0)
            while (resultSize > 0 && matchList.get(resultSize - 1).isEmpty()) resultSize--;
        return matchList.subList(0, resultSize).toArray(new String[0]);
    }

    public Stream<String> splitAsStream(final CharSequence input) {
        return java.util.Arrays.stream(split(input));
    }

    public Predicate<String> asPredicate() {
        return s -> matcher(s).find();
    }

    public Predicate<String> asMatchPredicate() {
        return s -> matcher(s).matches();
    }

    public static String quote(String s) {
        int slashEIndex = s.indexOf("\\E");
        if (slashEIndex == -1) return "\\Q" + s + "\\E";
        StringBuilder sb = new StringBuilder(s.length() * 2);
        sb.append("\\Q");
        int current = 0;
        while ((slashEIndex = s.indexOf("\\E", current)) != -1) {
            sb.append(s, current, slashEIndex);
            current = slashEIndex + 2;
            sb.append("\\E\\\\E\\Q");
        }
        sb.append(s, current, s.length());
        sb.append("\\E");
        return sb.toString();
    }

    // ===== nodes =====

    abstract static class Node {
        Node next;

        abstract boolean match(Matcher m, int i, CharSequence s);
    }

    // the end of a match
    static final class LastNode extends Node {
        boolean match(Matcher m, int i, CharSequence s) {
            if (m.acceptMode == Matcher.ENDANCHOR && i != m.to) return false;
            m.last = i;
            m.groups[0] = m.first;
            m.groups[1] = i;
            return true;
        }
    }

    // find: each start position in turn
    static final class Start extends Node {
        int minLength;

        boolean match(Matcher m, int i, CharSequence s) {
            if (i > m.to - minLength) {
                m.hitEnd = true;
                return false;
            }
            int guard = m.to - minLength;
            for (; i <= guard; i++) {
                m.first = i;
                if (next.match(m, i, s)) {
                    m.first = i;
                    m.groups[0] = i;
                    m.groups[1] = m.last;
                    return true;
                }
            }
            m.hitEnd = true;
            return false;
        }
    }

    static final class Empty extends Node {
        boolean match(Matcher m, int i, CharSequence s) {
            return next.match(m, i, s);
        }
    }

    // one character, by a predicate
    abstract static class CharProperty extends Node {
        abstract boolean is(int ch);

        boolean match(Matcher m, int i, CharSequence s) {
            if (i < m.to) return is(s.charAt(i)) && next.match(m, i + 1, s);
            m.hitEnd = true;
            return false;
        }
    }

    static final class Single extends CharProperty {
        final int c;

        Single(int c) {
            this.c = c;
        }

        boolean is(int ch) {
            return ch == c;
        }
    }

    // case-insensitively: ASCII only, or all of Unicode
    static final class SingleI extends CharProperty {
        final int lower, upper;
        final boolean unicode;

        SingleI(int c, boolean unicode) {
            this.unicode = unicode;
            if (unicode) {
                lower = Character.toLowerCase(Character.toUpperCase(c));
                upper = Character.toUpperCase(c);
            } else {
                lower = asciiLower(c);
                upper = asciiUpper(c);
            }
        }

        boolean is(int ch) {
            if (ch == lower || ch == upper) return true;
            return unicode && Character.toLowerCase(Character.toUpperCase(ch)) == lower;
        }
    }

    static int asciiLower(int c) {
        return c >= 'A' && c <= 'Z' ? c + 32 : c;
    }

    static int asciiUpper(int c) {
        return c >= 'a' && c <= 'z' ? c - 32 : c;
    }

    // a character class, built from predicates
    interface CharPredicate {
        boolean is(int ch);
    }

    static final class ClassNode extends CharProperty {
        final CharPredicate p;

        ClassNode(CharPredicate p) {
            this.p = p;
        }

        boolean is(int ch) {
            return p.is(ch);
        }
    }

    static final class Dot extends CharProperty {
        final boolean unixLines, all;

        Dot(boolean unixLines, boolean all) {
            this.unixLines = unixLines;
            this.all = all;
        }

        boolean is(int ch) {
            if (all) return true;
            if (unixLines) return ch != '\n';
            return ch != '\n' && ch != '\r' && (ch | 1) != ' ' && ch != '\u0085';
        }
    }

    // a run of literal characters
    static final class Slice extends Node {
        final char[] buf;
        final boolean ci, unicode;

        Slice(String s, boolean ci, boolean unicode) {
            buf = s.toCharArray();
            this.ci = ci;
            this.unicode = unicode;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            int len = buf.length;
            for (int j = 0; j < len; j++) {
                if (i + j >= m.to) {
                    m.hitEnd = true;
                    return false;
                }
                char c = s.charAt(i + j);
                if (c != buf[j] && !(ci && sameIgnoringCase(c, buf[j], unicode))) return false;
            }
            return next.match(m, i + len, s);
        }
    }

    static boolean sameIgnoringCase(int a, int b, boolean unicode) {
        if (unicode) {
            return Character.toUpperCase(a) == Character.toUpperCase(b) || Character.toLowerCase(a) == Character.toLowerCase(b);
        }
        return asciiLower(a) == asciiLower(b);
    }

    static final int GREEDY = 0, LAZY = 1, POSSESSIVE = 2;

    // a single character repeated: loops, backing off one at a time
    static final class Curly extends Node {
        final CharProperty atom;
        final int min, max, type;

        Curly(CharProperty atom, int min, int max, int type) {
            this.atom = atom;
            this.min = min;
            this.max = max;
            this.type = type;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            int to = m.to;
            int j;
            for (j = 0; j < min; j++) {
                if (i + j >= to) {
                    m.hitEnd = true;
                    return false;
                }
                if (!atom.is(s.charAt(i + j))) return false;
            }
            int start = i + min;
            if (type == LAZY) {
                int k = start;
                for (int n = min;; n++) {
                    if (next.match(m, k, s)) return true;
                    if (n >= max) return false;
                    if (k >= to) {
                        m.hitEnd = true;
                        return false;
                    }
                    if (!atom.is(s.charAt(k))) return false;
                    k++;
                }
            }
            int k = start;
            int n = min;
            while (n < max) {
                if (k >= to) {
                    m.hitEnd = true;
                    break;
                }
                if (!atom.is(s.charAt(k))) break;
                k++;
                n++;
            }
            if (type == POSSESSIVE) return next.match(m, k, s);
            for (; k >= start; k--)
                if (next.match(m, k, s)) return true;
            return false;
        }
    }

    // a capturing group's start: remembered in a local, for its tail
    static final class GroupHead extends Node {
        final int local;

        GroupHead(int local) {
            this.local = local;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            int save = m.locals[local];
            m.locals[local] = i;
            boolean r = next.match(m, i, s);
            m.locals[local] = save;
            return r;
        }
    }

    static final class GroupTail extends Node {
        final int local, group; // group: the index in groups (2n)

        GroupTail(int local, int group) {
            this.local = local;
            this.group = group;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            int tmpStart = m.groups[group], tmpEnd = m.groups[group + 1];
            m.groups[group] = m.locals[local];
            m.groups[group + 1] = i;
            if (next.match(m, i, s)) return true;
            m.groups[group] = tmpStart;
            m.groups[group + 1] = tmpEnd;
            return false;
        }
    }

    // alternatives; each ends at the shared conn, whose next is the branch's
    static final class Branch extends Node {
        final Node[] alts;

        Branch(Node[] alts) {
            this.alts = alts;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            for (Node a : alts)
                if (a.match(m, i, s)) return true;
            return false;
        }
    }

    // a repeated group: enter through the prolog, the body's tail returns to the loop
    static final class Prolog extends Node {
        final Loop loop;

        Prolog(Loop loop) {
            this.loop = loop;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            return loop.matchInit(m, i, s);
        }
    }

    static final class Loop extends Node {
        Node body;
        final int countLocal, beginLocal;
        final int min, max;
        final boolean lazy;

        Loop(int countLocal, int beginLocal, int min, int max, boolean lazy) {
            this.countLocal = countLocal;
            this.beginLocal = beginLocal;
            this.min = min;
            this.max = max;
            this.lazy = lazy;
        }

        boolean matchInit(Matcher m, int i, CharSequence s) {
            int save = m.locals[countLocal];
            boolean ret;
            if (0 < min) {
                m.locals[countLocal] = 1;
                ret = body.match(m, i, s);
            } else if (lazy) {
                ret = next.match(m, i, s);
                if (!ret && 0 < max) {
                    m.locals[countLocal] = 1;
                    ret = body.match(m, i, s);
                }
            } else if (0 < max) {
                m.locals[countLocal] = 1;
                ret = body.match(m, i, s);
                if (!ret) ret = next.match(m, i, s);
            } else {
                ret = next.match(m, i, s);
            }
            m.locals[countLocal] = save;
            return ret;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            if (i > m.locals[beginLocal]) {
                int count = m.locals[countLocal];
                if (count < min) {
                    m.locals[countLocal] = count + 1;
                    boolean b = body.match(m, i, s);
                    if (!b) m.locals[countLocal] = count;
                    return b;
                }
                if (lazy) {
                    if (next.match(m, i, s)) return true;
                    if (count < max) {
                        m.locals[countLocal] = count + 1;
                        boolean b = body.match(m, i, s);
                        if (!b) m.locals[countLocal] = count;
                        return b;
                    }
                    return false;
                }
                if (count < max) {
                    m.locals[countLocal] = count + 1;
                    if (body.match(m, i, s)) return true;
                    m.locals[countLocal] = count;
                }
            }
            return next.match(m, i, s);
        }
    }

    // where a loop's body starts, for the empty-iteration check
    static final class BeginMark extends Node {
        final int local;

        BeginMark(int local) {
            this.local = local;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            int save = m.locals[local];
            m.locals[local] = i;
            boolean r = next.match(m, i, s);
            m.locals[local] = save;
            return r;
        }
    }

    // the end of a sub-match that stops there: lookarounds and atomic groups
    static final class SubEnd extends Node {
        final int local;

        SubEnd(int local) {
            this.local = local;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            if (local >= 0) m.locals[local] = i;
            return true;
        }
    }

    static final class Look extends Node {
        final Node cond;
        final boolean negative;

        Look(Node cond, boolean negative) {
            this.cond = cond;
            this.negative = negative;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            int savedTo = m.to;
            if (m.transparentBounds) m.to = m.getTextLength();
            boolean c;
            try {
                c = cond.match(m, i, s);
            } finally {
                m.to = savedTo;
            }
            return c != negative && next.match(m, i, s);
        }
    }

    // look-behind: the condition must end exactly here
    static final class Behind extends Node {
        final Node cond;
        final int min, max, targetLocal;
        final boolean negative;

        Behind(Node cond, int min, int max, int targetLocal, boolean negative) {
            this.cond = cond;
            this.min = min;
            this.max = max;
            this.targetLocal = targetLocal;
            this.negative = negative;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            int from = m.transparentBounds ? 0 : m.from;
            int save = m.locals[targetLocal];
            m.locals[targetLocal] = i;
            boolean matched = false;
            int lowest = Math.max(i - max, from);
            for (int j = i - min; !matched && j >= lowest; j--) matched = cond.match(m, j, s);
            m.locals[targetLocal] = save;
            return matched != negative && next.match(m, i, s);
        }
    }

    static final class BehindEnd extends Node {
        final int targetLocal;

        BehindEnd(int targetLocal) {
            this.targetLocal = targetLocal;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            return i == m.locals[targetLocal];
        }
    }

    // (?>X): X's first match, without backtracking into it
    static final class Atomic extends Node {
        final Node body;
        final int endLocal;

        Atomic(Node body, int endLocal) {
            this.body = body;
            this.endLocal = endLocal;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            int save = m.locals[endLocal];
            if (!body.match(m, i, s)) {
                m.locals[endLocal] = save;
                return false;
            }
            int e = m.locals[endLocal];
            m.locals[endLocal] = save;
            return next.match(m, e, s);
        }
    }

    static final class BackRef extends Node {
        final int group;
        final boolean ci, unicode;

        BackRef(int group, boolean ci, boolean unicode) {
            this.group = group;
            this.ci = ci;
            this.unicode = unicode;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            int j = m.groups[group * 2], k = m.groups[group * 2 + 1];
            if (j < 0) return false;
            int len = k - j;
            if (i + len > m.to) {
                m.hitEnd = true;
                return false;
            }
            for (int x = 0; x < len; x++) {
                char a = s.charAt(i + x), b = s.charAt(j + x);
                if (a != b && !(ci && sameIgnoringCase(a, b, unicode))) return false;
            }
            return next.match(m, i + len, s);
        }
    }

    static final int BEGIN = 0, END_Z = 1, END_z = 2, CARET_ML = 3, DOLLAR = 4, DOLLAR_ML = 5, BOUND = 6, NOT_BOUND = 7,
            LAST_MATCH = 8, UNIX_CARET_ML = 9, UNIX_DOLLAR = 10, UNIX_DOLLAR_ML = 11;

    static final class Anchor extends Node {
        final int kind;

        Anchor(int kind) {
            this.kind = kind;
        }

        boolean match(Matcher m, int i, CharSequence s) {
            int from = m.anchoringBounds ? m.from : 0;
            int end = m.anchoringBounds ? m.to : m.getTextLength();
            switch (kind) {
                case BEGIN:
                    if (i != from) return false;
                    break;
                case END_z:
                    if (i < end) return false;
                    m.hitEnd = true;
                    m.requireEnd = true;
                    break;
                case CARET_ML:
                    if (i > from) {
                        char ch = s.charAt(i - 1);
                        if (ch != '\n' && ch != '\r' && (ch | 1) != ' ' && ch != '\u0085') return false;
                        if (ch == '\r' && i < s.length() && s.charAt(i) == '\n') return false;
                    }
                    if (i == end && i > from) {
                        m.hitEnd = true;
                        return false;
                    }
                    break;
                case UNIX_CARET_ML:
                    if (i > from && s.charAt(i - 1) != '\n') return false;
                    if (i == end && i > from) {
                        m.hitEnd = true;
                        return false;
                    }
                    break;
                case END_Z:
                case DOLLAR:
                case DOLLAR_ML: {
                    boolean multiline = kind == DOLLAR_ML;
                    if (!multiline) {
                        if (i < end - 2) return false;
                        if (i == end - 2) {
                            if (s.charAt(i) != '\r' || s.charAt(i + 1) != '\n') return false;
                            return next.match(m, i, s);
                        }
                    }
                    if (i < end) {
                        char ch = s.charAt(i);
                        if (ch == '\n') {
                            if (i > 0 && s.charAt(i - 1) == '\r') return false;
                            if (multiline) return next.match(m, i, s);
                        } else if (ch == '\r' || ch == '\u0085' || (ch | 1) == ' ') {
                            if (multiline) return next.match(m, i, s);
                        } else {
                            return false;
                        }
                    }
                    m.hitEnd = true;
                    m.requireEnd = true;
                    break;
                }
                case UNIX_DOLLAR:
                case UNIX_DOLLAR_ML:
                    if (i < end) {
                        char ch = s.charAt(i);
                        if (ch == '\n') {
                            if (kind == UNIX_DOLLAR && i != end - 1) return false;
                            if (kind == UNIX_DOLLAR_ML) return next.match(m, i, s);
                        } else {
                            return false;
                        }
                    }
                    m.hitEnd = true;
                    m.requireEnd = true;
                    break;
                case BOUND:
                case NOT_BOUND: {
                    int startIndex = m.transparentBounds ? 0 : m.from;
                    int endIndex = m.transparentBounds ? m.getTextLength() : m.to;
                    boolean left = i > startIndex && isWord(s.charAt(i - 1));
                    boolean right = i < endIndex && isWord(s.charAt(i));
                    if (i >= endIndex) m.hitEnd = true;
                    if ((left != right) != (kind == BOUND)) return false;
                    break;
                }
                case LAST_MATCH:
                    if (i != m.oldLast) return false;
                    break;
                default:
                    break;
            }
            return next.match(m, i, s);
        }
    }

    static boolean isWord(int ch) {
        return ch == '_' || Character.isLetterOrDigit(ch);
    }

    // \R: \r\n, or one line terminator
    static final class LineEnding extends Node {
        boolean match(Matcher m, int i, CharSequence s) {
            if (i < m.to) {
                char ch = s.charAt(i);
                if (ch == '\n' || ch == 0x0B || ch == 0x0C || ch == 0x85 || (ch | 1) == ' ') return next.match(m, i + 1, s);
                if (ch == '\r') {
                    if (i + 1 < m.to && s.charAt(i + 1) == '\n' && next.match(m, i + 2, s)) return true;
                    return next.match(m, i + 1, s);
                }
            } else {
                m.hitEnd = true;
            }
            return false;
        }
    }

    // ===== the parser =====

    private static final class Frag {
        Node head, tail; // tail.next is the fragment's continuation
        int minLen, maxLen; // maxLen -1: unbounded

        Frag(Node head, Node tail, int minLen, int maxLen) {
            this.head = head;
            this.tail = tail;
            this.minLen = minLen;
            this.maxLen = maxLen;
        }
    }

    private static int addLen(int a, int b) {
        return a < 0 || b < 0 ? -1 : (int) Math.min((long) a + b, Integer.MAX_VALUE);
    }

    private static final class Parser {
        final Pattern p;
        final String s;
        int pos;
        int flags;
        int groups = 1; // group 0 is the whole match
        int locals = 0;
        final Map<String, Integer> names = new HashMap<>();
        final List<Integer> pendingBackrefs = new ArrayList<>();

        Parser(Pattern p, String s, int flags) {
            this.p = p;
            this.s = s;
            this.flags = flags;
        }

        PatternSyntaxException error(String desc) {
            return new PatternSyntaxException(desc, s, pos - 1 < 0 ? 0 : Math.min(pos - 1, s.length()));
        }

        PatternSyntaxException errorAt(String desc, int index) {
            return new PatternSyntaxException(desc, s, index);
        }

        boolean has(int f) {
            return (flags & f) != 0;
        }

        void compile() {
            Frag f;
            if (has(LITERAL)) {
                f = s.isEmpty() ? empty() : literal(s);
            } else {
                f = expr();
                skipComments();
                if (pos < s.length()) {
                    if (s.charAt(pos) == ')') {
                        pos++;
                        throw error("Unmatched closing ')'");
                    }
                    throw error("Unexpected internal error");
                }
            }
            LastNode last = new LastNode();
            f.tail.next = last;
            Start start = new Start();
            start.minLength = f.minLen;
            start.next = f.head;
            p.root = start;
            p.matchRoot = f.head;
            p.minLength = f.minLen;
            p.capturingGroupCount = groups;
            p.localCount = locals;
            p.namedGroups = names;
        }

        Frag empty() {
            Empty e = new Empty();
            return new Frag(e, e, 0, 0);
        }

        Frag literal(String lit) {
            Slice sl = new Slice(lit, has(CASE_INSENSITIVE), has(UNICODE_CASE));
            return new Frag(sl, sl, lit.length(), lit.length());
        }

        void skipComments() {
            if (!has(COMMENTS)) return;
            while (pos < s.length()) {
                char c = s.charAt(pos);
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == 0x0B) {
                    pos++;
                } else if (c == '#') {
                    while (pos < s.length() && s.charAt(pos) != '\n' && s.charAt(pos) != '\r') pos++;
                } else {
                    break;
                }
            }
        }

        int peek() {
            skipComments();
            return pos < s.length() ? s.charAt(pos) : -1;
        }

        // alternatives
        Frag expr() {
            List<Frag> alts = new ArrayList<>();
            alts.add(sequence());
            while (peek() == '|') {
                pos++;
                alts.add(sequence());
            }
            if (alts.size() == 1) return alts.get(0);
            Empty conn = new Empty();
            Node[] heads = new Node[alts.size()];
            int min = Integer.MAX_VALUE, max = 0;
            for (int i = 0; i < heads.length; i++) {
                Frag a = alts.get(i);
                a.tail.next = conn;
                heads[i] = a.head;
                min = Math.min(min, a.minLen);
                max = max < 0 || a.maxLen < 0 ? -1 : Math.max(max, a.maxLen);
            }
            Branch b = new Branch(heads);
            return new Frag(b, conn, min, max);
        }

        // concatenation, up to | or ) or the end
        Frag sequence() {
            Frag result = null;
            StringBuilder lit = new StringBuilder();
            for (;;) {
                int c = peek();
                if (c < 0 || c == '|' || c == ')') break;
                int litFlags = flags;
                Frag atom;
                int ch = -1; // a literal character, which may join a slice
                switch (c) {
                    case '(' -> {
                        pos++;
                        // the group may change the flags the pending literal was read with
                        if (lit.length() > 0) {
                            result = concat(result, literal(lit.toString()));
                            lit.setLength(0);
                        }
                        atom = group();
                        if (atom == null) continue; // a flags-only group
                    }
                    case '[' -> {
                        pos++;
                        CharPredicate cp = charClass();
                        atom = single(new ClassNode(cp));
                    }
                    case '.' -> {
                        pos++;
                        atom = single(new Dot(has(UNIX_LINES), has(DOTALL)));
                    }
                    case '^' -> {
                        pos++;
                        atom = anchor(has(MULTILINE) ? (has(UNIX_LINES) ? UNIX_CARET_ML : CARET_ML) : BEGIN);
                    }
                    case '$' -> {
                        pos++;
                        atom = anchor(has(UNIX_LINES) ? (has(MULTILINE) ? UNIX_DOLLAR_ML : UNIX_DOLLAR)
                                : (has(MULTILINE) ? DOLLAR_ML : DOLLAR));
                    }
                    case '*', '+', '?' -> {
                        pos++;
                        throw error("Dangling meta character '" + (char) c + "'");
                    }
                    case '{' -> {
                        pos++;
                        throw error("Illegal repetition");
                    }
                    case '\\' -> {
                        pos++;
                        if (pos < s.length() && s.charAt(pos) == 'Q') {
                            pos++;
                            int e = s.indexOf("\\E", pos);
                            String q = e < 0 ? s.substring(pos) : s.substring(pos, e);
                            pos = e < 0 ? s.length() : e + 2;
                            if (q.isEmpty()) continue;
                            // the last character may take a quantifier
                            lit.append(q, 0, q.length() - 1);
                            ch = q.charAt(q.length() - 1);
                            atom = null;
                        } else {
                            Object e = escape(false);
                            if (e instanceof Integer code) {
                                ch = code;
                                atom = null;
                            } else {
                                atom = (Frag) e;
                            }
                        }
                    }
                    default -> {
                        pos++;
                        ch = c;
                        if (Character.isHighSurrogate((char) c) && pos < s.length() && Character.isLowSurrogate(s.charAt(pos))) {
                            // a supplementary character: both halves, as a literal
                            lit.append((char) c);
                            ch = s.charAt(pos++);
                        }
                        atom = null;
                    }
                }
                int q = peek();
                boolean quantified = q == '*' || q == '+' || q == '?' || q == '{';
                if (atom == null) {
                    if (!quantified) {
                        appendLiteral(lit, ch);
                        continue;
                    }
                    atom = single(charNode(ch, litFlags));
                }
                if (lit.length() > 0) {
                    result = concat(result, literal(lit.toString()));
                    lit.setLength(0);
                }
                if (quantified) atom = quantifier(atom);
                result = concat(result, atom);
            }
            if (lit.length() > 0) result = concat(result, literal(lit.toString()));
            return result == null ? empty() : result;
        }

        void appendLiteral(StringBuilder lit, int ch) {
            if (ch >= Character.MIN_SUPPLEMENTARY_CODE_POINT) lit.append(Character.toChars(ch));
            else lit.append((char) ch);
        }

        CharProperty charNode(int ch, int f) {
            if ((f & CASE_INSENSITIVE) != 0) return new SingleI(ch, (f & UNICODE_CASE) != 0);
            return new Single(ch);
        }

        Frag single(CharProperty n) {
            return new Frag(n, n, 1, 1);
        }

        Frag anchor(int kind) {
            Anchor a = new Anchor(kind);
            return new Frag(a, a, 0, 0);
        }

        Frag concat(Frag a, Frag b) {
            if (a == null) return b;
            a.tail.next = b.head;
            return new Frag(a.head, b.tail, addLen(a.minLen, b.minLen), addLen(a.maxLen, b.maxLen));
        }

        int number() {
            int start = pos;
            long v = 0;
            while (pos < s.length() && s.charAt(pos) >= '0' && s.charAt(pos) <= '9') {
                v = v * 10 + (s.charAt(pos++) - '0');
                if (v > Integer.MAX_VALUE) throw error("Illegal repetition range");
            }
            return pos == start ? -1 : (int) v;
        }

        Frag quantifier(Frag atom) {
            int c = s.charAt(pos++);
            int min, max;
            switch (c) {
                case '*' -> {
                    min = 0;
                    max = Integer.MAX_VALUE;
                }
                case '+' -> {
                    min = 1;
                    max = Integer.MAX_VALUE;
                }
                case '?' -> {
                    min = 0;
                    max = 1;
                }
                default -> {
                    min = number();
                    if (min < 0) throw error("Illegal repetition");
                    max = min;
                    if (pos < s.length() && s.charAt(pos) == ',') {
                        pos++;
                        int m = number();
                        max = m < 0 ? Integer.MAX_VALUE : m;
                    }
                    if (pos >= s.length() || s.charAt(pos) != '}') {
                        pos++;
                        throw error("Unclosed counted closure");
                    }
                    pos++;
                    if (max < min) throw error("Illegal repetition range");
                }
            }
            int type = GREEDY;
            if (pos < s.length() && s.charAt(pos) == '?') {
                pos++;
                type = LAZY;
            } else if (pos < s.length() && s.charAt(pos) == '+') {
                pos++;
                type = POSSESSIVE;
            }
            int minLen = (int) Math.min((long) atom.minLen * min, Integer.MAX_VALUE);
            int maxLen = max == Integer.MAX_VALUE || atom.maxLen < 0 ? (atom.maxLen == 0 ? 0 : -1)
                    : (int) Math.min((long) atom.maxLen * max, Integer.MAX_VALUE);
            if (atom.head == atom.tail && atom.head instanceof CharProperty cp) {
                Curly cu = new Curly(cp, min, max, type);
                return new Frag(cu, cu, minLen, maxLen);
            }
            if (min == 1 && max == 1) return type == POSSESSIVE ? atomic(atom) : atom;
            // a group: a loop around it
            int countLocal = locals++, beginLocal = locals++;
            Loop loop = new Loop(countLocal, beginLocal, min, max, type == LAZY);
            BeginMark begin = new BeginMark(beginLocal);
            begin.next = atom.head;
            atom.tail.next = loop;
            loop.body = begin;
            Prolog prolog = new Prolog(loop);
            Frag f = new Frag(prolog, loop, minLen, maxLen);
            return type == POSSESSIVE ? atomic(f) : f;
        }

        Frag atomic(Frag body) {
            int endLocal = locals++;
            body.tail.next = new SubEnd(endLocal);
            Atomic a = new Atomic(body.head, endLocal);
            return new Frag(a, a, body.minLen, body.maxLen);
        }

        // after '(': returns null for a group that only sets flags
        Frag group() {
            int saveFlags = flags;
            Frag result;
            if (pos < s.length() && s.charAt(pos) == '?') {
                pos++;
                if (pos >= s.length()) throw error("Unknown inline modifier");
                char c = s.charAt(pos++);
                switch (c) {
                    case ':' -> result = expr();
                    case '=', '!' -> {
                        Frag body = expr();
                        body.tail.next = new SubEnd(-1);
                        Look l = new Look(body.head, c == '!');
                        result = new Frag(l, l, 0, 0);
                    }
                    case '>' -> result = atomic(expr());
                    case '<' -> {
                        if (pos >= s.length()) throw error("Unknown look-behind group");
                        char d = s.charAt(pos);
                        if (d == '=' || d == '!') {
                            pos++;
                            Frag body = expr();
                            if (body.maxLen < 0) throw error("Look-behind group does not have an obvious maximum length");
                            int target = locals++;
                            body.tail.next = new BehindEnd(target);
                            Behind b = new Behind(body.head, body.minLen, body.maxLen, target, d == '!');
                            result = new Frag(b, b, 0, 0);
                        } else if (Character.isLetter(d)) {
                            int start = pos;
                            while (pos < s.length() && Character.isLetterOrDigit(s.charAt(pos))) pos++;
                            String name = s.substring(start, pos);
                            if (pos >= s.length() || s.charAt(pos) != '>') throw error("named capturing group is missing trailing '>'");
                            pos++;
                            if (names.containsKey(name)) throw error("Named capturing group <" + name + "> is already defined");
                            int g = groups++;
                            names.put(name, g);
                            result = capture(g);
                        } else {
                            throw error("Unknown look-behind group");
                        }
                    }
                    default -> {
                        pos--;
                        // inline flags: (?imsx-imsx) or (?imsx-imsx:X)
                        boolean neg = false;
                        while (pos < s.length()) {
                            char f = s.charAt(pos);
                            int bit = switch (f) {
                                case 'i' -> CASE_INSENSITIVE;
                                case 'm' -> MULTILINE;
                                case 's' -> DOTALL;
                                case 'd' -> UNIX_LINES;
                                case 'u' -> UNICODE_CASE;
                                case 'c' -> CANON_EQ;
                                case 'x' -> COMMENTS;
                                case 'U' -> UNICODE_CHARACTER_CLASS | UNICODE_CASE;
                                case '-' -> -1;
                                default -> 0;
                            };
                            if (bit == 0) break;
                            pos++;
                            if (bit == -1) neg = true;
                            else if (neg) flags &= ~bit;
                            else flags |= bit;
                        }
                        if (pos >= s.length()) throw error("Unknown inline modifier");
                        char e = s.charAt(pos++);
                        if (e == ')') return null; // the flags last to the end of the enclosing group
                        if (e != ':') throw error("Unknown inline modifier");
                        result = expr();
                    }
                }
            } else {
                result = capture(groups++);
            }
            if (peek() != ')') throw errorAt("Unclosed group", pos);
            pos++;
            flags = saveFlags;
            return result;
        }

        Frag capture(int g) {
            int local = locals++;
            Frag body = expr();
            GroupHead head = new GroupHead(local);
            GroupTail tail = new GroupTail(local, g * 2);
            head.next = body.head;
            body.tail.next = tail;
            return new Frag(head, tail, body.minLen, body.maxLen);
        }

        int hex(int n) {
            int v = 0;
            for (int i = 0; i < n; i++) {
                if (pos >= s.length()) throw error("Illegal hexadecimal escape sequence");
                int d = Character.digit(s.charAt(pos++), 16);
                if (d < 0) throw error("Illegal hexadecimal escape sequence");
                v = v * 16 + d;
            }
            return v;
        }

        // after a backslash: an Integer for a literal character, a
        // CharPredicate (inClass) or a Frag
        Object escape(boolean inClass) {
            if (pos >= s.length()) throw errorAt("Unexpected internal error", s.length());
            char c = s.charAt(pos++);
            switch (c) {
                case 't': return (int) '\t';
                case 'n': return (int) '\n';
                case 'r': return (int) '\r';
                case 'f': return (int) '\f';
                case 'a': return 0x07;
                case 'e': return 0x1B;
                case '0': {
                    int v = 0, n = 0;
                    while (n < 3 && pos < s.length() && s.charAt(pos) >= '0' && s.charAt(pos) <= '7') {
                        int nv = v * 8 + (s.charAt(pos) - '0');
                        if (nv > 0377) break;
                        v = nv;
                        pos++;
                        n++;
                    }
                    if (n == 0) throw error("Illegal octal escape sequence");
                    return v;
                }
                case 'x': {
                    if (pos < s.length() && s.charAt(pos) == '{') {
                        pos++;
                        int v = 0;
                        while (pos < s.length() && s.charAt(pos) != '}') {
                            int d = Character.digit(s.charAt(pos++), 16);
                            if (d < 0) throw error("Illegal hexadecimal escape sequence");
                            v = v * 16 + d;
                        }
                        pos++;
                        return v;
                    }
                    return hex(2);
                }
                case 'u': {
                    int v = hex(4);
                    if (Character.isHighSurrogate((char) v) && pos + 1 < s.length() && s.charAt(pos) == '\\' && s.charAt(pos + 1) == 'u') {
                        int save = pos;
                        pos += 2;
                        int lo = hex(4);
                        if (Character.isLowSurrogate((char) lo)) return Character.toCodePoint((char) v, (char) lo);
                        pos = save;
                    }
                    return v;
                }
                case 'c': {
                    if (pos >= s.length()) throw error("Illegal control escape sequence");
                    return s.charAt(pos++) ^ 64;
                }
                case 'd': case 'D': case 'w': case 'W': case 's': case 'S': case 'h': case 'H': case 'v': case 'V': {
                    CharPredicate cp = predefined(c);
                    return inClass ? cp : single(new ClassNode(cp));
                }
                case 'p': case 'P': {
                    CharPredicate cp = property(c == 'P');
                    return inClass ? cp : single(new ClassNode(cp));
                }
                default:
                    break;
            }
            if (inClass) {
                if (Character.isLetterOrDigit(c)) throw error("Illegal/unsupported escape sequence");
                return (int) c;
            }
            switch (c) {
                case 'b': {
                    if (pos < s.length() && s.charAt(pos) == '{') throw error("Unsupported boundary type");
                    return anchor(BOUND);
                }
                case 'B': return anchor(NOT_BOUND);
                case 'A': return anchor(BEGIN_INPUT);
                case 'z': return anchor(END_z);
                case 'Z': return anchor(has(UNIX_LINES) ? UNIX_DOLLAR : END_Z);
                case 'G': return anchor(LAST_MATCH);
                case 'R': {
                    LineEnding le = new LineEnding();
                    return new Frag(le, le, 1, 2);
                }
                case 'k': {
                    if (pos >= s.length() || s.charAt(pos) != '<') throw error("\\k is not followed by '<' for named capturing group");
                    pos++;
                    int start = pos;
                    while (pos < s.length() && Character.isLetterOrDigit(s.charAt(pos))) pos++;
                    String name = s.substring(start, pos);
                    if (pos >= s.length() || s.charAt(pos) != '>') throw error("named capturing group is missing trailing '>'");
                    pos++;
                    Integer g = names.get(name);
                    if (g == null) throw error("named capturing group <" + name + "> does not exist");
                    BackRef br = new BackRef(g, has(CASE_INSENSITIVE), has(UNICODE_CASE));
                    return new Frag(br, br, 0, -1);
                }
                default:
                    break;
            }
            if (c >= '1' && c <= '9') {
                // as many digits as name an existing group
                int g = c - '0';
                while (pos < s.length()) {
                    char d = s.charAt(pos);
                    if (d < '0' || d > '9') break;
                    int ng = g * 10 + (d - '0');
                    if (ng >= groups) break;
                    g = ng;
                    pos++;
                }
                BackRef br = new BackRef(g, has(CASE_INSENSITIVE), has(UNICODE_CASE));
                return new Frag(br, br, 0, -1);
            }
            if (Character.isLetterOrDigit(c)) throw error("Illegal/unsupported escape sequence");
            return (int) c;
        }

        CharPredicate predefined(char c) {
            boolean uc = has(UNICODE_CHARACTER_CLASS);
            CharPredicate p = switch (Character.toLowerCase(c)) {
                case 'd' -> uc ? ch -> Character.isDigit(ch) : ch -> ch >= '0' && ch <= '9';
                case 'w' -> uc ? ch -> Character.isLetterOrDigit(ch) || ch == '_'
                        : ch -> (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
                case 's' -> uc ? ch -> Character.isWhitespace(ch) || Character.isSpaceChar(ch)
                        : ch -> ch == ' ' || ch == '\t' || ch == '\n' || ch == 0x0B || ch == '\f' || ch == '\r';
                case 'h' -> ch -> ch == ' ' || ch == '\t' || ch == 0xA0 || ch == 0x1680 || ch == 0x180e
                        || (ch >= 0x2000 && ch <= 0x200a) || ch == 0x202f || ch == 0x205f || ch == 0x3000;
                default -> ch -> ch == '\n' || ch == 0x0B || ch == '\f' || ch == '\r' || ch == 0x85 || ch == 0x2028 || ch == 0x2029;
            };
            if (Character.isUpperCase(c)) {
                CharPredicate q = p;
                return ch -> !q.is(ch);
            }
            return p;
        }

        CharPredicate property(boolean negate) {
            String name;
            if (pos < s.length() && s.charAt(pos) == '{') {
                int e = s.indexOf('}', pos);
                if (e < 0) throw error("Unclosed character family");
                name = s.substring(pos + 1, e);
                pos = e + 1;
            } else {
                if (pos >= s.length()) throw error("Illegal character family");
                name = String.valueOf(s.charAt(pos++));
            }
            CharPredicate p = propertyByName(name);
            if (p == null) throw error("Unknown character property name {" + name + "}");
            if (has(CASE_INSENSITIVE) && (name.equals("Lower") || name.equals("Upper") || name.equals("Lu") || name.equals("Ll"))) {
                CharPredicate q = p;
                p = ch -> q.is(ch) || q.is(Character.toLowerCase(ch)) || q.is(Character.toUpperCase(ch));
            }
            if (negate) {
                CharPredicate q = p;
                return ch -> !q.is(ch);
            }
            return p;
        }

        CharPredicate propertyByName(String name) {
            boolean uc = has(UNICODE_CHARACTER_CLASS);
            switch (name) {
                case "Lower": return uc ? Character::isLowerCase : ch -> ch >= 'a' && ch <= 'z';
                case "Upper": return uc ? Character::isUpperCase : ch -> ch >= 'A' && ch <= 'Z';
                case "ASCII": return ch -> ch < 0x80;
                case "Alpha": return uc ? Character::isAlphabetic : ch -> (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
                case "Digit": return uc ? Character::isDigit : ch -> ch >= '0' && ch <= '9';
                case "Alnum": return uc ? ch -> Character.isAlphabetic(ch) || Character.isDigit(ch)
                        : ch -> (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
                case "Punct": return ch -> ch < 0x80 && "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~".indexOf(ch) >= 0;
                case "Graph": return ch -> ch > 0x20 && ch < 0x7F;
                case "Print": return ch -> ch >= 0x20 && ch < 0x7F;
                case "Blank": return ch -> ch == ' ' || ch == '\t';
                case "Cntrl": return ch -> ch < 0x20 || ch == 0x7F;
                case "XDigit": return ch -> (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
                case "Space": return ch -> ch == ' ' || ch == '\t' || ch == '\n' || ch == 0x0B || ch == '\f' || ch == '\r';
                case "javaLowerCase": return Character::isLowerCase;
                case "javaUpperCase": return Character::isUpperCase;
                case "javaWhitespace": return Character::isWhitespace;
                case "javaLetter": return Character::isLetter;
                case "javaDigit": return Character::isDigit;
                case "javaLetterOrDigit": return Character::isLetterOrDigit;
                case "javaAlphabetic": return Character::isAlphabetic;
                case "javaSpaceChar": return Character::isSpaceChar;
                case "javaISOControl": return Character::isISOControl;
                case "javaJavaIdentifierStart": return Character::isJavaIdentifierStart;
                case "javaJavaIdentifierPart": return Character::isJavaIdentifierPart;
                case "javaTitleCase": return ch -> Character.isTitleCase((char) ch);
                default: break;
            }
            String n = name;
            if (n.startsWith("Is")) n = n.substring(2);
            else if (n.startsWith("gc=")) n = n.substring(3);
            else if (n.startsWith("general_category=")) n = n.substring(17);
            switch (n.toLowerCase()) {
                case "alphabetic": return Character::isAlphabetic;
                case "letter": return Character::isLetter;
                case "digit": return Character::isDigit;
                case "uppercase": return Character::isUpperCase;
                case "lowercase": return Character::isLowerCase;
                case "white_space": case "whitespace": return ch -> Character.isWhitespace(ch) || Character.isSpaceChar(ch);
                case "punctuation": return ch -> category(ch, "P");
                case "control": return Character::isISOControl;
                case "latin": return ch -> (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= 0xC0 && ch <= 0x24F && ch != 0xD7 && ch != 0xF7);
                default: break;
            }
            if (CATEGORIES.contains("," + n + ",")) {
                String cat = n;
                return ch -> category(ch, cat);
            }
            return null;
        }

        // [ ... ]
        CharPredicate charClass() {
            boolean negate = false;
            if (pos < s.length() && s.charAt(pos) == '^') {
                pos++;
                negate = true;
            }
            CharPredicate result = classItems(true);
            if (negate) {
                CharPredicate q = result;
                result = ch -> !q.is(ch);
            }
            return result;
        }

        // up to the closing ']', which this consumes
        CharPredicate classItems(boolean first) {
            List<CharPredicate> union = new ArrayList<>();
            boolean ci = has(CASE_INSENSITIVE), uni = has(UNICODE_CASE);
            int start = pos;
            for (;;) {
                if (has(COMMENTS)) skipComments();
                if (pos >= s.length()) throw errorAt("Unclosed character class", s.length() - 1);
                char c = s.charAt(pos);
                if (c == ']' && (pos > start || !first)) {
                    pos++;
                    break;
                }
                if (c == '[') {
                    pos++;
                    union.add(charClass());
                    continue;
                }
                if (c == '&' && pos + 1 < s.length() && s.charAt(pos + 1) == '&') {
                    pos += 2;
                    CharPredicate left = unionOf(union);
                    CharPredicate right = classItems(false);
                    return ch -> left.is(ch) && right.is(ch);
                }
                int lo;
                pos++;
                if (c == '\\') {
                    Object e = escape(true);
                    if (e instanceof CharPredicate cp) {
                        union.add(cp);
                        continue;
                    }
                    lo = (Integer) e;
                } else {
                    lo = c;
                    if (Character.isHighSurrogate(c) && pos < s.length() && Character.isLowSurrogate(s.charAt(pos)))
                        lo = Character.toCodePoint(c, s.charAt(pos++));
                }
                if (pos + 1 < s.length() && s.charAt(pos) == '-' && s.charAt(pos + 1) != ']' && s.charAt(pos + 1) != '[') {
                    pos++;
                    int hi;
                    char d = s.charAt(pos++);
                    if (d == '\\') {
                        Object e = escape(true);
                        if (!(e instanceof Integer)) throw error("Illegal character range");
                        hi = (Integer) e;
                    } else {
                        hi = d;
                    }
                    if (hi < lo) throw error("Illegal character range");
                    int a = lo, b = hi;
                    if (ci) {
                        union.add(ch -> (ch >= a && ch <= b) || inRangeIgnoringCase(ch, a, b, uni));
                    } else {
                        union.add(ch -> ch >= a && ch <= b);
                    }
                } else {
                    int a = lo;
                    if (ci) union.add(ch -> ch == a || sameIgnoringCase(ch, a, uni));
                    else union.add(ch -> ch == a);
                }
            }
            return unionOf(union);
        }

        CharPredicate unionOf(List<CharPredicate> union) {
            if (union.isEmpty()) return ch -> false;
            if (union.size() == 1) return union.get(0);
            CharPredicate[] ps = union.toArray(new CharPredicate[0]);
            return ch -> {
                for (CharPredicate p : ps)
                    if (p.is(ch)) return true;
                return false;
            };
        }
    }

    static final int BEGIN_INPUT = BEGIN;
    static final String CATEGORIES = ",L,Lu,Ll,Lt,Lm,Lo,LC,M,Mn,Mc,Me,N,Nd,Nl,No,P,Pc,Pd,Ps,Pe,Pi,Pf,Po,S,Sm,Sc,Sk,So,Z,Zs,Zl,Zp,C,Cc,Cf,Co,Cs,Cn,";

    static boolean inRangeIgnoringCase(int ch, int a, int b, boolean unicode) {
        int l = unicode ? Character.toLowerCase(ch) : asciiLower(ch);
        int u = unicode ? Character.toUpperCase(ch) : asciiUpper(ch);
        return (l >= a && l <= b) || (u >= a && u <= b);
    }

    // a Unicode general category by its one- or two-letter name
    static boolean category(int ch, String name) {
        int t = Character.getType(ch);
        String c = categoryName(t);
        return name.length() == 1 ? c.charAt(0) == name.charAt(0) : c.equals(name) || (name.equals("LC") && (t == 1 || t == 2 || t == 3));
    }

    private static String categoryName(int t) {
        return switch (t) {
            case Character.UPPERCASE_LETTER -> "Lu";
            case Character.LOWERCASE_LETTER -> "Ll";
            case Character.TITLECASE_LETTER -> "Lt";
            case Character.MODIFIER_LETTER -> "Lm";
            case Character.OTHER_LETTER -> "Lo";
            case Character.NON_SPACING_MARK -> "Mn";
            case Character.ENCLOSING_MARK -> "Me";
            case Character.COMBINING_SPACING_MARK -> "Mc";
            case Character.DECIMAL_DIGIT_NUMBER -> "Nd";
            case Character.LETTER_NUMBER -> "Nl";
            case Character.OTHER_NUMBER -> "No";
            case Character.SPACE_SEPARATOR -> "Zs";
            case Character.LINE_SEPARATOR -> "Zl";
            case Character.PARAGRAPH_SEPARATOR -> "Zp";
            case Character.CONTROL -> "Cc";
            case Character.FORMAT -> "Cf";
            case Character.PRIVATE_USE -> "Co";
            case Character.SURROGATE -> "Cs";
            case Character.DASH_PUNCTUATION -> "Pd";
            case Character.START_PUNCTUATION -> "Ps";
            case Character.END_PUNCTUATION -> "Pe";
            case Character.CONNECTOR_PUNCTUATION -> "Pc";
            case Character.OTHER_PUNCTUATION -> "Po";
            case Character.MATH_SYMBOL -> "Sm";
            case Character.CURRENCY_SYMBOL -> "Sc";
            case Character.MODIFIER_SYMBOL -> "Sk";
            case Character.OTHER_SYMBOL -> "So";
            case Character.INITIAL_QUOTE_PUNCTUATION -> "Pi";
            case Character.FINAL_QUOTE_PUNCTUATION -> "Pf";
            default -> "Cn";
        };
    }
}
