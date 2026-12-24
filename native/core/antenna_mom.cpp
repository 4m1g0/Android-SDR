// Thin-wire method of moments: see antenna_mom.h.
#include "antenna_mom.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>

namespace sdr::antenna {

constexpr double kEps0 = 1.0 / (kMu0 * kC0 * kC0), kEta0 = kMu0 * kC0;
constexpr int kMaxSegments = 260;
constexpr double kG0 = 0.21132486540518711775, kG1 = 0.78867513459481288225;       // 2-point Gauss in (0, 1)

static Vec3 operator+(const Vec3& p, const Vec3& q) { return {p.x + q.x, p.y + q.y, p.z + q.z}; }
static Vec3 operator-(const Vec3& p, const Vec3& q) { return {p.x - q.x, p.y - q.y, p.z - q.z}; }
static Vec3 operator*(const Vec3& p, double k) { return {p.x * k, p.y * k, p.z * k}; }
static double dot(const Vec3& p, const Vec3& q) { return p.x * q.x + p.y * q.y + p.z * q.z; }
static double norm(const Vec3& p) { return std::sqrt(dot(p, p)); }
static Vec3 mirror(const Vec3& p) { return {p.x, p.y, -p.z}; }

bool finite(double v) {
    uint64_t b;
    std::memcpy(&b, &v, sizeof b);
    volatile uint64_t bits = b;                     // or clang recognises the test and, with -ffast-math, takes it as always true
    return (bits >> 52 & 0x7ff) != 0x7ff;
}

// Sine and cosine that the compiler can vectorise; the error is about 1e-16 + 1e-16 |x|, for |x| < 1e9.
static inline void sinCos(double x, double& s, double& c) {
    const int n = static_cast<int>(x * (2 / kPiD) + (x >= 0 ? 0.5 : -0.5));
    const double r = x - n * (kPiD / 2), q = r * r;
    const double sr = r * (1 + q * (-1 / 6. + q * (1 / 120. + q * (-1 / 5040. + q * (1 / 362880. + q * (-1 / 39916800. + q * (1 / 6227020800.
                      - q / 1307674368000.)))))));
    const double cr = 1 + q * (-1 / 2. + q * (1 / 24. + q * (-1 / 720. + q * (1 / 40320. + q * (-1 / 3628800. + q * (1 / 479001600.
                      + q * (-1 / 87178291200. + q / 20922789888000.)))))));
    const double s0 = n & 1 ? cr : sr, c0 = n & 1 ? sr : cr;
    s = n & 2 ? -s0 : s0;
    c = (n + 1) & 2 ? -c0 : c0;
}

bool solveLinear(std::vector<cd>& a, int n, std::vector<cd>& b, int m) {
    // real and imaginary parts apart, each row followed by its right-hand sides
    const int w = n + m;
    std::vector<double> re(static_cast<size_t>(n) * w), im(re.size());
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < w; ++j) {
            const cd v = j < n ? a[static_cast<size_t>(i) * n + j] : b[static_cast<size_t>(i) * m + j - n];
            re[static_cast<size_t>(i) * w + j] = v.real();
            im[static_cast<size_t>(i) * w + j] = v.imag();
        }
    }
    const auto subtract = [&](int row, int from, int first, double fr, double fi) {        // row -= f * from
        double *xr = &re[static_cast<size_t>(row) * w], *xi = &im[static_cast<size_t>(row) * w];
        const double *yr = &re[static_cast<size_t>(from) * w], *yi = &im[static_cast<size_t>(from) * w];
        for (int j = first; j < w; ++j) {
            xr[j] -= fr * yr[j] - fi * yi[j];
            xi[j] -= fr * yi[j] + fi * yr[j];
        }
    };
    for (int k = 0; k < n; ++k) {
        int p = k;
        double best = -1;
        for (int i = k; i < n; ++i) {
            const double r = re[static_cast<size_t>(i) * w + k], q = im[static_cast<size_t>(i) * w + k], v = r * r + q * q;
            if (v > best) best = v, p = i;
        }
        if (!(best > 1e-280) || !finite(best)) return false;
        if (p != k) {
            std::swap_ranges(re.begin() + static_cast<ptrdiff_t>(k) * w, re.begin() + static_cast<ptrdiff_t>(k + 1) * w, re.begin() + static_cast<ptrdiff_t>(p) * w);
            std::swap_ranges(im.begin() + static_cast<ptrdiff_t>(k) * w, im.begin() + static_cast<ptrdiff_t>(k + 1) * w, im.begin() + static_cast<ptrdiff_t>(p) * w);
        }
        const double dr = re[static_cast<size_t>(k) * w + k] / best, di = -im[static_cast<size_t>(k) * w + k] / best;     // 1 / pivot
        for (int i = k + 1; i < n; ++i) {
            const double r = re[static_cast<size_t>(i) * w + k], q = im[static_cast<size_t>(i) * w + k];
            subtract(i, k, k + 1, r * dr - q * di, r * di + q * dr);
        }
    }
    for (int k = n - 1; k >= 0; --k) {
        const cd inv = std::conj(cd(re[static_cast<size_t>(k) * w + k], im[static_cast<size_t>(k) * w + k])) /
                       (std::pow(re[static_cast<size_t>(k) * w + k], 2) + std::pow(im[static_cast<size_t>(k) * w + k], 2));
        for (int c = 0; c < m; ++c) {
            cd v(re[static_cast<size_t>(k) * w + n + c], im[static_cast<size_t>(k) * w + n + c]);
            for (int j = k + 1; j < n; ++j) v -= cd(re[static_cast<size_t>(k) * w + j], im[static_cast<size_t>(k) * w + j]) * b[static_cast<size_t>(j) * m + c];
            b[static_cast<size_t>(k) * m + c] = v * inv;
        }
    }
    for (const cd& v : b)
        if (!finite(v.real()) || !finite(v.imag())) return false;
    return true;
}

void legendre(int n, std::vector<double>& x, std::vector<double>& w) {
    x.assign(n, 0);
    w.assign(n, 0);
    for (int i = 0; i < n; ++i) {
        double t = -std::cos(kPiD * (i + 0.75) / (n + 0.5)), d = 1;
        for (int it = 0; it < 100; ++it) {
            double p0 = 1, p1 = t;
            for (int k = 2; k <= n; ++k) {
                const double p2 = ((2 * k - 1) * t * p1 - (k - 1) * p0) / k;
                p0 = p1;
                p1 = p2;
            }
            d = n * (t * p1 - p0) / (t * t - 1);
            const double step = p1 / d;
            t -= step;
            if (std::fabs(step) < 1e-15) break;
        }
        x[i] = t;
        w[i] = 2 / ((1 - t * t) * d * d);
    }
}

Wires::Wires(const std::vector<Wire>& wires, const std::vector<Port>& ports, double segLen, bool ground, double sigma)
    : ports_(static_cast<int>(ports.size())), ground_(ground), sigma_(sigma) {
    std::map<std::pair<int, int>, int> first;       // (wire, vertex) -> end next to it, of the span that leaves the vertex if there is one
    long total = 0;
    for (size_t w = 0; w < wires.size(); ++w) {
        const auto& p = wires[w].pts;
        const double r = wires[w].r;
        for (size_t v = 0; v + 1 < p.size(); ++v) {
            const double length = norm(p[v + 1] - p[v]);
            if (!(length > 0)) throw Error("zero-length wire");
            const double want = std::ceil(length / segLen - 1e-9), most = std::floor(length / (2 * r));   // segments longer than the diameter
            const int n = static_cast<int>(std::clamp(std::min(want, most), 1.0, 1e6));
            const int at = static_cast<int>(a_.size());
            total += n;
            if (total > kMaxSegments) continue;
            first[{w, v}] = 2 * at;
            for (int i = 0; i < n; ++i) {
                const double t0 = static_cast<double>(i) / n, t1 = static_cast<double>(i + 1) / n;
                a_.push_back(p[v] * (1 - t0) + p[v + 1] * t0);
                b_.push_back(p[v] * (1 - t1) + p[v + 1] * t1);
                rad_.push_back(r);
            }
            first[{w, v + 1}] = 2 * (at + n - 1) + 1;
        }
    }
    if (total > kMaxSegments) throw Error("too many segments (" + std::to_string(total) + ")");
    s_ = static_cast<int>(a_.size());
    if (!s_) throw Error("the antenna has no wires");
    for (int i = 0; i < s_; ++i) {
        const Vec3 d = b_[i] - a_[i];
        h_.push_back(norm(d));
        u_.push_back(d * (1 / h_[i]));
    }
    basis();
    const size_t n = basis_.size();
    if (!n) throw Error("the antenna is not connected");
    v_.assign(n * ports_, 0);
    for (int p = 0; p < ports_; ++p) {
        const int e = first.at({ports[p].wire, ports[p].vertex});
        for (size_t m = 0; m < n; ++m)
            for (int i = 0; i < 2; ++i)
                if (basis_[m].end[i] == e && std::fabs(basis_[m].val[i]) > 0.5) v_[m * ports_ + p] = basis_[m].val[i];
    }
    parts_.resize(ground ? 2 : 1);
    geometry(parts_[0], false);
    if (ground) geometry(parts_[1], true);
    if (sigma > 0) {                                // integral of the product of two functions along the wire, over the radius
        overlap_.assign(n * n, 0);
        for (size_t m = 0; m < n; ++m) {
            for (size_t k = 0; k < n; ++k) {
                double v = 0;
                for (int i = 0; i < 2; ++i) {
                    for (int j = 0; j < 2; ++j) {
                        const int e = basis_[m].end[i], g = basis_[k].end[j], s = e / 2;
                        if (s == g / 2) v += basis_[m].val[i] * basis_[k].val[j] * h_[s] / (e == g ? 3 : 6) / rad_[s];
                    }
                }
                overlap_[m * n + k] = v;
            }
        }
    }
}

// A node where k ends meet gets k - 1 functions, so the currents always add up to zero; an end on the ground is connected to it.
void Wires::basis() {
    const double tol = 1e-4 * *std::min_element(h_.begin(), h_.end());
    const auto end = [&](int e) -> const Vec3& { return e % 2 ? b_[e / 2] : a_[e / 2]; };
    const auto out = [](int e) { return e % 2 ? -1.0 : 1.0; };              // sign of a current that leaves the node through that end
    std::vector<char> used(2 * s_, 0);
    for (int e = 0; e < 2 * s_; ++e) {
        if (used[e]) continue;
        const bool grounded = ground_ && std::fabs(end(e).z) < tol;
        for (int g = e; g < 2 * s_; ++g) {
            if (used[g] || norm(end(g) - end(e)) >= tol) continue;
            used[g] = 1;
            Basis b;
            if (grounded) {
                b.end[0] = b.end[1] = g;
                b.val[0] = out(g);
            } else if (g != e) {
                b.end[0] = e;
                b.end[1] = g;
                b.val[0] = -out(e);
                b.val[1] = out(g);
            } else {
                continue;
            }
            basis_.push_back(b);
        }
    }
}

// All that does not depend on the frequency.  The 1/R part of the kernel is integrated in closed form along the source and by Gauss
// quadrature along the test segment.
void Wires::geometry(Part& p, bool image) const {
    const size_t s = s_;
    p.sign = image ? -1 : 1;
    p.stat.assign(s * s * 4, 0);
    p.dist.resize(s * s * 4);
    p.weight.resize(s * s);
    p.dot.resize(s * s);
    std::vector<double> gx, gw;
    legendre(6, gx, gw);
    std::vector<Vec3> src(s), dir(s);
    for (size_t j = 0; j < s; ++j) {
        src[j] = image ? mirror(a_[j]) : a_[j];
        dir[j] = image ? mirror(u_[j]) : u_[j];
    }
    for (size_t t = 0; t < s; ++t) {
        for (int q = 0; q < 6; ++q) {
            const double g = (gx[q] + 1) / 2, w = gw[q] / 2 * h_[t];
            const Vec3 obs = a_[t] + u_[t] * (h_[t] * g);
            for (size_t j = 0; j < s; ++j) {
                const Vec3 v = obs - src[j];
                const double h = h_[j], x = dot(v, dir[j]), a2 = (rad_[t] * rad_[t] + rad_[j] * rad_[j]) / 2;
                const double rho2 = std::max(dot(v, v) - x * x, 0.0) + a2, rho = std::sqrt(rho2);
                const double i0 = std::asinh((h - x) / rho) + std::asinh(x / rho);
                const double i1 = (std::sqrt((h - x) * (h - x) + rho2) - std::sqrt(x * x + rho2) + x * i0) / h;
                double* o = &p.stat[(t * s + j) * 4];                       // [test shape][source shape]: falling, rising
                o[0] += w * (1 - g) * (i0 - i1);
                o[1] += w * (1 - g) * i1;
                o[2] += w * g * (i0 - i1);
                o[3] += w * g * i1;
            }
        }
        const Vec3 o[2] = {a_[t] + u_[t] * (h_[t] * kG0), a_[t] + u_[t] * (h_[t] * kG1)};
        for (size_t j = 0; j < s; ++j) {
            const Vec3 q[2] = {src[j] + dir[j] * (h_[j] * kG0), src[j] + dir[j] * (h_[j] * kG1)};
            const double a2 = (rad_[t] * rad_[t] + rad_[j] * rad_[j]) / 2;
            for (int i = 0; i < 4; ++i) {
                const Vec3 d = o[i / 2] - q[i % 2];
                p.dist[(t * s + j) * 4 + i] = std::sqrt(dot(d, d) + a2);
            }
            p.weight[t * s + j] = h_[t] * h_[j] / 4;
            p.dot[t * s + j] = p.sign * dot(u_[t], dir[j]);
        }
    }
}

void Wires::matrix(double f, std::vector<cd>& z) const {
    const size_t s = s_, n = basis_.size();
    const double w = 2 * kPiD * f, k = w / kC0;
    std::vector<cd> a(4 * s * s), g(s * s);         // vector potential between ends, scalar potential between segments
    std::vector<double> re(4 * s), im(4 * s);
    for (const Part& p : parts_) {
        for (size_t t = 0; t < s; ++t) {
            const double* r = &p.dist[t * s * 4];
            for (size_t i = 0; i < 4 * s; ++i) {
                double si, co;
                sinCos(k * r[i], si, co);
                re[i] = (co - 1) / r[i];
                im[i] = -si / r[i];
            }
            for (size_t j = 0; j < s; ++j) {
                const double we = p.weight[t * s + j], *st = &p.stat[(t * s + j) * 4];
                const auto part = [&](const std::vector<double>& x, double o[4]) {           // Gauss points -> shapes, both sides
                    const double* v = &x[4 * j];
                    const double p00 = v[0] * kG1 + v[2] * kG0, p01 = v[1] * kG1 + v[3] * kG0, p10 = v[0] * kG0 + v[2] * kG1, p11 = v[1] * kG0 + v[3] * kG1;
                    o[0] = we * (p00 * kG1 + p01 * kG0);
                    o[1] = we * (p00 * kG0 + p01 * kG1);
                    o[2] = we * (p10 * kG1 + p11 * kG0);
                    o[3] = we * (p10 * kG0 + p11 * kG1);
                };
                double x[4], y[4];
                part(re, x);
                part(im, y);
                double sr = 0, si = 0;
                for (int i = 0; i < 4; ++i) {
                    x[i] += st[i];
                    sr += x[i];
                    si += y[i];
                    a[(2 * t + i / 2) * 2 * s + 2 * j + i % 2] += cd(x[i], y[i]) * p.dot[t * s + j];
                }
                g[t * s + j] += cd(sr, si) * p.sign;
            }
        }
    }
    const double ca = w * kMu0 / (4 * kPiD), cg = -1 / (4 * kPiD * w * kEps0);                 // both times j
    z.assign(n * n, 0);
    for (size_t m = 0; m < n; ++m) {
        for (size_t c = 0; c < n; ++c) {
            cd sum = 0;
            for (int i = 0; i < 2; ++i) {
                for (int j = 0; j < 2; ++j) {
                    const int e = basis_[m].end[i], o = basis_[c].end[j];
                    const double v = basis_[m].val[i] * basis_[c].val[j], d = (e % 2 ? 1 : -1) / h_[e / 2] * (o % 2 ? 1 : -1) / h_[o / 2];
                    sum += v * (ca * a[e * 2 * s + o] + cg * d * g[(e / 2) * s + o / 2]);
                }
            }
            z[m * n + c] = cd(-sum.imag(), sum.real());
        }
    }
    const double skin = sigma_ > 0 ? std::sqrt(w * kMu0 / (2 * sigma_)) / (2 * kPiD) : 0;
    for (size_t m = 0; m < n; ++m) {
        for (size_t c = 0; c <= m; ++c) {
            cd v = (z[m * n + c] + z[c * n + m]) / 2.0;
            if (sigma_ > 0) v += skin * cd(1, 1) * overlap_[m * n + c];
            z[m * n + c] = z[c * n + m] = v;
        }
    }
}

void Wires::solve(double f, std::vector<cd>& y, std::vector<cd>& cur) const {
    const int n = static_cast<int>(basis_.size());
    std::vector<cd> z;
    matrix(f, z);
    cur.assign(v_.begin(), v_.end());
    if (!solveLinear(z, n, cur, ports_)) throw Error("the model of this antenna cannot be solved");
    y.assign(static_cast<size_t>(ports_) * ports_, 0);
    for (int m = 0; m < n; ++m)
        for (int p = 0; p < ports_; ++p)
            for (int q = 0; q < ports_; ++q) y[p * ports_ + q] += v_[m * ports_ + p] * cur[m * ports_ + q];
}

std::vector<cd> Wires::endCurrents(const std::vector<cd>& cur) const {
    std::vector<cd> c(2 * s_);
    for (size_t m = 0; m < basis_.size(); ++m)
        for (int i = 0; i < 2; ++i) c[basis_[m].end[i]] += basis_[m].val[i] * cur[m];
    return c;
}

double Wires::lossPower(const std::vector<cd>& cur, double f) const {
    if (!(sigma_ > 0)) return 0;
    const std::vector<cd> c = endCurrents(cur);
    double sum = 0;
    for (int i = 0; i < s_; ++i)
        sum += (std::norm(c[2 * i]) + std::norm(c[2 * i + 1]) + (std::conj(c[2 * i]) * c[2 * i + 1]).real()) * h_[i] / 3 / rad_[i];
    return 0.5 * sum * std::sqrt(kPiD * f * kMu0 / sigma_) / (2 * kPiD);
}

void Wires::far(const std::vector<cd>& cur, double f, const double* theta, const double* phi, size_t n, cd* eTheta, cd* ePhi) const {
    const double k = 2 * kPiD * f / kC0;
    const std::vector<cd> c = endCurrents(cur);
    const size_t np = (ground_ ? 4 : 2) * static_cast<size_t>(s_);          // current moments at the Gauss points, and their images
    std::vector<double> px(np), py(np), pz(np), xr(np), xi(np), yr(np), yi(np), zr(np), zi(np);
    for (int i = 0; i < 2 * s_; ++i) {
        const int s = i / 2;
        const double g = i % 2 ? kG1 : kG0;
        const Vec3 p = a_[s] + u_[s] * (h_[s] * g);
        const cd m = (c[2 * s] * (1 - g) + c[2 * s + 1] * g) * (h_[s] / 2);
        const auto put = [&](size_t at, double sign, double z) {
            px[at] = k * p.x, py[at] = k * p.y, pz[at] = k * z;
            xr[at] = sign * m.real() * u_[s].x, xi[at] = sign * m.imag() * u_[s].x;
            yr[at] = sign * m.real() * u_[s].y, yi[at] = sign * m.imag() * u_[s].y;
            zr[at] = m.real() * u_[s].z, zi[at] = m.imag() * u_[s].z;
        };
        put(i, 1, p.z);
        if (ground_) put(2 * static_cast<size_t>(s_) + i, -1, -p.z);
    }
    const cd scale(0, -k * std::sqrt(kEta0 / 2) / (4 * kPiD));
    for (size_t d = 0; d < n; ++d) {
        const double st = std::sin(theta[d]), ct = std::cos(theta[d]), sp = std::sin(phi[d]), cp = std::cos(phi[d]);
        if (ground_ && ct < -1e-9) {
            eTheta[d] = ePhi[d] = 0;
            continue;
        }
        const double x = st * cp, y = st * sp;
        double ar = 0, ai = 0, br = 0, bi = 0, cr = 0, ci = 0;
        for (size_t i = 0; i < np; ++i) {
            double s, o;
            sinCos(x * px[i] + y * py[i] + ct * pz[i], s, o);
            ar += o * xr[i] - s * xi[i], ai += o * xi[i] + s * xr[i];
            br += o * yr[i] - s * yi[i], bi += o * yi[i] + s * yr[i];
            cr += o * zr[i] - s * zi[i], ci += o * zi[i] + s * zr[i];
        }
        eTheta[d] = scale * cd(ar * ct * cp + br * ct * sp - cr * st, ai * ct * cp + bi * ct * sp - ci * st);
        ePhi[d] = scale * cd(br * cp - ar * sp, bi * cp - ai * sp);
    }
}

// Total radiated power: Gauss-Legendre in cos(theta), uniform in phi.
double Wires::radiated(const std::vector<cd>& cur, double f) const {
    Vec3 lo = a_[0], hi = a_[0];
    for (const auto* list : {&a_, &b_}) {
        for (const Vec3& p : *list) {
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
        }
    }
    const double k = 2 * kPiD * f / kC0, span = k * (norm(hi - lo) + (ground_ ? 2 * hi.z : 0));
    const int n = static_cast<int>(std::clamp(span * 0.75 + 10, 12.0, 48.0)), m = static_cast<int>(std::clamp(1.3 * n, 16.0, 96.0));
    std::vector<double> x, w, ph(m), th(m);
    legendre(n, x, w);
    for (int i = 0; i < m; ++i) ph[i] = i * 2 * kPiD / m;
    std::vector<cd> et(m), ep(m);
    double sum = 0;
    for (int i = 0; i < n; ++i) {
        std::fill(th.begin(), th.end(), std::acos(ground_ ? (x[i] + 1) / 2 : x[i]));
        far(cur, f, th.data(), ph.data(), m, et.data(), ep.data());
        double row = 0;
        for (int j = 0; j < m; ++j) row += std::norm(et[j]) + std::norm(ep[j]);
        sum += row * w[i] / (ground_ ? 2 : 1);
    }
    return sum * 2 * kPiD / m;
}

}  // namespace sdr::antenna
