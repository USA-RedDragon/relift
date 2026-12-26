// Compile with:
// java -jar tools/asc/asc.jar -import <playerglobal.abc> -swf Test,100,100 Test.as
package {
	import flash.display.Sprite;

	public class Test extends Sprite {
		public function Test() {
			trace("answer: " + answer(1));
			try {
				fails();
				trace("fails: returned");
			} catch (e:*) {
				trace("fails: caught " + e);
			}
		}

		public function answer(x:int):int {
			return x + 1;
		}

		public function fails():void {
			trace("fails: bytecode");
		}
	}
}
