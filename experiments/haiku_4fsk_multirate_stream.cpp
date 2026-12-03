// Multi-rate 4-FSK acoustic benchmark for Haiku's raw multi_audio USB device.
//
// Compile on Haiku:
//   g++ -std=c++17 -O2 \
//     -I/boot/system/develop/headers \
//     -I/boot/system/develop/headers/private \
//     haiku_multirate_stream.cpp -o haiku_multirate_stream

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
constexpr int kPreambleSymbols = 64;
constexpr double kInterModeSilenceSeconds = 1.25;
constexpr double kFinalSilenceSeconds = 1.0;

struct Mode {
	uint8_t id;
	double symbolSeconds;
	uint16_t payloadBytes;
};

constexpr Mode kModes[] = {
	{1, 0.0400, 32},
	{2, 0.0200, 64},
	{3, 0.0100, 128},
	{4, 0.0050, 256},
	{5, 0.0025, 256},
};

uint32_t
xorshift32(uint32_t& state)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

std::vector<uint8_t>
makePreamble()
{
	std::vector<uint8_t> symbols;
	symbols.reserve(kPreambleSymbols);
	uint32_t state = 0xc0dec0de;
	for (int i = 0; i < kPreambleSymbols; ++i)
		symbols.push_back(static_cast<uint8_t>(xorshift32(state) & 0x03));
	return symbols;
}

std::vector<uint8_t>
makePayload(const Mode& mode)
{
	std::vector<uint8_t> payload;
	payload.reserve(mode.payloadBytes);
	uint32_t state = 0x5a17c0de ^ mode.id;
	for (uint16_t i = 0; i < mode.payloadBytes; ++i)
		payload.push_back(static_cast<uint8_t>(xorshift32(state) & 0xff));
	return payload;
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
		'S', 'O', 'A', 1, mode.id,
		static_cast<uint8_t>(mode.payloadBytes >> 8),
		static_cast<uint8_t>(mode.payloadBytes & 0xff),
	};
	const std::vector<uint8_t> payload = makePayload(mode);
	frame.insert(frame.end(), payload.begin(), payload.end());
	const uint16_t crc = crc16Ccitt(frame);
	frame.push_back(static_cast<uint8_t>(crc >> 8));
	frame.push_back(static_cast<uint8_t>(crc & 0xff));
	return frame;
}

std::vector<uint8_t>
bytesToSymbols(const std::vector<uint8_t>& bytes)
{
	std::vector<uint8_t> symbols;
	symbols.reserve(bytes.size() * 4);
	for (uint8_t byte : bytes) {
		symbols.push_back((byte >> 6) & 0x03);
		symbols.push_back((byte >> 4) & 0x03);
		symbols.push_back((byte >> 2) & 0x03);
		symbols.push_back(byte & 0x03);
	}
	return symbols;
}

double
edgeEnvelope(int frame, int frameCount)
{
	const int rampFrames = frameCount / 8;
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
appendSymbols(std::vector<int16_t>& samples,
	const std::vector<uint8_t>& symbols, double symbolSeconds)
{
	constexpr double kFrequencies[] = {800.0, 1200.0, 1600.0, 2000.0};
	const int symbolFrames
		= static_cast<int>(symbolSeconds * kSampleRate + 0.5);

	for (uint8_t symbol : symbols) {
		const double frequency = kFrequencies[symbol & 0x03];
		for (int frame = 0; frame < symbolFrames; ++frame) {
			const double phase = 2.0 * kPi * frequency * frame / kSampleRate;
			const double sample
				= 32767.0 * kPeakAmplitude
					* edgeEnvelope(frame, symbolFrames) * sin(phase);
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
		appendSilence(samples, kInterModeSilenceSeconds);
		const std::vector<uint8_t> frame = makeFrame(mode);
		const std::vector<uint8_t> dataSymbols = bytesToSymbols(frame);
		appendSymbols(samples, preamble, mode.symbolSeconds);
		appendSymbols(samples, dataSymbols, mode.symbolSeconds);

		const int symbolFrames
			= static_cast<int>(mode.symbolSeconds * kSampleRate + 0.5);
		const int totalSymbols
			= kPreambleSymbols + static_cast<int>(dataSymbols.size());
		const double duration
			= static_cast<double>(totalSymbols * symbolFrames) / kSampleRate;
		const double rawBitsPerSecond
			= 2.0 * kSampleRate / symbolFrames;
		const double payloadBitsPerSecond
			= 8.0 * mode.payloadBytes / duration;
		fprintf(stderr,
			"mode=%u symbol_frames=%d raw_bps=%.1f payload=%u "
			"duration=%.3f payload_bps=%.1f\n",
			mode.id, symbolFrames, rawBitsPerSecond, mode.payloadBytes,
			duration, payloadBitsPerSecond);
	}
	appendSilence(samples, kFinalSilenceSeconds);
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
	buffers.request_playback_buffer_size = 0;
	buffers.playback_buffers = playbackRows;
	buffers.request_record_buffers = kMaxBuffers;
	buffers.request_record_channels = inputChannelCount;
	buffers.request_record_buffer_size = 0;
	buffers.record_buffers = recordRows;
	if (ioctl(fd, B_MULTI_GET_BUFFERS, &buffers, sizeof(buffers)) < 0) {
		perror("B_MULTI_GET_BUFFERS");
		return false;
	}
	fprintf(stderr, "USB buffers=%ld channels=%ld frames=%lu\n",
		buffers.return_playback_buffers, buffers.return_playback_channels,
		buffers.return_playback_buffer_size);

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
	int diagnosticEvents = 0;

	while (nextSample < samples.size() || remainingFlushFrames > 0) {
		if (ioctl(fd, B_MULTI_BUFFER_EXCHANGE, &exchange,
				sizeof(exchange)) < 0) {
			perror("B_MULTI_BUFFER_EXCHANGE");
			return false;
		}
		if (getenv("BUFFER_DIAGNOSTIC") != nullptr
			&& diagnosticEvents++ < 40) {
			fprintf(stderr,
				"event=%d playback_cycle=%ld record_cycle=%ld "
				"played_frames=%lld recorded_frames=%lld\n",
				diagnosticEvents, exchange.playback_buffer_cycle,
				exchange.record_buffer_cycle, exchange.played_frames_count,
				exchange.recorded_frames_count);
		}
		// This USB device can wake the exchange for a record-buffer event
		// without advancing playback. Do not consume output samples twice.
		if (exchange.playback_buffer_cycle == previousPlaybackCycle)
			continue;
		previousPlaybackCycle = exchange.playback_buffer_cycle;

		// Haiku reports the buffer that has just become current. Its own
		// MultiAudioNode fills the preceding cycle, which is now free.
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
	std::vector<int16_t> samples;
	if (getenv("BUFFER_DIAGNOSTIC") != nullptr)
		appendSilence(samples, 2.0);
	else
		samples = makeTransmission();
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
