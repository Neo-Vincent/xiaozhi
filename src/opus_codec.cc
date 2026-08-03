#include "opus_codec.h"

#include <opus.h>

namespace xzcli {

OpusCodec::OpusCodec() = default;

OpusCodec::~OpusCodec() {
    DestroyEncoder();
    DestroyDecoder();
}

bool OpusCodec::InitEncoder(int sample_rate, int frame_duration_ms, int bitrate) {
    DestroyEncoder();
    int err = 0;
    encoder_ = opus_encoder_create(sample_rate, 1, OPUS_APPLICATION_VOIP, &err);
    if (err != OPUS_OK) {
        encoder_ = nullptr;
        return false;
    }
    opus_encoder_ctl(encoder_, OPUS_SET_BITRATE(bitrate));
    opus_encoder_ctl(encoder_, OPUS_SET_COMPLEXITY(5));
    opus_encoder_ctl(encoder_, OPUS_SET_VBR(1));
    opus_encoder_ctl(encoder_, OPUS_SET_DTX(0));
    enc_sample_rate_ = sample_rate;
    enc_frame_samples_ = sample_rate * frame_duration_ms / 1000;
    return true;
}

bool OpusCodec::InitDecoder(int sample_rate) {
    DestroyDecoder();
    int err = 0;
    decoder_ = opus_decoder_create(sample_rate, 1, &err);
    if (err != OPUS_OK) {
        decoder_ = nullptr;
        return false;
    }
    dec_sample_rate_ = sample_rate;
    dec_buf_.resize(sample_rate / 50 * 8);  // enough for up to 160ms
    return true;
}

void OpusCodec::DestroyEncoder() {
    if (encoder_ != nullptr) {
        opus_encoder_destroy(encoder_);
        encoder_ = nullptr;
    }
}

void OpusCodec::DestroyDecoder() {
    if (decoder_ != nullptr) {
        opus_decoder_destroy(decoder_);
        decoder_ = nullptr;
    }
    dec_buf_.clear();
}

bool OpusCodec::Encode(const int16_t* pcm, size_t samples, std::vector<uint8_t>& out) {
    if (encoder_ == nullptr || samples == 0) {
        return false;
    }
    size_t max_out = 1500 * (samples / enc_frame_samples_ + 1) + 512;
    out.resize(max_out);
    int n = opus_encode(encoder_, pcm, static_cast<int>(samples), out.data(),
                        static_cast<opus_int32>(out.size()));
    if (n < 0) {
        out.clear();
        return false;
    }
    out.resize(static_cast<size_t>(n));
    return true;
}

bool OpusCodec::Decode(const uint8_t* data, size_t len, std::vector<int16_t>& out, bool fec) {
    if (decoder_ == nullptr) {
        return false;
    }
    out.resize(dec_buf_.size());
    int n = opus_decode(decoder_, data, static_cast<opus_int32>(len), out.data(),
                        static_cast<int>(out.size()), fec ? 1 : 0);
    if (n < 0) {
        out.clear();
        return false;
    }
    out.resize(static_cast<size_t>(n));
    return true;
}

}  // namespace xzcli
