public class Arrays {
    static void sort(int[] a) {
        for (int i = 1; i < a.length; i++) {
            int v = a[i];
            int j = i - 1;
            while (j >= 0 && a[j] > v) {
                a[j + 1] = a[j];
                j--;
            }
            a[j + 1] = v;
        }
    }

    public static void main(String[] args) {
        int[] a = {5, 3, 9, 1, 7, -2, 0, 8};
        sort(a);
        for (int i = 0; i < a.length; i++) {
            System.out.print(a[i] + " ");
        }
        System.out.println();
        int[][] m = new int[4][5];
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 5; j++) {
                m[i][j] = i * j;
            }
        }
        int sum = 0;
        for (int i = 0; i < m.length; i++) {
            for (int j = 0; j < m[i].length; j++) {
                sum += m[i][j];
            }
        }
        System.out.println("sum " + sum);
        int[][][] cube = new int[2][3][];
        cube[1][2] = new int[] {4, 5, 6};
        System.out.println(cube.length + " " + cube[0].length + " " + (cube[0][0] == null) + " " + cube[1][2][1]);
        String[][] names = {{"a", "b"}, {"c"}};
        System.out.println(names[0][1] + names[1][0] + names.length);
        long[] ls = new long[3];
        ls[1] = 1L << 40;
        double[] ds = {1.5, 2.5};
        byte[] bs = {(byte) 0x80, 0x7f};
        short[] ss = {-1, 300};
        char[] cs = {'x', 'y'};
        boolean[] zs = new boolean[2];
        zs[1] = true;
        float[] fs = {0.5f};
        System.out.println(ls[1] + " " + ds[0] * ds[1] + " " + bs[0] + " " + bs[1] + " " + ss[0] + " " + ss[1]
            + " " + cs[1] + " " + zs[0] + zs[1] + " " + fs[0]);
        int[] src = {1, 2, 3, 4, 5, 6};
        System.arraycopy(src, 0, src, 2, 4);
        for (int i = 0; i < src.length; i++) {
            System.out.print(src[i]);
        }
        System.out.println();
        Object[] objs = new String[2];
        objs[0] = "ok";
        System.out.println(objs[0] + " " + (objs instanceof String[]) + " " + (objs instanceof Object[]));
        int[] cl = (int[]) a.clone();
        cl[0] = 100;
        System.out.println(a[0] + " " + cl[0] + " " + cl.length);
        char[][] grid = new char[3][3];
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++) {
                grid[i][j] = (i + j) % 2 == 0 ? '#' : '.';
            }
            System.out.println(new String(grid[i]));
        }
    }
}
