/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Networking/Core/ConnectionTypes.h"
#include "Networking/Protocol/PlatformTypes.capnp.h"

#include <capnp/message.h>
#include <cstdint>
#include <kj/debug.h>

namespace EntropyEngine::Networking::Protocol {

class PlatformMessage {
public:
    static constexpr uint64_t MAGIC = 0x564f4c415259434fULL;

    enum Which : uint64_t {
#define VOLARY_PLATFORM_OPERATION(name, Name, UPPER_NAME, Type, id) UPPER_NAME = id,
#include <Networking/Protocol/PlatformOperations.inc>
#undef VOLARY_PLATFORM_OPERATION
    };

    class Builder {
    public:
#define VOLARY_PLATFORM_OPERATION(name, Name, UPPER_NAME, Type, id) \
        Type::Builder init##Name() { \
            _frame.getHeader().setOperationId(id); \
            return _frame.getBody().initAs<Type>(); \
        }
#include <Networking/Protocol/PlatformOperations.inc>
#undef VOLARY_PLATFORM_OPERATION

    private:
        friend class PlatformMessage;
        explicit Builder(PlatformFrame::Builder frame) : _frame(frame) {}
        PlatformFrame::Builder _frame;
    };

    class Reader {
    public:
        Which which() const {
            return static_cast<Which>(_frame.getHeader().getOperationId());
        }

#define VOLARY_PLATFORM_OPERATION(name, Name, UPPER_NAME, Type, id) \
        bool is##Name() const { \
            return which() == UPPER_NAME; \
        } \
        Type::Reader get##Name() const { \
            KJ_REQUIRE(is##Name(), "Unexpected platform operation"); \
            return _frame.getBody().getAs<Type>(); \
        }
#include <Networking/Protocol/PlatformOperations.inc>
#undef VOLARY_PLATFORM_OPERATION

    private:
        friend class PlatformMessage;
        explicit Reader(PlatformFrame::Reader frame) : _frame(frame) {}
        PlatformFrame::Reader _frame;
    };

    static Builder init(capnp::MessageBuilder& message) {
        auto frame = message.initRoot<PlatformFrame>();
        auto header = frame.initHeader();
        header.setMagic(MAGIC);
        header.setVersion(SESSION_PROTOCOL_VERSION);
        return Builder(frame);
    }

    static Reader read(capnp::MessageReader& message) {
        auto frame = message.getRoot<PlatformFrame>();
        KJ_REQUIRE(frame.hasHeader() && frame.hasBody() && frame.getBody().isStruct(), "Incomplete platform frame");
        const auto header = frame.getHeader();
        KJ_REQUIRE(header.getMagic() == MAGIC && header.getVersion() == SESSION_PROTOCOL_VERSION, "Invalid platform frame header");
        switch (header.getOperationId()) {
#define VOLARY_PLATFORM_OPERATION(name, Name, UPPER_NAME, Type, id) case id: break;
#include <Networking/Protocol/PlatformOperations.inc>
#undef VOLARY_PLATFORM_OPERATION
            default:
                KJ_FAIL_REQUIRE("Unknown platform operation");
        }
        return Reader(frame);
    }
};

}  // namespace EntropyEngine::Networking::Protocol
