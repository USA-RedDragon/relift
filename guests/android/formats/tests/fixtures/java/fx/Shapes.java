package fx;

public final class Shapes {
    private Shapes() {}

    public interface Shape {
        int sides();

        default String label() {
            return "shape" + sides();
        }
    }

    public static abstract class Base implements Shape, Comparable<Base> {
        protected final int id;
        private static int next = 1;

        protected Base() {
            this.id = next++;
        }

        @Override
        public int compareTo(Base o) {
            return Integer.compare(id, o.id);
        }
    }

    public static final class Triangle extends Base {
        @Override
        public int sides() {
            return 3;
        }
    }

    public static final class Square extends Base {
        @Override
        public int sides() {
            return 4;
        }

        @Override
        public String label() {
            return "square";
        }
    }

    public class Inner {
        public int outerValue() {
            return value + 1;
        }
    }

    private int value = 41;

    public Inner inner() {
        return new Inner();
    }

    public Shape anonymous() {
        return new Shape() {
            @Override
            public int sides() {
                return value;
            }
        };
    }

    public static int total(Shape[] shapes) {
        int t = 0;
        for (Shape s : shapes) t += s.sides();
        return t;
    }
}
