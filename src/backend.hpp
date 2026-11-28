// backend.hpp - self-contained ringtone engine for FRITES.
// Reads/writes the radio's S-record (.s19) and MPAR partition formats directly;
// the only external tool it uses is ffmpeg (for audio decoding).
#pragma once
#include <string>
#include <vector>
#include <map>
#include <functional>

#include <mutex>

// One tone of the radio: version A ("Name.wav") and, usually, an alternate
// version B ("Name-1.wav") in the same partition.
struct Tone {
    std::string  name;    // e.g. "RingTone1"
    std::string  fileA;   // "RingTone1.wav"
    std::string  fileB;   // "RingTone1-1.wav" (empty if absent)
    long         sizeA = -1, sizeB = -1;   // bytes
    double       secA = 0, secB = 0;       // duration
    bool         same = false;             // A and B are byte-identical
    unsigned int base = 0;                 // partition address
    int          group = 0;                // index into toneGroups()
};

// Page titles, in display order (same grouping as the listening page).
const std::vector<std::string>& toneGroups();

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

    // List every tone in the ring tone (0x06000000) and system tone
    // (0x05000000) partitions, and cache their audio for playback.
    std::vector<Tone> listTones(const std::string& dumpS19);

    // The stock WAV bytes of a file read by the last listTones() (empty if none).
    std::vector<unsigned char> toneWav(const std::string& file);

    // Build an output .s19 replacing the given {slotName -> audioPath}. The
    // file holds every tone partition that was changed (ring tones at
    // 0x06000000 and/or system tones such as PowerUp at 0x05000000).
    std::string ringBuild(const std::string& dumpS19,
                          const std::map<std::string, std::string>& replacements,
                          const std::string& outS19);

private:
    Logger log_;
    std::string appDir_;
    std::mutex cacheMu_;
    std::map<std::string, std::vector<unsigned char>> cache_;  // file -> wav

    std::string runFfmpeg(const std::vector<std::string>& argv);
    void   toRadioWav(const std::string& src, const std::string& dst);

    // --- S-record / MPAR (all in-process) ---
    // Reconstruct the bytes of a flash address window [base, base+span) from
    // the S-records (zero-filled where absent).
    std::vector<unsigned char> readRegion(const std::string& dumpS19,
                                          unsigned int base, unsigned int span);
    // Extract a tone partition (32-byte MPAR header + tar) with the given
    // Media-ID from a full flash report. Throws if it is not present and
    // `required` is set, otherwise returns an empty vector.
    std::vector<unsigned char> extractTonePartition(const std::string& dumpS19,
                                                    unsigned int base,
                                                    unsigned char media,
                                                    bool required);
    // Write an .s19 holding the given partitions (address, bytes), in address
    // order, byte-for-byte matching the stock tool's record format.
    void writeS19(const std::vector<std::pair<unsigned int,
                                              std::vector<unsigned char>>>& parts,
                  const std::string& outS19);
    // Replace members in the tar; returns a well-formed, padded archive.
    std::vector<unsigned char> rebuildTar(
        const std::vector<unsigned char>& tar,
        const std::map<std::string, std::vector<unsigned char>>& newData,
        size_t payloadSize);
};
