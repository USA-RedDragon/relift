package fx;

import java.util.function.IntBinaryOperator;
import java.util.function.Supplier;

public final class Lambdas {
    private Lambdas() {}

    public static int apply(int a, int b) {
        IntBinaryOperator add = (x, y) -> x + y;
        IntBinaryOperator mul = Math::multiplyExact;
        return add.applyAsInt(a, b) + mul.applyAsInt(a, b);
    }

    public static String capture(String s, int n) {
        Supplier<String> sup = () -> s + n;
        return sup.get();
    }
}
