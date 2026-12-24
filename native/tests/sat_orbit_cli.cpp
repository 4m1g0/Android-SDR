// Test program of the orbits.  The text with the TLEs comes from stdin.
//   sat_orbit_cli state <minutes ...>                                position and velocity (TEME) of every satellite; "error" if there is none
//   sat_orbit_cli passes <lat> <lon> <alt> <from> <hours> <min_el>   the JSON of the application, and so the rest
//   sat_orbit_cli live <lat> <lon> <alt> <unix>
//   sat_orbit_cli track <catnr> <from> <to> <step> [<lat> <lon>]
//   sat_orbit_cli catalog
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iterator>

#include "sat_orbit.h"

int main(int argc, char** argv) {
    using namespace sdr::sat;
    if (argc < 2) return 2;
    const auto num = [&](int i) { return i < argc ? atof(argv[i]) : 0.0; };
    const std::string cmd = argv[1];
    if (cmd == "catalog") return puts(catalogJson().c_str()), 0;
    const std::string text{std::istreambuf_iterator<char>(std::cin), {}};
    if (cmd == "passes") {
        puts(passesJson(text, num(2), num(3), num(4), num(5), num(6), num(7)).c_str());
    } else if (cmd == "live") {
        puts(liveJson(text, num(2), num(3), num(4), num(5)).c_str());
    } else if (cmd == "track") {
        const Observer obs(num(6), num(7), 0);
        puts(groundTrackJson(text, atoi(argv[2]), num(3), num(4), num(5), argc > 7 ? &obs : nullptr).c_str());
    } else if (cmd == "state") {
        for (const Elements& e : parseTle(text)) {
            const Sgp4 s(e);
            for (int i = 2; i < argc; ++i) {
                Vec3 r, v;
                if (s.propagate(num(i), r, v)) printf("%d %s %.9f %.9f %.9f %.12f %.12f %.12f\n", e.catnr, argv[i], r.x, r.y, r.z, v.x, v.y, v.z);
                else printf("%d %s error\n", e.catnr, argv[i]);
            }
        }
    } else {
        return 2;
    }
    return 0;
}
