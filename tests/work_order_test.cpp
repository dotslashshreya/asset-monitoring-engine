#include "assetd/csv.hpp"
#include "assetd/file_handle.hpp"
#include "assetd/work_order.hpp"

#include "test_support.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <system_error>
#include <type_traits>

using namespace assetd;
using assetd::test::at;
using assetd::test::TempFile;

static_assert(!std::is_copy_constructible_v<FileHandle> && !std::is_copy_assignable_v<FileHandle>,
              "two handles closing one FILE* would be a double close");
static_assert(std::is_nothrow_move_constructible_v<FileHandle> &&
              std::is_nothrow_move_assignable_v<FileHandle>);

TEST(FileHandle, ThrowsSystemErrorWhenTheFileCannotBeOpened) {
    const auto missing = std::filesystem::temp_directory_path() / "assetd-no-such-dir" / "x.csv";
    try {
        FileHandle file(missing, "w");
        FAIL() << "expected std::system_error";
    } catch (const std::system_error& e) {
        EXPECT_NE(std::string(e.what()).find("assetd-no-such-dir"), std::string::npos);
        EXPECT_NE(e.code().value(), 0);
    }
}

TEST(FileHandle, MoveTransfersOwnership) {
    TempFile tmp(".txt");
    FileHandle a(tmp.path(), "w");
    FileHandle b(std::move(a));
    EXPECT_FALSE(a.is_open());  // NOLINT(bugprone-use-after-move): checking the moved-from state
    EXPECT_TRUE(b.is_open());
    EXPECT_THROW(a.write("x"), std::logic_error);

    b.write("hello");
    FileHandle c;
    c = std::move(b);
    c.write(" world");
    c.close();
    EXPECT_FALSE(c.is_open());
    c.close();  // closing twice is harmless
    EXPECT_EQ(tmp.read(), "hello world");
}

TEST(FileHandle, DestructorClosesAndFlushes) {
    TempFile tmp(".txt");
    {
        FileHandle file(tmp.path(), "w");
        file.write("buffered");
    }  // no explicit flush or close
    EXPECT_EQ(tmp.read(), "buffered");
}

TEST(CsvWorkOrderLog, WritesAHeaderAndOneEscapedRowPerEvent) {
    TempFile tmp(".csv");
    {
        CsvWorkOrderLog log(tmp.path());
        WorkOrder wo{1001,
                     "P-1",
                     WorkOrderType::Corrective,
                     Severity::High,
                     at("2026-12-01T08:00"),
                     at("2026-12-02T08:00"),
                     "vibration_mm_s",
                     "Bearing \"noise\", check alignment"};
        log.record(WorkOrderEvent::Created, wo);
        wo.priority = Severity::Critical;
        log.record(WorkOrderEvent::Escalated, wo);
        EXPECT_EQ(log.rows_written(), 2u);
        EXPECT_EQ(log.path(), tmp.path());
    }
    const std::string content = tmp.read();
    EXPECT_EQ(content,
              std::string(CsvWorkOrderLog::kHeader) +
                  "CREATED,WO-1001,P-1,corrective,HIGH,2026-12-01 08:00,2026-12-02 08:00,vibration_mm_s,"
                  "\"Bearing \"\"noise\"\", check alignment\"\n"
                  "ESCALATED,WO-1001,P-1,corrective,CRITICAL,2026-12-01 08:00,2026-12-02 08:00,vibration_mm_s,"
                  "\"Bearing \"\"noise\"\", check alignment\"\n");

    // The escaped description reads back intact.
    const auto second_line = content.substr(CsvWorkOrderLog::kHeader.size());
    const auto fields = split_csv_line(second_line.substr(0, second_line.find('\n')));
    ASSERT_EQ(fields.size(), 9u);
    EXPECT_EQ(fields[8], "Bearing \"noise\", check alignment");
}

TEST(CsvWorkOrderLog, AFailedConstructorStillClosesItsFile) {
#ifdef __linux__
    // /dev/full accepts open() but every flush fails with ENOSPC. The constructor throws after
    // its FileHandle member is built, so the member's destructor must close the file during
    // unwinding. LeakSanitizer (in the ASan CI job) fails the test if the FILE leaks.
    EXPECT_THROW(CsvWorkOrderLog log("/dev/full"), std::system_error);
#else
    GTEST_SKIP() << "needs /dev/full";
#endif
}

TEST(CsvWorkOrderLog, ReportsWriteFailures) {
#ifdef __linux__
    FileHandle full("/dev/full", "w");
    full.write("x");  // buffered by stdio, so this succeeds...
    EXPECT_THROW(full.flush(), std::system_error);  // ...and the failure surfaces here
#else
    GTEST_SKIP() << "needs /dev/full";
#endif
}

TEST(InMemoryWorkOrderLog, KeepsEventsInOrder) {
    InMemoryWorkOrderLog log;
    WorkOrder wo;
    wo.id = 7;
    log.record(WorkOrderEvent::Created, wo);
    log.record(WorkOrderEvent::Completed, wo);
    ASSERT_EQ(log.entries().size(), 2u);
    EXPECT_EQ(log.entries()[1].event, WorkOrderEvent::Completed);
    EXPECT_EQ(log.entries()[1].order.id, 7u);
}

TEST(Csv, SplitsQuotedFieldsAndEscapesRoundTrip) {
    EXPECT_EQ(split_csv_line("a,b,,d"), (std::vector<std::string>{"a", "b", "", "d"}));
    EXPECT_EQ(split_csv_line("\"x, y\",\"say \"\"hi\"\"\",z"),
              (std::vector<std::string>{"x, y", "say \"hi\"", "z"}));
    EXPECT_EQ(csv_escape("plain"), "plain");
    for (const std::string original : {"a,b", "quote\"inside", "line\nbreak", ""}) {
        const auto fields = split_csv_line(csv_escape(original));
        ASSERT_EQ(fields.size(), 1u);
        EXPECT_EQ(fields[0], original);
    }
}

TEST(Csv, ParsesNumbersStrictly) {
    EXPECT_EQ(parse_double("2.5"), 2.5);
    EXPECT_EQ(parse_double("-0.25"), -0.25);
    EXPECT_EQ(parse_double("2.5x"), std::nullopt);
    EXPECT_EQ(parse_double(""), std::nullopt);
    EXPECT_EQ(parse_double("nan"), std::nullopt);
    EXPECT_EQ(parse_uint("720"), 720u);
    EXPECT_EQ(parse_uint("-1"), std::nullopt);
    EXPECT_EQ(parse_uint("99999999999999999999999"), std::nullopt);
    EXPECT_EQ(trim("  a b \t"), "a b");
}
