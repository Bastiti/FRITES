// backend.cpp - self-contained ringtone engine (S-record + MPAR + tar in C++).
#include "backend.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdexcept>
#include <fstream>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <regex>
#include <filesystem>

namespace fs = std::filesystem;

// The ring tone partition always lives here (Media-ID 0x90, MPAR magic 0CF63290).
static const uint32_t RING_BASE = 0x06000000u;
static const uint32_t RING_LIMIT = 0x08000000u; // next partition base
// Exact S0 header the stock tool emits ("^s=Flash Report^o=0").
static const char *S0_LINE =
    "S0145E733d466c617368205265706f72745e6f3d3019";

// ------------------------------------------------------------------ helpers
static std::vector<unsigned char> readFile(const std::string &p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f)
        throw std::runtime_error("cannot read " + p);
    return std::vector<unsigned char>((std::istreambuf_iterator<char>(f)),
                                      std::istreambuf_iterator<char>());
}
static void writeFile(const std::string &p, const unsigned char *d, size_t n)
{
    std::ofstream f(p, std::ios::binary);
    if (!f)
        throw std::runtime_error("cannot write " + p);
    f.write(reinterpret_cast<const char *>(d), (std::streamsize)n);
}
static bool fileExists(const std::string &p) { return fs::exists(fs::path(p)); }

static inline int hx(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static std::string quoteArg(const std::string &a)
{
    if (!a.empty() && a.find_first_of(" \t\"") == std::string::npos)
        return a;
    std::string out = "\"";
    size_t bs = 0;
    for (char c : a)
    {
        if (c == '\\')
        {
            bs++;
            out.push_back(c);
        }
        else if (c == '"')
        {
            out.append(bs + 1, '\\');
            out.push_back('"');
            bs = 0;
        }
        else
        {
            bs = 0;
            out.push_back(c);
        }
    }
    out.append(bs, '\\');
    out.push_back('"');
    return out;
}

// ------------------------------------------------------------------ Backend
Backend::Backend(std::string appDir, Logger log)
    : log_(std::move(log)), appDir_(std::move(appDir))
{
    char tmp[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    workDir = (fs::path(tmp) / "FRITES_work").string();
    // Resolve ffmpeg: PATH first, then an ffmpeg.exe dropped next to the app.
    ffmpeg = "ffmpeg.exe";
    char buf[MAX_PATH];
    if (SearchPathA(nullptr, "ffmpeg", ".exe", MAX_PATH, buf, nullptr) != 0)
    {
        ffmpeg = buf;
    }
    else
    {
        std::string local = (fs::path(appDir_) / "ffmpeg.exe").string();
        if (fileExists(local))
            ffmpeg = local;
    }
    fs::create_directories(workDir);
}

bool Backend::ffmpegOk(std::string &missing) const
{
    char buf[MAX_PATH];
    bool have = fileExists(ffmpeg) ||
                SearchPathA(nullptr, "ffmpeg", ".exe", MAX_PATH, buf, nullptr) != 0;
    if (!have)
    {
        missing = "ffmpeg (install it or put it on PATH)";
        return false;
    }
    missing.clear();
    return true;
}

std::string Backend::runFfmpeg(const std::vector<std::string> &argv)
{
    std::string cmd;
    for (size_t i = 0; i < argv.size(); ++i)
    {
        if (i)
            cmd.push_back(' ');
        cmd += quoteArg(argv[i]);
    }
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0))
        throw std::runtime_error("CreatePipe failed");
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::vector<char> cb(cmd.begin(), cmd.end());
    cb.push_back('\0');
    BOOL ok = CreateProcessA(nullptr, cb.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!ok)
    {
        CloseHandle(rd);
        throw std::runtime_error("failed to launch ffmpeg");
    }
    std::string out;
    char b[4096];
    DWORD n = 0;
    while (ReadFile(rd, b, sizeof(b), &n, nullptr) && n > 0)
        out.append(b, n);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (code != 0)
        throw std::runtime_error("ffmpeg failed: " + out);
    return out;
}

void Backend::toRadioWav(const std::string &src, const std::string &dst)
{
    std::string pcmPath = dst + ".pcm";
    runFfmpeg({ffmpeg, "-y", "-loglevel", "error", "-i", src,
               "-ar", "8000", "-ac", "1", "-f", "s16le", pcmPath});
    std::vector<unsigned char> pcm = readFile(pcmPath);
    std::error_code ec;
    fs::remove(pcmPath, ec);
    auto p32 = [](std::vector<unsigned char> &v, uint32_t x)
    {
        v.push_back(x&0xff); v.push_back((x>>8)&0xff); v.push_back((x>>16)&0xff); v.push_back((x>>24)&0xff); };
    auto p16 = [](std::vector<unsigned char> &v, uint16_t x)
    { v.push_back(x&0xff); v.push_back((x>>8)&0xff); };
    std::vector<unsigned char> w;
    w.insert(w.end(), {'R', 'I', 'F', 'F'});
    p32(w, (uint32_t)(36 + pcm.size()));
    w.insert(w.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    p32(w, 16);
    p16(w, 1);
    p16(w, 1);
    p32(w, 8000);
    p32(w, 16000);
    p16(w, 2);
    p16(w, 16);
    w.insert(w.end(), {'d', 'a', 't', 'a'});
    p32(w, (uint32_t)pcm.size());
    w.insert(w.end(), pcm.begin(), pcm.end());
    writeFile(dst, w.data(), w.size());
}

// ------------------------------------------------------------------ tar
struct TarEntry
{
    unsigned char header[512];
    std::string name;
    std::vector<unsigned char> payload;
};

static std::vector<TarEntry> parseTar(const std::vector<unsigned char> &d)
{
    std::vector<TarEntry> out;
    size_t o = 0;
    while (o + 512 <= d.size())
    {
        bool zero = true;
        for (int i = 0; i < 512; ++i)
            if (d[o + i])
            {
                zero = false;
                break;
            }
        if (zero)
            break;
        TarEntry e;
        memcpy(e.header, &d[o], 512);
        int nlen = 0;
        while (nlen < 100 && e.header[nlen])
            ++nlen;
        e.name.assign(reinterpret_cast<char *>(e.header), nlen);
        long size = 0;
        for (int i = 124; i < 136; ++i)
        {
            unsigned char c = e.header[i];
            if (c >= '0' && c <= '7')
                size = size * 8 + (c - '0');
        }
        e.payload.assign(d.begin() + o + 512, d.begin() + o + 512 + size);
        out.push_back(std::move(e));
        o += 512 + (((size_t)size + 511) / 512) * 512;
    }
    return out;
}

static void octalWrite(unsigned char *p, int n, long v)
{
    for (int i = n - 1; i >= 0; --i)
    {
        p[i] = (unsigned char)('0' + (v & 7));
        v >>= 3;
    }
}

std::vector<unsigned char> Backend::rebuildTar(
    const std::vector<unsigned char> &tar,
    const std::map<std::string, std::vector<unsigned char>> &newData,
    size_t payloadSize)
{

    std::vector<TarEntry> entries = parseTar(tar);
    std::vector<unsigned char> out;
    for (auto &e : entries)
    {
        auto it = newData.find(e.name);
        if (it != newData.end())
        {
            e.payload = it->second;
            octalWrite(e.header + 124, 11, (long)e.payload.size());
            e.header[135] = 0;
            for (int i = 148; i < 156; ++i)
                e.header[i] = ' ';
            unsigned sum = 0;
            for (int i = 0; i < 512; ++i)
                sum += e.header[i];
            sum &= 0777777;
            octalWrite(e.header + 148, 6, (long)sum);
            e.header[154] = 0;
            e.header[155] = ' ';
        }
        out.insert(out.end(), e.header, e.header + 512);
        out.insert(out.end(), e.payload.begin(), e.payload.end());
        size_t pad = (512 - (e.payload.size() % 512)) % 512;
        out.insert(out.end(), pad, 0);
    }
    out.insert(out.end(), 1024, 0); // tar EOF
    const size_t ALIGN = 10240;
    size_t target = out.size();
    if (target < payloadSize)
        target = payloadSize;
    else
        target = ((target + ALIGN - 1) / ALIGN) * ALIGN;
    out.insert(out.end(), target - out.size(), 0);
    return out;
}

// ------------------------------------------------------------------ S-records
std::vector<unsigned char> Backend::readRegion(const std::string &dumpS19,
                                               unsigned int base, unsigned int span)
{
    std::vector<unsigned char> data = readFile(dumpS19);
    std::vector<unsigned char> buf(span, 0);
    size_t i = 0, N = data.size();
    while (i < N)
    {
        if (data[i] != 'S')
        {
            ++i;
            continue;
        }
        if (i + 4 > N)
            break;
        char t = (char)data[i + 1];
        size_t j = i + 2;
        while (j < N && data[j] != '\n' && data[j] != '\r')
            ++j;
        if (t == '3')
        {
            int cnt = hx((char)data[i + 2]) * 16 + hx((char)data[i + 3]);
            if (cnt >= 5)
            {
                uint32_t addr = 0;
                for (int k = 0; k < 8; ++k)
                    addr = addr * 16 + hx((char)data[i + 4 + k]);
                int dlen = cnt - 4 - 1;
                if (addr >= base && addr < (uint64_t)base + span)
                {
                    size_t off = addr - base;
                    const unsigned char *hp = &data[i + 12];
                    for (int k = 0; k < dlen && off + k < span; ++k)
                        buf[off + k] = (unsigned char)(hx((char)hp[2 * k]) * 16 + hx((char)hp[2 * k + 1]));
                }
            }
        }
        i = j;
        while (i < N && (data[i] == '\n' || data[i] == '\r'))
            ++i;
    }
    return buf;
}

std::vector<unsigned char> Backend::extractRingPartition(const std::string &dumpS19)
{
    const unsigned int SPAN = 0x01000000u; // 16 MiB window
    std::vector<unsigned char> buf = readRegion(dumpS19, RING_BASE, SPAN);
    if (buf[0] != 0x90 || buf[1] != 0x32 || buf[2] != 0xf6 || buf[3] != 0x0c)
        throw std::runtime_error(
            "no ring tone partition (MPAR 0x90 @ 0x06000000) in this file. "
            "It must be a FULL flash read / report, not a partial one.");
    uint32_t len = buf[4] | (buf[5] << 8) | (buf[6] << 16) | ((uint32_t)buf[7] << 24);
    if (len < 32 || len > SPAN)
        throw std::runtime_error("bad partition length");
    return std::vector<unsigned char>(buf.begin(), buf.begin() + len);
}

RadioInfo Backend::readRadioInfo(const std::string &dumpS19)
{
    // The code plug (0x14000000) holds the model, release and firmware near
    // its start. We read only this window and extract those; nothing else
    // (serial / identity) is pulled out or shown.
    std::vector<unsigned char> buf = readRegion(dumpS19, 0x14000000u, 0x10000u);
    RadioInfo info;
    std::string s(buf.begin(), buf.end());
    try
    {
        std::smatch m;
        if (std::regex_search(s, m, std::regex("MR[0-9]+\\.[0-9]+")))
            info.release = m.str();
        if (std::regex_search(s, m, std::regex("R[0-9]{2}\\.[0-9]{3}\\.[0-9]+")))
            info.firmware = m.str();
    }
    catch (...)
    {
    }
    // Keep the longest printable recognized Motorola model string.
    for (size_t i = 0; i + 4 < buf.size(); ++i)
    {
        if (((buf[i] == 'M' && buf[i + 1] == 'T' && buf[i + 2] == 'P') ||
             (buf[i] == 'M' && buf[i + 1] == 'X' && buf[i + 2] == 'P') ||
             (buf[i] == 'M' && buf[i + 1] == 'T' && buf[i + 2] == 'M') ||
             (buf[i] == 'M' && buf[i + 1] == 'X' && buf[i + 2] == 'M')) &&
            buf[i + 3] >= '0' && buf[i + 3] <= '9')
        {
            size_t e = i;
            while (e < buf.size() && buf[e] >= 0x20 && buf[e] < 0x7f)
                ++e;
            std::string run(buf.begin() + i, buf.begin() + e);
            while (!run.empty() && run.back() == ' ')
                run.pop_back();
            if (run.size() > info.model.size())
                info.model = run;
        }
    }
    return info;
}

void Backend::writeRingS19(const std::vector<unsigned char> &part,
                           const std::string &outS19)
{
    std::string s;
    s.reserve(part.size() * 3);
    s += S0_LINE;
    s += '\n';
    char hexd[3];
    for (size_t off = 0; off < part.size(); off += 32)
    {
        uint32_t addr = RING_BASE + (uint32_t)off;
        unsigned char rec[37];
        rec[0] = 0x25; // count = 4 addr + 32 data + 1 cksum
        rec[1] = (addr >> 24) & 0xff;
        rec[2] = (addr >> 16) & 0xff;
        rec[3] = (addr >> 8) & 0xff;
        rec[4] = addr & 0xff;
        for (int k = 0; k < 32; ++k)
            rec[5 + k] = (off + k < part.size()) ? part[off + k] : 0;
        unsigned sum = 0;
        for (int k = 0; k < 37; ++k)
            sum += rec[k];
        unsigned char cks = (unsigned char)(0xFF - (sum & 0xFF));
        s += "S3";
        // framing (count + address) uppercase, data payload lowercase,
        // checksum uppercase - matching the stock tool exactly.
        for (int k = 0; k < 5; ++k)
        {
            sprintf(hexd, "%02X", rec[k]);
            s += hexd;
        }
        for (int k = 5; k < 37; ++k)
        {
            sprintf(hexd, "%02x", rec[k]);
            s += hexd;
        }
        sprintf(hexd, "%02X", cks);
        s += hexd;
        s += '\n';
    }
    s += "S701FE\n";
    writeFile(outS19, reinterpret_cast<const unsigned char *>(s.data()), s.size());
}

// ------------------------------------------------------------------ public
std::vector<RingSlot> Backend::listRingtones(const std::string &dumpS19)
{
    std::vector<unsigned char> part = extractRingPartition(dumpS19);
    std::vector<unsigned char> tar(part.begin() + 32, part.end());
    auto entries = parseTar(tar);
    if (log_)
        log_("Read ring tone partition (" + std::to_string(entries.size()) +
             " files).");
    std::map<std::string, long> sizes;
    for (auto &e : entries)
        sizes[e.name] = (long)e.payload.size();
    std::vector<RingSlot> slots;
    for (int n = 1; n <= 6; ++n)
    {
        std::string name = "RingTone" + std::to_string(n) + ".wav";
        auto f = sizes.find(name);
        slots.push_back({name, f != sizes.end() ? f->second : -1});
    }
    return slots;
}

std::string Backend::ringBuild(const std::string &dumpS19,
                               const std::map<std::string, std::string> &replacements,
                               const std::string &outS19)
{
    std::vector<unsigned char> part = extractRingPartition(dumpS19);
    std::vector<unsigned char> header(part.begin(), part.begin() + 32);
    std::vector<unsigned char> tar(part.begin() + 32, part.end());

    std::map<std::string, std::vector<unsigned char>> newData;
    int k = 0;
    for (auto &kv : replacements)
    {
        std::string wav = (fs::path(workDir) / ("rc_" + std::to_string(k++) + ".wav")).string();
        if (log_)
            log_("converting " + fs::path(kv.second).filename().string() + " -> " + kv.first);
        toRadioWav(kv.second, wav);
        newData[kv.first] = readFile(wav);
    }

    std::vector<unsigned char> newTar = rebuildTar(tar, newData, tar.size());

    // new partition = header (length field updated) + new tar
    std::vector<unsigned char> newPart = header;
    uint32_t plen = (uint32_t)(newTar.size() + 32);
    newPart[4] = plen & 0xff;
    newPart[5] = (plen >> 8) & 0xff;
    newPart[6] = (plen >> 16) & 0xff;
    newPart[7] = (plen >> 24) & 0xff;
    newPart.insert(newPart.end(), newTar.begin(), newTar.end());

    writeRingS19(newPart, outS19);
    return outS19;
}
