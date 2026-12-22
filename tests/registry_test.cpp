#include "assetd/asset_registry.hpp"
#include "assetd/assets.hpp"

#include "test_support.hpp"

#include <gtest/gtest.h>

#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>

using namespace assetd;
using assetd::test::at;
using assetd::test::info;
using assetd::test::TempFile;

static_assert(!std::is_copy_constructible_v<AssetRegistry> && !std::is_copy_assignable_v<AssetRegistry>,
              "the registry owns its assets through unique_ptr, so it cannot be copied");
static_assert(std::is_move_constructible_v<AssetRegistry> && std::is_move_assignable_v<AssetRegistry>);

TEST(AssetRegistry, AddsAndFindsAssets) {
    AssetRegistry registry;
    Asset& pump = registry.add(std::make_unique<Pump>(info("P-1"), 8));
    EXPECT_EQ(registry.size(), 1u);
    EXPECT_EQ(registry.find("P-1"), &pump);
    EXPECT_TRUE(registry.contains("P-1"));
    EXPECT_EQ(registry.find("nope"), nullptr);
}

TEST(AssetRegistry, RejectsNullAndDuplicateIds) {
    AssetRegistry registry;
    registry.add(std::make_unique<Pump>(info("P-1"), 8));
    EXPECT_THROW(registry.add(nullptr), std::invalid_argument);
    EXPECT_THROW(registry.add(std::make_unique<Elevator>(info("P-1"), 8)), std::invalid_argument);
    EXPECT_EQ(registry.size(), 1u);
    EXPECT_EQ(registry.find("P-1")->type_name(), "pump") << "the original stays";
}

TEST(AssetRegistry, PointersStayValidWhenTheMapRehashes) {
    AssetRegistry registry;
    Asset* first = &registry.add(std::make_unique<Pump>(info("P-0"), 8));
    for (int i = 1; i < 2000; ++i) {
        registry.add(std::make_unique<Pump>(info("P-" + std::to_string(i)), 8));
    }
    // The map's nodes may have moved between buckets, but the assets themselves never move.
    EXPECT_EQ(registry.find("P-0"), first);
    EXPECT_EQ(first->id(), "P-0");
}

TEST(AssetRegistry, MovingTransfersOwnership) {
    AssetRegistry a;
    Asset* pump = &a.add(std::make_unique<Pump>(info("P-1"), 8));
    AssetRegistry b(std::move(a));
    EXPECT_EQ(b.find("P-1"), pump) << "a move transfers the same objects, nothing is copied";
}

TEST(AssetRegistry, SortedIsOrderedById) {
    AssetRegistry registry;
    registry.add(std::make_unique<Pump>(info("P-2"), 8));
    registry.add(std::make_unique<HVACUnit>(info("AHU-1"), 8));
    registry.add(std::make_unique<Elevator>(info("ELV-1"), 8));
    const auto sorted = registry.sorted();
    ASSERT_EQ(sorted.size(), 3u);
    EXPECT_EQ(sorted[0]->id(), "AHU-1");
    EXPECT_EQ(sorted[1]->id(), "ELV-1");
    EXPECT_EQ(sorted[2]->id(), "P-2");
}

TEST(LoadInventory, ParsesRowsWithQuotesCommentsAndWindowsLineEndings) {
    TempFile file(".csv");
    file.write(
        "id,type,name,location,pm_interval_hours,last_service\r\n"
        "# comment lines and blank lines are ignored\r\n"
        "\r\n"
        "P-1,pump,\"Pump, north\",Basement,720,2026-11-01T08:00\r\n"
        "ELV-1,elevator,Lift,Core,168,2026-11-20 07:30\r\n");

    const AssetRegistry registry = load_inventory(file.path(), 6);
    ASSERT_EQ(registry.size(), 2u);
    const Asset* pump = registry.find("P-1");
    ASSERT_NE(pump, nullptr);
    EXPECT_EQ(pump->type_name(), "pump");
    EXPECT_EQ(pump->info().name, "Pump, north");
    EXPECT_EQ(pump->info().pm_interval, Hours{720});
    EXPECT_EQ(pump->info().last_service, at("2026-11-01T08:00"));
    EXPECT_EQ(pump->window_size(), 6u);
    EXPECT_EQ(registry.find("ELV-1")->info().pm_interval, Hours{168});
}

TEST(LoadInventory, ReportsTheFileAndLineOfABadRow) {
    TempFile file(".csv");
    file.write(
        "id,type,name,location,pm_interval_hours,last_service\n"
        "P-1,pump,Pump,Basement,720,2026-11-01T08:00\n"
        "P-2,pump,Pump,Basement,soon,2026-11-01T08:00\n");
    try {
        (void)load_inventory(file.path(), 8);
        FAIL() << "expected an exception";
    } catch (const std::runtime_error& e) {
        const std::string message = e.what();
        EXPECT_NE(message.find(":3:"), std::string::npos) << message;
        EXPECT_NE(message.find("pm_interval_hours"), std::string::npos) << message;
    }
}

TEST(LoadInventory, RejectsUnknownTypesDuplicatesAndMissingFiles) {
    TempFile unknown(".unknown.csv");
    unknown.write("B-1,boiler,Boiler,Basement,720,2026-11-01T08:00\n");
    EXPECT_THROW((void)load_inventory(unknown.path(), 8), std::runtime_error);

    TempFile duplicate(".dup.csv");
    duplicate.write(
        "P-1,pump,A,Basement,720,2026-11-01T08:00\n"
        "P-1,pump,B,Basement,720,2026-11-01T08:00\n");
    EXPECT_THROW((void)load_inventory(duplicate.path(), 8), std::runtime_error);

    TempFile empty(".empty.csv");
    empty.write("id,type,name,location,pm_interval_hours,last_service\n");
    EXPECT_THROW((void)load_inventory(empty.path(), 8), std::runtime_error);

    EXPECT_THROW((void)load_inventory("definitely/not/here.csv", 8), std::runtime_error);
}
