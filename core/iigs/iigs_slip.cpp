/*
 * See iigs_slip.h. Built with the DEV_RELAY_SLIP definitions the staged
 * AppleWin source/ tree sets for itself (core/CMakeLists.txt).
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "iigs_slip.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <vector>

#include "devrelay/service/Listener.h"
#include "devrelay/service/Requestor.h"
#include "devrelay/types/Request.h"
#include "devrelay/types/Response.h"

namespace {

class RawResponse : public Response {
public:
    RawResponse(uint8_t seq, uint8_t status, const uint8_t *data, size_t len)
        : Response(seq, status), data_(data, data + len) {}
    std::vector<uint8_t> serialize() const override {
        std::vector<uint8_t> v{get_request_sequence_number(), get_status()};
        v.insert(v.end(), data_.begin(), data_.end());
        return v;
    }
    const std::vector<uint8_t> &data() const { return data_; }

private:
    std::vector<uint8_t> data_;
};

// Every SmartPort request has the same shape on the wire: an 11-byte header,
// then the payload.
class RawRequest : public Request {
public:
    RawRequest(uint8_t seq, uint8_t cmd, uint8_t pcount, uint8_t dev,
               const uint8_t hdr[5], const uint8_t *payload, int len)
        : Request(seq, cmd, pcount, dev), payload_(payload, payload + len) {
        std::memcpy(hdr_, hdr, sizeof hdr_);
    }
    std::vector<uint8_t> serialize() const override {
        std::vector<uint8_t> v{get_request_sequence_number(), get_command_number(),
                               get_param_count(), get_device_id(), 0, 0};
        v.insert(v.end(), hdr_, hdr_ + sizeof hdr_);
        v.insert(v.end(), payload_.begin(), payload_.end());
        return v;
    }
    std::unique_ptr<Response> deserialize(const std::vector<uint8_t> &d) const override {
        if (d.size() < 2) return nullptr;
        return std::make_unique<RawResponse>(d[0], d[1], d.data() + 2, d.size() - 2);
    }
    void copy_payload(uint8_t *out) const override {
        std::copy(payload_.begin(), payload_.end(), out);
    }
    size_t payload_size() const override { return payload_.size(); }
    std::unique_ptr<Response> create_response(uint8_t, uint8_t status, const uint8_t *data,
                                              uint16_t num) const override {
        return std::make_unique<RawResponse>(get_request_sequence_number(), status, data, num);
    }
    void create_command(uint8_t *cmd) const override {
        init_command(cmd);
        std::memcpy(cmd + 4, hdr_, sizeof hdr_);
    }

private:
    uint8_t hdr_[5];
    std::vector<uint8_t> payload_;
};

}  // namespace

extern "C" {

void iigs_slip_start(const char *host, int port) {
    Listener &l = GetCommandListener();
    l.Initialize(l.check_and_set_ip_address(host ? host : ""),
                 static_cast<uint16_t>(port), l.default_response_timeout);
    l.start();
}

void iigs_slip_stop(void) { GetCommandListener().stop(); }

int iigs_slip_device_count(void) { return GetCommandListener().get_total_device_count(); }

int iigs_slip_call(int unit, int cmd, int param_count, const uint8_t hdr[5],
                   const uint8_t *payload, int payload_len,
                   uint8_t *out, int out_max, int *out_len) {
    static const uint8_t nothing = 0;
    if (out_len) *out_len = 0;
    if (unit < 1 || unit > 255) return IIGS_SLIP_NO_DEVICE;
    try {
        const auto dev = GetCommandListener().find_connection_with_device(
            static_cast<uint8_t>(unit));
        if (!dev.second) return IIGS_SLIP_NO_DEVICE;
        const RawRequest req(Requestor::next_request_number(), static_cast<uint8_t>(cmd),
                             static_cast<uint8_t>(param_count), dev.first, hdr,
                             payload ? payload : &nothing, payload ? payload_len : 0);
        const std::unique_ptr<Response> resp = Requestor::send_request(req, dev.second.get());
        const auto *raw = dynamic_cast<const RawResponse *>(resp.get());
        if (!raw) return IIGS_SLIP_NO_REPLY;
        const int n = std::min(static_cast<int>(raw->data().size()), out_max);
        if (out && n > 0) std::memcpy(out, raw->data().data(), static_cast<size_t>(n));
        if (out_len) *out_len = out ? n : 0;
        return raw->get_status();
    } catch (const std::exception &e) {
        std::fprintf(stderr, "iigs: SmartPort link: %s\n", e.what());
        return IIGS_SLIP_NO_REPLY;
    }
}

}  // extern "C"
