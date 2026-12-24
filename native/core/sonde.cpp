// The Decoder of the radiosonde application.
#include "sonde.h"

#include "json.h"

namespace sdr::sonde {

class SondeDecoder : public Decoder {
public:
    void configure(double centerHz, double sampleRate) override {
        rx_.reset();
        if (sampleRate < 48000) return;
        fs_ = sampleRate;
        rx_ = std::make_unique<Receiver>(centerHz, sampleRate, cal_, auto_, manual_);
        every_ = std::max(1, static_cast<int>(std::lrint(1 / rx_->batchSeconds())));
        batches_ = 0;
    }

    void process(const cf* iq, size_t n, double now, DecoderOutput& out) override {
        if (!rx_) return;
        rx_->process(iq, n, [&](size_t used, std::vector<Telemetry>& msgs) {
            const double t = now - static_cast<double>(n - used) / fs_;
            for (const Telemetry& m : msgs) frames_ += tracker_.update(m, t);
            if (++batches_ < every_) return;
            batches_ = 0;
            out.messages.push_back(snapshot(t));
        });
    }

    bool set(const std::string& key, const std::string& value) override {
        if (key == "home") return setHome(value);
        if (key == "auto" && (value == "0" || value == "1")) {
            auto_ = value == "1";
            if (rx_) rx_->setAuto(auto_);
            return true;
        }
        if (key != "manual_hz" || value.size() > 20 || value.find_first_not_of("0123456789.") != std::string::npos) return false;
        const double hz = std::strtod(value.c_str(), nullptr);
        if (!value.empty() && (hz < 1e6 || hz > 6e9)) return false;
        manual_ = value.empty() ? std::nullopt : std::optional<double>(hz);
        if (rx_) rx_->setManual(manual_);
        return true;
    }

private:
    bool setHome(const std::string& value) {        // "lat,lon" or "lat,lon,height in metres"
        const size_t a = value.find(','), b = a == std::string::npos ? a : value.find(',', a + 1);
        std::optional<LatLon> home;
        if (!parseHome(value.substr(0, b), home)) return false;
        double alt = 0;
        if (b != std::string::npos) {
            const std::string s = value.substr(b + 1);
            char* e = nullptr;
            if (s.empty() || s.size() > 12 || s.find_first_not_of("0123456789+-. ") != std::string::npos) return false;
            alt = std::strtod(s.c_str(), &e);
            if (e == s.c_str() || *e || alt < -500 || alt > 9000) return false;
        }
        tracker_.home.reset();
        if (home) tracker_.home = Place{home->lat, home->lon, alt};
        return true;
    }

    std::string snapshot(double now) {
        tracker_.expire(now);
        const std::vector<ChannelInfo> channels = rx_->channels();
        std::string list = "[";
        int64_t locked = 0;
        for (const ChannelInfo& c : channels) {
            Json j;
            j.add("freq_hz", c.freq, 0);
            c.type.empty() ? j.null("type") : j.add("type", c.type);
            c.serial.empty() ? j.null("serial") : j.add("serial", c.serial);
            c.snr ? j.add("snr_db", *c.snr, 1) : j.null("snr_db");
            c.width ? j.add("width_hz", *c.width, 0) : j.null("width_hz");
            list += (list.size() > 1 ? "," : "") + j.add("manual", c.manual).str();
            locked += !c.type.empty();
        }
        Json s;
        s.add("frames", frames_).add("sondes", tracker_.size()).add("locked", locked).add("carriers", rx_->carriers()).add("floor_db", rx_->floorDb(), 1);
        s.add("auto", auto_);
        manual_ ? s.add("manual_hz", *manual_, 0) : s.null("manual_hz");
        return Json().add("type", "sondes").add("now", now, 1).raw("list", tracker_.list(now)).raw("channels", list + "]").raw("stats", s.str()).str();
    }

    double fs_ = 0;
    bool auto_ = true;
    std::optional<double> manual_;
    Calibrations cal_;
    std::unique_ptr<Receiver> rx_;                  // uses cal_
    Tracker tracker_;
    int64_t frames_ = 0;
    int batches_ = 0, every_ = 5;
};

}  // namespace sdr::sonde

std::unique_ptr<sdr::Decoder> sdr::makeSondeDecoder() { return std::make_unique<sdr::sonde::SondeDecoder>(); }
