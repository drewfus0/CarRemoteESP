"""Log the board's current draw with a Nordic PPK2 in source-meter mode (or, with --ampere, in
ampere-meter mode in series with a real battery).

The PPK2 replaces the 18650: VOUT -> battery holder +, GND -> battery holder -. USB unplugged.

  tools/.venv/Scripts/python tools/ppk_log.py --label baseline --minutes 10

Writes tools/ppk_runs/<time>-<label>.csv (one row per 100 ms: mean and max current in mA)
and prints a 10 s live line plus a summary at the end (or on Ctrl-C):
sleep floor, each wake (start, length, charge), and the average over the run.
"""
import argparse
import csv
import datetime as dt
import os
import statistics
import sys
import time
from collections import Counter

from ppk2_api.ppk2_api import PPK2_MP

BIN_S = 0.1          # CSV resolution
# Logic port (fw 0.19+, docs/ppk2_logic_pinout.csv): D0-D3 = status LED phase code, D4 = motion
# INT (active low), D5 = modem RI (pulses low). docs/ppk2_phase_codes.csv has the codes.
# D6 = GNSS on, D7 = Wi-Fi radio on (firmware after 0.26; high while on, so they overlap the phase).
PHASES = ["Off", "Boot", "Wifi", "Lte", "Gnss", "Send", "Ota", "Live", "Ok", "OkCell", "Queued",
          "Fail", "LowBatt", "MotionCheck", "Tracking", "NoLink"]   # 13-15: firmware 0.27+


def phase_name(code):
    return PHASES[code] if code < len(PHASES) else f"code{code}"
LIVE_S = 10          # live line every 10 s
FLUSH_S = 10         # CSV written to disk every 10 s


def find_port(port):
    if port:
        return port
    # Linux: the PPK2 shows up as two ttyACM ports and only interface 01 streams data.
    by_id = "/dev/serial/by-id"
    if os.path.isdir(by_id):
        for name in sorted(os.listdir(by_id)):
            if "PPK2" in name and name.endswith("-if01"):
                return os.path.realpath(os.path.join(by_id, name))
    ports = PPK2_MP.list_devices()
    if not ports:
        sys.exit("No PPK2 found (looking for 'nRF Connect USB CDC ACM').")
    return sorted(ports)[0]


def summarise_logic(bins, logic):
    """Time, charge and peak per phase code, plus motion/RI activity. logic[i] matches bins[i]:
    (phase, int_low, ri_low, gnss_on, wifi_on)."""
    if not logic or not any(l[0] for l in logic):
        print("logic port: no phase codes seen (pins not wired, or firmware before 0.19)")
        return
    per = {}
    entries = {}
    prev = None
    for (t, m, mx), l in zip(bins, logic):
        p = l[0]
        s = per.setdefault(p, [0.0, 0.0, 0.0])
        s[0] += BIN_S
        s[1] += m * BIN_S / 3600
        s[2] = max(s[2], mx)
        if p != prev:
            entries[p] = entries.get(p, 0) + 1
            prev = p
    total = sum(s[1] for s in per.values())
    print(f"\nper phase (D0-D3)        time       mAh   share   peak mA   times")
    for p in sorted(per, key=lambda k: -per[k][1]):
        sec, mah, mx = per[p]
        share = mah / total * 100 if total else 0
        print(f"  {phase_name(p):<10} {sec:12.1f} s {mah:9.3f}  {share:5.1f} %  {mx:8.0f}  {entries[p]:6d}")
    # Edges: bins where the line went low after a bin where it wasn't.
    for name, idx in (("motion INT (D4)", 1), ("modem RI (D5)", 2)):
        vals = [l[idx] for l in logic]
        if all(vals):
            print(f"{name}: low the whole run (not wired?)")
            continue
        edges = sum(1 for a, b in zip(vals, vals[1:]) if b and not a)
        print(f"{name}: {edges} low pulses")
    for name, idx in (("GNSS on (D6)", 3), ("Wi-Fi on (D7)", 4)):
        on = [(b, l) for b, l in zip(bins, logic) if l[idx]]
        if not on:
            print(f"{name}: never on (not wired, or firmware 0.26 or older)")
            continue
        mah = sum(b[1] for b, _ in on) * BIN_S / 3600
        print(f"{name}: on {len(on) * BIN_S:.1f} s, {mah:.3f} mAh drawn while on (whole board)")


def summarise(bins, wake_ma, logic=None):
    """bins: list of (t_s, mean_mA, max_mA)."""
    if not bins:
        print("no data")
        return
    means = [b[1] for b in bins]
    dur = bins[-1][0] - bins[0][0] + BIN_S
    avg = statistics.fmean(means)
    srt = sorted(means)
    floor = srt[len(srt) // 10]          # 10th percentile of 100 ms bins
    median = srt[len(srt) // 2]
    thresh = wake_ma if wake_ma else floor * 1.5 + 10

    # Wakes: runs of bins above the threshold, merged across gaps < 2 s.
    wakes, cur, gap = [], None, 0
    for t, m, mx in bins:
        if m > thresh:
            if cur is None:
                cur = [t, t, 0.0, mx]
            cur[1] = t
            cur[2] += m * BIN_S / 3600   # mAh
            cur[3] = max(cur[3], mx)
            gap = 0
        elif cur is not None:
            gap += BIN_S
            cur[2] += m * BIN_S / 3600
            if gap >= 2:
                wakes.append(cur)
                cur, gap = None, 0
    if cur is not None:
        wakes.append(cur)

    sleep_bins = [m for t, m, mx in bins if m <= thresh]
    sleep_avg = statistics.fmean(sleep_bins) if sleep_bins else float("nan")
    print("\n==== summary ====")
    print(f"run           {dur/60:.1f} min, {len(bins)} bins")
    print(f"average       {avg:.2f} mA  ->  {avg*24:.0f} mAh/day  ->  "
          f"{3000/avg/24:.1f} days on a 3000 mAh 18650" if avg > 0 else "")
    print(f"sleep floor   p10 {floor:.2f} mA, median {median:.2f} mA, "
          f"mean below {thresh:.0f} mA: {sleep_avg:.2f} mA")
    print(f"peak          {max(b[2] for b in bins):.0f} mA")
    print(f"wakes (> {thresh:.0f} mA): {len(wakes)}")
    for s, e, mah, mx in wakes:
        print(f"  t={s:7.1f}s  {e - s + BIN_S:5.1f}s  {mah:.3f} mAh  peak {mx:.0f} mA")
    if wakes:
        per = statistics.fmean(w[2] for w in wakes)
        print(f"  mean charge per wake {per:.3f} mAh")
    summarise_logic(bins, logic)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port")
    ap.add_argument("--mv", type=int, default=3800, help="source voltage (battery stand-in)")
    ap.add_argument("--ampere", action="store_true",
                    help="ampere-meter mode: in series with a real battery (VIN = cell +, VOUT = board +)")
    ap.add_argument("--live-s", type=float, default=0,
                    help="seconds between live lines (default 10, or 300 in ampere mode)")
    ap.add_argument("--minutes", type=float, default=0, help="0 = until Ctrl-C")
    ap.add_argument("--label", default="run")
    ap.add_argument("--wake-ma", type=float, default=0,
                    help="threshold for counting a wake (default: 1.5 x floor + 10 mA)")
    ap.add_argument("--cycle", action="store_true",
                    help="power-cycle the board first (3 s off), so the run starts with a cold boot")
    ap.add_argument("--keep-power", action="store_true",
                    help="don't switch the output off at the end (note: the PPK2 still drops it "
                         "once the serial port closes, so the board loses power either way)")
    args = ap.parse_args()

    out_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ppk_runs")
    os.makedirs(out_dir, exist_ok=True)
    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    # The Pi has no RTC: booted without network, it restarts its clock at the last sync, so two
    # runs can get the same stamp. Never overwrite; add -2, -3, ... instead.
    path = os.path.join(out_dir, f"{stamp}-{args.label}.csv")
    n = 1
    while os.path.exists(path):
        n += 1
        path = os.path.join(out_dir, f"{stamp}-{args.label}-{n}.csv")

    ppk = PPK2_MP(find_port(args.port), buffer_max_size_seconds=5, buffer_chunk_seconds=0.05)
    # A previous run can leave the PPK2 streaming; stop it and drop the leftovers first.
    for attempt in range(6):
        # Stop, then drain until the line has been quiet for a full second.
        ppk.stop_measuring()
        quiet_since = time.monotonic()
        deadline = quiet_since + 10
        while time.monotonic() - quiet_since < 1.0 and time.monotonic() < deadline:
            if ppk.ser.in_waiting:
                ppk.ser.reset_input_buffer()
                quiet_since = time.monotonic()
            time.sleep(0.05)
        try:
            ppk.get_modifiers()
            break
        except UnicodeDecodeError:
            print(f"PPK2 still streaming, retrying ({attempt + 1})")
    else:
        sys.exit("PPK2 wouldn't stop streaming; unplug and replug its USB cable.")
    if args.ampere:
        ppk.use_ampere_meter()
    else:
        ppk.use_source_meter()
    ppk.set_source_voltage(args.mv)
    if args.cycle:
        ppk.toggle_DUT_power("OFF")
        time.sleep(3)
    ppk.toggle_DUT_power("ON")
    ppk.start_measuring()
    live_s = args.live_s or (300 if args.ampere else LIVE_S)
    what = "ampere meter (in series with the battery)" if args.ampere else f"source {args.mv} mV"
    print(f"PPK2 {what}, logging to {path}  (Ctrl-C to stop)")

    bins, acc, acc_bits, logic, n_total = [], [], [], [], 0
    t0 = time.monotonic()
    bin_end = BIN_S
    live_next = live_s
    flush_next = FLUSH_S
    live = []
    mah = 0.0
    try:
        with open(path, "x", newline="") as fh:
            w = csv.writer(fh)
            w.writerow(["t_s", "wall", "mean_mA", "max_mA", "phase", "phase_name", "int_low", "ri_low",
                        "gnss_on", "wifi_on"])
            while True:
                data = ppk.get_data()
                if data != b"":
                    samples, bits = ppk.get_samples(data)
                    if samples:
                        n_total += len(samples)
                        acc.extend(samples)
                        acc_bits.extend(bits)
                now = time.monotonic() - t0
                # Samples arrive in chunks that often span several bins. Spread the samples (in
                # time order) evenly over every bin that has closed, so no bin is left empty and
                # the charge total covers the whole run.
                if now >= bin_end and acc:
                    k = int((now - bin_end) / BIN_S) + 1
                    per = len(acc) / k
                    wall = dt.datetime.now()
                    for i in range(k):
                        lo, hi = int(i * per), int((i + 1) * per)
                        part = acc[lo:hi] or acc[-1:]
                        pbits = acc_bits[lo:hi] or acc_bits[-1:] or [0]
                        mean = statistics.fmean(part) / 1000
                        mx = max(part) / 1000
                        # Phase: the code held longest in this bin. INT/RI: 1 if low at any point.
                        phase = Counter(b & 0x0F for b in pbits).most_common(1)[0][0]
                        int_low = int(not all(b & 0x10 for b in pbits))
                        ri_low = int(not all(b & 0x20 for b in pbits))
                        # Radio markers: 1 if high at any point in the bin.
                        gnss_on = int(any(b & 0x40 for b in pbits))
                        wifi_on = int(any(b & 0x80 for b in pbits))
                        bins.append((bin_end, mean, mx))
                        logic.append((phase, int_low, ri_low, gnss_on, wifi_on))
                        live.append(mean)
                        mah += mean * BIN_S / 3600
                        bwall = wall - dt.timedelta(seconds=(k - 1 - i) * BIN_S)
                        # Full local date and time (was HH:MM:SS.f only), so files can be placed on
                        # one timeline; the Pi's clock may still be stale until it syncs.
                        w.writerow([f"{bin_end:.1f}", bwall.strftime("%Y-%m-%dT%H:%M:%S.%f")[:-5],
                                    f"{mean:.3f}", f"{mx:.1f}", phase, phase_name(phase),
                                    int_low, ri_low, gnss_on, wifi_on])
                        bin_end += BIN_S
                    acc = []
                    acc_bits = []
                if now >= flush_next:
                    # Write to disk often, so a power cut (car, Pi on a power bank) loses seconds.
                    fh.flush()
                    os.fsync(fh.fileno())
                    flush_next += FLUSH_S
                if now >= live_next:
                    if live:
                        rate = n_total / now / 1000
                        print(f"{dt.datetime.now():%H:%M:%S}  {live_s:.0f}s avg {statistics.fmean(live):7.2f} mA  "
                              f"min {min(live):7.2f}  max {max(live):7.1f}  total {mah:8.2f} mAh  "
                              f"({rate:.0f} kS/s)", flush=True)
                    live = []
                    live_next += live_s
                if args.minutes and now >= args.minutes * 60:
                    break
                time.sleep(0.01)
    except KeyboardInterrupt:
        pass
    finally:
        ppk.stop_measuring()
        if not args.keep_power:
            ppk.toggle_DUT_power("OFF")
        summarise(bins, args.wake_ma, logic)
        print(f"csv: {path}")
        if not args.keep_power:
            print("board power OFF (use --keep-power to leave it on)")


if __name__ == "__main__":
    main()
