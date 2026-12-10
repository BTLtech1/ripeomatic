// Host-side tests for firmware/ripeomatic/measure.h.
//   g++ -std=c++17 -Wall -Wextra -I../ripeomatic test_measure.cpp -o test_measure && ./test_measure
// Simulates a blade in series with an avocado and checks that the state
// machine finds contact, preloads, stops at the cap, and recovers the fruit's
// stiffness after the blade correction.
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include "measure.h"

using namespace ripe;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)
#define CHECK_NEAR(a, b, tol) do { double _a = (a), _b = (b); if (fabs(_a - _b) > (tol)) { printf("FAIL %s:%d  %s = %g, expected %g +- %g\n", __FILE__, __LINE__, #a, _a, _b, (double)(tol)); failures++; } } while (0)

// A virtual machine: sled at pos; fruit surface at fruit_pos; fruit stiffness k_fruit (N/mm);
// blade stiffness k_blade in series. Force from a given sled position solves
// F = k_fruit * squish = k_blade * bend, squish + bend = pos - fruit_pos.
struct Sim {
  float fruit_pos, k_fruit, k_blade, noise;
  unsigned seed = 1;
  float rnd() { seed = seed * 1103515245u + 12345u; return ((seed >> 8) & 0xffff) / 65535.0f - 0.5f; }
  float force(float pos) {
    float pen = pos - fruit_pos;
    if (pen <= 0) return noise * rnd();
    float k = (k_fruit * k_blade) / (k_fruit + k_blade);   // series springs
    if (k_fruit <= 0) k = k_blade;                           // rigid "fruit"
    return k * pen + noise * rnd();
  }
};

static Reading run(MeasureCore& core, Sim& sim, const Tunables& t, float last_contact, int* steps_out = nullptr) {
  core.start(t, last_contact);
  float pos = 0;
  int guard = 0;
  while (true) {
    auto c = core.feed(pos, sim.force(pos));
    if (c.kind == MeasureCore::Cmd::Stop) break;
    pos += c.mm;
    if (++guard > 5000) { printf("runaway\n"); failures++; break; }
  }
  if (steps_out) *steps_out = guard;
  return core.reading();
}

int main() {
  // ---- line fit
  {
    float x[] = {0, 1, 2, 3, 4}, y[] = {1, 3, 5, 7, 9};
    LineFit f = fitLine(x, y, 5);
    CHECK_NEAR(f.slope, 2.0, 1e-5);
    CHECK_NEAR(f.intercept, 1.0, 1e-5);
    CHECK_NEAR(f.r2, 1.0, 1e-6);
    CHECK(fitLine(x, y, 1).n == 1 && fitLine(x, y, 1).slope == 0);
  }

  // ---- a firm avocado, blade correction on, no noise
  {
    Tunables t; t.blade_k_n_per_mm = 3.0f;
    Sim sim{20.0f, 4.0f, 3.0f, 0.0f};
    MeasureCore core;
    int steps;
    Reading r = run(core, sim, t, 0, &steps);
    CHECK(r.outcome == Outcome::Reading);
    CHECK_NEAR(r.contact_pos_mm, 20.0, 0.2);          // 3 consecutive samples above 0.1 N at k=1.71 → ~0.06 mm in + 2 steps
    CHECK(r.force_max_n >= t.force_cap_n);
    CHECK(r.force_max_n < t.force_cap_n + 0.2f);      // one sample step past the cap at most
    CHECK_NEAR(r.stiffness_n_per_mm, 4.0, 0.15);      // blade removed → fruit stiffness
    CHECK(r.r2 > 0.999f);
    CHECK(r.n_points > 10);
    printf("firm: contact %.2f  k %.3f  r2 %.4f  squish@cap %.2f  points %d  steps %d\n",
           r.contact_pos_mm, r.stiffness_n_per_mm, r.r2, r.squish_at_cap_mm, r.n_points, steps);
  }

  // ---- same fruit WITHOUT the blade correction reads softer (series spring), as the docs say
  {
    Tunables t; t.blade_k_n_per_mm = 0;
    Sim sim{20.0f, 4.0f, 3.0f, 0.0f};
    MeasureCore core;
    Reading r = run(core, sim, t, 0);
    CHECK(r.outcome == Outcome::Reading);
    CHECK_NEAR(r.stiffness_n_per_mm, 4.0 * 3.0 / 7.0, 0.1);   // 1.714
  }

  // ---- a ripe avocado, with noise, second run uses last contact → fewer steps
  {
    Tunables t; t.blade_k_n_per_mm = 3.0f;
    Sim sim{23.0f, 1.0f, 3.0f, 0.03f};
    MeasureCore core;
    int s1, s2;
    Reading r1 = run(core, sim, t, 0, &s1);
    Reading r2 = run(core, sim, t, r1.contact_pos_mm, &s2);
    CHECK(r1.outcome == Outcome::Reading && r2.outcome == Outcome::Reading);
    CHECK_NEAR(r1.stiffness_n_per_mm, 1.0, 0.1);
    CHECK_NEAR(r2.stiffness_n_per_mm, 1.0, 0.1);
    CHECK_NEAR(r2.contact_pos_mm, 23.0, 0.3);
    CHECK(r1.force[0] < 0.6f && r2.force[0] < 0.6f);   // first measured point is near the preload, not a slam
    printf("ripe: k %.3f / %.3f  contact %.2f / %.2f  samples %d / %d  first force %.2f / %.2f\n",
           r1.stiffness_n_per_mm, r2.stiffness_n_per_mm, r1.contact_pos_mm, r2.contact_pos_mm, s1, s2, r1.force[0], r2.force[0]);
  }

  // ---- fruit much closer than last time (bigger avocado): approach must not crash through it
  {
    Tunables t; t.blade_k_n_per_mm = 3.0f;
    Sim sim{12.0f, 4.0f, 3.0f, 0.0f};
    MeasureCore core;
    Reading r = run(core, sim, t, 30.0f);   // thinks fruit is at 30, approach would go to 26
    CHECK(r.outcome == Outcome::Reading);
    CHECK_NEAR(r.contact_pos_mm, 12.0, 0.6);   // one approach step (0.5 mm) of overshoot at most
    CHECK(r.force_max_n < t.force_cap_n + 1.0f);
    CHECK_NEAR(r.stiffness_n_per_mm, 4.0, 0.3);
    printf("close fruit: contact %.2f  max force %.2f  k %.3f\n", r.contact_pos_mm, r.force_max_n, r.stiffness_n_per_mm);
  }

  // ---- empty nest
  {
    Tunables t;
    Sim sim{999.0f, 1.0f, 3.0f, 0.02f};
    MeasureCore core;
    Reading r = run(core, sim, t, 25.0f);
    CHECK(r.outcome == Outcome::Empty);
    CHECK(r.n_points == 0);
  }

  // ---- rigid object (blade calibration): slope == blade k
  {
    Tunables t; t.blade_k_n_per_mm = 0;
    Sim sim{18.0f, 0.0f, 3.2f, 0.0f};
    MeasureCore core;
    Reading r = run(core, sim, t, 0);
    CHECK(r.outcome == Outcome::Reading);
    CHECK_NEAR(r.stiffness_n_per_mm, 3.2, 0.05);
  }

  // ---- mush: never reaches the cap
  {
    Tunables t; t.blade_k_n_per_mm = 3.0f;
    Sim sim{20.0f, 0.1f, 3.0f, 0.0f};
    MeasureCore core;
    Reading r = run(core, sim, t, 0);
    CHECK(r.outcome == Outcome::Overtravel);
    CHECK(r.n_points > 0);
  }

  // ---- verdicts
  {
    Tunables t;  // abs 1.5; the % rule is off by default, these lines test it switched on
    t.ripe_pct_of_first = 45;
    CHECK(judge(4.5f, 4.5f, t) == Verdict::Hard);
    CHECK(judge(3.5f, 4.5f, t) == Verdict::Firming);
    CHECK(judge(2.5f, 4.5f, t) == Verdict::Nearly);   // thr = max(1.5, 2.03) = 2.03; 2.5 <= 2.63
    CHECK(judge(2.0f, 4.5f, t) == Verdict::Ripe);
    CHECK(judge(3.52f, 7.88f, t) == Verdict::Firming); // a real fresh avocado: 7.88 then 3.52 was firm, not ripe
    CHECK(judge(3.0f, 6.0f, t) == Verdict::Firming);   // first reading in the hard range: absolute line only
    CHECK(judge(1.4f, 0.0f, t) == Verdict::Ripe);     // no first reading: absolute only
    CHECK(judge(0.0f, 6.0f, t) == Verdict::Unknown);
    CHECK(judge(10.27f, 30.0f, t) == Verdict::Hard);     // a real hard avocado: wobble, not softening
    CHECK(judge(6.5f, 30.0f, t) == Verdict::Hard);
    CHECK(judge(2.6f, 30.0f, t) == Verdict::Firming);    // firm by hand, ripe the next day
    Tunables d;   // defaults: the absolute line alone, whatever the first reading
    CHECK(judge(1.6f, 3.71f, d) == Verdict::Nearly);
    CHECK(judge(1.45f, 3.71f, d) == Verdict::Ripe);
    CHECK(judge(1.67f, 3.71f, d) != Verdict::Ripe);
    Tunables off; off.ripe_abs_n_per_mm = 0; off.ripe_pct_of_first = 0;
    CHECK(judge(1.0f, 6.0f, off) == Verdict::Unknown);
  }

  // ---- swap detection
  {
    Tunables t;
    {
      Tunables tc; tc.blade_k_n_per_mm = 1.1f;
      Reading rs; rs.outcome = Outcome::Reading; rs.min_squish_mm = -0.34f;
      CHECK(suspectPress(rs, tc));
      rs.min_squish_mm = -0.08f;
      CHECK(!suspectPress(rs, tc));               // ordinary noise
      rs.min_squish_mm = -0.34f; tc.blade_k_n_per_mm = 0; tc.bend_n = 0;
      CHECK(!suspectPress(rs, tc));               // no correction: nothing to compare with
    }
    CHECK(looksLikeNewFruit(30.0f, 20.0f, 3.0f, 3.0f, t));        // contact moved 10 mm
    CHECK(!looksLikeNewFruit(21.0f, 20.0f, 2.8f, 3.0f, t));
    CHECK(looksLikeNewFruit(20.5f, 20.0f, 5.0f, 2.0f, t));        // got much stiffer
    CHECK(!looksLikeNewFruit(20.5f, 0.0f, 5.0f, 0.0f, t));        // no history
    // a real avocado: 5.46, 7.37, 4.61, 1.64 (a squeezed spot), then 3.17. Against the last reading 3.17 looks like a
    // swap; against the stiffest so far (what the machine passes now) it does not.
    CHECK(looksLikeNewFruit(11.1f, 11.5f, 3.17f, 1.64f, t));
    CHECK(!looksLikeNewFruit(11.1f, 11.5f, 3.17f, 7.37f, t));
    CHECK(looksLikeNewFruit(11.1f, 11.5f, 30.0f, 7.37f, t));       // a hard one put in: still a new fruit
  }

  // ---- days to ripe
  {
    // 6 → 4 N/mm over 2 days, threshold 2.7: rate = ln(1.5)/2 = 0.2027/day; d = ln(4/2.7)/0.2027 = 1.94
    CHECK_NEAR(daysToRipe(4.5f, 3.0f, 2.0f, 2.0f), 2.0, 0.05);
    CHECK(daysToRipe(4.5f, 4.5f, 2.0f, 2.0f) < 0);
    CHECK(daysToRipe(4.5f, 1.8f, 2.0f, 2.0f) == 0);
    CHECK(daysToRipe(4.5f, 3.0f, 0.1f, 2.0f) < 0);
    CHECK(daysToRipe(7.88f, 3.52f, 0.5f, 1.5f) < 0);   // first reading in the hard range: no estimate
  }

  // ---- CSV
  {
    Tunables t; t.blade_k_n_per_mm = 3.0f;
    Sim sim{20.0f, 4.0f, 3.0f, 0.0f};
    MeasureCore core;
    Reading r = run(core, sim, t, 0);
    RowMeta m{"a3f9c2", "2026-11-09T07:30:12Z", "a3f9c2-0007", "hass", 182, NAN, "0:0,100:0.98", "", "", "cut open, no bruising"};
    char row[1024];
    int n = formatReadingRow(r, m, t.force_cap_n, row, sizeof row);
    CHECK(n > 0 && n < (int)sizeof row);
    // count columns, respecting quotes
    int cols = 1; bool q = false;
    for (char* p = row; *p; p++) { if (*p == '"') q = !q; else if (*p == ',' && !q) cols++; }
    int hcols = 1; for (const char* p = csvHeader(); *p; p++) if (*p == ',') hcols++;
    CHECK(cols == hcols);
    CHECK(strstr(row, "\"cut open, no bruising\"") != nullptr);
    CHECK(strncmp(row, "1,a3f9c2,", 9) == 0);
    printf("row: %s\n", row);

    RowMeta e{"a3f9c2", "2026-11-09T19:00:00Z", "a3f9c2-0007", "hass", 0, NAN, "", "perfect", "no_bruise", ""};
    n = formatEventRow(e, row, sizeof row);
    cols = 1; q = false;
    for (char* p = row; *p; p++) { if (*p == '"') q = !q; else if (*p == ',' && !q) cols++; }
    CHECK(cols == hcols);
    CHECK(strstr(row, ",perfect,no_bruise,") != nullptr);
    printf("event: %s\n", row);

    char f[32];
    csvField("plain", f, sizeof f); CHECK(strcmp(f, "plain") == 0);
    csvField("a,b", f, sizeof f); CHECK(strcmp(f, "\"a,b\"") == 0);
    csvField("say \"hi\"", f, sizeof f); CHECK(strcmp(f, "\"say \"\"hi\"\"\"") == 0);
  }

  // ---- the machine's give as a curve (a blade that stiffens as it bends), and a fruit that gives in a step
  {
    // machine: travel = F/0.6 - 0.25*F^2 past contact (stiffer at higher force), inverted by bisection
    struct Sim2 {
      float fruit_pos; int mode;   // 0 rigid jar, 1 surface gives 0.4 mm at 0.3 N then holds, 2 spring 2 N/mm
      static float mach(float f) { return f / 0.6f - 0.25f * f * f; }
      float fruit(float f) const { if (mode == 0) return 0; if (mode == 2) return f / 2.0f; return f < 0.25f ? 0 : f < 0.35f ? (f - 0.25f) * 4.0f : 0.4f; }
      float force(float pos) const {
        float pen = pos - fruit_pos; if (pen <= 0) return 0;
        float lo = 0, hi = 1.6f;
        for (int i = 0; i < 40; i++) { float m = (lo + hi) / 2; if (mach(m) + fruit(m) < pen) lo = m; else hi = m; }
        return (lo + hi) / 2;
      }
    };
    auto run2 = [](Sim2& sim, const Tunables& t) {
      MeasureCore core; core.start(t, 0); float pos = 0; int guard = 0;
      while (true) { auto c = core.feed(pos, sim.force(pos)); if (c.kind == MeasureCore::Cmd::Stop) break; pos += c.mm; if (++guard > 9000) { failures++; break; } }
      return core.reading();
    };
    Tunables t; t.force_cap_n = 0.8f; t.blade_k_n_per_mm = 0;
    Sim2 jar{20.0f, 0};
    Reading rj = run2(jar, t);
    CHECK(rj.outcome == Outcome::Reading);
    Tunables tc = t; tc.blade_k_n_per_mm = rj.stiffness_n_per_mm;
    CHECK(buildBendTable(rj, tc));
    CHECK(tc.bend_n >= 3);
    // the jar itself, corrected by its own curve: no give, reads hard
    Reading rj2 = run2(jar, tc);
    CHECK_NEAR(rj2.squish_at_cap_mm, 0.0, 0.03);
    CHECK_NEAR(rj2.stiffness_n_per_mm, K_HARD, 1e-3);
    // with only the single number the same jar shows give that is not there (this is what hid hard fruit before)
    Tunables t1 = t; t1.blade_k_n_per_mm = rj.stiffness_n_per_mm;
    Reading rj1 = run2(jar, t1);
    printf("jar: curve give %.3f mm, single-number give %.3f mm, table %d points\n", rj2.squish_at_cap_mm, rj1.squish_at_cap_mm, tc.bend_n);
    // a surface that gives 0.4 mm at a light touch and then holds: report the 0.4 mm, as N per mm of give
    Sim2 step{20.0f, 1};
    Reading rs = run2(step, tc);
    CHECK_NEAR(rs.squish_at_cap_mm, 0.40, 0.04);
    CHECK_NEAR(rs.stiffness_n_per_mm, (0.8 - 0.2) / 0.40, 0.25);
    // a plain spring still reads as its stiffness
    Sim2 spring{20.0f, 2};
    Reading rp = run2(spring, tc);
    CHECK_NEAR(rp.stiffness_n_per_mm, 2.0, 0.2);
    printf("step fruit: give %.2f mm -> %.2f N/mm; 2 N/mm spring -> %.2f\n", rs.squish_at_cap_mm, rs.stiffness_n_per_mm, rp.stiffness_n_per_mm);
    // a short or flat press makes no table
    Reading bad; bad.outcome = Outcome::Reading; bad.n_points = 5;
    Tunables tb; CHECK(!buildBendTable(bad, tb) && tb.bend_n == 0);
  }

  // ---- force calibration as a curve (numbers from a real unit: the same 100 g moved the sensor 33 counts
  //      near rest and 96 near the post)
  {
    CalCurve c; calCurveBuild("51:1471;107.5:1448;221.8:1372;464.8:1042", 1488, -0.00952f, c);
    CHECK(c.n == 5);
    CHECK_NEAR(calForce(c, 1471 - 1488), 51 * 0.00980665, 1e-3);
    CHECK_NEAR(calForce(c, 1372 - 1488), 221.8 * 0.00980665, 1e-3);
    CHECK_NEAR(calForce(c, 1042 - 1488), 464.8 * 0.00980665, 1e-3);
    CHECK_NEAR(calForce(c, 0), 0, 1e-6);
    CHECK(calForce(c, 1410 - 1488) > calForce(c, 1448 - 1488) && calForce(c, 1410 - 1488) < calForce(c, 1372 - 1488));
    CHECK(calForce(c, 1000 - 1488) > calForce(c, 1042 - 1488));      // carries on past the last point
    CHECK(calForce(c, 1495 - 1488) < 0);                              // and below zero
    // the single number is badly off at a light press: that is what the curve fixes
    printf("40 counts in: curve %.2f N, single number %.2f N\n", calForce(c, -40), -40 * -0.00952f);
    // order of capture does not matter; one point, or a heavier weight that moved less, falls back to the single number
    CalCurve d; calCurveBuild("464.8:1042;51:1471;221.8:1372;107.5:1448", 1488, -0.00952f, d);
    CHECK(d.n == 5); CHECK_NEAR(calForce(d, -116), calForce(c, -116), 1e-6);
    CalCurve e; calCurveBuild("107.5:941", 1139, -0.00533f, e);
    CHECK(e.n < 3); CHECK_NEAR(calForce(e, -100), 0.533, 1e-4);
    CalCurve g; calCurveBuild("51:1471;107.5:1448;221.8:1450", 1488, -0.0095f, g);
    CHECK(g.n < 3);
  }

  if (failures) { printf("%d FAILURE(S)\n", failures); return 1; }
  printf("all tests passed\n");
  return 0;
}
