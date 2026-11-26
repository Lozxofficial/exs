package java.lang;

import java.io.BufferedReader;
import java.io.IOError;
import java.io.IOException;
import java.io.InputStreamReader;

// Java 25's console I/O for beginners and compact source files (JEP 512):
// System.out for output, System.in for input.
public final class IO {
    private IO() {
    }

    private static BufferedReader in;

    public static void println(Object obj) {
        System.out.println(obj);
    }

    public static void println() {
        System.out.println();
    }

    public static void print(Object obj) {
        System.out.print(obj);
        System.out.flush();
    }

    public static String readln(String prompt) {
        print(prompt);
        return readln();
    }

    public static String readln() {
        try {
            if (in == null) in = new BufferedReader(new InputStreamReader(System.in));
            return in.readLine();
        } catch (IOException e) {
            throw new IOError(e);
        }
    }
}
