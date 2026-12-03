// Compare Haiku Media Kit and raw multi_audio USB playback timing.
//
// Each playback mode emits the same nominal 7.25-second pattern:
//   1.00 s silence
//   1.25 s 997 Hz tone
//   0.75 s silence
//   1.25 s 997 Hz tone
//   0.75 s silence
//   1.25 s 997 Hz tone
//   1.00 s silence
//
// Compile on Haiku:
//   g++ -std=c++17 -O2 \
//     -I/boot/system/develop/headers \
//     -I/boot/system/develop/headers/private \
//     haiku_audio_timing_comparison.cpp \
//     -lbe -lmedia -o haiku_audio_timing_comparison
//
// Usage:
//   haiku_audio_timing_comparison --list-nodes
//   haiku_audio_timing_comparison --media
//   haiku_audio_timing_comparison --raw-cycle
//   haiku_audio_timing_comparison --raw-counter
//   haiku_audio_timing_comparison --raw-current
//   haiku_audio_timing_comparison --set-usb
//   haiku_audio_timing_comparison --set-hd

#include <Application.h>
#include <MediaAddOn.h>
#include <MediaNode.h>
#include <MediaRoster.h>
#include <OS.h>
#include <SoundPlayer.h>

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
constexpr int kRawSampleRate = 48000;
constexpr double kToneFrequency = 997.0;
constexpr double kAmplitude = 0.040;
constexpr double kPatternSeconds = 7.25;
constexpr double kToneStarts[] = {1.00, 3.00, 5.00};
constexpr double kToneSeconds = 1.25;
constexpr double kEdgeSeconds = 0.025;

double
patternSample(uint64 frame, double sampleRate)
{
	const double time = frame / sampleRate;
	for (double start : kToneStarts) {
		const double relative = time - start;
		if (relative < 0.0 || relative >= kToneSeconds)
			continue;

		double envelope = 1.0;
		if (relative < kEdgeSeconds) {
			envelope = 0.5
				- 0.5 * cos(kPi * relative / kEdgeSeconds);
		} else if (relative > kToneSeconds - kEdgeSeconds) {
			envelope = 0.5 - 0.5
				* cos(kPi * (kToneSeconds - relative) / kEdgeSeconds);
		}
		return kAmplitude * envelope
			* sin(2.0 * kPi * kToneFrequency * relative);
	}
	return 0.0;
}

std::vector<int16_t>
makeRawPattern()
{
	const size_t frameCount
		= static_cast<size_t>(kPatternSeconds * kRawSampleRate);
	std::vector<int16_t> samples(frameCount);
	for (size_t frame = 0; frame < frameCount; ++frame) {
		samples[frame] = static_cast<int16_t>(
			32767.0 * patternSample(frame, kRawSampleRate));
	}
	return samples;
}

void
listMediaNodes(BMediaRoster* roster)
{
	media_node output;
	status_t outputStatus = roster->GetAudioOutput(&output);
	fprintf(stderr,
		"default_audio_output status=%" B_PRId32
		" id=%" B_PRId32 " kind=%#" B_PRIx64 "\n",
		outputStatus, outputStatus == B_OK ? output.node : -1,
		outputStatus == B_OK ? output.kind : 0);
	if (outputStatus == B_OK)
		roster->ReleaseNode(output);

	live_node_info nodes[128];
	int32 count = 128;
	status_t status = roster->GetLiveNodes(nodes, &count);
	fprintf(stderr, "live_nodes status=%" B_PRId32 " count=%" B_PRId32 "\n",
		status, count);
	if (status == B_OK) {
		for (int32 i = 0; i < count; ++i) {
			fprintf(stderr,
				"live id=%" B_PRId32 " kind=%#" B_PRIx64 " name=%s\n",
				nodes[i].node.node, nodes[i].node.kind, nodes[i].name);
		}
	}

	dormant_node_info dormant[128];
	count = 128;
	status = roster->GetDormantNodes(dormant, &count);
	fprintf(stderr, "dormant_nodes status=%" B_PRId32
		" count=%" B_PRId32 "\n", status, count);
	if (status == B_OK) {
		for (int32 i = 0; i < count; ++i) {
			if (strstr(dormant[i].name, "USB") != nullptr
				|| strstr(dormant[i].name, "Audio") != nullptr) {
				fprintf(stderr,
					"dormant addon=%" B_PRId32 " flavor=%" B_PRId32
					" name=%s\n",
					dormant[i].addon, dormant[i].flavor_id,
					dormant[i].name);
			}
		}
	}
}

bool
findNamedNode(BMediaRoster* roster, const char* name,
	media_node& node, bool& mustRelease)
{
	live_node_info liveNodes[128];
	int32 count = 128;
	status_t status = roster->GetLiveNodes(liveNodes, &count);
	if (status == B_OK) {
		for (int32 i = 0; i < count; ++i) {
			if (strcmp(liveNodes[i].name, name) == 0
				&& (liveNodes[i].node.kind & B_BUFFER_CONSUMER) != 0) {
				node = liveNodes[i].node;
				mustRelease = false;
				fprintf(stderr,
					"media_target=live id=%" B_PRId32
					" kind=%#" B_PRIx64 " name=%s\n",
					node.node, node.kind, liveNodes[i].name);
				return true;
			}
		}
	}

	dormant_node_info dormant[128];
	count = 128;
	status = roster->GetDormantNodes(dormant, &count);
	if (status != B_OK)
		return false;
	for (int32 i = 0; i < count; ++i) {
		if (strcmp(dormant[i].name, name) != 0)
			continue;
		status = roster->InstantiateDormantNode(
			dormant[i], &node, B_FLAVOR_IS_GLOBAL);
		fprintf(stderr,
			"instantiate_usb status=%" B_PRId32 " (%s) name=%s\n",
			status, strerror(status), dormant[i].name);
		if (status == B_OK
			&& (node.kind & B_BUFFER_CONSUMER) != 0) {
			mustRelease = true;
			fprintf(stderr,
				"media_target=instantiated id=%" B_PRId32
				" kind=%#" B_PRIx64 " name=%s\n",
				node.node, node.kind, dormant[i].name);
			return true;
		}
	}
	return false;
}

bool
setNamedOutput(BMediaRoster* roster, const char* name)
{
	media_node node;
	bool mustRelease = false;
	if (!findNamedNode(roster, name, node, mustRelease)) {
		fprintf(stderr, "media output not found: %s\n", name);
		return false;
	}
	const status_t status = roster->SetAudioOutput(node);
	fprintf(stderr,
		"set_named_output name=%s id=%" B_PRId32
		" status=%" B_PRId32 " (%s)\n",
		name, node.node, status, strerror(status));
	if (mustRelease)
		roster->ReleaseNode(node);
	return status == B_OK;
}

struct MediaCookie {
	uint64 nextFrame = 0;
	sem_id done = -1;
	bool released = false;
	bool formatPrinted = false;
};

void
fillMediaBuffer(void* rawCookie, void* buffer, size_t size,
	const media_raw_audio_format& format)
{
	MediaCookie* cookie = static_cast<MediaCookie*>(rawCookie);
	const uint32 channels = format.channel_count;
	const size_t sampleBytes
		= format.format & media_raw_audio_format::B_AUDIO_SIZE_MASK;
	const size_t frames = size / (channels * sampleBytes);
	const uint64 totalFrames
		= static_cast<uint64>(kPatternSeconds * format.frame_rate + 0.5);

	if (!cookie->formatPrinted) {
		fprintf(stderr,
			"media_format rate=%.3f channels=%" B_PRIu32
			" format=%#" B_PRIx32 " buffer_bytes=%zu frames=%zu\n",
			format.frame_rate, channels, format.format, size, frames);
		cookie->formatPrinted = true;
	}

	if (format.format == media_raw_audio_format::B_AUDIO_FLOAT) {
		float* output = static_cast<float*>(buffer);
		for (size_t frame = 0; frame < frames; ++frame) {
			const float sample = cookie->nextFrame < totalFrames
				? static_cast<float>(patternSample(
					cookie->nextFrame, format.frame_rate))
				: 0.0f;
			for (uint32 channel = 0; channel < channels; ++channel)
				output[frame * channels + channel] = sample;
			++cookie->nextFrame;
		}
	} else if (format.format == media_raw_audio_format::B_AUDIO_SHORT) {
		int16* output = static_cast<int16*>(buffer);
		for (size_t frame = 0; frame < frames; ++frame) {
			const int16 sample = cookie->nextFrame < totalFrames
				? static_cast<int16>(32767.0 * patternSample(
					cookie->nextFrame, format.frame_rate))
				: 0;
			for (uint32 channel = 0; channel < channels; ++channel)
				output[frame * channels + channel] = sample;
			++cookie->nextFrame;
		}
	} else {
		memset(buffer, 0, size);
		cookie->nextFrame += frames;
	}

	if (cookie->nextFrame >= totalFrames && !cookie->released) {
		cookie->released = true;
		release_sem(cookie->done);
	}
}

bool
playMedia(BMediaRoster* roster)
{
	media_node target;
	bool mustRelease = false;
	if (!findNamedNode(roster, "USB Audio", target, mustRelease)) {
		fprintf(stderr, "USB Audio Media Kit node not found\n");
		return false;
	}

	media_node originalOutput;
	status_t status = roster->GetAudioOutput(&originalOutput);
	fprintf(stderr,
		"media_original_output status=%" B_PRId32
		" id=%" B_PRId32 " kind=%#" B_PRIx64 "\n",
		status, status == B_OK ? originalOutput.node : -1,
		status == B_OK ? originalOutput.kind : 0);
	if (status != B_OK) {
		if (mustRelease)
			roster->ReleaseNode(target);
		return false;
	}

	status = roster->SetAudioOutput(target);
	fprintf(stderr, "media_set_usb_output status=%" B_PRId32 " (%s)\n",
		status, strerror(status));
	if (status != B_OK) {
		roster->ReleaseNode(originalOutput);
		if (mustRelease)
			roster->ReleaseNode(target);
		return false;
	}
	snooze(500000);

	media_raw_audio_format format = media_raw_audio_format::wildcard;
	format.frame_rate = kRawSampleRate;
	format.channel_count = 2;
	format.format = media_raw_audio_format::B_AUDIO_SHORT;
	format.byte_order = B_MEDIA_HOST_ENDIAN;
	format.buffer_size = 4096;

	MediaCookie cookie;
	cookie.done = create_sem(0, "timing comparison media done");
	const bigtime_t start = system_time();
	bool ok = false;
	{
		BSoundPlayer player(&format, "audio timing comparison",
			fillMediaBuffer, nullptr, &cookie);
		status = player.InitCheck();
		fprintf(stderr, "media_init status=%" B_PRId32 " (%s)\n",
			status, strerror(status));
		if (status == B_OK) {
			const media_raw_audio_format negotiated = player.Format();
			fprintf(stderr,
				"media_negotiated rate=%.3f channels=%" B_PRIu32
				" format=%#" B_PRIx32 " buffer_bytes=%zu latency_us=%"
				B_PRIdBIGTIME "\n",
				negotiated.frame_rate, negotiated.channel_count,
				negotiated.format, negotiated.buffer_size, player.Latency());
			status = player.Start();
			fprintf(stderr, "media_start status=%" B_PRId32 " (%s)\n",
				status, strerror(status));
			if (status == B_OK) {
				status = acquire_sem_etc(cookie.done, 1,
					B_RELATIVE_TIMEOUT, 15 * 1000000);
				fprintf(stderr,
					"media_done_wait status=%" B_PRId32 " (%s)\n",
					status, strerror(status));
				snooze(750000);
				player.Stop(true, true);
				ok = status == B_OK;
			}
		}
	}
	const bigtime_t end = system_time();
	fprintf(stderr,
		"media_wall_seconds=%.6f callback_frames=%" B_PRIu64 "\n",
		(end - start) / 1000000.0, cookie.nextFrame);
	delete_sem(cookie.done);

	status_t restoreStatus = roster->SetAudioOutput(originalOutput);
	fprintf(stderr,
		"media_restore_output status=%" B_PRId32 " (%s)\n",
		restoreStatus, strerror(restoreStatus));
	roster->ReleaseNode(originalOutput);
	if (mustRelease)
		roster->ReleaseNode(target);
	return ok;
}

bool
configureRawDevice(int fd, int& outputChannelCount, int& inputChannelCount)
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
		perror("B_MULTI_GET_GLOBAL_FORMAT before set");
		return false;
	}
	fprintf(stderr,
		"raw_format_before output_rate=%#" B_PRIx32
		" output_cvsr=%.3f input_rate=%#" B_PRIx32
		" input_cvsr=%.3f\n",
		format.output.rate, format.output.cvsr,
		format.input.rate, format.input.cvsr);

	format.output.rate = B_SR_48000;
	format.output.format = B_FMT_16BIT;
	format.input.rate = B_SR_48000;
	format.input.format = B_FMT_16BIT;
	if (ioctl(fd, B_MULTI_SET_GLOBAL_FORMAT, &format, sizeof(format)) < 0) {
		perror("B_MULTI_SET_GLOBAL_FORMAT");
		return false;
	}

	format = {};
	format.info_size = sizeof(format);
	if (ioctl(fd, B_MULTI_GET_GLOBAL_FORMAT, &format, sizeof(format)) < 0) {
		perror("B_MULTI_GET_GLOBAL_FORMAT after set");
		return false;
	}
	fprintf(stderr,
		"raw_format_after output_rate=%#" B_PRIx32
		" output_cvsr=%.3f input_rate=%#" B_PRIx32
		" input_cvsr=%.3f\n",
		format.output.rate, format.output.cvsr,
		format.input.rate, format.input.cvsr);
	return true;
}

bool
playRaw(int fd, const std::vector<int16_t>& samples, int outputChannelCount,
	int inputChannelCount, bool counterPolicy, bool fillCurrentCycle)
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
	// The USB driver currently returns and starts record buffers even if the
	// client requests zero. Keep valid descriptor storage so its ioctl does
	// not reject the request before demonstrating that behaviour.
	buffers.request_record_buffers
		= (counterPolicy || fillCurrentCycle) ? kMaxBuffers : 0;
	buffers.request_record_channels
		= (counterPolicy || fillCurrentCycle) ? inputChannelCount : 0;
	buffers.record_buffers = recordRows;
	if (ioctl(fd, B_MULTI_GET_BUFFERS, &buffers, sizeof(buffers)) < 0) {
		perror("B_MULTI_GET_BUFFERS");
		return false;
	}
	fprintf(stderr,
		"raw_buffers requested_record=%d returned_playback=%" B_PRIu32
		"x%" B_PRIu32 "x%" B_PRIu32
		" returned_record=%" B_PRIu32 "x%" B_PRIu32 "x%" B_PRIu32 "\n",
		(counterPolicy || fillCurrentCycle) ? 1 : 0,
		buffers.return_playback_buffers,
		buffers.return_playback_channels,
		buffers.return_playback_buffer_size,
		buffers.return_record_buffers,
		buffers.return_record_channels,
		buffers.return_record_buffer_size);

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
	int64 previousPlayedFrames = 0;
	int64 firstPlayedFrames = -1;
	bigtime_t firstPlayedTime = 0;
	int playbackEvents = 0;
	int recordOnlyEvents = 0;
	int cycleSkips = 0;
	int unexpectedFrameDeltas = 0;
	const bigtime_t wallStart = system_time();

	while (nextSample < samples.size() || remainingFlushFrames > 0) {
		if (ioctl(fd, B_MULTI_BUFFER_EXCHANGE, &exchange,
				sizeof(exchange)) < 0) {
			perror("B_MULTI_BUFFER_EXCHANGE");
			return false;
		}

		const int64 frameDelta
			= exchange.played_frames_count - previousPlayedFrames;
		const bool playbackAdvanced = frameDelta > 0;
		const bool cycleChanged
			= exchange.playback_buffer_cycle != previousPlaybackCycle;
		const bool useEvent = counterPolicy
			? playbackAdvanced : cycleChanged;

		if (!useEvent) {
			++recordOnlyEvents;
			continue;
		}
		++playbackEvents;
		if (previousPlaybackCycle >= 0
			&& exchange.playback_buffer_cycle
				!= (previousPlaybackCycle + 1)
					% buffers.return_playback_buffers) {
			++cycleSkips;
		}
		if (previousPlayedFrames != 0
			&& frameDelta
				!= static_cast<int64>(
					buffers.return_playback_buffer_size)) {
			++unexpectedFrameDeltas;
		}
		if (firstPlayedFrames < 0) {
			firstPlayedFrames = exchange.played_frames_count;
			firstPlayedTime = exchange.played_real_time;
		}

		previousPlaybackCycle = exchange.playback_buffer_cycle;
		previousPlayedFrames = exchange.played_frames_count;
		const int cycle = fillCurrentCycle
			? exchange.playback_buffer_cycle
			: (exchange.playback_buffer_cycle - 1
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

	const bigtime_t wallEnd = system_time();
	ioctl(fd, B_MULTI_BUFFER_FORCE_STOP, nullptr, 0);
	const int64 driverFrameSpan = firstPlayedFrames < 0
		? 0 : previousPlayedFrames - firstPlayedFrames;
	const bigtime_t driverTimeSpan = firstPlayedTime == 0
		? 0 : exchange.played_real_time - firstPlayedTime;
	fprintf(stderr,
		"raw_result policy=%s source_samples=%zu playback_events=%d "
		"record_only_events=%d cycle_skips=%d unexpected_frame_deltas=%d "
		"driver_frame_span=%" B_PRId64
		" driver_time_span=%.6f driver_reported_rate=%.3f "
		"wall_seconds=%.6f\n",
		fillCurrentCycle ? "current"
			: (counterPolicy ? "counter" : "cycle"),
		samples.size(),
		playbackEvents, recordOnlyEvents, cycleSkips,
		unexpectedFrameDeltas, driverFrameSpan,
		driverTimeSpan / 1000000.0,
		driverTimeSpan > 0
			? driverFrameSpan * 1000000.0 / driverTimeSpan : 0.0,
		(wallEnd - wallStart) / 1000000.0);
	return true;
}

bool
runRaw(bool counterPolicy, bool fillCurrentCycle)
{
	const std::vector<int16_t> samples = makeRawPattern();
	const int fd = open("/dev/audio/hmulti/usb/1", O_WRONLY);
	if (fd < 0) {
		perror("open USB audio");
		return false;
	}
	int outputChannelCount = 0;
	int inputChannelCount = 0;
	const bool ok = configureRawDevice(
			fd, outputChannelCount, inputChannelCount)
		&& playRaw(fd, samples, outputChannelCount,
			inputChannelCount, counterPolicy, fillCurrentCycle);
	close(fd);
	return ok;
}

} // namespace

int
main(int argc, char** argv)
{
	if (argc != 2) {
		fprintf(stderr,
			"usage: %s --list-nodes|--media|--raw-cycle|--raw-counter"
			"|--raw-current|--set-usb|--set-hd\n",
			argv[0]);
		return 2;
	}

	BApplication app("application/x-vnd.ssh-over-audio-timing-comparison");
	if (strcmp(argv[1], "--raw-cycle") == 0)
		return runRaw(false, false) ? 0 : 1;
	if (strcmp(argv[1], "--raw-counter") == 0)
		return runRaw(true, false) ? 0 : 1;
	if (strcmp(argv[1], "--raw-current") == 0)
		return runRaw(false, true) ? 0 : 1;

	BMediaRoster* roster = BMediaRoster::Roster();
	if (roster == nullptr) {
		fprintf(stderr, "BMediaRoster unavailable\n");
		return 1;
	}
	if (strcmp(argv[1], "--list-nodes") == 0) {
		listMediaNodes(roster);
		return 0;
	}
	if (strcmp(argv[1], "--set-usb") == 0)
		return setNamedOutput(roster, "USB Audio") ? 0 : 1;
	if (strcmp(argv[1], "--set-hd") == 0)
		return setNamedOutput(roster, "HD Audio") ? 0 : 1;
	if (strcmp(argv[1], "--media") == 0)
		return playMedia(roster) ? 0 : 1;

	fprintf(stderr, "unknown mode: %s\n", argv[1]);
	return 2;
}
