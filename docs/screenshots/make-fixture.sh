#!/bin/sh
# Creates the "forecast" fixture repository used to record the README
# demo GIF (docs/screenshots/prettygit-demo.gif).
#
# Usage:  docs/screenshots/make-fixture.sh
# Re-running wipes and recreates docs/screenshots/demo-repo. It only
# creates a separate throwaway repository; it never touches the host
# PrettyGit repository or any of its files.
#
# Shape of the history (22 commits, newest last):
#   - base modules (README, data model, units, chart v1)
#   - 12 city handlers, one commit each (~50-line colorful diff)
#   - city registry
#   - refinements including the wind alert summaries shown in the GIF
#   - chart v2 rewrite (~55-line mixed diff)
#   - changelog bump as HEAD
set -eu

cd "$(dirname "$0")"

rm -rf demo-repo
mkdir demo-repo
cd demo-repo

git init -q
git config user.name "Ada Lovelace"
git config user.email "ada@example.com"

commit_at() {
    when="$1"
    msg="$2"
    GIT_AUTHOR_DATE="$when" GIT_COMMITTER_DATE="$when" git commit -qam "$msg"
}

CITIES=$(mktemp)
cat > "$CITIES" <<'EOF'
Rome|rome|41.9|12.5|21.5|2026-11-09T09:00:00
Oslo|oslo|59.9|10.7|8.2|2026-11-11T10:30:00
Nairobi|nairobi|-1.3|36.8|24.6|2026-11-13T08:15:00
Kyoto|kyoto|35.0|135.8|17.3|2026-11-15T14:40:00
Lima|lima|-12.0|-77.0|19.8|2026-11-17T11:05:00
Reykjavik|reykjavik|64.1|-21.9|4.6|2026-11-19T09:50:00
Marrakesh|marrakesh|31.6|-8.0|23.4|2026-11-21T16:20:00
Quebec|quebec|46.8|-71.2|9.1|2026-11-23T10:00:00
Hobart|hobart|-42.9|147.3|14.7|2026-11-25T13:35:00
Valparaiso|valparaiso|-33.0|-71.6|15.9|2026-11-27T12:10:00
Ushuaia|ushuaia|-54.8|-68.3|5.8|2026-11-29T15:45:00
Cape Town|capetown|-33.9|18.4|18.2|2026-12-01T09:25:00
EOF

# --- 1. README -------------------------------------------------------------

cat > README.md <<'EOF'
# Forecast

A tiny sample project used to record the PrettyGit tour.

It forecasts the weather for a dozen cities, oversells its accuracy
and never apologizes.
EOF

git add README.md
commit_at "2026-11-03T09:14:00" "Add project README"

# --- 2. Data model ---------------------------------------------------------

mkdir -p src
cat > src/forecast.ts <<'EOF'
export interface Hour {
  time: string;        // "09:00"
  temperatureC: number;
  condition: string;   // "clear" | "cloud" | "rain" | "snow"
  windKph: number;
}

export interface Forecast {
  location: string;
  hours: Hour[];
}

export function emptyForecast(location: string): Forecast {
  return { location, hours: [] };
}
EOF

git add src
commit_at "2026-11-04T10:02:00" "Add forecast data model"

# --- 3. Units --------------------------------------------------------------

cat > src/units.ts <<'EOF'
const KELVIN_OFFSET = 273.15;

export function toFahrenheit(celsius: number): number {
  return Math.round(celsius * 1.8 + 32);
}

export function toKelvin(celsius: number): number {
  return Math.round((celsius + KELVIN_OFFSET) * 10) / 10;
}

export function average(values: number[]): number {
  if (values.length === 0) return 0;
  return values.reduce((sum, v) => sum + v, 0) / values.length;
}
EOF

git add src
commit_at "2026-11-05T08:21:00" "Add temperature conversion helpers"

# --- 4. Chart module, first version ----------------------------------------

cat > src/charts.ts <<'EOF'
// Renders hourly drift charts for city forecasts.
import type { Hour } from "./forecast";

const CHART_WIDTH = 24;
const GLYPHS = "#*+=:-.";

export function driftSeries(hours: Hour[]): number[] {
  const out: number[] = [];
  for (let i = 1; i < hours.length; i++) {
    out.push(hours[i].temperatureC - hours[i - 1].temperatureC);
  }
  return out;
}

export function drawChart(hours: Hour[]): string {
  const rows: string[] = [];
  for (const drift of driftSeries(hours)) {
    const magnitude = Math.min(CHART_WIDTH, Math.abs(drift) * 2);
    const glyph = drift >= 0 ? GLYPHS[0] : GLYPHS[4];
    rows.push(glyph.repeat(Math.round(magnitude)) + ` ${drift.toFixed(1)}°`);
  }
  return rows.join("\n");
}
// TODO: city comparison
EOF

git add src
commit_at "2026-11-06T17:33:00" "Sketch hourly drift chart"

# --- 5-16. City handlers ----------------------------------------------------

template=$(mktemp)
cat > "$template" <<'EOF'
// Forecast adjustments for @NAME@ (lat @LAT@, lon @LON@).
import type { Forecast, Hour } from "../forecast";
import { average } from "../units";

export interface CityProfile {
  name: string;
  latitude: number;
  longitude: number;
  baseC: number;
  seaLevelFactor: number;
  windAlertKph: number;
  conditions: string[];
}

export const @VAR@: CityProfile = {
  name: "@NAME@",
  latitude: @LAT@,
  longitude: @LON@,
  baseC: @BASE@,
  seaLevelFactor: 0.65,
  windAlertKph: 30,
  conditions: ["clear", "cloud", "rain", "wind"],
};

const HISTORY: number[] = [
  @HISTORY@
];
const DRIFT = 0.4;
const NIGHT_DROP = 3.2;

export function adjustHour(hour: Hour, index: number): Hour {
  const drift = HISTORY[index % HISTORY.length] - @BASE@;
  const diurnal = Math.sin((index / 24) * Math.PI * 2) * DRIFT;
  const temperatureC = hour.temperatureC + drift * 0.1 + diurnal;
  const windKph = Math.max(0, hour.windKph - (index % 3) * 1.5);
  return { ...hour, temperatureC, windKph };
}

export function summarize(forecast: Forecast): string {
  const temp = average(forecast.hours.map((h) => h.temperatureC));
  const flag = ""; // TODO: wind alerts
  return `${@VAR@.name}: ${temp.toFixed(1)}°C across ${forecast.hours.length}h${flag}`;
}

export function describeSky(hour: Hour): string {
  if (hour.condition === "clear") return "clear skies over @NAME@";
  if (hour.condition === "rain") return "bring an umbrella in @NAME@";
  if (hour.temperatureC < 0) return "freezing night in @NAME@";
  return `${hour.condition} in @NAME@, feels like ${Math.round(hour.temperatureC)}°C`;
}
EOF

while IFS='|' read -r name var lat lon base when; do
    if [ -z "$name" ]; then continue; fi

    hist=$(awk -v seed="$(echo "$lat" | sed 's/[.-]//g')" 'BEGIN {
        srand(seed);
        out = "";
        for (i = 0; i < 12; i++) {
            out = out sprintf("%.1f", 8 + rand() * 22) ", ";
        }
        print out;
    }')

    mkdir -p src/cities
    sed -e "s|@NAME@|$name|g" \
        -e "s|@VAR@|$var|g" \
        -e "s|@LAT@|$lat|g" \
        -e "s|@LON@|$lon|g" \
        -e "s|@BASE@|$base|g" \
        -e "s|@HISTORY@|$hist|" \
        "$template" > "src/cities/$var.ts"

    git add src
    commit_at "$when" "Add $name forecast handler"
done < "$CITIES"
rm -f "$template"

# --- 17. City registry ------------------------------------------------------

registry="src/cities/index.ts"
{
    echo "// Registry of every supported city profile."
    while IFS='|' read -r name var lat lon base when; do
        echo "import { $var } from \"./$var\";"
    done < "$CITIES"
    echo ""
    echo "export const CITY_REGISTRY = ["
    while IFS='|' read -r name var lat lon base when; do
        echo "  $var,"
    done < "$CITIES"
    echo "];"
    echo ""
    echo "export const CITY_COUNT = CITY_REGISTRY.length;"
    echo ""
    echo "export function findCity(name: string) {"
    echo "  return CITY_REGISTRY.find((city) => city.name === name);"
    echo "}"
} > "$registry"

git add src
commit_at "2026-12-03T09:00:00" "Add city registry"

# --- 18. Refinements ---------------------------------------------------------

for file in src/cities/lima.ts src/cities/valparaiso.ts src/cities/capetown.ts \
            src/cities/quebec.ts src/cities/hobart.ts; do
    sed -i '' 's|const DRIFT = 0.4;|const DRIFT = 0.75; // coastal tuning|' "$file"
done
git add src
commit_at "2026-12-05T11:20:00" "Tune diurnal drift for coastal cities"

for file in src/cities/*.ts; do
    if [ "$file" = "$registry" ]; then continue; fi
    sed -i '' 's|HISTORY\[index % HISTORY.length\]|HISTORY[(index + 1) % HISTORY.length]|' "$file"
done
git add src
commit_at "2026-12-08T15:05:00" "Fix off-by-one in history lookup"

for file in src/cities/reykjavik.ts src/cities/ushuaia.ts src/cities/hobart.ts; do
    sed -i '' 's|windAlertKph: 30,|windAlertKph: 45, // polar gales|' "$file"
done
git add src
commit_at "2026-12-11T10:40:00" "Raise wind alerts for polar cities"

while IFS='|' read -r name var lat lon base when; do
    file="src/cities/$var.ts"
    tmp=$(mktemp)
    awk -v v="$var" '
        /const flag = ""/ {
            print "  const speeds = forecast.hours.map((hour) => hour.windKph);";
            print "  const peak = speeds.reduce((max, speed) => Math.max(max, speed), 0);";
            print "  const alertHours = forecast.hours.filter(";
            print "    (hour) => hour.windKph >= " v ".windAlertKph,";
            print "  );";
            print "  const firstAlert = alertHours[0];";
            print "  const lastAlert = alertHours[alertHours.length - 1];";
            print "  let flag = \"\";";
            print "  if (firstAlert && lastAlert) {";
            print "    const window = firstAlert.time === lastAlert.time";
            print "      ? firstAlert.time";
            print "      : `${firstAlert.time}–${lastAlert.time}`;";
            print "    flag = ` · wind alert ${window}, peak ${peak} km/h`;";
            print "  }";
            next
        }
        { print }
    ' "$file" > "$tmp" && mv "$tmp" "$file"
done < "$CITIES"
mkdir -p tests/cities
while IFS='|' read -r name var lat lon base when; do
    cat > "tests/cities/$var.test.ts" <<EOF
import { strict as assert } from "node:assert";
import { summarize } from "../../src/cities/$var";

// Strong wind should be included in the alert window.
export const thresholdCase = {
  location: "$name",
  hours: [{ time: "12:00", temperatureC: $base, condition: "wind", windKph: 45 }],
};
assert.match(summarize(thresholdCase), /wind alert 12:00, peak 45 km\/h/);
EOF
done < "$CITIES"
git add src tests
commit_at "2026-12-14T14:55:00" "Add wind alerts to city summaries"

# --- 19. Chart module, expanded -------------------

cat > src/charts.ts <<'EOF'
// Renders hourly drift charts for city forecasts.
import type { Hour } from "./forecast";
import { CITY_REGISTRY } from "./cities";

const CHART_WIDTH = 24;
const GLYPHS = "#*+=:-.";
const LEGEND = "hourly drift, °C";

export interface ChartOptions {
  width: number;
  showLegend: boolean;
  highlight?: string;
}

export function driftSeries(hours: Hour[]): number[] {
  const out: number[] = [];
  for (let i = 1; i < hours.length; i++) {
    out.push(hours[i].temperatureC - hours[i - 1].temperatureC);
  }
  return out;
}

export function drawChart(hours: Hour[], options: ChartOptions): string {
  const width = options.width || CHART_WIDTH;
  const rows: string[] = [];
  for (const drift of driftSeries(hours)) {
    const magnitude = Math.min(width, Math.abs(drift) * 2);
    const glyph = drift >= 0 ? GLYPHS[0] : GLYPHS[4];
    rows.push(glyph.repeat(Math.round(magnitude)).padStart(width) + ` ${drift.toFixed(1)}°`);
  }
  if (options.showLegend) {
    rows.push("", LEGEND, "");
  }
  return rows.join("\n");
}

export function comparison(hours: Hour[]): string {
  const rows: string[] = [];
  for (const city of CITY_REGISTRY) {
    const drifts = driftSeries(hours).slice(0, 6);
    const worst = Math.max(...drifts.map(Math.abs));
    const bar = GLYPHS[Math.min(GLYPHS.length - 1, Math.round(worst * 2))];
    rows.push(`${city.name.padEnd(12)} ${bar} ${worst.toFixed(1)}°`);
  }
  return rows.join("\n");
}

export function worstCity(hours: Hour[]): string {
  let name = "";
  let worst = 0;
  for (const city of CITY_REGISTRY) {
    const drifts = driftSeries(hours);
    const mean = drifts.reduce((sum, d) => sum + Math.abs(d), 0) / drifts.length;
    if (mean > worst) {
      worst = mean;
      name = city.name;
    }
  }
  return name === "" ? "no data" : name;
}

export function renderLegend(showLegend: boolean): string {
  if (!showLegend) return "";
  return `Legend: ${LEGEND} · glyphs: ${GLYPHS}`;
}
EOF

git add src
commit_at "2026-12-17T16:10:00" "Expand drift chart with city comparison"

# --- 20. Changelog bump (HEAD) -----------------------------------------------

cat > CHANGELOG.md <<'EOF'
# Changelog

## 0.2.0 - 2026-12-18

- Drift charts with per-city comparison
- Wind alerts in every city summary
- Twelve city forecast handlers

## 0.1.0 - 2026-11-03

- Initial forecast model and conversion helpers
EOF

git add CHANGELOG.md
commit_at "2026-12-18T09:05:00" "Bump version to 0.2.0"

echo "Fixture ready: $(pwd) ($(git rev-list --count HEAD) commits)"
git log --oneline | head -8
rm -f "$CITIES"
