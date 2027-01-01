// The rate the game is held to (src/host/pace.h), played through with made-up phones.
#include "../src/host/pace.h"
#include <cstdio>
using native::Pace;
static int failed = 0;
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s (t %.1f step %d)\n", __LINE__, #x, t, p.step); ++failed; } } while (0)
struct Run {
    Pace p; double t = 0; int changes = 0; int user = 60; double at30 = 0, at40 = 0, other = 0;
    int Rate() { return p.step && p.step < user ? p.step : user; }
    // A phone that needs `need` seconds a frame.
    void Play(double secs, double need, bool sixty = false) {
        for (double end = t + secs; t < end;) {
            const double due = 1.0 / Rate();
            const double took = need > due ? need : due;
            t += took; (Rate() == 30 ? at30 : Rate() == 40 ? at40 : other) += took;
            changes += p.Frame(t, need < due, Rate(), sixty, user);
        }
    }
    void Stall(double secs) { t += secs; changes += p.Frame(t, false, Rate(), false, user); }
};
int main() {
    { // 0.15 on the test phone: menu at 60, a load in pieces, menu again
        Run r; auto& p = r.p; auto& t = r.t;
        r.Play(8, 0.010); r.Stall(3); r.Play(0.5, 0.05); r.Stall(6); r.Play(2, 0.05); r.Play(20, 0.010);
        CHECK(p.step == 0); CHECK(r.changes == 0);
    }
    { // single hitches now and then
        Run r; auto& p = r.p; auto& t = r.t;
        for (int i = 0; i < 20; ++i) { r.Play(4, 0.012); r.Stall(0.3); }
        CHECK(p.step == 0);
    }
    { // holds 40, not 60: goes there, tries 60 rarely
        Run r; auto& p = r.p; auto& t = r.t;
        r.Play(15, 0.022); CHECK(p.step == 40);
        r.at40 = 0; r.Play(300, 0.022); CHECK(r.at40 > 250);
    }
    { // holds 30 only, then the place gets easier: back at 60 soon
        Run r; auto& p = r.p; auto& t = r.t;
        r.Play(10, 0.031); r.at30 = 0; r.Play(300, 0.031); CHECK(r.at30 > 250);
        r.Play(100, 0.012); CHECK(p.step == 0);
        r.Play(40, 0.031); r.Stall(3); r.Play(25, 0.012); CHECK(p.step == 0);
    }
    { // a screen held to 60: never 40
        Run r; auto& p = r.p; auto& t = r.t;
        r.Play(10, 0.022, true); r.at30 = 0; r.Play(300, 0.022, true); CHECK(r.at30 > 250); CHECK(r.at40 == 0);
    }
    { // the player's own limit of 40 or 30
        Run r; auto& p = r.p; auto& t = r.t; r.user = 40; r.Play(40, 0.012); CHECK(p.step == 0);
        r.Play(10, 0.031); r.at30 = 0; r.Play(300, 0.031); CHECK(r.at30 > 250);
        Run q; q.user = 30; q.Play(60, 0.05); if (q.p.step) { puts("FAILED: below a limit of 30"); ++failed; }
    }
    { // 120 asked for: a phone that holds it stays there, one that holds 60 goes to 60, not to 40
        Run r; auto& p = r.p; auto& t = r.t; r.user = 120; r.Play(60, 0.007); CHECK(p.step == 0);
        r.Play(15, 0.015); CHECK(p.step == 60);
        r.Play(30, 0.031); r.Stall(3); r.Play(60, 0.007); CHECK(p.step == 0);
    }
    { // the phone of 29 December: the screen does the waiting, the pacing never sleeps; hot, so 40 at most
        Pace p; double t = 0, at40 = 0; int tries = 0;
        auto play = [&](double secs, double work, double gpu, double two_cost) {
            for (double end = t + secs; t < end;) {
                const int limit = p.step == 30 ? 30 : 40;
                const double took = std::max({1.0 / limit, work, gpu + (limit == 40 && p.two ? two_cost : 0)});
                t += took; if (limit == 40) at40 += took;
                tries += p.Frame(t, native::Spare(false, limit, work, gpu), limit, false, 60, gpu) && p.step != 30;
            }
        };
        play(60, 0.017, 0.022, 0.012); CHECK(p.step != 30); CHECK(!p.two);  // the second picture goes, 40 stays
        play(20, 0.017, 0.032, 0); CHECK(p.step == 30);
        tries = 0; play(400, 0.017, 0.032, 0); CHECK(p.step == 30); CHECK(tries <= 6);  // cannot hold 40: tried ever more rarely
        play(130, 0.017, 0.022, 0.012); CHECK(p.step != 30);  // can again: back by itself
        play(60, 0.017, 0.010, 0.002); CHECK(p.two);
        play(20, 0.030, 0.010, 0); CHECK(p.step == 30); tries = 0; play(100, 0.030, 0.010, 0); CHECK(tries == 0);  // the CPU cannot: no tries
    }
    // a picture in between must never keep the game slower than it could be (45 stuck at 30 on the Mac, 2026-12-29)
    for (double need = 2; need < 12; need += 0.1) for (int limit : {0, 60, 45, 40, 30}) {
        const double can = std::max(need, limit ? 120.0 / limit : 2.0);
        double usual = 12;  // after a slow second
        for (int i = 0; i < 400; ++i) usual += (std::max(can, 2 * native::FirstPart(usual, limit)) - usual) * 0.1;
        if (usual > can + 0.05) { printf("FAILED: need %.1f, limit %d: %.2f refreshes a frame\n", need, limit, usual); ++failed; }
        if (native::FirstPart(usual, limit) > usual / 2 + 0.26) { printf("FAILED: more than half at %.2f\n", usual); ++failed; }
    }
    printf("pace: %d failed\n", failed);
    return failed != 0;
}
