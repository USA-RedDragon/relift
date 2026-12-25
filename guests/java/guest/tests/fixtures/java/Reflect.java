public class Reflect {
    public static class Plugin {
        public Plugin() {
            System.out.println("Plugin constructed");
        }

        public String toString() {
            return "I am the plugin";
        }
    }

    public static class Second extends Plugin {
        static {
            System.out.println("Second initialized");
        }

        public String toString() {
            return "second " + super.toString();
        }
    }

    public static abstract class Abs {
    }

    public static void main(String[] args) throws Exception {
        String[] names = {"Reflect$Plugin", "Reflect$Second", "java.lang.StringBuffer", "NoSuchClass", "Reflect$Abs"};
        for (int i = 0; i < names.length; i++) {
            try {
                Class c = Class.forName(names[i]);
                System.out.println("found " + c.getName() + " " + c.isInterface());
                Object o = c.newInstance();
                System.out.println("made " + o.toString() + " " + c.isInstance(o));
            } catch (ClassNotFoundException e) {
                System.out.println("CNFE " + e.getMessage());
            } catch (InstantiationException e) {
                System.out.println("IE " + e.getClass().getName());
            }
        }
        Class r = Class.forName("java.lang.Runnable");
        System.out.println(r.getName() + " " + r.isInterface() + " " + r.toString());
        System.out.println(new Plugin().getClass() == Class.forName("Reflect$Plugin"));
    }
}
