#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <stdexcept>
#include <functional>
#include <utility>
#include <vector>

namespace rdna {

enum class ClockDomain : std::uint16_t { Gfx = 0, Soc = 1, Uclk = 2, Fclk = 3 };

struct ClockLimits { int minimum{}; int maximum{}; };
struct SmuSnapshot { std::wstring backend; ClockLimits gfx, fclk, soc; };
// A failed write can still have taken effect. Recovery is attempted for each
// domain whose first command was sent, including the command that failed.
struct SmuApplyError : std::runtime_error {
    std::vector<std::wstring> diagnostics;
    SmuApplyError(const std::string& message, std::vector<std::wstring> details)
        : std::runtime_error(message), diagnostics(std::move(details)) {}
};
void RecoverClockDomains(const SmuSnapshot& snapshot, const std::vector<ClockDomain>& touched,
    const std::function<void(ClockDomain, bool, int)>& send, std::vector<std::wstring>& diagnostics);

struct ClockRequest {
    ClockDomain domain{};
    std::optional<int> minimum;
    std::optional<int> maximum;
    bool releaseMaximum{};
};

using SmuClockSend = std::function<void(ClockDomain, bool, int)>;
std::vector<std::wstring> ApplyClockRequests(const SmuSnapshot& snapshot, const std::vector<ClockRequest>& requests, const SmuClockSend& send);
std::vector<std::wstring> ResetClockDomains(const SmuSnapshot& snapshot, const SmuClockSend& send);

struct Range { int minimum{}; int maximum{}; int step{ 1 }; };
struct TuningValue {
    int value{};
    Range range{};
    bool available{};
};
struct AdlxSnapshot {
    std::wstring gpuName;
    std::wstring version;
    TuningValue gfxMax, voltage, vramMax, memoryTiming, powerLimit;
    struct FanPoint { int temperature{}; int speed{}; bool operator==(const FanPoint&) const = default; };
    struct Fan {
        bool available{}, zeroRpmSupported{}, zeroRpm{}, zeroRpmDefault{};
        bool minSpeedSupported{};
        Range speedRange{}, temperatureRange{};
        TuningValue minSpeed, defaultMinSpeed;
        std::vector<FanPoint> curve, defaultCurve;
    } fan;
};
struct AdlxRequest {
    std::optional<int> gfxMax, voltage, vramMax, memoryTiming, powerLimit;
};
struct FanRequest {
    std::optional<bool> zeroRpm;
    std::optional<int> minSpeed;
    std::optional<std::vector<AdlxSnapshot::FanPoint>> curve;
};
// Returns fields that could not be read back or differ from the request.
std::vector<std::wstring> VerifyAdlxRequest(const AdlxSnapshot& actual, const AdlxRequest& request, const FanRequest& fan);
struct GfxLinkedPlan { int target{}; std::optional<int> softMaximum; bool releaseMaximum{}; int offset{}; };

std::wstring DomainName(ClockDomain domain);
ClockLimits ReadSmuLimits(ClockDomain domain);
SmuSnapshot ReadSmu();
std::vector<std::wstring> ApplySmu(const std::vector<ClockRequest>& requests);
std::vector<std::wstring> RestoreSmuDefaults();
void ValidateClockRequest(const ClockRequest& request, ClockLimits limits);
std::uint64_t FindEcamBaseInTable(const std::vector<std::uint8_t>& table, unsigned bus);

AdlxSnapshot ReadAdlx();
std::vector<std::wstring> ApplyAdlx(const AdlxRequest& request);
std::vector<std::wstring> ApplyFan(const FanRequest& request);
std::vector<std::wstring> ResetFanToDefault();
void ValidateFanCurve(const std::vector<AdlxSnapshot::FanPoint>& curve, Range speed, Range temperature);

GfxLinkedPlan PlanLinkedGfx(int target, int currentOffset, ClockLimits native, Range offsetRange);
ClockLimits RecoverGfxBaseLimits(ClockLimits current, int appliedOffset);

} // namespace rdna
