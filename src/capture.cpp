#include "capture.hpp"

#include <arpa/inet.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <memory>
#include <sstream>
#include <stdexcept>

#include "atsc3_lls.h"
#include "atsc3_lls_slt_parser.h"

namespace atsc3 {

uint16_t read16(const uint8_t* bytes) {
    return (uint16_t(bytes[0]) << 8) | bytes[1];
}

uint32_t read32(const uint8_t* bytes) {
    return (uint32_t(read16(bytes)) << 16) | read16(bytes + 2);
}

std::optional<uint32_t> address(const std::string& text) {
    in_addr value{};
    if (inet_pton(AF_INET, text.c_str(), &value) != 1) return {};
    return ntohl(value.s_addr);
}

Capture::Capture(const std::string& path) {
    char error[PCAP_ERRBUF_SIZE]{};
    handle_ = pcap_open_offline(path.c_str(), error);
    if (!handle_) throw std::runtime_error(std::string("cannot open PCAP: ") + error);
    if (pcap_datalink(handle_) != DLT_EN10MB) {
        std::string link = std::to_string(pcap_datalink(handle_));
        pcap_close(handle_);
        handle_ = nullptr;
        throw std::runtime_error("unsupported PCAP link type " + link + " (Ethernet required)");
    }
}

Capture::~Capture() {
    if (handle_) pcap_close(handle_);
}

bool Capture::next() {
    pcap_pkthdr* record = nullptr;
    int code = pcap_next_ex(handle_, &record, &bytes_);
    if (code == PCAP_ERROR_BREAK) {
        complete = true;
        return false;
    }
    if (code != 1) throw std::runtime_error(std::string("PCAP read failed: ") + pcap_geterr(handle_));
    header_ = record;
    const double time = record->ts.tv_sec + record->ts.tv_usec / 1000000.0;
    if (!start_) start_ = time;
    seconds = std::max(seconds, time - *start_);
    return true;
}

uint64_t Capture::offset() const {
    const auto pos = ftello(pcap_file(handle_));
    return pos < 0 ? 0 : static_cast<uint64_t>(pos);
}

std::optional<Datagram> Capture::udp() {
    ++stats.records;
    const auto size = header_->caplen;
    if (size < header_->len || size < 14) {
        ++stats.truncated;
        return {};
    }
    if (read16(bytes_ + 12) != 0x0800) {
        ++stats.unsupported;
        return {};
    }
    const uint8_t* ip = bytes_ + 14;
    if (size < 34 || ip[0] >> 4 != 4) {
        ++stats.truncated;
        return {};
    }
    const auto headerSize = size_t(ip[0] & 15) * 4;
    const auto total = size_t(read16(ip + 2));
    if (headerSize < 20 || total < headerSize || size - 14 < total) {
        ++stats.truncated;
        return {};
    }
    if (ip[9] != 17 || (read16(ip + 6) & 0x3fff)) {
        ++stats.unsupported;
        return {};
    }
    if (total < headerSize + 8) {
        ++stats.truncated;
        return {};
    }
    const auto* udp = ip + headerSize;
    const auto length = size_t(read16(udp + 4));
    if (length < 8 || length > total - headerSize) {
        ++stats.truncated;
        return {};
    }
    ++stats.udpPackets;
    return Datagram{read32(ip + 12), read32(ip + 16), read16(udp), read16(udp + 2), udp + 8, length - 8};
}

static std::optional<std::string> text(const char* value) {
    return value && *value ? std::optional<std::string>(value) : std::nullopt;
}

static std::optional<unsigned> portNumber(const char* value) {
    if (!value || !*value) return {};
    char* end = nullptr;
    const auto n = std::strtoul(value, &end, 10);
    if (*end || !n || n > 65535) return {};
    return n;
}

bool Service::matches(const Datagram& packet) const {
    return port && *port == packet.destinationPort && destination &&
        address(*destination) == packet.destination &&
        (!source || *source == "0.0.0.0" || address(*source) == packet.source);
}

Signaling::Signaling() : monitor_(lls_slt_monitor_create()) {
    if (!monitor_) throw std::bad_alloc();
}

Signaling::~Signaling() {
    atsc3_lls_slt_monitor_free(&monitor_);
}

bool Signaling::consume(const Datagram& packet) {
    if (packet.destination != 0xe000173c || packet.destinationPort != 4937) return false;
    if (packet.size < 5 || (packet.bytes[0] != 1 && packet.bytes[0] != 0xfe)) return true;

    auto& prior = lastTables_[{packet.bytes[0], packet.bytes[1]}];
    if (prior.size() == packet.size && std::memcmp(prior.data(), packet.bytes, packet.size) == 0) {
        return true;
    }
    prior.assign(packet.bytes, packet.bytes + packet.size);
    block_t* data = block_Alloc(packet.size);
    if (!data) throw std::bad_alloc();
    block_Write(data, packet.bytes, packet.size);
    block_Rewind(data);
    auto* table = lls_table_create_or_update_from_lls_slt_monitor(monitor_, data);
    block_Destroy(&data);
    auto* slt = atsc3_lls_table_find_slt_if_signedMultiTable(table);
    if (!slt) return true;

    const auto& description = slt->slt_table;
    std::optional<int> bsid;
    if (description.bsid && description.bsid_n > 0) bsid = description.bsid[0];
    const auto& vector = description.atsc3_lls_slt_service_v;
    for (unsigned i = 0; i < vector.count; ++i) {
        const auto* entry = vector.data[i];
        Service service{};
        service.bsid = bsid;
        service.id = entry->service_id;
        if (entry->major_channel_no) service.major = entry->major_channel_no;
        if (entry->minor_channel_no) service.minor = entry->minor_channel_no;
        service.name = text(entry->short_service_name);
        if (entry->atsc3_slt_broadcast_svc_signalling_v.count) {
            const auto* bootstrap = entry->atsc3_slt_broadcast_svc_signalling_v.data[0];
            service.protocol = bootstrap->sls_protocol;
            service.destination = text(bootstrap->sls_destination_ip_address);
            service.port = portNumber(bootstrap->sls_destination_udp_port);
            service.source = text(bootstrap->sls_source_ip_address);
        }
        services_[{bsid, service.id}] = std::move(service);
    }
    return true;
}

std::vector<Service> Signaling::services() const {
    std::vector<Service> result;
    for (const auto& entry : services_) result.push_back(entry.second);
    return result;
}

Scan scan(const std::string& path, std::optional<double> limit, bool (*cancelled)()) {
    Capture capture(path);
    Signaling signaling;
    while ((!cancelled || !cancelled()) && capture.next()) {
        if (limit && capture.seconds > *limit) break;
        if (auto packet = capture.udp()) signaling.consume(*packet);
    }
    return {signaling.services(), capture.stats, limit ? std::min(*limit, capture.seconds) : capture.seconds,
            capture.complete};
}

static std::string quote(const std::string& value) {
    std::ostringstream out;
    out << '"';
    for (const unsigned char c : value) {
        if (c == '"' || c == '\\') out << '\\' << c;
        else if (c < 32) out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << unsigned(c) << std::dec;
        else out << c;
    }
    out << '"';
    return out.str();
}

template<class T>
static std::string jsonValue(std::optional<T> value) {
    return value ? std::to_string(*value) : "null";
}

static std::string jsonValue(const std::optional<std::string>& value) {
    return value ? quote(*value) : "null";
}

std::string json(const Scan& result) {
    std::ostringstream out;
    out << "{\"services\":[";
    for (size_t i = 0; i < result.services.size(); ++i) {
        const auto& s = result.services[i];
        if (i) out << ',';
        out << "{\"bsid\":" << jsonValue(s.bsid) << ",\"serviceId\":" << s.id
            << ",\"major\":" << jsonValue(s.major) << ",\"minor\":" << jsonValue(s.minor)
            << ",\"name\":" << jsonValue(s.name)
            << ",\"slsProtocol\":" << (s.protocol == 1 ? "\"ROUTE\"" : s.protocol == 2 ? "\"MMT\"" : "null")
            << ",\"destinationIp\":" << jsonValue(s.destination)
            << ",\"destinationPort\":" << jsonValue(s.port)
            << ",\"sourceIp\":" << jsonValue(s.source) << '}';
    }
    out << "],\"scanComplete\":" << (result.complete ? "true" : "false")
        << ",\"scanSeconds\":" << std::fixed << std::setprecision(6) << result.seconds
        << ",\"packets\":{\"records\":" << result.stats.records
        << ",\"udp\":" << result.stats.udpPackets << ",\"unsupported\":" << result.stats.unsupported
        << ",\"truncated\":" << result.stats.truncated << "}}\n";
    return out.str();
}

}
