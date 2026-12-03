#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>

#include <sys/uio.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {
using Address = std::uintptr_t;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
static_assert(sizeof(Address) == 8);

// Layout verified against the x64 Unity Mono shipped with Steam build 27091805.
constexpr Address class_parent = 0x30;
constexpr Address class_name = 0x48;
constexpr Address class_namespace = 0x50;
constexpr Address class_token = 0x58;
constexpr Address class_fields = 0x98;
constexpr Address field_stride = 0x20;
constexpr std::uint32_t weights_token = 0x02000233;

class Memory {
public:
    explicit Memory(int pid) : pid_(pid) {}

    std::size_t read(Address address, void* data, std::size_t size) const {
        iovec local{data, size};
        iovec remote{reinterpret_cast<void*>(address), size};
        const auto count = process_vm_readv(pid_, &local, 1, &remote, 1, 0);
        if (count < 0 && errno == EPERM) {
            throw std::runtime_error("process_vm_readv: tilgang nekta til Pyramid.exe");
        }
        return count > 0 ? static_cast<std::size_t>(count) : 0;
    }

    template <typename T>
    std::optional<T> get(Address address) const {
        T value{};
        if (read(address, &value, sizeof(value)) != sizeof(value)) {
            return std::nullopt;
        }
        return value;
    }

    template <typename T>
    bool set(Address address, T value) const {
        iovec local{&value, sizeof(value)};
        iovec remote{reinterpret_cast<void*>(address), sizeof(value)};
        const auto count = process_vm_writev(pid_, &local, 1, &remote, 1, 0);
        if (count < 0 && errno == EPERM) {
            throw std::runtime_error("process_vm_writev: tilgang nekta til Pyramid.exe");
        }
        return count == sizeof(value);
    }

    bool string_is(Address address, std::string_view expected) const {
        std::array<char, 64> buffer{};
        const auto size = expected.size() + 1;
        return read(address, buffer.data(), size) == size &&
               std::string_view(buffer.data(), expected.size()) == expected &&
               buffer[expected.size()] == '\0';
    }

    // Linux maps are page-aligned. Search only private writable memory where
    // Mono puts its class metadata, vtables and managed objects.
    template <typename T, typename Visitor>
    void scan(Visitor visitor, bool writable_only = true) const {
        std::ifstream maps("/proc/" + std::to_string(pid_) + "/maps");
        if (!maps) {
            throw std::runtime_error("Fekk ikkje opna minnekartet til Pyramid.exe");
        }
        std::vector<T> buffer((1 << 20) / sizeof(T));
        const auto chunk_size = buffer.size() * sizeof(T);
        for (std::string line; std::getline(maps, line);) {
            std::istringstream entry(line);
            std::string range, permissions;
            entry >> range >> permissions;
            if (!permissions.starts_with("r") || !permissions.ends_with('p') ||
                (writable_only && !permissions.starts_with("rw"))) {
                continue;
            }
            const auto dash = range.find('-');
            const auto begin = std::stoull(range.substr(0, dash), nullptr, 16);
            const auto end = std::stoull(range.substr(dash + 1), nullptr, 16);
            for (Address cursor = begin; cursor < end;) {
                const auto size = std::min<std::size_t>(end - cursor, chunk_size);
                const auto count = read(cursor, buffer.data(), size);
                for (std::size_t i = 0; i < count / sizeof(T); ++i) {
                    if (visitor(cursor + i * sizeof(T), buffer[i])) {
                        return;
                    }
                }
                // A partial read can happen at a page that was unmapped mid-scan.
                cursor += count == size ? size : ((count / 4096) + 1) * 4096;
            }
        }
    }

private:
    int pid_;
};

constexpr std::array weight_fields{"_needle", "_dir", "_spot", "_combo", "_reps", "_lockUntil"};
constexpr std::array base_fields{"_begun", "_ended", "Tuning"};
constexpr std::array tuning_fields{"sweetSpotWidth", "sweetSpotShrinkPerCombo",
                                   "sweetSpotMinWidth", "perfectFraction",
                                   "repLockSeconds", "missLockSeconds"};

template <std::size_t Count>
std::optional<std::array<unsigned, Count>> find_fields(
    const Memory& memory, Address klass, const std::array<const char*, Count>& names) {
    const auto fields = memory.get<Address>(klass + class_fields).value_or(0);
    if (!fields) {
        return std::nullopt;
    }
    std::array<unsigned, Count> offsets{};
    for (unsigned i = 0; i < 256; ++i) {
        const auto field = fields + field_stride * i;
        if (memory.get<Address>(field + 0x10) != klass) {
            break;
        }
        const auto name = memory.get<Address>(field + 0x08).value_or(0);
        for (std::size_t j = 0; j < Count; ++j) {
            if (memory.string_is(name, names[j])) {
                const auto offset = memory.get<unsigned>(field + 0x18).value_or(0);
                if (offset < 16 || offset > 4092) {
                    return std::nullopt;
                }
                offsets[j] = offset;
            }
        }
        if (std::ranges::all_of(offsets, [](unsigned offset) { return offset != 0; })) {
            return offsets;
        }
    }
    return std::nullopt;
}

bool class_is(const Memory& memory, Address klass, std::string_view name,
              std::string_view namespc) {
    auto name_address = memory.get<Address>(klass + class_name).value_or(0);
    auto namespace_address = memory.get<Address>(klass + class_namespace).value_or(0);
    return memory.string_is(name_address, name) && memory.string_is(namespace_address, namespc);
}

struct Snapshot {
    Address tuning;
    float needle;
    float direction;
    float spot;
    int combo;
    int reps;
    float lock_until;
};

struct Layout {
    Address klass = 0;
    std::array<unsigned, weight_fields.size()> weights{};
    std::array<unsigned, base_fields.size()> base{};

    static Layout discover(const Memory& memory) {
        Layout result;
        memory.scan<std::uint32_t>([&](Address address, std::uint32_t token) {
            if (token != weights_token || address % alignof(Address) != 0) {
                return false;
            }
            const Address klass = address - class_token;
            if (!class_is(memory, klass, "WeightsMode", "Pyramid.Training")) {
                return false;
            }
            const auto parent = memory.get<Address>(klass + class_parent).value_or(0);
            if (!class_is(memory, parent, "TrainingMode", "Pyramid.Training")) {
                return false;
            }
            const auto weights = find_fields(memory, klass, weight_fields);
            const auto base = find_fields(memory, parent, base_fields);
            if (!weights || !base) {
                return false;
            }
            result = {klass, *weights, *base};
            return true;
        });
        return result;
    }

    std::optional<Snapshot> sample(const Memory& memory, Address object) const {
        const auto size = std::max(std::ranges::max(weights), std::ranges::max(base)) + 8;
        std::array<char, 4100> bytes;
        if (memory.read(object, bytes.data(), size) != size) {
            return std::nullopt;
        }
        auto get = [&]<typename T>(unsigned offset) {
            T value;
            std::memcpy(&value, bytes.data() + offset, sizeof(value));
            return value;
        };
        const auto vtable = get.operator()<Address>(0);
        const auto [begun, ended, tuning] = base;
        if (memory.get<Address>(vtable) != klass || bytes[begun] != 1 || bytes[ended] != 0) {
            return std::nullopt;
        }
        const auto [needle, direction, spot, combo, reps, lock_until] = weights;
        const Snapshot state{get.operator()<Address>(tuning), get.operator()<float>(needle),
                             get.operator()<float>(direction), get.operator()<float>(spot),
                             get.operator()<int>(combo), get.operator()<int>(reps),
                             get.operator()<float>(lock_until)};
        if (!state.tuning || !(state.needle >= 0 && state.needle <= 1) ||
            !(state.spot > 0 && state.spot < 1) || std::abs(state.direction) != 1 ||
            state.combo < 0 || state.reps < state.combo ||
            !std::isfinite(state.lock_until) || state.lock_until < 0) {
            return std::nullopt;
        }
        return state;
    }

    std::vector<Address> instances(const Memory& memory) const {
        std::unordered_set<Address> vtables;
        memory.scan<Address>([&](Address address, Address value) {
            if (value == klass) {
                vtables.insert(address);
            }
            return false;
        });
        std::vector<Address> objects;
        memory.scan<Address>([&](Address address, Address value) {
            if (vtables.contains(value) && sample(memory, address)) {
                objects.push_back(address);
            }
            return false;
        });
        return objects;
    }
};

std::optional<std::array<float, tuning_fields.size()>> read_tuning(
    const Memory& memory, Address object) {
    const auto vtable = memory.get<Address>(object).value_or(0);
    const auto klass = memory.get<Address>(vtable).value_or(0);
    if (!class_is(memory, klass, "TrainingTuning", "Pyramid.Data")) {
        return std::nullopt;
    }
    const auto fields = find_fields(memory, klass, tuning_fields);
    if (!fields) {
        return std::nullopt;
    }
    std::array<float, tuning_fields.size()> result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto value = memory.get<float>(object + (*fields)[i]);
        if (!value || !std::isfinite(*value) || *value < 0) {
            return std::nullopt;
        }
        result[i] = *value;
    }
    if (result[0] > 1 || result[2] <= 0 || result[2] > 1 ||
        result[3] > 1 || result[4] > 10 || result[5] > 10) {
        return std::nullopt;
    }
    return result;
}

bool set_perfect_xp(const Memory& memory, Address object, int amount) {
    const auto vtable = memory.get<Address>(object).value_or(0);
    const auto klass = memory.get<Address>(vtable).value_or(0);
    if (!class_is(memory, klass, "TrainingTuning", "Pyramid.Data")) {
        return false;
    }
    constexpr std::array fields{"xpPerfect"};
    const auto offsets = find_fields(memory, klass, fields);
    if (!offsets) {
        return false;
    }
    const auto current = memory.get<int>(object + (*offsets)[0]);
    return current == amount || memory.set(object + (*offsets)[0], amount);
}

bool is_game(int pid) {
    const auto path = "/proc/" + std::to_string(pid);
    std::ifstream comm(path + "/comm");
    std::string name;
    std::getline(comm, name);
    if (name == "Pyramid.exe") {
        return true;
    }
    std::ifstream cmdline(path + "/cmdline", std::ios::binary);
    std::getline(cmdline, name, '\0');
    const auto slash = name.find_last_of("/\\");
    return std::string_view(name).substr(slash == std::string::npos ? 0 : slash + 1) ==
           "Pyramid.exe";
}

int game_pid() {
    int found = 0;
    for (const auto& entry : std::filesystem::directory_iterator("/proc")) {
        const auto name = entry.path().filename().string();
        int pid = 0;
        const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), pid);
        if (error != std::errc{} || end != name.data() + name.size() || !is_game(pid)) {
            continue;
        }
        if (found) {
            throw std::runtime_error("Fleire Pyramid.exe-prosessar. Vel ein med --pid PID.");
        }
        found = pid;
    }
    return found;
}

class Mouse {
public:
    Mouse() {
        display_ = XOpenDisplay(nullptr);
        if (!display_) {
            throw std::runtime_error("Fekk ikkje kontakt med X11/XWayland");
        }
        int event, error, major, minor;
        if (!XTestQueryExtension(display_, &event, &error, &major, &minor)) {
            XCloseDisplay(display_);
            throw std::runtime_error("X-serveren manglar XTEST");
        }
        XSetErrorHandler([](Display*, XErrorEvent* error) {
            // A game window can disappear between reading the active window and its PID.
            if (error->error_code != BadWindow) {
                std::cerr << "X11-feil " << static_cast<int>(error->error_code) << '\n';
            }
            return 0;
        });
        active_ = XInternAtom(display_, "_NET_ACTIVE_WINDOW", False);
        pid_ = XInternAtom(display_, "_NET_WM_PID", False);
    }

    ~Mouse() { XCloseDisplay(display_); }

    bool click(int game) const {
        const auto window = property(DefaultRootWindow(display_), active_, XA_WINDOW);
        if (!window || property(window, pid_, XA_CARDINAL) != static_cast<unsigned>(game)) {
            return false;
        }
        Window root, child;
        int root_x, root_y, x, y;
        unsigned keys;
        XWindowAttributes attributes;
        if (!XGetWindowAttributes(display_, window, &attributes) ||
            !XQueryPointer(display_, window, &root, &child, &root_x, &root_y, &x, &y, &keys) ||
            x < 0 || x >= attributes.width || y < 0 || y >= attributes.height ||
            (keys & Button1Mask)) {
            return false;
        }
        const auto down = XTestFakeButtonEvent(display_, 1, True, CurrentTime);
        const auto up = XTestFakeButtonEvent(display_, 1, False, 20);
        XFlush(display_);
        return down && up;
    }

private:
    unsigned long property(Window window, Atom key, Atom type) const {
        Atom actual;
        int format;
        unsigned long count, remaining;
        unsigned char* data = nullptr;
        const auto status = XGetWindowProperty(display_, window, key, 0, 1, False, type,
                                               &actual, &format, &count, &remaining, &data);
        const auto value = status == Success && actual == type && format == 32 && count == 1 && data
                               ? *reinterpret_cast<unsigned long*>(data) : 0;
        if (data) {
            XFree(data);
        }
        return value;
    }

    Display* display_;
    Atom active_;
    Atom pid_;
};

struct Tracking {
    Snapshot previous;
    Clock::time_point moved;
    Clock::time_point lock_changed;
    bool clicked = false;
    unsigned movement_samples = 0;
    std::optional<std::array<float, tuning_fields.size()>> tuning = std::nullopt;
};

void play(int pid, const Mouse* mouse, std::optional<int> perfect_xp) {
    const Memory memory(pid);
    Layout layout;
    std::unordered_map<Address, Tracking> tracked;
    std::unordered_set<Address> configured_tuning;
    auto last_status = Clock::now();
    bool reported_layout = false;
    bool reported_mode = false;
    std::cout << "Les Pyramid.exe (PID " << pid << "). Opne vektminispelet.\n";
    while (is_game(pid)) {
        const auto now = Clock::now();
        if (!layout.klass) {
            layout = Layout::discover(memory);
            if (layout.klass && !reported_layout) {
                std::cout << "Fann WeightsMode-klassen. Ventar på aktiv vektminigame.\n";
                reported_layout = true;
            }
        }
        if (layout.klass && tracked.empty()) {
            for (const auto address : layout.instances(memory)) {
                if (const auto state = layout.sample(memory, address)) {
                    tracked.emplace(address, Tracking{*state, now, now});
                }
            }
            if (!tracked.empty() && !reported_mode) {
                std::cout << "Fann aktivt vektminigame. Følgjer nåla.\n";
                reported_mode = true;
            }
        }
        if (tracked.empty()) {
            if (now - last_status > 5s) {
                std::cout << (layout.klass ? "Ventar på vektminigame-objekt."
                                           : "Fann ikkje Mono-klassen. Sjekk --pid og spelet sin status.")
                          << '\n';
                last_status = now;
            }
            std::this_thread::sleep_for(250ms);
            continue;
        }
        const auto active_before = tracked.size();
        for (auto it = tracked.begin(); it != tracked.end();) {
            auto& [address, track] = *it;
            const auto state = layout.sample(memory, address);
            if (!state || (now - track.moved > 750ms && state->needle == track.previous.needle)) {
                it = tracked.erase(it);
                continue;
            }
            const float step = std::abs(state->needle - track.previous.needle);
            if (state->lock_until != track.previous.lock_until || state->reps != track.previous.reps) {
                track.lock_changed = now;
                track.clicked = false;
            }
            if (state->tuning != track.previous.tuning) {
                track.tuning.reset();
            }
            track.previous = *state;
            ++it;
            if (step == 0) {
                continue;
            }
            track.moved = now;
            ++track.movement_samples;
            if (active_before != 1 || track.movement_samples < 2) {
                continue;
            }
            if (!track.tuning) {
                track.tuning = read_tuning(memory, state->tuning);
            }
            if (!track.tuning) {
                continue;
            }
            if (perfect_xp && !configured_tuning.contains(state->tuning)) {
                if (set_perfect_xp(memory, state->tuning, *perfect_xp)) {
                    std::cout << "Sett klienten sin xpPerfect til " << *perfect_xp << ".\n";
                } else {
                    std::cerr << "Klarte ikkje å endre xpPerfect i klienten.\n";
                }
                configured_tuning.insert(state->tuning);
            }
            const auto [width, shrink, minimum, perfect, rep_lock, miss_lock] = *track.tuning;
            const auto settle = std::chrono::duration<float>(std::max({rep_lock, miss_lock, 0.35f}));
            if (now - track.lock_changed < settle) {
                continue;
            }
            const float half = std::clamp(width - shrink * state->combo, minimum, 1.0f) * 0.5f;
            const float error = state->spot - state->needle;
            const float window = std::min(0.85f * half, std::max(half * perfect, step * 0.55f));
            if (std::abs(error) > half) {
                track.clicked = false;
            }
            if (!track.clicked && std::abs(error) <= window) {
                if (!mouse || mouse->click(pid)) {
                    std::cout << (mouse ? "Klikk" : "Tørrkøyring") << "  nål=" << state->needle
                              << " mål=" << state->spot << " reps=" << state->reps << '\n';
                    track.clicked = mouse != nullptr;
                    if (!mouse) {
                        track.lock_changed = now;
                    }
                } else if (now - last_status > 2s) {
                    std::cout << "Treffsona nådd, men spelet er ikkje aktivt X11-vindauge eller musepeikaren er utanfor vindauget.\n";
                    last_status = now;
                }
            }
        }
        std::this_thread::sleep_for(2ms);
    }
}
}  // namespace

int main(int argc, char** argv) try {
    int pid = 0;
    bool dry_run = false;
    std::optional<int> perfect_xp;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help") {
            std::cout << "Bruk: pyramid_bot [--dry-run] [--pid PID] [--perfect-xp N]\n";
            return 0;
        }
        if (arg == "--dry-run") {
            dry_run = true;
        } else if (arg == "--pid" && i + 1 < argc) {
            const std::string_view value(argv[++i]);
            const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), pid);
            if (error != std::errc{} || end != value.data() + value.size() || pid <= 0) {
                throw std::runtime_error("Ugyldig PID");
            }
        } else if (arg == "--perfect-xp" && i + 1 < argc) {
            const std::string_view value(argv[++i]);
            int amount = 0;
            const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), amount);
            if (error != std::errc{} || end != value.data() + value.size() || amount <= 0) {
                throw std::runtime_error("--perfect-xp må vere eit positivt heiltal");
            }
            perfect_xp = amount;
        } else {
            throw std::runtime_error("Ukjent argument. Bruk --help.");
        }
    }
    pid = pid ? pid : game_pid();
    if (!pid || !is_game(pid)) {
        throw std::runtime_error("Fann ikkje Pyramid.exe. Start spelet først.");
    }
    std::cout << std::unitbuf;
    std::optional<Mouse> mouse;
    if (!dry_run) {
        mouse.emplace();
    }
    play(pid, mouse ? &*mouse : nullptr, perfect_xp);
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
