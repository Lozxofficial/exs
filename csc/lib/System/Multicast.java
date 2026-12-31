package System;

import java.util.ArrayList;

// Two delegates called one after the other: what d += f builds. The compiler
// makes a subclass per delegate type that implements its method.
public abstract class Multicast {
    public final Object a, b;

    protected Multicast(Object a, Object b) {
        this.a = a;
        this.b = b;
    }

    protected abstract Multicast make(Object a, Object b);

    static void flatten(Object d, ArrayList<Object> out) {
        if (d instanceof Multicast) {
            flatten(((Multicast) d).a, out);
            flatten(((Multicast) d).b, out);
        } else if (d != null) out.add(d);
    }

    static Object build(ArrayList<Object> list, Multicast proto) {
        Object r = null;
        for (Object o : list) r = r == null ? o : proto.make(r, o);
        return r;
    }

    public static Object Combine(Object a, Object b, Multicast proto) {
        if (a == null) return b;
        if (b == null) return a;
        return proto.make(a, b);
    }

    // removes the last occurrence of the delegates in x, as .NET does
    public static Object Remove(Object list, Object x, Multicast proto) {
        if (x == null || list == null) return list;
        ArrayList<Object> l = new ArrayList<>(), r = new ArrayList<>();
        flatten(list, l);
        flatten(x, r);
        for (int i = l.size() - r.size(); i >= 0; i--) {
            boolean match = true;
            for (int k = 0; k < r.size(); k++)
                if (!l.get(i + k).equals(r.get(k))) {
                    match = false;
                    break;
                }
            if (match) {
                for (int k = 0; k < r.size(); k++) l.remove(i);
                return build(l, proto);
            }
        }
        return list;
    }

    // d.GetInvocationList().Length and friends
    public static int Count(Object d) {
        ArrayList<Object> l = new ArrayList<>();
        flatten(d, l);
        return l.size();
    }
}
