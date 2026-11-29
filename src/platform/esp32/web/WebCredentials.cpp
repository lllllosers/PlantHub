#include "WebCredentials.h"

#include <algorithm>
#include <esp_random.h>
#include <mbedtls/base64.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <nvs.h>

namespace planthub::platform {
namespace {
constexpr char namespaceName[] = "planthub-web";
constexpr char verifierKey[] = "admin";
constexpr unsigned char version = 1;
constexpr std::size_t saltSize = 16;
constexpr unsigned iterations = 60'000;

bool equalBytes(const unsigned char* a, const unsigned char* b, std::size_t size) {
    unsigned difference = 0;
    for (std::size_t i = 0; i < size; ++i) difference |= a[i] ^ b[i];
    return difference == 0;
}

bool validPassword(std::string_view password) {
    return password.size() >= 12 && password.size() <= 64 &&
        std::all_of(password.begin(), password.end(), [](unsigned char ch) { return ch >= 0x21 && ch <= 0x7e; });
}
}  // namespace

bool WebCredentials::derive(std::string_view password, const Record& record, Hash& hash) {
    return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
        reinterpret_cast<const unsigned char*>(password.data()), password.size(),
        record.data() + 1, saltSize, iterations, hash.size(), hash.data()) == 0;
}

void WebCredentials::load() {
    state_ = State::Unavailable;
    cachedHeader_.reset();
    nvs_handle_t handle;
    const auto opened = nvs_open(namespaceName, NVS_READONLY, &handle);
    if (opened == ESP_ERR_NVS_NOT_FOUND) state_ = State::Missing;
    if (opened != ESP_OK) return;
    std::size_t size = record_.size();
    const auto result = nvs_get_blob(handle, verifierKey, record_.data(), &size);
    nvs_close(handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) state_ = State::Missing;
    if (result == ESP_OK && size == record_.size() && record_[0] == version) state_ = State::Ready;
}

#ifdef PLANTHUB_COMMISSION_STORAGE
bool WebCredentials::enroll(std::string_view password) {
    if (state_ != State::Missing || !validPassword(password)) return false;
    Record next{};
    next[0] = version;
    esp_fill_random(next.data() + 1, saltSize);
    Hash verifier{};
    if (!derive(password, next, verifier)) return false;
    std::copy(verifier.begin(), verifier.end(), next.begin() + 1 + saltSize);
    mbedtls_platform_zeroize(verifier.data(), verifier.size());
    nvs_handle_t handle;
    if (nvs_open(namespaceName, NVS_READWRITE, &handle) != ESP_OK) return false;
    const bool saved = nvs_set_blob(handle, verifierKey, next.data(), next.size()) == ESP_OK &&
                       nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    if (!saved) {
        state_ = State::Unavailable;
        return false;
    }
    load();
    return ready() && record_ == next;
}
#endif

bool WebCredentials::matches(std::string_view header, core::MonotonicMs now) {
    if (!ready() || header.substr(0, 6) != "Basic " || header.size() > 102) return false;
    const auto encoded = header.substr(6);
    const auto* bytes = reinterpret_cast<const unsigned char*>(encoded.data());
    Hash fingerprint{};
    if (mbedtls_sha256(bytes, encoded.size(), fingerprint.data(), 0) != 0) return false;
    if (cachedHeader_ && equalBytes(fingerprint.data(), cachedHeader_->data(), fingerprint.size())) return true;
    if (failedAt_ && (now < *failedAt_ || now - *failedAt_ < 1500)) return false;
    // 验证结果只短路已经认证过的同一凭据。错误请求依然受速率限制。
    std::array<unsigned char, 72> decoded{};
    std::size_t size = 0;
    bool valid = false;
    if (mbedtls_base64_decode(decoded.data(), decoded.size(), &size, bytes, encoded.size()) == 0) {
        const std::string_view credentials(reinterpret_cast<const char*>(decoded.data()), size);
        if (credentials.substr(0, 6) == "admin:" && validPassword(credentials.substr(6))) {
            Hash verifier{};
            valid = derive(credentials.substr(6), record_, verifier) &&
                equalBytes(verifier.data(), record_.data() + 1 + saltSize, verifier.size());
            mbedtls_platform_zeroize(verifier.data(), verifier.size());
        }
    }
    mbedtls_platform_zeroize(decoded.data(), decoded.size());
    if (valid) cachedHeader_ = fingerprint;
    else failedAt_ = now;
    return valid;
}

}  // namespace planthub::platform
