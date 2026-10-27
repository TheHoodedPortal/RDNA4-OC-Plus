#include "../src/hardware.hpp"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
int failures{};
void Check(bool condition, const char* name) {
    if (!condition) { std::cerr << "FAIL: " << name << '\n'; ++failures; }
}
template<class Fn>
void Throws(Fn&& function, const char* name) {
    try { function(); Check(false, name); }
    catch (const std::exception&) {}
}
}

int main() {
    using namespace rdna;
    const ClockLimits stock{ 500,3300 };
    ValidateClockRequest({ ClockDomain::Gfx,600,3200,false }, stock);
    ValidateClockRequest({ ClockDomain::Gfx,{}, {},true }, stock);
    Check(true, "valid SMU limits accepted");
    Throws([&] { ValidateClockRequest({ ClockDomain::Gfx,3400,{},false }, stock); }, "out-of-range SMU minimum rejected");
    Throws([&] { ValidateClockRequest({ ClockDomain::Gfx,3200,3100,false }, stock); }, "inverted SMU limits rejected");
    Throws([&] { ValidateClockRequest({ ClockDomain::Soc,{}, {},true }, stock); }, "non-GFX automatic release rejected");
    Throws([&] { ValidateClockRequest({ ClockDomain::Gfx,{},3100,true }, stock); }, "release plus numeric maximum rejected");
    Throws([&] { ValidateClockRequest({ ClockDomain::Gfx,{},65535,false }, {0,70000}); }, "reserved SMU frequency rejected");
    Throws([&] { ValidateClockRequest({ ClockDomain::Fclk,{},65534,false }, {0,70000}); }, "FCLK wire offset cannot encode reserved value");

    std::vector<std::uint8_t> mcfg(76, 0);
    std::memcpy(mcfg.data(), "MCFG", 4);
    const std::uint32_t mcfgSize = static_cast<std::uint32_t>(mcfg.size());
    std::memcpy(mcfg.data() + 4, &mcfgSize, sizeof(mcfgSize));
    const std::uint64_t firstBase = 0x80000000, secondBase = 0x90000000;
    std::memcpy(mcfg.data() + 44, &firstBase, sizeof(firstBase));
    mcfg[54] = 0; mcfg[55] = 31;
    std::memcpy(mcfg.data() + 60, &secondBase, sizeof(secondBase));
    mcfg[70] = 32; mcfg[71] = 63;
    Check(FindEcamBaseInTable(mcfg, 40) == secondBase, "MCFG selects the allocation covering the GPU bus");
    Throws([&] { FindEcamBaseInTable(mcfg, 64); }, "MCFG rejects a bus outside its allocations");
    mcfg[70] = 10;
    Throws([&] { FindEcamBaseInTable(mcfg, 20); }, "MCFG rejects overlapping matching allocations");
    mcfg.pop_back();
    Throws([&] { FindEcamBaseInTable(mcfg, 0); }, "truncated MCFG table rejected");

    const SmuSnapshot recoverySnapshot{L"test", {500,3300}, {400,2000}, {600,1600}};
    std::vector<std::string> recoveryCalls;
    std::vector<std::wstring> recoveryLog;
    RecoverClockDomains(recoverySnapshot, {ClockDomain::Gfx, ClockDomain::Fclk},
        [&](ClockDomain domain, bool maximum, int frequency) {
            recoveryCalls.push_back(std::to_string(static_cast<int>(domain)) + (maximum ? ":max:" : ":min:") + std::to_string(frequency));
            if (domain == ClockDomain::Gfx && maximum) throw std::runtime_error("injected failure");
        }, recoveryLog);
    Check(recoveryCalls == std::vector<std::string>{"0:max:3300", "0:min:500", "3:max:2001", "3:min:400"},
        "recovery tries both bounds of touched domains and continues after a failed command");
    Check(recoveryLog.size() == 4 && recoveryLog[0].find(L"failed") != std::wstring::npos &&
        recoveryLog[1].find(L"unverified") != std::wstring::npos, "recovery reports failures and unverified successes");
    recoveryCalls.clear(); recoveryLog.clear();
    RecoverClockDomains(recoverySnapshot, {}, [&](ClockDomain, bool, int) { recoveryCalls.push_back("unexpected"); }, recoveryLog);
    Check(recoveryCalls.empty() && recoveryLog.empty(), "recovery leaves untouched domains alone");

    // Exercise the same write orchestration used by the hardware transport.
    std::vector<std::string> commands;
    const auto record = [&](ClockDomain domain, bool maximum, int frequency) {
        commands.push_back(std::to_string(static_cast<int>(domain)) + (maximum ? ":max:" : ":min:") + std::to_string(frequency));
    };
    const std::vector<ClockRequest> requests{{ClockDomain::Gfx, 600, 3200, false}, {ClockDomain::Fclk, 500, 1900, false}};
    ApplyClockRequests(recoverySnapshot, requests, record);
    Check(commands == std::vector<std::string>{"0:max:3200", "0:min:600", "3:max:1901", "3:min:500"}, "apply sends both requested domains in order");
    commands.clear();
    Throws([&] { ApplyClockRequests(recoverySnapshot, {{ClockDomain::Gfx, 600, 3200, false}, {ClockDomain::Soc, 2000, {}, false}}, record); }, "apply rejects invalid later request");
    Check(commands.empty(), "all requests validated before first SMU write");
    for (int failAt = 1; failAt <= 4; ++failAt) {
        commands.clear(); int calls = 0; bool reported = false;
        try {
            ApplyClockRequests(recoverySnapshot, requests, [&](ClockDomain domain, bool maximum, int frequency) {
                record(domain, maximum, frequency);
                if (++calls == failAt) throw std::runtime_error("injected write failure");
            });
        } catch (const SmuApplyError& ex) { reported = !ex.diagnostics.empty(); }
        Check(reported, "failed SMU apply carries recovery diagnostics");
        const std::size_t expected = static_cast<std::size_t>(failAt) + (failAt <= 2 ? 2 : 4);
        Check(commands.size() == expected, "failed SMU write recovers exactly the touched domains");
        Check(commands[static_cast<std::size_t>(failAt)] == "0:max:3300" && commands[static_cast<std::size_t>(failAt)+1] == "0:min:500", "GFX recovery is attempted after each failure");
        if (failAt > 2) Check(commands[static_cast<std::size_t>(failAt)+2] == "3:max:2001" && commands[static_cast<std::size_t>(failAt)+3] == "3:min:400", "FCLK recovery is attempted when touched");
    }
    commands.clear(); int resetCalls = 0; bool resetReported = false;
    try {
        ResetClockDomains(recoverySnapshot, [&](ClockDomain domain, bool maximum, int frequency) {
            record(domain, maximum, frequency);
            if (++resetCalls == 3) throw std::runtime_error("injected reset failure");
        });
    } catch (const SmuApplyError& ex) { resetReported = !ex.diagnostics.empty(); }
    Check(resetReported && commands == std::vector<std::string>{"0:max:65535", "0:min:0", "3:max:65535", "0:max:3300", "0:min:500", "3:max:2001", "3:min:400"}, "failed reset recovers only touched domains");

    AdlxSnapshot actual{};
    actual.voltage = {-100, {-500, 0, 1}, true};
    actual.fan.zeroRpmSupported = true; actual.fan.zeroRpm = false;
    AdlxRequest requested{}; requested.voltage = -100;
    FanRequest requestedFan{}; requestedFan.zeroRpm = false;
    Check(VerifyAdlxRequest(actual, requested, requestedFan).empty(), "matching ADLX and false Zero RPM readback verified");
    actual.voltage.value = -90;
    Check(VerifyAdlxRequest(actual, requested, requestedFan).size() == 1, "different ADLX value is not verified");
    actual.voltage.available = false; actual.fan.zeroRpmSupported = false;
    Check(VerifyAdlxRequest(actual, requested, requestedFan).size() == 2, "unavailable requested values are not verified");

    const Range offset{ -500,1000,1 };
    Check(RecoverGfxBaseLimits({500,4450},1000).maximum==3450, "applied positive ADLX offset removed from live GFX DPM ceiling");
    Check(RecoverGfxBaseLimits({500,3350},-100).maximum==3450, "applied negative ADLX offset removed from live GFX DPM ceiling");
    Check(RecoverGfxBaseLimits({4450,4450},1000).minimum==3450, "high live GFX soft minimum does not abort startup range recovery");
    Throws([&] { RecoverGfxBaseLimits({500,600},1000); }, "inconsistent live GFX/ADLX ranges rejected");
    auto raised = PlanLinkedGfx(3850, 0, stock, offset);
    Check(raised.releaseMaximum && !raised.softMaximum && raised.target == 3850 && raised.offset == 550, "GFX extension releases SMU ceiling and computes ADLX offset");
    auto backedOff = PlanLinkedGfx(3600, raised.offset, stock, offset);
    Check(backedOff.releaseMaximum && !backedOff.softMaximum && backedOff.target == 3600 && backedOff.offset == 550, "backing off GFX maximum preserves the raised ADLX offset");
    auto native = PlanLinkedGfx(3200, backedOff.offset, stock, offset);
    Check(!native.releaseMaximum && native.softMaximum == 3200 && native.offset == 550, "native-range target keeps numeric SMU maximum without lowering ADLX offset");
    auto smallExtension = PlanLinkedGfx(3301, 0, stock, { -500,1000,100 });
    Check(smallExtension.target == 3400 && smallExtension.offset == 100, "small positive GFX extension uses first positive step");
    auto stepped = PlanLinkedGfx(3551, 0, stock, { -500,1000,100 });
    Check(stepped.target == 3600 && stepped.offset == 300, "GFX extension snaps to a supported coarse ADLX offset step");
    auto coarseBackoff = PlanLinkedGfx(3451, stepped.offset, stock, { -500,1000,100 });
    Check(coarseBackoff.target == 3500 && coarseBackoff.offset == 300, "coarse-step backoff stays aligned and retains offset");
    Throws([&] { PlanLinkedGfx(400, 0, stock, offset); }, "GFX target below DPM minimum rejected");
    Throws([&] { PlanLinkedGfx(4320, 0, stock, { -500,1000,100 }); }, "GFX target above linked driver range rejected");

    const Range fanPercent{ 20,100,5 }, fanTemperature{ 30,100,1 };
    const std::vector<AdlxSnapshot::FanPoint> fanCurve{{30,25},{50,35},{70,55},{90,85}};
    ValidateFanCurve(fanCurve, fanPercent, fanTemperature);
    Check(true, "valid monotonic fan curve accepted");
    Throws([&] { ValidateFanCurve({{30,25},{50,45},{70,40}}, fanPercent, fanTemperature); }, "decreasing fan speed rejected");
    Throws([&] { ValidateFanCurve({{30,25},{30,45}}, fanPercent, fanTemperature); }, "duplicate fan temperatures rejected");
    Throws([&] { ValidateFanCurve({{30,25},{50,105}}, fanPercent, fanTemperature); }, "fan speed outside live range rejected");

    if (failures) {
        std::cerr << failures << " core test(s) failed.\n";
        return EXIT_FAILURE;
    }
    std::cout << "All core validation and GFX-link policy tests passed.\n";
    return EXIT_SUCCESS;
}
