#pragma once

namespace planthub::platform {

enum class HistoryAuthorization { None, Pending, Complete, Unavailable };
enum class HistoryProbe { Usable, Unmountable, Error };
enum class BlankPartition { Blank, NonBlank, ReadError };
enum class HistoryCommissionResult { Ready, Protected, NonBlank, ReadError, JournalError, FormatError, MountError };

inline bool historyMountAllowed(HistoryAuthorization state) {
    return state == HistoryAuthorization::None || state == HistoryAuthorization::Complete;
}

// 只有专用串口授权调用此入口。授权日志先于格式化，完成日志先于开放历史写入。
template <typename Probe, typename Blank, typename Save, typename Format>
HistoryCommissionResult commissionHistory(HistoryAuthorization state, Probe probe, Blank blank, Save save, Format format) {
    using Result = HistoryCommissionResult;
    if (state == HistoryAuthorization::Complete) {
        return Result::Protected;
    }
    if (state == HistoryAuthorization::Unavailable) {
        return Result::JournalError;
    }
    const auto existing = probe();
    if (existing == HistoryProbe::Usable) {
        if (state == HistoryAuthorization::Pending) {
            return save(HistoryAuthorization::Complete) ? Result::Ready : Result::JournalError;
        }
        return Result::Protected;
    }
    if (existing == HistoryProbe::Error) {
        return Result::MountError;
    }
    if (state == HistoryAuthorization::None) {
        const auto evidence = blank();
        if (evidence != BlankPartition::Blank) {
            return evidence == BlankPartition::NonBlank ? Result::NonBlank : Result::ReadError;
        }
        if (!save(HistoryAuthorization::Pending)) {
            return Result::JournalError;
        }
    }
    if (!format()) {
        return Result::FormatError;
    }
    if (probe() != HistoryProbe::Usable) {
        return Result::MountError;
    }
    return save(HistoryAuthorization::Complete) ? Result::Ready : Result::JournalError;
}

}  // namespace planthub::platform
