#include "playback.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

using namespace atsc3;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

volatile sig_atomic_t interrupted = 0;
void signalHandler(int) { interrupted = 1; }
bool cancelled() { return interrupted != 0; }

class Stop {};

void writeAll(int fd, const void* bytes, size_t size) {
    auto* data = static_cast<const uint8_t*>(bytes);
    while (size) {
        if (interrupted) throw Stop{};
        const auto n = ::write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EPIPE) throw Stop{};
        if (n <= 0) throw std::system_error(errno, std::generic_category(), "write media");
        data += n;
        size -= n;
    }
}

class Player {
public:
    explicit Player(const std::string& title) {
        int fds[2];
        if (pipe2(fds, O_CLOEXEC)) throw std::system_error(errno, std::generic_category(), "create player pipe");
        child_ = fork();
        if (child_ == 0) {
            close(fds[1]);
            if (dup2(fds[0], STDIN_FILENO) == -1) _exit(126);
            close(fds[0]);
            execlp("ffplay", "ffplay", "-autoexit", "-loglevel", "warning", "-window_title", title.c_str(),
                   "-f", "mp4", "-i", "pipe:0", static_cast<char*>(nullptr));
            perror("start ffplay");
            _exit(127);
        }
        close(fds[0]);
        if (child_ < 0) {
            close(fds[1]);
            throw std::system_error(errno, std::generic_category(), "start ffplay");
        }
        fd_ = fds[1];
    }

    ~Player() {
        closePipe();
        if (child_ > 0) {
            kill(child_, SIGTERM);
            while (waitpid(child_, nullptr, 0) < 0 && errno == EINTR) {}
        }
    }

    int fd() const { return fd_; }
    void finish() {
        closePipe();
        int status = 0;
        while (!interrupted) {
            const auto result = waitpid(child_, &status, WNOHANG);
            if (result == child_) {
                child_ = -1;
                if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                    throw std::runtime_error("ffplay exited before playback completed");
                }
                return;
            }
            if (result < 0 && errno != EINTR) {
                throw std::system_error(errno, std::generic_category(), "wait for ffplay");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
        }
        throw Stop{};
    }

private:
    void closePipe() {
        if (fd_ >= 0) {
            close(fd_);
            fd_ = -1;
        }
    }

    int fd_ = -1;
    pid_t child_ = -1;
};

class OutputFile {
public:
    explicit OutputFile(fs::path destination) : destination_(std::move(destination)) {
        if (fs::exists(destination_)) throw std::runtime_error("output already exists: " + destination_.string());
        if (destination_.has_parent_path()) fs::create_directories(destination_.parent_path());
        std::string name = destination_.string() + ".partial.XXXXXX";
        fd_ = mkstemp(name.data());
        if (fd_ < 0) throw std::system_error(errno, std::generic_category(), "open output file");
        temporary_ = name;
    }

    ~OutputFile() {
        if (fd_ >= 0) close(fd_);
        if (!temporary_.empty()) unlink(temporary_.c_str());
    }

    int fd() const { return fd_; }
    void finish() {
        if (fsync(fd_) < 0) throw std::system_error(errno, std::generic_category(), "sync output file");
        if (link(temporary_.c_str(), destination_.c_str()) < 0) {
            throw std::system_error(errno, std::generic_category(), "publish output file");
        }
        std::cerr << "Wrote " << destination_.string() << '\n';
    }

private:
    fs::path destination_;
    std::string temporary_;
    int fd_ = -1;
};

struct Options {
    std::string command;
    std::string input;
    std::string output;
    std::optional<double> scanLimit = 10;
    std::optional<double> maxSeconds;
    std::optional<unsigned> service;
    std::optional<unsigned> bsid;
    bool pipe = false;
    bool fast = false;
};

void usage() {
    std::cerr << "atsc3-cli list FILE [--json] [--scan-seconds N | --full-scan]\n"
              << "atsc3-cli play FILE --service ID [--bsid ID] [--stdout] [--fast] [--max-seconds N]\n"
              << "atsc3-cli extract FILE --service ID [--bsid ID] --out DIRECTORY_OR_MP4 [--max-seconds N]\n";
}

unsigned idValue(const std::string& value) {
    if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos || value.size() > 5) {
        throw std::runtime_error("invalid service or BSID: " + value);
    }
    const auto n = std::stoul(value);
    if (n > 65535) throw std::runtime_error("ID is outside the 16-bit range");
    return n;
}

double secondsValue(const std::string& value) {
    size_t used = 0;
    const auto n = std::stod(value, &used);
    if (used != value.size() || !std::isfinite(n) || n <= 0 || n > 86400) {
        throw std::runtime_error("seconds must be in (0, 86400]");
    }
    return n;
}

Options parse(int argc, char** argv) {
    if (argc < 3) throw std::runtime_error("missing command or input file");
    Options result;
    result.command = argv[1];
    result.input = argv[2];
    const bool list = result.command == "list";
    const bool play = result.command == "play";
    const bool extract = result.command == "extract";
    if (!list && !play && !extract) throw std::runtime_error("unknown command: " + result.command);
    for (int i = 3; i < argc; ++i) {
        const std::string flag = argv[i];
        auto value = [&]() -> std::string {
            if (++i >= argc) throw std::runtime_error("missing value for " + flag);
            return argv[i];
        };
        if (list && flag == "--json") continue;
        if (list && flag == "--full-scan") result.scanLimit.reset();
        else if (list && flag == "--scan-seconds") result.scanLimit = secondsValue(value());
        else if (!list && flag == "--service") result.service = idValue(value());
        else if (!list && flag == "--bsid") result.bsid = idValue(value());
        else if (!list && flag == "--max-seconds") result.maxSeconds = secondsValue(value());
        else if (play && flag == "--stdout") result.pipe = true;
        else if (play && flag == "--fast") result.fast = true;
        else if (extract && flag == "--out") result.output = value();
        else throw std::runtime_error("unsupported option for " + result.command + ": " + flag);
    }
    if (!list && !result.service) throw std::runtime_error("--service is required");
    if (extract && result.output.empty()) throw std::runtime_error("--out is required");
    return result;
}

Service selected(const Options& options) {
    auto result = scan(options.input, 10, cancelled);
    if (cancelled()) throw Stop{};
    auto matching = [&](const Scan& scanResult) {
        std::vector<Service> hits;
        for (const auto& service : scanResult.services) {
            if (service.id == *options.service && (!options.bsid || service.bsid == int(*options.bsid))) {
                hits.push_back(service);
            }
        }
        return hits;
    };
    auto matches = matching(result);
    if (matches.empty() && !result.complete) matches = matching(scan(options.input, {}, cancelled));
    if (cancelled()) throw Stop{};
    if (matches.empty()) throw std::runtime_error("service " + std::to_string(*options.service) + " was not found");
    if (matches.size() != 1) throw std::runtime_error("service ID occurs on multiple broadcast streams, specify --bsid");
    return matches.front();
}

void stream(const Options& options, int stdoutFd) {
    const auto service = selected(options);
    if (!service.destination || !service.port || (service.protocol != 1 && service.protocol != 2)) {
        throw std::runtime_error("service does not provide supported ROUTE or MMT signaling");
    }
    std::unique_ptr<Player> player;
    std::unique_ptr<OutputFile> file;
    int fd = stdoutFd;
    if (options.command == "extract") {
        auto path = fs::path(options.output);
        if (path.extension() != ".mp4") path /= "service-" + std::to_string(service.id) + ".mp4";
        file = std::make_unique<OutputFile>(path);
        fd = file->fd();
    } else if (!options.pipe) {
        player = std::make_unique<Player>(service.name.value_or("ATSC 3.0 player"));
        fd = player->fd();
    }
    Capture capture(options.input);
    Signaling signaling;
    const auto wall = Clock::now();
    size_t segments = 0;
    WriteMedia write = [&](const Bytes& data, bool media) {
        writeAll(fd, data.data(), data.size());
        if (media && ++segments == 1) {
            std::cerr << "first_media capture_seconds=" << capture.seconds << " offset=" << capture.offset()
                      << " eof=" << capture.complete << " elapsed_seconds="
                      << std::chrono::duration<double>(Clock::now() - wall).count() << '\n';
        }
    };
    auto playback = service.protocol == 1 ? routePlayback(service, write) : mmtPlayback(service, write);
    const bool paced = options.command == "play" && !options.fast;
    try {
        while (!interrupted && capture.next()) {
            if (options.maxSeconds && capture.seconds > *options.maxSeconds) break;
            if (paced) {
                const auto due = wall + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(capture.seconds));
                while (!interrupted && Clock::now() < due) {
                    std::this_thread::sleep_until(std::min(due, Clock::now() + std::chrono::milliseconds(40)));
                }
            }
            if (interrupted) break;
            if (auto packet = capture.udp(); packet && !signaling.consume(*packet)) {
                playback->consume(*packet, signaling);
            }
        }
        if (interrupted) throw Stop{};
        playback->finish();
    } catch (const Stop&) {
        if (player && !interrupted) player->finish();
        throw;
    }
    if (!segments) throw std::runtime_error("no complete video fragments found for service " + std::to_string(service.id));
    rusage resource{};
    getrusage(RUSAGE_SELF, &resource);
    std::cerr << "stream_end fragments=" << segments << " offset=" << capture.offset() << " eof=" << capture.complete
              << " peak_rss_kib=" << resource.ru_maxrss << '\n';
    if (file) file->finish();
    if (player) player->finish();
}

}

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        usage();
        return 0;
    }
    struct sigaction action{};
    action.sa_handler = signalHandler;
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGINT, &action, nullptr);
    std::signal(SIGPIPE, SIG_IGN);
    const int output = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
    if (output < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
        perror("configure stdout");
        return 1;
    }
    try {
        const auto options = parse(argc, argv);
        if (options.command == "list") {
            const auto result = json(scan(options.input, options.scanLimit, cancelled));
            if (cancelled()) throw Stop{};
            writeAll(output, result.data(), result.size());
        } else {
            stream(options, output);
        }
    } catch (const Stop&) {
        if (interrupted) return 130;
    } catch (const std::exception& error) {
        std::cerr << "atsc3-cli: " << error.what() << '\n';
        return 1;
    }
    close(output);
    return 0;
}
