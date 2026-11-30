#pragma once

#include "application/ports/Storage.h"

namespace planthub::platform {

using SnapshotBytes = std::vector<std::uint8_t>;
inline constexpr std::size_t maxConfigBytes = 4096;
inline constexpr std::size_t maxRuntimeBytes = 3072;

// 编码失败返回空，超限字段不会截断。业务和板级校验由 Application/Core 继续执行。
std::optional<SnapshotBytes> encodeConfig(const application::ConfigSnapshot& snapshot);
std::optional<SnapshotBytes> encodeRuntime(const application::RuntimeSnapshot& snapshot);
application::LoadResult<application::ConfigSnapshot> decodeConfig(const SnapshotBytes& bytes);
application::LoadResult<application::RuntimeSnapshot> decodeRuntime(const SnapshotBytes& bytes);

}  // namespace planthub::platform
