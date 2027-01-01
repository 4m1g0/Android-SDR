// org.lizardapps.sdr.Native.  start/stop/tune and the hardware settings are called from the control thread of Radio.kt only.
#include <atomic>
#include <jni.h>

#include <mutex>

#include "antenna.h"
#include "aprs.h"
#include "audio_out.h"
#include "codec_run.h"
#include "engine.h"
#include "hackrf_source.h"
#include "ism.h"
#include "lora_debug.h"
#include "rewind.h"
#include "rtl_source.h"
#include "sat.h"
#include "sonde.h"

namespace {
AudioOut& audio() {
    static AudioOut a;
    return a;
}
sdr::Engine& engine() {
    static sdr::Engine& e = *new sdr::Engine;               // never destroyed: threads may still run when the process ends
    return e;
}
// The stations of APRS-IS: a table apart from the one of the decoder, with its own lock (the network thread of AprsIs.kt).
std::mutex netLock;
sdr::aprs::Stations& net() {
    static sdr::aprs::Stations s;
    return s;
}
sdr::Rewind& tape() {
    static sdr::Rewind& r = *new sdr::Rewind;
    return r;
}
}  // namespace

#define JNI(ret, name) extern "C" JNIEXPORT ret JNICALL Java_org_lizardapps_sdr_Native_##name

static std::string text(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string r = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return r;
}

static jbyteArray bytes(JNIEnv* env, const std::string& s) {
    jbyteArray a = env->NewByteArray(static_cast<jsize>(s.size()));
    if (a) env->SetByteArrayRegion(a, 0, static_cast<jsize>(s.size()), reinterpret_cast<const jbyte*>(s.data()));
    return a;
}

// Same order as AppId in Radio.kt.
static std::unique_ptr<sdr::Runner> runner(jint app) {
    switch (app) {
        case 1: return sdr::makeSweepRunner();
        case 2: return sdr::makeScanRunner();
        case 3: return sdr::makeDecoderRunner(sdr::makeAdsbDecoder());
        case 4: return sdr::makeDecoderRunner(sdr::makeAisDecoder());
        case 5: return sdr::makeDecoderRunner(sdr::makeTetraDecoder());
        case 6: return sdr::makeDecoderRunner(sdr::makeDmrDecoder());
        case 7: return sdr::makeDecoderRunner(sdr::makeLoraDecoder());
        case 8: return sdr::makeDecoderRunner(sdr::makeLevelDecoder());
        case 9: return sdr::makeDecoderRunner(sdr::makeAprsDecoder());
        case 10: return sdr::makeDecoderRunner(sdr::makeSondeDecoder());
        case 11: return sdr::makeDecoderRunner(sdr::makeIsmDecoder());
        case 12: return sdr::makeDecoderRunner(sdr::makeSatDecoder());
        default: return sdr::makeRadioRunner(&tape());
    }
}

// hackrf: what fd is; otherwise an RTL-SDR.  fd < 0 = demo, or the cu8 recording in path if it is not empty (tests).  Returns null, or the error.
JNI(jstring, start)(JNIEnv* env, jobject, jint app, jint fd, jboolean hackrf, jstring path, jdouble center, jint rate, jint gain, jint ppm, jboolean bias) {
    engine().stop();
    audio().reset();
    audio().setContinuous(app == 0);
    std::string error;
    const std::string file = text(env, path);
    auto src = fd >= 0 && hackrf ? makeHackrfSource(fd, gain, ppm, bias) : fd >= 0 ? makeRtlSource(fd, gain, ppm, bias) : file.empty() ? sdr::makeDemoSource() : sdr::makeFileSource(file, center);
    const bool ok = engine().start(std::move(src), runner(app), center, rate, [](const float* a, size_t n) { audio().push(a, n); }, error);
    return ok ? nullptr : env->NewStringUTF(error.c_str());
}

JNI(void, halt)(JNIEnv*, jobject) { engine().halt(); }

// Another application on the running receiver, after halt() and set().
JNI(jstring, launch)(JNIEnv* env, jobject, jint app, jdouble center, jint rate) {
    std::string error;
    audio().setContinuous(app == 0);
    return engine().launch(runner(app), center, rate, error) ? nullptr : env->NewStringUTF(error.c_str());
}

JNI(void, set)(JNIEnv* env, jobject, jstring key, jstring value) { engine().set(text(env, key), text(env, value)); }
JNI(void, forget)(JNIEnv*, jobject) { engine().forgetCommands(); }

// JSON in UTF-8, or null if there is nothing new.  Bytes: JNI strings do not take every valid UTF-8 text.
JNI(jbyteArray, nextMessage)(JNIEnv* env, jobject) {
    std::string m;
    return engine().nextMessage(m) ? bytes(env, m) : nullptr;
}

// The frames of LoRa that are kept (see lora_debug.h): any thread.
JNI(jbyteArray, loraQuery)(JNIEnv* env, jobject, jstring what, jstring args) { return bytes(env, sdr::lora::query(text(env, what), text(env, args))); }

// Orbits: any thread, no receiver needed.
JNI(jbyteArray, satCatalog)(JNIEnv* env, jobject) { return bytes(env, sdr::sat::catalogJson()); }
JNI(jbyteArray, satPasses)(JNIEnv* env, jobject, jstring tle, jdouble lat, jdouble lon, jdouble from, jdouble hours, jdouble minElevation) {
    return bytes(env, sdr::sat::passesJson(text(env, tle), lat, lon, 0, from, hours, minElevation));
}
JNI(jbyteArray, satLive)(JNIEnv* env, jobject, jstring tle, jdouble lat, jdouble lon, jdouble unix_s) {
    return bytes(env, sdr::sat::liveJson(text(env, tle), lat, lon, 0, unix_s));
}
// A latitude out of range: only the ground track.
JNI(jbyteArray, satTrack)(JNIEnv* env, jobject, jstring tle, jint number, jdouble lat, jdouble lon, jdouble from, jdouble to, jdouble step) {
    const sdr::sat::Observer obs(lat, lon, 0);
    return bytes(env, sdr::sat::groundTrackJson(text(env, tle), number, from, to, step, &obs));
}

// Antenna calculator: any thread, no receiver needed.
JNI(jbyteArray, antennaInfo)(JNIEnv* env, jobject) { return bytes(env, sdr::antenna::infoJson()); }
JNI(jbyteArray, antennaDesign)(JNIEnv* env, jobject, jstring type, jdouble hz, jstring params, jboolean tune) {
    return bytes(env, sdr::antenna::designJson(text(env, type), hz, text(env, params), tune));
}
JNI(jbyteArray, antennaStation)(JNIEnv* env, jobject, jstring params) { return bytes(env, sdr::antenna::stationJson(text(env, params))); }

JNI(void, stop)(JNIEnv*, jobject) {
    engine().stop();                                        // joins the DSP thread, the only one that pushes audio
    audio().close();
}

JNI(jboolean, tune)(JNIEnv*, jobject, jdouble hz) { return engine().retune(hz); }

JNI(void, setGain)(JNIEnv*, jobject, jint tenths) {
    if (auto* s = engine().source()) s->setGain(tenths);
}

JNI(void, setPpm)(JNIEnv*, jobject, jint ppm) {
    if (auto* s = engine().source()) s->setPpm(ppm);
}

JNI(void, setBias)(JNIEnv*, jobject, jboolean on) {
    if (auto* s = engine().source()) s->setBias(on);
}

JNI(jstring, sourceName)(JNIEnv* env, jobject) {
    std::string n = engine().source() ? engine().source()->name() : "";
    for (char& c : n)
        if (static_cast<unsigned char>(c) > 126) c = '?';   // USB strings may hold anything; JNI wants valid text
    return env->NewStringUTF(n.c_str());
}

JNI(jintArray, gains)(JNIEnv* env, jobject) {
    const std::vector<int> g = engine().source() ? engine().source()->gains() : std::vector<int>{};
    jintArray a = env->NewIntArray(static_cast<jsize>(g.size()));
    if (a) env->SetIntArrayRegion(a, 0, static_cast<jsize>(g.size()), g.data());
    return a;
}

static std::atomic<double> deemphasisUs{50};                   // WFM; also for what is saved

JNI(void, setDeemphasis)(JNIEnv*, jobject, jdouble us) { deemphasisUs = us; }

JNI(void, setDemod)(JNIEnv*, jobject, jint mode, jdouble vfo, jdouble bandwidth, jboolean squelch, jdouble squelchDb) {
    sdr::Settings s;
    s.deemphasisUs = deemphasisUs;
    s.mode = static_cast<sdr::Mode>(mode);
    s.vfoHz = vfo;
    s.bandwidthHz = bandwidth;
    s.squelchOn = squelch;
    s.squelchDb = squelchDb;
    engine().apply(s);
}

JNI(void, setVolume)(JNIEnv*, jobject, jfloat v) { audio().setVolume(v); }

// [running, lost, stereo, squelchOpen, levelDb, load, dropped, audio underruns]
JNI(void, status)(JNIEnv* env, jobject, jdoubleArray out) {
    const sdr::Status s = engine().status();
    const jdouble v[8] = {double(s.running), double(s.lost), double(s.stereo), double(s.squelchOpen), s.levelDb, s.load, double(s.dropped),
                          double(audio().underruns())};
    env->SetDoubleArrayRegion(out, 0, 8, v);
}

// Copies the oldest unread spectrum line; meta: centre, span, 1 if it is a part of a sweep.  False if there is none.
JNI(jboolean, nextLine)(JNIEnv* env, jobject, jfloatArray out, jdoubleArray meta) {
    sdr::Line l;
    if (!engine().nextLine(l)) return false;
    env->SetFloatArrayRegion(out, 0, sdr::kBins, l.db.data());
    const jdouble m[3] = {l.center, l.span, double(l.partial)};
    env->SetDoubleArrayRegion(meta, 0, 3, m);
    return true;
}

// The past of the radio (rewind.h): any thread.  Times are Unix seconds.
JNI(void, rewindConfig)(JNIEnv* env, jobject, jstring dir, jdouble minutes) { tape().configure(text(env, dir), minutes); }
JNI(void, rewindHold)(JNIEnv*, jobject, jboolean on) { tape().hold(on); }
JNI(void, rewindSeek)(JNIEnv*, jobject, jdouble time) { tape().seek(time); }
JNI(void, rewindSlot)(JNIEnv*, jobject, jlong slot) { tape().seekSlot(slot); }
JNI(void, rewindPlay)(JNIEnv*, jobject, jboolean on) { tape().play(on); }
JNI(void, rewindLoop)(JNIEnv*, jobject, jdouble from, jdouble to) { tape().loop(from, to); }
JNI(void, rewindLive)(JNIEnv*, jobject) { tape().live(); }

// Order as in RewindInfo of Rewind.kt.
JNI(void, rewindInfo)(JNIEnv* env, jobject, jdoubleArray out) {
    const sdr::Rewind::Info i = tape().info();
    const jdouble v[18] = {double(i.recording), double(i.past), double(i.playing), double(i.looping), double(i.error), double(i.oldest), double(i.head), double(i.pos),
                           i.from, i.to, i.at, i.loopFrom, i.loopTo, i.center, i.vfo, double(i.mode), i.slotSeconds, double(i.dropped)};
    env->SetDoubleArrayRegion(out, 0, 18, v);
}

JNI(jdoubleArray, rewindMarks)(JNIEnv* env, jobject) {
    const std::vector<double> m = tape().marks();
    jdoubleArray a = env->NewDoubleArray(static_cast<jsize>(m.size()));
    if (a) env->SetDoubleArrayRegion(a, 0, static_cast<jsize>(m.size()), m.data());
    return a;
}

// As many spectrum lines as centers holds, from the slot first; they are read from the storage.
JNI(void, rewindRows)(JNIEnv* env, jobject, jlong first, jbyteArray rows, jdoubleArray centers) {
    const jsize n = env->GetArrayLength(centers);
    if (env->GetArrayLength(rows) < n * sdr::kBins) return;
    std::vector<uint8_t> r(static_cast<size_t>(n) * sdr::kBins);
    std::vector<double> c(static_cast<size_t>(n));
    tape().rows(first, n, r.data(), c.data());
    env->SetByteArrayRegion(rows, 0, n * sdr::kBins, reinterpret_cast<const jbyte*>(r.data()));
    env->SetDoubleArrayRegion(centers, 0, n, c.data());
}

// Blocks until it is done.  Seconds written, or < 0.
JNI(jdouble, rewindSave)(JNIEnv*, jobject, jint fd, jdouble from, jdouble to, jboolean iq, jdouble center, jint mode, jdouble vfo, jdouble bandwidth, jboolean squelch, jdouble squelchDb) {
    sdr::Settings s;
    s.deemphasisUs = deemphasisUs;
    s.mode = static_cast<sdr::Mode>(mode);
    s.vfoHz = vfo;
    s.bandwidthHz = bandwidth;
    s.squelchOn = squelch;
    s.squelchDb = squelchDb;
    return tape().save(fd, from, to, iq, center, s);
}
JNI(void, rewindCancel)(JNIEnv*, jobject) { tape().cancelSave(); }
JNI(jdouble, rewindSaved)(JNIEnv*, jobject) { return tape().saved(); }

// null if it is ready
JNI(jstring, tetraCodec)(JNIEnv* env, jobject, jobjectArray names, jobjectArray files) {
    std::map<std::string, std::string> all;
    for (jsize i = 0; i < env->GetArrayLength(names); ++i) {
        auto name = static_cast<jstring>(env->GetObjectArrayElement(names, i));
        auto data = static_cast<jbyteArray>(env->GetObjectArrayElement(files, i));
        std::string s(static_cast<size_t>(env->GetArrayLength(data)), 0);
        env->GetByteArrayRegion(data, 0, static_cast<jsize>(s.size()), reinterpret_cast<jbyte*>(s.data()));
        all[text(env, name)] = std::move(s);
        env->DeleteLocalRef(name);
        env->DeleteLocalRef(data);
    }
    const std::string error = prepareTetraCodec(all);
    return error.empty() ? nullptr : env->NewStringUTF(error.c_str());
}

JNI(void, aprsNetLine)(JNIEnv* env, jobject, jbyteArray line, jdouble now) {
    std::string l(static_cast<size_t>(env->GetArrayLength(line)), 0);
    env->GetByteArrayRegion(line, 0, static_cast<jsize>(l.size()), reinterpret_cast<jbyte*>(l.data()));
    const std::lock_guard<std::mutex> g(netLock);
    net().line(l, now);
}

// The list as the decoder gives it, without those not heard since oldest; distances from lat, lon.
JNI(jbyteArray, aprsNetList)(JNIEnv* env, jobject, jdouble lat, jdouble lon, jdouble now, jdouble oldest) {
    const std::lock_guard<std::mutex> g(netLock);
    net().setHome(sdr::LatLon{lat, lon});
    net().prune(oldest);
    return bytes(env, net().list(now));
}

JNI(void, aprsNetClear)(JNIEnv*, jobject) {
    const std::lock_guard<std::mutex> g(netLock);
    net().clear();
}
