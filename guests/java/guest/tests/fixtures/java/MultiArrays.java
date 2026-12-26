import java.lang.reflect.Array;

public class MultiArrays {
    static void show(String what, Throwable t) {
        System.out.println(what + " " + t.getClass().getName() + " " + t.getMessage());
    }

    static String row(int[] r) {
        StringBuffer b = new StringBuffer("[");
        for (int i = 0; i < r.length; i++) {
            if (i > 0) {
                b.append(',');
            }
            b.append(r[i]);
        }
        return b.append(']').toString();
    }

    public static void main(String[] args) {
        int[][] grid = new int[3][4];
        for (int i = 0; i < grid.length; i++) {
            for (int j = 0; j < grid[i].length; j++) {
                grid[i][j] = i * 10 + j;
            }
        }
        for (int i = 0; i < grid.length; i++) {
            System.out.println("grid " + i + " " + row(grid[i]));
        }
        System.out.println(grid.getClass().getName() + " " + grid[0].getClass().getName());

        long[][][] cube = new long[2][3][4];
        long sum = 0;
        for (int i = 0; i < 2; i++) {
            for (int j = 0; j < 3; j++) {
                for (int k = 0; k < 4; k++) {
                    cube[i][j][k] = (long) i << 40 | j << 8 | k;
                    sum += cube[i][j][k];
                }
            }
        }
        System.out.println("cube " + sum + " " + cube.getClass().getName() + " " + cube[1][2].length);

        long[][][] partial = new long[2][][];
        System.out.println("partial " + partial.length + " " + (partial[0] == null));
        partial[1] = new long[5][];
        System.out.println("partial " + partial[1].length + " " + (partial[1][4] == null));

        int[][] ragged = new int[4][];
        for (int i = 0; i < ragged.length; i++) {
            ragged[i] = new int[i + 1];
            for (int j = 0; j <= i; j++) {
                ragged[i][j] = (i == j || j == 0) ? 1 : ragged[i - 1][j - 1] + ragged[i - 1][j];
            }
            System.out.println("ragged " + row(ragged[i]));
        }

        String[][] words = new String[2][3];
        words[0][0] = "a";
        words[1][2] = "z";
        System.out.println("words " + words[0][0] + words[0][1] + words[1][2] + " " + words.getClass().getName());
        Object[][] objs = {{"x", new Integer(1)}, {null}};
        System.out.println("objs " + objs.length + " " + objs[0].length + " " + objs[1].length + " " + objs[0][1]);

        try {
            int[][] bad = new int[2][-1];
            System.out.println("no " + bad.length);
        } catch (NegativeArraySizeException e) {
            show("multianewarray", e);
        }

        System.out.println(Integer.TYPE.getName() + " " + Long.TYPE.getName() + " " + Boolean.TYPE.getName() + " "
                + Byte.TYPE.getName() + " " + Character.TYPE.getName() + " " + Short.TYPE.getName() + " "
                + Float.TYPE.getName() + " " + Double.TYPE.getName() + " " + Void.TYPE.getName());
        System.out.println(Integer.TYPE.toString() + " " + Integer.TYPE.isPrimitive() + " " + Integer.TYPE.isArray()
                + " " + Integer.TYPE.isInterface() + " " + Void.TYPE.isPrimitive());
        System.out.println(Integer.TYPE == Integer.TYPE);
        System.out.println(Integer.TYPE == Long.TYPE);
        System.out.println(grid.getClass().isPrimitive());

        int[] one = (int[]) Array.newInstance(Integer.TYPE, 5);
        one[4] = 9;
        System.out.println("one " + row(one) + " " + Array.getLength(one));
        String[] strs = (String[]) Array.newInstance("".getClass(), 2);
        strs[1] = "s";
        System.out.println("strs " + strs[0] + " " + strs[1] + " " + strs.getClass().getName());
        int[][] rows = (int[][]) Array.newInstance(one.getClass(), 3);
        System.out.println("rows " + rows.length + " " + (rows[2] == null) + " " + rows.getClass().getName());

        int[][] dm = (int[][]) Array.newInstance(Integer.TYPE, new int[] {2, 3});
        dm[1][2] = 7;
        System.out.println("dm " + row(dm[0]) + row(dm[1]) + " " + dm.getClass().getName());
        long[][][] dl = (long[][][]) Array.newInstance(Long.TYPE, new int[] {2, 2, 3});
        dl[1][1][2] = 1L << 40;
        System.out.println("dl " + dl.length + dl[0].length + dl[1][1].length + " " + dl[1][1][2]);
        String[][] ds = (String[][]) Array.newInstance("".getClass(), new int[] {2, 1});
        System.out.println("ds " + ds.length + " " + ds[1].length + " " + ds[1][0] + " " + ds.getClass().getName());
        long[][][] dp = (long[][][]) Array.newInstance(new long[0][].getClass(), new int[] {3});
        System.out.println("dp " + dp.length + " " + (dp[0] == null) + " " + dp.getClass().getName());
        int[][] dz = (int[][]) Array.newInstance(Integer.TYPE, new int[] {0, 4});
        System.out.println("dz " + dz.length + " " + Array.getLength(dz));

        Object[] probes = {one, strs, dm, dl, new char[7], new Object[0]};
        for (int i = 0; i < probes.length; i++) {
            System.out.println("length " + Array.getLength(probes[i]));
        }

        try {
            Array.newInstance(null, 1);
        } catch (NullPointerException e) {
            System.out.println("null type NPE");
        }
        try {
            Array.newInstance(Integer.TYPE, null);
        } catch (NullPointerException e) {
            System.out.println("null dims NPE");
        }
        try {
            Array.newInstance(Void.TYPE, 1);
        } catch (IllegalArgumentException e) {
            System.out.println("void IAE");
        }
        try {
            Array.newInstance(Void.TYPE, new int[] {1, 2});
        } catch (IllegalArgumentException e) {
            System.out.println("void dims IAE");
        }
        try {
            Array.newInstance(Integer.TYPE, new int[0]);
        } catch (IllegalArgumentException e) {
            show("empty dims", e);
        }
        try {
            Array.newInstance(Integer.TYPE, -3);
        } catch (NegativeArraySizeException e) {
            show("negative", e);
        }
        try {
            Array.newInstance(Integer.TYPE, new int[] {2, -2});
        } catch (NegativeArraySizeException e) {
            System.out.println("negative dims NegativeArraySizeException");
        }
        try {
            Array.getLength(null);
        } catch (NullPointerException e) {
            System.out.println("getLength NPE");
        }
        try {
            Array.getLength("not an array");
        } catch (IllegalArgumentException e) {
            show("getLength", e);
        }
    }
}
