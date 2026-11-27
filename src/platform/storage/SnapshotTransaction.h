#pragma once

#include "platform/storage/SnapshotCodec.h"

namespace planthub::platform {

enum class SnapshotKind { Config, Runtime };
enum class SnapshotBank : std::uint8_t { A = 0x10, B = 0x11, InitialSeed = 0x12 };

// 每次修改成功均表示后端已完成提交。InitialSeed 仅是运行状态的选择值，不对应数据键。
class SnapshotStorage {
public:
    virtual ~SnapshotStorage() = default;
    virtual application::LoadResult<SnapshotBank> selection(SnapshotKind kind) = 0;
    virtual application::LoadResult<SnapshotBytes> read(SnapshotKind kind, SnapshotBank bank) = 0;
    virtual bool discard(SnapshotKind kind, SnapshotBank bank) = 0;
    virtual bool stage(SnapshotKind kind, SnapshotBank bank, const SnapshotBytes& bytes) = 0;
    virtual bool select(SnapshotKind kind, SnapshotBank bank) = 0;
};

// 共享实例由调用方串行使用，选择提交结果不确定时须等待重启重新读盘。
class SnapshotTransaction {
public:
    application::LoadResult<application::ConfigSnapshot> loadConfig(SnapshotStorage& storage);
    application::LoadResult<application::RuntimeSnapshot> loadRuntime(SnapshotStorage& storage);
    bool provision(SnapshotStorage& storage);
    bool save(SnapshotStorage& storage, SnapshotKind kind, const SnapshotBytes& bytes);

private:
    bool publish(SnapshotStorage& storage, SnapshotKind kind, SnapshotBank bank);
    bool selectionUncertain_ = false;
};

}  // namespace planthub::platform
