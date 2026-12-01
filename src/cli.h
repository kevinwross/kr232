#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "krc/vmcli/parse.h"
#include "krc/vmcli/spec.h"
#include "krc/vmcli/version.h"

// kr232's adoption of the `krvm surface 1` CLI (ADR 0074, docs/vm-cli.md in the
// compiler checkout). The family tables live in `krc::vmcli`; this header declares
// the VmSpec the executable parses against and the exit-status mapping, so the
// emulator and its unit tests read one copy.
//
// The family table is used unchanged except for `--quiet`, a host flag added here:
// suppressing the deprecation warnings on stderr is a kr232 convenience the frozen
// surface-1 table does not carry, and `--dump-schema` must keep printing the
// family document, so the addition stays local to this repository.
namespace kr232::cli {

// The three kr232 extensions from `krc::vmcli` plus the local `--quiet` flag. The
// family entries are copied from `krc::vmcli::kKr232Extensions` rather than
// repeated, so a change there reaches this table.
inline constexpr std::array<krc::vmcli::OptionSpec, 4> kExtensions{{
    krc::vmcli::kKr232Extensions[0],
    krc::vmcli::kKr232Extensions[1],
    krc::vmcli::kKr232Extensions[2],
    krc::vmcli::option("--quiet", krc::vmcli::OptionClass::Extension,
                       krc::vmcli::kFlagValue, krc::vmcli::kVmKr232,
                       "suppress deprecation warnings on stderr"),
}};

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
