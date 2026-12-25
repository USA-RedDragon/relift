public class Strings {
    public static void main(String[] args) {
        String s = "Hello";
        String t = s + ", " + "world" + '!';
        System.out.println(t);
        System.out.println(t.length() + " " + t.charAt(4) + " " + t.indexOf('o') + " " + t.lastIndexOf('o')
            + " " + t.indexOf("world") + " " + t.indexOf("xyz"));
        System.out.println(t.substring(7) + "|" + t.substring(0, 5) + "|" + t.toUpperCase() + "|" + t.toLowerCase());
        System.out.println(t.startsWith("Hell") + " " + t.endsWith("!") + " " + t.equals("Hello, world!")
            + " " + "abc".compareTo("abd") + " " + "b".compareTo("abc") + " " + "ABC".equalsIgnoreCase("abc"));
        System.out.println("  trim me  ".trim() + "|" + "a-b-c".replace('-', '+') + "|" + "x".concat("yz"));
        System.out.println("hash " + "hello".hashCode() + " " + "".hashCode() + " " + t.hashCode());
        StringBuffer b = new StringBuffer();
        for (int i = 0; i < 10; i++) {
            b.append(i).append(',');
        }
        b.setLength(b.length() - 1);
        System.out.println(b.toString());
        b.reverse();
        System.out.println(b);
        b.insert(0, "start:").append(true).append(3.5).append(7L).append('c').append((Object) null);
        System.out.println(b);
        b.delete(0, 6).deleteCharAt(0);
        System.out.println(b + " " + b.length());
        char[] cs = t.toCharArray();
        System.out.println(new String(cs, 7, 5) + " " + String.valueOf(cs) + " " + String.valueOf(12.0f));
        String u = "caf\u00e9 \u20ac \u4e2d";
        System.out.println(u + " " + u.length());
        String n = null;
        System.out.println("null: " + n);
        String a1 = new String("interned");
        System.out.println((a1 == "interned") + " " + (a1.intern() == "interned") + " " + a1.equals("interned"));
        String big = "";
        for (int i = 0; i < 50; i++) {
            big = big + (char) ('a' + i % 26);
        }
        System.out.println(big);
    }
}
