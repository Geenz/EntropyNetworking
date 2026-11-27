/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>

#if defined(VOLARY_PLATFORM_WIRE_REFLECT_PARSE) && defined(__clang__)
#include <TypeSystem/Annotations.h>

namespace Volary::PlatformWire {

enum class Tag {
    Record ENTROPY_ANNOTATION(R"({"name":"volary::wire.record","owner":"PlatformWire","marker":"volary::wire.record","targets":["record"],"arguments":[]})"),
    Enum ENTROPY_ANNOTATION(R"({"name":"volary::wire.enum","owner":"PlatformWire","marker":"volary::wire.enum","targets":["enum"],"arguments":[]})"),
    Operations ENTROPY_ANNOTATION(R"({"name":"volary::wire.operations","owner":"PlatformWire","marker":"volary::wire.operations","targets":["record"],"arguments":[]})"),
    Field ENTROPY_ANNOTATION(R"({"name":"volary::wire.field","owner":"PlatformWire","marker":"volary::wire.field","targets":["field"],"arguments":["integer","string","string","string","boolean"]})")
};

}  // namespace Volary::PlatformWire

#define VOLARY_PLATFORM_RECORD [[clang::annotate("volary::wire.record", ::Volary::PlatformWire::Tag::Record)]]
#define VOLARY_PLATFORM_ENUM [[clang::annotate("volary::wire.enum", ::Volary::PlatformWire::Tag::Enum)]]
#define VOLARY_PLATFORM_OPERATIONS [[clang::annotate("volary::wire.operations", ::Volary::PlatformWire::Tag::Operations)]]
#define VOLARY_PLATFORM_FIELD(number, wireName, defaultValue, group, ordinalPinned) \
    [[clang::annotate("volary::wire.field", ::Volary::PlatformWire::Tag::Field, number, wireName, defaultValue, group, ordinalPinned)]]
#else
#define VOLARY_PLATFORM_RECORD
#define VOLARY_PLATFORM_ENUM
#define VOLARY_PLATFORM_OPERATIONS
#define VOLARY_PLATFORM_FIELD(number, wireName, defaultValue, group, ordinalPinned)
#endif

#define VOLARY_PLATFORM_MEMBER(type, member) \
    VOLARY_PLATFORM_FIELD(0, #member, "", "", false) type member
#define VOLARY_PLATFORM_DEFAULT(type, member, value) \
    VOLARY_PLATFORM_FIELD(0, #member, #value, "", false) type member = value
#define VOLARY_PLATFORM_ALTERNATIVE(type, member, name, group) \
    VOLARY_PLATFORM_FIELD(0, name, "", group, false) type member

#define VOLARY_PLATFORM_MEMBER_AT(number, type, member) \
    VOLARY_PLATFORM_FIELD(number, #member, "", "", true) type member
#define VOLARY_PLATFORM_DEFAULT_AT(number, type, member, value) \
    VOLARY_PLATFORM_FIELD(number, #member, #value, "", true) type member = value
#define VOLARY_PLATFORM_ALTERNATIVE_AT(number, type, member, name, group) \
    VOLARY_PLATFORM_FIELD(number, name, "", group, true) type member

namespace Volary::PlatformWire {

struct Text {};
struct Data {};
struct Void {};
template <typename Element> struct List {};

}  // namespace Volary::PlatformWire
