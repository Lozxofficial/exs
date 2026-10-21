import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import java.util.stream.*;

// Standard input, files and directories, then an uncaught exception.
public class Io {
    public static void main(String[] args) throws IOException {
        BufferedReader in = new BufferedReader(new InputStreamReader(System.in));
        String first = in.readLine();
        System.out.println("first: " + first);
        int n = Integer.parseInt(in.readLine().trim());
        long sum = 0;
        StringTokenizer tok = new StringTokenizer(in.readLine());
        for (int i = 0; i < n; i++) sum += Long.parseLong(tok.nextToken());
        System.out.println("sum: " + sum);
        String line;
        int count = 0;
        while ((line = in.readLine()) != null) count += line.length();
        System.out.println("rest chars: " + count);
        Path dir = Files.createTempDirectory("exsio");
        Path f = dir.resolve("data.txt");
        Files.writeString(f, "alpha\nbeta\ngamma\n");
        Files.write(dir.resolve("lines.txt"), List.of("x", "y", "zé"), StandardCharsets.UTF_8);
        System.out.println(Files.readAllLines(f) + " " + Files.exists(f) + " " + Files.size(f) + " " + Files.isDirectory(dir) + " " + f.getFileName() + " " + Files.readString(dir.resolve("lines.txt")).length());
        try (BufferedWriter w = Files.newBufferedWriter(dir.resolve("out.txt"))) {
            for (int i = 0; i < 3; i++) { w.write("row " + i); w.newLine(); }
        }
        try (BufferedReader r = Files.newBufferedReader(dir.resolve("out.txt"))) {
            System.out.println(r.lines().collect(Collectors.joining("|")));
        }
        try (PrintWriter pw = new PrintWriter(new FileWriter(dir.resolve("pw.txt").toString()))) {
            pw.printf("%d %s%n", 7, "seven");
            pw.println(3.5);
        }
        try (Scanner sc = new Scanner(new File(dir.resolve("pw.txt").toString()))) {
            System.out.println(sc.nextInt() + " " + sc.next() + " " + sc.nextDouble());
        }
        try (DataOutputStream out = new DataOutputStream(new BufferedOutputStream(new FileOutputStream(dir.resolve("bin").toFile())))) {
            out.writeInt(0xCAFEBABE); out.writeLong(-2); out.writeDouble(Math.E); out.writeUTF("héllo"); out.writeBoolean(true);
        }
        try (DataInputStream din = new DataInputStream(new FileInputStream(dir.resolve("bin").toFile()))) {
            System.out.println(Integer.toHexString(din.readInt()) + " " + din.readLong() + " " + din.readDouble() + " " + din.readUTF() + " " + din.readBoolean() + " " + din.read());
        }
        byte[] raw = Files.readAllBytes(dir.resolve("bin"));
        System.out.println(raw.length + " " + raw[0] + " " + Arrays.toString(Arrays.copyOf(raw, 4)));
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        try (PrintStream ps = new PrintStream(bos, true, StandardCharsets.UTF_8)) { ps.print("ünï"); ps.print(42); }
        System.out.println(bos.size() + " " + bos.toString(StandardCharsets.UTF_8) + " " + new String(bos.toByteArray(), 0, 2, StandardCharsets.UTF_8) + " " + Arrays.toString("é€".getBytes(StandardCharsets.UTF_8)) + " " + "é".getBytes(StandardCharsets.ISO_8859_1).length);
        Files.createDirectories(dir.resolve("a/b/c"));
        Files.writeString(dir.resolve("a/b/c/deep.txt"), "deep");
        Files.copy(f, dir.resolve("a/copy.txt"));
        Files.move(dir.resolve("a/copy.txt"), dir.resolve("a/moved.txt"));
        try (Stream<Path> walk = Files.walk(dir)) {
            System.out.println(walk.map(p -> dir.relativize(p).toString()).sorted().toList());
        }
        try (Stream<Path> list = Files.list(dir)) {
            System.out.println(list.map(p -> p.getFileName().toString()).sorted().toList());
        }
        try {
            Files.readString(dir.resolve("missing"));
        } catch (NoSuchFileException e) {
            System.out.println("NSFE " + dir.relativize(Path.of(e.getMessage())));
        }
        try {
            new FileInputStream(dir.resolve("missing").toString());
        } catch (FileNotFoundException e) {
            System.out.println("FNFE " + e.getMessage().endsWith("(No such file or directory)"));
        }
        File fd = dir.toFile();
        String[] names = fd.list();
        Arrays.sort(names);
        System.out.println(Arrays.toString(names) + " " + new File(fd, "data.txt").length() + " " + new File(fd, "data.txt").isFile() + " " + new File(fd, "nope").exists());
        Path pp = Paths.get("/usr/lib/../bin/./java");
        System.out.println(pp.normalize() + " " + pp.getParent() + " " + pp.getNameCount() + " " + pp.getName(1) + " " + Path.of("a", "b", "c") + " " + Path.of("rel").isAbsolute() + " " + pp.startsWith("/usr") + " " + Path.of("x.tar.gz").toString().endsWith(".gz"));
        try (Stream<Path> walk = Files.walk(dir)) {
            for (Path p : walk.sorted(Comparator.reverseOrder()).toList()) Files.delete(p);
        }
        System.out.println("cleaned " + Files.exists(dir));
        PrintStream saved = System.out;
        ByteArrayOutputStream captured = new ByteArrayOutputStream();
        System.setOut(new PrintStream(captured, true, StandardCharsets.UTF_8));
        System.out.println("captured line");
        System.setOut(saved);
        InputStream savedIn = System.in;
        System.setIn(new ByteArrayInputStream("from setIn\n".getBytes(StandardCharsets.UTF_8)));
        String fromIn = new BufferedReader(new InputStreamReader(System.in)).readLine();
        System.setIn(savedIn);
        System.out.println("[" + captured.toString(StandardCharsets.UTF_8).trim() + "] [" + fromIn + "]");
        System.out.flush();
        deep(3);
    }

    static void deep(int n) {
        if (n == 0) {
            Map<String, Integer> m = null;
            m.size();
        }
        deep(n - 1);
    }
}
