public class Threads {
    static final Object lock = new Object();
    static int shared;

    static class Counter {
        int n;

        synchronized void inc() {
            n++;
        }
    }

    static class Worker extends Thread {
        final int id;
        final int rounds;
        final Counter counter;
        int mine;
        boolean sawSelf;

        Worker(int id, int rounds, Counter counter) {
            super("worker" + id);
            this.id = id;
            this.rounds = rounds;
            this.counter = counter;
        }

        public void run() {
            sawSelf = Thread.currentThread() == this;
            for (int i = 0; i < rounds; i++) {
                synchronized (lock) {
                    shared++;
                }
                counter.inc();
                mine += id;
                if (i % 97 == 0) {
                    Thread.yield();
                }
            }
        }
    }

    static class Buffer {
        final int[] items = new int[3];
        int head;
        int count;
        boolean done;

        synchronized void put(int v) throws InterruptedException {
            while (count == items.length) {
                wait();
            }
            items[(head + count) % items.length] = v;
            count++;
            notifyAll();
        }

        synchronized void finish() {
            done = true;
            notifyAll();
        }

        synchronized int take() throws InterruptedException {
            while (count == 0) {
                if (done) {
                    return -1;
                }
                wait();
            }
            int v = items[head];
            head = (head + 1) % items.length;
            count--;
            notifyAll();
            return v;
        }
    }

    static class Consumer extends Thread {
        final Buffer buf;
        long sum;
        int taken;
        int last = -1;
        boolean ordered = true;

        Consumer(Buffer buf) {
            this.buf = buf;
        }

        public void run() {
            try {
                for (;;) {
                    int v = buf.take();
                    if (v < 0) {
                        return;
                    }
                    if (v <= last) {
                        ordered = false;
                    }
                    last = v;
                    sum += v;
                    taken++;
                }
            } catch (InterruptedException e) {
                sum = -1;
            }
        }
    }

    static volatile boolean flag;
    static volatile int spins;

    public static void main(String[] args) throws Exception {
        Counter counter = new Counter();
        Worker[] ws = new Worker[4];
        for (int i = 0; i < ws.length; i++) {
            ws[i] = new Worker(i + 1, 500 + 250 * i, counter);
        }
        System.out.println("alive before start " + ws[0].isAlive());
        ws[3].setPriority(7);
        System.out.println("priority " + ws[3].getPriority() + " " + ws[3].getName());
        for (int i = 0; i < ws.length; i++) {
            ws[i].start();
        }
        for (int i = 0; i < ws.length; i++) {
            ws[i].join();
            System.out.println(ws[i].getName() + " mine " + ws[i].mine + " self " + ws[i].sawSelf + " alive "
                    + ws[i].isAlive());
        }
        System.out.println("shared " + shared + " counter " + counter.n);

        try {
            ws[0].start();
            System.out.println("restart allowed");
        } catch (IllegalThreadStateException e) {
            System.out.println("restart IllegalThreadStateException");
        }

        Buffer buf = new Buffer();
        Consumer c1 = new Consumer(buf);
        c1.start();
        for (int v = 1; v <= 200; v++) {
            buf.put(v);
        }
        buf.finish();
        c1.join();
        System.out.println("consumed " + c1.taken + " sum " + c1.sum + " ordered " + c1.ordered);

        final String[] how = new String[1];
        Thread sleeper = new Thread(new Runnable() {
            public void run() {
                try {
                    Thread.sleep(100000);
                    how[0] = "slept";
                } catch (InterruptedException e) {
                    how[0] = "interrupted";
                }
            }
        });
        sleeper.start();
        sleeper.interrupt();
        sleeper.join();
        System.out.println("sleeper " + how[0]);

        final Object gate = new Object();
        final String[] waited = new String[1];
        Thread waiter = new Thread() {
            public void run() {
                synchronized (gate) {
                    try {
                        gate.wait();
                        waited[0] = "notified";
                    } catch (InterruptedException e) {
                        waited[0] = "interrupted";
                    }
                }
            }
        };
        waiter.start();
        waiter.interrupt();
        waiter.join();
        System.out.println("waiter " + waited[0]);

        Thread spinner = new Thread() {
            public void run() {
                int n = 0;
                while (!flag) {
                    n++;
                }
                spins = n > 0 ? 1 : 0;
            }
        };
        spinner.start();
        Thread.yield();
        flag = true;
        spinner.join();
        System.out.println("spinner stopped");

        Thread thrower = new Thread() {
            public void run() {
                throw new RuntimeException("uncaught in thread");
            }
        };
        thrower.start();
        thrower.join();
        System.out.println("after uncaught alive " + thrower.isAlive());

        final int[] late = new int[1];
        Thread last = new Thread() {
            public void run() {
                try {
                    Thread.sleep(20);
                } catch (InterruptedException e) {
                    return;
                }
                synchronized (lock) {
                    late[0] = shared;
                }
                System.out.println("last thread ran " + late[0]);
            }
        };
        last.start();
        System.out.println("main returns");
    }
}
