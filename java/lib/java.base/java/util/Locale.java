package java.util;

// Locales are names only: exs formats numbers and text the same way for
// every locale, the way the JDK does for Locale.ROOT and Locale.US.
public final class Locale implements Cloneable, java.io.Serializable {
    public static final Locale ROOT = new Locale("", "");
    public static final Locale ENGLISH = new Locale("en", "");
    public static final Locale US = new Locale("en", "US");
    public static final Locale UK = new Locale("en", "GB");
    public static final Locale CANADA = new Locale("en", "CA");
    public static final Locale GERMAN = new Locale("de", "");
    public static final Locale GERMANY = new Locale("de", "DE");
    public static final Locale FRENCH = new Locale("fr", "");
    public static final Locale FRANCE = new Locale("fr", "FR");
    public static final Locale ITALIAN = new Locale("it", "");
    public static final Locale JAPANESE = new Locale("ja", "");
    public static final Locale CHINESE = new Locale("zh", "");

    private static Locale defaultLocale = US;

    private final String language, country, variant;

    public Locale(String language, String country, String variant) {
        this.language = language.toLowerCase();
        this.country = country.toUpperCase();
        this.variant = variant;
    }

    public Locale(String language, String country) {
        this(language, country, "");
    }

    public Locale(String language) {
        this(language, "", "");
    }

    public static Locale of(String language) {
        return new Locale(language);
    }

    public static Locale of(String language, String country) {
        return new Locale(language, country);
    }

    public static Locale of(String language, String country, String variant) {
        return new Locale(language, country, variant);
    }

    public static Locale getDefault() {
        return defaultLocale;
    }

    public static Locale getDefault(Category category) {
        return defaultLocale;
    }

    public static void setDefault(Locale newLocale) {
        defaultLocale = Objects.requireNonNull(newLocale);
    }

    public static void setDefault(Category category, Locale newLocale) {
        setDefault(newLocale);
    }

    public static Locale forLanguageTag(String tag) {
        String[] parts = tag.split("[-_]");
        return new Locale(parts[0], parts.length > 1 ? parts[1] : "");
    }

    public static Locale[] getAvailableLocales() {
        return new Locale[] {ROOT, ENGLISH, US, UK};
    }

    public String getLanguage() {
        return language;
    }

    public String getCountry() {
        return country;
    }

    public String getVariant() {
        return variant;
    }

    public String toLanguageTag() {
        if (language.isEmpty()) return "und";
        return country.isEmpty() ? language : language + "-" + country;
    }

    public String getDisplayLanguage() {
        return switch (language) {
            case "en" -> "English";
            case "de" -> "German";
            case "fr" -> "French";
            case "it" -> "Italian";
            case "ja" -> "Japanese";
            case "zh" -> "Chinese";
            default -> language;
        };
    }

    public String toString() {
        StringBuilder sb = new StringBuilder(language);
        if (!country.isEmpty() || !variant.isEmpty()) sb.append('_').append(country);
        if (!variant.isEmpty()) sb.append('_').append(variant);
        return sb.toString();
    }

    public boolean equals(Object obj) {
        return this == obj || (obj instanceof Locale l && language.equals(l.language) && country.equals(l.country) && variant.equals(l.variant));
    }

    public int hashCode() {
        return language.hashCode() ^ country.hashCode() ^ variant.hashCode();
    }

    public Object clone() {
        return this;
    }

    public enum Category {
        DISPLAY,
        FORMAT
    }
}
