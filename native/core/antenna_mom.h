// Thin-wire method of moments for antennas made of straight segments: port of websdr/apps/antennas/mom.py (web-sdr, GPL-3.0-or-later).
// Mixed-potential integral equation, triangular currents over pairs of segments, Galerkin testing, reduced thin-wire kernel; an optional
// perfect ground at z = 0 by images.  Time convention exp(+jwt), peak values, SI units.  Valid for thin, well separated wires.
#pragma once
#include <complex>
#include <stdexcept>
#include <string>
#include <vector>

namespace sdr::antenna {

using cd = std::complex<double>;
constexpr double kPiD = 3.14159265358979323846;
constexpr double kC0 = 299792458.0;
constexpr double kMu0 = 4e-7 * kPiD;

struct Error : std::runtime_error {                 // its text is for the user
    using std::runtime_error::runtime_error;
};
struct Vec3 {
    double x = 0, y = 0, z = 0;
};
struct Wire {
    std::vector<Vec3> pts;
    double r = 0;                                   // radius
};
struct Port {                                       // a gap at the start of the span that leaves that vertex
    int wire = 0, vertex = 0;
};

bool finite(double v);                              // works with -ffast-math too
// a x = b by LU with partial pivoting; a: n x n, b: n x m, by rows; x is left in b.  False if a is singular.
bool solveLinear(std::vector<cd>& a, int n, std::vector<cd>& b, int m);
void legendre(int n, std::vector<double>& x, std::vector<double>& w);       // Gauss-Legendre in (-1, 1), ascending

class Wires {
public:
    // segLen: longest segment.  sigma: conductivity, 0 = no loss.
    Wires(const std::vector<Wire>& wires, const std::vector<Port>& ports, double segLen, bool ground = false, double sigma = 0);

    // y: port admittances (ports x ports); cur: currents for 1 V at each port (basis functions x ports)
    void solve(double f, std::vector<cd>& y, std::vector<cd>& cur) const;
    double lossPower(const std::vector<cd>& cur, double f) const;           // lost in the wires; one column of currents
    // Fields of n directions scaled so that |E|^2 is the power per unit solid angle (W/sr)
    void far(const std::vector<cd>& cur, double f, const double* theta, const double* phi, size_t n, cd* eTheta, cd* ePhi) const;
    double radiated(const std::vector<cd>& cur, double f) const;
    int segments() const { return s_; }
    int ports() const { return ports_; }
    bool ground() const { return ground_; }

private:
    struct Part {                                   // sources: the wires, or their image; [test][source][4]
        std::vector<double> stat, dist, weight, dot;
        double sign = 1;
    };
    struct Basis {                                  // a function has a value at one or two ends of segments (end = 2 * segment + 0 / 1)
        int end[2] = {0, 0};
        double val[2] = {0, 0};
    };
    void basis();
    void geometry(Part& p, bool image) const;
    void matrix(double f, std::vector<cd>& z) const;
    std::vector<cd> endCurrents(const std::vector<cd>& cur) const;

    int s_ = 0, ports_ = 0;
    bool ground_;
    double sigma_;
    std::vector<Vec3> a_, b_, u_;
    std::vector<double> h_, rad_;
    std::vector<Basis> basis_;
    std::vector<double> v_;                         // excitation: basis functions x ports
    std::vector<double> overlap_;                   // for the loss of the wires
    std::vector<Part> parts_;
};

}  // namespace sdr::antenna
