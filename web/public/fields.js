// One list of the values in a history row (and a few worked out on the page). The graph page,
// the main page's trip table and CSV, and data.html all read labels, units and formats from here,
// so a new firmware field needs one line here to show up everywhere.
//
//   key     name in the history row (or a derived value, marked derived)
//   label   long name; short: column heading
//   unit    unit shown and used to group graph axes
//   group   heading in the graph page's picker
//   toUnit  history value -> unit value (e.g. mV -> V), for graphs and formatting
//   digits  decimals shown
//   csv     column name in CSV downloads
//   desc    one line for data.html and tooltips
//   since   firmware that first sent it (older rows don't have it)
export const FIELDS = [
  { key: "battRestMv", label: "Battery, resting voltage", short: "Batt rest V", unit: "V", group: "Battery", toUnit: (v) => v / 1000, digits: 3, csv: "batt_rest_v",
    desc: "Device cell voltage used for decisions: the reading without radio load. When missing, same as the battery voltage." },
  { key: "battMv", label: "Battery voltage", short: "Batt V", unit: "V", group: "Battery", toUnit: (v) => v / 1000, digits: 3, csv: "batt_v",
    desc: "Device cell voltage as read at the report (sags under radio load)." },
  { key: "socPct", label: "Charge, from voltage (estimated)", short: "Charge %", unit: "%", group: "Battery", digits: 0, csv: "charge_pct_est", derived: true,
    desc: "Worked out on the page from the hourly resting voltage and a typical Li-ion curve." },
  { key: "drainMa", label: "Drain (estimated)", short: "Drain mA", unit: "mA", group: "Battery", digits: 1, csv: "drain_ma_est", derived: true,
    desc: "Worked out on the page: change in charge over ~3 h parked × the cell capacity in Settings. The PPK2 logs are the measured source." },
  { key: "battPct", label: "Fuel gauge %", short: "Gauge %", unit: "%", group: "Battery", digits: 0, csv: "gauge_pct",
    desc: "The board's fuel gauge. Unreliable: it climbs back after a drive." },
  { key: "crate", label: "Fuel gauge charge rate", short: "Rate %/h", unit: "%/h", group: "Battery", digits: 1, csv: "gauge_rate_pct_h", since: "0.21",
    desc: "From the fuel gauge: + charging, − discharging." },
  { key: "cabinC", label: "Cabin temperature", short: "Cabin °C", unit: "°C", group: "Temperature", digits: 1, csv: "cabin_c",
    desc: "Cabin sensor (SHT40 or BME280)." },
  { key: "boardC", label: "Board (chip) temperature", short: "Board °C", unit: "°C", group: "Temperature", digits: 1, csv: "board_c", since: "0.21",
    desc: "ESP32 chip temperature, read at wake before the radio warms it." },
  { key: "rh", label: "Cabin humidity", short: "RH %", unit: "% RH", group: "Temperature", digits: 0, csv: "rh_pct", since: "0.21",
    desc: "Relative humidity, if the cabin sensor has it." },
  { key: "wifiRssi", label: "Wi-Fi signal", short: "Wi-Fi dBm", unit: "dBm", group: "Radio", digits: 0, csv: "wifi_rssi_dbm", since: "0.21",
    desc: "On Wi-Fi only: −50 strong, −80 weak." },
  { key: "csq", label: "Cellular signal (CSQ)", short: "CSQ", unit: "CSQ", group: "Radio", digits: 0, csv: "csq", since: "0.21",
    desc: "On cellular only: 0–31, 10+ usable, 20+ good." },
  { key: "kmh", label: "Speed (GPS)", short: "km/h", unit: "km/h", group: "Driving", digits: 0, csv: "kmh",
    desc: "From a fresh GPS fix." },
  { key: "awakeS", label: "Awake time this run", short: "Awake s", unit: "s", group: "Device", digits: 0, csv: "awake_s",
    desc: "Seconds the device had been awake when the row was taken." },
  { key: "dataKB", label: "Mobile data used", short: "Data MB", unit: "MB", group: "Device", toUnit: (v) => v / 1024, digits: 2, csv: "data_mb", since: "0.21",
    desc: "Cellular data estimate since the counter was last reset." },
];

export const FIELD = Object.fromEntries(FIELDS.map((f) => [f.key, f]));

// Keys in a history row that aren't graphable values.
export const ROW_META = new Set(["mode", "lat", "lon", "est", "stale", "net", "fix", "cell"]);

// Value in the field's unit (for graphs), or null.
export function inUnit(f, v) {
  if (v == null || v === "" || Number.isNaN(Number(v))) return null;
  return f?.toUnit ? f.toUnit(Number(v)) : Number(v);
}

// "3.842 V", "27.1 °C"; "" for no value.
export function fmtField(key, v, withUnit = true) {
  const f = FIELD[key];
  const u = inUnit(f, v);
  if (u == null) return "";
  const s = f ? u.toFixed(f.digits) : String(u);
  return withUnit && f ? `${s} ${f.unit}` : s;
}

// A field for a key nobody has described yet (shown under "Other").
export function fieldFor(key) {
  return FIELD[key] ?? { key, label: key, short: key, unit: "", group: "Other", digits: 2, csv: key, desc: "Not described yet." };
}
