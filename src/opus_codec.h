#ifndef XIAOZHI_CLI_OPUS_CODEC_H
#define XIAOZHI_CLI_OPUS_CODEC_H

#include <cstddef>
#include <cstdint>
#include <vector>

struct OpusEncoder;
struct OpusDecoder;

namespace xzcli {

// Opus encode/decode wrapper. All functions return false on failure.
class OpusCodec {
public:
    OpusCodec();
    ~OpusCodec();

    OpusCodec(const OpusCodec&) = delete;
    OpusCodec& operator=(const OpusCodec&) = delete;

    // Initialize encoder for given sample rate (Hz), mono.
    bool InitEncoder(int sample_rate, int frame_duration_ms, int bitrate = 24000);
    // Initialize decoder for given sample rate (Hz), mono.
    bool InitDecoder(int sample_rate);

    void DestroyEncoder();
    void DestroyDecoder();

    bool Encode(const int16_t* pcm, size_t samples, std::vector<uint8_t>& out);
    bool Decode(const uint8_t* data, size_t len, std::vector<int16_t>& out, bool fec = false);

    int encoder_sample_rate() const { return enc_sample_rate_; }
    int encoder_frame_samples() const { return enc_frame_samples_; }
    int decoder_sample_rate() const { return dec_sample_rate_; }

private:
    OpusEncoder* encoder_ = nullptr;
    OpusDecoder* decoder_ = nullptr;
    int enc_sample_rate_ = 0;
    int enc_frame_samples_ = 0;
    int dec_sample_rate_ = 0;
    std::vector<int16_t> dec_buf_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_OPUS_CODEC_H
