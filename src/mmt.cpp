#include "playback.hpp"

#include <algorithm>
#include <exception>
#include <iostream>
#include <map>
#include <stdexcept>

#include "atsc3_lls_slt_parser.h"
#include "atsc3_mmt_context_mfu_depacketizer_callbacks_noop.h"
#include "atsc3_mmtp_parser.h"
#include "atsc3_mmt_signalling_message.h"

namespace atsc3 {

namespace {

struct Unit {
    Bytes header;
    std::optional<Fragment> fragment;
    std::map<uint32_t, Bytes> samples;
    size_t bytes = 0;
};

class Mmt final : public Playback {
public:
    Mmt(Service service, WriteMedia write) : service_(std::move(service)), write_(std::move(write)) {
        context_ = atsc3_mmt_mfu_context_callbacks_noop_new();
        if (!context_) throw std::bad_alloc();
        context_->atsc3_mmt_signalling_information_on_video_essence_packet_id = [](auto*, uint16_t id, auto*) {
            callback([&](Mmt& self) {
                if (!self.video_) {
                    self.video_ = id;
                    std::cerr << "MMT: selected video packet_id " << id << '\n';
                }
            });
        };
        context_->atsc3_mmt_signalling_information_on_audio_essence_packet_id = [](auto*, uint16_t id, auto* row) {
            callback([&](Mmt& self) {
                if (!self.audio_) {
                    self.audio_ = id;
                    std::cerr << "MMT: audio packet_id " << id;
                    if (row && std::all_of(row->asset_type, row->asset_type + 4,
                                          [](unsigned char c) { return c >= 32 && c <= 126; })) {
                        std::cerr << ", codec " << std::string(row->asset_type, 4);
                    }
                    std::cerr << " signaled; video output selected\n";
                }
            });
        };
        context_->atsc3_mmt_mpu_on_sequence_mpu_metadata_present = [](auto*, uint16_t id, uint32_t, block_t* data) {
            callback([&](Mmt& self) {
                if (!data || !self.video_ || id != *self.video_ || !self.init_.empty() || data->p_size > 1048576) return;
                Bytes init(data->p_buffer, data->p_buffer + data->p_size);
                if (videoInit(init, &self.videoTrack_)) self.init_ = std::move(init);
            });
        };
        context_->atsc3_mmt_mpu_on_sequence_movie_fragment_metadata_present =
            [](auto*, uint16_t id, uint32_t sequence, block_t* data) {
                callback([&](Mmt& self) {
                    if (!data || !self.video_ || id != *self.video_ || data->p_size > 1048576 ||
                        (self.last_ && sequence <= *self.last_)) return;
                    auto& unit = self.units_[sequence];
                    unit.header.assign(data->p_buffer, data->p_buffer + data->p_size);
                });
            };
        context_->atsc3_mmt_mpu_mfu_on_sample_complete =
            [](auto*, uint16_t id, uint32_t, uint32_t sequence, uint32_t sample, block_t* data, uint32_t) {
                callback([&](Mmt& self) {
                    if (!data || !sample || sample > 10000 || !self.video_ || id != *self.video_ ||
                        (self.last_ && sequence <= *self.last_) || data->p_size > 8 * 1024 * 1024) return;
                    auto& unit = self.units_[sequence];
                    if (unit.bytes + data->p_size > 16 * 1024 * 1024 || unit.samples.count(sample)) return;
                    unit.samples.emplace(sample, Bytes(data->p_buffer, data->p_buffer + data->p_size));
                    unit.bytes += data->p_size;
                });
            };
    }

    ~Mmt() override { atsc3_mmt_mfu_context_free(&context_); }

    void consume(const Datagram& packet, Signaling& signaling) override {
        if (!service_.matches(packet) || packet.size < 18) return;
        auto* monitor = signaling.native();
        auto* session = lls_sls_mmt_session_find_from_udp_packet(
            monitor, packet.source, packet.destination, packet.destinationPort);
        if (!session || session->service_id != service_.id) return;
        auto* selected = lls_sls_mmt_monitor_find_from_service_id(monitor, session->service_id);
        if (!selected) {
            selected = lls_sls_mmt_monitor_create();
            lls_slt_monitor_add_lls_sls_mmt_monitor(monitor, selected);
            monitor->lls_sls_mmt_monitor = selected;
        }
        selected->transients.atsc3_lls_slt_service = session->atsc3_lls_slt_service;
        selected->transients.lls_mmt_session = session;
        auto* data = block_Alloc(packet.size);
        if (!data) throw std::bad_alloc();
        const auto release = [](block_t* b) { block_Destroy(&b); };
        std::unique_ptr<block_t, decltype(release)> owner(data, release);
        block_Write(data, packet.bytes, packet.size);
        block_Rewind(data);
        udp_packet_t udp{{packet.source, packet.destination, packet.sourcePort, packet.destinationPort},
                         data, static_cast<int>(packet.size)};
        auto* header = mmtp_packet_header_parse_from_block_t(data);
        if (!header) return;
        active_ = this;
        context_->matching_lls_sls_mmt_session = session;
        context_->transients.lls_slt_monitor = monitor;
        if (header->mmtp_payload_type == 0 && (!video_ || header->mmtp_packet_id == *video_)) {
            auto* mpu = mmtp_mpu_packet_parse_and_free_packet_header_from_block_t(&header, data);
            if (mpu && mpu->mpu_timed_flag) {
                auto* previousFlow = context_->udp_flow;
                mmtp_mfu_process_from_payload_with_context(&udp, mpu, context_);
                if (previousFlow != context_->udp_flow) std::free(previousFlow);
            } else if (mpu) {
                mmtp_mpu_packet_free(&mpu);
            }
        } else if (header->mmtp_payload_type == 2) {
            auto* asset = atsc3_mmt_mfu_context_mfu_depacketizer_context_update_find_or_create_mmtp_asset(
                context_, &udp, monitor, session);
            if (asset) atsc3_mmt_mfu_context_mfu_depacketizer_update_find_or_create_mmtp_packet_id_packets_container(
                context_, asset, header);
            auto* message = mmtp_signalling_packet_parse_and_free_packet_header_from_block_t(&header, data);
            if (message && mmt_signalling_message_parse_packet(message, data)) {
                mmt_signalling_message_dispatch_context_notification_callbacks(&udp, message, context_);
                mmt_signalling_message_update_lls_sls_mmt_session(message, session);
            }
            if (message) mmtp_signalling_packet_free(&message);
        }
        if (header) mmtp_packet_header_free(&header);
        active_ = nullptr;
        if (failure_) std::rethrow_exception(failure_);
        emitUnits(false);
    }

    void finish() override {
        emitUnits(true);
        std::cerr << "MMT: skipped_mpus=" << skipped_ << '\n';
    }

private:
    template<class F>
    static void callback(F action) noexcept {
        if (!active_ || active_->failure_) return;
        try {
            action(*active_);
        } catch (...) {
            active_->failure_ = std::current_exception();
        }
    }

    bool ready(const Unit& unit) const {
        if (!unit.fragment || unit.samples.size() < unit.fragment->sampleSizes.size()) return false;
        for (size_t i = 0; i < unit.fragment->sampleSizes.size(); ++i) {
            const auto sample = unit.samples.find(i + 1);
            if (sample == unit.samples.end()) return false;
            const auto expected = unit.fragment->sampleSizes[i];
            const auto& bytes = sample->second;
            if (bytes.size() == expected) continue;
            if (bytes.size() != expected + 1 || bytes.back() != 0) return false;
        }
        return true;
    }

    void emitUnits(bool drain) {
        if (init_.empty()) {
            while (units_.size() > 4) units_.erase(units_.begin());
            return;
        }
        while (!units_.empty()) {
            auto it = units_.begin();
            auto& unit = it->second;
            if (!unit.header.empty()) {
                unit.fragment = mmtFragment(std::move(unit.header), videoTrack_);
                unit.header.clear();
            }
            if (!ready(unit)) {
                if (!drain && units_.size() <= 3) break;
                std::cerr << "MMT: skipped incomplete MPU " << it->first << ", samples=" << unit.samples.size()
                          << ", expected=" << (unit.fragment ? unit.fragment->sampleSizes.size() : 0) << '\n';
                units_.erase(it);
                ++skipped_;
                continue;
            }
            if (!outputSequence_) write_(init_, false);
            if (!unit.fragment->setTimeline(++outputSequence_, decodeTime_)) {
                throw std::runtime_error("MMT fragment timeline overflow");
            }
            auto output = std::move(unit.fragment->header);
            output.reserve(output.size() + unit.bytes);
            for (size_t i = 0; i < unit.fragment->sampleSizes.size(); ++i) {
                const auto& sample = unit.samples.at(i + 1);
                output.insert(output.end(), sample.begin(), sample.begin() + unit.fragment->sampleSizes[i]);
            }
            write_(output, true);
            decodeTime_ += unit.fragment->duration;
            last_ = it->first;
            units_.erase(it);
        }
    }

    static thread_local Mmt* active_;
    atsc3_mmt_mfu_context_t* context_ = nullptr;
    std::exception_ptr failure_;
    Service service_;
    WriteMedia write_;
    Bytes init_;
    std::optional<uint16_t> video_;
    std::optional<uint16_t> audio_;
    std::map<uint32_t, Unit> units_;
    std::optional<uint32_t> last_;
    uint32_t outputSequence_ = 0;
    uint32_t videoTrack_ = 0;
    size_t skipped_ = 0;
    uint64_t decodeTime_ = 0;
};

thread_local Mmt* Mmt::active_ = nullptr;

}

std::unique_ptr<Playback> mmtPlayback(const Service& service, const WriteMedia& write) {
    return std::make_unique<Mmt>(service, write);
}

}
