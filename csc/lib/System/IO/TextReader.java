package System.IO;

import System.Console;

import System.IDisposable;

import java.io.IOException;
import java.io.InputStream;
import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;

public class TextReader implements IDisposable {
    private final InputStream in;
    private int peeked = -2;

    public TextReader(InputStream in) {
        this.in = in;
    }

    private int readByte() {
        if (peeked != -2) {
            int c = peeked;
            peeked = -2;
            return c;
        }
        try {
            return in.read();
        } catch (IOException e) {
            return -1;
        }
    }

    public String ReadLine() {
        Console.Out.Flush();
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        int c = readByte();
        if (c < 0) return null;
        while (c >= 0 && c != '\n') {
            b.write(c);
            c = readByte();
        }
        String s = new String(b.toByteArray(), StandardCharsets.UTF_8);
        if (s.endsWith("\r")) s = s.substring(0, s.length() - 1);
        return s;
    }

    public int Read() {
        Console.Out.Flush();
        return readByte();
    }

    public int Peek() {
        if (peeked == -2) peeked = readByte();
        return peeked;
    }

    public String ReadToEnd() {
        Console.Out.Flush();
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        int c;
        while ((c = readByte()) >= 0) b.write(c);
        return new String(b.toByteArray(), StandardCharsets.UTF_8);
    }

    public void Dispose() {}
}
