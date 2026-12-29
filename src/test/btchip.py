"""Runs btchip (built with ROOT="root" and NO_KERNEL) against a pretend chip on
a pseudo-terminal: the order it starts in, every part of the firmware, other
Kindle firmware, where it must touch nothing, chips that don't answer or refuse, and being told to stop at any moment.
Usage: btchip.py BTCHIP SCRATCH_DIR"""
import multiprocessing, os, pty, signal, struct, subprocess, sys, threading, time

exe, work = os.path.abspath(sys.argv[1]), sys.argv[2]
P = "root/proc/bluetooth/"; DRV = "root/sys/bus/platform/drivers/imx-uart/"
CONTROLS = [P + "btenable", P + "sleep/uart_clk", P + "sleep/btwake", DRV + "bind", DRV + "unbind"]

VERSION = "System Software Version: 042-juno_1204_moonshine_rex-360278\nTue Feb  4 10:36:09 UTC 2020\n"

def refused(name, version):
    os.makedirs(f"{work}/{name}"); os.chdir(f"{work}/{name}")
    for d in (P + "sleep", DRV, "root/dev", "root/proc/1/root/etc"): os.makedirs(d)
    for f in CONTROLS: open(f, "w").close()
    for f in ("ttymxc0", "ttymxc2"): os.mkfifo("root/dev/" + f) # opening one would show, by blocking or in the listing
    if version is not None: open("root/proc/1/root/etc/version.txt", "w").write(version)
    for args in (["fw", "ready"], ["check"]):
        p = subprocess.run([exe] + args, capture_output=True, text=True, timeout=2)
        assert p.returncode == 3 and "only for" in p.stderr, (name, args, p)
    assert not any(os.path.getsize(f) for f in CONTROLS) and not os.path.exists("ready"), (name, "touched the chip")

def trial(name, mode="", stop_after=None):
    os.makedirs(f"{work}/{name}"); os.chdir(f"{work}/{name}")
    for d in (P + "sleep", DRV, "root/dev"): os.makedirs(d)
    for f in CONTROLS + ["root/dev/ttymxc0"]: open(f, "w").close()
    os.makedirs("root/proc/1/root/etc"); open("root/proc/1/root/etc/version.txt", "w").write(VERSION)
    assert subprocess.run([exe, "check"]).returncode == 0, "refuses the firmware it is for"
    open("root/proc/bt_mac_addr", "w").write("0A1B2C3D4E5F\n")
    fw = [(0xFC4C, bytes([i]) * (i % 200)) for i in range(60)] + [(0xFC4E, b"\xff" * 4)]
    open("fw", "wb").write(b"".join(struct.pack("<HB", o, len(d)) + d for o, d in fw))
    m, s = pty.openpty(); os.symlink(os.ttyname(s), "root/dev/ttymxc2")
    got, first = [], []
    def chip():
        b = b""
        while True:
            try: b += os.read(m, 4096)
            except OSError: return
            while len(b) >= 4 and len(b) >= 4 + b[3]:
                op, d = struct.unpack_from("<H", b, 1)[0], b[4:4 + b[3]]; b = b[4 + len(d):]
                if not first: first.append([open(f).read() for f in CONTROLS])
                got.append((op, d))
                if mode == "silent" or (mode == "stall" and len(got) > 20): continue
                refuse = mode == "refuse" and len(got) == 30
                r = b"\1" + struct.pack("<H", op) + (b"\x0c" if refuse else b"\0")
                if mode == "noise": r = b"\0\xff\4\x0f\4\0\1\0\0\4\x0e" + bytes([len(r)]) + r
                else: r = b"\4\x0e" + bytes([len(r)]) + r
                for i in range(0, len(r), 3): os.write(m, r[i:i + 3])
    threading.Thread(target=chip, daemon=True).start()
    p = subprocess.Popen([exe, "fw", "ready"], stderr=subprocess.PIPE, text=True)
    end = time.time() + 12; ready = False
    while time.time() < end and p.poll() is None:
        ready = os.path.exists("ready")
        begun = open(CONTROLS[1]).read() # stopped before this, it has touched nothing
        if ready or (stop_after is not None and begun and len(got) >= stop_after): break
        time.sleep(0.01)
    t = time.time()
    if p.poll() is None: p.send_signal(signal.SIGTERM)
    err = p.communicate(timeout=5)[1].strip(); took = time.time() - t
    off = [open(f).read() for f in CONTROLS[:2]]
    # Files, unlike /proc, keep what was there: only the first characters count.
    assert off[0][:1] == "0" and off[1][:1] == "0", (name, "left on", off)
    assert took < 1.5, (name, "slow to stop", took)
    os.close(m); os.close(s)
    return ready, p.returncode, got, first, err, fw

def run(case):
    mode, says, n = case
    if says == "firmware": refused(mode, n)
    elif n is not None:
        ready, rc, *_ = trial(f"stop{n}", "", n)
        assert not ready and rc == 1, ("stopped early", n, rc)
    elif says:
        ready, rc, got, first, err, _ = trial(mode, mode)
        assert not ready and rc == 1 and says in err, (mode, rc, err)
    else:
        ready, rc, got, first, err, fw = trial("good" + mode, mode)
        assert ready and rc == 0 and not err, (mode, rc, err)
        assert first[0] == ["1\n", "1\n", "0\n", "2034000.serial\n", "2034000.serial\n"], first
        ops = [o for o, _ in got]
        assert ops[:3] == [0x0C03, 0xFC18, 0xFC2E] and got[3:3 + len(fw)] == fw, "the firmware arrives whole"
        assert ops[3 + len(fw):] == [0x0C03, 0xFC18, 0xFC01, 0x0C03]
        assert got[-2][1] == bytes.fromhex("5F4E3D2C1B0A"), "its own address"
    return 1

if __name__ == "__main__":
    work = os.path.abspath(work)
    cases = [("", "", None), ("noise", "", None), ("silent", "doesn't answer", None), ("refuse", "refused", None),
             ("stall", "no answer", None)] + [("", "", n) for n in (0, 1, 10, 50)]
    cases += [("newer", "firmware", VERSION.replace("360278", "3602780")), ("other", "firmware", VERSION.replace("1204", "1218").replace("360278", "397165")),
              ("board", "firmware", VERSION.replace("_rex-", "_zelda-")), ("empty", "firmware", ""), ("none", "firmware", None)]
    with multiprocessing.get_context("fork").Pool(len(cases)) as pool:
        print("PASS btchip:", sum(pool.map(run, cases, 1)), "runs")
