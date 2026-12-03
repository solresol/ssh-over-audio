// Clocked binary-FSK acoustic benchmark for Haiku's raw USB audio device.
//
// Compile on Haiku:
//   g++ -std=c++17 -O2 \
//     -I/boot/system/develop/headers \
//     -I/boot/system/develop/headers/private \
//     haiku_manchester_stream.cpp -o haiku_manchester_stream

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
constexpr int kSampleRate = 44100;
constexpr double kPeakAmplitude = 0.025;
constexpr int kPreambleChips = 64;

struct Mode {
	uint8_t id;
	double chipSeconds;
	uint16_t payloadBytes;
};

constexpr Mode kModes[] = {
	{1, 0.02500, 16},
	{2, 0.01250, 32},
	{3, 0.00625, 64},
};

uint32_t
xorshift32(uint32_t& state)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

uint16_t
crc16Ccitt(const std::vector<uint8_t>& bytes)
{
	uint16_t crc = 0xffff;
	for (uint8_t byte : bytes) {
		crc ^= static_cast<uint16_t>(byte) << 8;
		for (int bit = 0; bit < 8; ++bit)
			crc = crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1;
	}
	return crc;
}

std::vector<uint8_t>
makeFrame(const Mode& mode)
{
	std::vector<uint8_t> frame = {
		'S', 'O', 'A', 2, mode.id,
		static_cast<uint8_t>(mode.payloadBytes >> 8),
		static_cast<uint8_t>(mode.payloadBytes & 0xff),
	};
	uint32_t state = 0x6d616e63 ^ mode.id;
	for (uint16_t i = 0; i < mode.payloadBytes; ++i)
		frame.push_back(static_cast<uint8_t>(xorshift32(state) & 0xff));
	const uint16_t crc = crc16Ccitt(frame);
	frame.push_back(static_cast<uint8_t>(crc >> 8));
	frame.push_back(static_cast<uint8_t>(crc & 0xff));
	return frame;
}

std::vector<uint8_t>
makePreamble()
{
	std::vector<uint8_t> chips;
	chips.reserve(kPreambleChips);
	uint32_t state = 0xbadc0ffe;
	for (int i = 0; i < kPreambleChips; ++i)
		chips.push_back(static_cast<uint8_t>(xorshift32(state) & 1));
	return chips;
}

std::vector<uint8_t>
manchesterEncode(const std::vector<uint8_t>& bytes)
{
	std::vector<uint8_t> chips;
	chips.reserve(bytes.size() * 16);
	for (uint8_t byte : bytes) {
		for (int shift = 7; shift >= 0; --shift) {
			const bool bit = ((byte >> shift) & 1) != 0;
			// IEEE convention: zero is high-to-low; one is low-to-high.
			chips.push_back(bit ? 0 : 1);
			chips.push_back(bit ? 1 : 0);
		}
	}
	return chips;
}

double
edgeEnvelope(int frame, int frameCount)
{
	const int rampFrames = frameCount / 10;
	if (rampFrames == 0)
		return 1.0;
	if (frame < rampFrames)
		return 0.5 - 0.5 * cos(kPi * frame / rampFrames);
	if (frame >= frameCount - rampFrames)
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
appendChips(std::vector<int16_t>& samples,
	const std::vector<uint8_t>& chips, double chipSeconds)
{
	constexpr double kFrequencies[] = {900.0, 1800.0};
	// Pre-emphasise the carrier that arrived more weakly through the current
	// speaker-room-Yeti path.
	constexpr double kAmplitudes[] = {
		kPeakAmplitude, 2.0 * kPeakAmplitude
	};
	const int chipFrames
		= static_cast<int>(chipSeconds * kSampleRate + 0.5);
	for (uint8_t chip : chips) {
		const double frequency = kFrequencies[chip & 1];
		for (int frame = 0; frame < chipFrames; ++frame) {
			const double phase = 2.0 * kPi * frequency * frame / kSampleRate;
			const double sample
				= 32767.0 * kAmplitudes[chip & 1]
					* edgeEnvelope(frame, chipFrames) * sin(phase);
			samples.push_back(static_cast<int16_t>(sample));
		}
	}
}

std::vector<int16_t>
makeTransmission()
{
	const std::vector<uint8_t> preamble = makePreamble();
	std::vector<int16_t> samples;
	for (const Mode& mode : kModes) {
		appendSilence(samples, 1.25);
		const std::vector<uint8_t> frame = makeFrame(mode);
		const std::vector<uint8_t> dataChips = manchesterEncode(frame);
		appendChips(samples, preamble, mode.chipSeconds);
		appendChips(samples, dataChips, mode.chipSeconds);

		const int chipFrames
			= static_cast<int>(mode.chipSeconds * kSampleRate + 0.5);
		const int totalChips
			= kPreambleChips + static_cast<int>(dataChips.size());
		const double duration
			= static_cast<double>(totalChips * chipFrames) / kSampleRate;
		const double rawBitsPerSecond
			= 0.5 * kSampleRate / chipFrames;
		const double payloadBitsPerSecond
			= 8.0 * mode.payloadBytes / duration;
		fprintf(stderr,
			"mode=%u chip_frames=%d raw_bps=%.2f payload=%u "
			"duration=%.3f payload_bps=%.2f\n",
			mode.id, chipFrames, rawBitsPerSecond, mode.payloadBytes,
			duration, payloadBitsPerSecond);
		if (getenv("SLOW_ONLY") != nullptr)
			break;
	}
	appendSilence(samples, 1.0);
	fprintf(stderr, "total_duration=%.3f peak=%.3f\n",
		static_cast<double>(samples.size()) / kSampleRate, kPeakAmplitude);
	return samples;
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
	format.output.rate = B_SR_44100;
	format.output.format = B_FMT_16BIT;
	format.input.rate = B_SR_44100;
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
	const std::vector<int16_t> samples = makeTransmission();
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
