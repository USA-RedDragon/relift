public class Collect {
    static class Node {
        int value;
        int[] payload;
        Node next;

        Node(int value, Node next) {
            this.value = value;
            this.payload = new int[16];
            this.payload[15] = value * 3;
            this.next = next;
        }
    }

    static Node keep;
    static String[] ring = new String[64];

    static int churn(int round) {
        int sum = 0;
        for (int i = 0; i < 2000; i++) {
            StringBuffer b = new StringBuffer();
            b.append("r").append(round).append('-').append(i);
            String s = b.toString();
            byte[] junk = new byte[512 + (i & 255)];
            junk[junk.length - 1] = (byte) i;
            sum += s.length() + junk[junk.length - 1];
            if (i % 97 == 0) {
                ring[(round * 31 + i) & 63] = s;
            }
            if (i % 250 == 0) {
                keep = new Node(round * 10000 + i, keep);
            }
        }
        return sum;
    }

    public static void main(String[] args) {
        long total = 0;
        for (int round = 0; round < 40; round++) {
            total += churn(round);
            if (round % 10 == 9) {
                System.gc();
                System.out.println("round " + round + " total " + total);
            }
        }
        int count = 0;
        long check = 0;
        for (Node n = keep; n != null; n = n.next) {
            count++;
            check += n.value + n.payload[15];
        }
        System.out.println("kept " + count + " check " + check);
        StringBuffer r = new StringBuffer();
        for (int i = 0; i < ring.length; i++) {
            if (ring[i] != null) {
                r.append(ring[i].charAt(ring[i].length() - 1));
            }
        }
        System.out.println("ring " + r);
        int[][] grid = new int[200][];
        for (int k = 0; k < 50; k++) {
            for (int i = 0; i < grid.length; i++) {
                grid[i] = new int[300];
                grid[i][i % 300] = k + i;
            }
        }
        long g = 0;
        for (int i = 0; i < grid.length; i++) {
            g += grid[i][i % 300];
        }
        System.out.println("grid " + g);
    }
}
