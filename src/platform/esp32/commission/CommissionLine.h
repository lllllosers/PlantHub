#pragma once

#include <array>
#include <string_view>

namespace planthub::platform {

// 每个物理端口独立拼接命令，拒绝超长行或控制字符，且不回显。
class CommissionLine {
public:
    template <typename Command, typename Reject>
    void consume(int byte, Command command, Reject reject) {
        if (byte == '\r' || byte == '\n') {
            if (invalid_) {
                reject();
            } else if (length_) {
                command(std::string_view(bytes_.data(), length_));
            }
            bytes_.fill(0);
            length_ = 0;
            invalid_ = false;
        } else if (!invalid_) {
            if (byte < 0x20 || byte > 0x7e || length_ == bytes_.size()) {
                invalid_ = true;
            } else {
                bytes_[length_++] = static_cast<char>(byte);
            }
        }
    }

private:
    std::array<char, 80> bytes_{};
    std::size_t length_ = 0;
    bool invalid_ = false;
};

}  // namespace planthub::platform
