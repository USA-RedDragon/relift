public class Objects {
    interface Shape {
        double area();

        String name();
    }

    interface Named {
        String name();
    }

    static abstract class Base implements Shape, Named {
        static int made;
        protected int id;

        Base() {
            id = ++made;
        }

        public String name() {
            return "shape" + id;
        }

        public String describe() {
            return name() + " area " + area();
        }
    }

    static class Rect extends Base {
        final int w;
        final int h;

        Rect(int w, int h) {
            this.w = w;
            this.h = h;
        }

        public double area() {
            return w * h;
        }

        public String name() {
            return "rect" + id;
        }
    }

    static class Square extends Rect {
        Square(int s) {
            super(s, s);
        }

        public String name() {
            return "square(" + super.name() + ")";
        }

        public String describe() {
            return "[" + super.describe() + "]";
        }
    }

    static class Circle extends Base {
        double r;

        Circle(double r) {
            this.r = r;
        }

        public double area() {
            return 3 * r * r;
        }
    }

    static class Point {
        int x;
        int y;

        Point(int x, int y) {
            this.x = x;
            this.y = y;
        }

        public boolean equals(Object o) {
            if (!(o instanceof Point)) {
                return false;
            }
            Point p = (Point) o;
            return p.x == x && p.y == y;
        }

        public int hashCode() {
            return x * 31 + y;
        }

        public String toString() {
            return "(" + x + "," + y + ")";
        }
    }

    static class Node {
        int value;
        Node next;
    }

    public static void main(String[] args) {
        Shape[] shapes = {new Rect(2, 3), new Square(4), new Circle(1.5), new Rect(1, 1)};
        for (int i = 0; i < shapes.length; i++) {
            Shape s = shapes[i];
            Named n = (Named) s;
            System.out.println(s.name() + " " + n.name() + " " + s.area() + " " + ((Base) s).describe());
        }
        System.out.println("made " + Base.made);
        Point p = new Point(1, 2);
        Point q = new Point(1, 2);
        System.out.println(p + " " + q + " " + (p == q) + " " + p.equals(q) + " " + p.hashCode() + " "
            + p.equals("x"));
        Node head = null;
        for (int i = 0; i < 5; i++) {
            Node n = new Node();
            n.value = i * i;
            n.next = head;
            head = n;
        }
        int total = 0;
        for (Node n = head; n != null; n = n.next) {
            total += n.value;
            System.out.print(n.value + ";");
        }
        System.out.println(" total " + total);
        Object o = new Integer(42);
        System.out.println(o.toString() + " " + o.equals(new Integer(42)) + " " + o.hashCode());
        Object l = new Long(-5L);
        System.out.println(l + " " + new Character('z') + " " + new Boolean(true) + " " + Boolean.FALSE);
        System.out.println(o.getClass().getName() + " " + p.getClass().getName() + " " + new int[0].getClass().getName()
            + " " + new String[0][0].getClass().getName());
    }
}
