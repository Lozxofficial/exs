// The smallest check: the boot test runs this one on exs too.
public class Hello {
    record Greeting(String who, int times) {}

    public static void main(String[] args) {
        var g = new Greeting(args.length > 0 ? args[0] : "exs", 3);
        for (int i = 1; i <= g.times(); i++) System.out.println("Hello, " + g.who() + "! (" + i + ")");
        System.out.println(java.util.stream.IntStream.rangeClosed(1, 10).sum() + " " + g);
    }
}
