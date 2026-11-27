/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include <Networking/Protocol/FieldOrdinals.h>
#include <Networking/Protocol/PlatformMessage.h>

#include <capnp/message.h>
#include <gtest/gtest.h>

#include <optional>
#include <vector>

using namespace EntropyEngine::Networking::Protocol;

TEST(PlatformWire, FieldOrdinalCountBoundaries) {
    EXPECT_TRUE(Volary::Networking::assignFieldOrdinals({}).empty());

    std::vector<std::optional<unsigned>> ordinals(65536);
    ordinals.front() = 65535;
    ASSERT_TRUE(Volary::Networking::assignFieldOrdinals(ordinals).empty());
    EXPECT_EQ(ordinals.front(), 65535u);
    EXPECT_EQ(ordinals[1], 0u);
    EXPECT_EQ(ordinals.back(), 65534u);

    ordinals.emplace_back();
    EXPECT_EQ(Volary::Networking::assignFieldOrdinals(ordinals), "more than 65536 wire fields in one record");
}

TEST(PlatformWire, GeneratedEnumDefaultsAndUnionRoundTrip) {
    capnp::MallocMessageBuilder message;
    auto property = message.initRoot<PropertyDefinitionData>();
    EXPECT_TRUE(property.getRequired());
    EXPECT_FALSE(property.getHasDefaultValue());
    property.setType(PropertyType::BOOL);
    property.initDefaultValue().setBool(true);
    const auto reader = property.asReader();
    EXPECT_EQ(reader.getType(), PropertyType::BOOL);
    EXPECT_TRUE(reader.getDefaultValue().isBool());
    EXPECT_TRUE(reader.getDefaultValue().getBool());

    capnp::MallocMessageBuilder materialMessage;
    const auto material = materialMessage.initRoot<MaterialAssetData>().asReader();
    EXPECT_EQ(material.getRenderQueue(), 2000);
    EXPECT_TRUE(material.getCastsShadows());
    EXPECT_FLOAT_EQ(material.getMaterialXAlphaCutoff(), 0.5f);
}

TEST(PlatformWire, GeneratedNestedListsAndNamedUnionRoundTrip) {
    capnp::MallocMessageBuilder message;
    auto binding = message.initRoot<ContractRelayBinding>();
    auto fields = binding.initFields(2);
    auto first = fields.init(0, 2);
    first.set(0, 3);
    first.set(1, 9);
    auto second = fields.init(1, 1);
    second.set(0, 12);
    const auto values = binding.asReader().getFields();
    ASSERT_EQ(values.size(), 2);
    EXPECT_EQ(values[0][0], 3);
    EXPECT_EQ(values[0][1], 9);
    EXPECT_EQ(values[1][0], 12);

    capnp::MallocMessageBuilder hintMessage;
    auto hint = hintMessage.initRoot<TrackingHint>();
    hint.initHint().initQrCode().setContent("marker");
    EXPECT_TRUE(hint.asReader().getHint().isQrCode());
    EXPECT_STREQ(hint.asReader().getHint().getQrCode().getContent().cStr(), "marker");
}
