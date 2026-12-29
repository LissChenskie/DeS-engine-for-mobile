package io.github.timboat.desrecomp;

/** The floating stick's rules, on a PC: javac -d <out> RunStick.java RunStickTest.java && java -cp <out> io.github.timboat.desrecomp.RunStickTest */
public class RunStickTest {
    static int n;
    static void ok(boolean v, String what) { n++; if (!v) throw new AssertionError(what); }

    public static void main(String[] a) {
        RunStick s = new RunStick();
        s.grab(3, 200, 500);
        ok(s.ax == 128 && s.ay == 128, "centred where the thumb lands");
        s.drag(205, 500, 100, true, 0);
        ok(s.ax == 128, "dead zone");
        s.drag(250, 500, 100, true, 10);
        ok(s.ax > 170 && s.ax < 200 && !s.running, "half tilt walks: " + s.ax);
        s.drag(300, 500, 100, true, 20);
        ok(s.ax == 255 && !s.running, "the ring's edge is full tilt, no run");
        s.drag(340, 500, 100, true, 30);
        ok(!s.running, "a little past the ring: no run yet");
        s.drag(350, 500, 100, true, 40);
        ok(s.running && s.circle(false, 40), "well past it: run");
        s.drag(330, 500, 100, true, 1000);
        ok(s.running, "keeps running on the way back");
        s.drag(300, 500, 100, true, 1010);
        ok(!s.running && !s.circle(false, 1010), "back at the ring: walk");

        s.drag(350, 500, 100, true, 2000);
        s.release(2100);
        ok(s.ax == 128 && s.circle(false, 2100), "a quick flick must not turn into a roll");
        ok(s.nextChange(2100) == 350, "wakes up when the hold is over");
        ok(!s.circle(false, 2450), "and lets go by itself");

        s.grab(1, 0, 0);
        s.drag(170, 0, 100, true, 3000);
        ok(s.circle(false, 3100), "running");
        ok(!s.circle(true, 3200), "circle pressed while running: let go first");
        ok(s.nextChange(3200) == 70, "wakes up for the press");
        ok(s.circle(false, 3280), "a tap already over still presses");
        ok(!s.circle(false, 3380), "and lets go: a roll");
        ok(s.circle(false, 3450), "then the run goes on");
        s.cancel();
        ok(!s.circle(false, 3300) && s.pointer < 0, "cancel lets go of everything");

        s.grab(1, 0, 0);
        s.drag(1000, 0, 100, true, 4000);
        ok(s.ox == 0 && s.oy == 0 && s.running, "the base stays where the thumb landed");
        s.drag(-150, 0, 100, true, 4010);
        ok(s.ox == 0 && s.ax < 5, "and the other side turns round");
        s.cancel();
        s.grab(1, 0, 0);
        s.drag(1000, 0, 100, false, 5000);
        ok(!s.running && s.ax == 255 && s.ox == 0, "run switched off");
        System.out.println(n + " checks passed");
    }
}
