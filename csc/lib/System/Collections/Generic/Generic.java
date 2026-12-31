package System.Collections.Generic;

final class Generic {
    private Generic() {}

    // a guess at T for ToString(), from the elements
    static String typeArg(Iterable<?> items) {
        for (Object o : items) {
            if (o == null) continue;
            switch (o.getClass().getName()) {
            case "java.lang.Integer": return "System.Int32";
            case "java.lang.Long": return "System.Int64";
            case "java.lang.Double": return "System.Double";
            case "java.lang.String": return "System.String";
            case "java.lang.Boolean": return "System.Boolean";
            case "java.lang.Character": return "System.Char";
            }
            return o.getClass().getName().replace('$', '+');
        }
        return "System.Object";
    }
}
