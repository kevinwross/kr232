#include <kr232/frame.h>
#include <kr232/loader.h>
#include <kr232/decoder.h>
#include <span>
#include <kr232/machine.h>
#include <kr232/version.h>

#include <cstdio>
#include <deque>
#include <iostream>
#include <utility>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

void usage(std::FILE* out) {
    std::fputs(
        "usage: kr232 <command> [options]\n"
        "  vm <image> [--base <hex>] [--max-steps <n>] [--frame-hash]\n"
        "               run a flat or .kr232 image; --base 0 reads the entry from 0x0100\n"
        "               --max-steps <n> instruction budget (default 1000000; 0 = no limit)\n"
        "               --input <text> queues display input, --user <image> runs a user program\n"
        "               --inputfile <path> queues a file's contents, then reads stdin\n"
        "               --console reads display input from stdin and writes display output to stdout\n"
        "               --transcript prints the debug serial bytes and the display grid\n"
        "               --trace keeps the last 40 instructions for a trap report\n"
        "               --symbols <file> labels the trap PC and stack from a\n"
        "               `krc --dump-symbols` listing\n"
        "               --break <addr> [--break-max <n>] dumps state at an address\n"
        "               --watch <addr>, --watch-page <addr>, --watch-fp report writes\n"
        "  --version    print the version and exit\n"
        "  --help       print this text and exit\n",
        out);
}

bool read_file(const char* path, std::vector<std::uint8_t>& bytes) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return false;
    }
    bytes.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return input.good() || input.eof();
}

// A function range from a `krc --dump-symbols` listing:
//   function Game::newQuadrant 0x1cdf4-0x1dc02 frame=692 type=void
// The name is whatever sits between "function " and the range, so an operator
// spelled with spaces still parses.
struct FunctionSymbol {
    std::string name;
    std::uint32_t start = 0;
    std::uint32_t end = 0;
};

std::vector<FunctionSymbol> load_symbols(const char* path) {
    std::vector<FunctionSymbol> symbols;
    std::vector<std::uint8_t> bytes;
    if (!read_file(path, bytes)) {
        std::fprintf(stderr, "kr232: cannot read symbols '%s'\n", path);
        return symbols;
    }
    const std::string text(bytes.begin(), bytes.end());
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t line_end = text.find('\n', at);
        const std::string line =
            text.substr(at, line_end == std::string::npos ? std::string::npos : line_end - at);
        at = line_end == std::string::npos ? text.size() : line_end + 1;
        if (line.rfind("function ", 0) != 0) {
            continue;
        }
        const std::size_t range = line.rfind(" 0x");
        if (range == std::string::npos) {
            continue;
        }
        const char* numbers = line.c_str() + range + 1;
        char* parsed = nullptr;
        const unsigned long start = std::strtoul(numbers, &parsed, 0);
        if (parsed == numbers || *parsed != '-') {
            continue;
        }
        const char* end_text = parsed + 1;
        const unsigned long end = std::strtoul(end_text, &parsed, 0);
        if (parsed == end_text) {
            continue;
        }
        symbols.push_back({line.substr(9, range - 9), static_cast<std::uint32_t>(start),
                           static_cast<std::uint32_t>(end)});
    }
    std::sort(symbols.begin(), symbols.end(),
              [](const FunctionSymbol& left, const FunctionSymbol& right) {
                  return left.start < right.start;
              });
    return symbols;
}

std::string label_for(const std::vector<FunctionSymbol>& symbols, std::uint32_t address) {
    const FunctionSymbol* found = nullptr;
    for (const auto& symbol : symbols) {
        if (symbol.start > address) {
            break;
        }
        found = &symbol;
    }
    if (found == nullptr || address >= found->end) {
        return {};
    }
    if (address == found->start) {
        return found->name;
    }
    char offset[24] = {};
    std::snprintf(offset, sizeof offset, "+0x%04x", address - found->start);
    return found->name + offset;
}

const char* vector_name(unsigned vector) {
    switch (vector) {
        case 1: return "breakpoint";
        case 2: return "illegal instruction";
        case 3: return "illegal operand";
        case 4: return "address error";
        case 5: return "external interrupt";
        case 6: return "timer interrupt";
        case 7: return "console interrupt";
        case 8: return "protection";
        case 9: return "system call";
        default: return "reserved";
    }
}

}  // namespace

// The command names are fixed by kr232-impl.md §1: krcompiler's
// RunKr232Image.cmake launches `kr232 vm <image> --max-steps <n>`.
int main(int argc, char** argv) {
    if (argc < 2) {
        usage(stderr);
        return 2;
    }
    if (std::strcmp(argv[1], "--version") == 0) {
        const auto text = kr232::version();
        std::printf("%.*s\n", static_cast<int>(text.size()), text.data());
        return 0;
    }
    if (std::strcmp(argv[1], "--help") == 0) {
        usage(stdout);
        return 0;
    }
    if (std::strcmp(argv[1], "vm") != 0) {
        usage(stderr);
        return 2;
    }
    if (argc < 3) {
        std::fputs("kr232: vm needs an image path\n", stderr);
        return 2;
    }

    const char* image_path = argv[2];
    std::uint32_t base = 0;
    std::string user_path;
    std::string symbols_path;
    std::uint64_t max_steps = 1000000;
    bool want_frame_hash = false;
    bool want_trace = false;
    bool want_watch = false;
    std::uint32_t watch_address = 0;
    bool want_break = false;
    std::uint32_t break_address = 0;
    unsigned break_limit = 1;
    unsigned break_hits = 0;
    bool want_fp = false;
    bool want_page = false;
    std::uint32_t page_base = 0;
    std::vector<std::uint32_t> page_before;
    std::deque<std::pair<std::uint32_t, std::string>> trace;
    bool want_transcript = false;
    bool console_mode = false;
    // Text queued on the display before the run, so a program that reads standard
    // input can be tested without a terminal. It is the display's input queue; the
    // console page is the separate debug serial stream.
    std::string input_text;
    bool stdin_fallback = false;
    for (int i = 3; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frame-hash") == 0) {
            want_frame_hash = true;
        } else if (std::strcmp(argv[i], "--trace") == 0) {
            want_trace = true;
        } else if (std::strcmp(argv[i], "--break") == 0 && i + 1 < argc) {
            break_address = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 0));
            want_break = true;

        } else if (std::strcmp(argv[i], "--watch") == 0 && i + 1 < argc) {
            watch_address = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 0));
            want_watch = true;
        } else if (std::strcmp(argv[i], "--watch-fp") == 0) {
            want_fp = true;
        } else if (std::strcmp(argv[i], "--watch-page") == 0 && i + 1 < argc) {
            page_base = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 0)) & ~0xFFFu;
            want_page = true;
        } else if (std::strcmp(argv[i], "--break-max") == 0 && i + 1 < argc) {
            break_limit = static_cast<unsigned>(std::strtoul(argv[++i], nullptr, 0));
        } else if (std::strcmp(argv[i], "--transcript") == 0) {
            want_transcript = true;
        } else if (std::strcmp(argv[i], "--base") == 0 && i + 1 < argc) {
            base = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 0));
        } else if (std::strcmp(argv[i], "--user") == 0 && i + 1 < argc) {
            user_path = argv[++i];
        } else if (std::strcmp(argv[i], "--input") == 0 && i + 1 < argc) {
            input_text = argv[++i];
        } else if (std::strcmp(argv[i], "--inputfile") == 0 && i + 1 < argc) {
            const char* path = argv[++i];
            std::vector<std::uint8_t> bytes;
            if (!read_file(path, bytes)) {
                std::fprintf(stderr, "kr232: cannot read '%s'\n", path);
                return 2;
            }
            input_text.assign(bytes.begin(), bytes.end());
            stdin_fallback = true;
        } else if (std::strcmp(argv[i], "--console") == 0) {
            console_mode = true;
        } else if (std::strcmp(argv[i], "--symbols") == 0 && i + 1 < argc) {
            symbols_path = argv[++i];
        } else if (std::strcmp(argv[i], "--max-steps") == 0 && i + 1 < argc) {
            max_steps = std::strtoull(argv[++i], nullptr, 0);
        } else {
            std::fprintf(stderr, "kr232: unknown option '%s'\n", argv[i]);
            return 2;
        }
    }

    const std::vector<FunctionSymbol> symbols =
        symbols_path.empty() ? std::vector<FunctionSymbol>{} : load_symbols(symbols_path.c_str());

    std::vector<std::uint8_t> image;
    if (!read_file(image_path, image)) {
        std::fprintf(stderr, "kr232: cannot read '%s'\n", image_path);
        return 2;
    }

    kr232::Machine machine;
    const kr232::LoadOutcome loaded = kr232::load_image(machine, image, base);
    if (!loaded.ok) {
        std::fprintf(stderr, "kr232: %s\n", loaded.error.c_str());
        return 2;
    }

    // A user image is preloaded where user-mode code must live; its entry reaches
    // the kernel in R2, which is where the kernel reads the address it enters.
    if (!user_path.empty()) {
        std::vector<std::uint8_t> user_image;
        if (!read_file(user_path.c_str(), user_image)) {
            std::fprintf(stderr, "kr232: cannot read '%s'\n", user_path.c_str());
            return 2;
        }
        // Loading a user image points PC at its entry, which is not where the
        // machine should start: the kernel runs first and enters the program
        // itself. Keep the kernel's PC across the load.
        const std::uint32_t kernel_pc = machine.pc();
        const kr232::LoadOutcome user_loaded =
            kr232::load_image(machine, user_image, 0x08000000u);
        machine.set_pc(kernel_pc);
        if (user_loaded.ok && user_loaded.entry < 0x08000000u) {
            // The image carries its own base, so one linked at the default base
            // lands below user RAM and its first fetch traps. Say which mistake
            // it is instead of letting the program fault with a bare vector 8.
            std::fprintf(stderr,
                         "kr232: the user image is based at 0x%08X, below user RAM; "
                         "link it with --base=0x08000000\n",
                         static_cast<unsigned>(user_loaded.entry));
            return 2;
        }
        if (!user_loaded.ok) {
            std::fprintf(stderr, "kr232: user image: %s\n", user_loaded.error.c_str());
            return 2;
        }
        machine.set_reg(2, user_loaded.entry);
    }

    // Standard input and output are the display. Scripted input is queued before the
    // run; an interactive source refills a line only when the guest asks for one.
    machine.display().push_text(input_text);
    if (console_mode || stdin_fallback) {
        machine.devices().set_terminal_input_refill([&machine] {
            std::string line;
            if (std::getline(std::cin, line)) {
                machine.display().push_text(line + "\n");
            } else {
                machine.devices().close_terminal_input();
            }
        });
        machine.devices().set_terminal_output_sink([](std::uint8_t byte) {
            std::fputc(byte, stdout);
            std::fflush(stdout);
        });
    } else {
        // No interactive source: --input (if any) is the whole script, so a read past
        // it reports end of input instead of waiting for a key that cannot come.
        machine.devices().close_terminal_input();
    }

    // A zero budget is the family's "run until the machine stops" spelling.
    const bool unlimited = max_steps == 0;
    std::uint64_t steps = 0;

    // The display grid is what a program wrote to standard output; printing it is how
    // a transcript check reads the screen without a renderer. The console page is the
    // debug serial stream, printed separately when a program wrote to it. A trapping
    // run prints it too: the screen at the fault is the state that led there.
    const auto print_transcript = [&]() {
        const auto& devices = machine.devices();
        std::string console;
        for (const std::uint8_t byte : devices.console_output()) {
            if (byte >= 0x20 || byte == '\n' || byte == '\t') {
                console.push_back(static_cast<char>(byte));
            }
        }
        if (!console.empty()) {
            std::printf("console:\n%s\n", console.c_str());
        }
        const krc::display::TextDisplay& display = machine.display();
        std::printf("transcript:\n");
        for (std::uint16_t y = 0; y < display.rows(); ++y) {
            std::string row;
            row.reserve(display.cols());
            for (std::uint16_t x = 0; x < display.cols(); ++x) {
                const std::uint16_t code = display.cell(y, x).code;
                row.push_back(code >= 0x20 && code <= 0x7E ? static_cast<char>(code) : ' ');
            }
            while (!row.empty() && row.back() == ' ') {
                row.pop_back();
            }
            std::printf("%s\n", row.c_str());
        }
    };

    // The interrupt frame's saved FP starts the walk: ENTER stores the caller's FP at
    // [FP] and CALL left the return address at [FP+4] (kr232-isa.md §10.7). Guest
    // memory is untrusted, so the walk is bounded, needs 4-byte alignment and a
    // strictly rising FP, and says so rather than looping on a corrupt chain.
    const auto print_stack = [&](std::uint32_t fault_pc, std::uint32_t interrupted_sp) {
        std::fprintf(stderr, "  stack:\n");
        std::vector<std::uint32_t> shown;
        const auto print = [&](unsigned depth, std::uint32_t pc) {
            const std::string label = label_for(symbols, pc);
            std::fprintf(stderr, "    #%u 0x%08x%s%s\n", depth, pc,
                         label.empty() ? "" : "  ", label.c_str());
            shown.push_back(pc);
        };
        print(0, fault_pc);
        // The interrupted FP is still in R13; R12 points at the trap frame, not at
        // the guest's call chain.
        std::uint32_t frame = machine.reg(kr232::Machine::kFp);
        unsigned depth = 1;
        while (depth <= 16 && frame != 0) {
            if ((frame & 3u) != 0u ||
                static_cast<std::uint64_t>(frame) + 8 > machine.memory().ram_bytes()) {
                std::fprintf(stderr, "    (unwindable at 0x%08x)\n", frame);
                break;
            }
            std::uint32_t return_pc = 0;
            std::uint32_t next = 0;
            if (machine.memory().read32(frame + 4, return_pc) != kr232::Access::Ok ||
                machine.memory().read32(frame, next) != kr232::Access::Ok) {
                std::fprintf(stderr, "    (unwindable at 0x%08x)\n", frame);
                break;
            }
            if (return_pc == 0) {
                // The frame is readable even when the chain is not: the saved FP
                // and the return slot are still clues, so print them raw.
                std::fprintf(stderr,
                             "    (frame 0x%08x: [fp]=0x%08x [fp+4]=0x%08x)\n",
                             frame, next, return_pc);
                break;
            }
            print(depth, return_pc);
            ++depth;
            if (next <= frame) {
                break;
            }
            frame = next;
        }
        // A broken or absent frame chain still leaves return addresses in the
        // words above the interrupted SP. Scan them and label each word that lands
        // inside a known function: a heuristic, so each is marked a candidate.
        if (shown.size() < 2) {
            if (interrupted_sp != 0) {
                const std::uint64_t limit = std::min<std::uint64_t>(
                    static_cast<std::uint64_t>(interrupted_sp) + 256,
                    machine.memory().ram_bytes());
                std::fprintf(stderr, "    scan from sp=0x%08x:\n", interrupted_sp);
                bool found = false;
                for (std::uint32_t at = interrupted_sp;
                     static_cast<std::uint64_t>(at) + 4 <= limit; at += 4) {
                    std::uint32_t word = 0;
                    if (machine.memory().read32(at, word) != kr232::Access::Ok ||
                        word == 0) {
                        continue;
                    }
                    const std::string label = label_for(symbols, word);
                    if (label.empty() ||
                        std::find(shown.begin(), shown.end(), word) != shown.end()) {
                        continue;
                    }
                    std::fprintf(stderr, "      sp+0x%02x 0x%08x  %s  (candidate)\n",
                                 at - interrupted_sp, word, label.c_str());
                    found = true;
                }
                if (!found) {
                    std::fprintf(stderr, "      (no candidate return addresses)\n");
                }
            }
        }
    };

    while (unlimited || steps < max_steps) {
        const std::uint32_t step_pc = machine.pc();
        if (want_trace) {
            // The instruction about to run, so a trap names its cause. Decoded here
            // because the machine has already moved on after the step.
            std::uint8_t bytes[8] = {};
            for (std::size_t i = 0; i < sizeof bytes; ++i) {
                std::uint8_t byte = 0;
                if (machine.memory().read8(step_pc + static_cast<std::uint32_t>(i), byte) ==
                    kr232::Access::Ok) {
                    bytes[i] = byte;
                }
            }
            const kr232::Decoded decoded = kr232::decode(std::span<const std::uint8_t>(bytes));
            trace.emplace_back(step_pc, decoded.ok ? decoded.text : std::string("(data)"));
            if (trace.size() > 40) {
                trace.pop_front();
            }
        }
        if (want_break && machine.pc() == break_address) {
            // The state at a named instruction: the argument registers, the frame and
            // stack pointers, and the words just below the stack pointer, which is
            // where a callee's incoming slots live.
            std::printf("break at 0x%08x: r2=0x%08x r3=0x%08x r4=0x%08x r5=0x%08x r6=0x%08x r7=0x%08x r8=0x%08x fp=0x%08x sp=0x%08x\n",
                        step_pc, machine.reg(2), machine.reg(3), machine.reg(4), machine.reg(5),
                        machine.reg(6), machine.reg(7), machine.reg(8), machine.reg(13),
                        machine.reg(15));
            for (int word = -2; word <= 4; ++word) {
                std::uint32_t value = 0;
                const std::int64_t at = static_cast<std::int64_t>(machine.reg(8)) +
                                        static_cast<std::int64_t>(4 * word);
                if (at >= 0) {
                    (void)machine.memory().read32(static_cast<std::uint32_t>(at), value);
                }
                std::printf("  [r8%+3d] = 0x%08x\n", 4 * word, value);
            }
            for (int word = 1; word <= 4; ++word) {
                std::uint32_t value = 0;
                (void)machine.memory().read32(machine.reg(13) - static_cast<std::uint32_t>(4 * word), value);
                std::printf("  [fp-%2d] = 0x%08x\n", 4 * word, value);
            }
            if (++break_hits >= break_limit) {
                return 0;
            }
        }
        if (want_page) {
            if (page_before.empty()) {
                page_before.assign(1024, 0);
                for (std::uint32_t word = 0; word < 1024; ++word) {
                    (void)machine.memory().read32(page_base + 4 * word, page_before[word]);
                }
            }
        }
        const std::uint32_t fp_before = machine.reg(13);
        std::uint32_t watched_before = 0;
        if (want_watch) {
            (void)machine.memory().read32(watch_address, watched_before);
        }
        const kr232::StepResult result = machine.step();
        ++steps;
        if (want_watch) {
            std::uint32_t watched_after = 0;
            (void)machine.memory().read32(watch_address, watched_after);
            if (watched_after != watched_before) {
                std::printf("watch 0x%08x at pc=0x%08x: 0x%08x -> 0x%08x\n", watch_address,
                            step_pc, watched_before, watched_after);
            }
        }
        if (want_fp && machine.reg(13) != fp_before) {
            std::printf("fp 0x%08x -> 0x%08x at pc=0x%08x\n", fp_before, machine.reg(13), step_pc);
        }
        if (want_page) {
            for (std::uint32_t word = 0; word < 1024; ++word) {
                std::uint32_t value = 0;
                (void)machine.memory().read32(page_base + 4 * word, value);
                if (value != page_before[word]) {
                    std::printf("page 0x%08x at pc=0x%08x: 0x%08x -> 0x%08x\n",
                                page_base + 4 * word, step_pc, page_before[word], value);
                    page_before[word] = value;
                }
            }
        }
        if (result.stop == kr232::Stop::Halted) {
            std::fprintf(console_mode ? stderr : stdout, "halted status %u after %llu steps\n", static_cast<unsigned>(result.status),
                        static_cast<unsigned long long>(steps));
            break;
        }
        if (result.stop == kr232::Stop::Trapped) {
            const kr232::Machine::Fault& fault = machine.fault();
            std::fprintf(stderr, "trap %u (%s)", result.vector, vector_name(result.vector));
            if (fault.valid && fault.fetch) {
                std::fprintf(stderr, " at 0x%08x while fetching an instruction\n", fault.address);
            } else if (fault.valid) {
                std::fprintf(stderr, " at 0x%08x while %s %u byte%s\n", fault.address,
                             fault.write ? "writing" : "reading", fault.width,
                             fault.width == 1 ? "" : "s");
            } else {
                std::fprintf(stderr, "\n");
            }
            // After the vector the machine's PC is the handler (zero when unhandled),
            // which names nothing; the fault's own PC is the instruction to report.
            const std::uint32_t fault_pc = fault.valid ? fault.pc : machine.pc();
            const std::string fault_label = label_for(symbols, fault_pc);
            std::fprintf(stderr, "  pc 0x%08x%s%s\n", fault_pc,
                         fault_label.empty() ? "" : "  ", fault_label.c_str());
            // R15 now points at the trap frame; the interrupted SP is in its
            // fourth word (ISA §11.3), and that is the stack the fault used.
            std::uint32_t interrupted_sp = machine.reg(kr232::Machine::kSp);
            (void)machine.memory().read32(
                machine.reg(kr232::Machine::kEfp) + 12, interrupted_sp);
            std::fprintf(stderr, "  fp=0x%08x sp=0x%08x r6=0x%08x r7=0x%08x r8=0x%08x\n",
                         machine.reg(13), interrupted_sp, machine.reg(6), machine.reg(7),
                         machine.reg(8));
            print_stack(fault_pc, interrupted_sp);
            // The last few instructions before the fault, so a trap names its cause
            // instead of only its effect. Kept in a ring so a long run costs nothing.
            if (want_trace) {
                std::fprintf(stderr, "trace:\n");
                for (const auto& entry : trace) {
                    std::fprintf(stderr, "  0x%08x %s\n", entry.first, entry.second.c_str());
                }
            }
            if (want_transcript) {
                print_transcript();
            }
            return 1;
        }
    }
    if (!unlimited && steps >= max_steps && !machine.halted()) {
        std::fprintf(console_mode ? stderr : stdout, "stopped after %llu steps\n", static_cast<unsigned long long>(steps));
    }
    if (want_frame_hash) {
        std::printf("frame %s\n",
                    kr232::frame_hash_text(kr232::frame_hash(machine.devices())).c_str());
    }
    // The display grid is what a program wrote to standard output; printing it is how
    // a transcript check reads the screen without a renderer. The console page is the
    // debug serial stream, printed separately when a program wrote to it.
    if (want_transcript) {
        print_transcript();
    }
    // The program's SYS exit status is the process status, in full: a test that
    // exits 300 must be distinguishable from one that exits 44 (kr232-plan §6).
    return machine.halted() ? static_cast<int>(machine.exit_status()) : 0;
}
