#include "telemetry.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <netdb.h>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <system_error>
#include <vector>

namespace {
constexpr std::size_t maxClients = 64;
constexpr std::size_t maxPendingBytes = 1024 * 1024;
constexpr std::size_t maxCommandBytes = 128;
constexpr unsigned maxGpuIndex = 65536 + 128 - 1;

volatile std::sig_atomic_t stopping = 0;

void requestStop(int)
{
    stopping = 1;
}

struct Options {
    std::string host = "127.0.0.1";
    unsigned port = 19090;
    std::chrono::milliseconds interval{1000};
    unsigned simulations = 0;
};

unsigned parseUnsigned(std::string_view value, unsigned minimum, unsigned maximum, std::string_view name)
{
    unsigned result = 0;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end || result < minimum || result > maximum) {
        throw std::invalid_argument(std::string(name) + " must be between " + std::to_string(minimum)
                                    + " and " + std::to_string(maximum));
    }
    return result;
}

void showCommands(std::ostream& output)
{
    output << "stdin commands (GPU index defaults to 0):\n"
              "  overheat [index]  Set GPU temperature to 95 C\n"
              "  high-vram [index] Set GPU memory use to 99% of its total\n"
              "  idle [index]      Set utilization to 0% and memory use to 85%\n"
              "  clear [index]     Clear a GPU fault, or all GPU faults without an index\n"
              "  drop              Disconnect clients and close the listener\n"
              "  resume            Reopen the listener\n"
              "  help              Show available commands\n"
              "  quit              Stop the agent\n";
}

std::optional<Options> parseOptions(int argc, char** argv)
{
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view name = argv[i];
        if (name == "--help" || name == "-h") {
            std::cout << "Usage: node_agent [--host 127.0.0.1] [--port 19090] "
                         "[--interval-ms 1000] [--simulate-gpus 0]\n";
            showCommands(std::cout);
            return std::nullopt;
        }
        if (i + 1 == argc) {
            throw std::invalid_argument("missing value for " + std::string(name));
        }
        const std::string_view value = argv[++i];
        if (name == "--host" && !value.empty()) {
            options.host = value;
        } else if (name == "--port") {
            options.port = parseUnsigned(value, 1, 65535, name);
        } else if (name == "--interval-ms") {
            options.interval = std::chrono::milliseconds(parseUnsigned(value, 1, 86400000, name));
        } else if (name == "--simulate-gpus") {
            options.simulations = parseUnsigned(value, 0, 128, name);
        } else {
            throw std::invalid_argument("invalid option " + std::string(name));
        }
    }
    return options;
}

Fd openListener(const Options& options)
{
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICSERV;
    addrinfo* addresses = nullptr;
    const auto port = std::to_string(options.port);
    const auto lookup = getaddrinfo(options.host.c_str(), port.c_str(), &hints, &addresses);
    if (lookup != 0) {
        throw std::runtime_error("resolve " + options.host + ": " + gai_strerror(lookup));
    }
    const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> guard(addresses, freeaddrinfo);
    int lastError = EADDRNOTAVAIL;
    for (auto* address = addresses; address; address = address->ai_next) {
        Fd listener(socket(address->ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, address->ai_protocol));
        const int reuse = 1;
        if (listener && setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) == 0
            && bind(listener.get(), address->ai_addr, address->ai_addrlen) == 0
            && listen(listener.get(), SOMAXCONN) == 0) {
            return listener;
        }
        lastError = errno;
    }
    throw std::system_error(lastError, std::generic_category(), "listen on " + options.host + ':' + port);
}

struct Client {
    Fd socket;
    std::size_t requestBytes = 0;
    std::string pending;
    std::size_t sent = 0;
    bool eof = false;

    bool receive(const std::string& snapshot)
    {
        constexpr std::string_view request = "GET\n";
        char buffer[4096];
        const auto count = recv(socket.get(), buffer, sizeof(buffer), 0);
        if (count == 0) {
            eof = true;
        }
        if (count <= 0) {
            return count == 0 || errno == EAGAIN || errno == EINTR;
        }
        if (sent != 0) {
            pending.erase(0, sent);
            sent = 0;
        }
        for (const char byte : std::string_view(buffer, count)) {
            if (byte != request[requestBytes++]) {
                return false;
            }
            if (requestBytes == request.size()) {
                requestBytes = 0;
                if (pending.size() + snapshot.size() > maxPendingBytes) {
                    return false;
                }
                pending += snapshot;
            }
        }
        return true;
    }

    bool service(short events, const std::string& snapshot)
    {
        if (events & (POLLERR | POLLNVAL)) {
            return false;
        }
        if (!eof && (events & (POLLIN | POLLHUP)) && !receive(snapshot)) {
            return false;
        }
        if (events != 0 && sent < pending.size()) {
            const auto count = send(socket.get(), pending.data() + sent, pending.size() - sent, MSG_NOSIGNAL);
            if (count > 0) {
                sent += count;
            } else if (count == 0 || (errno != EAGAIN && errno != EINTR)) {
                return false;
            }
        }
        if (sent == pending.size()) {
            pending.clear();
            sent = 0;
            return !eof;
        }
        return true;
    }
};

class Agent {
public:
    explicit Agent(const Options& options) : options_(options), hasStdin_(fcntl(STDIN_FILENO, F_GETFD) >= 0) {}

    void run()
    {
        resume();
        constexpr std::size_t stdinIndex = 0;
        constexpr std::size_t listenerIndex = 1;
        constexpr std::size_t clientStart = 3;
        std::vector<pollfd> pollSet;
        pollSet.reserve(clientStart + maxClients);
        while (!stopping) {
            const auto now = Clock::now();
            updateSnapshot(now);
            pollSet = {{hasStdin_ ? STDIN_FILENO : -1, POLLIN, 0},
                       {listener_.get(), POLLIN, 0}, {gpuQuery_.fd(), POLLIN, 0}};
            for (const auto& client : clients_) {
                short events = client.eof ? 0 : POLLIN;
                if (!client.pending.empty()) {
                    events |= POLLOUT;
                }
                pollSet.push_back({client.socket.get(), events, 0});
            }
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(nextSample_ - Clock::now());
            const auto timeout = std::clamp(remaining, std::chrono::milliseconds(0), std::chrono::milliseconds(100));
            const auto ready = poll(pollSet.data(), pollSet.size(), static_cast<int>(timeout.count()));
            if (ready < 0 && errno != EINTR) {
                throw std::system_error(errno, std::generic_category(), "poll");
            }
            if (ready <= 0 || stopping) {
                continue;
            }
            for (std::size_t i = 0; i < clients_.size(); ++i) {
                if (!clients_[i].service(pollSet[clientStart + i].revents, snapshot_)) {
                    clients_[i].socket.reset();
                }
            }
            std::erase_if(clients_, [](const Client& client) { return !client.socket; });
            if (pollSet[listenerIndex].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                throw std::runtime_error("listener failed");
            }
            if (pollSet[listenerIndex].revents & POLLIN) {
                acceptClients();
            }
            if (pollSet[stdinIndex].revents != 0) {
                processStdin();
            }
        }
    }

private:
    void resume()
    {
        if (!listener_) {
            listener_ = openListener(options_);
            std::cerr << "node_agent listening on " << options_.host << ':' << options_.port << '\n';
        }
    }

    void updateSnapshot(Clock::time_point now)
    {
        bool changed = false;
        if (auto result = gpuQuery_.update(now)) {
            discovered_ = true;
            realGpus_ = std::move(*result);
            if (!realGpus_.empty()) {
                simulatedStart_ = std::max(simulatedStart_, realGpus_.rbegin()->first + 1);
            }
            changed = true;
        }
        if (now >= nextSample_) {
            nextSample_ = now + options_.interval;
            host_ = hostSampler_.sample();
            ++tick_;
            if (!gpuQuery_.running()) {
                gpuQuery_.start(now);
                if (!gpuQuery_.running()) {
                    discovered_ = true;
                    realGpus_.clear();
                }
            }
            changed = true;
        }
        if (changed) {
            refreshSnapshot();
        }
    }

    void refreshSnapshot()
    {
        // Do not publish a synthetic gpu0 while the first real GPU query is pending.
        snapshot_ = encodeSnapshot(host_, realGpus_, simulatedStart_,
                                   discovered_ ? options_.simulations : 0, tick_, faults_);
    }

    void acceptClients()
    {
        for (std::size_t attempt = 0; attempt < maxClients; ++attempt) {
            Fd socket(accept4(listener_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
            if (!socket) {
                if (errno == EINTR || errno == ECONNABORTED) {
                    continue;
                }
                if (errno == EMFILE || errno == ENFILE) {
                    // Release one descriptor so the next poll can drain the connection backlog.
                    if (!clients_.empty()) {
                        clients_.pop_back();
                    }
                }
                return;
            }
            if (clients_.size() < maxClients) {
                clients_.push_back(Client{std::move(socket), 0, {}, 0, false});
            }
        }
    }

    void processStdin()
    {
        char input[4096];
        const auto count = read(STDIN_FILENO, input, sizeof(input));
        if (count < 0 && (errno == EINTR || errno == EAGAIN)) {
            return;
        }
        if (count <= 0) {
            if (count == 0 && !commandTooLong_ && !command_.empty()) {
                handleCommand(command_);
            }
            hasStdin_ = false;
            return;
        }
        for (const char byte : std::string_view(input, count)) {
            if (byte == '\n') {
                if (!commandTooLong_) {
                    handleCommand(command_);
                }
                command_.clear();
                commandTooLong_ = false;
                if (stopping) {
                    break;
                }
            } else if (command_.size() < maxCommandBytes) {
                command_ += byte;
            } else {
                commandTooLong_ = true;
            }
        }
    }

    void handleCommand(const std::string& line)
    {
        try {
            std::istringstream input(line);
            std::string command;
            std::string argument;
            std::string excess;
            if (!(input >> command)) {
                return;
            }
            input >> argument;
            if (input >> excess) {
                throw std::invalid_argument("too many command arguments");
            }
            if (command == "overheat" || command == "high-vram" || command == "idle" || command == "clear") {
                const auto index = argument.empty() ? 0 : parseUnsigned(argument, 0, maxGpuIndex, "GPU index");
                if (command == "clear") {
                    if (argument.empty()) {
                        faults_.clear();
                    } else {
                        faults_.erase(index);
                    }
                } else {
                    if (!realGpus_.contains(index)
                        && (!discovered_ || index < simulatedStart_ || index >= simulatedStart_ + options_.simulations)) {
                        throw std::invalid_argument("unknown GPU index " + std::to_string(index));
                    }
                    faults_[index] = command == "overheat" ? GpuFault::Overheat
                                       : command == "idle" ? GpuFault::Idle : GpuFault::HighVram;
                }
                refreshSnapshot();
                return;
            }
            if (!argument.empty()) {
                throw std::invalid_argument("unexpected command argument");
            }
            if (command == "drop") {
                listener_.reset();
                clients_.clear();
                std::cerr << "node_agent listener stopped\n";
            } else if (command == "resume") {
                resume();
            } else if (command == "quit") {
                requestStop(0);
            } else if (command == "help") {
                showCommands(std::cerr);
            } else {
                throw std::invalid_argument("unknown command " + command);
            }
        } catch (const std::exception& error) {
            std::cerr << "node_agent: " << error.what() << '\n';
        }
    }

    Options options_;
    bool hasStdin_;
    Fd listener_;
    std::vector<Client> clients_;
    HostSampler hostSampler_;
    GpuQuery gpuQuery_;
    Metrics host_;
    Gpus realGpus_;
    bool discovered_ = false;
    std::map<unsigned, GpuFault> faults_;
    unsigned simulatedStart_ = 0;
    std::uint64_t tick_ = 0;
    Clock::time_point nextSample_ = Clock::time_point::min();
    std::string snapshot_;
    std::string command_;
    bool commandTooLong_ = false;
};
}

int main(int argc, char** argv)
{
    try {
        const auto options = parseOptions(argc, argv);
        if (!options) {
            return 0;
        }
        std::signal(SIGINT, requestStop);
        std::signal(SIGTERM, requestStop);
        Agent(*options).run();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "node_agent: " << error.what() << '\n';
        return 1;
    }
}
