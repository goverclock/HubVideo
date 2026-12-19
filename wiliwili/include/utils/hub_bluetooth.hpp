#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <utility>
#include <vector>

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace hub {
class BluetoothAudio {
    using Clock = std::chrono::steady_clock;
public:
    struct Device {
        std::string id;
        std::string name;
    };
    enum class Status { Disabled, Waiting, Connected, Busy, Missing, Unavailable, Failed,
                        RadioOff, Pending, TimedOut, Releasing, ReleaseFailed,
                        Cycling, Restored, CycleFailed, EnableFailed, Exhausted };
    struct Query {
        Status status = Status::Unavailable;
        std::vector<Device> devices;
        std::string name;
        uint32_t error = 0;
    };

    explicit BluetoothAudio(std::filesystem::path path) : path(std::move(path)) {
        std::ifstream input(this->path);
        std::string saved;
        if (std::getline(input, saved) && valid(saved)) selected = saved;
#ifdef __SWITCH__
        appletHook(&cookie, [](AppletHookType event, void* self) {
            if (event == AppletHookType_OnResume ||
                (event == AppletHookType_OnFocusState && appletGetFocusState() == AppletFocusState_InFocus))
                static_cast<BluetoothAudio*>(self)->wakeup = true;
        }, this);
#endif
        restart();
    }

    ~BluetoothAudio() {
#ifdef __SWITCH__
        appletUnhook(&cookie);
#endif
    }

    bool choose(const Device& device) {
        if (!device.id.empty() && !valid(device.id)) return false;
        std::error_code error;
        if (device.id.empty()) {
            std::filesystem::remove(path, error);
            if (error) return false;
        } else {
            std::filesystem::create_directories(path.parent_path(), error);
            if (error) return false;
            std::ofstream output(path, std::ios::trunc);
            output << device.id << '\n';
            output.close();
            if (!output) return false;
        }
        selected = device.id;
        name = device.name;
        restart();
        return true;
    }

    const std::string& selection() const { return selected; }

    std::string detail() const {
        const auto prefix = name.empty() ? std::string{} : name + " · ";
        switch (status) {
            case Status::Disabled: return "关闭 · 选择已配对的音箱或耳机";
            case Status::Connected: return prefix + "已连接";
            case Status::Waiting: return prefix + "正在连接";
            case Status::Busy: return prefix + "其他音频设备正在使用";
            case Status::Missing: return "请在系统设置中重新配对并选择";
            case Status::Unavailable: return "蓝牙服务不可用" + errorText();
            case Status::Cycling: return "正在重置蓝牙，请勿休眠或退出";
            case Status::Restored: return prefix + "蓝牙已开启，准备重连";
            case Status::CycleFailed: return "系统未能重置蓝牙" + errorText();
            case Status::EnableFailed: return "正在尝试重新开启蓝牙" + errorText();
            case Status::RadioOff: return "系统蓝牙已关闭";
            case Status::Pending: return prefix + "系统正在连接蓝牙音频";
            case Status::TimedOut: return prefix + "连接超时，正在重试";
            case Status::Releasing: return prefix + "正在重新建立连接";
            case Status::ReleaseFailed: return prefix + "无法断开旧连接" + errorText();
            case Status::Failed: return prefix + "正在后台重试" + errorText();
            case Status::Exhausted: return prefix + "蓝牙连接失败 · 可手动重连" + errorText();
        }
        return {};
    }

    bool cycling() const { return status == Status::Cycling; }
    bool takeFailureNotice() { return std::exchange(failureNotice, false); }
    void requestList() { if (!cycling()) listRequested = true; }

    void resetRadio() {
        if (selected.empty() || cycling()) return;
        restart();
        listRequested = false;
        cycleRequested = true;
        status = Status::Cycling;
    }

    void reconnect() {
        if (selected.empty()) return;
        restart();
        resetRequested = true;
        status = Status::Releasing;
    }

    bool update(Query& list, bool& showList, Clock::time_point now = Clock::now()) {
        bool changed = false;
        if (wakeup.exchange(false) && !confirming && scheduled && !rounds && !serviceFailures && !selected.empty() &&
            !resetRequested && !resetting && !releasing && !cycling()) {
            restart();
            next = now + std::chrono::seconds(3);
            changed = true;
        }
        if (work.valid()) {
            if (work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return changed;
            Query result;
            try { result = work.get(); } catch (...) {}
            resetting = false;
            if (listing) {
                list = std::move(result);
                showList = true;
                return changed;
            }
            if (result.status == Status::EnableFailed) restoreNeeded = scheduled = true;
            if (result.status == Status::Restored) restoreNeeded = false;
            if (requestGeneration == generation) {
                if (confirming) {
                    if (result.status != Status::Connected)
                        return observeDisconnect(result.status, now);
                    confirming = failureNotice = restoreNeeded = false;
                }
                if (!result.name.empty() && name != result.name) {
                    name = result.name;
                    changed = true;
                }
                if (releasing && result.status == Status::Connected) {
                    // Disconnect is asynchronous. Don't mistake the old session for a successful reconnect.
                    if (now < releaseDeadline) {
                        next = now + std::chrono::milliseconds(500);
                        return changed;
                    }
                    result.status = Status::ReleaseFailed;
                }
                if (result.status != Status::Unavailable) releasing = false;
                if (result.error || result.status != Status::Waiting) {
                    if (result.error != lastError) changed = true;
                    lastError = result.error;
                }
                changed = changed || status != result.status;
                status = result.status;
                if (status != Status::Unavailable && status != Status::EnableFailed) serviceFailures = 0;
                if (status == Status::Connected || status == Status::Busy || status == Status::RadioOff) {
                    if (status == Status::Connected) rounds = 0;
                    // Monitor after success as well, including during playback.
                    checks = 0;
                    next = now + std::chrono::seconds(5);
                } else if (status == Status::Restored || status == Status::CycleFailed) {
                    ++rounds;
                    checks = 0;
                    next = now;
                } else if (status == Status::Unavailable || status == Status::EnableFailed) {
                    checks = 0;
                    next = now;
                    if (++serviceFailures >= maxRounds) {
                        stopRetries(now);
                        changed = true;
                    }
                } else if (status == Status::Releasing) {
                    releasing = true;
                    releaseDeadline = now + std::chrono::seconds(5);
                    next = now;
                } else if (status == Status::Waiting || status == Status::Pending ||
                           status == Status::Failed || status == Status::ReleaseFailed) {
                    // Only wait for an outstanding asynchronous connection, never for a rejected one.
                    next = now + std::chrono::seconds(1);
                    if (++checks >= 9 || status == Status::Failed || status == Status::ReleaseFailed) {
                        if (status == Status::Waiting) status = Status::Failed;
                        if (status == Status::Pending) status = Status::TimedOut;
                        changed = true;
                        releasing = false;
                        checks = 0;
                        if (rounds >= maxRounds) stopRetries(now);
                        else automaticCycle = true;
                        next = now;
                    }
                } else scheduled = false;
            }
        }
        if (!listRequested && (!scheduled || now < next)) return changed;
#ifdef __SWITCH__
        if (appletGetFocusState() != AppletFocusState_InFocus) return changed;
#endif
        listing = listRequested;
        listRequested = false;
        const bool manualRelease = !listing && std::exchange(resetRequested, false);
        const bool manualCycle = !listing && std::exchange(cycleRequested, false);
        const bool cycle = manualCycle || (!listing && std::exchange(automaticCycle, false));
        resetting = manualRelease || (!listing && !cycle && !releasing && rounds < maxRounds && checks == 6);
        if (cycle) {
            status = Status::Cycling;
            changed = true;
        }
        requestGeneration = generation;
        try {
            work = std::async(std::launch::async, query, listing ? std::string{} : selected,
                checks == 0 || resetting, resetting, cycle, !manualRelease && !manualCycle,
                !listing && restoreNeeded, !listing && confirming);
        } catch (...) {
            resetting = false;
            if (confirming) return observeDisconnect(Status::Unavailable, now);
            scheduled = !selected.empty() || restoreNeeded;
            next = now;
            status = Status::Unavailable;
            if (!listing && ++serviceFailures >= maxRounds) stopRetries(now);
            changed = true;
        }
        return changed;
    }

    static Query query(const std::string& target, bool connect, bool reset = false, bool cycle = false,
                       bool automatic = false, bool restoreOnly = false, bool observeOnly = false) {
        Query result;
#ifdef __SWITCH__
        if (hosversionBefore(13, 0, 0) || R_FAILED(btmsysInitialize())) return result;
        struct Session { ~Session() { btmsysExit(); } } session;
        if (observeOnly) {
            // The connect command can fail while the system itself is reconnecting.
            BtmAudioDevice devices[8]{};
            int32_t count = 0;
            if (R_FAILED(btmsysGetConnectedAudioDevices(devices, 8, &count))) return result;
            for (int i = 0; i < std::min<int32_t>(count, 8); ++i) {
                if (address(devices[i].addr) == target) {
                    result.status = Status::Connected;
                    return result;
                }
            }
            bool pending = false;
            if (R_SUCCEEDED(btmsysIsConnectingAudioDevice(&pending)))
                result.status = pending ? Status::Pending : Status::Waiting;
            return result;
        }
        if (restoreOnly) {
            bool on = false;
            result.status = R_SUCCEEDED(btmsysGetRadioOnOff(&on)) && on ?
                Status::Restored : enableRadio(result.error);
            return result;
        }
        BtmAudioDevice paired[10]{}, active[8]{};
        int32_t count = 0;
        if (R_FAILED(btmsysGetPairedAudioDevices(paired, 10, &count))) return result;
        BtmAudioDevice* match = nullptr;
        for (int index = 0; index < std::clamp<int32_t>(count, 0, 10); ++index) {
            auto& item = paired[index];
            std::string label(item.name, std::find(item.name, item.name + sizeof(item.name), '\0'));
            label.erase(std::remove_if(label.begin(), label.end(), [](unsigned char ch) { return ch < 32; }), label.end());
            if (label.empty()) label = "蓝牙音频设备";
            result.devices.push_back({address(item.addr), label});
            if (result.devices.back().id == target) {
                result.name = label;
                match = &item;
            }
        }
        if (target.empty()) result.status = Status::Disabled;
        else if (!match) result.status = Status::Missing;
        else if (R_SUCCEEDED(btmsysGetConnectedAudioDevices(active, 8, &count))) {
            bool enabled = true;
            const auto radioResult = btmsysGetRadioOnOff(&enabled);
            if (cycle && R_FAILED(radioResult)) {
                result.status = Status::CycleFailed;
                result.error = radioResult;
                return result;
            }
            if (R_SUCCEEDED(radioResult) && !enabled) {
                result.status = Status::RadioOff;
                return result;
            }
            // A late successful connection must win over a queued automatic reset.
            if (automatic && count > 0 && (cycle || reset)) {
                result.status = count == 1 && address(active[0].addr) == target ? Status::Connected : Status::Busy;
                return result;
            }
            if (cycle) {
                if (count != 0 && (count != 1 || address(active[0].addr) != target)) {
                    result.status = Status::Busy;
                    return result;
                }
                result.status = cycleRadio(result.error);
                return result;
            }
            if (count > 0) {
                result.status = Status::Busy;
                for (int index = 0; index < std::min<int32_t>(count, 8); ++index)
                    if (address(active[index].addr) == target) result.status = Status::Connected;
                if (reset && count == 1 && result.status == Status::Connected) {
                    result.error = btmsysDisconnectAudioDevice(match->addr);
                    result.status = result.error ? Status::ReleaseFailed : Status::Releasing;
                }
            } else {
                bool inProgress = false;
                if (R_FAILED(btmsysIsConnectingAudioDevice(&inProgress))) return result;
                result.status = inProgress ? Status::Pending : Status::Waiting;
                if (reset && inProgress) {
                    result.error = btmsysDisconnectAudioDevice(match->addr);
                    result.status = result.error ? Status::ReleaseFailed : Status::Releasing;
                } else if (connect && !inProgress) {
                    result.error = btmsysConnectAudioDevice(match->addr);
                    if (result.error) result.status = Status::Failed;
                }
            }
        }
#endif
        return result;
    }

private:
#ifdef __SWITCH__
    // Run on the query worker. Keep the same service session until the radio is back,
    // even if the UI loses focus while the controllers are disconnected.
    static Status cycleRadio(uint32_t& error) {
        if (appletGetFocusState() != AppletFocusState_InFocus) return Status::CycleFailed;
        error = btmsysDisableRadio();
        if (error) return Status::CycleFailed;
        bool off = false;
        for (int i = 0; i < 10; ++i) {
            svcSleepThread(150000000LL);
            bool on = true;
            error = btmsysGetRadioOnOff(&on);
            if (!error && !on) { off = true; break; }
        }
        // After a successful disable request always attempt restoration, even on a read error.
        const auto restored = enableRadio(error);
        return !off && restored == Status::Restored ? Status::CycleFailed : restored;
    }

    static Status enableRadio(uint32_t& error) {
        for (int attempt = 0; attempt < 3; ++attempt) {
            error = btmsysEnableRadio();
            for (int i = 0; i < 8; ++i) {
                svcSleepThread(150000000LL);
                bool on = false;
                const auto status = btmsysGetRadioOnOff(&on);
                if (!status && on) {
                    error = 0;
                    return Status::Restored;
                }
                if (status && !error) error = status;
            }
        }
        return Status::EnableFailed;
    }
#endif
    std::string errorText() const {
        if (!lastError) return {};
        return " · " + std::to_string(2000 + (lastError & 0x1ff)) + "-" +
            std::to_string(10000 + ((lastError >> 9) & 0x1fff)).substr(1);
    }
    static bool valid(const std::string& id) {
        return id.size() == 12 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
    }
#ifdef __SWITCH__
    static std::string address(const BtdrvAddress& addr) {
        const char* hex = "0123456789abcdef";
        std::string id;
        for (const auto byte : addr.address) {
            id += hex[byte >> 4];
            id += hex[byte & 15];
        }
        return id;
    }
    AppletHookCookie cookie{};
#endif
    void stopRetries(Clock::time_point now) {
        automaticCycle = releasing = false;
        confirming = true;
        idleSamples = 0;
        status = Status::Pending;
        next = confirmStart = now;
    }
    bool observeDisconnect(Status observation, Clock::time_point now) {
        if (status == Status::Exhausted) {
            next = now + std::chrono::seconds(5);
            return false;
        }
        next = now + std::chrono::milliseconds(500);
        idleSamples = observation == Status::Waiting ? idleSamples + 1 : 0;
        if (now - confirmStart < std::chrono::seconds(8)) return false;
        if (idleSamples >= 2) {
            status = Status::Exhausted;
            failureNotice = true;
            return true;
        }
        if (observation == Status::Unavailable && status != Status::Unavailable) {
            status = Status::Unavailable;
            return true;
        }
        return false;
    }
    void restart() {
        rounds = serviceFailures = 0;
        failureNotice = confirming = false;
        ++generation;
        automaticCycle = false;
        cycleRequested = false;
        releasing = false;
        resetRequested = false;
        lastError = 0;
        checks = 0;
        scheduled = !selected.empty() || restoreNeeded;
        status = scheduled ? Status::Waiting : Status::Disabled;
        next = {};
    }
    std::filesystem::path path;
    std::string selected, name;
    std::atomic<bool> wakeup{false};
    Clock::time_point next{}, releaseDeadline{};
    Status status = Status::Disabled;
    bool listRequested = false, listing = false, scheduled = false;
    bool resetRequested = false, resetting = false, releasing = false;
    bool cycleRequested = false;
    bool automaticCycle = false, restoreNeeded = false;
    static constexpr unsigned maxRounds = 3;
    unsigned rounds = 0, serviceFailures = 0;
    bool failureNotice = false;
    bool confirming = false;
    unsigned idleSamples = 0;
    Clock::time_point confirmStart{};
    uint32_t lastError = 0;
    unsigned generation = 0, requestGeneration = 0, checks = 0;
    std::future<Query> work;
};
}
