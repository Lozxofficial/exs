package System;

public final class Environment {
    private Environment() {}

    public static final String NewLine = "\n";

    public static String get_NewLine() { return "\n"; }

    public static void Exit(int code) {
        Rt.Exit(code);
    }

    public static int get_TickCount() {
        return (int) java.lang.System.currentTimeMillis();
    }

    public static long get_TickCount64() {
        return java.lang.System.currentTimeMillis();
    }

    public static int get_ProcessorCount() { return 1; }

    public static String get_MachineName() { return "exs"; }

    public static String get_OSVersion() { return "exs"; }

    public static String GetEnvironmentVariable(String name) {
        return java.lang.System.getenv(name);
    }

    public static String[] GetCommandLineArgs() {
        return new String[0];
    }
}
