package {
  public class Flow {
    private var items:Array = [];
    public function Flow() {
      var total:Number = 0;
      var i:int = 0;
      while (i < 20) {
        if (i % 3 == 0) { total += i; } else if (i % 5 == 0) { total -= 1; } else { total *= 1.5; }
        i++;
      }
      do { total -= 2; } while (total > 100);
      try {
        try { items.push(total); throw new ArgumentError("inner"); }
        catch (a:ArgumentError) { items.push(a.message); }
        finally { items.push("finally"); }
      } catch (e:Error) { items.push(e.message); }
      for each (var v:* in items) { trace(v); }
      switch (int(total) & 7) {
        case 0: case 1: trace("low"); break;
        case 2: trace("two");
        case 3: trace("three"); break;
        case 6: trace("six"); break;
        default: trace("other");
      }
      var f:Function = function(x:int, ...rest):int { return x + rest.length; };
      trace(f(1, 2, 3), "k" in {k: 1}, delete items[0]);
      with (items) { trace(length); }
      var ns:Namespace = new Namespace("urn:x");
      var o:Object = {};
      o[ns::["n"]] = 1;
      trace(o.ns::n, total > 3 ? "big" : "small");
    }
  }
}
