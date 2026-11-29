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
#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;

// The ring tone partition always lives here (Media-ID 0x90, MPAR magic 0CF63290).
static const uint32_t RING_BASE = 0x06000000u;
static const unsigned char RING_MEDIA = 0x90;
// The system tone partition (PowerUp, alerts, DTMF ...) lives just before it
// (Media-ID 0x80). Same MPAR + tar layout.
static const uint32_t SYS_BASE = 0x05000000u;
static const unsigned char SYS_MEDIA = 0x80;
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

std::vector<unsigned char> Backend::extractTonePartition(const std::string &dumpS19,
                                                         unsigned int base,
                                                         unsigned char media,
                                                         bool required)
{
    const unsigned int SPAN = 0x01000000u; // 16 MiB window
    std::vector<unsigned char> buf = readRegion(dumpS19, base, SPAN);
    // MPAR header: Media-ID, version byte, then the 0xF6 0x0C marker.
    if (buf[0] != media || buf[2] != 0xf6 || buf[3] != 0x0c)
    {
        if (!required)
            return {};
        char where[64];
        sprintf(where, "MPAR 0x%02X @ 0x%08X", media, base);
        throw std::runtime_error(
            std::string("no tone partition (") + where + ") in this file. "
            "It must be a FULL flash read / report, not a partial one.");
    }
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

void Backend::writeS19(
    const std::vector<std::pair<unsigned int, std::vector<unsigned char>>> &partsIn,
    const std::string &outS19)
{
    auto parts = partsIn;
    std::sort(parts.begin(), parts.end(),
              [](const auto &a, const auto &b) { return a.first < b.first; });
    std::string s;
    size_t total = 0;
    for (auto &p : parts)
        total += p.second.size();
    s.reserve(total * 3);
    s += S0_LINE;
    s += '\n';
    char hexd[3];
    for (auto &pt : parts)
    {
        const std::vector<unsigned char> &part = pt.second;
        for (size_t off = 0; off < part.size(); off += 32)
        {
            uint32_t addr = pt.first + (uint32_t)off;
            unsigned char rec[37];
            size_t dataLen = std::min<size_t>(32, part.size() - off);
            rec[0] = (unsigned char)(5 + dataLen); // address + data + checksum
            rec[1] = (addr >> 24) & 0xff;
            rec[2] = (addr >> 16) & 0xff;
            rec[3] = (addr >> 8) & 0xff;
            rec[4] = addr & 0xff;
            for (size_t k = 0; k < dataLen; ++k)
                rec[5 + k] = part[off + k];
            unsigned sum = 0;
            for (size_t k = 0; k < 5 + dataLen; ++k)
                sum += rec[k];
            unsigned char cks = (unsigned char)(0xFF - (sum & 0xFF));
            s += "S3";
            // Framing and checksum are uppercase; data matches the stock tool.
            for (int k = 0; k < 5; ++k)
            {
                sprintf(hexd, "%02X", rec[k]);
                s += hexd;
            }
            for (size_t k = 5; k < 5 + dataLen; ++k)
            {
                sprintf(hexd, "%02x", rec[k]);
                s += hexd;
            }
            sprintf(hexd, "%02X", cks);
            s += hexd;
            s += '\n';
        }
    }
    s += "S701FE\n";
    writeFile(outS19, reinterpret_cast<const unsigned char *>(s.data()), s.size());
}

// ------------------------------------------------------------------ public
const std::vector<std::string> &toneGroups()
{
    static const std::vector<std::string> g = {
        "Ring tones", "Volume set", "Call-out alerts", "Emergency",
        "PTT & air interface", "Calls", "DTMF keypad", "System & feedback"};
    return g;
}

static bool startsWith(const std::string &s, const char *p)
{
    return s.rfind(p, 0) == 0;
}

static int groupOf(const std::string &n)
{
    if (startsWith(n, "RingTone")) return 0;
    if (n == "DuplexVolumeSet" || n == "SimplexVolumeSet") return 1;
    if (startsWith(n, "CallOut")) return 2;
    if (startsWith(n, "Emergency")) return 3;
    if (startsWith(n, "ClearToSend") || startsWith(n, "OverTheAir") ||
        startsWith(n, "TalkPermit") || n == "PTTQueueing" ||
        n == "BSIkeyNegotiation" || n == "ClearCallPeriodicAlert" ||
        n == "CommunicationTones") return 4;
    if (startsWith(n, "Phone") || n == "PrivateRingBack" || n == "DMOPrivateCall") return 5;
    if (startsWith(n, "DTMF")) return 6;
    return 7;
}

// Duration of a PCM WAV from its fmt byte rate and data chunk size.
static double wavSeconds(const std::vector<unsigned char> &w)
{
    auto u32 = [&](size_t o) { return (uint32_t)w[o] | (w[o + 1] << 8) | (w[o + 2] << 16) | ((uint32_t)w[o + 3] << 24); };
    uint32_t rate = 0;
    for (size_t o = 12; o + 8 <= w.size();)
    {
        uint32_t len = u32(o + 4);
        if (!memcmp(&w[o], "fmt ", 4) && o + 20 <= w.size())
            rate = u32(o + 16);
        else if (!memcmp(&w[o], "data", 4))
            return rate ? (double)len / rate : 0;
        o += 8 + len + (len & 1);
    }
    return 0;
}

std::vector<Tone> Backend::listTones(const std::string &dumpS19)
{
    std::map<std::string, std::vector<unsigned char>> files;
    std::map<std::string, unsigned int> where;
    struct Src { unsigned int base; unsigned char media; bool required; const char *what; };
    const Src srcs[] = { { RING_BASE, RING_MEDIA, true, "ring tone" },
                         { SYS_BASE, SYS_MEDIA, false, "system tone" } };
    for (const Src &sp : srcs)
    {
        std::vector<unsigned char> part = extractTonePartition(dumpS19, sp.base, sp.media, sp.required);
        if (part.size() <= 32)
            continue;
        std::vector<unsigned char> tar(part.begin() + 32, part.end());
        auto entries = parseTar(tar);
        if (log_)
            log_(std::string("Read ") + sp.what + " partition (" +
                 std::to_string(entries.size()) + " files).");
        for (auto &e : entries)
        {
            if (e.name.size() < 5 || e.name.compare(e.name.size() - 4, 4, ".wav") != 0)
                continue;
            where[e.name] = sp.base;
            files[e.name] = std::move(e.payload);
        }
    }

    std::vector<Tone> tones;
    for (auto &kv : files)
    {
        const std::string &f = kv.first;
        std::string stem = f.substr(0, f.size() - 4);
        if (stem.size() > 2 && stem.compare(stem.size() - 2, 2, "-1") == 0 &&
            files.count(stem.substr(0, stem.size() - 2) + ".wav"))
            continue; // version B, folded into its A entry below
        Tone t;
        t.name = stem;
        t.fileA = f;
        t.sizeA = (long)kv.second.size();
        t.secA = wavSeconds(kv.second);
        t.base = where[f];
        t.group = groupOf(stem);
        auto b = files.find(stem + "-1.wav");
        if (b != files.end())
        {
            t.fileB = b->first;
            t.sizeB = (long)b->second.size();
            t.secB = wavSeconds(b->second);
            t.same = b->second == kv.second;
        }
        tones.push_back(t);
    }
    // By page, then by name.
    std::sort(tones.begin(), tones.end(), [](const Tone &a, const Tone &b) {
        if (a.group != b.group) return a.group < b.group;
        return a.name < b.name;
    });

    std::lock_guard<std::mutex> lk(cacheMu_);
    cache_ = std::move(files);
    return tones;
}

std::vector<unsigned char> Backend::toneWav(const std::string &file)
{
    std::lock_guard<std::mutex> lk(cacheMu_);
    auto it = cache_.find(file);
    return it == cache_.end() ? std::vector<unsigned char>() : it->second;
}

// ------------------------------------------------------------------ font
// The UI font lives in a "B73" resource pack (type 9) at 0x2B000000:
//   0x00  MPAR header (Media-ID 0x00, total length at +4)
//   0x20  sum32 of every byte from 0x24 to the end of the partition
//   0x24  01 'B' '7' '3' | 0x28: 00 type 00 00 | 0x2C: length - 0x20
//   0x48  number of fonts (1) | 0x4C: TTF length | 0x50: the TTF itself
static const uint32_t FONT_BASE = 0x2B000000u;
static const size_t   FONT_OFF = 0x50;
static const size_t   FONT_MAX = 4u << 20; // refuse anything over 4 MiB

static uint32_t rd32(const std::vector<unsigned char> &d, size_t o)
{
    return d[o] | (d[o + 1] << 8) | (d[o + 2] << 16) | ((uint32_t)d[o + 3] << 24);
}
static void wr32(std::vector<unsigned char> &d, size_t o, uint32_t v)
{
    d[o] = v & 0xff; d[o + 1] = (v >> 8) & 0xff; d[o + 2] = (v >> 16) & 0xff; d[o + 3] = (v >> 24) & 0xff;
}
static uint32_t be32(const std::vector<unsigned char> &d, size_t o)
{
    return ((uint32_t)d[o] << 24) | (d[o + 1] << 16) | (d[o + 2] << 8) | d[o + 3];
}
static uint16_t be16(const std::vector<unsigned char> &d, size_t o)
{
    return (uint16_t)((d[o] << 8) | d[o + 1]);
}

// Validate a TrueType font and read its family / style names.
static void parseTtf(const std::vector<unsigned char> &f, std::string &family, std::string &style)
{
    if (f.size() < 12)
        throw std::runtime_error("not a font file (too small)");
    uint32_t magic = be32(f, 0);
    if (magic == 0x4F54544Fu) // 'OTTO'
        throw std::runtime_error("this is a CFF/OpenType (.otf) font; the radio uses TrueType "
                                 "outlines - pick a .ttf with glyf outlines");
    if (magic == 0x74746366u) // 'ttcf'
        throw std::runtime_error("font collections (.ttc) are not supported; pick a single .ttf");
    if (magic == 0x774F4646u || magic == 0x774F4632u) // 'wOFF' / 'wOF2'
        throw std::runtime_error("web fonts (.woff/.woff2) are not supported; pick a .ttf");
    if (magic != 0x00010000u && magic != 0x74727565u) // 'true'
        throw std::runtime_error("not a TrueType font");
    uint16_t n = be16(f, 4);
    if (n < 4 || n > 64 || 12 + 16u * n > f.size())
        throw std::runtime_error("damaged font: bad table directory");
    std::map<std::string, std::pair<uint32_t, uint32_t>> tables;
    for (uint16_t i = 0; i < n; ++i)
    {
        size_t o = 12 + 16u * i;
        std::string tag(f.begin() + o, f.begin() + o + 4);
        uint32_t off = be32(f, o + 8), len = be32(f, o + 12);
        if ((uint64_t)off + len > f.size())
            throw std::runtime_error("damaged font: table '" + tag + "' runs past the end");
        tables[tag] = {off, len};
    }
    for (const char *req : {"cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp"})
        if (!tables.count(req))
            throw std::runtime_error(std::string("font has no '") + req + "' table");

    auto it = tables.find("name");
    if (it == tables.end())
        return;
    size_t o = it->second.first;
    if (o + 6 > f.size())
        return;
    uint16_t cnt = be16(f, o + 2), so = be16(f, o + 4);
    for (uint16_t i = 0; i < cnt && o + 6 + 12u * (i + 1) <= f.size(); ++i)
    {
        size_t r = o + 6 + 12u * i;
        uint16_t pid = be16(f, r), nid = be16(f, r + 6), ln = be16(f, r + 8), off = be16(f, r + 10);
        size_t p = o + so + off;
        if ((nid != 1 && nid != 2) || p + ln > f.size())
            continue;
        std::string s;
        if (pid == 0 || pid == 3) // UTF-16BE; keep the ASCII part
            for (size_t k = 0; k + 1 < ln; k += 2) { if (!f[p + k] && f[p + k + 1] >= 0x20 && f[p + k + 1] < 0x7f) s += (char)f[p + k + 1]; }
        else
            s.assign(f.begin() + p, f.begin() + p + ln);
        std::string &dst = nid == 1 ? family : style;
        if (dst.empty())
            dst = s;
    }
}

std::vector<unsigned char> Backend::readFontPack(const std::string &dumpS19)
{
    std::vector<unsigned char> buf = readRegion(dumpS19, FONT_BASE, 0x01000000u);
    if (buf[2] != 0xf6 || buf[3] != 0x0c || memcmp(&buf[0x24], "\x01" "B73", 4) != 0 || buf[0x29] != 0x09)
        return {};
    uint32_t len = rd32(buf, 4);
    if (len < FONT_OFF || len > buf.size() || rd32(buf, 0x48) != 1 ||
        FONT_OFF + rd32(buf, 0x4C) > len)
        return {};
    buf.resize(len);
    return buf;
}

std::vector<unsigned char> Backend::rebuildFontPack(const std::vector<unsigned char> &pack,
                                                    const std::vector<unsigned char> &ttf)
{
    std::vector<unsigned char> out(pack.begin(), pack.begin() + FONT_OFF);
    out.insert(out.end(), ttf.begin(), ttf.end());
    while (out.size() % 4) // keep the partition 4-byte aligned like the stock one
        out.push_back(0);
    wr32(out, 0x4C, (uint32_t)ttf.size());
    wr32(out, 0x2C, (uint32_t)(out.size() - 0x20));
    wr32(out, 0x04, (uint32_t)out.size());
    uint32_t sum = 0;
    for (size_t i = 0x24; i < out.size(); ++i)
        sum += out[i];
    wr32(out, 0x20, sum);
    return out;
}

FontInfo Backend::readFont(const std::string &dumpS19)
{
    FontInfo fi;
    std::vector<unsigned char> pack = readFontPack(dumpS19);
    std::vector<unsigned char> ttf;
    if (!pack.empty())
    {
        ttf.assign(pack.begin() + FONT_OFF, pack.begin() + FONT_OFF + rd32(pack, 0x4C));
        try
        {
            parseTtf(ttf, fi.family, fi.style);
            fi.present = true;
            fi.size = (long)ttf.size();
        }
        catch (...)
        {
            ttf.clear();
        }
    }
    if (log_)
        log_(fi.present ? "Read font pack: " + fi.family + " " + fi.style
                        : std::string("No font pack found at 0x2B000000."));
    std::lock_guard<std::mutex> lk(cacheMu_);
    stockFont_ = ttf;
    return fi;
}

void Backend::exportFont(const std::string &ttfPath)
{
    std::lock_guard<std::mutex> lk(cacheMu_);
    if (stockFont_.empty())
        throw std::runtime_error("no font loaded");
    writeFile(ttfPath, stockFont_.data(), stockFont_.size());
}

std::vector<unsigned char> Backend::stockFont()
{
    std::lock_guard<std::mutex> lk(cacheMu_);
    return stockFont_;
}

std::string Backend::checkFont(const std::string &ttfPath, FontInfo *info)
{
    std::vector<unsigned char> f = readFile(ttfPath);
    FontInfo fi;
    parseTtf(f, fi.family, fi.style);
    if (f.size() > FONT_MAX)
        throw std::runtime_error("font is too big (" + std::to_string(f.size() / 1024) +
                                 " KB; limit " + std::to_string(FONT_MAX / 1024) + " KB)");
    fi.present = true;
    fi.size = (long)f.size();
    if (info)
        *info = fi;
    return fi.family;
}

std::string Backend::ringBuild(const std::string &dumpS19,
                               const std::map<std::string, std::string> &replacements,
                               const std::string &outS19,
                               const std::string &fontPath)
{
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

    // Each replacement belongs to whichever tone partition holds that file. Only
    // partitions that actually change are written to the output.
    struct Src { unsigned int base; unsigned char media; bool required; };
    const Src srcs[] = { { RING_BASE, RING_MEDIA, true }, { SYS_BASE, SYS_MEDIA, false } };
    std::vector<std::pair<unsigned int, std::vector<unsigned char>>> out;
    std::map<std::string, bool> placed;

    for (const Src &sp : srcs)
    {
        std::vector<unsigned char> part = extractTonePartition(dumpS19, sp.base, sp.media, sp.required);
        if (part.size() <= 32)
            continue;
        std::vector<unsigned char> header(part.begin(), part.begin() + 32);
        std::vector<unsigned char> tar(part.begin() + 32, part.end());

        std::map<std::string, std::vector<unsigned char>> mine;
        for (auto &e : parseTar(tar))
        {
            auto it = newData.find(e.name);
            if (it != newData.end())
            {
                mine[e.name] = it->second;
                placed[e.name] = true;
            }
        }
        if (mine.empty())
            continue;

        std::vector<unsigned char> newTar = rebuildTar(tar, mine, tar.size());

        // new partition = header (length field updated) + new tar
        std::vector<unsigned char> newPart = header;
        uint32_t plen = (uint32_t)(newTar.size() + 32);
        newPart[4] = plen & 0xff;
        newPart[5] = (plen >> 8) & 0xff;
        newPart[6] = (plen >> 16) & 0xff;
        newPart[7] = (plen >> 24) & 0xff;
        newPart.insert(newPart.end(), newTar.begin(), newTar.end());
        out.push_back({ sp.base, std::move(newPart) });
    }

    for (auto &kv : newData)
    {
        if (placed.count(kv.first))
            continue;
        // A missing "-1" alternate version is not an error (not every radio has one).
        const std::string &n = kv.first;
        bool alt = n.size() > 6 && n.compare(n.size() - 6, 6, "-1.wav") == 0;
        if (!alt)
            throw std::runtime_error(n + " was not found in this flash report");
        if (log_)
            log_("note: " + n + " not present in this report, skipped");
    }
    if (!fontPath.empty())
    {
        checkFont(fontPath);
        std::vector<unsigned char> pack = readFontPack(dumpS19);
        if (pack.empty())
            throw std::runtime_error("this report has no font pack at 0x2B000000");
        if (log_)
            log_("font: " + fs::path(fontPath).filename().string() + " -> 0x2B000000");
        out.push_back({ FONT_BASE, rebuildFontPack(pack, readFile(fontPath)) });
    }
    if (out.empty())
        throw std::runtime_error("nothing to write: none of the chosen tones exist in this report");

    writeS19(out, outS19);
    return outS19;
}
