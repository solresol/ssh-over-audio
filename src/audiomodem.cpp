// Acoustic, timing-adaptive datagram modem used by ssh-over-audio.
//
// The rendezvous identifier selects a frequency-hopping acquisition pattern.
// It is deliberately not treated as a secret: SSH supplies authentication and
// encryption above this link. Short timing pilots let the decoder follow audio
// devices which resample, skip, or repeat content buffers.

#include <portaudio.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <random>
#include <signal.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#else
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netdb.h>
#include <unistd.h>
#endif

#ifdef __HAIKU__
#include <fcntl.h>
#include <sys/ioctl.h>
#include <private/audio/hmulti_audio.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;

#ifdef _WIN32
using SocketHandle = SOCKET;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
#else
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;
#endif

constexpr double kPi = 3.14159265358979323846;
constexpr double kSampleRate = 44100.0;
constexpr int kFramesPerBuffer = 256;
constexpr int kToneCount = 16;
constexpr double kFirstTone = 620.0;
constexpr double kToneSpacing = 145.0;
constexpr int kPreambleSymbols = 31;
constexpr int kPilotInterval = 1;
constexpr int kPilotSymbols = 2;
constexpr uint8_t kHopEpochs = 8;
constexpr uint8_t kProtocolVersion = 1;
constexpr size_t kFixedHeaderBytes = 15;
constexpr size_t kMaxPayloadBytes = 96;
// The room link is asymmetric: the Wonderboom-to-Haiku path has carried the
// maximum frame, while long USB-playback frames in the reverse direction
// accumulate discontinuities. Keep listener replies independently framed.
constexpr size_t kListenerPayloadBytes = 40;

struct Profile {
    uint8_t id;
    const char* name;
    double symbolSeconds;
    double amplitude;
    int repetitions;
    int parityBytes;
};

constexpr Profile kProfiles[] = {
    {0, "bootstrap", 0.045, 0.060, 3, 32},
    {1, "room", 0.045, 0.060, 2, 32},
    {2, "fast", 0.018, 0.050, 2, 24},
    // Keep coding and level equal to the room profile while characterising
    // the shortest symbol that survives a real speaker-room-microphone path.
    {3, "room36", 0.036, 0.060, 2, 64},
    {4, "room30", 0.030, 0.060, 2, 32},
    {5, "room24", 0.024, 0.060, 2, 64},
    {6, "room45", 0.045, 0.060, 2, 64},
};

const Profile& profileByName(const std::string& value)
{
    for (const Profile& profile : kProfiles) {
        if (value == profile.name || value == std::to_string(profile.id))
            return profile;
    }
    throw std::runtime_error("unknown profile: " + value);
}

const Profile& profileById(uint8_t id)
{
    for (const Profile& profile : kProfiles) {
        if (profile.id == id)
            return profile;
    }
    throw std::runtime_error("unknown profile id: " + std::to_string(id));
}

int parityBytesFor(const Profile& profile, size_t payloadBytes)
{
    const int wanted = profile.parityBytes > 32
        ? 12 + static_cast<int>(payloadBytes)
        : 12 + static_cast<int>((payloadBytes + 1) / 2);
    return std::min(profile.parityBytes, wanted);
}

uint64_t fnv1a64(const std::string& text)
{
    uint64_t hash = 1469598103934665603ULL;
    for (unsigned char ch : text) {
        hash ^= ch;
        hash *= 1099511628211ULL;
    }
    return hash;
}

uint64_t splitmix64(uint64_t& state)
{
    uint64_t value = (state += 0x9e3779b97f4a7c15ULL);
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

uint32_t crc32(const uint8_t* data, size_t size)
{
    uint32_t crc = 0xffffffffU;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}

void appendU16(std::vector<uint8_t>& out, uint16_t value)
{
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value));
}

void appendU32(std::vector<uint8_t>& out, uint32_t value)
{
    out.push_back(static_cast<uint8_t>(value >> 24));
    out.push_back(static_cast<uint8_t>(value >> 16));
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value));
}

uint16_t readU16(const uint8_t* data)
{
    return static_cast<uint16_t>((data[0] << 8) | data[1]);
}

uint32_t readU32(const uint8_t* data)
{
    return (static_cast<uint32_t>(data[0]) << 24)
        | (static_cast<uint32_t>(data[1]) << 16)
        | (static_cast<uint32_t>(data[2]) << 8)
        | data[3];
}

enum class PacketType : uint8_t {
    Probe = 1,
    ProbeAck = 2,
    Hello = 3,
    HelloAck = 4,
    Data = 5,
    Ack = 6,
    Close = 7,
    Poll = 8,
};

struct Packet {
    PacketType type = PacketType::Probe;
    uint8_t profile = 0;
    uint32_t session = 0;
    uint16_t sequence = 0;
    uint16_t acknowledgement = 0;
    std::vector<uint8_t> payload;
};

std::vector<uint8_t> serializePacket(const Packet& packet)
{
    if (packet.payload.size() > kMaxPayloadBytes)
        throw std::runtime_error("payload exceeds acoustic frame limit");
    std::vector<uint8_t> bytes;
    bytes.reserve(kFixedHeaderBytes + packet.payload.size() + 4);
    bytes.push_back('S');
    bytes.push_back('A');
    bytes.push_back(kProtocolVersion);
    bytes.push_back(static_cast<uint8_t>(packet.type));
    bytes.push_back(packet.profile);
    appendU32(bytes, packet.session);
    appendU16(bytes, packet.sequence);
    appendU16(bytes, packet.acknowledgement);
    const uint8_t payloadSize = static_cast<uint8_t>(packet.payload.size());
    bytes.push_back(payloadSize);
    bytes.push_back(payloadSize ^ 0xff);
    bytes.insert(bytes.end(), packet.payload.begin(), packet.payload.end());
    appendU32(bytes, crc32(bytes.data(), bytes.size()));
    return bytes;
}

bool parsePacket(const std::vector<uint8_t>& bytes, Packet& packet,
    std::string& error)
{
    if (bytes.size() < kFixedHeaderBytes + 4) {
        error = "short frame";
        return false;
    }
    if (bytes[0] != 'S' || bytes[1] != 'A'
        || bytes[2] != kProtocolVersion) {
        error = "bad frame magic/version";
        return false;
    }
    const size_t payloadSize = bytes[13];
    if (bytes[14] != (bytes[13] ^ 0xff)) {
        error = "invalid payload length complement";
        return false;
    }
    if (payloadSize > kMaxPayloadBytes
        || bytes.size() != kFixedHeaderBytes + payloadSize + 4) {
        error = "invalid payload length";
        return false;
    }
    const uint32_t receivedCrc = readU32(bytes.data() + bytes.size() - 4);
    const uint32_t wantedCrc = crc32(bytes.data(), bytes.size() - 4);
    if (receivedCrc != wantedCrc) {
        std::ostringstream stream;
        stream << "CRC mismatch received=0x" << std::hex << receivedCrc
               << " wanted=0x" << wantedCrc;
        error = stream.str();
        return false;
    }
    packet.type = static_cast<PacketType>(bytes[3]);
    packet.profile = bytes[4];
    packet.session = readU32(bytes.data() + 5);
    packet.sequence = readU16(bytes.data() + 9);
    packet.acknowledgement = readU16(bytes.data() + 11);
    packet.payload.assign(bytes.begin() + kFixedHeaderBytes,
        bytes.end() - 4);
    return true;
}

uint8_t hopFor(const std::string& receiverId, size_t symbolIndex,
    uint64_t domain, uint8_t epoch)
{
    uint64_t state = fnv1a64(receiverId) ^ domain
        ^ (0xd6e8feb86659fd93ULL * (epoch + 1))
        ^ (0x9e3779b97f4a7c15ULL * (symbolIndex + 1));
    return static_cast<uint8_t>(splitmix64(state) & 0x0f);
}

std::vector<uint8_t> preambleFor(const std::string& receiverId, uint8_t epoch)
{
    std::vector<uint8_t> symbols;
    symbols.reserve(kPreambleSymbols);
    uint64_t state = fnv1a64(receiverId) ^ 0x534f41505245414dULL
        ^ (0xa0761d6478bd642fULL * (epoch + 1));
    for (int i = 0; i < kPreambleSymbols; ++i)
        symbols.push_back(static_cast<uint8_t>(splitmix64(state) & 0x0f));
    return symbols;
}

std::vector<uint8_t> bytesToNibbles(const std::vector<uint8_t>& bytes)
{
    std::vector<uint8_t> nibbles;
    nibbles.reserve(bytes.size() * 2);
    for (uint8_t byte : bytes) {
        nibbles.push_back(byte >> 4);
        nibbles.push_back(byte & 0x0f);
    }
    return nibbles;
}

std::vector<uint8_t> nibblesToBytes(const std::vector<uint8_t>& nibbles)
{
    std::vector<uint8_t> bytes;
    bytes.reserve(nibbles.size() / 2);
    for (size_t i = 0; i + 1 < nibbles.size(); i += 2)
        bytes.push_back(static_cast<uint8_t>((nibbles[i] << 4) | nibbles[i + 1]));
    return bytes;
}

class GF256 {
public:
    GF256()
    {
        uint16_t value = 1;
        for (int index = 0; index < 255; ++index) {
            exponent_[index] = static_cast<uint8_t>(value);
            logarithm_[value] = static_cast<uint8_t>(index);
            value <<= 1;
            if ((value & 0x100) != 0)
                value ^= 0x11d;
        }
        for (int index = 255; index < 512; ++index)
            exponent_[index] = exponent_[index - 255];
    }

    uint8_t multiply(uint8_t left, uint8_t right) const
    {
        if (left == 0 || right == 0)
            return 0;
        return exponent_[logarithm_[left] + logarithm_[right]];
    }

    uint8_t inverse(uint8_t value) const
    {
        if (value == 0)
            throw std::runtime_error("GF(256) inverse of zero");
        return exponent_[255 - logarithm_[value]];
    }

private:
    std::array<uint8_t, 512> exponent_ = {};
    std::array<uint8_t, 256> logarithm_ = {};
};

const GF256& gf256()
{
    static const GF256 field;
    return field;
}

uint8_t cauchyCoefficient(size_t parityIndex, size_t dataIndex)
{
    // Data coordinates occupy 0..114 and parity coordinates 128..191.
    // Every square submatrix of this Cauchy matrix is invertible.
    return gf256().inverse(static_cast<uint8_t>((128 + parityIndex)
        ^ dataIndex));
}

std::vector<uint8_t> addErasureParity(const std::vector<uint8_t>& data,
    int parityBytes)
{
    if (data.size() > 115 || parityBytes < 0 || parityBytes > 64)
        throw std::runtime_error("invalid erasure-code dimensions");
    std::vector<uint8_t> encoded = data;
    for (int parity = 0; parity < parityBytes; ++parity) {
        uint8_t value = 0;
        for (size_t index = 0; index < data.size(); ++index) {
            value ^= gf256().multiply(data[index],
                cauchyCoefficient(parity, index));
        }
        encoded.push_back(value);
    }
    return encoded;
}

bool recoverErasures(std::vector<uint8_t>& encoded, size_t dataBytes,
    int parityBytes, const std::vector<uint8_t>& selectedVotes,
    int repetitions, int& correctedBytes)
{
    if (encoded.size() != dataBytes + static_cast<size_t>(parityBytes))
        return false;
    auto byteAmbiguous = [&](size_t byte) {
        for (size_t nibble = 2 * byte; nibble < 2 * byte + 2; ++nibble) {
            if (nibble >= selectedVotes.size())
                return true;
            if (selectedVotes[nibble] * 2 <= repetitions)
                return true;
        }
        return false;
    };
    std::vector<size_t> erasures;
    for (size_t index = 0; index < dataBytes; ++index) {
        if (byteAmbiguous(index))
            erasures.push_back(index);
    }
    if (erasures.empty())
        return true;
    std::vector<int> goodParity;
    for (int parity = 0; parity < parityBytes; ++parity) {
        if (!byteAmbiguous(dataBytes + parity))
            goodParity.push_back(parity);
    }
    if (erasures.size() > goodParity.size())
        return false;

    const size_t count = erasures.size();
    std::vector<std::vector<uint8_t>> matrix(count,
        std::vector<uint8_t>(count + 1));
    for (size_t row = 0; row < count; ++row) {
        const int parity = goodParity[row];
        uint8_t right = encoded[dataBytes + parity];
        for (size_t index = 0; index < dataBytes; ++index) {
            if (std::find(erasures.begin(), erasures.end(), index)
                == erasures.end()) {
                right ^= gf256().multiply(encoded[index],
                    cauchyCoefficient(parity, index));
            }
        }
        for (size_t column = 0; column < count; ++column) {
            matrix[row][column] = cauchyCoefficient(parity,
                erasures[column]);
        }
        matrix[row][count] = right;
    }

    for (size_t column = 0; column < count; ++column) {
        size_t pivot = column;
        while (pivot < count && matrix[pivot][column] == 0)
            ++pivot;
        if (pivot == count)
            return false;
        std::swap(matrix[pivot], matrix[column]);
        const uint8_t inverse = gf256().inverse(matrix[column][column]);
        for (size_t item = column; item <= count; ++item)
            matrix[column][item] = gf256().multiply(matrix[column][item],
                inverse);
        for (size_t row = 0; row < count; ++row) {
            if (row == column || matrix[row][column] == 0)
                continue;
            const uint8_t factor = matrix[row][column];
            for (size_t item = column; item <= count; ++item) {
                matrix[row][item] ^= gf256().multiply(factor,
                    matrix[column][item]);
            }
        }
    }
    for (size_t index = 0; index < count; ++index)
        encoded[erasures[index]] = matrix[index][count];
    correctedBytes = static_cast<int>(count);
    return true;
}

struct SymbolStream {
    std::vector<uint8_t> physicalTones;
    std::vector<bool> pilots;
};

SymbolStream makeSymbols(const std::string& receiverId,
    const std::vector<uint8_t>& frameBytes, const Profile& profile,
    uint8_t epoch = 0)
{
    SymbolStream result;
    const std::vector<uint8_t> preamble = preambleFor(receiverId, epoch);
    result.physicalTones = preamble;
    result.pilots.assign(preamble.size(), true);

    const std::vector<uint8_t> data = bytesToNibbles(frameBytes);
    for (size_t index = 0; index < data.size(); ++index) {
        if (index % kPilotInterval == 0) {
            result.physicalTones.push_back(hopFor(receiverId, index,
                0x50494c4f54534f41ULL, epoch));
            result.pilots.push_back(true);
            result.physicalTones.push_back(hopFor(receiverId, index,
                0x50494c4f54534f42ULL, epoch));
            result.pilots.push_back(true);
        }
        for (int copy = 0; copy < profile.repetitions; ++copy) {
            const uint8_t hop = hopFor(receiverId,
                index * profile.repetitions + copy,
                0x44415441534f4100ULL, epoch);
            result.physicalTones.push_back((data[index] + hop) & 0x0f);
            result.pilots.push_back(false);
        }
    }
    return result;
}

std::vector<float> modulate(const std::string& receiverId,
    const Packet& packet, const Profile& profile, uint8_t epoch = 0)
{
    const int parityBytes = parityBytesFor(profile, packet.payload.size());
    const SymbolStream symbols = makeSymbols(receiverId,
        addErasureParity(serializePacket(packet), parityBytes), profile,
        epoch);
    const int symbolFrames = static_cast<int>(std::lround(
        profile.symbolSeconds * kSampleRate));
    const int rampFrames = std::max(1, static_cast<int>(0.003 * kSampleRate));
    const int leadFrames = static_cast<int>(0.30 * kSampleRate);
    const int tailFrames = static_cast<int>(0.20 * kSampleRate);
    std::vector<float> audio(leadFrames, 0.0f);
    audio.reserve(leadFrames + symbols.physicalTones.size() * symbolFrames
        + tailFrames);
    double phase = 0.0;
    for (uint8_t tone : symbols.physicalTones) {
        const double frequency = kFirstTone + kToneSpacing * tone;
        for (int frame = 0; frame < symbolFrames; ++frame) {
            double envelope = 1.0;
            if (frame < rampFrames)
                envelope = 0.5 - 0.5 * std::cos(kPi * frame / rampFrames);
            else if (frame >= symbolFrames - rampFrames)
                envelope = 0.5 - 0.5 * std::cos(kPi
                    * (symbolFrames - 1 - frame) / rampFrames);
            phase += 2.0 * kPi * frequency / kSampleRate;
            if (phase > 2.0 * kPi)
                phase -= 2.0 * kPi;
            audio.push_back(static_cast<float>(profile.amplitude
                * envelope * std::sin(phase)));
        }
    }
    audio.insert(audio.end(), tailFrames, 0.0f);
    return audio;
}

struct EnergyGrid {
    int hopFrames = 0;
    int windowFrames = 0;
    std::array<std::vector<float>, kToneCount> values;
    size_t bins() const { return values[0].size(); }
};

EnergyGrid calculateEnergies(const std::vector<float>& audio,
    const Profile& profile)
{
    EnergyGrid grid;
    grid.hopFrames = std::max(1, static_cast<int>(0.003 * kSampleRate));
    grid.windowFrames = std::max(64, static_cast<int>(
        0.58 * profile.symbolSeconds * kSampleRate));
    if (audio.size() < static_cast<size_t>(grid.windowFrames))
        return grid;
    const size_t binCount = 1
        + (audio.size() - grid.windowFrames) / grid.hopFrames;
    for (auto& row : grid.values)
        row.resize(binCount);

    for (int tone = 0; tone < kToneCount; ++tone) {
        const double omega = 2.0 * kPi
            * (kFirstTone + kToneSpacing * tone) / kSampleRate;
        const double coefficient = 2.0 * std::cos(omega);
        for (size_t bin = 0; bin < binCount; ++bin) {
            const size_t start = bin * grid.hopFrames;
            double q1 = 0.0;
            double q2 = 0.0;
            for (int i = 0; i < grid.windowFrames; ++i) {
                const double window = 0.5 - 0.5 * std::cos(
                    2.0 * kPi * (i + 0.5) / grid.windowFrames);
                const double q0 = window * audio[start + i]
                    + coefficient * q1 - q2;
                q2 = q1;
                q1 = q0;
            }
            const double power = q1 * q1 + q2 * q2 - coefficient * q1 * q2;
            grid.values[tone][bin] = static_cast<float>(std::max(0.0, power));
        }
    }
    return grid;
}

uint8_t strongestTone(const EnergyGrid& grid, int bin)
{
    uint8_t best = 0;
    for (uint8_t tone = 1; tone < kToneCount; ++tone) {
        if (grid.values[tone][bin] > grid.values[best][bin])
            best = tone;
    }
    return best;
}

double toneContrast(const EnergyGrid& grid, int tone, int bin)
{
    double total = 1e-20;
    for (int candidate = 0; candidate < kToneCount; ++candidate)
        total += grid.values[candidate][bin];
    return grid.values[tone][bin] / total;
}

struct Acquisition {
    bool found = false;
    uint8_t epoch = 0;
    int firstCenterBin = 0;
    double strideBins = 0.0;
    int matches = 0;
    double score = 0.0;
};

Acquisition acquire(const EnergyGrid& grid, const Profile& profile,
    const std::string& receiverId)
{
    Acquisition best;
    std::vector<uint8_t> strongest(grid.bins());
    std::vector<double> totalEnergy(grid.bins(), 1e-20);
    for (size_t bin = 0; bin < grid.bins(); ++bin) {
        for (int tone = 0; tone < kToneCount; ++tone)
            totalEnergy[bin] += grid.values[tone][bin];
        strongest[bin] = strongestTone(grid, static_cast<int>(bin));
    }
    const double nominalStride = profile.symbolSeconds * kSampleRate
        / grid.hopFrames;
    const int minimumStride = std::max(2,
        static_cast<int>(std::floor(0.78 * nominalStride)));
    const int maximumStride = static_cast<int>(std::ceil(1.08 * nominalStride));

    for (uint8_t epoch = 0; epoch < kHopEpochs; ++epoch) {
        const std::vector<uint8_t> preamble = preambleFor(receiverId, epoch);
        for (int stride = minimumStride; stride <= maximumStride; ++stride) {
            const int span = (kPreambleSymbols - 1) * stride;
            for (int first = 0;
                 first + span < static_cast<int>(grid.bins()); ++first) {
                int matches = 0;
                double score = 0.0;
                for (int symbol = 0; symbol < kPreambleSymbols; ++symbol) {
                    const int bin = first + symbol * stride;
                    const uint8_t expected = preamble[symbol];
                    if (strongest[bin] == expected)
                        ++matches;
                    score += grid.values[expected][bin] / totalEnergy[bin];
                }
                if (matches > best.matches
                    || (matches == best.matches && score > best.score)) {
                    best.epoch = epoch;
                    best.firstCenterBin = first;
                    best.strideBins = stride;
                    best.matches = matches;
                    best.score = score;
                }
            }
        }
    }
    best.found = best.matches >= 23 && best.score >= 7.0;
    return best;
}

struct DecodeResult {
    bool acquired = false;
    bool complete = false;
    bool valid = false;
    uint8_t hopEpoch = 0;
    Packet packet;
    std::vector<uint8_t> decodedBytes;
    std::string error;
    int preambleMatches = 0;
    double timingScale = 0.0;
    int symbolErrors = 0;
    int ambiguousNibbles = 0;
    int crcAidedCorrections = 0;
    int erasureCorrections = 0;
    std::vector<uint16_t> candidateMasks;
    size_t consumedFrames = 0;
    // Once the header is available, this is the earliest capture length at
    // which another full decode can possibly succeed. It prevents an online
    // receiver from repeatedly re-running the demodulator on the same partial
    // long frame.
    size_t requiredFrames = 0;
};

// Decode a known number of nibbles. Paired pilots before every nibble
// re-centre the local clock so buffer loss changes local rather than
// whole-frame timing.
std::vector<uint8_t> decodeNibbles(const EnergyGrid& grid,
    const std::string& receiverId, size_t count, double& nextCenter,
    double& stride, size_t startIndex, int repetitions, int& weakSymbols,
    bool& complete, uint8_t epoch,
    std::vector<uint16_t>* candidateMasks = nullptr,
    std::vector<uint8_t>* selectedVotes = nullptr)
{
    std::vector<uint8_t> result;
    result.reserve(count);
    size_t index = startIndex;
    while (index < count) {
        const size_t groupEnd = std::min(count, index + kPilotInterval);
        const int expectedPilot = hopFor(receiverId, index,
            0x50494c4f54534f41ULL, epoch);
        const int expectedPilot2 = hopFor(receiverId, index,
            0x50494c4f54534f42ULL, epoch);
        // With a pilot before every nibble, searching more than half a symbol
        // can lock onto an accidental pilot pair in neighbouring data. The
        // remaining radius still covers the measured 10.9 ms USB-buffer loss.
        const int radius = std::max(2, static_cast<int>(0.55 * stride));
        const int predicted = static_cast<int>(std::lround(nextCenter));
        int bestPilotBin = -1;
        double bestPilotScore = -1.0;
        for (int bin = std::max(0, predicted - radius);
             bin <= std::min(static_cast<int>(grid.bins()) - 1,
                 predicted + radius); ++bin) {
            const int secondBin = static_cast<int>(std::lround(bin + stride));
            if (secondBin >= static_cast<int>(grid.bins()))
                continue;
            const double score = toneContrast(grid, expectedPilot, bin)
                + toneContrast(grid, expectedPilot2, secondBin);
            if (score > bestPilotScore) {
                bestPilotScore = score;
                bestPilotBin = bin;
            }
        }
        if (bestPilotBin < 0) {
            complete = false;
            return result;
        }
        if (bestPilotScore < 0.40)
            ++weakSymbols;

        // Use the found pilot as a hard anchor. Repetitions use independently
        // hopped tones, then vote in logical-nibble space.
        for (size_t item = index; item < groupEnd; ++item) {
            std::array<int, 16> votes = {};
            std::array<double, 16> confidence = {};
            for (int copy = 0; copy < repetitions; ++copy) {
                const double physicalOffset = kPilotSymbols
                    + (item - index) * repetitions + copy;
                const double predictedData = bestPilotBin
                    + physicalOffset * stride;
                const int dataRadius = std::max(1,
                    static_cast<int>(0.18 * stride));
                int bestBin = -1;
                double bestStrength = -1.0;
                for (int bin = std::max(0,
                         static_cast<int>(std::lround(predictedData))
                             - dataRadius);
                     bin <= std::min(static_cast<int>(grid.bins()) - 1,
                         static_cast<int>(std::lround(predictedData))
                             + dataRadius);
                     ++bin) {
                    const uint8_t tone = strongestTone(grid, bin);
                    const double strength = toneContrast(grid, tone, bin);
                    if (strength > bestStrength) {
                        bestStrength = strength;
                        bestBin = bin;
                    }
                }
                if (bestBin < 0) {
                    complete = false;
                    return result;
                }
                const uint8_t physical = strongestTone(grid, bestBin);
                const uint8_t hop = hopFor(receiverId,
                    item * repetitions + copy, 0x44415441534f4100ULL,
                    epoch);
                const uint8_t logical = (physical - hop) & 0x0f;
                ++votes[logical];
                // Retain de-hopped soft tone evidence across repetitions to
                // resolve ties (especially three different hard decisions).
                // A strict hard majority remains authoritative: summing small
                // spectral sidelobes can otherwise invent a clean-channel
                // symbol that was not strongest in any repetition.
                for (uint8_t candidate = 0; candidate < 16; ++candidate) {
                    const uint8_t expectedPhysical = (candidate + hop) & 0x0f;
                    confidence[candidate] += toneContrast(grid,
                        expectedPhysical, bestBin);
                }
                if (bestStrength < 0.16)
                    ++weakSymbols;
            }
            uint8_t bestLogical = 0;
            for (uint8_t candidate = 1; candidate < 16; ++candidate) {
                if (votes[candidate] > votes[bestLogical]
                    || (votes[candidate] == votes[bestLogical]
                        && confidence[candidate] > confidence[bestLogical])) {
                    bestLogical = candidate;
                }
            }
            result.push_back(bestLogical);
            if (candidateMasks != nullptr) {
                uint16_t mask = 0;
                for (uint8_t candidate = 0; candidate < 16; ++candidate) {
                    if (votes[candidate] != 0)
                        mask |= static_cast<uint16_t>(1U << candidate);
                }
                candidateMasks->push_back(mask);
            }
            if (selectedVotes != nullptr)
                selectedVotes->push_back(static_cast<uint8_t>(votes[bestLogical]));
        }

        const size_t groupData = groupEnd - index;
        index = groupEnd;
        nextCenter = bestPilotBin
            + (groupData * repetitions + kPilotSymbols) * stride;
    }
    complete = true;
    return result;
}

bool repairByCRC(std::vector<uint8_t>& nibbles,
    const std::vector<uint16_t>& candidateMasks, Packet& packet,
    std::vector<uint8_t>& bytes, int& correctionCount)
{
    struct Alternative {
        size_t position;
        std::vector<uint8_t> values;
    };
    std::vector<Alternative> alternatives;
    for (size_t position = 0;
         position < nibbles.size() && position < candidateMasks.size();
         ++position) {
        Alternative item;
        item.position = position;
        for (uint8_t value = 0; value < 16; ++value) {
            if (value != nibbles[position]
                && (candidateMasks[position] & (1U << value)) != 0)
                item.values.push_back(value);
        }
        if (!item.values.empty())
            alternatives.push_back(item);
    }
    // CRC-32 is used as an error detector and, only across values actually
    // observed in the repeated symbols, as a bounded list-decoding oracle.
    // The attempt limit keeps pathological noisy captures predictable.
    size_t attempts = 0;
    constexpr size_t kAttemptLimit = 2000000;
    std::string error;
    for (int wantedChanges = 1; wantedChanges <= 4; ++wantedChanges) {
        bool found = false;
        std::function<void(size_t, int)> search = [&](size_t next, int left) {
            if (found || attempts >= kAttemptLimit)
                return;
            if (left == 0) {
                ++attempts;
                std::vector<uint8_t> candidateBytes = nibblesToBytes(nibbles);
                Packet candidatePacket;
                if (parsePacket(candidateBytes, candidatePacket, error)) {
                    packet = candidatePacket;
                    bytes = std::move(candidateBytes);
                    correctionCount = wantedChanges;
                    found = true;
                }
                return;
            }
            if (alternatives.size() - next < static_cast<size_t>(left))
                return;
            for (size_t item = next;
                 item < alternatives.size() && !found; ++item) {
                const size_t position = alternatives[item].position;
                const uint8_t original = nibbles[position];
                for (uint8_t value : alternatives[item].values) {
                    nibbles[position] = value;
                    search(item + 1, left - 1);
                    if (found)
                        return;
                }
                nibbles[position] = original;
            }
        };
        search(0, wantedChanges);
        if (found)
            return true;
        if (attempts >= kAttemptLimit)
            break;
    }
    return false;
}

DecodeResult demodulate(const std::vector<float>& audio,
    const std::string& receiverId, const Profile& profile)
{
    DecodeResult result;
    const EnergyGrid grid = calculateEnergies(audio, profile);
    if (grid.bins() == 0) {
        result.error = "not enough audio";
        return result;
    }
    const Acquisition acquisition = acquire(grid, profile, receiverId);
    result.preambleMatches = acquisition.matches;
    result.timingScale = acquisition.strideBins * grid.hopFrames
        / (profile.symbolSeconds * kSampleRate);
    if (!acquisition.found) {
        result.error = "acquisition threshold not met";
        return result;
    }
    result.acquired = true;
    result.hopEpoch = acquisition.epoch;

    double stride = acquisition.strideBins;
    double nextCenter = acquisition.firstCenterBin
        + kPreambleSymbols * stride;
    bool complete = false;
    int weak = 0;
    const size_t headerNibbles = kFixedHeaderBytes * 2;
    const size_t headerProbeNibbles = ((headerNibbles + kPilotInterval - 1)
        / kPilotInterval) * kPilotInterval;
    std::vector<uint16_t> headerMasks;
    std::vector<uint8_t> nibbles = decodeNibbles(grid, receiverId,
        headerProbeNibbles, nextCenter, stride, 0, profile.repetitions, weak,
        complete, acquisition.epoch, &headerMasks);
    if (!complete) {
        result.error = "incomplete header";
        return result;
    }
    // Even if a damaged header cannot establish the body length, this much
    // of the capture is known to belong to the acquired frame. An online
    // receiver can discard it and consider a later retry instead of choosing
    // this preamble repeatedly until the overall receive timeout expires.
    result.consumedFrames = std::min(audio.size(), static_cast<size_t>(
        std::max(0.0, (nextCenter + 2 * stride) * grid.hopFrames)));
    const std::vector<uint8_t> header = nibblesToBytes(nibbles);
    if (header.size() < kFixedHeaderBytes) {
        result.error = "decoded header is short";
        return result;
    }
    // Do not reject damaged fixed fields before decoding the protected body.
    // The receiver-specific preamble establishes acquisition, while the
    // complemented length establishes the only variable frame boundary. The
    // erasure code and CRC below can then repair/detect errors in magic,
    // version, type, session, and sequence just like payload errors.
    size_t payloadSize = header[13];
    bool lengthValid = header[14] == (header[13] ^ 0xff)
        && payloadSize <= kMaxPayloadBytes;
    if (!lengthValid && headerMasks.size() >= 30) {
        std::vector<uint8_t> lengthCandidates;
        std::vector<uint8_t> complementCandidates;
        for (uint8_t high = 0; high < 16; ++high) {
            if ((headerMasks[26] & (1U << high)) == 0)
                continue;
            for (uint8_t low = 0; low < 16; ++low) {
                if ((headerMasks[27] & (1U << low)) != 0)
                    lengthCandidates.push_back(static_cast<uint8_t>(high << 4 | low));
            }
        }
        for (uint8_t high = 0; high < 16; ++high) {
            if ((headerMasks[28] & (1U << high)) == 0)
                continue;
            for (uint8_t low = 0; low < 16; ++low) {
                if ((headerMasks[29] & (1U << low)) != 0)
                    complementCandidates.push_back(
                        static_cast<uint8_t>(high << 4 | low));
            }
        }
        for (uint8_t candidate : lengthCandidates) {
            if (candidate > kMaxPayloadBytes)
                continue;
            if (std::find(complementCandidates.begin(),
                    complementCandidates.end(), static_cast<uint8_t>(candidate ^ 0xff))
                != complementCandidates.end()) {
                payloadSize = candidate;
                lengthValid = true;
                break;
            }
        }
    }
    if (!lengthValid) {
        result.error = "decoded header payload length/complement is invalid";
        return result;
    }
    const size_t dataBytes = kFixedHeaderBytes + payloadSize + 4;
    const int parityBytes = parityBytesFor(profile, payloadSize);
    const size_t totalNibbles = (dataBytes + parityBytes) * 2;
    const size_t groups = (totalNibbles + kPilotInterval - 1)
        / kPilotInterval;
    const size_t bodySymbols = totalNibbles * profile.repetitions
        + groups * kPilotSymbols;
    result.requiredFrames = static_cast<size_t>(std::ceil(
        (acquisition.firstCenterBin
            + (kPreambleSymbols + bodySymbols + 2) * stride)
        * grid.hopFrames));
    // Re-decode from the first pilot. The header ends part-way through a pilot
    // group, so continuing from its probe would invent a pilot at that split.
    stride = acquisition.strideBins;
    nextCenter = acquisition.firstCenterBin + kPreambleSymbols * stride;
    weak = 0;
    std::vector<uint16_t> candidateMasks;
    std::vector<uint8_t> selectedVotes;
    nibbles = decodeNibbles(grid, receiverId, totalNibbles, nextCenter,
        stride, 0, profile.repetitions, weak, complete, acquisition.epoch,
        &candidateMasks, &selectedVotes);
    if (!complete) {
        result.error = "incomplete body";
        return result;
    }
    result.complete = true;
    std::vector<uint8_t> encodedBytes = nibblesToBytes(nibbles);
    for (uint16_t mask : candidateMasks) {
        if (mask != 0 && (mask & (mask - 1)) != 0)
            ++result.ambiguousNibbles;
    }
    result.candidateMasks = candidateMasks;
    const bool erasureDecode = recoverErasures(encodedBytes, dataBytes,
        parityBytes, selectedVotes, profile.repetitions,
        result.erasureCorrections);
    std::vector<uint8_t> bytes(encodedBytes.begin(),
        encodedBytes.begin() + dataBytes);
    result.decodedBytes = bytes;
    result.valid = erasureDecode
        && parsePacket(bytes, result.packet, result.error);
    if (!erasureDecode)
        result.error = "erasure decode failed";
    if (!result.valid && erasureDecode
        && result.error.find("CRC mismatch") == 0) {
        std::vector<uint16_t> dataMasks(candidateMasks.begin(),
            candidateMasks.begin() + std::min(candidateMasks.size(),
                dataBytes * 2));
        std::vector<uint8_t> dataNibbles(bytesToNibbles(bytes));
        if (repairByCRC(dataNibbles, dataMasks, result.packet, bytes,
                result.crcAidedCorrections)) {
            result.valid = true;
            result.error.clear();
            result.decodedBytes = bytes;
        }
    }
    result.symbolErrors = weak;
    const double finalBin = nextCenter + 2 * stride;
    result.consumedFrames = std::min(audio.size(), static_cast<size_t>(
        std::max(0.0, finalBin * grid.hopFrames)));
    return result;
}

class PortAudioSystem {
public:
    PortAudioSystem()
    {
        const PaError error = Pa_Initialize();
        if (error != paNoError)
            throw std::runtime_error(std::string("PortAudio init: ")
                + Pa_GetErrorText(error));
    }
    ~PortAudioSystem() { Pa_Terminate(); }
};

void listDevices()
{
    PortAudioSystem system;
    const PaDeviceIndex defaultInput = Pa_GetDefaultInputDevice();
    const PaDeviceIndex defaultOutput = Pa_GetDefaultOutputDevice();
    const int count = Pa_GetDeviceCount();
    if (count < 0)
        throw std::runtime_error(Pa_GetErrorText(count));
    for (int index = 0; index < count; ++index) {
        const PaDeviceInfo* info = Pa_GetDeviceInfo(index);
        const PaHostApiInfo* api = Pa_GetHostApiInfo(info->hostApi);
        std::cout << index << "\t" << info->name
                  << "\tapi=" << (api == nullptr ? "unknown" : api->name)
                  << "\tin=" << info->maxInputChannels
                  << " out=" << info->maxOutputChannels
                  << " rate=" << info->defaultSampleRate;
        if (index == defaultInput)
            std::cout << " [default-input]";
        if (index == defaultOutput)
            std::cout << " [default-output]";
        std::cout << '\n';
    }
}

#ifndef __HAIKU__
PaDeviceIndex findDevice(const std::string& selector, bool input)
{
    if (selector.empty() || selector == "default")
        return input ? Pa_GetDefaultInputDevice() : Pa_GetDefaultOutputDevice();
    char* end = nullptr;
    const long numeric = std::strtol(selector.c_str(), &end, 10);
    if (end != nullptr && *end == '\0')
        return static_cast<PaDeviceIndex>(numeric);
    std::string apiSelector;
    std::string deviceSelector = selector;
    const size_t separator = selector.find('/');
    if (separator != std::string::npos) {
        apiSelector = selector.substr(0, separator);
        deviceSelector = selector.substr(separator + 1);
    }
    const std::string loweredSelector = [&] {
        std::string value = deviceSelector;
        std::transform(value.begin(), value.end(), value.begin(), ::tolower);
        return value;
    }();
    std::transform(apiSelector.begin(), apiSelector.end(), apiSelector.begin(),
        ::tolower);
    const int count = Pa_GetDeviceCount();
    for (int index = 0; index < count; ++index) {
        const PaDeviceInfo* info = Pa_GetDeviceInfo(index);
        if ((input ? info->maxInputChannels : info->maxOutputChannels) == 0)
            continue;
        const PaHostApiInfo* api = Pa_GetHostApiInfo(info->hostApi);
        std::string apiName = api == nullptr ? "" : api->name;
        std::transform(apiName.begin(), apiName.end(), apiName.begin(),
            ::tolower);
        if (!apiSelector.empty()
            && apiName.find(apiSelector) == std::string::npos)
            continue;
        std::string name = info->name;
        std::transform(name.begin(), name.end(), name.begin(), ::tolower);
        if (name.find(loweredSelector) != std::string::npos)
            return index;
    }
    throw std::runtime_error("audio device not found: " + selector);
}
#endif

class DuplexAudio {
public:
    DuplexAudio(const std::string& inputSelector,
        const std::string& outputSelector)
    {
#ifdef __HAIKU__
        (void)inputSelector;
        (void)outputSelector;
        openHaikuRaw();
        return;
#else
        inputDevice_ = findDevice(inputSelector, true);
        outputDevice_ = findDevice(outputSelector, false);
        if (inputDevice_ == paNoDevice || outputDevice_ == paNoDevice)
            throw std::runtime_error("default input or output device is unavailable");
        const PaDeviceInfo* inputInfo = Pa_GetDeviceInfo(inputDevice_);
        const PaDeviceInfo* outputInfo = Pa_GetDeviceInfo(outputDevice_);
        inputChannels_ = std::min(2, inputInfo->maxInputChannels);
        outputChannels_ = std::min(2, outputInfo->maxOutputChannels);
        inputRate_ = inputInfo->defaultSampleRate;
        outputRate_ = outputInfo->defaultSampleRate;

        PaStreamParameters input = {};
        input.device = inputDevice_;
        input.channelCount = inputChannels_;
        input.sampleFormat = paFloat32;
        input.suggestedLatency = inputInfo->defaultHighInputLatency;
        PaStreamParameters output = {};
        output.device = outputDevice_;
        output.channelCount = outputChannels_;
        output.sampleFormat = paFloat32;
        output.suggestedLatency = outputInfo->defaultHighOutputLatency;
        PaError error = Pa_OpenStream(&inputStream_, &input, nullptr,
            inputRate_, kFramesPerBuffer, paClipOff,
            &DuplexAudio::inputCallback, this);
        if (error != paNoError)
            throw std::runtime_error(std::string("open input audio: ")
                + Pa_GetErrorText(error));
        error = Pa_OpenStream(&outputStream_, nullptr, &output,
            outputRate_, kFramesPerBuffer, paClipOff,
            &DuplexAudio::outputCallback, this);
        if (error != paNoError)
            throw std::runtime_error(std::string("open output audio: ")
                + Pa_GetErrorText(error));
        error = Pa_StartStream(inputStream_);
        if (error != paNoError)
            throw std::runtime_error(std::string("start input audio: ")
                + Pa_GetErrorText(error));
        error = Pa_StartStream(outputStream_);
        if (error != paNoError)
            throw std::runtime_error(std::string("start output audio: ")
                + Pa_GetErrorText(error));
        std::cerr << "audio input=\"" << inputInfo->name << "\" ("
                  << inputChannels_ << "ch " << inputRate_
                  << "Hz) output=\"" << outputInfo->name
                  << "\" (" << outputChannels_ << "ch " << outputRate_
                  << "Hz) modem_rate=" << static_cast<int>(kSampleRate) << '\n';
#endif
    }

    ~DuplexAudio()
    {
#ifdef __HAIKU__
        if (rawFd_ >= 0) {
            rawQuit_ = true;
            if (rawThread_.joinable())
                rawThread_.join();
            ioctl(rawFd_, B_MULTI_BUFFER_FORCE_STOP, nullptr, 0);
            close(rawFd_);
        }
#else
        if (outputStream_ != nullptr) {
            Pa_AbortStream(outputStream_);
            Pa_CloseStream(outputStream_);
        }
        if (inputStream_ != nullptr) {
            Pa_AbortStream(inputStream_);
            Pa_CloseStream(inputStream_);
        }
#endif
    }

    void play(const std::vector<float>& audio)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            playback_ = audio;
            playbackPosition_ = 0.0;
            playing_ = true;
        }
        condition_.notify_all();
        std::unique_lock<std::mutex> lock(mutex_);
        condition_.wait(lock, [&] { return !playing_; });
        lock.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }

    std::vector<float> captureSnapshot(double seconds)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const size_t wanted = static_cast<size_t>(seconds * inputRate_);
        const size_t begin = capture_.size() > wanted
            ? capture_.size() - wanted : 0;
        const size_t sourceCount = capture_.size() - begin;
        const size_t outputCount = static_cast<size_t>(
            sourceCount * kSampleRate / inputRate_);
        std::vector<float> result(outputCount);
        for (size_t index = 0; index < outputCount; ++index) {
            const double source = index * inputRate_ / kSampleRate;
            const size_t left = std::min(sourceCount - 1,
                static_cast<size_t>(source));
            const size_t right = std::min(sourceCount - 1, left + 1);
            const double fraction = source - left;
            result[index] = static_cast<float>(
                (1.0 - fraction) * capture_[begin + left]
                + fraction * capture_[begin + right]);
        }
        return result;
    }

    void clearCapture()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        capture_.clear();
    }

    void discardCapturePrefix(size_t modemFrames)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const size_t sourceFrames = static_cast<size_t>(std::ceil(
            modemFrames * inputRate_ / kSampleRate));
        const size_t count = std::min(sourceFrames, capture_.size());
        capture_.erase(capture_.begin(), capture_.begin() + count);
    }

private:
#ifdef __HAIKU__
    static constexpr int kRawMaxBuffers = 32;
    static constexpr int kRawMaxChannels = 64;

    void openHaikuRaw()
    {
        // Haiku's multi_audio devices accept the ioctl/buffer interface via an
        // O_WRONLY descriptor even for full-duplex buffers; O_RDWR is rejected
        // by the current USB driver.
        rawFd_ = open("/dev/audio/hmulti/usb/1", O_WRONLY);
        if (rawFd_ < 0)
            throw std::runtime_error("open /dev/audio/hmulti/usb/1 failed");

        multi_channel_info channels[kRawMaxChannels] = {};
        multi_description description = {};
        description.info_size = sizeof(description);
        description.request_channel_count = kRawMaxChannels;
        description.channels = channels;
        if (ioctl(rawFd_, B_MULTI_GET_DESCRIPTION, &description,
                sizeof(description)) < 0)
            throw std::runtime_error("B_MULTI_GET_DESCRIPTION failed");
        outputChannels_ = description.output_channel_count;
        inputChannels_ = description.input_channel_count;
        if (outputChannels_ <= 0 || inputChannels_ <= 0)
            throw std::runtime_error("raw USB device is not duplex");

        const int totalChannels = outputChannels_ + inputChannels_;
        std::vector<uchar> enableBits((totalChannels + 7) / 8, 0);
        multi_channel_enable enable = {};
        enable.info_size = sizeof(enable);
        enable.enable_bits = enableBits.data();
        if (ioctl(rawFd_, B_MULTI_GET_ENABLED_CHANNELS, &enable,
                sizeof(enable)) < 0)
            throw std::runtime_error("B_MULTI_GET_ENABLED_CHANNELS failed");
        for (int channel = 0; channel < totalChannels; ++channel)
            B_SET_CHANNEL(enable.enable_bits, channel, true);
        enable.lock_source = B_MULTI_LOCK_INTERNAL;
        if (ioctl(rawFd_, B_MULTI_SET_ENABLED_CHANNELS, &enable,
                sizeof(enable)) < 0)
            throw std::runtime_error("B_MULTI_SET_ENABLED_CHANNELS failed");

        multi_format_info format = {};
        format.info_size = sizeof(format);
        if (ioctl(rawFd_, B_MULTI_GET_GLOBAL_FORMAT, &format,
                sizeof(format)) < 0)
            throw std::runtime_error("B_MULTI_GET_GLOBAL_FORMAT failed");
        format.output.rate = B_SR_48000;
        format.output.format = B_FMT_16BIT;
        format.input.rate = B_SR_48000;
        format.input.format = B_FMT_16BIT;
        if (ioctl(rawFd_, B_MULTI_SET_GLOBAL_FORMAT, &format,
                sizeof(format)) < 0)
            throw std::runtime_error("B_MULTI_SET_GLOBAL_FORMAT failed");
        inputRate_ = 48000.0;
        outputRate_ = 48000.0;

        for (int buffer = 0; buffer < kRawMaxBuffers; ++buffer) {
            playbackRows_[buffer] = playbackDescriptors_[buffer].data();
            recordRows_[buffer] = recordDescriptors_[buffer].data();
        }
        rawBuffers_ = {};
        rawBuffers_.info_size = sizeof(rawBuffers_);
        rawBuffers_.request_playback_buffers = kRawMaxBuffers;
        rawBuffers_.request_playback_channels = outputChannels_;
        rawBuffers_.playback_buffers = playbackRows_.data();
        rawBuffers_.request_record_buffers = kRawMaxBuffers;
        rawBuffers_.request_record_channels = inputChannels_;
        rawBuffers_.record_buffers = recordRows_.data();
        if (ioctl(rawFd_, B_MULTI_GET_BUFFERS, &rawBuffers_,
                sizeof(rawBuffers_)) < 0)
            throw std::runtime_error("B_MULTI_GET_BUFFERS failed");
        for (int32 buffer = 0;
             buffer < rawBuffers_.return_playback_buffers; ++buffer) {
            fillRawPlaybackBuffer(buffer);
        }
        std::cerr << "audio input/output=\"USB Audio raw\" input=("
                  << rawBuffers_.return_record_channels << "ch " << inputRate_
                  << "Hz) output=(" << rawBuffers_.return_playback_channels
                  << "ch " << outputRate_ << "Hz) modem_rate="
                  << static_cast<int>(kSampleRate) << '\n';
        rawThread_ = std::thread(&DuplexAudio::rawLoop, this);
    }

    void fillRawPlaybackBuffer(int cycle)
    {
        bool finished = false;
        for (uint32 frame = 0;
             frame < rawBuffers_.return_playback_buffer_size; ++frame) {
            float sample = 0.0f;
            if (playing_ && playbackPosition_ < playback_.size()) {
                const size_t left = static_cast<size_t>(playbackPosition_);
                const size_t right = std::min(playback_.size() - 1, left + 1);
                const double fraction = playbackPosition_ - left;
                sample = static_cast<float>((1.0 - fraction) * playback_[left]
                    + fraction * playback_[right]);
                playbackPosition_ += kSampleRate / outputRate_;
            } else if (playing_) {
                playing_ = false;
                finished = true;
            }
            const int16_t pcm = static_cast<int16_t>(std::lround(
                std::max(-1.0f, std::min(1.0f, sample)) * 32767.0f));
            for (int32 channel = 0;
                 channel < rawBuffers_.return_playback_channels; ++channel) {
                std::memcpy(rawBuffers_.playback_buffers[cycle][channel].base
                        + frame
                            * rawBuffers_.playback_buffers[cycle][channel].stride,
                    &pcm, sizeof(pcm));
            }
        }
        if (finished)
            condition_.notify_all();
    }

    void copyRawRecordBuffer(int cycle)
    {
        for (uint32 frame = 0;
             frame < rawBuffers_.return_record_buffer_size; ++frame) {
            double sample = 0.0;
            for (int32 channel = 0;
                 channel < rawBuffers_.return_record_channels; ++channel) {
                int16_t pcm = 0;
                std::memcpy(&pcm,
                    rawBuffers_.record_buffers[cycle][channel].base
                        + frame
                            * rawBuffers_.record_buffers[cycle][channel].stride,
                    sizeof(pcm));
                sample += pcm / 32768.0;
            }
            capture_.push_back(static_cast<float>(sample
                / rawBuffers_.return_record_channels));
        }
        const size_t maximum = static_cast<size_t>(90 * inputRate_);
        if (capture_.size() > maximum)
            capture_.erase(capture_.begin(),
                capture_.begin() + (capture_.size() - maximum));
    }

    void rawLoop()
    {
        multi_buffer_info exchange = {};
        exchange.info_size = sizeof(exchange);
        exchange.flags = B_MULTI_BUFFER_PLAYBACK | B_MULTI_BUFFER_RECORD;
        int previousPlayback = -1;
        int previousRecord = -1;
        while (!rawQuit_) {
            if (ioctl(rawFd_, B_MULTI_BUFFER_EXCHANGE, &exchange,
                    sizeof(exchange)) < 0) {
                if (!rawQuit_)
                    std::cerr << "B_MULTI_BUFFER_EXCHANGE failed\n";
                break;
            }
            std::lock_guard<std::mutex> lock(mutex_);
            if (exchange.record_buffer_cycle >= 0
                && exchange.record_buffer_cycle
                    < static_cast<int>(rawBuffers_.return_record_buffers)
                && (exchange.record_buffer_cycle != previousRecord
                    || rawBuffers_.return_record_buffers == 1)) {
                copyRawRecordBuffer(exchange.record_buffer_cycle);
                previousRecord = exchange.record_buffer_cycle;
            }
            if (exchange.playback_buffer_cycle >= 0
                && exchange.playback_buffer_cycle
                    < static_cast<int>(rawBuffers_.return_playback_buffers)
                && (exchange.playback_buffer_cycle != previousPlayback
                    || rawBuffers_.return_playback_buffers == 1)) {
                const int cycle = (exchange.playback_buffer_cycle - 1
                    + rawBuffers_.return_playback_buffers)
                    % rawBuffers_.return_playback_buffers;
                fillRawPlaybackBuffer(cycle);
                previousPlayback = exchange.playback_buffer_cycle;
            }
        }
    }
#endif

    static int inputCallback(const void* inputBuffer, void*,
        unsigned long frameCount, const PaStreamCallbackTimeInfo*,
        PaStreamCallbackFlags, void* userData)
    {
        return static_cast<DuplexAudio*>(userData)->processInput(inputBuffer,
            frameCount);
    }

    static int outputCallback(const void*, void* outputBuffer,
        unsigned long frameCount, const PaStreamCallbackTimeInfo*,
        PaStreamCallbackFlags, void* userData)
    {
        return static_cast<DuplexAudio*>(userData)->processOutput(outputBuffer,
            frameCount);
    }

    int processInput(const void* inputBuffer, unsigned long frameCount)
    {
        const float* input = static_cast<const float*>(inputBuffer);
        if (input == nullptr)
            return paContinue;
        std::lock_guard<std::mutex> lock(mutex_);
        for (unsigned long frame = 0; frame < frameCount; ++frame) {
            double value = 0.0;
            for (int channel = 0; channel < inputChannels_; ++channel)
                value += input[frame * inputChannels_ + channel];
            capture_.push_back(static_cast<float>(value / inputChannels_));
        }
        const size_t maximum = static_cast<size_t>(90 * inputRate_);
        if (capture_.size() > maximum)
            capture_.erase(capture_.begin(),
                capture_.begin() + (capture_.size() - maximum));
        return paContinue;
    }

    int processOutput(void* outputBuffer,
        unsigned long frameCount)
    {
        float* output = static_cast<float*>(outputBuffer);
        std::lock_guard<std::mutex> lock(mutex_);
        bool finished = false;
        for (unsigned long frame = 0; frame < frameCount; ++frame) {
            float sample = 0.0f;
            if (playing_ && playbackPosition_ < playback_.size()) {
                const size_t left = static_cast<size_t>(playbackPosition_);
                const size_t right = std::min(playback_.size() - 1, left + 1);
                const double fraction = playbackPosition_ - left;
                sample = static_cast<float>((1.0 - fraction) * playback_[left]
                    + fraction * playback_[right]);
                playbackPosition_ += kSampleRate / outputRate_;
            }
            else if (playing_) {
                playing_ = false;
                finished = true;
            }
            for (int channel = 0; channel < outputChannels_; ++channel)
                output[frame * outputChannels_ + channel] = sample;
        }
        if (finished)
            condition_.notify_all();
        return paContinue;
    }

#ifndef __HAIKU__
    PortAudioSystem system_;
#endif
    PaStream* inputStream_ = nullptr;
    PaStream* outputStream_ = nullptr;
    PaDeviceIndex inputDevice_ = paNoDevice;
    PaDeviceIndex outputDevice_ = paNoDevice;
    int inputChannels_ = 0;
    int outputChannels_ = 0;
    double inputRate_ = kSampleRate;
    double outputRate_ = kSampleRate;
    std::mutex mutex_;
    std::condition_variable condition_;
    std::vector<float> playback_;
    double playbackPosition_ = 0.0;
    bool playing_ = false;
    std::vector<float> capture_;
#ifdef __HAIKU__
    int rawFd_ = -1;
    std::atomic<bool> rawQuit_{false};
    std::thread rawThread_;
    multi_buffer_list rawBuffers_ = {};
    std::array<std::array<buffer_desc, kRawMaxChannels>,
        kRawMaxBuffers> playbackDescriptors_ = {};
    std::array<std::array<buffer_desc, kRawMaxChannels>,
        kRawMaxBuffers> recordDescriptors_ = {};
    std::array<buffer_desc*, kRawMaxBuffers> playbackRows_ = {};
    std::array<buffer_desc*, kRawMaxBuffers> recordRows_ = {};
#endif
};

std::string hostname()
{
    std::array<char, 256> name = {};
#ifdef _WIN32
    DWORD length = static_cast<DWORD>(name.size());
    if (!GetComputerNameA(name.data(), &length))
        return "audio-node";
#else
    if (gethostname(name.data(), name.size() - 1) != 0)
        return "audio-node";
#endif
    return name.data();
}

std::string randomHex(size_t bytes)
{
    std::random_device device;
    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (size_t i = 0; i < bytes; ++i)
        stream << std::setw(2) << (device() & 0xff);
    return stream.str();
}

std::string defaultIdentityPath()
{
#ifdef _WIN32
    const char* home = std::getenv("USERPROFILE");
    if (home == nullptr)
        throw std::runtime_error("USERPROFILE is not set; use --identity");
#else
    const char* home = std::getenv("HOME");
    if (home == nullptr)
        throw std::runtime_error("HOME is not set; use --identity");
#endif
    return std::string(home) + "/.config/ssh-over-audio/identity";
}

void makeDirectory(const std::string& path)
{
#ifdef _WIN32
    _mkdir(path.c_str());
#else
    mkdir(path.c_str(), 0700);
#endif
}

void ensureDirectory(const std::string& path)
{
    std::string current;
    for (char ch : path) {
        current.push_back(ch);
        if (ch == '/' && current.size() > 1)
            makeDirectory(current);
    }
    makeDirectory(path);
}

std::string loadOrCreateIdentity(const std::string& explicitId,
    const std::string& identityFile)
{
    if (!explicitId.empty())
        return explicitId;
    const std::string path = identityFile.empty()
        ? defaultIdentityPath() : identityFile;
    std::ifstream input(path);
    std::string value;
    if (input && std::getline(input, value) && !value.empty())
        return value;
    const size_t slash = path.rfind('/');
    if (slash != std::string::npos)
        ensureDirectory(path.substr(0, slash));
    std::string host = hostname();
    std::transform(host.begin(), host.end(), host.begin(), [](unsigned char ch) {
        return std::isalnum(ch) ? static_cast<char>(std::tolower(ch)) : '-';
    });
    value = host + "-" + randomHex(6);
    std::ofstream output(path);
    if (!output || !(output << value << '\n'))
        throw std::runtime_error("cannot write identity file: " + path);
#ifndef _WIN32
    chmod(path.c_str(), 0600);
#endif
    return value;
}

struct Options {
    std::string inputDevice = "default";
    std::string outputDevice = "default";
    std::string identity;
    std::string identityFile;
    std::string peer;
    std::string profile = "bootstrap";
    std::string txProfile;
    std::string rxProfile;
    std::string message = "audio probe";
    std::string capturePath;
    std::string captureFirstPath;
    std::string targetAddress = "127.0.0.1:22";
    std::string scenario = "clean";
    double timeout = 30.0;
    double turnaroundGuard = 0.0;
    uint64_t seed = 1;
    uint32_t session = 0;
    bool sessionSpecified = false;
    int trials = 4;
    int hopEpoch = 0;
    bool epochSpecified = false;
    bool epochSweep = false;
    double expectCorrectAtLeast = -1.0;
    double expectCorrectAtMost = -1.0;
    size_t payloadBytes = 24;
    size_t txChunkBytes = 0;
};

Options parseOptions(int argc, char** argv, int start)
{
    Options options;
    for (int index = start; index < argc; ++index) {
        const std::string argument = argv[index];
        auto value = [&]() -> std::string {
            if (++index >= argc)
                throw std::runtime_error("missing value after " + argument);
            return argv[index];
        };
        if (argument == "--input")
            options.inputDevice = value();
        else if (argument == "--output")
            options.outputDevice = value();
        else if (argument == "--identity")
            options.identity = value();
        else if (argument == "--identity-file")
            options.identityFile = value();
        else if (argument == "--peer")
            options.peer = value();
        else if (argument == "--profile")
            options.profile = value();
        else if (argument == "--tx-profile")
            options.txProfile = value();
        else if (argument == "--rx-profile")
            options.rxProfile = value();
        else if (argument == "--message")
            options.message = value();
        else if (argument == "--capture")
            options.capturePath = value();
        else if (argument == "--capture-first")
            options.captureFirstPath = value();
        else if (argument == "--target")
            options.targetAddress = value();
        else if (argument == "--timeout")
            options.timeout = std::stod(value());
        else if (argument == "--turnaround-guard")
            options.turnaroundGuard = std::stod(value());
        else if (argument == "--scenario")
            options.scenario = value();
        else if (argument == "--seed")
            options.seed = std::stoull(value());
        else if (argument == "--session") {
            options.session = static_cast<uint32_t>(std::stoul(value()));
            options.sessionSpecified = true;
        }
        else if (argument == "--trials")
            options.trials = std::stoi(value());
        else if (argument == "--epoch") {
            options.hopEpoch = std::stoi(value());
            options.epochSpecified = true;
        } else if (argument == "--epoch-sweep")
            options.epochSweep = true;
        else if (argument == "--expect-correct-at-least")
            options.expectCorrectAtLeast = std::stod(value());
        else if (argument == "--expect-correct-at-most")
            options.expectCorrectAtMost = std::stod(value());
        else if (argument == "--payload-bytes")
            options.payloadBytes = static_cast<size_t>(std::stoul(value()));
        else if (argument == "--tx-chunk-bytes")
            options.txChunkBytes = static_cast<size_t>(std::stoul(value()));
        else
            throw std::runtime_error("unknown option: " + argument);
    }
    return options;
}

void printDecode(const DecodeResult& result, const Profile& profile)
{
    std::cerr << "decode profile=" << profile.name
              << " acquired=" << (result.acquired ? "yes" : "no")
              << " epoch=" << static_cast<unsigned>(result.hopEpoch)
              << " preamble=" << result.preambleMatches << "/"
              << kPreambleSymbols << " timing_scale=" << std::fixed
              << std::setprecision(4) << result.timingScale
              << " weak_symbols=" << result.symbolErrors;
    std::cerr << " ambiguous_nibbles=" << result.ambiguousNibbles
              << " erasure_repairs=" << result.erasureCorrections
              << " crc_repairs=" << result.crcAidedCorrections;
    if (!result.error.empty())
        std::cerr << " error=\"" << result.error << "\"";
    if (result.complete && !result.decodedBytes.empty()) {
        std::cerr << " bytes=";
        const size_t shown = std::min<size_t>(result.decodedBytes.size(), 64);
        for (size_t index = 0; index < shown; ++index)
            std::cerr << std::hex << std::setfill('0') << std::setw(2)
                      << static_cast<unsigned>(result.decodedBytes[index]);
        std::cerr << std::dec << std::setfill(' ');
        if (shown < result.decodedBytes.size())
            std::cerr << "...";
    }
    if (!result.valid && !result.candidateMasks.empty()) {
        std::cerr << " candidates=";
        bool first = true;
        for (size_t index = 0; index < result.candidateMasks.size(); ++index) {
            const uint16_t mask = result.candidateMasks[index];
            if (mask == 0 || (mask & (mask - 1)) == 0)
                continue;
            if (!first)
                std::cerr << ',';
            first = false;
            std::cerr << index << ':' << std::hex << mask << std::dec;
        }
    }
    std::cerr << '\n';
}

std::vector<float> readWav(const std::string& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("cannot open WAV file: " + path);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)),
        std::istreambuf_iterator<char>());
    if (bytes.size() < 44 || std::memcmp(bytes.data(), "RIFF", 4) != 0
        || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0)
        throw std::runtime_error("unsupported WAV header: " + path);
    size_t cursor = 12;
    uint16_t channels = 0;
    uint16_t bits = 0;
    uint32_t rate = 0;
    const uint8_t* data = nullptr;
    size_t dataSize = 0;
    while (cursor + 8 <= bytes.size()) {
        const uint32_t size = static_cast<uint32_t>(bytes[cursor + 4])
            | (static_cast<uint32_t>(bytes[cursor + 5]) << 8)
            | (static_cast<uint32_t>(bytes[cursor + 6]) << 16)
            | (static_cast<uint32_t>(bytes[cursor + 7]) << 24);
        if (cursor + 8 + size > bytes.size())
            break;
        if (std::memcmp(bytes.data() + cursor, "fmt ", 4) == 0
            && size >= 16) {
            const uint8_t* format = bytes.data() + cursor + 8;
            channels = static_cast<uint16_t>(format[2] | (format[3] << 8));
            rate = static_cast<uint32_t>(format[4])
                | (static_cast<uint32_t>(format[5]) << 8)
                | (static_cast<uint32_t>(format[6]) << 16)
                | (static_cast<uint32_t>(format[7]) << 24);
            bits = static_cast<uint16_t>(format[14] | (format[15] << 8));
        } else if (std::memcmp(bytes.data() + cursor, "data", 4) == 0) {
            data = bytes.data() + cursor + 8;
            dataSize = size;
        }
        cursor += 8 + size + (size & 1);
    }
    if (data == nullptr || channels != 1 || bits != 16 || rate == 0)
        throw std::runtime_error("WAV must be 16-bit mono PCM");
    const size_t sourceSamples = dataSize / 2;
    std::vector<float> source(sourceSamples);
    for (size_t index = 0; index < sourceSamples; ++index) {
        const uint16_t value = static_cast<uint16_t>(data[2 * index])
            | (static_cast<uint16_t>(data[2 * index + 1]) << 8);
        source[index] = static_cast<int16_t>(value) / 32768.0f;
    }
    const size_t outputSamples = static_cast<size_t>(
        sourceSamples * kSampleRate / rate);
    std::vector<float> result(outputSamples);
    for (size_t index = 0; index < outputSamples; ++index) {
        const double position = index * rate / kSampleRate;
        const size_t left = std::min(sourceSamples - 1,
            static_cast<size_t>(position));
        const size_t right = std::min(sourceSamples - 1, left + 1);
        const double fraction = position - left;
        result[index] = static_cast<float>((1.0 - fraction) * source[left]
            + fraction * source[right]);
    }
    return result;
}

void runSelfTest()
{
    const std::string identity = "haiku-test-7af243";
    Packet sent;
    sent.type = PacketType::Probe;
    sent.profile = 0;
    sent.session = 0x12345678;
    sent.sequence = 7;
    sent.acknowledgement = 4;
    const std::string text = "adaptive audio channel";
    sent.payload.assign(text.begin(), text.end());

    for (const Profile& profile : kProfiles) {
        const uint8_t epoch = static_cast<uint8_t>(
            (3 + profile.id) % kHopEpochs);
        const std::vector<float> clean = modulate(identity, sent, profile,
            epoch);
        DecodeResult decoded = demodulate(clean, identity, profile);
        printDecode(decoded, profile);
        if (!decoded.valid || decoded.packet.payload != sent.payload)
            throw std::runtime_error(std::string("clean self-test failed for ")
                + profile.name);

        // Model a streaming device that periodically drops short content
        // segments without changing the pitch of what remains.
        std::vector<float> impaired;
        impaired.reserve(clean.size());
        const size_t drop = static_cast<size_t>(0.0015 * kSampleRate);
        const size_t period = static_cast<size_t>(0.180 * kSampleRate);
        for (size_t i = 0; i < clean.size(); ++i) {
            if (i > static_cast<size_t>(0.35 * kSampleRate)
                && i % period < drop)
                continue;
            const double noise = 0.00035 * std::sin(0.731 * i);
            impaired.push_back(static_cast<float>(clean[i] + noise));
        }
        decoded = demodulate(impaired, identity, profile);
        printDecode(decoded, profile);
        if (!decoded.valid || decoded.packet.payload != sent.payload)
            throw std::runtime_error(std::string("impaired self-test failed for ")
                + profile.name);
    }

    Packet poll = sent;
    poll.type = PacketType::Poll;
    poll.payload.assign(kListenerPayloadBytes, 0);
    Packet parsedPoll;
    std::string pollError;
    if (!parsePacket(serializePacket(poll), parsedPoll, pollError)
        || parsedPoll.type != PacketType::Poll
        || parsedPoll.payload != poll.payload)
        throw std::runtime_error("padded poll self-test failed: " + pollError);

    // A failed frame and a later retry can coexist in the rolling capture.
    // Verify that the failed frame reports a safe discard boundary and that
    // removing only that prefix exposes the retry's keyed preamble.
    const Profile& retryProfile = profileById(5);
    std::vector<float> failed = modulate(identity, sent, retryProfile, 1);
    const int retrySymbolFrames = static_cast<int>(std::lround(
        retryProfile.symbolSeconds * kSampleRate));
    const size_t headerPhysicalSymbols = kPreambleSymbols
        + kFixedHeaderBytes * 2
            * (kPilotSymbols + retryProfile.repetitions);
    const size_t bodyStart = static_cast<size_t>(0.30 * kSampleRate)
        + headerPhysicalSymbols * retrySymbolFrames;
    const size_t bodyEnd = failed.size()
        - static_cast<size_t>(0.20 * kSampleRate);
    std::fill(failed.begin() + std::min(bodyStart, failed.size()),
        failed.begin() + std::min(bodyEnd, failed.size()), 0.0f);
    std::vector<float> retry = modulate(identity, sent, retryProfile, 2);
    const size_t retryLead = static_cast<size_t>(0.30 * kSampleRate);
    std::fill(retry.begin() + retryLead,
        retry.begin() + retryLead + 3 * retrySymbolFrames, 0.0f);
    failed.insert(failed.end(), static_cast<size_t>(0.4 * kSampleRate), 0.0f);
    failed.insert(failed.end(), retry.begin(), retry.end());
    DecodeResult first = demodulate(failed, identity, retryProfile);
    if (first.valid || first.consumedFrames == 0
        || first.consumedFrames >= failed.size())
        throw std::runtime_error("failed-frame advancement self-test setup failed");
    failed.erase(failed.begin(), failed.begin() + first.consumedFrames);
    DecodeResult advanced = demodulate(failed, identity, retryProfile);
    if (!advanced.valid || advanced.packet.payload != sent.payload
        || advanced.hopEpoch != 2)
        throw std::runtime_error("failed-frame advancement self-test failed");

    std::cout << "self-test passed: clean, discontinuous, and retry channels\n";
}

DecodeResult receiveOne(DuplexAudio& audio, const std::string& identity,
    const Profile& profile, double timeout, bool discardStale = true,
    bool returnIrrecoverable = false)
{
    const auto deadline = Clock::now() + std::chrono::duration<double>(timeout);
    DecodeResult best;
    // A header cannot arrive before the acquisition sequence plus 30 header
    // nibbles. Start there, then let a decoded header tell us the full frame
    // length. This matters on the slower Haiku CPU: demodulating a growing
    // 30-second capture every 300 ms can itself delay the turnaround by tens
    // of seconds.
    const size_t headerGroups = (kFixedHeaderBytes * 2
        + kPilotInterval - 1) / kPilotInterval;
    const size_t headerSymbols = kPreambleSymbols
        + headerGroups * kPilotSymbols
        + kFixedHeaderBytes * 2 * profile.repetitions;
    size_t nextAttemptFrames = static_cast<size_t>(
        (headerSymbols * profile.symbolSeconds + 0.7) * kSampleRate);
    int completeFailures = 0;
    while (Clock::now() < deadline) {
        // Keep enough history for acquisition and Bluetooth/Media Kit latency.
        std::vector<float> snapshot = audio.captureSnapshot(90.0);
        if (snapshot.size() >= nextAttemptFrames) {
            DecodeResult result = demodulate(snapshot, identity, profile);
            if (result.preambleMatches > best.preambleMatches)
                best = result;
            if (result.acquired) {
                printDecode(result, profile);
                if (result.valid)
                    return result;
            }
            if (discardStale && !result.acquired
                && snapshot.size() >= static_cast<size_t>(18 * kSampleRate)
                && result.preambleMatches < 12) {
                // Do not let a long silent wait consume the finite capture
                // history needed by a later retry. A partial preamble scores
                // well above idle noise, so preserve it when one is arriving.
                audio.discardCapturePrefix(snapshot.size());
                nextAttemptFrames = static_cast<size_t>(
                    (headerSymbols * profile.symbolSeconds + 0.7)
                    * kSampleRate);
                completeFailures = 0;
                continue;
            }
            if (result.requiredFrames > snapshot.size()) {
                nextAttemptFrames = result.requiredFrames
                    + static_cast<size_t>(0.25 * kSampleRate);
            } else {
                nextAttemptFrames = snapshot.size()
                    + static_cast<size_t>((result.complete ? 0.8 : 3.0)
                        * kSampleRate);
            }
            const bool irrecoverable = result.consumedFrames > 0
                && (result.complete
                    || (result.acquired && result.requiredFrames == 0
                        && result.error != "incomplete header"));
            if (discardStale && irrecoverable && ++completeFailures >= 2) {
                // The frame is present but irrecoverable. Drop only through
                // its decoded boundary, preserving any retry already recorded
                // later in the capture window.
                audio.discardCapturePrefix(result.consumedFrames);
                if (returnIrrecoverable)
                    return result;
                nextAttemptFrames = static_cast<size_t>(
                    (headerSymbols * profile.symbolSeconds + 0.7)
                    * kSampleRate);
                completeFailures = 0;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    best.error = "receive timeout; best preamble="
        + std::to_string(best.preambleMatches) + "/"
        + std::to_string(kPreambleSymbols) + " timing_scale="
        + std::to_string(best.timingScale);
    return best;
}

void writeWav(const std::string& path, const std::vector<float>& audio)
{
    std::ofstream output(path, std::ios::binary);
    if (!output)
        throw std::runtime_error("cannot open capture file: " + path);
    const uint32_t dataSize = static_cast<uint32_t>(audio.size() * 2);
    const uint32_t riffSize = 36 + dataSize;
    const uint32_t sampleRate = static_cast<uint32_t>(kSampleRate);
    const uint32_t byteRate = sampleRate * 2;
    const uint16_t format = 1;
    const uint16_t channels = 1;
    const uint16_t blockAlign = 2;
    const uint16_t bits = 16;
    auto write16 = [&](uint16_t value) {
        output.put(static_cast<char>(value));
        output.put(static_cast<char>(value >> 8));
    };
    auto write32 = [&](uint32_t value) {
        write16(static_cast<uint16_t>(value));
        write16(static_cast<uint16_t>(value >> 16));
    };
    output.write("RIFF", 4);
    write32(riffSize);
    output.write("WAVEfmt ", 8);
    write32(16);
    write16(format);
    write16(channels);
    write32(sampleRate);
    write32(byteRate);
    write16(blockAlign);
    write16(bits);
    output.write("data", 4);
    write32(dataSize);
    for (float sample : audio) {
        const double clipped = std::max(-1.0, std::min(1.0,
            static_cast<double>(sample)));
        write16(static_cast<uint16_t>(static_cast<int16_t>(
            std::lround(clipped * 32767.0))));
    }
    if (!output)
        throw std::runtime_error("failed writing capture file: " + path);
    double peak = 0.0;
    double sumSquares = 0.0;
    for (float sample : audio) {
        peak = std::max(peak, std::abs(static_cast<double>(sample)));
        sumSquares += sample * sample;
    }
    const double rms = audio.empty() ? 0.0
        : std::sqrt(sumSquares / audio.size());
    std::cerr << "capture path=" << path << " seconds="
              << audio.size() / kSampleRate << " peak_dbfs="
              << (peak > 0 ? 20 * std::log10(peak) : -999.0)
              << " rms_dbfs="
              << (rms > 0 ? 20 * std::log10(rms) : -999.0) << '\n';
}

struct ChannelModel {
    const char* name;
    double gain = 1.0;
    double timelineScale = 1.0;
    double noiseRms = 0.0;
    double highPassHz = 0.0;
    double lowPassHz = 0.0;
    double echoDelaySeconds = 0.0;
    double echoGain = 0.0;
    size_t periodicDropFrames = 0;
    size_t periodicDropPeriod = 0;
    size_t periodicRepeatFrames = 0;
    size_t periodicRepeatPeriod = 0;
    size_t eventBlockFrames = 0;
    double randomDropProbability = 0.0;
    double randomRepeatProbability = 0.0;
    int quantizationLevels = 0;
    double leadingSilenceMax = 0.0;
    double collisionGain = 0.0;
    double minimumCorrectRate = 0.0;
    // A speaker-room-microphone path is not spectrally flat. These offsets
    // are applied as narrow peaking filters centred on the production modem
    // tones. They make deterministic, hop-dependent errors possible without
    // inventing symbol errors after demodulation.
    std::array<double, kToneCount> toneResponseDb = {};
    double toneResponseQ = 8.0;
    // Later room reflections are mixed from the same dry signal so that the
    // taps describe one impulse response rather than cascading echoes.
    std::array<double, 3> extraEchoDelaySeconds = {};
    std::array<double, 3> extraEchoGains = {};
    // All-pass sections model phase dispersion and long transition tails
    // without changing the calibrated steady-state magnitude response.
    std::array<double, 2> allPassDelaySeconds = {};
    std::array<double, 2> allPassGains = {};
    // Short additive room-noise bursts model nonstationary interference such
    // as speech, impacts, or barking. They are generated in waveform space;
    // no decoded symbols are altered directly.
    size_t transientNoiseBlockFrames = 0;
    double transientNoiseProbability = 0.0;
    double transientNoiseRms = 0.0;
};

ChannelModel channelModelByName(const std::string& name)
{
    if (name == "clean")
        return {"clean", 1.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0,
            0, 0, 0, 0, 0, 0.0, 0.0, 0, 0.0, 0.0, 1.0};
    if (name == "clock-drift")
        return {"clock-drift", 0.82, 0.997, 0.00025, 250.0, 3600.0,
            0.006, 0.10, 0, 0, 0, 0, 0, 0.0, 0.0, 0, 0.4, 0.0, 0.95};
    if (name == "stream-mild") {
        ChannelModel model {"stream-mild"};
        model.gain = 0.72;
        model.noiseRms = 0.00035;
        model.highPassHz = 260.0;
        model.lowPassHz = 3500.0;
        model.echoDelaySeconds = 0.009;
        model.echoGain = 0.16;
        model.periodicDropFrames = static_cast<size_t>(0.0015 * kSampleRate);
        model.periodicDropPeriod = static_cast<size_t>(0.180 * kSampleRate);
        model.periodicRepeatFrames = static_cast<size_t>(0.0008 * kSampleRate);
        model.periodicRepeatPeriod = static_cast<size_t>(0.470 * kSampleRate);
        model.quantizationLevels = 32768;
        model.leadingSilenceMax = 0.5;
        model.minimumCorrectRate = 0.95;
        return model;
    }
    if (name == "haiku-usb") {
        ChannelModel model {"haiku-usb"};
        model.gain = 0.70;
        model.noiseRms = 0.00055;
        model.highPassHz = 220.0;
        model.lowPassHz = 3700.0;
        model.echoDelaySeconds = 0.011;
        model.echoGain = 0.20;
        // The 2026-07-31 physical timing comparison measured a content
        // timeline near 0.94 with carrier pitch preserved. Removing one
        // 10.9 ms USB-sized block in sixteen models that failure directly.
        model.periodicDropFrames = 480;
        model.periodicDropPeriod = 16 * 480;
        model.quantizationLevels = 32768;
        model.leadingSilenceMax = 0.8;
        return model;
    }
    if (name == "phone-narrowband") {
        ChannelModel model {"phone-narrowband"};
        model.gain = 0.78;
        model.timelineScale = 1.002;
        model.noiseRms = 0.0008;
        model.highPassHz = 300.0;
        model.lowPassHz = 3400.0;
        model.echoDelaySeconds = 0.018;
        model.echoGain = 0.12;
        model.eventBlockFrames = static_cast<size_t>(0.020 * kSampleRate);
        model.randomDropProbability = 0.008;
        model.randomRepeatProbability = 0.004;
        model.quantizationLevels = 4096;
        model.leadingSilenceMax = 1.2;
        return model;
    }
    if (name == "collision") {
        ChannelModel model = channelModelByName("stream-mild");
        model.name = "collision";
        model.collisionGain = 0.90;
        model.minimumCorrectRate = 0.0;
        return model;
    }
    if (name == "wonderboom-to-windows") {
        ChannelModel model {"wonderboom-to-windows"};
        model.gain = 0.16;
        model.timelineScale = 0.9994;
        model.noiseRms = 0.00004;
        model.highPassHz = 260.0;
        model.lowPassHz = 3400.0;
        model.echoDelaySeconds = 0.0042;
        model.echoGain = 0.18;
        model.extraEchoDelaySeconds = {{0.0105, 0.0188, 0.0310}};
        model.extraEchoGains = {{0.11, 0.065, 0.035}};
        model.toneResponseDb = {{
            -3.0, -2.0, 2.5, 1.0, -1.5, 3.0, 1.0, -2.5,
             2.0,  1.0, -3.0, 0.5, -1.0, -3.5, 1.5, 0.0}};
        model.quantizationLevels = 32768;
        model.leadingSilenceMax = 0.8;
        return model;
    }
    if (name == "windows-to-yeti") {
        ChannelModel model {"windows-to-yeti"};
        model.gain = 0.16;
        model.timelineScale = 0.9990;
        model.noiseRms = 0.00004;
        model.highPassHz = 280.0;
        model.lowPassHz = 3300.0;
        model.echoDelaySeconds = 0.0062;
        model.echoGain = 0.42;
        model.extraEchoDelaySeconds = {{0.0140, 0.0290, 0.0520}};
        model.extraEchoGains = {{0.30, 0.21, 0.13}};
        model.allPassDelaySeconds = {{0.0140, 0.0310}};
        model.allPassGains = {{0.12, 0.06}};
        // Equaliser corrections are fitted so that the combined filters and
        // echo taps reproduce the median 99th-percentile tone response in the
        // saved 18/24/30/36/45 ms Windows-to-Yeti room captures. Absolute
        // level is represented by gain above.
        model.toneResponseDb = {{
            -15.0, -16.5, 2.4, -4.6, -3.5, 3.4, -1.6, -9.4,
              2.3,   2.3, -15.7, -0.4, 3.8, -7.9, 4.9, -1.0}};
        model.periodicDropFrames = 480;
        model.periodicDropPeriod = static_cast<size_t>(0.530 * kSampleRate);
        model.periodicRepeatFrames = 240;
        model.periodicRepeatPeriod = static_cast<size_t>(0.910 * kSampleRate);
        model.quantizationLevels = 32768;
        model.leadingSilenceMax = 0.8;
        return model;
    }
    if (name == "macbook-to-windows") {
        // Refit from the paired transmit/receive capture made on 2026-08-15
        // with the MacBook Air loudspeakers and the Windows ATR2x input. Keep
        // this separate from the 2026-08-06 Wonderboom calibration because a
        // changed loudspeaker position produced a different spectral path.
        ChannelModel model = channelModelByName("wonderboom-to-windows");
        model.name = "macbook-to-windows";
        model.gain = 0.04;
        model.noiseRms = 0.00008;
        model.toneResponseDb = {{
            -1.6, -3.5, -1.8, -2.8, 1.6, 5.1, 2.0, -1.3,
            -3.8, -0.7,  5.1, -1.4, -9.9, -1.9, 1.0, 6.1}};
        model.transientNoiseBlockFrames = static_cast<size_t>(
            0.20 * kSampleRate);
        model.transientNoiseProbability = 0.002;
        model.transientNoiseRms = 0.004;
        return model;
    }
    if (name == "macbook-to-windows-20260818") {
        // Four paired 96-byte fast-profile captures across epochs 0/2/4/6
        // were internally stable to 0.10 dB RMS in relative response, but
        // differed by 5.24 dB RMS from the 2026-08-15 MacBook placement.
        // Preserve both states instead of averaging away real room variation.
        ChannelModel model = channelModelByName("macbook-to-windows");
        model.name = "macbook-to-windows-20260818";
        model.gain = 0.0335;
        // The ATR2x quiet capture has a roughly -98 dBFS median modem-band
        // floor. This waveform-domain noise level reproduces that floor;
        // its much larger p99 excursions remain an explicitly unmodelled
        // nonstationary-room component until more baselines are available.
        model.noiseRms = 0.00015;
        model.toneResponseDb = {{
             0.7, -4.5, -1.2,  1.0,  3.6,  3.4, -1.3, -4.8,
             5.6, -2.0, -4.4,  2.8, -5.2, 11.6, -12.9, 0.2}};
        return model;
    }
    if (name == "windows-to-macbook") {
        // Refit from the same 2026-08-15 session, in the ATR2x-speaker to
        // Yeti-microphone direction. In particular, the current placement has
        // a deep notch at modem tone 8 rather than the tone-0/1 weakness in
        // the earlier Windows-to-Yeti calibration.
        ChannelModel model = channelModelByName("windows-to-yeti");
        model.name = "windows-to-macbook";
        model.gain = 0.65;
        model.noiseRms = 0.00010;
        model.echoGain = 0.30;
        model.extraEchoGains = {{0.21, 0.15, 0.09}};
        model.allPassGains = {{0.08, 0.04}};
        model.toneResponseDb = {{
            -16.8, -12.9, -2.2, -0.8,  2.2,  2.9, -3.7, -5.0,
            -17.0,   2.8, -9.7,  1.7, -2.3, -6.6,  8.2, -7.4}};
        model.transientNoiseBlockFrames = static_cast<size_t>(
            0.20 * kSampleRate);
        model.transientNoiseProbability = 0.002;
        model.transientNoiseRms = 0.030;
        return model;
    }
    throw std::runtime_error("unknown simulator scenario: " + name);
}

std::vector<float> resampleTimeline(const std::vector<float>& input,
    double scale)
{
    if (input.empty() || std::abs(scale - 1.0) < 1e-12)
        return input;
    const size_t count = std::max<size_t>(1,
        static_cast<size_t>(std::lround(input.size() * scale)));
    std::vector<float> output(count);
    for (size_t index = 0; index < count; ++index) {
        const double position = index / scale;
        const size_t left = std::min(input.size() - 1,
            static_cast<size_t>(position));
        const size_t right = std::min(input.size() - 1, left + 1);
        const double fraction = position - left;
        output[index] = static_cast<float>((1.0 - fraction) * input[left]
            + fraction * input[right]);
    }
    return output;
}

std::vector<float> periodicContentEdits(const std::vector<float>& input,
    const ChannelModel& model)
{
    std::vector<float> output;
    output.reserve(input.size());
    for (size_t index = 0; index < input.size(); ++index) {
        if (model.periodicDropPeriod != 0
            && index > static_cast<size_t>(0.35 * kSampleRate)
            && index % model.periodicDropPeriod < model.periodicDropFrames)
            continue;
        output.push_back(input[index]);
        if (model.periodicRepeatPeriod != 0
            && index > static_cast<size_t>(0.35 * kSampleRate)
            && index % model.periodicRepeatPeriod
                < model.periodicRepeatFrames)
            output.push_back(input[index]);
    }
    return output;
}

std::vector<float> randomBufferEvents(const std::vector<float>& input,
    const ChannelModel& model, std::mt19937_64& random)
{
    if (model.eventBlockFrames == 0)
        return input;
    std::uniform_real_distribution<double> uniform(0.0, 1.0);
    std::vector<float> output;
    output.reserve(input.size());
    for (size_t start = 0; start < input.size();
         start += model.eventBlockFrames) {
        const size_t end = std::min(input.size(),
            start + model.eventBlockFrames);
        const double event = uniform(random);
        if (event >= model.randomDropProbability)
            output.insert(output.end(), input.begin() + start,
                input.begin() + end);
        if (event >= model.randomDropProbability
            && event < model.randomDropProbability
                + model.randomRepeatProbability)
            output.insert(output.end(), input.begin() + start,
                input.begin() + end);
    }
    return output;
}

void applyOnePoleFilters(std::vector<float>& audio,
    const ChannelModel& model)
{
    if (model.highPassHz > 0.0) {
        const double dt = 1.0 / kSampleRate;
        const double rc = 1.0 / (2.0 * kPi * model.highPassHz);
        const double alpha = rc / (rc + dt);
        for (int pass = 0; pass < 2; ++pass) {
            double previousInput = 0.0;
            double previousOutput = 0.0;
            for (float& sample : audio) {
                const double output = alpha
                    * (previousOutput + sample - previousInput);
                previousInput = sample;
                previousOutput = output;
                sample = static_cast<float>(output);
            }
        }
    }
    if (model.lowPassHz > 0.0) {
        const double dt = 1.0 / kSampleRate;
        const double rc = 1.0 / (2.0 * kPi * model.lowPassHz);
        const double alpha = dt / (rc + dt);
        for (int pass = 0; pass < 2; ++pass) {
            double state = 0.0;
            for (float& sample : audio) {
                state += alpha * (sample - state);
                sample = static_cast<float>(state);
            }
        }
    }
}

void applyToneResponse(std::vector<float>& audio,
    const ChannelModel& model)
{
    // RBJ peaking equaliser sections provide a continuous frequency response
    // around each measured modem tone. Applying them to the waveform keeps
    // acquisition, timing, and symbol decisions inside the production modem.
    for (int tone = 0; tone < kToneCount; ++tone) {
        const double gainDb = model.toneResponseDb[tone];
        if (std::abs(gainDb) < 0.01)
            continue;
        const double frequency = kFirstTone + kToneSpacing * tone;
        const double omega = 2.0 * kPi * frequency / kSampleRate;
        const double cosine = std::cos(omega);
        const double alpha = std::sin(omega) / (2.0 * model.toneResponseQ);
        const double amplitude = std::pow(10.0, gainDb / 40.0);
        const double a0 = 1.0 + alpha / amplitude;
        const double b0 = (1.0 + alpha * amplitude) / a0;
        const double b1 = (-2.0 * cosine) / a0;
        const double b2 = (1.0 - alpha * amplitude) / a0;
        const double a1 = (-2.0 * cosine) / a0;
        const double a2 = (1.0 - alpha / amplitude) / a0;
        double x1 = 0.0;
        double x2 = 0.0;
        double y1 = 0.0;
        double y2 = 0.0;
        for (float& sample : audio) {
            const double x0 = sample;
            const double y0 = b0 * x0 + b1 * x1 + b2 * x2
                - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = x0;
            y2 = y1;
            y1 = y0;
            sample = static_cast<float>(y0);
        }
    }
}

void applyEchoes(std::vector<float>& audio, const ChannelModel& model)
{
    const std::vector<float> dry = audio;
    auto mixTap = [&](double delaySeconds, double gain) {
        if (gain == 0.0 || delaySeconds <= 0.0)
            return;
        const size_t delay = static_cast<size_t>(
            std::lround(delaySeconds * kSampleRate));
        for (size_t index = delay; index < audio.size(); ++index)
            audio[index] += static_cast<float>(gain * dry[index - delay]);
    };
    mixTap(model.echoDelaySeconds, model.echoGain);
    for (size_t tap = 0; tap < model.extraEchoGains.size(); ++tap)
        mixTap(model.extraEchoDelaySeconds[tap],
            model.extraEchoGains[tap]);
}

void applyAllPassDispersion(std::vector<float>& audio,
    const ChannelModel& model)
{
    for (size_t section = 0; section < model.allPassGains.size(); ++section) {
        const double gain = model.allPassGains[section];
        if (gain == 0.0)
            continue;
        const size_t delay = static_cast<size_t>(std::lround(
            model.allPassDelaySeconds[section] * kSampleRate));
        if (delay == 0)
            continue;
        std::vector<float> output(audio.size(), 0.0f);
        for (size_t index = 0; index < audio.size(); ++index) {
            const double delayedInput = index >= delay
                ? audio[index - delay] : 0.0;
            const double delayedOutput = index >= delay
                ? output[index - delay] : 0.0;
            output[index] = static_cast<float>(-gain * audio[index]
                + delayedInput + gain * delayedOutput);
        }
        audio = std::move(output);
    }
}

std::vector<float> applyChannel(const std::vector<float>& transmitted,
    const std::vector<float>& collision, const ChannelModel& model,
    std::mt19937_64& random)
{
    std::vector<float> audio = resampleTimeline(transmitted,
        model.timelineScale);
    audio = periodicContentEdits(audio, model);
    audio = randomBufferEvents(audio, model, random);
    applyOnePoleFilters(audio, model);
    applyToneResponse(audio, model);
    applyEchoes(audio, model);
    applyAllPassDispersion(audio, model);

    if (!collision.empty() && model.collisionGain != 0.0) {
        const size_t offset = static_cast<size_t>(0.8 * kSampleRate);
        if (audio.size() < offset + collision.size())
            audio.resize(offset + collision.size());
        for (size_t index = 0; index < collision.size(); ++index)
            audio[offset + index] += static_cast<float>(
                model.collisionGain * collision[index]);
    }

    std::uniform_real_distribution<double> latency(0.0,
        model.leadingSilenceMax);
    const size_t lead = static_cast<size_t>(latency(random) * kSampleRate);
    if (lead != 0)
        audio.insert(audio.begin(), lead, 0.0f);

    std::normal_distribution<double> noise(0.0, model.noiseRms);
    for (float& sample : audio) {
        double value = model.gain * sample + noise(random);
        if (model.quantizationLevels > 1)
            value = std::round(value * model.quantizationLevels)
                / model.quantizationLevels;
        sample = static_cast<float>(std::max(-1.0, std::min(1.0, value)));
    }
    if (model.transientNoiseBlockFrames != 0
        && model.transientNoiseProbability > 0.0
        && model.transientNoiseRms > 0.0) {
        std::uniform_real_distribution<double> event(0.0, 1.0);
        std::normal_distribution<double> burst(0.0,
            model.transientNoiseRms);
        for (size_t start = 0; start < audio.size();
             start += model.transientNoiseBlockFrames) {
            if (event(random) >= model.transientNoiseProbability)
                continue;
            const size_t end = std::min(audio.size(),
                start + model.transientNoiseBlockFrames);
            double coloured = 0.0;
            for (size_t index = start; index < end; ++index) {
                const double phase = static_cast<double>(index - start)
                    / std::max<size_t>(1, end - start - 1);
                const double envelope = std::sin(kPi * phase);
                coloured = 0.60 * coloured + 0.40 * burst(random);
                const double value = audio[index]
                    + envelope * envelope * coloured;
                audio[index] = static_cast<float>(std::max(-1.0,
                    std::min(1.0, value)));
            }
        }
    }
    return audio;
}

struct SimulationSummary {
    int trials = 0;
    int acquired = 0;
    int valid = 0;
    int correct = 0;
    int foreign = 0;
    int wrongSameSession = 0;
    int ambiguousNibbles = 0;
    int erasureCorrections = 0;
    int crcAidedCorrections = 0;
    int acquisitionFailures = 0;
    int incompleteFailures = 0;
    int headerFailures = 0;
    int erasureFailures = 0;
    int integrityFailures = 0;
    std::array<int, kHopEpochs> epochTrials = {};
    std::array<int, kHopEpochs> epochAcquired = {};
    std::array<int, kHopEpochs> epochCorrect = {};
    std::array<int, kHopEpochs> epochAmbiguousNibbles = {};
    std::array<int, kHopEpochs> epochErasureCorrections = {};
};

bool runSimulationScenario(const ChannelModel& model, const Profile& profile,
    uint64_t seed, int trials, size_t payloadBytes,
    const std::string& failureCapture, bool epochSweep,
    bool epochSpecified, int requestedEpoch, double expectedMinimum,
    double expectedMaximum, const std::string& firstCapture)
{
    if (trials <= 0)
        throw std::runtime_error("--trials must be positive");
    if (payloadBytes > kMaxPayloadBytes)
        throw std::runtime_error("--payload-bytes exceeds frame limit");
    const std::string identity = "sim-receiver-4d9c7a";
    if (requestedEpoch < 0 || requestedEpoch >= kHopEpochs)
        throw std::runtime_error("--epoch must be in 0..7");
    if ((expectedMinimum >= 0.0
            && (expectedMinimum > 1.0 || expectedMinimum < 0.0))
        || (expectedMaximum >= 0.0
            && (expectedMaximum > 1.0 || expectedMaximum < 0.0))
        || (expectedMinimum >= 0.0 && expectedMaximum >= 0.0
            && expectedMinimum > expectedMaximum))
        throw std::runtime_error("expected correct rates must be in 0..1");
    SimulationSummary summary;
    summary.trials = epochSweep ? trials * kHopEpochs : trials;
    bool wroteFailure = false;
    for (int trial = 0; trial < summary.trials; ++trial) {
        const uint64_t trialSeed = seed
            ^ (0x9e3779b97f4a7c15ULL * static_cast<uint64_t>(trial + 1));
        std::mt19937_64 random(trialSeed);
        Packet sent;
        sent.type = PacketType::Data;
        sent.profile = profile.id;
        sent.session = static_cast<uint32_t>(random());
        sent.sequence = static_cast<uint16_t>(trial + 1);
        sent.acknowledgement = static_cast<uint16_t>(trial);
        sent.payload.resize(payloadBytes);
        for (uint8_t& byte : sent.payload)
            byte = static_cast<uint8_t>(random());
        const uint8_t epoch = epochSweep
            ? static_cast<uint8_t>(trial / trials)
            : (epochSpecified ? static_cast<uint8_t>(requestedEpoch)
                              : static_cast<uint8_t>(random() % kHopEpochs));
        ++summary.epochTrials[epoch];
        const std::vector<float> transmitted = modulate(identity, sent,
            profile, epoch);

        std::vector<float> collision;
        if (model.collisionGain != 0.0) {
            Packet other = sent;
            other.session ^= 0xa5a55a5aU;
            for (uint8_t& byte : other.payload)
                byte = static_cast<uint8_t>(random());
            collision = modulate(identity, other, profile,
                static_cast<uint8_t>((epoch + 3) % kHopEpochs));
        }
        std::vector<float> received = applyChannel(transmitted, collision,
            model, random);
        if (trial == 0 && !firstCapture.empty())
            writeWav(firstCapture, received);
        DecodeResult decoded = demodulate(received, identity, profile);
        if (!decoded.acquired) {
            ++summary.acquisitionFailures;
        } else if (!decoded.valid) {
            if (decoded.error.find("incomplete") != std::string::npos)
                ++summary.incompleteFailures;
            else if (decoded.error.find("header") != std::string::npos)
                ++summary.headerFailures;
            else if (decoded.error == "erasure decode failed")
                ++summary.erasureFailures;
            else
                ++summary.integrityFailures;
        }
        if (decoded.acquired)
            ++summary.acquired;
        if (decoded.acquired)
            ++summary.epochAcquired[epoch];
        summary.ambiguousNibbles += decoded.ambiguousNibbles;
        summary.erasureCorrections += decoded.erasureCorrections;
        summary.crcAidedCorrections += decoded.crcAidedCorrections;
        summary.epochAmbiguousNibbles[epoch] += decoded.ambiguousNibbles;
        summary.epochErasureCorrections[epoch]
            += decoded.erasureCorrections;
        if (decoded.valid) {
            ++summary.valid;
            if (decoded.packet.session == sent.session
                && decoded.packet.sequence == sent.sequence
                && decoded.packet.payload == sent.payload) {
                ++summary.correct;
                ++summary.epochCorrect[epoch];
            } else if (decoded.packet.session != sent.session) {
                ++summary.foreign;
            } else {
                ++summary.wrongSameSession;
            }
        }
        std::cout << "simulation trial=" << trial
                  << " scenario=" << model.name << " seed=" << trialSeed
                  << " tx_epoch=" << static_cast<unsigned>(epoch)
                  << " rx_epoch=" << static_cast<unsigned>(decoded.hopEpoch)
                  << " acquired=" << (decoded.acquired ? "yes" : "no")
                  << " valid=" << (decoded.valid ? "yes" : "no")
                  << " correct="
                  << (decoded.valid && decoded.packet.session == sent.session
                      && decoded.packet.payload == sent.payload ? "yes" : "no")
                  << " preamble=" << decoded.preambleMatches << "/"
                  << kPreambleSymbols << " timing_scale=" << std::fixed
                  << std::setprecision(4) << decoded.timingScale
                  << " ambiguous_nibbles=" << decoded.ambiguousNibbles
                  << " erasure_repairs=" << decoded.erasureCorrections
                  << " crc_repairs=" << decoded.crcAidedCorrections;
        if (!decoded.error.empty())
            std::cout << " error=\"" << decoded.error << '"';
        if (!decoded.valid && !decoded.decodedBytes.empty()) {
            const std::vector<uint8_t> expected = serializePacket(sent);
            std::cout << " byte_differences=";
            bool first = true;
            const size_t compared = std::min(expected.size(),
                decoded.decodedBytes.size());
            for (size_t index = 0; index < compared; ++index) {
                if (expected[index] == decoded.decodedBytes[index])
                    continue;
                if (!first)
                    std::cout << ',';
                first = false;
                std::cout << index << ':' << std::hex
                          << static_cast<unsigned>(expected[index]) << '>'
                          << static_cast<unsigned>(decoded.decodedBytes[index])
                          << std::dec;
            }
            if (expected.size() != decoded.decodedBytes.size()) {
                if (!first)
                    std::cout << ',';
                std::cout << "size:" << expected.size() << '>'
                          << decoded.decodedBytes.size();
            }
        }
        std::cout << '\n';
        if (!decoded.valid && !failureCapture.empty() && !wroteFailure) {
            writeWav(failureCapture, received);
            wroteFailure = true;
        }
    }
    const double rate = static_cast<double>(summary.correct) / summary.trials;
    const double requiredMinimum = expectedMinimum >= 0.0
        ? std::max(model.minimumCorrectRate, expectedMinimum)
        : model.minimumCorrectRate;
    std::cout << "simulation summary scenario=" << model.name
              << " seed=" << seed << " trials=" << summary.trials
              << " acquired=" << summary.acquired
              << " valid=" << summary.valid << " correct=" << summary.correct
              << " foreign=" << summary.foreign
              << " wrong_same_session=" << summary.wrongSameSession
              << " avg_ambiguous_nibbles=" << std::fixed
              << std::setprecision(2)
              << static_cast<double>(summary.ambiguousNibbles) / summary.trials
              << " avg_erasure_repairs="
              << static_cast<double>(summary.erasureCorrections) / summary.trials
              << " avg_crc_repairs="
              << static_cast<double>(summary.crcAidedCorrections) / summary.trials
              << " fail_acquisition=" << summary.acquisitionFailures
              << " fail_incomplete=" << summary.incompleteFailures
              << " fail_header=" << summary.headerFailures
              << " fail_erasure=" << summary.erasureFailures
              << " fail_integrity=" << summary.integrityFailures
              << " correct_rate=" << std::fixed << std::setprecision(3)
              << rate << " required_min=" << requiredMinimum;
    if (expectedMaximum >= 0.0)
        std::cout << " required_max=" << expectedMaximum;
    std::cout << '\n';
    if (epochSweep) {
        for (int epoch = 0; epoch < kHopEpochs; ++epoch) {
            const int count = summary.epochTrials[epoch];
            std::cout << "simulation epoch_summary scenario=" << model.name
                      << " epoch=" << epoch << " trials=" << count
                      << " acquired=" << summary.epochAcquired[epoch]
                      << " correct=" << summary.epochCorrect[epoch]
                      << " correct_rate=" << std::fixed
                      << std::setprecision(3)
                      << static_cast<double>(summary.epochCorrect[epoch])
                          / count
                      << " avg_ambiguous_nibbles=" << std::setprecision(2)
                      << static_cast<double>(
                          summary.epochAmbiguousNibbles[epoch]) / count
                      << " avg_erasure_repairs="
                      << static_cast<double>(
                          summary.epochErasureCorrections[epoch]) / count
                      << '\n';
        }
    }
    return summary.wrongSameSession == 0 && rate >= requiredMinimum
        && (expectedMaximum < 0.0 || rate <= expectedMaximum);
}

bool runSimulation(const Options& options, const Profile& profile)
{
    if (options.epochSweep && options.epochSpecified)
        throw std::runtime_error("--epoch and --epoch-sweep are exclusive");
    const std::vector<std::string> regression = {
        "clean", "clock-drift", "stream-mild"};
    const std::vector<std::string> all = {
        "clean", "clock-drift", "stream-mild", "haiku-usb",
        "phone-narrowband", "collision", "wonderboom-to-windows",
        "windows-to-yeti", "macbook-to-windows",
        "macbook-to-windows-20260818", "windows-to-macbook"};
    const std::vector<std::string>* names = nullptr;
    if (options.scenario == "regression")
        names = &regression;
    else if (options.scenario == "all")
        names = &all;
    bool passed = true;
    if (names != nullptr) {
        for (size_t index = 0; index < names->size(); ++index) {
            passed = runSimulationScenario(channelModelByName((*names)[index]),
                profile, options.seed + index, options.trials,
                options.payloadBytes, "", options.epochSweep,
                options.epochSpecified, options.hopEpoch,
                options.expectCorrectAtLeast,
                options.expectCorrectAtMost, options.captureFirstPath)
                && passed;
        }
    } else {
        passed = runSimulationScenario(channelModelByName(options.scenario),
            profile, options.seed, options.trials, options.payloadBytes,
            options.capturePath, options.epochSweep,
            options.epochSpecified, options.hopEpoch,
            options.expectCorrectAtLeast,
            options.expectCorrectAtMost, options.captureFirstPath);
    }
    return passed;
}

struct Endpoint {
    std::string host;
    std::string port;
};

Endpoint parseEndpoint(const std::string& value)
{
    const size_t colon = value.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 == value.size())
        throw std::runtime_error("endpoint must be HOST:PORT: " + value);
    return {value.substr(0, colon), value.substr(colon + 1)};
}

#ifdef _WIN32
class WinsockSystem {
public:
    WinsockSystem()
    {
        WSADATA data = {};
        const int error = WSAStartup(MAKEWORD(2, 2), &data);
        if (error != 0)
            throw std::runtime_error("Winsock startup failed: "
                + std::to_string(error));
    }
    ~WinsockSystem() { WSACleanup(); }
};
#endif

void closeSocket(SocketHandle socketFd)
{
#ifdef _WIN32
    closesocket(socketFd);
#else
    close(socketFd);
#endif
}

SocketHandle openTcpConnection(const std::string& address)
{
#ifdef _WIN32
    static WinsockSystem winsock;
#endif
    const Endpoint endpoint = parseEndpoint(address);
    addrinfo hints = {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* results = nullptr;
    const int lookup = getaddrinfo(endpoint.host.c_str(), endpoint.port.c_str(),
        &hints, &results);
    if (lookup != 0) {
#ifdef _WIN32
        throw std::runtime_error("target lookup failed: "
            + std::to_string(lookup));
#else
        throw std::runtime_error(std::string("target lookup failed: ")
            + gai_strerror(lookup));
#endif
    }
    SocketHandle socketFd = kInvalidSocket;
    for (addrinfo* item = results; item != nullptr; item = item->ai_next) {
        socketFd = socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (socketFd != kInvalidSocket
            && connect(socketFd, item->ai_addr, item->ai_addrlen) == 0)
            break;
        if (socketFd != kInvalidSocket)
            closeSocket(socketFd);
        socketFd = kInvalidSocket;
    }
    freeaddrinfo(results);
    if (socketFd == kInvalidSocket)
        throw std::runtime_error("cannot connect TCP target: " + address);
    return socketFd;
}

std::vector<uint8_t> readTcp(SocketHandle socketFd, size_t maximum,
    int waitMilliseconds, bool& closed)
{
    closed = false;
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(socketFd, &readable);
    timeval timeout = {};
    timeout.tv_sec = waitMilliseconds / 1000;
    timeout.tv_usec = (waitMilliseconds % 1000) * 1000;
#ifdef _WIN32
    const int ready = select(0, &readable, nullptr, nullptr, &timeout);
#else
    const int ready = select(socketFd + 1, &readable, nullptr, nullptr,
        &timeout);
#endif
    if (ready < 0)
        throw std::runtime_error("TCP select failed");
    if (ready == 0)
        return {};
    std::vector<uint8_t> data(maximum);
#ifdef _WIN32
    const int received = recv(socketFd,
        reinterpret_cast<char*>(data.data()), static_cast<int>(data.size()), 0);
#else
    const ssize_t received = read(socketFd, data.data(), data.size());
#endif
    if (received < 0)
        throw std::runtime_error("TCP receive failed");
    if (received == 0) {
        closed = true;
        return {};
    }
    data.resize(static_cast<size_t>(received));
    return data;
}

void writeTcp(SocketHandle socketFd, const std::vector<uint8_t>& data)
{
    size_t position = 0;
    while (position < data.size()) {
#ifdef _WIN32
        const int written = send(socketFd,
            reinterpret_cast<const char*>(data.data() + position),
            static_cast<int>(data.size() - position), 0);
#else
        const ssize_t written = write(socketFd, data.data() + position,
            data.size() - position);
#endif
        if (written <= 0)
            throw std::runtime_error("TCP send failed");
        position += static_cast<size_t>(written);
    }
}

std::vector<uint8_t> readStdio(int fd, size_t maximum,
    int waitMilliseconds, bool& closed)
{
#ifdef _WIN32
    closed = false;
    const intptr_t native = _get_osfhandle(fd);
    if (native == -1)
        throw std::runtime_error("invalid proxy input handle");
    const HANDLE handle = reinterpret_cast<HANDLE>(native);
    const auto deadline = Clock::now()
        + std::chrono::milliseconds(waitMilliseconds);
    DWORD available = 0;
    while (true) {
        if (!PeekNamedPipe(handle, nullptr, 0, nullptr, &available, nullptr)) {
            const DWORD error = GetLastError();
            if (error == ERROR_BROKEN_PIPE) {
                closed = true;
                return {};
            }
            throw std::runtime_error("proxy input poll failed: "
                + std::to_string(error));
        }
        if (available > 0)
            break;
        if (Clock::now() >= deadline)
            return {};
        Sleep(10);
    }
    std::vector<uint8_t> data(std::min<size_t>(maximum, available));
    const int received = _read(fd, data.data(),
        static_cast<unsigned>(data.size()));
    if (received < 0)
        throw std::runtime_error("proxy input read failed");
    if (received == 0) {
        closed = true;
        return {};
    }
    data.resize(static_cast<size_t>(received));
    return data;
#else
    return readTcp(fd, maximum, waitMilliseconds, closed);
#endif
}

void writeStdio(int fd, const std::vector<uint8_t>& data)
{
    size_t position = 0;
    while (position < data.size()) {
#ifdef _WIN32
        const int written = _write(fd, data.data() + position,
            static_cast<unsigned>(data.size() - position));
#else
        const ssize_t written = write(fd, data.data() + position,
            data.size() - position);
#endif
        if (written <= 0)
            throw std::runtime_error("proxy output write failed");
        position += static_cast<size_t>(written);
    }
}

void configureProxyStdio()
{
#ifdef _WIN32
    if (_setmode(0, _O_BINARY) == -1 || _setmode(1, _O_BINARY) == -1)
        throw std::runtime_error("cannot enable binary proxy stdio");
#endif
}

void transmitPacket(DuplexAudio& audio, const std::string& peer,
    const Packet& packet, const Profile& profile)
{
    static std::atomic<uint32_t> nextEpoch {std::random_device{}()};
    const uint8_t epoch = static_cast<uint8_t>(
        nextEpoch.fetch_add(1) % kHopEpochs);
    const std::vector<float> waveform = modulate(peer, packet, profile,
        epoch);
    std::cerr << "tx type=" << static_cast<unsigned>(packet.type)
              << " seq=" << packet.sequence << " ack="
              << packet.acknowledgement << " bytes=" << packet.payload.size()
              << " profile=" << profile.name << " epoch="
              << static_cast<unsigned>(epoch) << " duration=" << std::fixed
              << std::setprecision(2) << waveform.size() / kSampleRate << "s\n";
    audio.clearCapture();
    audio.play(waveform);
    audio.clearCapture();
}

DecodeResult receivePacket(DuplexAudio& audio, const std::string& identity,
    const Profile& profile, double timeout,
    bool returnIrrecoverable = true)
{
    // Stop-and-wait cannot make progress after a complete corrupt frame until
    // the caller retransmits. Return that failure as soon as two decode passes
    // agree it is irrecoverable instead of idling until the outer timeout.
    DecodeResult result = receiveOne(audio, identity, profile, timeout, true,
        returnIrrecoverable);
    if (result.valid) {
        std::cerr << "rx type=" << static_cast<unsigned>(result.packet.type)
                  << " seq=" << result.packet.sequence << " ack="
                  << result.packet.acknowledgement << " bytes="
                  << result.packet.payload.size() << " profile="
                  << profile.name << '\n';
    }
    return result;
}

uint32_t randomSession()
{
    return static_cast<uint32_t>(std::random_device{}());
}

struct NegotiatedLink {
    std::string peer;
    uint32_t session = 0;
    const Profile* txProfile = &kProfiles[0];
    const Profile* rxProfile = &kProfiles[0];
};

NegotiatedLink initiateLink(DuplexAudio& audio, const std::string& identity,
    const std::string& peer, const Profile& requestedTx,
    const Profile& requestedRx)
{
    const Profile& bootstrap = kProfiles[0];
    NegotiatedLink link;
    link.peer = peer;
    link.session = randomSession();

    Packet hello;
    hello.type = PacketType::Hello;
    hello.profile = bootstrap.id;
    hello.session = link.session;
    hello.payload.assign(identity.begin(), identity.end());
    hello.payload.push_back(0);
    hello.payload.push_back(requestedTx.id);
    hello.payload.push_back(requestedRx.id);

    DecodeResult reply;
    for (int attempt = 1; attempt <= 4; ++attempt) {
        // If the listener decoded a bootstrap HELLO but its acknowledgement
        // was lost, it has already moved to the requested receive profile.
        // Alternate profiles so attempts 2/4 are legible in that state while
        // attempts 1/3 still recover a genuinely lost initial HELLO.
        const Profile& helloProfile = attempt % 2 == 1
            ? bootstrap : requestedTx;
        hello.profile = helloProfile.id;
        std::cerr << "link hello attempt=" << attempt
                  << " profile=" << helloProfile.name << '\n';
        transmitPacket(audio, peer, hello, helloProfile);
        // Control replies use the stronger three-copy bootstrap profile. The
        // selected asymmetric data profiles remain encoded in the payload.
        reply = receivePacket(audio, identity, bootstrap, 55.0);
        if (reply.valid && reply.packet.type == PacketType::HelloAck
            && reply.packet.session == link.session
            && reply.packet.payload.size() >= 2)
            break;
    }
    if (!reply.valid || reply.packet.type != PacketType::HelloAck)
        throw std::runtime_error("link bootstrap acknowledgement failed");
    const Profile& txCandidate = profileById(reply.packet.payload[0]);
    const Profile& rxCandidate = profileById(reply.packet.payload[1]);
    link.txProfile = &txCandidate;
    link.rxProfile = &rxCandidate;

    std::cerr << "link synchronized tx_profile=" << link.txProfile->name
              << " rx_profile=" << link.rxProfile->name << '\n';
    return link;
}

NegotiatedLink acceptLink(DuplexAudio& audio, const std::string& identity)
{
    const Profile& bootstrap = kProfiles[0];
    // A listener has no established peer yet, so a corrupt or unrelated frame
    // is not a reason to terminate. Keep the rolling receiver alive for a
    // later bootstrap retry until the outer rendezvous deadline.
    DecodeResult hello = receivePacket(audio, identity, bootstrap, 300.0,
        false);
    if (!hello.valid || hello.packet.type != PacketType::Hello
        || hello.packet.payload.size() < 4)
        throw std::runtime_error("did not receive a valid link hello");
    const auto separator = std::find(hello.packet.payload.begin(),
        hello.packet.payload.end(), 0);
    if (separator == hello.packet.payload.end()
        || hello.packet.payload.end() - separator < 3)
        throw std::runtime_error(
            "hello does not contain peer identity/tx/rx profiles");
    NegotiatedLink link;
    link.peer.assign(hello.packet.payload.begin(), separator);
    link.session = hello.packet.session;
    const Profile& rxCandidate = profileById(*(separator + 1));
    const Profile& txCandidate = profileById(*(separator + 2));

    Packet acknowledgement;
    acknowledgement.type = PacketType::HelloAck;
    acknowledgement.profile = bootstrap.id;
    acknowledgement.session = link.session;
    acknowledgement.payload = {rxCandidate.id, txCandidate.id};
    transmitPacket(audio, link.peer, acknowledgement, bootstrap);
    link.rxProfile = &rxCandidate;
    link.txProfile = &txCandidate;

    std::cerr << "link accepted peer=" << link.peer << " tx_profile="
              << link.txProfile->name << " rx_profile="
              << link.rxProfile->name << '\n';
    return link;
}

void runInitiatorTransport(DuplexAudio& audio, int inputFd, int outputFd,
    const std::string& identity, const NegotiatedLink& link, size_t chunkSize)
{
    uint16_t transmitSequence = 1;
    uint16_t receivedSequence = 0;
    while (true) {
        bool closed = false;
        std::vector<uint8_t> outbound = readStdio(inputFd, chunkSize, 500,
            closed);
        Packet packet;
        packet.type = closed ? PacketType::Close
            : outbound.empty() ? PacketType::Poll : PacketType::Data;
        packet.profile = link.txProfile->id;
        packet.session = link.session;
        packet.sequence = transmitSequence;
        packet.acknowledgement = receivedSequence;
        packet.payload = std::move(outbound);
        // An empty DATA frame previously received only the minimum parity and
        // was markedly less reliable than the payload-bearing frames around
        // it. POLL padding is acoustic protection only: the listener ignores
        // it instead of writing it into the SSH byte stream.
        if (packet.type == PacketType::Poll)
            packet.payload.assign(chunkSize, 0);

        DecodeResult reply;
        bool acknowledged = false;
        for (int attempt = 1; attempt <= kHopEpochs; ++attempt) {
            transmitPacket(audio, link.peer, packet, *link.txProfile);
            reply = receivePacket(audio, identity, *link.rxProfile, 110.0);
            if (reply.valid && reply.packet.session == link.session
                && reply.packet.acknowledgement == transmitSequence) {
                acknowledged = true;
                break;
            }
            std::cerr << "transport retry seq=" << transmitSequence
                      << " attempt=" << attempt << '\n';
        }
        if (!acknowledged)
            throw std::runtime_error("acoustic transport retry limit reached");
        if (reply.packet.sequence == static_cast<uint16_t>(receivedSequence + 1)) {
            if (reply.packet.type == PacketType::Data)
                writeStdio(outputFd, reply.packet.payload);
            receivedSequence = reply.packet.sequence;
        }
        ++transmitSequence;
        if (closed || reply.packet.type == PacketType::Close)
            return;
    }
}

void runListenerTransport(DuplexAudio& audio, const std::string& targetAddress,
    const std::string& identity, const NegotiatedLink& link,
    double turnaroundGuard, size_t chunkSize)
{
    if (turnaroundGuard < 0.0 || turnaroundGuard > 10.0)
        throw std::runtime_error("turnaround guard must be in 0..10 seconds");
    auto transmitReply = [&](const Packet& packet, const Profile& profile) {
        if (turnaroundGuard > 0.0)
            std::this_thread::sleep_for(
                std::chrono::duration<double>(turnaroundGuard));
        transmitPacket(audio, link.peer, packet, profile);
    };
    SocketHandle tcp = kInvalidSocket;
    uint16_t expectedSequence = 1;
    uint16_t transmitSequence = 1;
    Packet cachedReply;
    bool haveCachedReply = false;
    while (true) {
        // Reset the listener window shortly before the initiator's 110-second
        // acknowledgement timeout. A retry then arrives in a fresh capture
        // instead of being appended behind an irrecoverable earlier frame.
        DecodeResult incoming = receivePacket(audio, identity, *link.rxProfile,
            100.0);
        if (!incoming.valid || incoming.packet.session != link.session)
            continue;
        if (incoming.packet.type == PacketType::Hello) {
            // HELLO/ACK is idempotent. If the first ACK crossed a timeout and
            // collided with a repeated HELLO, acknowledge the retry even
            // though the listener has already established the acoustic link.
            Packet helloAck;
            helloAck.type = PacketType::HelloAck;
            helloAck.profile = kProfiles[0].id;
            helloAck.session = link.session;
            helloAck.payload = {link.rxProfile->id, link.txProfile->id};
            transmitReply(helloAck, kProfiles[0]);
            continue;
        }
        if (incoming.packet.type == PacketType::Probe) {
            // Profile negotiation is also idempotent. The initiator may have
            // missed the first fast-profile acknowledgement and will retry
            // the same probe with a different hop epoch.
            Packet probeAck;
            probeAck.type = PacketType::ProbeAck;
            probeAck.profile = link.txProfile->id;
            probeAck.session = link.session;
            probeAck.payload = incoming.packet.payload;
            transmitReply(probeAck, *link.txProfile);
            continue;
        }
        if (incoming.packet.sequence
            == static_cast<uint16_t>(expectedSequence - 1)
            && haveCachedReply) {
            transmitReply(cachedReply, *link.txProfile);
            continue;
        }
        if (incoming.packet.sequence != expectedSequence)
            continue;
        if (tcp == kInvalidSocket) {
            tcp = openTcpConnection(targetAddress);
            std::cerr << "connected target=" << targetAddress << '\n';
        }
        bool peerClosed = incoming.packet.type == PacketType::Close;
        if (incoming.packet.type == PacketType::Data)
            writeTcp(tcp, incoming.packet.payload);
        bool localClosed = false;
        std::vector<uint8_t> response = readTcp(tcp, chunkSize, 800,
            localClosed);
        cachedReply = Packet{};
        cachedReply.type = localClosed ? PacketType::Close : PacketType::Data;
        cachedReply.profile = link.txProfile->id;
        cachedReply.session = link.session;
        cachedReply.sequence = transmitSequence++;
        cachedReply.acknowledgement = incoming.packet.sequence;
        cachedReply.payload = std::move(response);
        haveCachedReply = true;
        transmitReply(cachedReply, *link.txProfile);
        ++expectedSequence;
        if (peerClosed || localClosed) {
            closeSocket(tcp);
            return;
        }
    }
}

void usage(const char* name)
{
    std::cerr
        << "usage:\n"
        << "  " << name << " list-devices\n"
        << "  " << name << " identity [--identity ID] [--identity-file PATH]\n"
        << "  " << name << " self-test\n"
        << "  " << name << " simulate [--scenario NAME] [--seed N]"
           " [--trials N] [--payload-bytes N] [--profile NAME]"
           " [--epoch N|--epoch-sweep] [--capture FAILURE.wav]"
           " [--capture-first RECEIVED.wav]"
           " [--expect-correct-at-least RATE]"
           " [--expect-correct-at-most RATE]\n"
        << "  " << name << " decode --capture WAV [--identity ID]"
           " [--profile NAME]\n"
        << "  " << name << " send --peer ID [--profile NAME] [--message TEXT]"
           " [--epoch 0..7] [--session N] [--capture TRANSMITTED.wav]\n"
        << "  " << name << " receive [--identity ID] [--profile NAME]\n"
        << "  " << name << " bridge-listen [--target HOST:PORT]"
           " [--profile NAME] [--turnaround-guard SEC]"
           " [--tx-chunk-bytes N]\n"
        << "  " << name << " proxy-connect --peer ID [--profile NAME]"
           " [--tx-profile NAME] [--rx-profile NAME]"
           " [--tx-chunk-bytes N]\n"
        << "audio options: --input NAME|INDEX --output NAME|INDEX --timeout SEC"
           " --capture PATH\n";
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc < 2) {
            usage(argv[0]);
            return 2;
        }
        const std::string command = argv[1];
        if (command == "list-devices") {
            listDevices();
            return 0;
        }
        if (command == "self-test") {
            runSelfTest();
            return 0;
        }
        const Options options = parseOptions(argc, argv, 2);
        if (command == "identity") {
            std::cout << loadOrCreateIdentity(options.identity,
                options.identityFile) << '\n';
            return 0;
        }
        const Profile& profile = profileByName(options.profile);
        const Profile& txProfile = options.txProfile.empty() ? profile
            : profileByName(options.txProfile);
        const Profile& rxProfile = options.rxProfile.empty() ? profile
            : profileByName(options.rxProfile);
        if (command == "simulate")
            return runSimulation(options, profile) ? 0 : 1;
        if (command == "bridge-listen") {
            const size_t txChunkBytes = options.txChunkBytes == 0
                ? kListenerPayloadBytes : options.txChunkBytes;
            if (txChunkBytes > kMaxPayloadBytes)
                throw std::runtime_error("tx chunk size must be in 1..96");
            const std::string identity = loadOrCreateIdentity(options.identity,
                options.identityFile);
            std::cerr << "bridge listener identity=" << identity
                      << " target=" << options.targetAddress
                      << " preferred_profile=" << profile.name << '\n';
            DuplexAudio audio(options.inputDevice, options.outputDevice);
            NegotiatedLink link = acceptLink(audio, identity);
            runListenerTransport(audio, options.targetAddress, identity, link,
                options.turnaroundGuard, txChunkBytes);
            return 0;
        }
        if (command == "proxy-connect") {
            if (options.peer.empty())
                throw std::runtime_error("proxy-connect requires --peer ID");
            const size_t txChunkBytes = options.txChunkBytes == 0
                ? kMaxPayloadBytes : options.txChunkBytes;
            if (txChunkBytes > kMaxPayloadBytes)
                throw std::runtime_error("tx chunk size must be in 1..96");
            const std::string identity = loadOrCreateIdentity(options.identity,
                options.identityFile);
            std::cerr << "stdio proxy identity=" << identity
                      << " peer=" << options.peer
                      << " requested_tx_profile=" << txProfile.name
                      << " requested_rx_profile=" << rxProfile.name << '\n';
            configureProxyStdio();
            DuplexAudio audio(options.inputDevice, options.outputDevice);
            NegotiatedLink link = initiateLink(audio, identity, options.peer,
                txProfile, rxProfile);
            runInitiatorTransport(audio, 0, 1, identity, link, txChunkBytes);
            return 0;
        }
        if (command == "decode") {
            if (options.capturePath.empty())
                throw std::runtime_error("decode requires --capture WAV");
            const std::string identity = loadOrCreateIdentity(options.identity,
                options.identityFile);
            DecodeResult result = demodulate(readWav(options.capturePath),
                identity, profile);
            printDecode(result, profile);
            return result.valid ? 0 : 1;
        }
        if (command == "send") {
            if (options.peer.empty())
                throw std::runtime_error("send requires --peer ID");
            if (options.hopEpoch < 0 || options.hopEpoch >= kHopEpochs)
                throw std::runtime_error("send epoch must be in 0..7");
            DuplexAudio audio(options.inputDevice, options.outputDevice);
            Packet packet;
            packet.type = PacketType::Probe;
            packet.profile = profile.id;
            packet.session = options.sessionSpecified
                ? options.session
                : static_cast<uint32_t>(std::random_device{}());
            packet.payload.assign(options.message.begin(), options.message.end());
            const std::vector<float> waveform = modulate(options.peer,
                packet, profile, static_cast<uint8_t>(options.hopEpoch));
            std::cerr << "sending receiver=" << options.peer
                      << " profile=" << profile.name
                      << " epoch=" << options.hopEpoch
                      << " symbols="
                      << makeSymbols(options.peer,
                             addErasureParity(serializePacket(packet),
                                 parityBytesFor(profile, packet.payload.size())),
                             profile)
                             .physicalTones.size()
                      << " duration=" << std::fixed << std::setprecision(2)
                      << waveform.size() / kSampleRate << "s\n";
            if (!options.capturePath.empty())
                writeWav(options.capturePath, waveform);
            audio.play(waveform);
            std::cout << "sent session=" << packet.session << '\n';
            return 0;
        }
        if (command == "receive") {
            const std::string identity = loadOrCreateIdentity(options.identity,
                options.identityFile);
            std::cerr << "listening identity=" << identity
                      << " profile=" << profile.name << '\n';
            DuplexAudio audio(options.inputDevice, options.outputDevice);
            DecodeResult result = receiveOne(audio, identity, profile,
                options.timeout, false);
            if (!options.capturePath.empty())
                writeWav(options.capturePath, audio.captureSnapshot(90.0));
            if (!result.valid)
                throw std::runtime_error(result.error);
            std::cout << "received session=" << result.packet.session
                      << " sequence=" << result.packet.sequence
                      << " payload=\""
                      << std::string(result.packet.payload.begin(),
                             result.packet.payload.end())
                      << "\"\n";
            return 0;
        }
        usage(argv[0]);
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
}
