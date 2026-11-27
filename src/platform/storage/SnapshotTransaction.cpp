#include "platform/storage/SnapshotTransaction.h"

namespace planthub::platform {
namespace {

using namespace application;
using Kind = SnapshotKind;
using Bank = SnapshotBank;

bool isDataBank(std::optional<Bank> bank) {
    return bank == Bank::A || bank == Bank::B;
}

Bank inactiveBank(std::optional<Bank> selected) {
    return selected == Bank::A ? Bank::B : Bank::A;
}

LoadResult<RuntimeSnapshot> loadRuntimeSelection(SnapshotStorage& storage, LoadResult<Bank> selected) {
    if (selected.status != LoadStatus::Loaded) {
        return {selected.status, {}};
    }
    if (selected.snapshot == Bank::InitialSeed) {
        RuntimeSnapshot seed;
        seed.initializing = true;
        return {LoadStatus::Loaded, seed};
    }
    if (!isDataBank(selected.snapshot)) {
        return {LoadStatus::Corrupt, {}};
    }
    const auto bytes = storage.read(Kind::Runtime, *selected.snapshot);
    return bytes.snapshot ? decodeRuntime(*bytes.snapshot) : LoadResult<RuntimeSnapshot>{bytes.status, {}};
}

bool preparingConfig(SnapshotStorage& storage, const LoadResult<Bank>& runtime) {
    const auto seed = loadRuntimeSelection(storage, runtime);
    return seed.status == LoadStatus::Loaded && seed.snapshot && seed.snapshot->initializing;
}

bool reclaim(SnapshotStorage& storage, Kind kind, const LoadResult<Bank>& selected, bool noSelectionYet) {
    if (isDataBank(selected.snapshot)) {
        return storage.discard(kind, inactiveBank(selected.snapshot));
    }
    // 初始化尚无选中数据时，可重写被中断的候选。其他缺失或异常选择保留现场。
    return !noSelectionYet || (storage.discard(kind, Bank::A) && storage.discard(kind, Bank::B));
}

}  // namespace

LoadResult<ConfigSnapshot> SnapshotTransaction::loadConfig(SnapshotStorage& storage) {
    if (selectionUncertain_) {
        return {LoadStatus::ReadFailed, {}};
    }
    const auto selected = storage.selection(Kind::Config);
    if (selected.status == LoadStatus::Missing && preparingConfig(storage, storage.selection(Kind::Runtime))) {
        return {LoadStatus::FirstUse, {}};
    }
    if (selected.status != LoadStatus::Loaded) {
        return {selected.status, {}};
    }
    if (!isDataBank(selected.snapshot)) {
        return {LoadStatus::Corrupt, {}};
    }
    const auto bytes = storage.read(Kind::Config, *selected.snapshot);
    return bytes.snapshot ? decodeConfig(*bytes.snapshot) : LoadResult<ConfigSnapshot>{bytes.status, {}};
}

LoadResult<RuntimeSnapshot> SnapshotTransaction::loadRuntime(SnapshotStorage& storage) {
    if (selectionUncertain_) {
        return {LoadStatus::ReadFailed, {}};
    }
    return loadRuntimeSelection(storage, storage.selection(Kind::Runtime));
}

bool SnapshotTransaction::publish(SnapshotStorage& storage, Kind kind, Bank bank) {
    // 选择可能已写入但尚未能确认。本次启动不能据此覆盖或删除任一候选。
    selectionUncertain_ = !storage.select(kind, bank);
    return !selectionUncertain_;
}

bool SnapshotTransaction::provision(SnapshotStorage& storage) {
    if (selectionUncertain_) {
        return false;
    }
    for (const auto kind : {Kind::Config, Kind::Runtime}) {
        if (storage.selection(kind).status != LoadStatus::Missing ||
            storage.read(kind, Bank::A).status != LoadStatus::Missing ||
            storage.read(kind, Bank::B).status != LoadStatus::Missing) {
            return false;
        }
    }
    // 单条 NVS 选择值确认授权及确定的空种子，避免出现授权与种子分两次提交的窗口。
    return publish(storage, Kind::Runtime, Bank::InitialSeed);
}

bool SnapshotTransaction::save(SnapshotStorage& storage, Kind kind, const SnapshotBytes& bytes) {
    if (selectionUncertain_) {
        return false;
    }

    const auto config = storage.selection(Kind::Config);
    const auto runtime = storage.selection(Kind::Runtime);
    const bool needsDefault = config.status == LoadStatus::Missing && preparingConfig(storage, runtime);
    const bool seedSelected = runtime.status == LoadStatus::Loaded && runtime.snapshot == Bank::InitialSeed;
    const auto& selected = kind == Kind::Config ? config : runtime;
    const bool firstSave = kind == Kind::Config ? needsDefault : seedSelected;
    if (!isDataBank(selected.snapshot) && !firstSave) {
        return false;
    }

    // 两类提交串行。清理未选中的旧副本后，整个命名空间只需容纳一份新候选。
    if (!reclaim(storage, Kind::Config, config, needsDefault) ||
        !reclaim(storage, Kind::Runtime, runtime, seedSelected)) {
        return false;
    }
    const auto target = inactiveBank(selected.snapshot);
    return storage.stage(kind, target, bytes) && publish(storage, kind, target);
}

}  // namespace planthub::platform
