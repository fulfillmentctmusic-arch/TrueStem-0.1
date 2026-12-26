#pragma once
// Realtime: ส่งเสียงทีละ 0.5 วินาทีไปให้ live_engine.py แล้วรับ 6 stems กลับมา
class Live : public juce::Thread
{
public:
    static constexpr double latency = 1.25;      // วินาที (คงที่ แจ้ง DAW เพื่อชดเชย)
    std::atomic<int> state { 0 };                // 0 ปิด, 1 กำลังโหลด, 2 ทำงาน, 3 ผิดพลาด

    Live() : Thread("live") {}
    ~Live() override { stop(); }

    void start(double rate)
    {
        stop();
        sr = rate; hop = (int) (sr * 0.5);
        const int cap = (int) (sr * 6);
        in.setSize(2, cap); in.clear(); out.setSize(12, cap); out.clear();
        inF.setTotalSize(cap); outF.setTotalSize(cap); inF.reset(); outF.reset();
        outF.write((int) (sr * (latency - 0.25))).forEach([](int) {});   // เติมความเงียบล่วงหน้า
        debt = 0; state = 1; startThread();
    }
    void stop() { signalThreadShouldExit(); stopThread(5000); state = 0; }

    // เรียกจาก audio thread เท่านั้น
    template <typename Wanted>
    void process(juce::AudioBuffer<float>& b, Wanted wanted)
    {
        if (state != 2) return;                  // ยังไม่พร้อม = ปล่อยเสียงเดิมผ่าน
        const int n = b.getNumSamples(), chans = juce::jmin(2, b.getNumChannels());
        { int i = 0; inF.write(n).forEach([&](int k) {
              for (int c = 0; c < 2; ++c) in.setSample(c, k, b.getSample(juce::jmin(c, chans - 1), i));
              ++i; }); }
        b.clear();
        // ถ้าเคยมาช้า ต้องทิ้งตัวอย่างเก่าเพื่อให้ delay คงที่
        const int drop = juce::jmin(debt, outF.getNumReady());
        outF.read(drop).forEach([](int) {}); debt -= drop;
        const int have = juce::jmin(n, outF.getNumReady());
        int i = 0;
        outF.read(have).forEach([&](int k) {
            for (int s = 0; s < 6; ++s)
                if (wanted(s))
                    for (int c = 0; c < chans; ++c) b.addSample(c, i, out.getSample(s * 2 + c, k));
            ++i; });
        debt += n - have;
    }

private:
    juce::AudioBuffer<float> in, out;
    juce::AbstractFifo inF { 16 }, outF { 16 };
    double sr = 44100; int hop = 22050, debt = 0;

    bool transfer(juce::StreamingSocket& s, void* data, int bytes, bool reading)
    {
        auto* p = static_cast<char*>(data);
        while (bytes > 0 && !threadShouldExit()) {
            int ready = s.waitUntilReady(reading, 100);
            if (ready < 0) return false;
            if (ready == 0) continue;
            int n = reading ? s.read(p, bytes, false) : s.write(p, bytes);
            if (n <= 0) return false;
            p += n; bytes -= n;
        }
        return bytes == 0;
    }

    void run() override
    {
        using namespace juce;
        auto root = File::getSpecialLocation(File::userHomeDirectory).getChildFile("TrueStem");
       #if JUCE_WINDOWS
        auto py = root.getChildFile("venv/Scripts/python.exe");
       #else
        auto py = root.getChildFile("venv/bin/python");
       #endif
        const int port = 50000 + Random::getSystemRandom().nextInt(10000);
        ChildProcess engine;
        if (!py.existsAsFile() || !engine.start(StringArray { py.getFullPathName(),
              root.getChildFile("live_engine.py").getFullPathName(), String(port) }, 0)) { state = 3; return; }
        StreamingSocket sock;
        for (int i = 0; i < 600 && !threadShouldExit() && !sock.isConnected() && engine.isRunning(); ++i)
            if (!sock.connect("127.0.0.1", port, 300)) wait(300);
        int32 rate = (int32) sr; char ok[2];
        if (sock.isConnected() && transfer(sock, &rate, 4, false) && transfer(sock, ok, 2, true))
        {
            state = 2;
            std::vector<float> send((size_t) hop * 2), recv((size_t) hop * 12);
            while (!threadShouldExit()) {
                if (inF.getNumReady() < hop) { wait(5); continue; }
                int i = 0;
                inF.read(hop).forEach([&](int k) { send[(size_t) i++] = in.getSample(0, k); send[(size_t) i++] = in.getSample(1, k); });
                if (!transfer(sock, send.data(), hop * 8, false) || !transfer(sock, recv.data(), hop * 48, true)) break;
                i = 0;
                outF.write(hop).forEach([&](int k) { for (int c = 0; c < 12; ++c) out.setSample(c, k, recv[(size_t) i++]); });
            }
        }
        sock.close(); engine.kill();
        if (!threadShouldExit()) state = 3;
    }
};
