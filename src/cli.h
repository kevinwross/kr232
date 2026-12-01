#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "krc/vmcli/parse.h"
#include "krc/vmcli/spec.h"
#include "krc/vmcli/version.h"

// kr232's adoption of the `krvm surface 1` CLI (ADR 0074, docs/vm-cli.md in the
// compiler checkout). The family tables live in `krc::vmcli`; this header declares
// the VmSpec the executable parses against and the exit-status mapping, so the
// emulator and its unit tests read one copy.
//
// The family table is used unchanged except for `--quiet` and the three display
// options, which are kr232's own: suppressing the deprecation warnings on stderr
// is a front-end convenience the frozen surface-1 table does not carry, and the
// display options selected by ADR 0074's host surface are presented (with the
// presenter) by this VM only for now. `--dump-schema` must keep printing the
// family document, so every addition stays local to this repository and out of
// the schema golden.
namespace kr232::cli {

// The display values the parser validates. `headless` is the canonical spelling;
// `null` names the presenter backend it selects and is accepted as the same
// mode.
inline constexpr std::string_view kDisplayValues = "auto|window|headless|null";
inline constexpr std::string_view kDisplaySourceValues = "auto|framebuffer|text";

// The three kr232 extensions from `krc::vmcli` plus the local `--quiet` flag and
// the display options. The family entries are copied from
// `krc::vmcli::kKr232Extensions` rather than repeated, so a change there reaches
// this table.
inline constexpr std::array<krc::vmcli::OptionSpec, 7> kExtensions{{
    krc::vmcli::kKr232Extensions[0],
    krc::vmcli::kKr232Extensions[1],
    krc::vmcli::kKr232Extensions[2],
    krc::vmcli::option("--quiet", krc::vmcli::OptionClass::Extension,
                       krc::vmcli::kFlagValue, krc::vmcli::kVmKr232,
                       "suppress deprecation warnings on stderr"),
    // Default off: without one of these three options every existing command line
    // produces the same output and process status it did before the display
    // existed.
    krc::vmcli::option(
        "--display", krc::vmcli::OptionClass::Extension,
        krc::vmcli::value_spec(krc::vmcli::ValueKind::Enum, 0,
                               "<auto|window|headless|null>", {}, kDisplayValues),
        krc::vmcli::kVmKr232,
        "open a host window (auto/window) or render headlessly (headless/null); off "
        "unless given"),
    krc::vmcli::option(
        "--display-source", krc::vmcli::OptionClass::Extension,
        krc::vmcli::value_spec(krc::vmcli::ValueKind::Enum, 0,
                               "<auto|framebuffer|text>", {}, kDisplaySourceValues),
        krc::vmcli::kVmKr232,
        "what the display presents: the committed frame or the terminal grid",
        krc::vmcli::defaults({}, {}, {}, "auto")),
    krc::vmcli::option("--screenshot", krc::vmcli::OptionClass::Extension,
                       krc::vmcli::kPathValue, krc::vmcli::kVmKr232,
                       "write the presented image as a binary PPM when the run stops"),
}};

// The three display options accept both the family `--name value` form and the
// attached `--name=value` form they are documented with. The frozen parser takes
// a value only as the following argument, so the attached spelling is split here
// before parsing; the pieces are views into the original argument, so no storage
// is copied and `--` still ends option parsing with the guest arguments intact.
inline constexpr std::array<std::string_view, 3> kAttachedValueOptions{{
    "--display",
    "--display-source",
    "--screenshot",
}};

[[nodiscard]] inline std::vector<std::string_view> expand_attached_values(
    std::span<const std::string_view> args) {
    std::vector<std::string_view> expanded;
    expanded.reserve(args.size() + 2);
    bool guest_only = false;
    for (const std::string_view argument : args) {
        if (guest_only) {
            expanded.push_back(argument);
            continue;
        }
        if (argument == "--") {
            guest_only = true;
            expanded.push_back(argument);
            continue;
        }
        bool split = false;
        for (const std::string_view name : kAttachedValueOptions) {
            if (argument.size() > name.size() &&
                argument.compare(0, name.size(), name) == 0 &&
                argument[name.size()] == '=') {
                expanded.push_back(argument.substr(0, name.size()));
                expanded.push_back(argument.substr(name.size() + 1));
                split = true;
                break;
            }
        }
        if (!split) {
            expanded.push_back(argument);
        }
    }
    return expanded;
}

// The kr232 row of the family table: same id, display name, image description,
// budget unit and legacy exit codes as `krc::vmcli::kVms`.
inline constexpr krc::vmcli::VmSpec kVm = krc::vmcli::make_vm(
    "kr232", "KR232", "a flat binary or a .kr232 image", krc::vmcli::VmId::Kr232,
    "instructions", kExtensions,
    krc::vmcli::kFamilyExitCodes[krc::vmcli::vm_index(krc::vmcli::VmId::Kr232)]);

// A reason the machine stopped. `Clean` carries the guest's own exit status, which
// both policies pass through verbatim; the other kinds are host-caused stops that
// the selected policy maps to a process status.
enum class StopKind : std::uint8_t { Clean, Budget, Trap, HostError, Usage };

// Maps a stop to the process status under `policy` (docs/vm-cli.md, "Exit-code
// policy"). `legacy` is each VM's pre-surface-1 behaviour — kr232 answers 0 for a
// budget stop, 2 for a host or usage error and 1 for a trap. `family` answers 124
// for the budget, 125 for a host error (usage included) and 126 for a trap; a
// guest status passes through under both.
[[nodiscard]] constexpr int exit_status(
    const krc::vmcli::ExitPolicy& policy, const krc::vmcli::LegacyExitCodes& legacy,
    StopKind kind, int guest_status) noexcept {
    if (kind == StopKind::Clean) {
        return guest_status;
    }
    if (policy.kind == krc::vmcli::ExitPolicyKind::Family) {
        switch (kind) {
            case StopKind::Budget: return policy.budget;
            case StopKind::Trap: return policy.trap;
            case StopKind::HostError:
            case StopKind::Usage: return policy.host_error;
            case StopKind::Clean: break;
        }
        return policy.host_error;
    }
    switch (kind) {
        case StopKind::Budget: return legacy.budget;
        case StopKind::Trap: return legacy.trap;
        case StopKind::HostError: return legacy.host_error;
        case StopKind::Usage: return legacy.usage;
        case StopKind::Clean: break;
    }
    return guest_status;
}

}  // namespace kr232::cli
