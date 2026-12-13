// Device battery helpers shared by the main page and the graph page.
export const MOVING = new Set(["moving", "driving", "moved"]);

// State of charge from resting voltage: a typical Li-ion (NMC) curve at light load, down to the
// firmware's shutdown at 3.35 V = 0 %. The fuel gauge's own % isn't used: after a drive it climbs
// back by 10-15 % at rest (seen 2026-12-12/13), which a drain fit reads as charging.
export const SOC_CURVE = [[3350, 0], [3600, 5], [3680, 10], [3740, 20], [3770, 30], [3790, 40], [3820, 50],
  [3870, 60], [3920, 70], [4000, 80], [4100, 90], [4200, 100]];
export function socFromMv(mv) {
  if (mv <= SOC_CURVE[0][0]) return 0;
  for (let i = 1; i < SOC_CURVE.length; i++) {
    const [v1, p1] = SOC_CURVE[i], [v0, p0] = SOC_CURVE[i - 1];
    if (mv <= v1) return p0 + ((mv - v0) / (v1 - v0)) * (p1 - p0);
  }
  return 100;
}

// One reading per hour: the highest (resting) one. Check-ins that sag under radio load read
// 50-100 mV low and would otherwise look like drain followed by charging.
export function hourlyRestingMv(rows) {
  const hours = new Map();
  for (const p of rows) {
    if (p.battMv == null) continue;
    const mv = p.battRestMv ?? p.battMv, h = Math.floor(p.t / 3600);
    const cur = hours.get(h);
    if (!cur || mv > cur.mv) hours.set(h, { t: p.t, mv, moving: (cur?.moving ?? false) || MOVING.has(p.mode) });
    else if (MOVING.has(p.mode)) cur.moving = true;
  }
  return [...hours.values()].sort((a, b) => a.t - b.t);
}

// Charging or on external power, estimated from the hourly resting voltage: it rose by more than
// 25 mV between neighbouring hours (at most 3 h apart), or it's held at full. [{from, to}] in s.
export function chargingSpans(hourly) {
  const out = [];
  for (let i = 1; i < hourly.length; i++) {
    const a = hourly[i - 1], b = hourly[i];
    if (b.t - a.t > 3 * 3600) continue;
    if (b.mv - a.mv > 25 || (a.mv >= 4200 && b.mv >= 4200)) {
      const last = out[out.length - 1];
      if (last && last.to >= a.t) last.to = b.t;
      else out.push({ from: a.t, to: b.t });
    }
  }
  return out;
}

// Estimated drain in mA at each hourly point: change in charge (from voltage) over the last ~3 h
// of parked readings, times the cell capacity. null while charging, moving or after a gap.
export function drainSeries(hourly, cellMah) {
  const out = new Map();
  for (let i = 0; i < hourly.length; i++) {
    const b = hourly[i];
    if (b.moving) continue;
    let j = i;
    while (j > 0 && b.t - hourly[j - 1].t <= 3 * 3600 && !hourly[j - 1].moving && hourly[j - 1].mv >= hourly[j].mv - 20) j--;
    const a = hourly[j];
    if (b.t - a.t < 2 * 3600) continue;
    const pctH = ((socFromMv(a.mv) - socFromMv(b.mv)) / (b.t - a.t)) * 3600;
    if (pctH >= 0) out.set(b.t, (pctH / 100) * cellMah);
  }
  return out;
}
