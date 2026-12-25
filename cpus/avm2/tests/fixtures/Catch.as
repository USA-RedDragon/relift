package {
  public class Catch {
    public function nested(o:Object):int {
      try {
        try {
          o.f();
          return 1;
        } catch (a:ArgumentError) {
          return 2;
        }
      } catch (e:Error) {
        return 3;
      } catch (x:*) {
        return 4;
      }
      return 0;
    }

    public function typed(o:Object):int {
      try {
        o.f();
      } catch (a:ArgumentError) {
        return 2;
      }
      return 1;
    }

    public function bare(o:Object):int {
      o.f();
      return 1;
    }

    public function raise(n:int):int {
      try {
        if (n > 0) {
          throw new ArgumentError("x");
        }
        return 0;
      } catch (e:ArgumentError) {
        return 5;
      }
      return 6;
    }

    public function which(o:Object):Object {
      try {
        o.f();
      } catch (e:Error) {
        return e;
      }
      return null;
    }

    public function rethrow(o:Object):int {
      var r:int = 0;
      try {
        o.f();
        r = 1;
      } finally {
        r += 10;
      }
      return r;
    }
  }
}
