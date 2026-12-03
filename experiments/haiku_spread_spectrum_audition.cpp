// Short spread-spectrum listening comparison for Haiku's raw USB audio device.
//
// The three sections are:
//   1. 16-ary cyclic chirp spread spectrum at 25 raw bit/s.
//   2. 16-ary cyclic chirp spread spectrum at 100 raw bit/s.
//   3. Direct-sequence spread spectrum at 37.5 raw bit/s.
//
// This is a sound audition, not a decoder or a link-throughput test.
//
// Compile on Haiku:
//   g++ -std=c++17 -O2 \
//     -I/boot/system/develop/headers \
//     -I/boot/system/develop/headers/private \
//     haiku_spread_spectrum_audition.cpp \
//     -o haiku_spread_spectrum_audition

#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <vector>

#include <private/audio/hmulti_audio.h>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kSampleRate = 48000;
constexpr double kCssAmplitude = 0.025;
constexpr double kDsssAmplitude = 0.018;

uint32_t
xorshift32(uint32_t& state)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

double
streamEnvelope(size_t frame, size_t frameCount)
{
	const size_t rampFrames = static_cast<size_t>(0.050 * kSampleRate);
	if (frame < rampFrames)
		return 0.5 - 0.5 * cos(kPi * frame / rampFrames);
	if (frame + rampFrames >= frameCount)
		return 0.5 - 0.5
			* cos(kPi * (frameCount - 1 - frame) / rampFrames);
	return 1.0;
}

void
appendSilence(std::vector<int16_t>& samples, double seconds)
{
	samples.insert(samples.end(), static_cast<size_t>(seconds * kSampleRate), 0);
}

void
appendCyclicChirpStream(std::vector<int16_t>& samples, double symbolSeconds,
	double durationSeconds, uint32_t seed)
{
	constexpr double kLowFrequency = 600.0;
	constexpr double kBandwidth = 2200.0;
	constexpr int kAlphabetSize = 16;

	const int symbolFrames
		= static_cast<int>(symbolSeconds * kSampleRate + 0.5);
	const int symbolCount
		= static_cast<int>(durationSeconds / symbolSeconds + 0.5);
	const size_t streamFrames
		= static_cast<size_t>(symbolFrames) * symbolCount;
	double phase = 0.0;

	for (int symbol = 0; symbol < symbolCount; ++symbol) {
		const int cyclicShift = xorshift32(seed) & (kAlphabetSize - 1);
		for (int frame = 0; frame < symbolFrames; ++frame) {
			double chirpPosition
				= static_cast<double>(frame) / symbolFrames
					+ static_cast<double>(cyclicShift) / kAlphabetSize;
			chirpPosition -= floor(chirpPosition);
			const double frequency
				= kLowFrequency + kBandwidth * chirpPosition;
			phase += 2.0 * kPi * frequency / kSampleRate;

			const size_t streamFrame
				= static_cast<size_t>(symbol) * symbolFrames + frame;
			const double sample
				= 32767.0 * kCssAmplitude
					* streamEnvelope(streamFrame, streamFrames) * sin(phase);
			samples.push_back(static_cast<int16_t>(sample));
		}
	}

	fprintf(stderr,
		"css symbol_ms=%.1f alphabet=%d raw_bps=%.1f "
		"band=600-2800Hz duration=%.3f peak=%.3f\n",
		1000.0 * symbolFrames / kSampleRate, kAlphabetSize,
		4.0 * kSampleRate / symbolFrames,
		static_cast<double>(streamFrames) / kSampleRate, kCssAmplitude);
}

void
appendDirectSequenceStream(std::vector<int16_t>& samples,
	double durationSeconds)
{
	constexpr double kCarrierFrequency = 1700.0;
	constexpr int kChipFrames = 40;
	constexpr int kChipsPerBit = 32;
	constexpr int kTransitionFrames = 8;

	const size_t streamFrames
		= static_cast<size_t>(durationSeconds * kSampleRate);
	const size_t chipCount = streamFrames / kChipFrames;
	uint32_t pnState = 0x51eada7a;
	uint32_t dataState = 0xd1555eed;
	double carrierPhase = 0.0;
	double previousChip = 1.0;

	for (size_t chip = 0; chip < chipCount; ++chip) {
		if (chip % kChipsPerBit == 0)
			xorshift32(dataState);
		const bool dataBit = ((dataState >> 7) & 1) != 0;
		const bool pnBit = (xorshift32(pnState) & 1) != 0;
		const double targetChip = dataBit == pnBit ? 1.0 : -1.0;

		for (int frame = 0; frame < kChipFrames; ++frame) {
			double chipValue = targetChip;
			if (frame < kTransitionFrames) {
				const double mix = 0.5 - 0.5
					* cos(kPi * (frame + 1) / kTransitionFrames);
				chipValue = previousChip
					+ (targetChip - previousChip) * mix;
			}
			carrierPhase
				+= 2.0 * kPi * kCarrierFrequency / kSampleRate;
			const size_t streamFrame = chip * kChipFrames + frame;
			const double sample
				= 32767.0 * kDsssAmplitude * chipValue
					* streamEnvelope(streamFrame,
						chipCount * kChipFrames)
					* sin(carrierPhase);
			samples.push_back(static_cast<int16_t>(sample));
		}
		previousChip = targetChip;
	}

	const double chipRate
		= static_cast<double>(kSampleRate) / kChipFrames;
	fprintf(stderr,
		"dsss carrier=1700Hz chip_rate=%.1f chips_per_bit=%d "
		"raw_bps=%.1f duration=%.3f peak=%.3f\n",
		chipRate, kChipsPerBit, chipRate / kChipsPerBit,
		static_cast<double>(chipCount * kChipFrames) / kSampleRate,
		kDsssAmplitude);
}

std::vector<int16_t>
makeAudition()
{
	std::vector<int16_t> samples;
	appendSilence(samples, 1.25);
	appendCyclicChirpStream(samples, 0.160, 4.8, 0xc5512500);
	appendSilence(samples, 1.50);
	appendCyclicChirpStream(samples, 0.040, 4.8, 0xc5510100);
	appendSilence(samples, 1.50);
	appendDirectSequenceStream(samples, 4.8);
	appendSilence(samples, 1.00);
	fprintf(stderr, "total_duration=%.3f sample_rate=%d\n",
		static_cast<double>(samples.size()) / kSampleRate, kSampleRate);
	return samples;
}

bool
writeRaw(const char* path, const std::vector<int16_t>& samples)
{
	FILE* file = fopen(path, "wb");
	if (file == nullptr) {
		perror("fopen raw output");
		return false;
	}
	const size_t written
		= fwrite(samples.data(), sizeof(samples[0]), samples.size(), file);
	const bool ok = written == samples.size() && fclose(file) == 0;
	if (!ok)
		perror("write raw output");
	return ok;
}

bool
configureDevice(int fd, int& outputChannelCount, int& inputChannelCount)
{
	constexpr int kMaxChannels = 64;
	multi_channel_info channels[kMaxChannels] = {};
	multi_description description = {};
	description.info_size = sizeof(description);
	description.request_channel_count = kMaxChannels;
	description.channels = channels;
	if (ioctl(fd, B_MULTI_GET_DESCRIPTION, &description,
			sizeof(description)) < 0) {
		perror("B_MULTI_GET_DESCRIPTION");
		return false;
	}
	outputChannelCount = description.output_channel_count;
	inputChannelCount = description.input_channel_count;

	const int totalChannelCount = outputChannelCount + inputChannelCount;
	std::vector<uchar> enableBits((totalChannelCount + 7) / 8, 0);
	multi_channel_enable enable = {};
	enable.info_size = sizeof(enable);
	enable.enable_bits = enableBits.data();
	if (ioctl(fd, B_MULTI_GET_ENABLED_CHANNELS, &enable,
			sizeof(enable)) < 0) {
		perror("B_MULTI_GET_ENABLED_CHANNELS");
		return false;
	}
	for (int channel = 0; channel < totalChannelCount; ++channel)
		B_SET_CHANNEL(enable.enable_bits, channel, true);
	enable.lock_source = B_MULTI_LOCK_INTERNAL;
	if (ioctl(fd, B_MULTI_SET_ENABLED_CHANNELS, &enable,
			sizeof(enable)) < 0) {
		perror("B_MULTI_SET_ENABLED_CHANNELS");
		return false;
	}

	multi_format_info format = {};
	format.info_size = sizeof(format);
	if (ioctl(fd, B_MULTI_GET_GLOBAL_FORMAT, &format, sizeof(format)) < 0) {
		perror("B_MULTI_GET_GLOBAL_FORMAT");
		return false;
	}
	format.output.rate = B_SR_48000;
	format.output.format = B_FMT_16BIT;
	format.input.rate = B_SR_48000;
	format.input.format = B_FMT_16BIT;
	if (ioctl(fd, B_MULTI_SET_GLOBAL_FORMAT, &format, sizeof(format)) < 0) {
		perror("B_MULTI_SET_GLOBAL_FORMAT");
		return false;
	}
	return true;
}

bool
play(int fd, const std::vector<int16_t>& samples, int outputChannelCount,
	int inputChannelCount)
{
	constexpr int kMaxBuffers = 32;
	constexpr int kMaxChannels = 64;
	buffer_desc playbackDescriptors[kMaxBuffers][kMaxChannels] = {};
	buffer_desc recordDescriptors[kMaxBuffers][kMaxChannels] = {};
	buffer_desc* playbackRows[kMaxBuffers] = {};
	buffer_desc* recordRows[kMaxBuffers] = {};
	for (int i = 0; i < kMaxBuffers; ++i) {
		playbackRows[i] = playbackDescriptors[i];
		recordRows[i] = recordDescriptors[i];
	}

	multi_buffer_list buffers = {};
	buffers.info_size = sizeof(buffers);
	buffers.request_playback_buffers = kMaxBuffers;
	buffers.request_playback_channels = outputChannelCount;
	buffers.playback_buffers = playbackRows;
	buffers.request_record_buffers = kMaxBuffers;
	buffers.request_record_channels = inputChannelCount;
	buffers.record_buffers = recordRows;
	if (ioctl(fd, B_MULTI_GET_BUFFERS, &buffers, sizeof(buffers)) < 0) {
		perror("B_MULTI_GET_BUFFERS");
		return false;
	}

	for (int buffer = 0; buffer < buffers.return_playback_buffers; ++buffer) {
		for (int channel = 0;
			channel < buffers.return_playback_channels; ++channel) {
			for (uint32 frame = 0;
				frame < buffers.return_playback_buffer_size; ++frame) {
				const int16_t zero = 0;
				memcpy(buffers.playback_buffers[buffer][channel].base
						+ frame
							* buffers.playback_buffers[buffer][channel].stride,
					&zero, sizeof(zero));
			}
		}
	}

	size_t nextSample = 0;
	size_t remainingFlushFrames
		= 3 * buffers.return_playback_buffer_size;
	multi_buffer_info exchange = {};
	exchange.info_size = sizeof(exchange);
	exchange.flags = B_MULTI_BUFFER_PLAYBACK;
	int previousPlaybackCycle = -1;

	while (nextSample < samples.size() || remainingFlushFrames > 0) {
		if (ioctl(fd, B_MULTI_BUFFER_EXCHANGE, &exchange,
				sizeof(exchange)) < 0) {
			perror("B_MULTI_BUFFER_EXCHANGE");
			return false;
		}
		if (exchange.playback_buffer_cycle == previousPlaybackCycle)
			continue;
		previousPlaybackCycle = exchange.playback_buffer_cycle;
		const int cycle = (exchange.playback_buffer_cycle - 1
				+ buffers.return_playback_buffers)
			% buffers.return_playback_buffers;

		for (uint32 frame = 0;
			frame < buffers.return_playback_buffer_size; ++frame) {
			int16_t sample = 0;
			if (nextSample < samples.size())
				sample = samples[nextSample++];
			else if (remainingFlushFrames > 0)
				--remainingFlushFrames;
			for (int channel = 0;
				channel < buffers.return_playback_channels; ++channel) {
				memcpy(buffers.playback_buffers[cycle][channel].base
						+ frame
							* buffers.playback_buffers[cycle][channel].stride,
					&sample, sizeof(sample));
			}
		}
	}
	ioctl(fd, B_MULTI_BUFFER_FORCE_STOP, nullptr, 0);
	return true;
}

} // namespace

int
main()
{
	const std::vector<int16_t> samples = makeAudition();
	const char* rawOutput = getenv("RAW_OUTPUT");
	if (rawOutput != nullptr && !writeRaw(rawOutput, samples))
		return 1;
	if (getenv("NO_PLAYBACK") != nullptr)
		return 0;

	const int fd = open("/dev/audio/hmulti/usb/1", O_WRONLY);
	if (fd < 0) {
		perror("open USB audio");
		return 1;
	}
	int outputChannelCount = 0;
	int inputChannelCount = 0;
	const bool ok = configureDevice(fd, outputChannelCount, inputChannelCount)
		&& play(fd, samples, outputChannelCount, inputChannelCount);
	close(fd);
	return ok ? 0 : 1;
}
