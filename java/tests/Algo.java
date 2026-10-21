import java.util.*;
import java.util.stream.*;

// Typical small programs: reads a graph and queries from standard input with
// Scanner, then runs searches, dynamic programming and sorting.
public class Algo {
    record Edge(int to, int w) {}

    static long[] dijkstra(List<List<Edge>> g, int src) {
        long[] dist = new long[g.size()];
        Arrays.fill(dist, Long.MAX_VALUE);
        dist[src] = 0;
        PriorityQueue<long[]> pq = new PriorityQueue<>(Comparator.comparingLong(a -> a[0]));
        pq.add(new long[]{0, src});
        while (!pq.isEmpty()) {
            long[] cur = pq.poll();
            int u = (int) cur[1];
            if (cur[0] > dist[u]) continue;
            for (Edge e : g.get(u)) {
                long nd = dist[u] + e.w();
                if (nd < dist[e.to()]) {
                    dist[e.to()] = nd;
                    pq.add(new long[]{nd, e.to()});
                }
            }
        }
        return dist;
    }

    static int lcs(String a, String b) {
        int[][] dp = new int[a.length() + 1][b.length() + 1];
        for (int i = 1; i <= a.length(); i++)
            for (int j = 1; j <= b.length(); j++)
                dp[i][j] = a.charAt(i - 1) == b.charAt(j - 1) ? dp[i - 1][j - 1] + 1 : Math.max(dp[i - 1][j], dp[i][j - 1]);
        return dp[a.length()][b.length()];
    }

    static List<Integer> sieve(int n) {
        boolean[] comp = new boolean[n + 1];
        List<Integer> primes = new ArrayList<>();
        for (int i = 2; i <= n; i++) {
            if (comp[i]) continue;
            primes.add(i);
            for (long j = (long) i * i; j <= n; j += i) comp[(int) j] = true;
        }
        return primes;
    }

    static void permute(String prefix, String rest, List<String> out) {
        if (rest.isEmpty()) out.add(prefix);
        for (int i = 0; i < rest.length(); i++)
            permute(prefix + rest.charAt(i), rest.substring(0, i) + rest.substring(i + 1), out);
    }

    static int nQueens(int n, int row, int cols, int d1, int d2) {
        if (row == n) return 1;
        int count = 0;
        for (int c = 0; c < n; c++) {
            if ((cols >> c & 1) != 0 || (d1 >> (row + c) & 1) != 0 || (d2 >> (row - c + n) & 1) != 0) continue;
            count += nQueens(n, row + 1, cols | 1 << c, d1 | 1 << (row + c), d2 | 1 << (row - c + n));
        }
        return count;
    }

    public static void main(String[] args) {
        Scanner in = new Scanner(System.in);
        int n = in.nextInt(), m = in.nextInt();
        List<List<Edge>> g = new ArrayList<>();
        for (int i = 0; i < n; i++) g.add(new ArrayList<>());
        for (int i = 0; i < m; i++) {
            int a = in.nextInt(), b = in.nextInt(), w = in.nextInt();
            g.get(a).add(new Edge(b, w));
            g.get(b).add(new Edge(a, w));
        }
        long[] d = dijkstra(g, 0);
        System.out.println("dist " + Arrays.stream(d).mapToObj(x -> x == Long.MAX_VALUE ? "inf" : String.valueOf(x)).collect(Collectors.joining(" ")));
        int q = in.nextInt();
        in.nextLine();
        for (int i = 0; i < q; i++) {
            String[] parts = in.nextLine().split(" ");
            System.out.println("lcs(" + parts[0] + ", " + parts[1] + ") = " + lcs(parts[0], parts[1]));
        }
        List<Integer> primes = sieve(2_000_000);
        System.out.println(primes.size() + " primes, last " + primes.get(primes.size() - 1) + ", sum " + primes.stream().mapToLong(Integer::longValue).sum());
        List<String> perms = new ArrayList<>();
        permute("", "abcdefg", perms);
        Collections.sort(perms, Comparator.reverseOrder());
        System.out.println(perms.size() + " " + perms.get(0) + " " + perms.get(perms.size() - 1) + " " + new HashSet<>(perms).size());
        System.out.println("queens(10) = " + nQueens(10, 0, 0, 0, 0));
        Random r = new Random(12345);
        int[] big = new int[300_000];
        for (int i = 0; i < big.length; i++) big[i] = r.nextInt(1_000_000);
        int[] sorted = big.clone();
        Arrays.sort(sorted);
        Integer[] boxed = Arrays.stream(big).boxed().toArray(Integer[]::new);
        Arrays.sort(boxed, Comparator.reverseOrder());
        System.out.println(sorted[0] + " " + sorted[150_000] + " " + sorted[299_999] + " " + boxed[0] + " " + boxed[299_999]);
        Map<Integer, Long> buckets = Arrays.stream(big).boxed().collect(Collectors.groupingBy(x -> x / 100_000, TreeMap::new, Collectors.counting()));
        System.out.println(buckets);
        StringBuilder sb = new StringBuilder();
        long h = 0;
        for (int i = 0; i < 100_000; i++) {
            String s = Integer.toString(i, 36);
            h = h * 31 + s.hashCode();
            if (i % 20_000 == 0) sb.append(s).append(' ');
        }
        System.out.println(sb + "" + h);
        double x = 0;
        for (int i = 1; i <= 2_000_000; i++) x += Math.sin(i) / i;
        System.out.printf("series %.12f%n", x);
    }
}
