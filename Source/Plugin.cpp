#include <juce_audio_utils/juce_audio_utils.h>
using namespace juce;
#define TH(s) String::fromUTF8(s)

enum { Vocals, Drums, Bass, Guitar, Piano, Other, NumStems };
static const char* stemName[] = { "Vocals", "Drums", "Bass", "Guitar", "Piano", "Other" };
static const char* stemThai[] = { "ร้อง", "กลอง", "เบส", "กีต้าร์", "เปียโน", "อื่นๆ" };

#include "Live.h"

struct Stems { AudioBuffer<float> s[NumStems]; double sr = 44100; int len = 0; };

class TrueStem : public AudioProcessor, private Thread
{
public:
    std::atomic<bool> on[NumStems], rest { false }, playing { false }, ready { false }, busy { false };
    std::atomic<int> pos { 0 };

    Live live; SpinLock liveLock;
    void toggleLive()
    {
        const bool turnOn = live.state == 0;
        {
            const SpinLock::ScopedLockType l(liveLock);
            playing = false;
            if (turnOn) live.start(hostRate); else live.stop();
        }
        setLatencySamples(turnOn ? (int) (hostRate * Live::latency) : 0);
    }

    TrueStem() : AudioProcessor(BusesProperties().withInput("In", AudioChannelSet::stereo(), true)
                                                 .withOutput("Out", AudioChannelSet::stereo(), true)),
                 Thread("separator") { for (auto& b : on) b = true; }
    ~TrueStem() override { stopThread(10000); }

    String status() { const ScopedLock l(textLock); return text; }
    void say(const String& t) { const ScopedLock l(textLock); text = t; }

    void separate(const File& f)
    {
        if (isThreadRunning()) return;
        input = f; reloadOnly = false; playing = false; ready = false; busy = true;
        startThread();
    }
    void cancel() { signalThreadShouldExit(); }

    // ส่วนที่เลือก = เปิด, ส่วนที่เหลือ = ปิด
    bool wanted(int i) const { return on[i] != rest; }

    void exportTo(const File& dir)
    {
        const SpinLock::ScopedLockType l(lock);
        if (!ready) return;
        AudioBuffer<float> mix(2, data.len), others(2, data.len);
        mix.clear(); others.clear();
        bool ok = true;
        for (int i = 0; i < NumStems; ++i) {
            auto& dst = on[i] ? mix : others;
            for (int c = 0; c < 2; ++c) dst.addFrom(c, 0, data.s[i], c, 0, data.len);
            if (on[i]) ok &= write(dir, stemName[i], data.s[i]);
        }
        ok &= write(dir, "Selected_Mix", mix);
        ok &= write(dir, "Remaining_Mix", others);
        say(ok ? TH("Export เสร็จแล้ว: ") + dir.getFullPathName() : TH("Export ไม่สำเร็จ"));
    }

    void prepareToPlay(double sr, int) override
    {
        if (sr != hostRate && live.state != 0) { const SpinLock::ScopedLockType l(liveLock); live.stop(); setLatencySamples(0); }
        hostRate = sr;
        if (ready && data.sr != sr && !isThreadRunning()) { reloadOnly = true; ready = false; busy = true; startThread(); }
    }
    void releaseResources() override {}
    void processBlock(AudioBuffer<float>& buf, MidiBuffer&) override
    {
        {
            const SpinLock::ScopedTryLockType ll(liveLock);
            if (!ll.isLocked()) return;
            if (live.state != 0) { live.process(buf, [this](int i) { return wanted(i); }); return; }
        }
        if (!playing) return;                       // ไม่เล่น = ปล่อยเสียงเดิมผ่าน
        const SpinLock::ScopedTryLockType l(lock);
        buf.clear();
        if (!l.isLocked() || !ready) return;
        int p = pos, n = jmin(buf.getNumSamples(), data.len - p);
        for (int i = 0; i < NumStems; ++i)
            if (wanted(i))
                for (int c = 0; c < jmin(2, buf.getNumChannels()); ++c)
                    buf.addFrom(c, 0, data.s[i], c, p, jmax(0, n));
        pos = p + jmax(0, n);
        if (pos >= data.len) { pos = 0; playing = false; }
    }

    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const String getName() const override { return "TrueStem"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int, const String&) override {}
    void getStateInformation(MemoryBlock& m) override
    { MemoryOutputStream o(m, false); for (auto& b : on) o.writeBool(b); }
    void setStateInformation(const void* d, int size) override
    { MemoryInputStream in(d, (size_t) size, false); for (auto& b : on) if (!in.isExhausted()) b = in.readBool(); }

private:
    Stems data; SpinLock lock; CriticalSection textLock;
    String text = TH("ลากไฟล์เพลงมาวาง หรือกดเลือกไฟล์");
    File input, job; bool reloadOnly = false;
    std::atomic<double> hostRate { 44100 };

    bool write(const File& dir, const String& name, const AudioBuffer<float>& b)
    {
        auto f = dir.getNonexistentChildFile(input.getFileNameWithoutExtension() + "_" + name, ".wav");
        std::unique_ptr<FileOutputStream> os(f.createOutputStream());
        if (!os) return false;
        std::unique_ptr<AudioFormatWriter> w(WavAudioFormat().createWriterFor(os.get(), data.sr, 2, 24, {}, 0));
        if (!w) return false;
        os.release();
        AudioBuffer<float> safe; safe.makeCopyOf(b);
        auto peak = safe.getMagnitude(0, safe.getNumSamples());
        if (peak > 0.999f) safe.applyGain(0.999f / peak);
        return w->writeFromAudioSampleBuffer(safe, 0, safe.getNumSamples());
    }

    bool engine(const File& in, const String& model, const File& out, const String& stage)
    {
        auto root = File::getSpecialLocation(File::userHomeDirectory).getChildFile("TrueStem");
       #if JUCE_WINDOWS
        auto exe = root.getChildFile("venv/Scripts/audio-separator.exe");
       #else
        auto exe = root.getChildFile("venv/bin/audio-separator");
       #endif
        if (!exe.existsAsFile()) { say(TH("ไม่พบ Engine: รัน setup_engine.bat ก่อน")); return false; }
        ChildProcess p;
        StringArray a { exe.getFullPathName(), in.getFullPathName(), "--model_filename", model,
                        "--model_file_dir", root.getChildFile("models").getFullPathName(),
                        "--output_dir", out.getFullPathName(), "--output_format", "WAV",
                        "--normalization", "1.0" };
        say(stage);
        if (!p.start(a)) { say(TH("เปิด Engine ไม่ได้")); return false; }
        String log; char buf[256];
        for (int n; (n = p.readProcessOutput(buf, sizeof(buf))) > 0;) {
            if (threadShouldExit()) { p.kill(); say(TH("ยกเลิกแล้ว")); return false; }
            log = (log + String::fromUTF8(buf, n)).getLastCharacters(2000);
            auto head = log.upToLastOccurrenceOf("%", false, false);
            if (head.isNotEmpty())
                say(stage + "  " + String(head.getLastCharacters(3).retainCharacters("0123456789")) + "%");
        }
        p.waitForProcessToFinish(10000);
        if (p.getExitCode() == 0) return true;
        root.getChildFile("last_error.txt").replaceWithText(log);
        say(TH("แยกไม่สำเร็จ ดู TrueStem/last_error.txt"));
        return false;
    }

    static File find(const File& dir, const String& tag)
    {
        auto r = dir.findChildFiles(File::findFiles, false, "*(" + tag + ")*.wav");
        return r.isEmpty() ? File() : r[0];
    }

    bool read(const File& f, AudioBuffer<float>& dst, double rate)
    {
        AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<AudioFormatReader> r(fm.createReaderFor(f));
        if (!r) return false;
        int n = (int) r->lengthInSamples;
        AudioBuffer<float> src(2, n + 512); src.clear();
        r->read(&src, 0, n, 0, true, true);
        double ratio = r->sampleRate / rate;
        dst.setSize(2, (int) (n / ratio));
        for (int c = 0; c < 2; ++c) {
            if (ratio == 1.0) { dst.copyFrom(c, 0, src, c, 0, n); continue; }
            WindowedSincInterpolator it;
            it.process(ratio, src.getReadPointer(c), dst.getWritePointer(c), dst.getNumSamples());
        }
        return true;
    }

    void run() override { work(); busy = false; }

    void work()
    {
        auto pass1 = job.getChildFile("pass1"), pass2 = job.getChildFile("pass2");
        if (!reloadOnly) {
            job = File::getSpecialLocation(File::userHomeDirectory)
                    .getChildFile("TrueStem/jobs/" + String(Time::currentTimeMillis()));
            pass1 = job.getChildFile("pass1"); pass2 = job.getChildFile("pass2");
            pass1.createDirectory(); pass2.createDirectory();
            // รอบ 1: BS-RoFormer แยกเสียงร้องคุณภาพสูง
            if (!engine(input, "model_bs_roformer_ep_317_sdr_12.9755.ckpt", pass1, TH("1/2 แยกเสียงร้อง"))) return;
            auto inst = job.getChildFile("instrumental.wav");
            if (!find(pass1, "Instrumental").copyFileTo(inst)) { say(TH("ไม่พบไฟล์ดนตรี")); return; }
            // รอบ 2: Demucs 6 stems แยกเครื่องดนตรี
            if (!engine(inst, "htdemucs_6s.yaml", pass2, TH("2/2 แยกเครื่องดนตรี"))) return;
        }
        say(TH("กำลังโหลด..."));
        Stems next; next.sr = hostRate;
        AudioBuffer<float> music, leftover;
        const char* tags[] = { nullptr, "Drums", "Bass", "Guitar", "Piano" };
        bool ok = read(find(pass1, "Vocals"), next.s[Vocals], next.sr)
               && read(job.getChildFile("instrumental.wav"), music, next.sr)
               && read(find(pass2, "Vocals"), leftover, next.sr);
        for (int i = Drums; ok && i <= Piano; ++i) ok = read(find(pass2, tags[i]), next.s[i], next.sr);
        if (!ok) { say(TH("อ่านผลลัพธ์ไม่ได้")); return; }
        next.len = jmin(music.getNumSamples(), next.s[Vocals].getNumSamples(), leftover.getNumSamples());
        for (int i = Drums; i <= Piano; ++i) next.len = jmin(next.len, next.s[i].getNumSamples());
        // Other = ดนตรี - เครื่องอื่น - เสียงร้องที่ตกค้าง (ผลรวมทุก stem จึงกลับเป็นเพลงเดิม)
        next.s[Other].makeCopyOf(music);
        for (int c = 0; c < 2; ++c) {
            for (int i = Drums; i <= Piano; ++i) next.s[Other].addFrom(c, 0, next.s[i], c, 0, next.len, -1.0f);
            next.s[Other].addFrom(c, 0, leftover, c, 0, next.len, -1.0f);
            next.s[Vocals].addFrom(c, 0, leftover, c, 0, next.len);
        }
        for (auto& b : next.s) b.setSize(2, next.len, true);
        { const SpinLock::ScopedLockType l(lock); std::swap(data, next); pos = 0; ready = true; }
        say(TH("พร้อมแล้ว: เลือก stem แล้วกดเล่นหรือ Export"));
    }
};

// โทนครีมขาว + น้ำตาลหม่น แบบ TrueNote
static const Colour cream(0xfff7f2e9), panel(0xffece4d8), brown(0xff7d6b5d), dark(0xff4e423a);

class Editor : public AudioProcessorEditor, public FileDragAndDropTarget, private Timer
{
    TrueStem& p;
    TextButton open, play, mode, save, rt;
    ToggleButton box[NumStems];
    std::unique_ptr<FileChooser> chooser;
public:
    explicit Editor(TrueStem& o) : AudioProcessorEditor(o), p(o)
    {
        auto& lf = getLookAndFeel();
        lf.setColour(TextButton::buttonColourId, brown);
        lf.setColour(TextButton::textColourOffId, cream);
        lf.setColour(ToggleButton::textColourId, dark);
        lf.setColour(ToggleButton::tickColourId, dark);
        lf.setColour(ToggleButton::tickDisabledColourId, brown);
        for (auto* b : { &open, &play, &mode, &save, &rt }) addAndMakeVisible(b);
        for (int i = 0; i < NumStems; ++i) {
            box[i].setButtonText(TH(stemThai[i]) + "  (" + stemName[i] + ")");
            box[i].setToggleState(p.on[i], dontSendNotification);
            box[i].onClick = [this, i] { p.on[i] = box[i].getToggleState(); };
            addAndMakeVisible(box[i]);
        }
        open.onClick = [this] {
            if (p.busy) { p.cancel(); return; }
            chooser = std::make_unique<FileChooser>("Audio", File(), "*.wav;*.mp3;*.flac;*.aiff;*.m4a");
            chooser->launchAsync(FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
                [this](const FileChooser& c) { if (c.getResult().existsAsFile()) p.separate(c.getResult()); });
        };
        play.onClick = [this] { p.playing = p.ready && !p.playing; };
        mode.onClick = [this] { p.rest = !p.rest; };
        save.onClick = [this] {
            chooser = std::make_unique<FileChooser>("Export");
            chooser->launchAsync(FileBrowserComponent::openMode | FileBrowserComponent::canSelectDirectories,
                [this](const FileChooser& c) { if (c.getResult().isDirectory()) p.exportTo(c.getResult()); });
        };
        rt.onClick = [this] { p.toggleLive(); };
        setSize(480, 470); startTimerHz(10); timerCallback();
    }
    void timerCallback() override
    {
        open.setButtonText(TH(p.busy ? "ยกเลิก" : "เลือกไฟล์เพลง"));
        play.setButtonText(TH(p.playing ? "หยุดชั่วคราว" : "เล่น"));
        mode.setButtonText(TH(p.rest ? "ฟัง: ส่วนที่เหลือ" : "ฟัง: ส่วนที่เลือก"));
        play.setEnabled(p.ready); save.setEnabled(p.ready);
        save.setButtonText("Export WAV");
        const char* rtText[] = { "Realtime: ปิด", "Realtime: กำลังโหลดโมเดล...", "Realtime: เปิด (delay 1.25 วิ)", "Realtime: ผิดพลาด (กดเพื่อปิด)" };
        rt.setButtonText(TH(rtText[p.live.state.load()]));
        if (p.live.state != 0) play.setEnabled(false);
        repaint();
    }
    void paint(Graphics& g) override
    {
        g.fillAll(cream);
        g.setColour(dark); g.setFont(30.0f); g.drawText("TrueStem", 20, 12, 440, 40, Justification::centred);
        g.setColour(panel); g.fillRoundedRectangle(20, 110, 440, 200, 14);
        g.setColour(brown); g.setFont(15.0f); g.drawFittedText(p.status(), 20, 370, 440, 40, Justification::centred, 2);
    }
    void resized() override
    {
        open.setBounds(140, 62, 200, 34);
        for (int i = 0; i < NumStems; ++i) box[i].setBounds(45 + (i % 2) * 210, 130 + (i / 2) * 60, 200, 40);
        rt.setBounds(100, 420, 280, 36); play.setBounds(20, 325, 140, 36); mode.setBounds(170, 325, 150, 36); save.setBounds(330, 325, 130, 36);
    }
    bool isInterestedInFileDrag(const StringArray&) override { return true; }
    void filesDropped(const StringArray& f, int, int) override { p.separate(File(f[0])); }
};

AudioProcessorEditor* TrueStem::createEditor() { return new Editor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new TrueStem(); }
