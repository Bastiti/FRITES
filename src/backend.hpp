// backend.hpp - self-contained ringtone engine for FRITES.
// Reads/writes the radio's S-record (.s19) and MPAR partition formats directly;
// the only external tool it uses is ffmpeg (for audio decoding).
#pragma once
#include <string>
#include <vector>
#include <map>
#include <functional>

struct RingSlot {
    std::string name;   // e.g. "RingTone1.wav"
    long        size;   // current size in bytes (-1 if absent)
};

struct RadioInfo {
    std::string model;     // e.g. "MTP3550 350-470MHz PTBP952HE"
    std::string release;   // e.g. "MR19.9"
    std::string firmware;  // e.g. "R35.000.9494"
};

class Backend {
public:
    using Logger = std::function<void(const std::string&)>;

    Backend(std::string appDir, Logger log);

    std::string ffmpeg;   // ffmpeg.exe (external)
    std::string workDir;  // scratch (system temp; for audio conversion)

    // ffmpeg is the only external dependency.
    bool ffmpegOk(std::string& whatsMissing) const;

    // Radio model / firmware / release read from the code plug region.
    // Fields are empty if not found (e.g. a partial report).
    RadioInfo readRadioInfo(const std::string& dumpS19);

    // List the 6 ring tone slots with their current sizes from the flash report.
    std::vector<RingSlot> listRingtones(const std::string& dumpS19);

    // Build an output .s19 replacing the given {slotName -> audioPath}.
    std::string ringBuild(const std::string& dumpS19,
                          const std::map<std::string, std::string>& replacements,
                          const std::string& outS19);

private:
    Logger log_;
    std::string appDir_;

    std::string runFfmpeg(const std::vector<std::string>& argv);
    void   toRadioWav(const std::string& src, const std::string& dst);

    // --- S-record / MPAR (all in-process) ---
    // Reconstruct the bytes of a flash address window [base, base+span) from
    // the S-records (zero-filled where absent).
    std::vector<unsigned char> readRegion(const std::string& dumpS19,
                                          unsigned int base, unsigned int span);
    // Extract the ring tone partition (32-byte MPAR header + tar) from a full
    // flash report. Throws if not present.
    std::vector<unsigned char> extractRingPartition(const std::string& dumpS19);
    // Write a single-partition .s19 at the ring tone base address, byte-for-byte
    // matching the stock tool's output.
    void writeRingS19(const std::vector<unsigned char>& partition,
                      const std::string& outS19);
    // Replace members in the tar; returns a well-formed, padded archive.
    std::vector<unsigned char> rebuildTar(
        const std::vector<unsigned char>& tar,
        const std::map<std::string, std::vector<unsigned char>>& newData,
        size_t payloadSize);
};
