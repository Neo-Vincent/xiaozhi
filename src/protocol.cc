#include "protocol.h"

#include <arpa/inet.h>
#include <cstring>

#include <chrono>
#include <cstdio>

#include "log.h"

namespace xzcli {

Protocol::Protocol() = default;
Protocol::~Protocol() = default;

void Protocol::OnIncomingAudio(std::function<void(std::unique_ptr<AudioStreamPacket>)> cb) {
    on_incoming_audio_ = std::move(cb);
}
void Protocol::OnIncomingJson(std::function<void(const cJSON*)> cb) {
    on_incoming_json_ = std::move(cb);
}
void Protocol::OnConnected(std::function<void()> cb) {
    on_connected_ = std::move(cb);
}
void Protocol::OnDisconnected(std::function<void()> cb) {
    on_disconnected_ = std::move(cb);
}
void Protocol::OnNetworkError(std::function<void(const std::string&)> cb) {
    on_network_error_ = std::move(cb);
}

void Protocol::OnTraffic(std::function<void(bool, const std::string&)> cb) {
    on_traffic_ = std::move(cb);
}

void Protocol::AddTextFontCapabilities(cJSON* root) {
    cJSON* text_font = cJSON_CreateObject();
    cJSON_AddStringToObject(text_font, "bundle", "noto-v1");
    cJSON_AddStringToObject(text_font, "charset", "common");
    cJSON_AddNumberToObject(text_font, "size", 16);
    cJSON_AddNumberToObject(text_font, "bpp", 4);
    cJSON_AddItemToObject(root, "text_font", text_font);
}

std::string Protocol::GetHelloMessage() const {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "hello");
    cJSON_AddNumberToObject(root, "version", version_.load());
    cJSON* features = cJSON_CreateObject();
    // Server-side AEC: only advertised when the device is NOT running its own
    // echo canceller (see App::NetLoop / Protocol::SetServerAec). Upstream
    // xiaozhi-esp32 also treats device AEC and server AEC as mutually exclusive,
    // and only then does the uplink carry the downlink timestamp this server AEC
    // needs. Hardcoding `true` here made the server run a (mis-aligned) second
    // AEC even when the device one was active.
    if (server_aec_.load()) {
        cJSON_AddBoolToObject(features, "aec", true);  // server-side AEC engaged
    }
    cJSON_AddBoolToObject(features, "mcp", true);
    cJSON_AddItemToObject(root, "features", features);
    AddTextFontCapabilities(root);
    cJSON_AddStringToObject(root, "transport", "websocket");
    cJSON* audio_params = cJSON_CreateObject();
    cJSON_AddStringToObject(audio_params, "format", "opus");
    cJSON_AddNumberToObject(audio_params, "sample_rate", 16000);
    cJSON_AddNumberToObject(audio_params, "channels", 1);
    cJSON_AddNumberToObject(audio_params, "frame_duration", 60);
    cJSON_AddItemToObject(root, "audio_params", audio_params);
    char* str = cJSON_PrintUnformatted(root);
    std::string msg(str ? str : "");
    cJSON_free(str);
    cJSON_Delete(root);
    return msg;
}

bool Protocol::Connect(const std::string& url, const std::string& token,
                       const std::string& device_id, const std::string& client_id,
                       int version, int timeout_ms) {
    token_ = token;
    device_id_ = device_id;
    client_id_ = client_id;
    version_ = version;
    error_occurred_ = false;
    handshake_ok_ = false;

    ws_.OnMessage([this](const uint8_t* data, size_t len, bool binary) {
        if (binary) {
            HandleBinaryMessage(data, len);
        } else {
            HandleTextMessage(std::string(reinterpret_cast<const char*>(data), len));
        }
    });
    ws_.OnClose([this]() {
        connected_ = false;
        if (on_disconnected_) {
            on_disconnected_();
        }
    });

    if (!token_.empty()) {
        if (token_.find(' ') == std::string::npos) {
            ws_.SetHeader("Authorization", "Bearer " + token_);
        } else {
            ws_.SetHeader("Authorization", token_);
        }
    }
    ws_.SetHeader("Protocol-Version", std::to_string(version_.load()));
    ws_.SetHeader("Device-Id", device_id_);
    ws_.SetHeader("Client-Id", client_id_);

    fprintf(stderr, "[protocol] connecting to %s (version %d)\n", url.c_str(),
            version_.load());
    if (!ws_.Connect(url, timeout_ms)) {
        fprintf(stderr, "[protocol] ws connect error: %s\n", ws_.last_error().c_str());
        if (on_network_error_) {
            on_network_error_("connect failed: " + ws_.last_error());
        }
        return false;
    }

    if (!SendText(GetHelloMessage())) {
        return false;
    }

    // Wait for the server hello.
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!handshake_ok_ && std::chrono::steady_clock::now() < deadline) {
        if (!ws_.Poll(100)) {
            break;
        }
        if (!connected_) {
            break;
        }
    }

    if (!handshake_ok_) {
        error_occurred_ = true;
        if (on_network_error_) {
            on_network_error_("server hello timeout");
        }
        ws_.Close();
        return false;
    }

    connected_ = true;
    if (on_connected_) {
        on_connected_();
    }
    return true;
}

bool Protocol::Poll(int timeout_ms) {
    if (!connected_) {
        return false;
    }
    if (!ws_.Poll(timeout_ms)) {
        return false;
    }
    return connected_.load() && !error_occurred_.load();
}

std::string Protocol::session_id() const {
    std::lock_guard<std::mutex> lock(session_mutex_);
    return session_id_;
}

bool Protocol::SendText(const std::string& text) {
    if (!ws_.IsConnected()) {
        return false;
    }
    if (on_traffic_) {
        on_traffic_(false, text);
    }
    return ws_.SendText(text);
}

bool Protocol::SendAudio(std::unique_ptr<AudioStreamPacket> packet) {
    if (!connected_.load() || error_occurred_.load()) {
        return false;
    }
    if (version_.load() == 2) {
        std::string serialized(sizeof(BinaryProtocol2) + packet->payload.size(), '\0');
        auto* bp2 = reinterpret_cast<BinaryProtocol2*>(&serialized[0]);
        bp2->version = htons(static_cast<uint16_t>(version_.load()));
        bp2->type = 0;
        bp2->reserved = 0;
        bp2->timestamp = htonl(packet->timestamp);
        bp2->payload_size = htonl(static_cast<uint32_t>(packet->payload.size()));
        std::memcpy(bp2->payload, packet->payload.data(), packet->payload.size());
        return ws_.SendBinary(reinterpret_cast<const uint8_t*>(serialized.data()),
                              serialized.size());
    } else if (version_.load() == 3) {
        std::string serialized(sizeof(BinaryProtocol3) + packet->payload.size(), '\0');
        auto* bp3 = reinterpret_cast<BinaryProtocol3*>(&serialized[0]);
        bp3->type = 0;
        bp3->reserved = 0;
        bp3->payload_size = htons(static_cast<uint16_t>(packet->payload.size()));
        std::memcpy(bp3->payload, packet->payload.data(), packet->payload.size());
        return ws_.SendBinary(reinterpret_cast<const uint8_t*>(serialized.data()),
                              serialized.size());
    }
    // Version 1: raw Opus.
    return ws_.SendBinary(packet->payload.data(), packet->payload.size());
}

bool Protocol::ValidV2Frame(size_t len, uint32_t psize) {
    if (len < sizeof(BinaryProtocol2)) {
        return false;
    }
    // The subtractive form is overflow-safe on 32-bit (additive form wraps).
    return psize <= len - sizeof(BinaryProtocol2);
}

bool Protocol::ValidV3Frame(size_t len, uint16_t psize) {
    if (len < sizeof(BinaryProtocol3)) {
        return false;
    }
    return psize <= len - sizeof(BinaryProtocol3);
}

void Protocol::HandleBinaryMessage(const uint8_t* data, size_t len) {
    XZ_LOGD("recv binary frame: len=%zu version=%d", len, version_.load());
    if (version_.load() == 2) {
        if (len < sizeof(BinaryProtocol2)) {
            return;
        }
        auto* bp2 = reinterpret_cast<BinaryProtocol2*>(const_cast<uint8_t*>(data));
        uint16_t type = ntohs(bp2->type);
        uint32_t ts = ntohl(bp2->timestamp);
        uint32_t psize = ntohl(bp2->payload_size);
        if (!ValidV2Frame(len, psize)) {
            return;
        }
        if (on_incoming_audio_) {
            auto packet = std::make_unique<AudioStreamPacket>();
            packet->sample_rate = server_sample_rate_;
            packet->frame_duration = server_frame_duration_;
            packet->timestamp = ts;
            packet->payload.assign(bp2->payload, bp2->payload + psize);
            on_incoming_audio_(std::move(packet));
        }
    } else if (version_.load() == 3) {
        if (len < sizeof(BinaryProtocol3)) {
            return;
        }
        auto* bp3 = reinterpret_cast<BinaryProtocol3*>(const_cast<uint8_t*>(data));
        uint16_t psize = ntohs(bp3->payload_size);
        if (!ValidV3Frame(len, psize)) {
            return;
        }
        if (on_incoming_audio_) {
            auto packet = std::make_unique<AudioStreamPacket>();
            packet->sample_rate = server_sample_rate_;
            packet->frame_duration = server_frame_duration_;
            packet->timestamp = 0;
            packet->payload.assign(bp3->payload, bp3->payload + psize);
            on_incoming_audio_(std::move(packet));
        }
    } else {
        // Version 1: raw Opus.
        if (on_incoming_audio_) {
            auto packet = std::make_unique<AudioStreamPacket>();
            packet->sample_rate = server_sample_rate_;
            packet->frame_duration = server_frame_duration_;
            packet->timestamp = 0;
            packet->payload.assign(data, data + len);
            on_incoming_audio_(std::move(packet));
        }
    }
}

void Protocol::HandleTextMessage(const std::string& text) {
    if (on_traffic_) {
        on_traffic_(true, text);
    }
    cJSON* root = cJSON_Parse(text.c_str());
    if (root == nullptr) {
        fprintf(stderr, "[protocol] malformed JSON: %.200s\n", text.c_str());
        return;
    }
    cJSON* type = cJSON_GetObjectItem(root, "type");
    if (cJSON_IsString(type)) {
        if (std::strcmp(type->valuestring, "hello") == 0) {
            ParseServerHello(root);
        } else if (on_incoming_json_) {
            on_incoming_json_(root);
        }
    } else {
        fprintf(stderr, "[protocol] missing message type\n");
    }
    cJSON_Delete(root);
}

void Protocol::ParseServerHello(const cJSON* root) {
    const cJSON* transport = cJSON_GetObjectItem(root, "transport");
    if (transport != nullptr && cJSON_IsString(transport) &&
        std::strcmp(transport->valuestring, "websocket") == 0) {
        const cJSON* session_id_item = cJSON_GetObjectItem(root, "session_id");
        if (cJSON_IsString(session_id_item)) {
            std::lock_guard<std::mutex> lock(session_mutex_);
            session_id_ = session_id_item->valuestring;
        }
        const cJSON* audio_params = cJSON_GetObjectItem(root, "audio_params");
        if (cJSON_IsObject(audio_params)) {
            const cJSON* sample_rate = cJSON_GetObjectItem(audio_params, "sample_rate");
            if (cJSON_IsNumber(sample_rate)) {
                server_sample_rate_ = sample_rate->valueint;
            }
            const cJSON* frame_duration = cJSON_GetObjectItem(audio_params, "frame_duration");
            if (cJSON_IsNumber(frame_duration)) {
                server_frame_duration_ = frame_duration->valueint;
            }
        }
        handshake_ok_ = true;
        fprintf(stderr, "[protocol] server hello ok, session=%s rate=%d dur=%dms\n",
                session_id().c_str(), server_sample_rate_, server_frame_duration_);
    }
}

bool Protocol::SendStartListening(ListeningMode mode) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "session_id", session_id().c_str());
    cJSON_AddStringToObject(root, "type", "listen");
    cJSON_AddStringToObject(root, "state", "start");
    const char* mode_str = "auto";
    if (mode == kListeningModeManualStop) {
        mode_str = "manual";
    } else if (mode == kListeningModeRealtime) {
        mode_str = "realtime";
    }
    cJSON_AddStringToObject(root, "mode", mode_str);
    char* str = cJSON_PrintUnformatted(root);
    std::string msg(str ? str : "");
    cJSON_free(str);
    cJSON_Delete(root);
    return SendText(msg);
}

bool Protocol::SendStopListening() {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "session_id", session_id().c_str());
    cJSON_AddStringToObject(root, "type", "listen");
    cJSON_AddStringToObject(root, "state", "stop");
    char* str = cJSON_PrintUnformatted(root);
    std::string msg(str ? str : "");
    cJSON_free(str);
    cJSON_Delete(root);
    return SendText(msg);
}

bool Protocol::SendAbortSpeaking(int reason) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "session_id", session_id().c_str());
    cJSON_AddStringToObject(root, "type", "abort");
    cJSON_AddStringToObject(root, "reason",
                            reason == 1 ? "wake_word_detected" : "user_interrupt");
    char* str = cJSON_PrintUnformatted(root);
    std::string msg(str ? str : "");
    cJSON_free(str);
    cJSON_Delete(root);
    return SendText(msg);
}

bool Protocol::SendWakeWordDetected(const std::string& wake_word) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "session_id", session_id().c_str());
    cJSON_AddStringToObject(root, "type", "listen");
    cJSON_AddStringToObject(root, "state", "detect");
    cJSON_AddStringToObject(root, "text", wake_word.c_str());
    char* str = cJSON_PrintUnformatted(root);
    std::string msg(str ? str : "");
    cJSON_free(str);
    cJSON_Delete(root);
    return SendText(msg);
}

bool Protocol::SendTextMessage(const std::string& text) {
    // Same wire format as wake-word detection: the server treats `text` as a
    // recognized utterance and runs the intent + LLM flow.
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "session_id", session_id().c_str());
    cJSON_AddStringToObject(root, "type", "listen");
    cJSON_AddStringToObject(root, "state", "detect");
    cJSON_AddStringToObject(root, "text", text.c_str());
    char* str = cJSON_PrintUnformatted(root);
    std::string msg(str ? str : "");
    cJSON_free(str);
    cJSON_Delete(root);
    return SendText(msg);
}

bool Protocol::SendMcpMessage(const std::string& message) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "session_id", session_id().c_str());
    cJSON_AddStringToObject(root, "type", "mcp");
    cJSON* payload = cJSON_Parse(message.c_str());
    if (payload != nullptr) {
        cJSON_AddItemToObject(root, "payload", payload);
    } else {
        cJSON_AddStringToObject(root, "payload", message.c_str());
    }
    char* str = cJSON_PrintUnformatted(root);
    std::string msg(str ? str : "");
    cJSON_free(str);
    cJSON_Delete(root);
    return SendText(msg);
}

void Protocol::Close() {
    ws_.Close();
    connected_ = false;
}

}  // namespace xzcli
