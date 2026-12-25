package oracle;

import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/** Runs every public static method of the classes named on the command line on edge inputs and prints one JSON case per line. Part of relift, MIT. */
public final class Oracle {
    private Oracle() {}

    static final int[] INTS = {0, 1, -1, 2, 7, -7, 31, 32, 33, 63, 64, 65, 255, 256, 0x7fff, -0x8000, 65535, 1000, -1000,
        123456789, Integer.MAX_VALUE, Integer.MIN_VALUE, Integer.MIN_VALUE + 1};
    static final long[] LONGS = {0L, 1L, -1L, 2L, 63L, 64L, -3L, 0x7fffffffL, 0x80000000L, -0x80000000L, 0x123456789abcdefL,
        Long.MAX_VALUE, Long.MIN_VALUE, Long.MIN_VALUE + 1};
    static final float[] FLOATS = {0f, -0f, 1f, -1f, 1.5f, -2.5f, 3.4028235e38f, -3.4028235e38f, Float.MIN_VALUE,
        -Float.MIN_VALUE, 1.17549435e-38f, 5.877472e-39f, Float.NaN, Float.POSITIVE_INFINITY, Float.NEGATIVE_INFINITY,
        2.14748365e9f, -2.14748365e9f, 9.223372e18f, 1e10f, 0.1f};
    static final double[] DOUBLES = {0d, -0d, 1d, -1d, 1.5d, -2.5d, Double.MAX_VALUE, -Double.MAX_VALUE, Double.MIN_VALUE,
        -Double.MIN_VALUE, 2.2250738585072014e-308, 1.1125369292536007e-308, Double.NaN, Double.POSITIVE_INFINITY,
        Double.NEGATIVE_INFINITY, 2147483647.5d, -2147483648.5d, 9.223372036854775807e18d, 1e300d, 0.1d};

    static List<Object> values(Class<?> c) {
        List<Object> v = new ArrayList<>();
        if (c == int.class) for (int x : INTS) v.add(x);
        if (c == long.class) for (long x : LONGS) v.add(x);
        if (c == float.class) for (float x : FLOATS) v.add(x);
        if (c == double.class) for (double x : DOUBLES) v.add(x);
        return v;
    }

    static List<Object> pairValues(Class<?> c) {
        List<Object> v = new ArrayList<>();
        int[] ints = {0, 1, -1, 7, -7, 31, 32, 33, 65, Integer.MAX_VALUE, Integer.MIN_VALUE, Integer.MIN_VALUE + 1, 123456789};
        long[] longs = {0L, 1L, -1L, 63L, 64L, -3L, 0x80000000L, Long.MAX_VALUE, Long.MIN_VALUE, 0x123456789abcdefL};
        float[] floats = {0f, -0f, 1f, -2.5f, 3.4028235e38f, Float.MIN_VALUE, 1.17549435e-38f, Float.NaN,
            Float.POSITIVE_INFINITY, Float.NEGATIVE_INFINITY, 2.14748365e9f, 0.1f, 7f, -1f};
        double[] doubles = {0d, -0d, 1d, -2.5d, Double.MAX_VALUE, Double.MIN_VALUE, 2.2250738585072014e-308, Double.NaN,
            Double.POSITIVE_INFINITY, Double.NEGATIVE_INFINITY, 9.223372036854775807e18d, 0.1d, 7d, -1d};
        if (c == int.class) for (int x : ints) v.add(x);
        if (c == long.class) for (long x : longs) v.add(x);
        if (c == float.class) for (float x : floats) v.add(x);
        if (c == double.class) for (double x : doubles) v.add(x);
        return v;
    }

    static String bits(Object o, boolean canonical) {
        if (o instanceof Integer) return String.format(Locale.ROOT, "%08x", (Integer) o);
        if (o instanceof Long) return String.format(Locale.ROOT, "%016x", (Long) o);
        if (o instanceof Float) {
            float f = (Float) o;
            return String.format(Locale.ROOT, "%08x", canonical ? Float.floatToIntBits(f) : Float.floatToRawIntBits(f));
        }
        double d = (Double) o;
        return String.format(Locale.ROOT, "%016x", canonical ? Double.doubleToLongBits(d) : Double.doubleToRawLongBits(d));
    }

    static void emit(String cls, Method m, Object[] args) throws Exception {
        String r;
        try {
            r = bits(m.invoke(null, args), true);
        } catch (java.lang.reflect.InvocationTargetException e) {
            if (!(e.getCause() instanceof ArithmeticException)) throw e;
            r = "div0";
        }
        StringBuilder a = new StringBuilder();
        for (int i = 0; i < args.length; i++) {
            if (i > 0) a.append(',');
            a.append('"').append(bits(args[i], false)).append('"');
        }
        System.out.println("{\"c\":\"" + cls + "\",\"m\":\"" + m.getName() + "\",\"a\":[" + a + "],\"r\":\"" + r + "\"}");
    }

    public static void main(String[] argv) throws Exception {
        for (String name : argv) {
            Class<?> k = Class.forName(name);
            String cls = name.replace('.', '/');
            List<Method> ms = new ArrayList<>();
            for (Method m : k.getDeclaredMethods()) {
                if (Modifier.isPublic(m.getModifiers()) && Modifier.isStatic(m.getModifiers())) ms.add(m);
            }
            ms.sort((x, y) -> x.getName().compareTo(y.getName()));
            for (Method m : ms) {
                Class<?>[] p = m.getParameterTypes();
                if (p.length == 0) {
                    emit(cls, m, new Object[0]);
                } else if (p.length == 1) {
                    for (Object x : values(p[0])) emit(cls, m, new Object[] {x});
                } else if (p.length == 2) {
                    for (Object x : pairValues(p[0])) for (Object y : pairValues(p[1])) emit(cls, m, new Object[] {x, y});
                } else {
                    List<Object> a = values(p[0]), b = values(p[1]), c = values(p[2]);
                    List<Object> d = p.length > 3 ? values(p[3]) : List.of(0);
                    for (int i = 0; i < a.size(); i++) {
                        Object[] args = p.length > 3
                            ? new Object[] {a.get(i), b.get(i % b.size()), c.get(i % c.size()), d.get(i % d.size())}
                            : new Object[] {a.get(i % a.size()), b.get(i % b.size()), c.get(i % c.size())};
                        emit(cls, m, args);
                    }
                }
            }
        }
    }
}
