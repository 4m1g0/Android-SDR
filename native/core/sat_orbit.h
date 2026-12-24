// Orbits: port of websdr/apps/sat/orbit.py and catalog.py (web-sdr, GPL-3.0-or-later).  Needs no receiver.
// SGP4 is the near-earth branch (Hoots & Roehrich, Vallado et al.) with the WGS-72 constants.  Orbits with a period of 225 min or more
// (deep space, SDP4) are refused.  TEME to Earth-fixed uses only the sidereal rotation: an error of some tens of metres.
#pragma once
#include <string>
#include <vector>

namespace sdr::sat {

struct Elements {
    std::string name;
    int catnr = 0;
    double epoch = 0;                               // Unix time
    double incl = 0, node = 0, ecc = 0, argp = 0, ma = 0;   // radians
    double n = 0, bstar = 0;                        // rad / min (Kozai)
};

// Every valid set of a text with 2 or 3 lines per satellite; the others are skipped.
std::vector<Elements> parseTle(const std::string& text);

struct Vec3 {
    double x = 0, y = 0, z = 0;
};

class Sgp4 {
public:
    explicit Sgp4(const Elements& el);
    bool ok() const { return ok_; }                 // false: impossible or deep-space elements
    // Position (km) and velocity (km/s) in the TEME frame, minutes after the epoch.  False: decayed or diverged.
    bool propagate(double minutes, Vec3& r, Vec3& v) const;

private:
    bool ok_ = false, simple_ = false;
    Elements el_;
    double no_ = 0, mdot_ = 0, argpdot_ = 0, nodedot_ = 0, omgcof_ = 0, xmcof_ = 0, nodecf_ = 0, t2cof_ = 0, xlcof_ = 0, aycof_ = 0, delmo_ = 0,
           sinmao_ = 0, x7thm1_ = 0, cc1_ = 0, cc4_ = 0, cc5_ = 0, eta_ = 0, con41_ = 0, x1mth2_ = 0, d2_ = 0, d3_ = 0, d4_ = 0, t3cof_ = 0,
           t4cof_ = 0, t5cof_ = 0;
};

struct Look {
    double az = 0, el = 0, range = 0, rate = 0;     // degrees, km, km/s (+ = going away)
};

struct Geodetic {
    double lat = 0, lon = 0, alt = 0;               // degrees (lon -180..180), km, WGS-84
};

class Observer {
public:
    Observer(double lat, double lon, double altM);
    bool ok() const { return ok_; }
    Look look(const Vec3& r, const Vec3& v) const;  // Earth-fixed

private:
    bool ok_;
    Vec3 pos_, south_, east_, up_;
};

class Satellite {
public:
    explicit Satellite(const Elements& el) : el_(el), prop_(el) {}
    bool ok() const { return prop_.ok(); }
    const Elements& elements() const { return el_; }
    bool ecef(double unix, Vec3& r, Vec3& v) const;
    bool look(const Observer& obs, double unix, Look& out) const;
    bool subpoint(double unix, Geodetic& out) const;

private:
    Elements el_;
    Sgp4 prop_;
};

struct Pass {
    double aos = 0, tca = 0, los = 0, maxEl = 0, aosAz = 0, tcaAz = 0, losAz = 0;
    bool inProgress = false;                        // already above the horizon at the start of the window
};

// Passes over the 0 degree horizon in [from, from + hours] whose highest elevation is at least minEl.  False: the orbit diverged.
bool predictPasses(const Satellite& sat, const Observer& obs, double from, double hours, double minEl, std::vector<Pass>& out);

inline double dopplerHz(double freqHz, double rangeRateKms) { return -freqHz * rangeRateKms / 299792.458; }     // shift, to add to freqHz

// ------------------------------------------------------------------ JSON for the application
// {"passes":[{catnr,name,aos,los,tca,max_el,aos_az,los_az,tca_az,duration,in_progress,epoch,hint,track:[[t,az,el],...]}]} by AOS; track has 48 points.
// hint: advice about the antenna, only for the satellites of the catalogue.  An impossible position: {"passes":[],"error":"..."}.
std::string passesJson(const std::string& tleText, double lat, double lon, double altM, double fromUnix, double hours, double minElevation);
// {"sats":[{catnr,name,az,el,range_km,range_rate,lat,lon,alt_km,epoch}]}
std::string liveJson(const std::string& tleText, double lat, double lon, double altM, double unix);
// {"track":[[t,lat,lon],...]}: ground track of a satellite, at most 2000 points; with an observer, [t,lat,lon,az,el,range,rate]
std::string groundTrackJson(const std::string& tleText, int catnr, double fromUnix, double toUnix, double stepS, const Observer* obs = nullptr);
// {"satellites":[{catnr,name,label,freq_hz,freqs_hz,decoder,bw_hz,status,status_text,group,enabled,note}]}
std::string catalogJson();

}  // namespace sdr::sat
