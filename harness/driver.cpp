// Drives the vendor SDK (libvdso.so) through a scripted sequence of API calls.
// Each API call is announced to the simulator as a marker so the USB log can be
// correlated with what triggered it.
#include "VdsoLib.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

static volatile int g_added = 0, g_removed = 0, g_ready = 0;

static void marker(const std::string &s) {
    const char *p = getenv("DEVSIM_SOCK");
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a{}; a.sun_family = AF_UNIX;
    strncpy(a.sun_path, p ? p : "/tmp/devsim.sock", sizeof a.sun_path - 1);
    if (connect(fd, (sockaddr *)&a, sizeof a) == 0) {
        unsigned char hdr[10] = {'M', 0};
        int len = (int)s.size(), to = 0;
        memcpy(hdr + 2, &len, 4); memcpy(hdr + 6, &to, 4);
        write(fd, hdr, 10); write(fd, s.data(), len);
        int st; read(fd, &st, 4);
    }
    close(fd);
    printf("### %s\n", s.c_str()); fflush(stdout);
}

static void CALLBACK onAdd(void *) { g_added++; printf("### CALLBACK device added\n"); fflush(stdout); }
static void CALLBACK onRemove(void *) { g_removed++; printf("### CALLBACK device removed\n"); fflush(stdout); }
static void CALLBACK onData(void *) { g_ready++; printf("### CALLBACK data ready\n"); fflush(stdout); }

static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

int main(int argc, char **argv) {
    std::vector<std::string> lines;
    if (argc > 1) {
        std::ifstream f(argv[1]); std::string l;
        while (std::getline(f, l)) lines.push_back(l);
    }
    marker("InitDll");
    InitDll();
    SetDevNoticeCallBack(nullptr, onAdd, onRemove);
    SetDataReadyCallBack(nullptr, onData);
    std::vector<double> buf(1 << 22);
    for (auto &l : lines) {
        std::istringstream is(l); std::string cmd; is >> cmd;
        if (cmd.empty() || cmd[0] == '#') continue;
        if (cmd == "wait") { int ms; is >> ms; sleep_ms(ms); continue; }
        if (cmd == "waitadd") { for (int i = 0; i < 100 && !g_added; i++) sleep_ms(100); marker(std::string("added=") + std::to_string(g_added)); continue; }
        if (cmd == "waitdata") { int before = g_ready; for (int i = 0; i < 100 && g_ready == before && !IsDataReady(); i++) sleep_ms(50); marker("dataready=" + std::to_string(IsDataReady())); continue; }
        if (cmd == "info") {
            char b[512];
            snprintf(b, sizeof b, "INFO avail=%d id0=%08x id1=%08x samples=%d mem=%u hardtrig=%d acdc=%d roll=%d pretrig=%d force=%d sense=%d dds=%d io=%d",
                     IsDevAvailable(), GetOnlyId0(), GetOnlyId1(), GetOscSupportSampleNum(), GetMemoryLength(),
                     IsSupportHardTrigger(), IsSupportAcDc(), IsSupportRollMode(), (int)IsSupportPreTriggerPercent(),
                     IsSupportTriggerForce(), IsSupportTriggerSense(), IsSupportDDSDevice(), IsSupportIODevice());
            marker(b);
            int n = GetOscSupportSampleNum(); std::vector<unsigned> s(n > 0 ? n : 1);
            n = GetOscSupportSamples(s.data(), n);
            std::string ss = "SAMPLES";
            for (int i = 0; i < n; i++) ss += " " + std::to_string(s[i]);
            marker(ss);
            snprintf(b, sizeof b, "STATE sample=%u trigmode=%u trigstyle=%u trigsrc=%u triglevel=%d pretrig=%d sensediv=%g acdc0=%d acdc1=%d res0=%g res1=%g",
                     GetOscSample(), GetTriggerMode(), GetTriggerStyle(), GetTriggerSource(), GetTriggerLevel(),
                     GetPreTriggerPercent(), GetTriggerSenseDiv(), GetAcDc(0), GetAcDc(1), GetVoltageResolution(0), GetVoltageResolution(1));
            marker(b);
            continue;
        }
        marker("API " + l);
        if (cmd == "setsample") { unsigned s; is >> s; unsigned r = SetOscSample(s); marker("  -> " + std::to_string(r)); }
        else if (cmd == "range") { int ch, lo, hi; is >> ch >> lo >> hi; marker("  -> " + std::to_string(SetOscChannelRange(ch, lo, hi))); }
        else if (cmd == "acdc") { int ch, ac; is >> ch >> ac; SetAcDc(ch, ac); }
        else if (cmd == "trigmode") { unsigned m; is >> m; SetTriggerMode(m); }
        else if (cmd == "trigstyle") { unsigned s; is >> std::hex >> s; SetTriggerStyle(s); }
        else if (cmd == "trigsource") { unsigned s; is >> s; SetTriggerSource(s); }
        else if (cmd == "triglevel") { int lv; is >> lv; SetTriggerLevel(lv); }
        else if (cmd == "sense") { double d; is >> d; SetTriggerSenseDiv(d); }
        else if (cmd == "pretrig") { int p; is >> p; SetPreTriggerPercent(p); }
        else if (cmd == "pulse") { int a, b; is >> a >> b; SetTriggerPulseWidthNs(a, b); }
        else if (cmd == "force") { TriggerForce(); }
        else if (cmd == "roll") { int e; is >> e; marker("  -> " + std::to_string(SetRollMode(e))); }
        else if (cmd == "reset") { marker("  -> " + std::to_string(ResetDevice())); }
        else if (cmd == "capture") { int kb, force = 0; is >> kb >> force; marker("  -> " + std::to_string(Capture(kb, (char)force))); }
        else if (cmd == "read") {
            int ch, show; is >> ch >> show;
            unsigned n = ReadVoltageDatas((char)ch, buf.data(), (unsigned)buf.size());
            std::ostringstream o; o << "  -> n=" << n << " outrange=" << IsVoltageDatasOutRange((char)ch) << " res=" << GetVoltageResolution((char)ch) << " v:";
            double mn = 1e9, mx = -1e9;
            for (unsigned i = 0; i < n; i++) { mn = std::min(mn, buf[i]); mx = std::max(mx, buf[i]); }
            o << " min=" << mn << " max=" << mx << " |";
            for (int i = 0; i < show && i < (int)n; i++) o << " " << buf[i];
            marker(o.str());
            if (getenv("DUMP_DIR")) {
                std::string fn = std::string(getenv("DUMP_DIR")) + "/ch" + std::to_string(ch) + ".txt";
                FILE *f = fopen(fn.c_str(), "w");
                for (unsigned i = 0; i < n; i++) fprintf(f, "%.9g\n", buf[i]);
                fclose(f);
            }
        }
        else if (cmd == "ddsstyle") { unsigned s; is >> s; SetDDSBoxingStyle(s); }
        else if (cmd == "ddsfreq") { unsigned f; is >> f; SetDDSPinlv(f); }
        else if (cmd == "ddsduty") { int d; is >> d; SetDDSDutyCycle(d); }
        else if (cmd == "ddsout") { int e; is >> e; DDSOutputEnable(e); }
        else if (cmd == "ddsbias") { int r; is >> r; SetDDSBiasResistance(r); }
        else if (cmd == "ddszoom") { int r; is >> r; SetDDSZoomResistance(r); }
        else marker("unknown command " + cmd);
    }
    marker("FinishDll");
    FinishDll();
    return 0;
}
