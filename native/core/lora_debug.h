// What was received, kept to be looked at: the last frames with their samples, and the live samples of one channel.  The decoder writes from the
// DSP thread, which only stores; everything that is slow is calculated by query(), on the thread that asks.
#pragma once
#include <mutex>

#include "lora.h"

namespace sdr::lora {

using Details = std::vector<std::pair<std::string, std::string>>;

struct Kept {
    int64_t id = 0;
    Frame f;                                        // f.coded: with the settings of that moment
    int bw = 125000;
    bool ldro = false;
    std::optional<Implicit> implicit;
    double airMs = 0;
};
struct Layers {                                     // what the payload means
    std::string network = "unknown", summary, text;
    std::optional<Node> wan, mesh;
};
Layers describe(const Kept& k, LoraWan& wan, const Meshtastic& mesh, bool ignoreCrc = false);
std::string packetJson(const Kept& k, const Layers& l);

class Store {
public:
    struct Entry {
        std::shared_ptr<const Kept> kept;
        Layers layers;
    };
    Entry add(const Frame& f, int bw, std::optional<int> ldro, const std::optional<Implicit>& implicit);
    std::optional<Entry> find(int64_t id);
    Layers again(const Kept& k, bool ignoreCrc);    // does not count the frame as another one
    void clear();
    // New keys: the frames that are kept are parsed again.  False: wrong, nothing changes.
    bool setWanKeys(const std::string& lines);
    bool setMeshKeys(const std::string& lines);
    std::string keysJson();
    std::string packetsJson();

    struct Live {
        std::vector<cf> x;
        int64_t from = 0;                           // position of the first one
        int64_t run = 0;                            // changes when the samples do not follow the earlier ones
        int channel = 0, bw = 125000, sf = 0;
        bool receiving = false, inverted = false;
        double freqHz = 0, grid = 0;                // grid: where a symbol begins
    };
    void live(const std::vector<cf>& added, const std::vector<cf>& kept, int64_t end, const Live& info, bool restart);
    void liveOff();
    Live liveCopy(int64_t since, int64_t atMost);   // the samples after since, at most so many: the last ones

private:
    void replay();
    std::mutex lock_, liveLock_;
    std::deque<Entry> all_;
    std::string wanLines_, meshLines_;
    LoraWan wan_;
    Meshtastic mesh_;
    int64_t next_ = 1;
    Live live_;
};
Store& store();

// From any thread.  args: "name=value;name=value", except for the keys, that are given as they are.  Answers a line of JSON, with "error" if it
// could not be, and after "\n" the bytes of the picture if there is one:
//   plans                          channel plans with the tuning they need, regions, presets and regions of Meshtastic
//   slot region preset name slot   frequency of a Meshtastic channel
//   wan_keys, mesh_keys <lines>    sets them; the packets again, as they are read now
//   packets, clear
//   inspect id ignore_crc          every step of the reception of a packet
//   chirps id|id=live res dechirp from to lo hi rows cols          picture; res 0..2
//   symbols id                     spectrum of every symbol, 0..255 for the 40 dB under the highest
//   symbol id index                the spectrum of one, in full
//   decode id sf inverted explicit length cr crc ldro              with other settings
//   try id iq                      looks for the settings that suit it; iq=1: also the spreading factor and the direction
//   iq id path                     writes its samples as cu8
//   probe path rate center freq    looks for LoRa of each bandwidth in a recording
//   live since run                 new lines of the waterfall of the channel, and of its symbols
std::string query(const std::string& what, const std::string& args);

}  // namespace sdr::lora
