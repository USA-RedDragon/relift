//! The native methods runtime/cpus/jvm implements (`natives.c`), by
//! `pkg/Cls.name(desc)`, and their C names.

/// Every native method the runtime implements.
pub const NATIVES: &[&str] = &[
    "java/lang/Object.getClass()Ljava/lang/Class;",
    "java/lang/Object.hashCode()I",
    "java/lang/Object.clone()Ljava/lang/Object;",
    "java/lang/Object.notify()V",
    "java/lang/Object.notifyAll()V",
    "java/lang/Object.wait(J)V",
    "java/lang/Class.forName(Ljava/lang/String;)Ljava/lang/Class;",
    "java/lang/Class.newInstance()Ljava/lang/Object;",
    "java/lang/Class.isInstance(Ljava/lang/Object;)Z",
    "java/lang/Class.isInterface()Z",
    "java/lang/Class.isArray()Z",
    "java/lang/Class.getName()Ljava/lang/String;",
    "java/lang/String.intern()Ljava/lang/String;",
    "java/lang/System.arraycopy(Ljava/lang/Object;ILjava/lang/Object;II)V",
    "java/lang/System.currentTimeMillis()J",
    "java/lang/System.identityHashCode(Ljava/lang/Object;)I",
    "java/lang/System.exit(I)V",
    "java/lang/System.write(I[BII)V",
    "java/lang/Runtime.freeMemory()J",
    "java/lang/Runtime.totalMemory()J",
    "java/lang/Runtime.gc()V",
    "java/lang/Thread.start()V",
    "java/lang/Thread.currentThread()Ljava/lang/Thread;",
    "java/lang/Thread.sleep(J)V",
    "java/lang/Thread.yield()V",
    "java/lang/Thread.isAlive()Z",
    "java/lang/Thread.join()V",
    "java/lang/Thread.activeCount()I",
    "java/lang/Math.max(FF)F",
    "java/lang/Math.max(DD)D",
    "java/lang/Math.min(FF)F",
    "java/lang/Math.min(DD)D",
    "java/lang/Math.sqrt(D)D",
    "java/lang/Math.floor(D)D",
    "java/lang/Math.ceil(D)D",
    "java/lang/Math.sin(D)D",
    "java/lang/Math.cos(D)D",
    "java/lang/Math.tan(D)D",
    "java/lang/Float.toString(F)Ljava/lang/String;",
    "java/lang/Float.floatToIntBits(F)I",
    "java/lang/Float.intBitsToFloat(I)F",
    "java/lang/Double.toString(D)Ljava/lang/String;",
    "java/lang/Double.doubleToLongBits(D)J",
    "java/lang/Double.longBitsToDouble(J)D",
];

/// The C name of native `key`: `rljn_` then the key with every byte that
/// is not a letter or digit written as `_xx` in hex.
pub fn symbol(key: &str) -> String {
    let mut s = String::from("rljn_");
    for b in key.bytes() {
        if b.is_ascii_alphanumeric() {
            s.push(b as char);
        } else {
            s.push_str(&format!("_{b:02x}"));
        }
    }
    s
}
