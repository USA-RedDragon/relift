package {
  public class Hello {
    public function Hello() {
      var s:int = 0;
      for (var i:int = 0; i < 10; i++) { s += i * 3; }
      try { throw new Error("x"); } catch (e:Error) { s += 1; }
      switch (s % 4) { case 0: s++; break; case 1: s--; break; default: s = 0; }
      var o:Object = {a: 1, b: "two"};
      for (var k:String in o) { trace(k, o[k]); }
      trace("sum", s);
    }
  }
}
